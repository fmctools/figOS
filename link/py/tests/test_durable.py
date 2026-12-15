# Durable messages and files (SPEC §5.8) over real TCP: the Python device stand-in against the Host. Device → host:
# acked, deduplicated across a dropped session and a host restart, expired ones not delivered, a busy handler, a file in
# chunks, a file too big. Host → device: queued while away and sent in order, LATEST replacing, TTL, the window,
# resends after a reconnect, a restart keeping the outbox, forget and revoke dropping it.
import asyncio
import json
import os
import tempfile
import time
import unittest

from device import DeviceConn, LinkTest, pairing_device
from figlink import Errors as E, Host, LinkError
from figlink.proto import (FLAG_DURABLE, FLAG_FILE, KIND, NEVER, T, Durable, FileChunk, Frame, decode_ack,
                           decode_durable, encode_ack, encode_durable)

APPS = [{"id": "hello", "i": 1}]
S1, S2 = 0x0A0B0C0D, 0x77665544


def dmsg(seq, path, body, stream=S1, left=NEVER, expires=0, kind=KIND.QUEUE) -> Frame:
    return Frame(T.MSG, FLAG_DURABLE, 1, seq, 0, encode_durable(Durable(stream, kind, expires, left, path, body)))


def dchunk(seq, path, data, total, offset, meta=b"", stream=S1) -> Frame:
    return Frame(T.MSG, FLAG_DURABLE | FLAG_FILE, 1, seq, 0,
                 encode_durable(Durable(stream, KIND.QUEUE, 0, NEVER, path, data, FileChunk(total, offset, meta))))


class Env:
    """A host in a temporary data dir, paired with a device key; reopened in place for a restart."""

    def __init__(self):
        self.dir = tempfile.mkdtemp(prefix="figlink-durable-")
        self.got: list = []
        self.events: list = []
        self.busy_once = set()
        self.max_file = 1024 * 1024

    async def open(self):
        self.host = await Host.open(app_id="test.durable", name="Durable host", key_store="file", data_dir=self.dir,
                                    advertise=False)

        async def on_message(m):
            if m.path in self.busy_once:
                self.busy_once.discard(m.path)
                raise LinkError(E.BUSY)
            if m.path == "refuse":
                raise LinkError(E.UNKNOWN_PATH)
            await asyncio.sleep(0)
            self.got.append(m)
        self.host.serve("hello", on_message=on_message, max_file_bytes=self.max_file,
                        on_acked=lambda o: self.events.append(("acked", o.msg_id & 0xFFFFFFFF, o.status)),
                        on_expired=lambda o: self.events.append(("expired", o.msg_id & 0xFFFFFFFF, o.unknown)))
        await self.host.start()
        return self.host

    async def pair(self):
        self.key = os.urandom(32)
        port, done = await pairing_device(self.key, ["hello"])
        self.info = await self.host.pair(address=f"127.0.0.1:{port}", on_code=lambda c, d: True)
        self.hpub = (await done)["host_pub"]

    async def device(self, features=("durable",), apps=APPS) -> DeviceConn:
        return await DeviceConn.connect(self.host.port, self.key, self.hpub, apps, features)


async def acks(d: DeviceConn, n: int) -> list:
    out = []
    while len(out) < n:
        f = await d.next()
        if f.type == T.ACK:
            out.append((f.id, f.ref, decode_ack(f.payload)))
    return out


async def nothing(d: DeviceConn, secs=0.3) -> bool:
    try:
        f = await d.next(secs)
    except Exception:
        return True
    raise AssertionError(f"expected nothing, got {f}")


async def durables(d: DeviceConn, n: int) -> list:
    out = []
    while len(out) < n:
        f = await d.next()
        if f.type == T.MSG and f.flags & FLAG_DURABLE:
            out.append((f.id, decode_durable(f.payload, False)))
    return out


