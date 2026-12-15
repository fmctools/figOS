# A figOS Link host (link/SPEC.md): the program on a computer that serves one or more device apps. It pairs with
# devices (Noise XX with a 6-digit code the user compares), accepts their sessions (Noise IK: the device connects),
# exchanges messages and requests with the apps it serves, and (§5.8) takes and sends durable messages.
#
#   host = await Host.open(app_id="dev.example.hello", name="Hello host")
#   host.serve("hello", caps=["hello.ping"], on_request=lambda r: "pong" if r.path == "ping" else None)
#   await host.start()
#   await host.pair(on_code=ask_user)        # async def ask_user(code, device) -> True only after the user compared
#
# Safe defaults the library enforces, as link/js does: pairing waits for the host's own confirmation (on_code must
# return True after the user compared the code; there's no auto-accept); one key per installation in the Keychain (a
# file only on request); forget_device() is durable and refuses that device from then on; requests past their deadline
# never reach a handler, and neither do expired durable messages; a durable message's high mark is on disk before its
# ACK goes out; sessions, handshakes, requests, durable frames and unsent output are bounded.
from __future__ import annotations

import asyncio
import base64
import inspect
import json
import os
import re
import socket
import subprocess
import sys
import time
from dataclasses import dataclass
from datetime import datetime, timezone

from .crypto import equal, hash_, public_key, random_bytes, wipe
from .durable import DurableStore, Receiver, Step, write_atomic
from .keystore import DpapiStore, FileStore, KeychainStore, KeyStoreError
from .mdns import advertise as _advertise
from .mdns import browse
from .noise import Handshake
from .proto import (AB, E, E_NAMES, FILE_MAX, FLAG_DURABLE, FLAG_FILE, FLAG_PONG, HANDSHAKE_RECORD_MAX, KIND, NEVER,
                    PAIR_PREAMBLE, PAYLOAD_MAX, PK, VERSION, Channel, Durable, Frame, LinkError, T, code_of,
                    commit_of, decode_ack, decode_durable, decode_frame, decode_msg, decode_req, encode_ack,
                    encode_durable, encode_frame, encode_msg, encode_req, fingerprint, mac_of,
                    parse_session_preamble, path_ok, pretty_code, pretty_fingerprint)
from .records import RecordError, RecordReader, write_record

_SAFE_ID = re.compile(r"[A-Za-z0-9._-]{1,96}")
HANDSHAKES_PER_MINUTE = 30          # per address, before any DH (§5.1, §7; a device redials every few seconds)
HANDSHAKES_AT_ONCE = 8              # unauthenticated connections in progress, all addresses
PENDING_S = 60                      # a pairing the device hasn't said it stored is dropped after this (§4.6)
IDLE_CLOSE_S = 35                   # a device silent this long is gone (it pings every 3 s, closes at 30: §5.4)
PING_AFTER_S = 4                    # a PING after 4 s without sending or hearing (§5.4)
SESSION_MAX_S = 3660                # a fresh handshake at least every hour (§5.4; the device reconnects at 60 min)
REQUESTS_AT_ONCE = 8                # a device's requests being handled at once, per session
DURABLE_WINDOW = 8                  # durable messages sent and not yet acknowledged, per session (§5.8)
DURABLE_WINDOW_BYTES = 64 * 1024
DURABLE_WAITING = 256               # durable frames read and not yet handled, per session: more is a peer flooding
DURABLE_WAITING_BYTES = 256 * 1024
OUTBOX_MAX = 1024 * 1024            # bytes queued for one device app
OUTBOX_MESSAGES = 4096              # messages queued in all (empty ones take no bytes, but a place and disk)
PENDING_REQUESTS = 64                                  # requests to a device waiting for their answers, per session
TIMEOUT_MAX = 60_000                                   # a request's timeout, ms (§5.5)
DEFAULT_MAX_FILE = FILE_MAX
FEATURES = ["durable"]

Body = "bytes | str | dict | list | None"


def _to_bytes(b) -> bytes:
    if b is None:
        return b""
    if isinstance(b, (bytes, bytearray, memoryview)):
        return bytes(b)
    if isinstance(b, str):
        return b.encode()
    return _json(b)


def _json(o) -> bytes:
    """JSON as JavaScript's JSON.stringify writes it (compact, UTF-8)."""
    return json.dumps(o, separators=(",", ":"), ensure_ascii=False).encode()


def _now_ms() -> int:
    return int(time.time() * 1000)


def _clock_valid() -> bool:
    return time.time() > 1_600_000_000


def _computer_name() -> str:
    if sys.platform == "darwin":
        try:
            r = subprocess.run(["/usr/sbin/scutil", "--get", "ComputerName"], capture_output=True, text=True)
            if r.returncode == 0 and r.stdout.strip():
                return r.stdout.strip()
        except OSError:
            pass
    return socket.gethostname()


async def _maybe_await(x):
    return await x if inspect.isawaitable(x) else x


def _listen_socket(port: int) -> socket.socket:
    """One socket for IPv4 and IPv6 (so port 0 gives one port, not one per family), IPv4 only where there's no IPv6."""
    try:
        sock = socket.socket(socket.AF_INET6, socket.SOCK_STREAM)
        sock.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
        addr = ("::", port)
    except OSError:
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        addr = ("0.0.0.0", port)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(addr)
    sock.listen(64)
    sock.setblocking(False)
    return sock


# ----- what handlers get -----
@dataclass
class DeviceInfo:
    id: str                         # the device's key fingerprint (16 hex digits)
    name: str
    fingerprint: str                # "ABCD EF01 2345 6789"
    granted: list                   # the device apps its user let this host reach (as of the last HELLO)
    paired_at: str
    connected: bool


@dataclass
class Message:
    device: DeviceInfo
    app: str
    path: str
    body: bytes
    msg_id: int                     # unique per sender: the idempotency key for side effects
    durable: bool = False
    kind: str | None = None         # durable: "queue" or "latest"
    deadline: float | None = None   # time.monotonic() past which it must not be acted on (left_ms() <= 0); None: never
    file: bool = False
    meta: bytes | None = None       # a file's description (usually JSON)

    def left_ms(self) -> float:
        """Milliseconds before its deadline (infinite: never; 0 or less: don't act on it)."""
        return float("inf") if self.deadline is None else (self.deadline - time.monotonic()) * 1000

    def text(self) -> str:
        return self.body.decode()

    def json(self):
        return json.loads(self.body)


@dataclass
class Request(Message):
    timeout_ms: int = 0             # past its deadline the device has given up: don't start after left_ms() reaches 0


@dataclass
class Reply:
    status: int
    body: bytes

    def left_ms(self) -> float:
        """Milliseconds before its deadline (infinite: never; 0 or less: don't act on it)."""
        return float("inf") if self.deadline is None else (self.deadline - time.monotonic()) * 1000

    def text(self) -> str:
        return self.body.decode()

    def json(self):
        return json.loads(self.body)


