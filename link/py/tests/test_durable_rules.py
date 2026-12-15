# §5.8's wire format and receiver rules, without a network: durable frames and file chunks encoded and refused, the
# receiver's rules 1–4 one by one, and link/vectors/durable.json when link/js has written it (skipped until then).
import json
import os
import unittest

from device import VECTORS
from figlink import Receiver
from figlink.proto import (FLAG_DURABLE, FLAG_FILE, KIND, NEVER, Durable, E, FileChunk, Frame, LinkError, T,
                           decode_ack, decode_durable, decode_frame, encode_ack, encode_durable, encode_frame)

H = bytes.fromhex
NOW = 1_800_000_000


def q(stream, path, body, left=NEVER, expires=0, kind=KIND.QUEUE, file=None):
    return Durable(stream, kind, expires, left, path, body, file)


class Wire(unittest.TestCase):
    def test_round_trip(self):
        d = q(0xA1B2C3D4, "note/add", b"hello", left=3600, expires=NOW + 3600, kind=KIND.LATEST)
        b = encode_durable(d)
        self.assertEqual(b[:13].hex(), "a1b2c3d402" + (NOW + 3600).to_bytes(4, "big").hex() + "00000e10")
        self.assertEqual(decode_durable(b, False), d)
        f = q(7, "files/in", b"abc", file=FileChunk(10, 0, b'{"n":"a"}'))
        self.assertEqual(decode_durable(encode_durable(f), True), f)
        self.assertEqual(decode_ack(encode_ack(0xDEADBEEF)), 0xDEADBEEF)

    def test_refused(self):
        good = encode_durable(q(7, "a", b"x"))
        for bad, why in [
            (good[:13], "short"),
            (bytes(4) + good[4:], "stream 0"),
            (good[:4] + b"\x03" + good[5:], "kind 3"),
            (encode_durable(q(7, "a", b"x", left=NEVER, kind=KIND.LATEST)), "LATEST that never expires"),
            (good[:13] + b"\x00" + good[14:], "path length 0"),
        ]:
            with self.subTest(why), self.assertRaises(LinkError):
                decode_durable(bad, False)
        chunk = lambda total, off, meta, data: encode_durable(q(7, "f", data, file=FileChunk(total, off, meta)))  # noqa: E731
        for bad, why in [
            (chunk(0, 0, b"", b"x"), "total 0"),
            (chunk(1024 * 1024 + 1, 0, b"", b"x"), "total over 1 MB"),
            (chunk(10, 0, b"m" * 513, b"x"), "meta over 512"),
            (chunk(10, 5, b"m", b"x"), "meta after offset 0"),
            (chunk(10, 0, b"", b""), "no data"),
            (chunk(10, 8, b"", b"xyz"), "past the end"),
        ]:
            with self.subTest(why), self.assertRaises(LinkError):
                decode_durable(bad, True)


class Rules(unittest.TestCase):
    def test_deliver_dedupe_new_stream(self):
        r = Receiver()
        s = r.take(1, q(5, "a", b"1"), NOW)
        self.assertEqual((s.action, s.seq, s.stream, s.deadline), ("deliver", 1, 5, None))
        r.handled(1)
        self.assertEqual(r.take(2, q(5, "a", b"2", left=60), NOW).deadline, NOW + 60)
        r.handled(2)
        dup = r.take(1, q(5, "a", b"1"), NOW)                             # 2. a resend: ACK H, not delivered
        self.assertEqual((dup.action, dup.seq, dup.ref, dup.record), ("ack", 2, 0, False))
        new = r.take(1, q(9, "a", b"x"), NOW)                             # 1. a new stream
        self.assertEqual((new.action, r.S, r.H), ("deliver", 9, 0))

    def test_expired(self):
        r = Receiver(5, 3)
        s = r.take(4, q(5, "a", b"", left=0), NOW)
        self.assertEqual((s.action, s.seq, s.ref, s.record, r.H), ("ack", 4, E.EXPIRED, True, 4))
        s = r.take(5, q(5, "a", b"", left=100, expires=NOW - 1), NOW)
        self.assertEqual((s.ref, r.H), (E.EXPIRED, 5))
        s = r.take(6, q(5, "a", b"", left=100, expires=NOW - 1), NOW, clock_valid=False)   # the clock can't tell
        self.assertEqual(s.action, "deliver")

    def test_file(self):
        r = Receiver()
        self.assertIsNone(r.take(1, q(5, "f", b"ab", file=FileChunk(5, 0, b"M")), NOW))
        self.assertIsNone(r.take(1, q(5, "f", b"cd", file=FileChunk(5, 2)), NOW))
        s = r.take(1, q(5, "f", b"e", file=FileChunk(5, 4)), NOW)
        self.assertEqual((s.action, s.body, s.meta, s.file), ("deliver", b"abcde", b"M", True))
        r.handled(1)
        dup0 = r.take(1, q(5, "f", b"ab", file=FileChunk(5, 0, b"M")), NOW)
        self.assertEqual((dup0.action, dup0.seq), ("ack", 1))
        self.assertIsNone(r.take(1, q(5, "f", b"cd", file=FileChunk(5, 2)), NOW))    # its later chunks: ignored

    def test_file_out_of_order(self):
        r = Receiver()
        r.take(1, q(5, "f", b"ab", file=FileChunk(5, 0)), NOW)
        with self.assertRaises(LinkError) as cm:
            r.take(1, q(5, "f", b"cd", file=FileChunk(5, 3)), NOW)
        self.assertEqual(cm.exception.code, E.BAD_FRAME)
        r = Receiver()
        r.take(1, q(5, "f", b"ab", file=FileChunk(5, 0)), NOW)
        with self.assertRaises(LinkError):
            r.take(2, q(5, "a", b"x"), NOW)                                        # another frame inside a file
        with self.assertRaises(LinkError):
            Receiver().take(1, q(5, "f", b"cd", file=FileChunk(5, 2)), NOW)       # a file that starts mid-way

    def test_file_too_big(self):
        r = Receiver()
        s = r.take(1, q(5, "f", b"ab", file=FileChunk(5000, 0)), NOW, max_file=1000)
        self.assertEqual((s.action, s.ref, s.record, r.H), ("ack", E.TOO_BIG, True, 1))
        self.assertIsNone(r.take(1, q(5, "f", b"cd", file=FileChunk(5000, 2)), NOW, max_file=1000))
        self.assertEqual(r.take(2, q(5, "a", b"x"), NOW).action, "deliver")