class DeviceToHost(LinkTest):
    async def test_acked_deduped_across_drop_and_restart(self):
        env = Env()
        host = await env.open()
        await env.pair()
        d = await env.device()
        for seq in (1, 2, 3):
            d.send(dmsg(seq, "note/add", f"n{seq}".encode()))
        self.assertEqual(await acks(d, 3), [(1, 0, S1), (2, 0, S1), (3, 0, S1)])
        self.assertEqual([m.text() for m in env.got], ["n1", "n2", "n3"])
        m = env.got[0]
        self.assertEqual((m.durable, m.kind, m.msg_id, m.deadline, m.file), (True, "queue", (S1 << 32) | 1, None, False))
        # the ACKs for 2 and 3 got lost: the device sends them again in a new session
        d.close()
        d = await env.device()
        d.send(dmsg(2, "note/add", b"n2"))
        d.send(dmsg(3, "note/add", b"n3"))
        d.send(dmsg(4, "note/add", b"n4", left=600))
        self.assertEqual(await acks(d, 3), [(3, 0, S1), (3, 0, S1), (4, 0, S1)])
        self.assertEqual([m.text() for m in env.got], ["n1", "n2", "n3", "n4"])
        self.assertAlmostEqual(env.got[-1].left_ms(), 600_000, delta=5000)
        # the host restarts: the mark comes back from disk
        d.close()
        await host.close()
        with open(os.path.join(env.dir, "durable.json")) as f:
            self.assertEqual(json.load(f)["rx"][env.info.id]["hello"], {"S": S1, "H": 4})
        host = await env.open()
        d = await env.device()
        d.send(dmsg(4, "note/add", b"n4"))
        d.send(dmsg(5, "note/add", b"n5"))
        self.assertEqual(await acks(d, 2), [(4, 0, S1), (5, 0, S1)])
        self.assertEqual([m.text() for m in env.got][-2:], ["n4", "n5"])
        # expired: no time left, or past its UTC deadline; then a refusal for good; then a new stream starts over
        d.send(dmsg(6, "note/add", b"late", left=0))
        d.send(dmsg(7, "note/add", b"late", left=100, expires=int(time.time()) - 10))
        d.send(dmsg(8, "refuse", b"x"))
        d.send(dmsg(1, "note/add", b"again", stream=S2))
        self.assertEqual(await acks(d, 4), [(6, E.EXPIRED, S1), (7, E.EXPIRED, S1), (8, E.UNKNOWN_PATH, S1), (1, 0, S2)])
        self.assertEqual([m.text() for m in env.got][-1:], ["again"])
        self.assertEqual(len(env.got), 6)
        await host.close()

    async def test_busy_is_not_acked_and_comes_again(self):
        env = Env()
        await env.open()
        await env.pair()
        env.busy_once.add("note/busy")
        d = await env.device()
        d.send(dmsg(1, "note/busy", b"b"))
        d.send(dmsg(2, "note/add", b"after"))
        self.assertTrue(await d.closed())                    # no ACK; nothing after it handled in that session
        self.assertEqual(env.got, [])
        d = await env.device()
        d.send(dmsg(1, "note/busy", b"b"))
        d.send(dmsg(2, "note/add", b"after"))
        self.assertEqual(await acks(d, 2), [(1, 0, S1), (2, 0, S1)])
        self.assertEqual([m.text() for m in env.got], ["b", "after"])
        await env.host.close()

    async def test_without_the_feature_a_durable_frame_closes(self):
        env = Env()
        await env.open()
        await env.pair()
        d = await env.device(features=())
        d.send(dmsg(1, "note/add", b"x"))
        self.assertTrue(await d.closed())
        await env.host.close()

    async def test_files(self):
        env = Env()
        env.max_file = 64 * 1024
        await env.open()
        await env.pair()
        d = await env.device()
        data = os.urandom(10_000)
        meta = b'{"name":"memo.m4a"}'
        # a partial file is dropped at the session's end; the device sends it again from 0
        d.send(dchunk(1, "note/voice", data[:4000], len(data), 0, meta))
        await nothing(d)
        d.close()
        d = await env.device()
        for off in range(0, len(data), 4000):
            d.send(dchunk(1, "note/voice", data[off:off + 4000], len(data), off, meta if off == 0 else b""))
        self.assertEqual(await acks(d, 1), [(1, 0, S1)])
        m = env.got[0]
        self.assertEqual((m.file, m.body, m.meta, m.path), (True, data, meta, "note/voice"))
        # too big: TOO_BIG at its first chunk, its later chunks ignored, the next message handled
        big = 100_000
        d.send(dchunk(2, "note/voice", b"x" * 4000, big, 0))
        d.send(dchunk(2, "note/voice", b"x" * 4000, big, 4000))
        d.send(dmsg(3, "note/add", b"next"))
        self.assertEqual(await acks(d, 2), [(2, E.TOO_BIG, S1), (3, 0, S1)])
        self.assertEqual([x.path for x in env.got], ["note/voice", "note/add"])
        # a chunk at an offset the host doesn't expect closes the session
        d.send(dchunk(4, "note/voice", b"abc", 10, 0))
        d.send(dchunk(4, "note/voice", b"def", 10, 5))
        self.assertTrue(await d.closed())
        await env.host.close()

    async def test_a_file_through_the_cipher_is_fast(self):
        env = Env()
        await env.open()
        await env.pair()
        d = await env.device()
        data = os.urandom(256 * 1024)
        t = time.monotonic()
        step = 4000
        for off in range(0, len(data), step):
            d.send(dchunk(1, "f", data[off:off + step], len(data), off))
        self.assertEqual(await acks(d, 1), [(1, 0, S1)])
        self.assertEqual(env.got[0].body, data)
        self.assertLess(time.monotonic() - t, 5)
        await env.host.close()