@dataclass
class Outcome:
    """What became of a durable message this host queued (link/js's QueueEvent): "acked" (status 0, the code the
    device refused it with, or DENIED when it was dropped unsent: the device forgotten, the app revoked) or "expired"
    (unknown: it had been sent, so the device may have it)."""
    device: str
    app: str
    path: str
    msg_id: int
    status: int
    unknown: bool = False


@dataclass
class Queued:
    """A durable message host.queue() is holding for a device."""
    device: str
    app: str
    path: str
    msg_id: int
    kind: str                       # "queue" or "latest"
    deadline: float | None          # time.time() past which it expires; None: never


@dataclass
class PairingDevice:
    name: str
    fingerprint: str
    address: str


class PairError(Exception):
    pass


class _PairAborted(Exception):
    def __init__(self, reason: int):
        super().__init__(f"aborted {reason}")
        self.reason = reason


@dataclass
class _Serve:
    caps: list
    version: int
    on_request: object = None
    on_message: object = None
    on_connect: object = None
    on_disconnect: object = None
    on_acked: object = None
    on_expired: object = None
    max_file_bytes: int = DEFAULT_MAX_FILE


# ----- a session -----
class _Session:
    def __init__(self, host: "Host", rd: RecordReader, writer: asyncio.StreamWriter, ch: Channel, pub: bytes,
                 device_name: str):
        self.host, self.rd, self.writer, self.ch, self.pub, self.device_name = host, rd, writer, ch, pub, device_name
        self.id = fingerprint(pub)
        self.app2idx: dict[str, int] = {}
        self.idx2app: dict[int, str] = {}
        self.pending: dict[int, tuple[int, asyncio.Future]] = {}   # request id → (its app index, its future)
        self.next_req = 1
        self.last_rx = self.last_tx = self.started = time.monotonic()
        self.handling = 0
        self.closed = False
        self.durable = False                                 # both sides named "durable" (the host always does)
        self.workers: dict[str, tuple[asyncio.Queue, asyncio.Task]] = {}
        self.waiting = 0                                     # durable frames read, not yet handled
        self.waiting_bytes = 0
        self.inflight: dict[str, dict[int, int]] = {}         # app → {seq: payload bytes} sent and not acked
        self.tasks: set[asyncio.Task] = set()

    def send(self, f: Frame) -> None:
        if self.closed:
            raise LinkError(E.OFFLINE)
        try:
            write_record(self.writer, self.ch.seal(encode_frame(f)))
        except RecordError as e:
            self.close(f"can't send: {e}")
            raise LinkError(E.OFFLINE) from None
        self.last_tx = time.monotonic()

    def spawn(self, coro) -> asyncio.Task:
        t = asyncio.get_running_loop().create_task(coro)
        self.tasks.add(t)
        t.add_done_callback(self.tasks.discard)
        return t

    def close(self, why: str) -> None:
        if self.closed:
            return
        self.closed = True
        for _app, fut in self.pending.values():
            if not fut.done():
                fut.set_exception(LinkError(E.OFFLINE, f"session closed ({why})"))
        self.pending.clear()
        for q, _t in self.workers.values():
            q.put_nowait(None)                               # a handler running now finishes and records its mark
        self.ch.wipe()
        try:
            self.writer.close()
        except Exception:
            pass
        self.host._closed(self, why)


