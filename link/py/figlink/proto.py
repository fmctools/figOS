# figOS Link's wire format (link/SPEC.md): preambles, frames, MSG/REQ payloads, durable messages and ACKs (§5.8), the
# pairing values, and the transport channel with Rekey. Byte for byte what link/js/src/proto.ts writes.
from __future__ import annotations

import re
import struct
from dataclasses import dataclass, field

from .crypto import hash_, mac
from .noise import CipherState

VERSION = (1, 0)
PAYLOAD_MAX = 4096
FRAME_HDR = 12
RECORD_MAX = FRAME_HDR + PAYLOAD_MAX + 16      # 4,124 (§3.1)
HANDSHAKE_RECORD_MAX = 256
PATH_MAX = 47
REKEY_EVERY = 10000


class T:
    """Frame types (§5.2)."""
    HELLO, MSG, ACK, REQ, RSP, ITEMS, CURSOR = 0, 1, 2, 3, 4, 5, 6
    CHAN_OPEN, CHAN_ACCEPT, CHAN_DATA, CHAN_CREDIT, CHAN_CLOSE, ERR, PING = 7, 8, 9, 10, 11, 12, 13


FLAG_PONG = 0x01
FLAG_DURABLE = 0x02            # MSG: a durable message (§5.8)
FLAG_FILE = 0x04               # MSG: a file chunk


class KIND:
    QUEUE, LATEST = 1, 2


NEVER = 0xFFFFFFFF             # `left` of a message that never expires
FILE_MAX = 1024 * 1024         # a file's length, at most (§5.8)
META_MAX = 512


class Errors:
    """Error codes: RSP's status, ERR's code, an ACK's outcome (§5.6)."""
    OK, DENIED, OFFLINE, NO_HOST, TIMEOUT, FULL, TOO_BIG, BUSY, EXPIRED = 0, 1, 2, 3, 4, 5, 6, 7, 8
    REMOTE, UNKNOWN_APP, UNKNOWN_PATH, BAD_FRAME, VERSION = 9, 10, 11, 12, 13


E = Errors
E_NAMES = {v: k for k, v in vars(Errors).items() if not k.startswith("_")}


class PK:
    """Pairing message kinds (§4.3)."""
    REQ, COMMIT, NONCE, REVEAL, CONFIRM, DONE, STORED, ABORT = 1, 2, 3, 4, 5, 6, 7, 15


class AB:
    """ABORT reasons."""
    DECLINED, TIMEOUT, COMMIT, BAD, BUSY, MAC = 1, 2, 3, 4, 5, 6


class LinkError(Exception):
    """A Link outcome code (Errors.*) with an optional text."""

    def __init__(self, code: int, message: str | None = None):
        super().__init__(message or E_NAMES.get(code, f"error {code}"))
        self.code = code

    @property
    def message(self) -> str:
        return str(self)


@dataclass
class Frame:
    type: int
    flags: int = 0
    app: int = 0
    id: int = 0
    ref: int = 0
    payload: bytes = b""


_HDR = struct.Struct(">BBBBIHH")


def encode_frame(f: Frame) -> bytes:
    if len(f.payload) > PAYLOAD_MAX:
        raise LinkError(E.TOO_BIG)
    return _HDR.pack((1 << 4) | f.type, f.flags, f.app, 0, f.id & 0xFFFFFFFF, f.ref, len(f.payload)) + bytes(f.payload)


def decode_frame(b) -> Frame:
    """Raises LinkError(BAD_FRAME) on a malformed frame (fatal: close the session)."""
    b = bytes(b)
    if len(b) < FRAME_HDR or len(b) > FRAME_HDR + PAYLOAD_MAX:
        raise LinkError(E.BAD_FRAME, "frame length")
    v, flags, app, _res, fid, ref, ln = _HDR.unpack_from(b)
    if v >> 4 != 1:
        raise LinkError(E.BAD_FRAME, "frame version")
    if ln != len(b) - FRAME_HDR:
        raise LinkError(E.BAD_FRAME, "frame length field")
    return Frame(v & 15, flags, app, fid, ref, b[FRAME_HDR:])