class HostToDevice(LinkTest):
    async def test_queue_order_ack_resend_restart(self):
        env = Env()
        host = await env.open()
        await env.pair()
        dev = env.info.id
        ids = [host.queue(dev, "hello", "note", f"q{i}") for i in (1, 2, 3)]
        self.assertEqual([q.msg_id for q in host.outbox(dev)], ids)
        stream = ids[0] >> 32
        self.assertEqual([i & 0xFFFFFFFF for i in ids], [1, 2, 3])
        # a device without the feature gets nothing durable
        d = await env.device(features=())
        await nothing(d)
        d.close()
        d = await env.device()
        got = await durables(d, 3)
        self.assertEqual([(seq, x.stream, x.body, x.left, x.kind) for seq, x in got],
                         [(1, stream, b"q1", NEVER, KIND.QUEUE), (2, stream, b"q2", NEVER, KIND.QUEUE),
                          (3, stream, b"q3", NEVER, KIND.QUEUE)])
        d.send(Frame(T.ACK, 0, 1, 2, 0, encode_ack(stream)))           # acks 1 and 2 (cumulative)
        d.send(Frame(T.ACK, 0, 1, 3, 0, encode_ack(0x1234)))          # another stream: ignored
        await asyncio.sleep(0.1)
        self.assertEqual(env.events, [("acked", 1, 0), ("acked", 2, 0)])
        self.assertEqual([q.msg_id & 0xFFFFFFFF for q in host.outbox(dev)], [3])
        # dropped before its ACK: sent again in the next session
        d.close()
        d = await env.device()
        self.assertEqual([seq for seq, _ in await durables(d, 1)], [3])
        d.close()
        # the host restarts: the outbox and the numbers come back; a number is never reused
        await host.close()
        host = await env.open()
        self.assertEqual([q.msg_id & 0xFFFFFFFF for q in host.outbox(dev)], [3])
        n4 = host.queue(dev, "hello", "note", "q4")
        self.assertEqual((n4 >> 32, n4 & 0xFFFFFFFF), (stream, 4))
        d = await env.device()
        self.assertEqual([seq for seq, _ in await durables(d, 2)], [3, 4])
        d.send(Frame(T.ACK, 0, 1, 4, E.REMOTE, encode_ack(stream)))
        await asyncio.sleep(0.1)
        self.assertEqual(env.events[-2:], [("acked", 3, 0), ("acked", 4, E.REMOTE)])
        self.assertEqual(host.outbox(dev), [])
        await host.close()

    async def test_latest_ttl_window(self):
        env = Env()
        host = await env.open()
        await env.pair()
        dev = env.info.id
        with self.assertRaises(ValueError):
            host.queue(dev, "hello", "state", "x", latest=True)          # LATEST needs a TTL
        with self.assertRaises(LinkError):
            host.queue(dev, "notes", "x", "x")                            # an app the device didn't grant
        host.queue(dev, "hello", "state", "a", latest=True, ttl_ms=60_000)
        host.queue(dev, "hello", "note", "keep")
        b = host.queue(dev, "hello", "state", "b", latest=True, ttl_ms=60_000)   # replaces "a", at the end
        host.queue(dev, "hello", "soon", "gone", ttl_ms=500)
        self.assertEqual([q.path for q in host.outbox(dev)], ["note", "state", "soon"])
        await asyncio.sleep(1.1)
        d = await env.device()
        got = await durables(d, 2)
        self.assertEqual([(seq, x.path, x.body, x.kind) for seq, x in got],
                         [(2, "note", b"keep", KIND.QUEUE), (b & 0xFFFFFFFF, "state", b"b", KIND.LATEST)])
        self.assertTrue(55 <= got[1][1].left <= 60)
        self.assertAlmostEqual(got[1][1].expires, time.time() + 60, delta=3)
        self.assertIn(("expired", 4, False), env.events)
        await nothing(d)
        d.send(Frame(T.ACK, 0, 1, b & 0xFFFFFFFF, 0, encode_ack(b >> 32)))
        await asyncio.sleep(0.1)
        # the window: at most 8 unacknowledged at a time
        for i in range(10):
            host.queue(dev, "hello", "n", str(i))
        first = await durables(d, 8)
        await nothing(d)
        d.send(Frame(T.ACK, 0, 1, first[1][0], 0, encode_ack(first[0][1].stream)))
        rest = await durables(d, 2)
        self.assertEqual([s for s, _ in first + rest], list(range(first[0][0], first[0][0] + 10)))
        await host.close()

    async def test_sent_then_expired_is_unknown(self):
        env = Env()
        host = await env.open()
        await env.pair()
        d = await env.device()
        host.queue(env.info.id, "hello", "n", "x", ttl_ms=1500)
        await durables(d, 1)
        d.close()                                           # never acked
        await asyncio.sleep(1.6)
        d = await env.device()
        await nothing(d)
        self.assertEqual(env.events, [("expired", 1, True)])
        await host.close()

    async def test_forget_and_revoke_drop_the_outbox(self):
        env = Env()
        host = await env.open()
        await env.pair()
        dev = env.info.id
        host.queue(dev, "hello", "n", "x")
        d = await env.device(apps=[])                       # the device no longer grants hello
        await nothing(d)
        self.assertEqual(host.outbox(dev), [])
        self.assertEqual(env.events, [("acked", 1, E.DENIED)])
        d.close()
        d = await env.device()                              # granted again: a new stream
        n = host.queue(dev, "hello", "n", "y")
        (seq, x), = await durables(d, 1)
        self.assertEqual(seq, 1)
        self.assertEqual(x.stream, n >> 32)
        await host.forget_device(dev)
        self.assertEqual(host.outbox(), [])
        with open(os.path.join(env.dir, "durable.json")) as f:
            j = json.load(f)
        self.assertNotIn(dev, j["tx"])
        self.assertNotIn(dev, j["rx"])
        await host.close()


if __name__ == "__main__":
    unittest.main()
