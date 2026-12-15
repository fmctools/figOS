# The device's side of Link in Python, for tests: the same steps as link/js/test/device.ts (and the firmware,
# components/figos/link/lk_proto.c), so the host's records can be checked against link/vectors byte for byte and the
# Host can be driven over TCP. Not a public API: hosts never play the device.
import asyncio
import json
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
PY = os.path.dirname(HERE)
LINK = os.path.dirname(PY)
VECTORS = os.path.join(LINK, "vectors")
if PY not in sys.path:
    sys.path.insert(0, PY)

from figlink.crypto import equal, public_key, random_bytes  # noqa: E402
from figlink.noise import Handshake  # noqa: E402
from figlink.proto import (PAIR_PREAMBLE, PK, Channel, Frame, code_of, commit_of, decode_frame, encode_frame,  # noqa: E402
                           mac_of, session_preamble)
from figlink.records import RecordReader, write_record  # noqa: E402


def js_json(o) -> bytes:
    """JSON as JavaScript's JSON.stringify writes it."""
    return json.dumps(o, separators=(",", ":"), ensure_ascii=False).encode()


class DevicePairing:
    def __init__(self, key, info: dict, e=None, nw=None):
        self.key, self.info = bytes(key), info
        self.hs = Handshake("XX", False, PAIR_PREAMBLE, key, e=e)
        self.nw = bytes(nw) if nw is not None else bytes(random_bytes(16))
        self.ch = None
        self.code = ""
        self.host_pub = None
        self.request = None
        self.h = self.kc = self.nm = None

    def input(self, rec: bytes) -> list:
        """Feeds a record from the host; returns the records to send back."""
        if not self.hs.done:
            self.hs.read_message(rec)
            if self.hs.done:
                self.h = self.hs.h
                self.host_pub = bytes(self.hs.rs)
                c1, c2, kc = self.hs.split()
                self.ch = Channel(c2, c1)
                self.kc = bytes(kc)
                return []
            return [self.hs.write_message()]
        pt = self.ch.open(rec)
        k, b = pt[0], pt[1:]
        if k == PK.REQ:
            self.request = json.loads(b.decode())
            return [self.send(PK.COMMIT, commit_of(self.h, self.nw) + js_json(self.info))]
        if k == PK.NONCE:
            self.nm = b
            self.code = code_of(self.h, self.nm, self.nw)
            return [self.send(PK.REVEAL, self.nw)]
        if k == PK.CONFIRM:
            if not equal(b, mac_of(self.kc, "H", self.h, self.code)):
                raise ValueError("host MAC")
            return []
        if k == PK.DONE:
            return [self.send(PK.STORED, b"")]
        if k == PK.ABORT:
            raise ValueError(f"host aborted {b[0]}")
        raise ValueError(f"unexpected {k}")

    def allow(self, granted: list) -> bytes:
        return self.send(PK.CONFIRM, mac_of(self.kc, "W", self.h, self.code) + js_json({"granted": granted}))

    def send(self, kind: int, body: bytes) -> bytes:
        return self.ch.seal(bytes([kind]) + body)

    @property
    def pub(self) -> bytes:
        return public_key(self.key)


class DeviceSession:
    def __init__(self, key, host_pub, e=None):
        self.preamble = session_preamble()
        self.hs = Handshake("IK", True, self.preamble, key, rs=host_pub, e=e)
        self.ch = None

    def start(self) -> list:
        return [self.preamble, self.hs.write_message()]

    def finish(self, rec: bytes) -> bytes:
        v = self.hs.read_message(rec)
        c1, c2, _ = self.hs.split()
        self.ch = Channel(c1, c2)
        return v


# ----- over TCP -----
async def pairing_device(key, granted: list, allow: bool = True):
    """A device in pairing mode on a local port; it "allows" these apps once the code is shown.
    Returns (port, future of {code, host_pub, req})."""
    loop = asyncio.get_running_loop()
    done = loop.create_future()
    server = None

    async def handle(reader, writer):
        w = DevicePairing(key, {"name": "figOS-TEST"})
        rd = RecordReader(reader)
        allowed = False
        try:
            first = await rd.next(5)
            assert first == b"figlink-pair\x01", first
            while True:
                r = await rd.next(10)
                for out in w.input(r):
                    write_record(writer, out)
                if w.code and not allowed:
                    allowed = True
                    write_record(writer, w.allow(granted) if allow else w.send(15, bytes([1])))
                if w.host_pub and w.code and not done.done():
                    done.set_result({"code": w.code, "host_pub": w.host_pub, "req": w.request})
        except Exception as e:
            if not done.done():
                done.set_exception(e)
        finally:
            writer.close()
            server.close()

    server = await asyncio.start_server(handle, "127.0.0.1", 0)
    return server.sockets[0].getsockname()[1], done


class DeviceConn:
    """A device session over TCP to a Host, from a paired device key."""

    open_conns: list = []

    def __init__(self, reader, writer, ds: DeviceSession):
        self.reader, self.writer, self.ds = reader, writer, ds
        DeviceConn.open_conns.append(self)
        self.rd = RecordReader(reader)
        self.hello = None

    @classmethod
    async def connect(cls, port, key, host_pub, apps, features=("durable",)):
        reader, writer = await asyncio.open_connection("127.0.0.1", port)
        ds = DeviceSession(key, host_pub)
        d = cls(reader, writer, ds)
        try:
            return await d._start(apps, features)
        except BaseException:
            d.close()
            raise

    async def _start(self, apps, features):
        d, ds, writer = self, self.ds, self.writer
        for r in ds.start():
            write_record(writer, r)
        v = ds.finish(await d.rd.next(3))
        assert v == b"\x01\x00", v
        d.send(Frame(0, payload=js_json({"link": [1, 0], "device": "figOS-TEST", "apps": apps, "features": list(features)})))
        hello = decode_frame(ds.ch.open(await d.rd.next(3)))
        assert hello.type == 0
        d.hello = json.loads(hello.payload)
        return d

    def send(self, f: Frame) -> None:
        write_record(self.writer, self.ds.ch.seal(encode_frame(f)))

    async def _record(self, secs) -> bytes:
        # one read stays pending across a timeout (a cancelled read could lose half a record)
        if getattr(self, "_pending", None) is None:
            self._pending = asyncio.ensure_future(self.rd.next(None))
            self._pending.add_done_callback(lambda t: t.cancelled() or t.exception())   # retrieved: no warning
        done, _ = await asyncio.wait({self._pending}, timeout=secs)
        if not done:
            raise TimeoutError("nothing came")
        t, self._pending = self._pending, None
        return t.result()

    async def next(self, secs=3, skip_ping=True) -> Frame:
        while True:
            f = decode_frame(self.ds.ch.open(await self._record(secs)))
            if skip_ping and f.type == 13 and not f.flags & 1:
                self.send(Frame(13, 1, f.app, f.id))
                continue
            return f

    async def closed(self, secs=3) -> bool:
        """True when the host closes the connection within secs (reading and dropping what comes before)."""
        try:
            while True:
                if not await asyncio.wait_for(self.reader.read(4096), secs):
                    return True
        except (asyncio.TimeoutError, TimeoutError):
            return False
        except (ConnectionError, OSError):
            return True

    def close(self) -> None:
        if getattr(self, "_pending", None) is not None:
            self._pending.cancel()
        self.writer.close()


class LinkTest(unittest.IsolatedAsyncioTestCase):
    """Closes the test's device connections at its end."""

    async def asyncTearDown(self):
        for c in DeviceConn.open_conns:
            c.close()
        DeviceConn.open_conns.clear()
        await asyncio.sleep(0)