_PATH_RE = re.compile(r"[a-z0-9._/\-]+")


def path_ok(p: str) -> bool:
    """1…47 bytes of a-z 0-9 . _ - in segments separated by single '/', none empty, none "." or ".."."""
    return (isinstance(p, str) and 1 <= len(p) <= PATH_MAX and _PATH_RE.fullmatch(p) is not None
            and all(s not in ("", ".", "..") for s in p.split("/")))


def _path_body(head: bytes, path: str, body: bytes) -> bytes:
    if not path_ok(path):
        raise LinkError(E.BAD_FRAME, f"bad path {path!r}")
    p = path.encode()
    out = head + bytes([len(p)]) + p + bytes(body)
    if len(out) > PAYLOAD_MAX:
        raise LinkError(E.TOO_BIG)
    return out


def _parse_path_body(b: bytes, at: int) -> tuple[str, bytes]:
    if len(b) < at + 1:
        raise LinkError(E.BAD_FRAME, "short payload")
    pl = b[at]
    if pl < 1 or pl > PATH_MAX or len(b) < at + 1 + pl:
        raise LinkError(E.BAD_FRAME, "bad path length")
    try:
        path = b[at + 1:at + 1 + pl].decode()
    except UnicodeDecodeError:
        raise LinkError(E.BAD_FRAME, "bad path") from None
    if not path_ok(path):
        raise LinkError(E.BAD_FRAME, "bad path")
    return path, b[at + 1 + pl:]


def u32(n: int) -> bytes:
    return struct.pack(">I", n & 0xFFFFFFFF)


def encode_msg(id_hi: int, path: str, body: bytes) -> bytes:
    return _path_body(u32(id_hi), path, body)


def decode_msg(b) -> tuple[int, str, bytes]:
    """(id_hi, path, body)."""
    b = bytes(b)
    if len(b) < 4:
        raise LinkError(E.BAD_FRAME, "short MSG")
    path, body = _parse_path_body(b, 4)
    return struct.unpack_from(">I", b)[0], path, body


def encode_req(timeout_ms: int, op: int, path: str, body: bytes) -> bytes:
    """A request: its timeout, the sender's operation id (the same when the sender repeats the operation), path, body."""
    return _path_body(u32(timeout_ms) + struct.pack(">Q", op & 0xFFFFFFFFFFFFFFFF), path, body)


def decode_req(b) -> tuple[int, int, str, bytes]:
    """(timeout_ms, op, path, body)."""
    b = bytes(b)
    if len(b) < 12:
        raise LinkError(E.BAD_FRAME, "short REQ")
    path, body = _parse_path_body(b, 12)
    t, op = struct.unpack_from(">IQ", b)
    return t, op, path, body


# ----- durable messages and files (§5.8) -----
@dataclass
class FileChunk:
    total: int
    offset: int
    meta: bytes = b""


@dataclass
class Durable:
    stream: int
    kind: int
    expires: int
    left: int
    path: str
    body: bytes
    file: FileChunk | None = field(default=None)


def encode_durable(d: Durable) -> bytes:
    """A durable MSG's payload (a file chunk when d.file is set)."""
    if not path_ok(d.path):
        raise LinkError(E.BAD_FRAME, f"bad path {d.path!r}")
    p = d.path.encode()
    head = u32(d.stream) + bytes([d.kind]) + u32(d.expires) + u32(d.left) + bytes([len(p)]) + p
    if d.file is not None:
        out = head + u32(d.file.total) + u32(d.file.offset) + struct.pack(">H", len(d.file.meta)) + bytes(d.file.meta) + bytes(d.body)
    else:
        out = head + bytes(d.body)
    if len(out) > PAYLOAD_MAX:
        raise LinkError(E.TOO_BIG)
    return out


