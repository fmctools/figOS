# What a host keeps for durable delivery (link/SPEC.md §5.8) and the receiver's rules. The state is one file in the data
# dir, durable.json (0600), in the same format link/js/src/durable.ts writes, so either library can open the other's:
#   rx      per device and app: the stream S being read and the highest seq H handled (recorded before each ACK)
#   tx      per device and app: the stream this host sends in, the next seq (never reused), the highest acked
#   outbox  the durable messages for devices until acked (or dropped: expired, replaced, revoked, forgotten); body in
#           base64, deadline in milliseconds since 1970 (null: never)
# It is written whole to a temporary file, flushed to disk and renamed over the old one before anything depends on it.
from __future__ import annotations

import json
import os
from dataclasses import dataclass, field

from .crypto import random_bytes
from .proto import FILE_MAX, KIND, NEVER, Durable, E, LinkError


def write_atomic(path: str, data: bytes) -> None:
    """Writes a file so a crash leaves either the old one or the new one: a temporary file, fsync, rename."""
    tmp = f"{path}.tmp"
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    try:
        os.write(fd, data)
        os.fsync(fd)
    finally:
        os.close(fd)
    os.replace(tmp, path)
    try:
        dfd = os.open(os.path.dirname(path) or ".", os.O_RDONLY)
        try:
            os.fsync(dfd)
        finally:
            os.close(dfd)
    except OSError:
        pass


def new_stream() -> int:
    """A random stream id: 32 bits, never 0."""
    while True:
        n = int.from_bytes(random_bytes(4), "big")
        if n:
            return n


def _u32(n) -> bool:
    return isinstance(n, int) and not isinstance(n, bool) and 0 <= n <= 0xFFFFFFFF


class DurableStore:
    def __init__(self, path: str):
        self.path = path
        self.f = {"rx": {}, "tx": {}, "outbox": []}
        if not os.path.exists(path):
            return
        # a file that doesn't parse stops the host: writing over it would forget what was handled (and repeat it)
        with open(path, encoding="utf8") as fh:
            j = json.load(fh)
        for d, apps in (j.get("rx") or {}).items():
            for a, st in (apps or {}).items():
                if isinstance(st, dict) and _u32(st.get("S")) and _u32(st.get("H")):
                    self.f["rx"].setdefault(d, {})[a] = {"S": st["S"], "H": st["H"]}
        for d, apps in (j.get("tx") or {}).items():
            for a, st in (apps or {}).items():
                if (isinstance(st, dict) and _u32(st.get("stream")) and st["stream"] and _u32(st.get("next"))
                        and _u32(st.get("acked"))):
                    self.f["tx"].setdefault(d, {})[a] = {"stream": st["stream"], "next": st["next"], "acked": st["acked"]}
        for e in j.get("outbox") or []:
            if (isinstance(e, dict) and isinstance(e.get("device"), str) and isinstance(e.get("app"), str)
                    and _u32(e.get("stream")) and _u32(e.get("seq")) and isinstance(e.get("path"), str)
                    and isinstance(e.get("body"), str) and (e.get("deadline") is None or isinstance(e["deadline"], (int, float)))
                    and e.get("kind") in (KIND.QUEUE, KIND.LATEST)):
                self.f["outbox"].append(e)

    def snapshot(self) -> str:
        """The state as it is, to put back with restore() when a save after a change fails."""
        return json.dumps(self.f)

    def restore(self, s: str) -> None:
        self.f = json.loads(s)

    def save(self) -> None:
        """Written, flushed to disk and renamed into place: when this returns, a crash can't undo it."""
        write_atomic(self.path, json.dumps(self.f, separators=(",", ":"), ensure_ascii=False).encode())

    def rx(self, device: str, app: str) -> dict:
        return dict(self.f["rx"].get(device, {}).get(app) or {"S": 0, "H": 0})

    def set_rx(self, device: str, app: str, S: int, H: int) -> None:
        self.f["rx"].setdefault(device, {})[app] = {"S": S, "H": H}
        self.save()

    def tx(self, device: str, app: str) -> dict:
        """This host's sending state for a device and app (a new stream when there's none). Not saved here."""
        t = self.f["tx"].get(device, {}).get(app)
        if t:
            return t
        t = {"stream": new_stream(), "next": 1, "acked": 0}
        self.f["tx"].setdefault(device, {})[app] = t
        return t

    def outbox(self, device: str | None = None) -> list[dict]:
        return [e for e in self.f["outbox"] if not device or e["device"] == device]

    def add(self, e: dict) -> None:
        self.f["outbox"].append(e)

    def remove(self, pred) -> list[dict]:
        """Removes entries; returns them. Not saved here."""
        gone = [e for e in self.f["outbox"] if pred(e)]
        if gone:
            self.f["outbox"] = [e for e in self.f["outbox"] if not pred(e)]
        return gone

    def forget(self, device: str) -> list[dict]:
        """Everything about a device (it was forgotten, or paired again: its streams start over)."""
        self.f["rx"].pop(device, None)
        self.f["tx"].pop(device, None)
        gone = self.remove(lambda e: e["device"] == device)
        self.save()
        return gone

    def revoke(self, device: str, app: str) -> list[dict]:
        """An app the device no longer grants: its queued messages are dropped, and a later grant starts a new stream."""
        gone = self.remove(lambda e: e["device"] == device and e["app"] == app)
        self.f["tx"].get(device, {}).pop(app, None)
        self.f["rx"].get(device, {}).pop(app, None)
        self.save()
        return gone