# ----- link/vectors/durable.json (written by link/js) -----
def _bytes_match(want, got: bytes) -> bool:
    """A vector's bytes: hex, or the text itself."""
    if want is None:
        return True
    if isinstance(want, str):
        try:
            if bytes.fromhex(want) == got:
                return True
        except ValueError:
            pass
        return want.encode() == got
    return False


def _kind(k) -> int:
    return {"queue": KIND.QUEUE, "latest": KIND.LATEST}.get(k, k) if isinstance(k, str) else k


def run_receiver(case) -> tuple[list, dict]:
    """A receiver case through Receiver: what it delivers and acks, and S/H at the end."""
    st = case.get("start") or {}
    r = Receiver(int(st.get("S", 0)), int(st.get("H", 0)))
    out = []
    for hx in case["frames"]:
        f = decode_frame(H(hx))
        if f.type != T.MSG or not f.flags & FLAG_DURABLE:
            continue
        try:
            step = r.take(f.id, decode_durable(f.payload, bool(f.flags & FLAG_FILE)), case["now"], case.get("clock_valid", True))
        except LinkError as e:
            out.append({"close": e.code})
            break
        if step is None:
            continue
        if step.action == "deliver":
            out.append({"deliver": {"path": step.path, "body": step.body, "msgId": (step.stream << 32) | step.seq,
                                    "meta": step.meta or b""}})
            r.handled(step.seq)
        out.append({"ack": {"id": step.seq, "ref": step.ref, "stream": step.stream}})
    return out, {"S": r.S, "H": r.H}


DURABLE = os.path.join(VECTORS, "durable.json")


@unittest.skipUnless(os.path.exists(DURABLE), "link/vectors/durable.json isn't there yet (link/js writes it)")
class DurableVectors(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with open(DURABLE, encoding="utf8") as f:
            cls.v = json.load(f)

    def test_frames(self):
        for fv in self.v.get("frames", []):
            with self.subTest(fv.get("note")):
                fr = Frame(fv["type"], fv["flags"], fv["app"], fv["id"], fv["ref"], H(fv["payload"]))
                self.assertEqual(encode_frame(fr).hex(), fv["hex"])
                got = decode_frame(H(fv["hex"]))
                self.assertEqual(got, fr)
                d = decode_durable(got.payload, bool(got.flags & FLAG_FILE))
                x = fv["fields"]
                self.assertEqual((d.stream, d.kind, d.expires, d.left, d.path),
                                 (x["stream"], _kind(x["kind"]), x["expires"], x["left"], x["path"]))
                self.assertTrue(_bytes_match(x.get("body"), d.body), (x.get("body"), d.body))
                if "total" in x or "offset" in x:
                    self.assertIsNotNone(d.file)
                    self.assertEqual((d.file.total, d.file.offset), (x["total"], x["offset"]))
                    self.assertTrue(_bytes_match(x.get("meta", ""), d.file.meta))
                self.assertEqual(encode_durable(d).hex(), fv["payload"])

    def test_acks(self):
        for a in self.v.get("acks", []):
            with self.subTest(a.get("note")):
                f = Frame(T.ACK, 0, a["app"], a["id"], a["ref"], encode_ack(a["stream"]))
                self.assertEqual(encode_frame(f).hex(), a["hex"])
                self.assertEqual(decode_ack(decode_frame(H(a["hex"])).payload), a["stream"])

    def test_receiver(self):
        for case in self.v.get("receiver", []):
            with self.subTest(case.get("note")):
                out, end = run_receiver(case)
                want = case["expect"]
                self.assertEqual(len(out), len(want), (out, want))
                for o, w in zip(out, want):
                    if "deliver" in w:
                        self.assertIn("deliver", o, (o, w))
                        self.assertEqual(o["deliver"]["path"], w["deliver"]["path"])
                        self.assertTrue(_bytes_match(w["deliver"].get("body"), o["deliver"]["body"]), (o, w))
                        self.assertEqual(str(o["deliver"]["msgId"]), str(w["deliver"]["msgId"]))
                        if "meta" in w["deliver"]:
                            self.assertTrue(_bytes_match(w["deliver"]["meta"], o["deliver"]["meta"]), (o, w))
                    else:
                        self.assertEqual(o, w)
                if "end" in case:
                    self.assertEqual(end, {"S": case["end"]["S"], "H": case["end"]["H"]})


if __name__ == "__main__":
    unittest.main()
