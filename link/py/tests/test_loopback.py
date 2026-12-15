# A whole exchange over real TCP on 127.0.0.1: the library's Host against the Python device (tests/device.py):
# pairing with the code, a session, HELLO, requests both ways, a message, refusals, forget (as link/js/test/
# loopback.test.ts).
import asyncio
import os
import tempfile
import unittest

from device import DeviceConn, LinkTest, pairing_device
from figlink import Errors as E, Host, LinkError, PairError
from figlink.proto import T, Frame, decode_msg, decode_req, encode_frame, encode_msg, encode_req, fingerprint
from figlink.records import write_record


async def new_host(name="Test host", data_dir=None, **serve):
    h = await Host.open(app_id="test.host", name=name, key_store="file", data_dir=data_dir or tempfile.mkdtemp(prefix="figlink-"),
                        advertise=False)
    got = asyncio.Queue()

    def on_request(r):
        if r.path != "ping":
            raise LinkError(E.UNKNOWN_PATH)
        return {"pong": r.json()["n"]}
    opts = dict(caps=["hello.ping"], on_request=on_request, on_message=lambda m: got.put_nowait(m))
    opts.update(serve)
    h.serve("hello", **opts)
    h.got = got
    await h.start()
    return h


async def paired(host, granted=("hello",)):
    """Pairs a new device key with host; returns (key, host_pub, info)."""
    key = os.urandom(32)
    port, done = await pairing_device(key, list(granted))
    info = await host.pair(address=f"127.0.0.1:{port}", on_code=lambda code, d: True)
    w = await done
    return key, w["host_pub"], info