# ----- §5.8's receiver, for one (peer, app) -----
@dataclass
class Step:
    """What the receiver does with a durable frame: "ack" now (a resend, expired, too big), or "deliver" to the app
    and then ack. `record`: H changed, so the state goes to disk before the ACK."""
    action: str
    seq: int
    stream: int
    ref: int = 0
    record: bool = False
    path: str = ""
    body: bytes = b""
    kind: int = KIND.QUEUE
    deadline: float | None = None
    file: bool = False
    meta: bytes | None = None


@dataclass
class _Partial:
    seq: int
    path: str
    total: int
    meta: bytes
    kind: int
    deadline: float | None
    parts: list = field(default_factory=list)
    got: int = 0


class Receiver:
    """The stream S being read and the highest seq H handled in it (kept on disk by the host), and the file being
    assembled in the current session. take() applies rules 1–4 of §5.8 to one frame; it raises LinkError(BAD_FRAME)
    for a chunk at an offset it doesn't expect (the session closes)."""

    def __init__(self, S: int = 0, H: int = 0):
        self.S, self.H = S, H
        self.file: _Partial | None = None
        self.owner = None                # the session the partial file belongs to

    def take(self, seq: int, d: Durable, now: float, clock_valid: bool = True, max_file: int = FILE_MAX, mono: float | None = None) -> Step | None:
        chunk = d.file
        if d.stream != self.S:                                       # 1. the sender started again
            self.S, self.H = d.stream, 0
            self.file = None
        if self.file is not None:                                    # a file in progress takes only its next chunk
            pf = self.file
            if chunk is None or seq != pf.seq or chunk.offset != pf.got or chunk.total != pf.total:
                raise LinkError(E.BAD_FRAME, "a durable frame inside a file, or a chunk at an offset not expected")
            pf.parts.append(d.body)
            pf.got += len(d.body)
            if pf.got < pf.total:
                return None
            self.file = None
            return Step("deliver", seq, self.S, path=pf.path, body=b"".join(pf.parts), kind=pf.kind,
                        deadline=pf.deadline, file=True, meta=pf.meta)
        if seq <= self.H:                                            # 2. a resend after a lost ACK
            if chunk is not None and chunk.offset != 0:
                return None
            return Step("ack", self.H, self.S)
        if chunk is not None and chunk.offset != 0:
            raise LinkError(E.BAD_FRAME, "a file chunk at an offset not expected")
        if d.left == 0 or (d.expires and clock_valid and now > d.expires):   # 3. expired
            self.H = seq
            return Step("ack", seq, self.S, ref=E.EXPIRED, record=True)
        deadline = None if d.left == NEVER else (now if mono is None else mono) + d.left   # the clock that doesn't jump
        if chunk is not None:
            if chunk.total > max_file:                               # refused at its first chunk; the rest ignored (2.)
                self.H = seq
                return Step("ack", seq, self.S, ref=E.TOO_BIG, record=True)
            if len(d.body) < chunk.total:
                self.file = _Partial(seq, d.path, chunk.total, chunk.meta, d.kind, deadline, [d.body], len(d.body))
                return None
            return Step("deliver", seq, self.S, path=d.path, body=d.body, kind=d.kind, deadline=deadline, file=True,
                        meta=chunk.meta)
        return Step("deliver", seq, self.S, path=d.path, body=d.body, kind=d.kind, deadline=deadline)   # 4.

    def handled(self, seq: int) -> None:
        self.H = seq