class Host:
    """A figOS Link host. Make one with `await Host.open(...)`."""

    def __init__(self, app_id: str, name: str, data_dir: str | None, port: int, advertise: bool, log):
        if not isinstance(app_id, str) or not _SAFE_ID.fullmatch(app_id):
            raise ValueError("app_id: letters, digits, . _ - (a stable id such as dev.example.notes)")
        if not name or len(name.encode()) > 47:
            raise ValueError("name: 1 to 47 bytes")
        self.app_id, self.name = app_id, name
        self.computer = _computer_name()
        self.log = log or (lambda line: None)
        home = os.path.expanduser("~")
        self.data_dir = data_dir or (
            os.path.join(home, "Library", "Application Support", "figos-link", app_id) if sys.platform == "darwin"
            else os.path.join(os.environ.get("APPDATA") or os.path.join(home, "AppData", "Roaming"), "figos-link", app_id)
            if sys.platform == "win32" else os.path.join(home, ".config", "figos-link", app_id))
        self._port_opt, self._advertise_opt = port, advertise
        self.port = 0
        self._key = bytearray()
        self.pub = b""
        self.key_store = None
        self._state = {"devices": [], "forgotten": []}
        self._durable: DurableStore | None = None           # durable.json (§5.8)
        self._receivers: dict[tuple[str, str], Receiver] = {}
        self._rx_locks: dict[tuple[str, str], asyncio.Lock] = {}
        self._apps: dict[str, _Serve] = {}
        self._sessions: dict[str, _Session] = {}
        self._server: asyncio.base_events.Server | None = None
        self._adv = None
        self._attempts: dict[str, list[float]] = {}
        self._handshaking = 0
        self._epoch = int.from_bytes(random_bytes(4), "big")
        self._msg_count = 0
        self._listeners: dict[str, list] = {}
        self._tick: asyncio.Task | None = None
        self._timers: list = []

    # ----- opening -----
    @classmethod
    async def open(cls, app_id: str, name: str, key_store=None, data_dir: str | None = None, port: int = 0,
                   advertise: bool = True, log=None) -> "Host":
        """Loads (or makes, on the first run) this installation's key and the devices it paired with.
        key_store: "keychain" (the default on macOS), "dpapi" (the default on Windows: a file in data_dir encrypted for
        this Windows user), "file" (opt-in: a 0600 file in data_dir), or your own object
        with load() → bytes | None, save(key), remove() and `kind`."""
        h = cls(app_id, name, data_dir, port, advertise, log)
        os.makedirs(h.data_dir, mode=0o700, exist_ok=True)
        os.chmod(h.data_dir, 0o700)
        ks = key_store or ("keychain" if sys.platform == "darwin" else "dpapi" if sys.platform == "win32" else None)
        if ks is None:
            raise KeyStoreError('no secret store on this platform: pass key_store="file" (a 0600 file) or your own')
        if ks == "keychain":
            ks = KeychainStore("figos-link", app_id)
        elif ks == "dpapi":
            ks = DpapiStore(os.path.join(h.data_dir, "identity.dpapi"))
        elif ks == "file":
            ks = FileStore(os.path.join(h.data_dir, "identity.key"))
        h.key_store = ks
        k = await _maybe_await(ks.load())
        if not k:
            k = random_bytes(32)
            await _maybe_await(ks.save(k))                  # raises rather than falling back to something weaker
            h.log(f"made this host's key ({ks.kind})")
        h._key = bytearray(k)
        h.pub = public_key(h._key)
        h._load_state()
        return h

    @property
    def fingerprint(self) -> str:
        return fingerprint(self.pub)

    # ----- events: "connect", "disconnect" (DeviceInfo), "acked", "expired" (Outcome) -----
    def on(self, event: str, fn) -> "Host":
        self._listeners.setdefault(event, []).append(fn)
        return self

    def off(self, event: str, fn) -> "Host":
        if fn in self._listeners.get(event, []):
            self._listeners[event].remove(fn)
        return self

    def _emit(self, event: str, *args) -> None:
        for fn in list(self._listeners.get(event, [])):
            self._call(fn, *args)

    def _call(self, fn, *args) -> None:
        """Calls a user callback; a coroutine it returns runs as a task. Its errors are logged, never fatal."""
        if fn is None:
            return
        try:
            r = fn(*args)
            if inspect.isawaitable(r):
                async def run():
                    try:
                        await r
                    except Exception as e:
                        self.log(f"callback: {e}")
                asyncio.get_running_loop().create_task(run())
        except Exception as e:
            self.log(f"callback: {e}")

    # ----- state: devices.json and durable.json, as link/js writes them -----
    def _path(self, name: str) -> str:
        return os.path.join(self.data_dir, name)

    def _load_state(self) -> None:
        p = self._path("devices.json")
        if os.path.exists(p):
            with open(p, encoding="utf8") as f:
                s = json.load(f)
            def ok(w):
                return (isinstance(w, dict) and isinstance(w.get("pub"), str) and re.fullmatch(r"[0-9a-f]{64}", w["pub"])
                        and isinstance(w.get("name"), str) and isinstance(w.get("granted"), list))
            self._state = {
                "devices": [w for w in s.get("devices", []) if ok(w)] if isinstance(s.get("devices"), list) else [],
                "forgotten": [x for x in s.get("forgotten", []) if isinstance(x, str)] if isinstance(s.get("forgotten"), list) else [],
            }
        self._durable = DurableStore(self._path("durable.json"))

    def _save_state(self) -> None:
        write_atomic(self._path("devices.json"), json.dumps(self._state, indent=2, ensure_ascii=False).encode())

    def _record(self, pub) -> dict | None:
        p = bytes(pub).hex()
        now = _now_ms()
        for w in self._state["devices"]:
            if w["pub"] == p and (not w.get("pendingUntil") or w["pendingUntil"] > now):
                return w
        return None

    def _record_by_id(self, device_id: str) -> dict | None:
        for w in self._state["devices"]:
            if not w.get("pendingUntil") and fingerprint(bytes.fromhex(w["pub"])) == device_id:
                return w
        return None

    def _is_forgotten(self, pub) -> bool:
        return hash_(pub).hex() in self._state["forgotten"]

    def _info(self, r: dict) -> DeviceInfo:
        fp = fingerprint(bytes.fromhex(r["pub"]))
        return DeviceInfo(fp, r["name"], pretty_fingerprint(fp), list(r["granted"]), r.get("pairedAt", ""),
                          fp in self._sessions)

    def _drop_durable(self, device_id: str, app: str | None = None) -> None:
        """Drops a device's durable state (all of it, or one app's): a forget, a new pairing, a grant revoked. What was
        queued for it is reported "acked" with DENIED."""
        gone = self._durable.forget(device_id) if app is None else self._durable.revoke(device_id, app)
        for k in [k for k in self._receivers if k[0] == device_id and (app is None or k[1] == app)]:
            del self._receivers[k]
        self._dropped(gone, E.DENIED)

    def devices(self) -> list[DeviceInfo]:
        """The devices this host paired with."""
        return [self._info(r) for r in self._state["devices"] if not r.get("pendingUntil")]

    def connected(self, device_id: str | None = None) -> bool:
        """Connected now (to any device, or to that one)."""
        return device_id in self._sessions if device_id else bool(self._sessions)

    # ----- serving -----
    def serve(self, app: str, caps=None, version: int = 1, on_request=None, on_message=None, on_connect=None,
              on_disconnect=None, on_acked=None, on_expired=None, max_file_bytes: int = DEFAULT_MAX_FILE) -> "Host":
        """Serves a device app. on_request(r) returns the reply body (bytes, a string, or an object sent as JSON) or
        raises LinkError(code); on_message(m) gets live and durable messages (for a durable one the ACK goes when it
        returns: raise LinkError(code) to refuse it for good, LinkError(Errors.BUSY) to have it sent again later).
        Any of them may be async. on_acked / on_expired get an Outcome for messages this host queued."""
        if not path_ok(app) or "/" in app or len(app) > 23:
            raise ValueError("app id: 1 to 23 of a-z 0-9 . _ -")
        for c in caps or []:
            if not path_ok(c):
                raise ValueError(f"capability {c}: a-z 0-9 . _ - /")
        self._apps[app] = _Serve(list(caps or []), version, on_request, on_message, on_connect, on_disconnect,
                                 on_acked, on_expired, min(max_file_bytes, FILE_MAX))
        return self

    async def start(self) -> int:
        """Listens for sessions and advertises the host on the LAN. Returns the port."""
        self._server = await asyncio.start_server(self._accept, sock=_listen_socket(self._port_opt or 0))
        self.port = self._server.sockets[0].getsockname()[1]
        if self._advertise_opt:
            self._adv = _advertise(f"{self.name} ({self.fingerprint[:4]})", "_figlink._tcp", self.port,
                                   {"v": "1", "fp": self.fingerprint})
        self._tick = asyncio.get_running_loop().create_task(self._ticker())
        self.log(f"listening on port {self.port}")
        return self.port

    async def close(self) -> None:
        if self._adv:
            self._adv.stop()
        for s in list(self._sessions.values()):
            s.close("host closed")
        if self._tick:
            self._tick.cancel()
        for t in self._timers:
            t.cancel()
        if self._server:
            self._server.close()
            try:
                await asyncio.wait_for(self._server.wait_closed(), 1)
            except (asyncio.TimeoutError, Exception):
                pass
        wipe(self._key)

    async def _ticker(self) -> None:
        # idle and hour-old sessions close, quiet ones get a PING, queued messages past their TTL expire
        while True:
            await asyncio.sleep(1.0)
            now = time.monotonic()
            for s in list(self._sessions.values()):
                if now - s.last_rx > IDLE_CLOSE_S:
                    s.close("idle")
                elif now - s.started > SESSION_MAX_S:
                    s.close("an hour old")
                elif now - s.last_tx > PING_AFTER_S or now - s.last_rx > PING_AFTER_S:
                    try:
                        s.send(Frame(T.PING, 0, 0, 0, 0, b""))
                    except LinkError:
                        pass
            self._expire_outbox()

    # ----- sessions (the device connects; §5) -----
    def _rate_ok(self, addr: str) -> bool:
        # a fixed window per address (at most HANDSHAKES_PER_MINUTE timestamps kept), at most 1024 addresses
        now = time.monotonic()
        if len(self._attempts) >= 1024:
            for k in [k for k, v in self._attempts.items() if not any(now - t < 60 for t in v)]:
                del self._attempts[k]
            if len(self._attempts) >= 1024:
                return False
        a = [t for t in self._attempts.get(addr, []) if now - t < 60]
        if len(a) >= HANDSHAKES_PER_MINUTE:
            self._attempts[addr] = a
            return False
        a.append(now)
        self._attempts[addr] = a
        return True

    async def _accept(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        sock = writer.get_extra_info("socket")
        if sock is not None:
            try:
                sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            except OSError:
                pass
        peer = writer.get_extra_info("peername")
        addr = peer[0] if peer else "?"
        s = None
        try:
            if not self._rate_ok(addr):
                raise PairError(f"too many handshakes from {addr}")
            if self._handshaking >= HANDSHAKES_AT_ONCE:
                raise PairError("too many handshakes at once")
            self._handshaking += 1
            try:
                s = await self._handshake(reader, writer)
            finally:
                self._handshaking -= 1
        except Exception as e:
            self.log(f"session refused: {e}")
            writer.close()
            return
        await self._read_loop(s)

    async def _handshake(self, reader, writer) -> _Session:
        rd = RecordReader(reader)
        pre = await rd.next(5, HANDSHAKE_RECORD_MAX)
        p = parse_session_preamble(pre)
        if not p:
            raise PairError("not a Link session")
        ver = next((v for v in p[1] if v[0] == VERSION[0]), None)
        hs = Handshake("IK", False, pre, self._key)
        ch = None
        ok = False
        try:
            if hs.read_message(await rd.next(5, HANDSHAKE_RECORD_MAX)):
                raise PairError("IK message 1 carries no payload")
            pub = hs.rs
            rec = self._record(pub)
            if not rec or self._is_forgotten(pub):
                raise PairError(f"a device this host doesn't know ({fingerprint(pub)})")
            # the version chosen (0.0: none in common; the device tells its user which host to update)
            write_record(writer, hs.write_message(bytes([VERSION[0], min(VERSION[1], ver[1])]) if ver else b"\x00\x00"))
            if not ver:
                raise PairError("no Link version in common")
            c1, c2, k3 = hs.split()
            wipe(k3)
            ch = Channel(c2, c1)
            hf = decode_frame(ch.open(await rd.next(10)))          # the device's HELLO first
            if hf.type != T.HELLO:
                raise PairError("the device didn't start with HELLO")
            hello = json.loads(hf.payload.decode())
            if not isinstance(hello, dict):
                raise PairError("HELLO isn't a JSON object")
            dev_name = hello.get("device") if isinstance(hello.get("device"), str) else rec["name"]
            s = _Session(self, rd, writer, ch, pub, dev_name)
            features = hello.get("features") if isinstance(hello.get("features"), list) else []
            s.durable = "durable" in features
            serves = []
            for a in hello.get("apps") if isinstance(hello.get("apps"), list) else []:
                if not isinstance(a, dict) or not isinstance(a.get("id"), str):
                    continue
                i = a.get("i")
                if not isinstance(i, int) or isinstance(i, bool) or i < 1 or i > 255:
                    continue
                s.app2idx[a["id"]] = i
                s.idx2app[i] = a["id"]
                o = self._apps.get(a["id"])
                if o:
                    serves.append({"id": a["id"], "caps": o.caps, "v": o.version})
            s.send(Frame(T.HELLO, 0, 0, 0, 0, _json({"link": list(VERSION), "name": self.name, "computer": self.computer,
                                                     "serves": serves, "features": FEATURES})))
            old = self._sessions.get(s.id)
            if old:
                old.close("replaced by a new session")
            self._sessions[s.id] = s
            if isinstance(hello.get("device"), str) and hello["device"] != rec["name"]:
                rec["name"] = hello["device"][:47]
            rec["granted"] = list(s.app2idx)
            rec.pop("pendingUntil", None)        # a pairing whose STORED got lost: the device's session proves it stored it
            self._save_state()
            # an app no longer granted: its durable messages are dropped at once, and a later grant starts a new stream
            for app in sorted({e["app"] for e in self._durable.outbox(s.id)} - set(s.app2idx)):
                self.log(f"{app} is no longer granted: its queued messages are dropped")
                self._drop_durable(s.id, app)
            ok = True
        finally:
            if not ok:
                hs.destroy()
                if ch:
                    ch.wipe()
        info = self._info(rec)
        self.log(f"{info.name} connected ({', '.join(s.app2idx) or 'no apps granted'})")
        for app in s.app2idx:
            o = self._apps.get(app)
            if o:
                self._call(o.on_connect, info)
        self._emit("connect", info)
        self._pump(s)
        return s

    async def _read_loop(self, s: _Session) -> None:
        try:
            while not s.closed:
                r = await s.rd.next(None)
                if s.closed:
                    break
                try:
                    f = decode_frame(s.ch.open(r))
                except Exception as e:
                    s.close(f"bad record: {e}")
                    break
                s.last_rx = time.monotonic()
                if f.type == T.HELLO:
                    s.close("HELLO twice")
                    break
                try:
                    self._on_frame(s, f)
                except LinkError as e:
                    if e.code == E.BAD_FRAME:
                        s.close(e.message)
                        break
                    self.log(f"frame: {e}")
        except RecordError as e:
            s.close(str(e))
        except asyncio.CancelledError:
            s.close("cancelled")
            raise
        finally:
            s.close("connection closed")

    def _closed(self, s: _Session, why: str) -> None:
        if self._sessions.get(s.id) is s:
            del self._sessions[s.id]
        rec = self._record(s.pub)
        if not rec:
            return
        info = self._info(rec)
        self.log(f"{info.name} disconnected ({why})")
        for app in s.app2idx:
            o = self._apps.get(app)
            if o:
                self._call(o.on_disconnect, info)
        self._emit("disconnect", info)

    def _session_info(self, s: _Session) -> DeviceInfo:
        rec = self._record(s.pub)
        if rec:
            return self._info(rec)
        return DeviceInfo(s.id, s.device_name, pretty_fingerprint(s.id), list(s.app2idx), "", False)   # forgotten meanwhile

    def _message(self, s: _Session, app: str, path: str, body: bytes, msg_id: int, **kw) -> Message:
        return Message(self._session_info(s), app, path, body, msg_id, **kw)

    def _on_frame(self, s: _Session, f: Frame) -> None:
        if f.type == T.PING:
            if not f.flags & FLAG_PONG:
                s.send(Frame(T.PING, FLAG_PONG, f.app, f.id, f.ref, b""))
            return
        if f.type == T.RSP:
            p = s.pending.get(f.id)
            if p and p[0] == f.app:                            # same session, app and id (§5.5); anything else is dropped
                s.pending.pop(f.id)
                if not p[1].done():
                    p[1].set_result(Reply(f.ref, bytes(f.payload)))
            return
        if f.type == T.ERR:
            p = s.pending.get(f.id)
            if p and p[0] == f.app:
                s.pending.pop(f.id)
                if not p[1].done():
                    p[1].set_exception(LinkError(f.ref, f.payload.decode(errors="replace")))
                return
            self.log(f"the device says {E_NAMES.get(f.ref, f.ref)}: {f.payload.decode(errors='replace')}")
            return
        if f.type == T.ACK:
            self._on_ack(s, f)
            return
        if f.app == 0:
            if f.type == T.MSG and not f.flags & FLAG_DURABLE:
                _hi, path, _b = decode_msg(f.payload)
                if path == "sys/forget":                       # the device forgot this host: drop it (not a refusal)
                    p = bytes(s.pub).hex()
                    self._state["devices"] = [w for w in self._state["devices"] if w["pub"] != p]
                    self._save_state()
                    self._drop_durable(s.id)
                    self.log("the device forgot this host")
                    s.close("forgotten by the device")
            return
        app = s.idx2app.get(f.app)
        o = self._apps.get(app) if app else None
        if f.type == T.MSG:
            if f.flags & FLAG_DURABLE:
                if not s.durable:
                    raise LinkError(E.BAD_FRAME, "a durable message without the feature")
                d = decode_durable(f.payload, bool(f.flags & FLAG_FILE))     # malformed: BAD_FRAME, the session closes
                if not app or not o:
                    s.send(Frame(T.ERR, 0, f.app, f.id, E.UNKNOWN_APP, b""))
                    return
                self._durable_in(s, app, f.id, d, len(f.payload))
                return
            id_hi, path, body = decode_msg(f.payload)
            if not app or not o:
                s.send(Frame(T.ERR, 0, f.app, f.id, E.UNKNOWN_APP, b""))
                return
            if o.on_message:
                self._call(o.on_message, self._message(s, app, path, bytes(body), (id_hi << 32) | f.id))
            return
        if f.type == T.REQ:
            self._on_request(s, f, app, o)
        # ITEMS, CURSOR, CHAN_*: features this library doesn't offer yet (none negotiated): ignored (§8)

    def _on_request(self, s: _Session, f: Frame, app: str | None, o: _Serve | None) -> None:
        timeout_ms, op, path, body = decode_req(f.payload)
        start = time.monotonic()
        deadline_m = start + timeout_ms / 1000

        def reply(status: int, b: bytes, refusal: bool = False) -> None:
            # the device gave up: say nothing (a refusal made at once still goes, as a request with no time left
            # gets EXPIRED)
            if s.closed or (not refusal and time.monotonic() > deadline_m):
                return
            try:
                big = len(b) > PAYLOAD_MAX
                s.send(Frame(T.RSP, 0, f.app, f.id, E.TOO_BIG if big else status, b"" if big else b))
            except LinkError:
                pass

        if not app or not o or not o.on_request:
            reply(E.UNKNOWN_PATH if app else E.UNKNOWN_APP, b"", True)
            return
        if timeout_ms < 1 or timeout_ms > 60_000:
            reply(E.EXPIRED, b"", True)
            return
        if s.handling >= REQUESTS_AT_ONCE:
            reply(E.BUSY, b"", True)
            return
        req = Request(self._session_info(s), app, path, bytes(body), op, deadline=deadline_m, timeout_ms=timeout_ms)
        s.handling += 1

        async def handle():
            try:
                # never start an effect for a device that gave up or went away (the deadline is checked right before)
                if s.closed or time.monotonic() >= deadline_m:
                    raise LinkError(E.EXPIRED)
                r = await _maybe_await(o.on_request(req))
                reply(E.OK, _to_bytes(r))
            except LinkError as e:
                reply(e.code, e.message.encode())
            except Exception as e:
                self.log(f"{app} {path}: {e}")
                reply(E.REMOTE, (str(e) or "failed").encode())
            finally:
                s.handling -= 1
        s.spawn(handle())

    # ----- durable messages from the device (§5.8: the receiver) -----
    def _receiver(self, device_id: str, app: str) -> Receiver:
        k = (device_id, app)
        if k not in self._receivers:
            st = self._durable.rx(device_id, app)
            self._receivers[k] = Receiver(st["S"], st["H"])
        return self._receivers[k]

    def _rx_lock(self, device_id: str, app: str) -> asyncio.Lock:
        return self._rx_locks.setdefault((device_id, app), asyncio.Lock())

    def _record_mark(self, device_id: str, app: str, rx: Receiver) -> None:
        self._durable.set_rx(device_id, app, rx.S, rx.H)      # flushed to disk when this returns

    def _durable_in(self, s: _Session, app: str, seq: int, d: Durable, size: int) -> None:
        # one worker per app and session handles its durable frames in order, one at a time
        if s.waiting >= DURABLE_WAITING or s.waiting_bytes + size > DURABLE_WAITING_BYTES:
            raise LinkError(E.BAD_FRAME, "too many durable frames waiting")
        if app not in s.workers:
            q: asyncio.Queue = asyncio.Queue()
            s.workers[app] = (q, s.spawn(self._durable_worker(s, app, q)))
        s.waiting += 1
        s.waiting_bytes += size
        s.workers[app][0].put_nowait((seq, d, time.time(), time.monotonic(), size))

    async def _durable_worker(self, s: _Session, app: str, q: asyncio.Queue) -> None:
        idx = s.app2idx[app]
        while True:
            item = await q.get()
            if item is None:
                return
            seq, d, arrived, arrived_m, size = item
            s.waiting -= 1
            s.waiting_bytes -= size
            async with self._rx_lock(s.id, app):
                if s.closed:
                    return
                rx = self._receiver(s.id, app)
                if rx.owner is not s:                        # a partial file from an earlier session is dropped
                    rx.file, rx.owner = None, s
                o = self._apps.get(app)
                try:
                    step = rx.take(seq, d, arrived, _clock_valid(), o.max_file_bytes if o else FILE_MAX, arrived_m)
                except LinkError as e:
                    s.close(e.message)
                    return
                if step is None:
                    continue
                if step.action == "deliver":
                    status = await self._deliver(s, app, step)
                    if status is None:                       # BUSY: no ACK; the device sends it again later
                        s.close(f"{app} is busy")
                        return
                    step.ref = status
                    rx.handled(step.seq)
                    step.record = True
                if self._record(s.pub) is None:
                    return                                   # forgotten meanwhile: nothing of it is kept
                if step.record:
                    self._record_mark(s.id, app, rx)          # on disk before the ACK
                try:
                    s.send(Frame(T.ACK, 0, idx, step.seq, step.ref, encode_ack(step.stream)))
                except LinkError:
                    return

    async def _deliver(self, s: _Session, app: str, step: Step) -> int | None:
        """Runs the app's handler; the outcome code, or None for BUSY."""
        o = self._apps.get(app)
        if not o or not o.on_message:
            return E.UNKNOWN_PATH
        if step.deadline is not None and time.monotonic() > step.deadline:
            return E.EXPIRED                                 # waited past its deadline: never reaches the handler
        m = self._message(s, app, step.path, step.body, (step.stream << 32) | step.seq, durable=True,
                          kind="latest" if step.kind == KIND.LATEST else "queue", deadline=step.deadline,
                          file=step.file, meta=step.meta)
        try:
            await _maybe_await(o.on_message(m))
            return E.OK
        except LinkError as e:
            return None if e.code == E.BUSY else e.code
        except Exception as e:
            self.log(f"{app} {step.path}: {e}")
            return E.REMOTE

    # ----- durable messages to the device (§5.8: the sender) -----
    def queue(self, device_id: str | None, app: str, path: str, body=b"", latest: bool = False,
              ttl_ms: int | None = None) -> int:
        """A durable message for a device app: kept on disk (durable.json) until the device acknowledges it, sent at
        every session where the device names "durable", in order, at least once (the device drops resends).
        device_id None: the one paired device that granted the app. latest=True keeps only the newest for this path
        (a pending one is replaced; needs ttl_ms). ttl_ms: once it runs out before it is sent, it is dropped and
        "expired" says so; None: it never expires. Returns its msg_id (stream << 32 | seq); the "acked" and "expired"
        events (and serve()'s on_acked / on_expired) say what became of it."""
        if not path_ok(path):
            raise LinkError(E.BAD_FRAME, f"bad path {path!r}")
        if latest and ttl_ms is None:
            raise ValueError("latest=True needs ttl_ms: a LATEST message always expires (§5.8)")
        if ttl_ms is not None and not ttl_ms > 0:
            raise ValueError("ttl_ms: more than 0")
        devs = [w for w in self.devices() if (w.id == device_id if device_id else app in w.granted)]
        if len(devs) != 1:
            raise LinkError(E.BUSY if devs else E.NO_HOST, "more than one device: name one" if devs else
                            "no paired device grants that app")
        dev = devs[0].id
        if app not in devs[0].granted:
            raise LinkError(E.DENIED, f"the device hasn't granted {app} to this host")
        b = _to_bytes(body)
        kind = KIND.LATEST if latest else KIND.QUEUE
        encode_durable(Durable(1, kind, 0, 0, path, b))      # too long for one frame: TOO_BIG
        if sum(len(e["body"]) * 3 // 4 for e in self._durable.outbox(dev) if e["app"] == app) + len(b) > OUTBOX_MAX:
            raise LinkError(E.FULL, f"{app}'s outbox is full")
        if len(self._durable.outbox()) >= OUTBOX_MESSAGES:
            raise LinkError(E.FULL, "the outbox holds the most messages it may: wait for the device")
        # changed in memory, then saved; a save that fails puts the memory back as it was, so nothing is half done
        before = self._durable.snapshot()
        t = self._durable.tx(dev, app)
        if t["next"] >= 0xFFFFFFF0:
            raise LinkError(E.FULL, "this stream's numbers are spent")
        gone = []
        if latest:
            gone = self._durable.remove(lambda e: e["device"] == dev and e["app"] == app and e["path"] == path
                                        and e["kind"] == KIND.LATEST)
        seq = t["next"]
        t["next"] += 1
        self._durable.add({"device": dev, "app": app, "stream": t["stream"], "seq": seq, "kind": kind, "path": path,
                           "body": base64.b64encode(b).decode(),
                           "deadline": None if ttl_ms is None else _now_ms() + int(ttl_ms)})
        try:
            self._durable.save()
        except BaseException:
            self._durable.restore(before)
            raise
        s = self._sessions.get(dev)
        for e in gone:
            if s:
                s.inflight.get(app, {}).pop(e["seq"], None)
        if s:
            self._pump(s)
        return (t["stream"] << 32) | seq

    def outbox(self, device_id: str | None = None) -> list[Queued]:
        """What's queued and not yet acknowledged (for one device, or all), oldest first."""
        return [Queued(e["device"], e["app"], e["path"], (e["stream"] << 32) | e["seq"],
                       "latest" if e["kind"] == KIND.LATEST else "queue",
                       None if e["deadline"] is None else e["deadline"] / 1000)
                for e in sorted(self._durable.outbox(device_id), key=lambda e: e["seq"])]

    def _dropped(self, gone: list[dict], status: int) -> None:
        # messages dropped unsent (the device forgotten or paired again, the app revoked): "acked" with that status
        for e in gone:
            self._outcome("acked", Outcome(e["device"], e["app"], e["path"], (e["stream"] << 32) | e["seq"], status))

    def _outcome(self, event: str, out: Outcome) -> None:
        o = self._apps.get(out.app)
        if o:
            self._call(o.on_acked if event == "acked" else o.on_expired, out)
        self._emit(event, out)

    def _expired(self, e: dict) -> None:
        self._durable.remove(lambda x: x is e)
        self.log(f"{e['app']} {e['path']}: expired before it was {'acknowledged' if e.get('sent') else 'sent'}")
        self._outcome("expired", Outcome(e["device"], e["app"], e["path"], (e["stream"] << 32) | e["seq"], E.EXPIRED,
                                         bool(e.get("sent"))))

    def _pump(self, s: _Session) -> None:
        """Sends what's queued for this session's device, oldest first, within each app's window (8 messages,
        64 KB unacknowledged), working out `left` right before each one."""
        if s.closed or not s.durable:
            return
        now = _now_ms()
        changed = False
        for e in sorted(self._durable.outbox(s.id), key=lambda e: e["seq"]):
            idx = s.app2idx.get(e["app"])
            if not idx:
                continue
            fl = s.inflight.setdefault(e["app"], {})
            if any(q >= e["seq"] for q in fl):
                continue                                     # sent in this session already
            if len(fl) >= DURABLE_WINDOW or sum(fl.values()) >= DURABLE_WINDOW_BYTES:
                continue
            if e["deadline"] is None:
                left, expires = NEVER, 0
            else:
                left = (e["deadline"] - now) // 1000
                if left <= 0:
                    self._expired(e)
                    changed = True
                    continue
                expires = e["deadline"] // 1000 if _clock_valid() else 0
            body = base64.b64decode(e["body"])
            try:
                s.send(Frame(T.MSG, FLAG_DURABLE, idx, e["seq"], 0,
                             encode_durable(Durable(e["stream"], e["kind"], expires, left, e["path"], body))))
            except LinkError:
                break
            fl[e["seq"]] = len(body)
            if not e.get("sent"):
                e["sent"] = changed = True
        if changed:
            self._durable.save()

    def _expire_outbox(self) -> None:
        # messages waiting for a session that ran out of time go now (one in flight waits for its ACK or the next
        # session, where it is worked out again)
        now = _now_ms()
        gone = [e for e in self._durable.outbox() if e["deadline"] is not None and e["deadline"] - now < 1000
                and e["seq"] not in (self._sessions[e["device"]].inflight.get(e["app"], {}) if e["device"] in self._sessions else {})]
        for e in gone:
            self._expired(e)
        if gone:
            self._durable.save()

    def _on_ack(self, s: _Session, f: Frame) -> None:
        app = s.idx2app.get(f.app)
        if not app or not s.durable:
            return
        stream = decode_ack(f.payload)
        t = self._durable.tx(s.id, app)
        if t["stream"] != stream or f.id >= t["next"]:
            return                                           # a stream this host isn't using, a number never sent: ignored
        # an ACK covers only what went out in this session: past that (a resend's ACK of an older session's high mark, or
        # a device lying) it must not delete what's still waiting; the rest are acknowledged as they go out again
        fl = s.inflight.get(app, {})
        upto = min(f.id, max(fl, default=0))
        if upto <= t["acked"]:
            return
        gone = self._durable.remove(lambda e: e["device"] == s.id and e["app"] == app and e["stream"] == stream
                                    and e["seq"] <= upto)
        t["acked"] = upto
        self._durable.save()
        for q in [q for q in fl if q <= upto]:
            del fl[q]
        for e in sorted(gone, key=lambda e: e["seq"]):
            self._outcome("acked", Outcome(s.id, app, e["path"], (e["stream"] << 32) | e["seq"],
                                           f.ref if e["seq"] == f.id else E.OK))
        self._pump(s)

    # ----- live messages and requests -----
    def _session(self, device_id: str | None, app: str) -> tuple[_Session, int]:
        s = self._sessions.get(device_id) if device_id else next((x for x in self._sessions.values() if app in x.app2idx), None)
        if not s:
            raise LinkError(E.OFFLINE, "the device isn't connected")
        idx = s.app2idx.get(app)
        if not idx:
            raise LinkError(E.DENIED, f"the device hasn't granted {app} to this host")
        return s, idx

    def send(self, device_id: str | None, app: str, path: str, body=b"") -> int:
        """A live message: raises LinkError(OFFLINE) at once when the device isn't connected. Returns its msg_id."""
        s, idx = self._session(device_id, app)
        self._msg_count = (self._msg_count + 1) & 0xFFFFFFFF
        s.send(Frame(T.MSG, 0, idx, self._msg_count, 0, encode_msg(self._epoch, path, _to_bytes(body))))
        return (self._epoch << 32) | self._msg_count

    async def _ask(self, s: _Session, idx: int, path: str, body: bytes, timeout_ms: int, op_id: int | None) -> Reply:
        """One request on a session: only this session's answer from this app ends it."""
        if not 1 <= timeout_ms <= TIMEOUT_MAX:
            raise ValueError(f"timeout_ms: 1 to {TIMEOUT_MAX}")
        if len(s.pending) >= PENDING_REQUESTS:
            raise LinkError(E.BUSY, "too many requests waiting")
        rid = s.next_req
        s.next_req = (s.next_req + 1) & 0xFFFFFFFF or 1
        if rid in s.pending:
            raise LinkError(E.BUSY, "that request id is still waiting")
        if op_id is None:
            self._msg_count = (self._msg_count + 1) & 0xFFFFFFFF
            op_id = (self._epoch << 32) | self._msg_count
        fut = asyncio.get_running_loop().create_future()
        s.pending[rid] = (idx, fut)
        try:
            s.send(Frame(T.REQ, 0, idx, rid, 0, encode_req(timeout_ms, op_id, path, body)))
            return await asyncio.wait_for(fut, timeout_ms / 1000)
        except asyncio.TimeoutError:
            raise LinkError(E.TIMEOUT, "no reply in time (outcome unknown)") from None
        finally:
            s.pending.pop(rid, None)

    async def request(self, device_id: str | None, app: str, path: str, body=b"", timeout_ms: int = 5000,
                      op_id: int | None = None) -> Reply:
        """A request to the device app; raises LinkError(TIMEOUT) (outcome unknown), OFFLINE or BUSY (too many waiting).
        op_id: the operation's id, what the device app sees as msg_id (None: a new one); the same one when repeating
        something safe to repeat."""
        s, idx = self._session(device_id, app)
        return await self._ask(s, idx, path, _to_bytes(body), timeout_ms, op_id)

    async def device_logs(self, device_id: str | None = None, timeout_ms: int = 5000) -> str:
        """The device's log, redacted (SPEC §5.7 sys/logs): every line it still keeps, read in chunks."""
        s = self._sessions.get(device_id) if device_id else next(iter(self._sessions.values()), None)
        if not s:
            raise LinkError(E.OFFLINE, "the device isn't connected")
        frm, out = 0, b""
        for _ in range(64):
            r = await self._ask(s, 0, "sys/logs", frm.to_bytes(4, "little"), timeout_ms, None)
            if r.status != 0 or len(r.body) < 8:
                if r.status == E.DENIED:
                    raise LinkError(E.DENIED, "the device asks its user first: allow it there, then ask again (10 minutes)")
                raise LinkError(r.status or E.REMOTE, "the device refused sys/logs")
            nxt, total = int.from_bytes(r.body[0:4], "little"), int.from_bytes(r.body[4:8], "little")
            out += r.body[8:]
            if nxt >= total or nxt == frm:
                break
            frm = nxt
        return out.decode("utf-8", "replace")

    async def forget_device(self, device_id: str) -> None:
        """Forgets a device for good: its key is deleted, its session closed, its durable messages dropped, and it's
        refused from then on."""
        rec = next((w for w in self._state["devices"] if fingerprint(bytes.fromhex(w["pub"])) == device_id), None)
        if not rec:
            return
        pub = bytes.fromhex(rec["pub"])
        s = self._sessions.get(device_id)
        if s:
            try:
                s.send(Frame(T.MSG, 0, 0, 0, 0, encode_msg(self._epoch, "sys/forget", b"")))
            except LinkError:
                pass
            s.close("forgotten")
        self._state["devices"] = [w for w in self._state["devices"] if w is not rec]
        self._state["forgotten"].append(hash_(pub).hex())
        self._save_state()
        self._drop_durable(device_id)
        self.log(f"forgot {rec['name']}")

    # ----- pairing (the host connects to the device in pairing mode; §4) -----
    async def pair(self, on_code, address: str | None = None, pick=None, timeout: float = 120.0) -> DeviceInfo:
        """Pairs with a device in pairing mode. on_code(code, device) shows the code where the user sees it and returns
        True (or an awaitable of True) only after they said it matches the device: the library never confirms on its
        own. address: "192.168.1.20:7790"; omitted, the one device in pairing mode on the LAN (pick(found) chooses
        when there are several). Raises PairError when it doesn't pair."""
        if not callable(on_code):
            raise TypeError("pair() needs on_code: show the code and return True only after the user confirms it")
        loop = asyncio.get_running_loop()
        deadline = loop.time() + timeout

        def left(cap: float) -> float:
            return max(0.001, min(cap, deadline - loop.time()))

        target = address
        if not target:
            found = await browse("_figlink-pair._tcp")
            f = found[0] if len(found) == 1 else (await _maybe_await(pick(found)) if found and pick else None)
            if not f:
                raise PairError("more than one device is in pairing mode: give its address" if found else
                                "no device in pairing mode found (Settings › Connected devices › Pair new device), or give its address")
            target = f"{f.address}:{f.port}"
        host_part, _, port_s = target.rpartition(":")
        if not host_part or not port_s.isdigit():
            raise ValueError("address: HOST:PORT")
        reader, writer = await asyncio.wait_for(asyncio.open_connection(host_part.strip("[]"), int(port_s)), left(10))
        sock = writer.get_extra_info("socket")
        if sock is not None:
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        rd = RecordReader(reader)
        ch: Channel | None = None
        kc = None
        hs = None
        reader_task = code_task = None

        def abort(reason: int) -> None:
            try:
                if ch:
                    write_record(writer, ch.seal(bytes([PK.ABORT, reason])))
            except Exception:
                pass
        try:
            write_record(writer, PAIR_PREAMBLE)
            hs = Handshake("XX", True, PAIR_PREAMBLE, self._key)
            write_record(writer, hs.write_message())
            hs.read_message(await rd.next(left(10), HANDSHAKE_RECORD_MAX))
            write_record(writer, hs.write_message())
            pub_w = bytes(hs.rs)
            h = hs.h
            c1, c2, kc = hs.split()
            hs = None
            ch = Channel(c1, c2)
            c = ch

            def send_p(kind: int, body: bytes = b"") -> None:
                write_record(writer, c.seal(bytes([kind]) + body))

            async def next_p(secs: float) -> tuple[int, bytes]:
                pt = c.open(await rd.next(secs))
                if not pt:
                    raise PairError("empty pairing message")
                if pt[0] == PK.ABORT:
                    raise _PairAborted(pt[1] if len(pt) > 1 else AB.DECLINED)
                return pt[0], pt[1:]

            req = _json({"name": self.name, "computer": self.computer,
                         "platform": "macos" if sys.platform == "darwin" else "windows" if sys.platform == "win32" else sys.platform, "port": self.port,
                         "apps": [{"id": a, "caps": o.caps} for a, o in self._apps.items()], "lib": "figlink-py 0.1"})
            if len(req) > 1000:
                raise PairError("too many apps or capabilities to pair (the request is over 1000 bytes)")
            send_p(PK.REQ, req)
            k, b = await next_p(left(10))
            if k != PK.COMMIT or len(b) < 32:
                raise PairError("expected the device's commitment")
            cw = b[:32]
            device_name = "figOS device"
            try:
                wi = json.loads(b[32:].decode())
                if isinstance(wi, dict) and isinstance(wi.get("name"), str):
                    device_name = wi["name"][:47]
            except ValueError:
                pass
            nm = bytes(random_bytes(16))
            send_p(PK.NONCE, nm)
            k, b = await next_p(left(10))
            if k != PK.REVEAL or len(b) != 16:
                raise PairError("expected the device's nonce")
            nw = b
            if not equal(commit_of(h, nw), cw):
                abort(AB.COMMIT)
                raise PairError("the device's nonce doesn't match its commitment")
            code = code_of(h, nm, nw)
            # the device's confirmation may come while the user is still looking at the code: keep reading
            ev = {"device_ok": None, "stored": False, "err": None}
            changed = asyncio.Event()

            async def read_loop() -> None:
                try:
                    while True:
                        kk, bb = await next_p(max(0.001, deadline - loop.time()))
                        if kk == PK.CONFIRM and len(bb) >= 32 and ev["device_ok"] is None:
                            if not equal(bb[:32], mac_of(kc, "W", h, code)):
                                abort(AB.MAC)
                                raise PairError("the device's confirmation doesn't match")
                            granted = []
                            try:
                                g = json.loads(bb[32:].decode())
                                if isinstance(g, dict) and isinstance(g.get("granted"), list):
                                    granted = [x for x in g["granted"] if isinstance(x, str)]
                            except ValueError:
                                pass
                            ev["device_ok"] = granted
                        elif kk == PK.STORED and ev["device_ok"] is not None:
                            ev["stored"] = True
                        else:
                            raise PairError(f"unexpected pairing message {kk}")
                        changed.set()
                except Exception as e:
                    ev["err"] = e
                    changed.set()
            reader_task = loop.create_task(read_loop())

            async def wait_for(cond, by: float) -> None:
                while not cond():
                    if ev["err"]:
                        raise ev["err"]
                    if loop.time() > by:
                        raise PairError("pairing timed out")
                    changed.clear()
                    try:
                        await asyncio.wait_for(changed.wait(), 0.25)
                    except asyncio.TimeoutError:
                        pass

            fp = fingerprint(pub_w)
            code_task = loop.create_task(_maybe_await(on_code(pretty_code(code), PairingDevice(device_name, pretty_fingerprint(fp), target))))
            while not code_task.done():                      # the device may say no (or the time run out) meanwhile
                if ev["err"]:
                    raise ev["err"]
                if loop.time() > deadline:
                    raise PairError("pairing timed out")
                await asyncio.wait({code_task}, timeout=0.25)
            if code_task.result() is not True:
                abort(AB.DECLINED)
                raise PairError("not confirmed on this computer")
            send_p(PK.CONFIRM, mac_of(kc, "H", h, code))
            await wait_for(lambda: ev["device_ok"] is not None, deadline)
            # both confirmed: keep the device as pending (§4.6: the device writes last), tell it, and keep it for good
            # when it says it stored this host (or when it connects within a minute, if that message got lost)
            rec = {"pub": pub_w.hex(), "name": device_name,
                   "pairedAt": datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z"),
                   "granted": ev["device_ok"], "pendingUntil": _now_ms() + PENDING_S * 1000}
            self._state["forgotten"] = [x for x in self._state["forgotten"] if x != hash_(pub_w).hex()]
            self._state["devices"] = [w for w in self._state["devices"] if w["pub"] != rec["pub"]] + [rec]
            self._save_state()
            self._drop_durable(fp)                           # a new pairing: new streams both ways
            send_p(PK.DONE)
            try:
                await wait_for(lambda: ev["stored"], min(deadline, loop.time() + 10))   # a wire step: 10 s (§4.4)
            except Exception:
                # no STORED: the record stays pending for its minute (a session from the device keeps it), then goes
                def drop() -> None:
                    if rec.get("pendingUntil"):
                        self._state["devices"] = [w for w in self._state["devices"] if w is not rec]
                        self._save_state()
                self._timers.append(loop.call_later(PENDING_S, drop))
                raise
            rec.pop("pendingUntil", None)
            self._save_state()
            self.log(f"paired with {device_name} ({pretty_fingerprint(fp)})")
            return self._info(rec)
        except _PairAborted as e:
            raise PairError("declined on the device" if e.reason == AB.DECLINED else f"the device stopped pairing ({e.reason})") from None
        finally:
            for t in (reader_task, code_task):
                if t and not t.done():
                    t.cancel()
            if ch:
                ch.wipe()
            wipe(kc)
            if hs:
                hs.destroy()
            writer.close()