class Loopback(LinkTest):
    async def test_pair_session_requests_message_forget(self):
        host = await new_host()
        key = os.urandom(32)
        port, done = await pairing_device(key, ["hello"])
        shown = []
        info = await host.pair(address=f"127.0.0.1:{port}", on_code=lambda code, d: shown.append(code) or True)
        w = await done
        self.assertEqual(shown[0].replace(" ", ""), w["code"])
        self.assertEqual(info.granted, ["hello"])
        self.assertEqual(fingerprint(w["host_pub"]), host.fingerprint)
        self.assertEqual(w["req"]["apps"], [{"id": "hello", "caps": ["hello.ping"]}])
        self.assertEqual(w["req"]["port"], host.port)

        s = await DeviceConn.connect(host.port, key, w["host_pub"], [{"id": "hello", "i": 1}])
        self.assertEqual(s.hello["serves"], [{"id": "hello", "caps": ["hello.ping"], "v": 1}])
        self.assertIn("durable", s.hello["features"])
        # device → host request
        s.send(Frame(T.REQ, app=1, id=7, payload=encode_req(1000, 7, "ping", b'{"n":5}')))
        rsp = await s.next()
        self.assertEqual((rsp.type, rsp.id, rsp.ref), (T.RSP, 7, E.OK))
        self.assertEqual(rsp.payload, b'{"pong":5}')
        # unknown path
        s.send(Frame(T.REQ, app=1, id=8, payload=encode_req(1000, 8, "nope", b"")))
        self.assertEqual((await s.next()).ref, E.UNKNOWN_PATH)
        # an app index the device never named
        s.send(Frame(T.REQ, app=9, id=9, payload=encode_req(1000, 9, "x", b"")))
        self.assertEqual((await s.next()).ref, E.UNKNOWN_APP)
        # no time left: never handled
        s.send(Frame(T.REQ, app=1, id=10, payload=encode_req(0, 10, "ping", b'{"n":1}')))
        self.assertEqual((await s.next()).ref, E.EXPIRED)
        # a message to the host
        s.send(Frame(T.MSG, app=1, id=3, payload=encode_msg(9, "note/add", b"hi")))
        m = await asyncio.wait_for(host.got.get(), 3)
        self.assertEqual((m.path, m.text(), m.msg_id, m.durable), ("note/add", "hi", (9 << 32) | 3, False))
        # host → device request, answered by the device
        p = asyncio.ensure_future(host.request(info.id, "hello", "time", "", timeout_ms=2000))
        q = await s.next()
        self.assertEqual(q.type, T.REQ)
        self.assertEqual(decode_req(q.payload)[2], "time")
        s.send(Frame(T.RSP, app=1, id=q.id, payload=b"12:00"))
        self.assertEqual((await p).text(), "12:00")
        # a request nobody answers: TIMEOUT (outcome unknown)
        with self.assertRaises(LinkError) as cm:
            await host.request(info.id, "hello", "slow", timeout_ms=200)
        self.assertEqual(cm.exception.code, E.TIMEOUT)
        await s.next()                                   # (the request it sent)
        # host → device message
        host.send(info.id, "hello", "time/now", "12:01")
        self.assertEqual(decode_msg((await s.next()).payload)[1], "time/now")
        # an app the device didn't grant
        with self.assertRaises(LinkError) as cm:
            host.send(info.id, "notes", "x")
        self.assertEqual(cm.exception.code, E.DENIED)
        # PING
        s.send(Frame(T.PING, id=42))
        pong = await s.next(skip_ping=False)
        self.assertEqual((pong.type, pong.flags, pong.id), (T.PING, 1, 42))
        self.assertTrue(host.connected(info.id))
        # forget: the host tells the device and refuses it from then on
        await host.forget_device(info.id)
        self.assertEqual(decode_msg((await s.next()).payload)[1], "sys/forget")
        self.assertFalse(host.connected(info.id))
        self.assertEqual(host.devices(), [])
        with self.assertRaises(Exception):
            await DeviceConn.connect(host.port, key, w["host_pub"], [])
        await host.close()
        # and after a restart, from devices.json
        host2 = await Host.open(app_id="test.host", name="Test host", key_store="file", data_dir=host.data_dir, advertise=False)
        host2.serve("hello")
        await host2.start()
        with self.assertRaises(Exception):
            await DeviceConn.connect(host2.port, key, w["host_pub"], [])
        await host2.close()

    async def test_unknown_device_refused(self):
        host = await new_host()
        with self.assertRaises(Exception):
            await DeviceConn.connect(host.port, os.urandom(32), host.pub, [])
        await host.close()

    async def test_device_says_no(self):
        host = await new_host()
        port, _ = await pairing_device(os.urandom(32), [], allow=False)
        with self.assertRaisesRegex(PairError, "declined on the device"):
            await host.pair(address=f"127.0.0.1:{port}", on_code=lambda c, d: True)
        self.assertEqual(host.devices(), [])
        await host.close()

    async def test_host_says_no(self):
        host = await new_host()
        port, _ = await pairing_device(os.urandom(32), ["hello"])

        async def no(code, d):
            return False
        with self.assertRaisesRegex(PairError, "not confirmed"):
            await host.pair(address=f"127.0.0.1:{port}", on_code=no)
        self.assertEqual(host.devices(), [])
        await host.close()

    async def test_only_true_confirms(self):
        host = await new_host()
        port, _ = await pairing_device(os.urandom(32), ["hello"])
        with self.assertRaisesRegex(PairError, "not confirmed"):
            await host.pair(address=f"127.0.0.1:{port}", on_code=lambda c, d: "yes")
        await host.close()

    async def test_pair_needs_on_code(self):
        host = await new_host()
        with self.assertRaisesRegex(TypeError, "on_code"):
            await host.pair(on_code=None)
        await host.close()

    async def test_frame_before_hello_and_bad_record_close(self):
        host = await new_host()
        key, hpub, _ = await paired(host)
        from device import DeviceSession
        from figlink.records import RecordReader
        reader, writer = await asyncio.open_connection("127.0.0.1", host.port)
        ds = DeviceSession(key, hpub)
        for r in ds.start():
            write_record(writer, r)
        ds.finish(await RecordReader(reader).next(3))
        write_record(writer, ds.ch.seal(encode_frame(Frame(T.PING, id=1))))
        self.assertEqual(await asyncio.wait_for(reader.read(100), 3), b"")
        writer.close()
        # a tampered record after HELLO
        s = await DeviceConn.connect(host.port, key, hpub, [{"id": "hello", "i": 1}])
        rec = bytearray(s.ds.ch.seal(encode_frame(Frame(T.PING, id=1))))
        rec[3] ^= 1
        write_record(s.writer, bytes(rec))
        self.assertTrue(await s.closed())
        await host.close()

    async def test_after_a_bad_record_nothing_more_is_read(self):
        host = await new_host()
        key, hpub, _ = await paired(host)
        s = await DeviceConn.connect(host.port, key, hpub, [{"id": "hello", "i": 1}])
        plain = encode_frame(Frame(T.MSG, app=1, id=1, payload=encode_msg(1, "forged", b"x")))
        rec = lambda b: len(b).to_bytes(2, "big") + b  # noqa: E731
        s.writer.write(rec(bytes([7]) * 40) + rec(plain))
        self.assertTrue(await s.closed())
        await asyncio.sleep(0.05)
        self.assertTrue(host.got.empty())
        await host.close()

    async def test_flood_during_handshake_closes(self):
        host = await new_host()
        reader, writer = await asyncio.open_connection("127.0.0.1", host.port)
        writer.write(bytes([0, 1, 0]) * 64)
        self.assertEqual(await asyncio.wait_for(reader.read(100), 3), b"")
        writer.close()
        await host.close()

    async def test_oversized_record_closes(self):
        host = await new_host()
        key, hpub, _ = await paired(host)
        s = await DeviceConn.connect(host.port, key, hpub, [{"id": "hello", "i": 1}])
        s.writer.write((4125).to_bytes(2, "big") + bytes(4125))
        self.assertTrue(await s.closed())
        await host.close()

    async def test_requests_are_bounded(self):
        release = asyncio.Event()

        async def slow(r):
            await release.wait()
            return "done"
        host = await new_host(on_request=slow)
        key, hpub, _ = await paired(host)
        s = await DeviceConn.connect(host.port, key, hpub, [{"id": "hello", "i": 1}])
        for i in range(9):
            s.send(Frame(T.REQ, app=1, id=100 + i, payload=encode_req(5000, i, "work", b"")))
        busy = await s.next()
        self.assertEqual((busy.id, busy.ref), (108, E.BUSY))
        release.set()
        oks = {(await s.next()).id for _ in range(8)}
        self.assertEqual(oks, set(range(100, 108)))
        await host.close()

    async def test_answers_timeouts_and_operation_ids(self):
        seen = []

        def on_request(r):
            seen.append(r.msg_id)
            self.assertGreater(r.left_ms(), 0)
            return "ok"
        host = await new_host(on_request=on_request)
        key, hpub, info = await paired(host)
        s = await DeviceConn.connect(host.port, key, hpub, [{"id": "hello", "i": 1}, {"id": "other", "i": 2}])
        # an answer counts only for its own app and id
        p = asyncio.ensure_future(host.request(info.id, "hello", "time", "", timeout_ms=3000))
        q = await s.next()
        s.send(Frame(T.RSP, app=2, id=q.id, payload=b"from the wrong app"))
        s.send(Frame(T.RSP, app=1, id=q.id + 1, payload=b"the wrong id"))
        s.send(Frame(T.RSP, app=1, id=q.id, payload=b"right"))
        self.assertEqual((await p).body, b"right")
        # an ERR ends a request at once
        p = asyncio.ensure_future(host.request(info.id, "hello", "time", "", timeout_ms=3000))
        q = await s.next()
        s.send(Frame(T.ERR, app=1, id=q.id, ref=E.UNKNOWN_APP))
        with self.assertRaises(LinkError) as c:
            await p
        self.assertEqual(c.exception.code, E.UNKNOWN_APP)
        # timeouts, both ways
        for t in (0, 60_001):
            with self.assertRaises(ValueError):
                await host.request(info.id, "hello", "x", "", timeout_ms=t)
            s.send(Frame(T.REQ, app=1, id=30, payload=encode_req(t, 1, "ping", b"")))
            self.assertEqual((await s.next()).ref, E.EXPIRED)
        self.assertEqual(seen, [])
        # the sender's operation id, kept; a host's own: new, or the caller's
        s.send(Frame(T.REQ, app=1, id=31, payload=encode_req(60_000, 0x1234567890ABCDEF, "ping", b"")))
        self.assertEqual((await s.next()).ref, E.OK)
        self.assertEqual(seen, [0x1234567890ABCDEF])
        p = asyncio.ensure_future(host.request(info.id, "hello", "a", "", timeout_ms=50, op_id=77))
        self.assertEqual(decode_req((await s.next()).payload)[1], 77)
        with self.assertRaises(LinkError):
            await p
        # requests waiting are bounded
        ps = [asyncio.ensure_future(host.request(info.id, "hello", "w", "", timeout_ms=100)) for _ in range(65)]
        rs = await asyncio.gather(*ps, return_exceptions=True)
        self.assertEqual(sum(isinstance(r, LinkError) and r.code == E.BUSY for r in rs), 1)
        await host.close()


if __name__ == "__main__":
    unittest.main()