def decode_durable(b, file: bool) -> Durable:
    """Parses a durable MSG's payload; raises LinkError(BAD_FRAME) when malformed."""
    b = bytes(b)
    if len(b) < 14:
        raise LinkError(E.BAD_FRAME, "short durable MSG")
    stream, kind, expires, left = struct.unpack_from(">IBII", b)
    if not stream or kind not in (KIND.QUEUE, KIND.LATEST) or (left == NEVER and kind != KIND.QUEUE):
        raise LinkError(E.BAD_FRAME, "durable header")
    path, body = _parse_path_body(b, 13)
    if not file:
        return Durable(stream, kind, expires, left, path, body)
    if len(body) < 10:
        raise LinkError(E.BAD_FRAME, "short file chunk")
    total, offset, ml = struct.unpack_from(">IIH", body)
    if (not total or total > FILE_MAX or ml > META_MAX or (ml and offset) or len(body) < 10 + ml + 1
            or offset + len(body) - 10 - ml > total):
        raise LinkError(E.BAD_FRAME, "file chunk")
    return Durable(stream, kind, expires, left, path, body[10 + ml:], FileChunk(total, offset, body[10:10 + ml]))


def encode_ack(stream: int) -> bytes:
    return u32(stream)


def decode_ack(b) -> int:
    if len(b) < 4:
        raise LinkError(E.BAD_FRAME, "short ACK")
    return struct.unpack_from(">I", bytes(b))[0]


def fingerprint(pub) -> str:
    """The first 8 bytes of SHA-256(public key), as 16 upper-case hex digits."""
    return hash_(pub)[:8].hex().upper()


def pretty_fingerprint(fp: str) -> str:
    return " ".join(fp[i:i + 4] for i in range(0, len(fp), 4))


# ----- preambles (the prologues) -----
PAIR_PREAMBLE = b"figlink-pair\x01"


def session_preamble(kind: int = 1, versions=(VERSION,)) -> bytes:
    return b"figlink" + bytes([kind, len(versions)]) + b"".join(bytes([a, b]) for a, b in versions)


def parse_session_preamble(b) -> tuple[int, list[tuple[int, int]]] | None:
    """(kind, versions) of a session preamble; None when it isn't one."""
    b = bytes(b)
    if len(b) < 9 or b[:7] != b"figlink":
        return None
    n = b[8]
    if n < 1 or len(b) != 9 + 2 * n:
        return None
    return b[7], [(b[9 + 2 * i], b[10 + 2 * i]) for i in range(n)]


# ----- pairing values (§4.5) -----
def commit_of(h, nw) -> bytes:
    return hash_(b"figlink-commit", h, nw)


def code_of(h, nm, nw) -> str:
    v = hash_(b"figlink-sas", h, nm, nw)
    return f"{int.from_bytes(v[:4], 'big') % 1000000:06d}"


def mac_of(kc, role: str, h, code: str) -> bytes:
    return mac(kc, b"figlink-confirm", role.encode(), h, code.encode())


def pretty_code(c: str) -> str:
    return f"{c[:3]} {c[3:]}"


class Channel:
    """A transport cipher pair with §5.4's rekeying (before message 10,000, 20,000, … in each direction)."""

    def __init__(self, tx: CipherState, rx: CipherState):
        self.tx, self.rx = tx, rx

    def seal(self, pt) -> bytes:
        if self.tx.n and self.tx.n % REKEY_EVERY == 0:
            self.tx.rekey()
        return self.tx.encrypt(pt)

    def open(self, ct) -> bytes:
        if self.rx.n and self.rx.n % REKEY_EVERY == 0:
            self.rx.rekey()
        return self.rx.decrypt(ct)

    def wipe(self) -> None:
        self.tx.wipe()
        self.rx.wipe()
