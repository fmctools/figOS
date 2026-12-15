# Link's own vectors (link/vectors/{pairing,session,frames}.json) byte for byte: this library replays the steps of
# link/js/test/gen-vectors.ts from the same fixed keys, ephemerals and nonces, with tests/device.py as the device, and
# every record, hash, code and MAC must come out as the file has them.
import json
import os
import unittest

from device import VECTORS, DevicePairing, DeviceSession, js_json
from figlink.crypto import hash_, public_key
from figlink.noise import CipherState, Handshake
from figlink.proto import (FLAG_PONG, PAIR_PREAMBLE, PK, Channel, Frame, LinkError, T, code_of, commit_of, decode_frame,
                           encode_frame, encode_msg, encode_req, fingerprint, mac_of, path_ok, session_preamble)

H = bytes.fromhex


def load(name):
    with open(os.path.join(VECTORS, name), encoding="utf8") as f:
        return json.load(f)


def k(label: str) -> bytes:
    return hash_(f"figlink vectors {label}".encode())          # deterministic 32-byte values


DEVICE_KEY, HOST_KEY = k("device static"), k("host static")


class Pairing(unittest.TestCase):
    def test_pairing_transcript(self):
        v = load("pairing.json")
        recs = []
        host_e, device_e = k("pair host e"), k("pair device e")
        nm, nw = hash_(b"nm")[:16], hash_(b"nw")[:16]
        self.assertEqual((DEVICE_KEY.hex(), HOST_KEY.hex(), device_e.hex(), host_e.hex(), nm.hex(), nw.hex()),
                         (v["device_static"], v["host_static"], v["device_ephemeral"], v["host_ephemeral"], v["nm"], v["nw"]))
        device_info = {"name": "figOS-" + fingerprint(public_key(DEVICE_KEY))[:4], "os": "figOS"}
        self.assertEqual(js_json(device_info).decode(), v["device_info"])
        W = DevicePairing(DEVICE_KEY, device_info, e=device_e, nw=nw)
        Hs = Handshake("XX", True, PAIR_PREAMBLE, HOST_KEY, e=host_e)

        def host(rec, note):
            recs.append(("host", rec.hex(), note))
            return [] if note == "preamble" else W.input(rec)

        def device(rec, note):
            recs.append(("device", rec.hex(), note))
            return rec

        host(PAIR_PREAMBLE, "preamble")
        m2 = host(Hs.write_message(), "XX message 1 (e)")
        Hs.read_message(device(m2[0], "XX message 2 (e, ee, s, es)"))
        host(Hs.write_message(), "XX message 3 (s, se)")
        h = Hs.h
        c1, c2, kc = Hs.split()
        ch = Channel(c1, c2)
        req = v["host_request"]
        commit = host(ch.seal(bytes([PK.REQ]) + js_json(req)), "REQ")
        ch.open(device(commit[0], "COMMIT (Cw ‖ device info)"))
        reveal = host(ch.seal(bytes([PK.NONCE]) + nm), "NONCE (Nm)")
        ch.open(device(reveal[0], "REVEAL (Nw)"))
        code = code_of(h, nm, nw)
        ch.open(device(W.allow(["hello"]), "the device's CONFIRM, after Allow (MAC ‖ granted)"))
        host(ch.seal(bytes([PK.CONFIRM]) + mac_of(kc, "H", h, code)), "the host's CONFIRM")
        stored = host(ch.seal(bytes([PK.DONE])), "DONE")
        ch.open(device(stored[0], "STORED"))

        self.assertEqual(h.hex(), v["handshake_hash"])
        self.assertEqual(commit_of(h, nw).hex(), v["commitment"])
        self.assertEqual(code, v["code"])
        self.assertEqual(bytes(kc).hex(), v["confirm_key"])
        self.assertEqual(mac_of(kc, "W", h, code).hex(), v["mac_device"])
        self.assertEqual(mac_of(kc, "H", h, code).hex(), v["mac_host"])
        self.assertEqual(len(recs), len(v["records"]))
        for mine, theirs in zip(recs, v["records"]):
            self.assertEqual(mine, (theirs["from"], theirs["hex"], theirs["note"]))


class Session(unittest.TestCase):
    def test_session_transcript(self):
        v = load("session.json")
        device_e, host_e = k("session device e"), k("session host e")
        self.assertEqual(public_key(HOST_KEY).hex(), v["host_public"])
        ws = DeviceSession(DEVICE_KEY, public_key(HOST_KEY), e=device_e)
        pre, m1 = ws.start()
        recs = [("device", pre.hex()), ("device", m1.hex())]
        Hs = Handshake("IK", False, session_preamble(), HOST_KEY, e=host_e)
        self.assertEqual(Hs.read_message(m1), b"")
        m2 = Hs.write_message(b"\x01\x00")
        recs.append(("host", m2.hex()))
        self.assertEqual(ws.finish(m2), b"\x01\x00")
        self.assertEqual(Hs.h.hex(), v["handshake_hash"])
        c1, c2, _ = Hs.split()
        host_ch = Channel(c2, c1)
        frames = []

        def send(frm, f: Frame):
            pt = encode_frame(f)
            rec = ws.ch.seal(pt) if frm == "device" else host_ch.seal(pt)
            self.assertEqual((host_ch if frm == "device" else ws.ch).open(rec), pt)
            recs.append((frm, rec.hex()))
            frames.append((frm, {"type": f.type, "flags": f.flags, "app": f.app, "id": f.id, "ref": f.ref, "payload": f.payload.hex()}))

        send("device", Frame(T.HELLO, payload=js_json({"link": [1, 0], "device": "figOS-TEST", "os": "figOS", "apps": [{"id": "hello", "i": 1, "v": 1}]})))
        send("host", Frame(T.HELLO, payload=js_json({"link": [1, 0], "name": "Hello host", "computer": "Test Mac", "serves": [{"id": "hello", "caps": ["hello.ping"], "v": 1}], "features": []})))
        send("device", Frame(T.REQ, app=1, id=1, payload=encode_req(1000, 0x0102030405060708, "ping", b'{"n":1}')))
        send("host", Frame(T.RSP, app=1, id=1, payload=b'{"pong":1}'))
        send("host", Frame(T.MSG, app=1, id=1, payload=encode_msg(0x01020304, "time", b"12:00")))
        send("device", Frame(T.PING, id=9))
        send("host", Frame(T.PING, flags=FLAG_PONG, id=9))
        send("device", Frame(T.MSG, app=0, id=2, payload=encode_msg(7, "sys/forget", b"")))

        self.assertEqual(recs, [(r["from"], r["hex"]) for r in v["records"]])
        self.assertEqual(frames, [(f["from"], f["frame"]) for f in v["frames"]])


class Frames(unittest.TestCase):
    def test_frames(self):
        v = load("frames.json")
        for f in v["frames"]:
            fr = Frame(f["type"], f["flags"], f["app"], f["id"], f["ref"], H(f["payload"]))
            self.assertEqual(encode_frame(fr).hex(), f["hex"])
            self.assertEqual(decode_frame(H(f["hex"])), fr)
        self.assertEqual(v["frames"][1]["payload"], encode_req(1000, 0x1122334455667788, "act", b'{"id":"playpause"}').hex())

    def test_refusals(self):
        v = load("frames.json")
        for r in v["refuse"]:
            with self.subTest(r["why"]), self.assertRaises(LinkError):
                decode_frame(H(r["hex"]))
        for p in v["refuse_paths"]:
            self.assertFalse(path_ok(p), p)
        for p in ("a", "note/add", "sys/forget", "a.b_c-d/e", "x" * 47):
            self.assertTrue(path_ok(p), p)
        self.assertFalse(path_ok("abc\n"))

    def test_rekey(self):
        v = load("frames.json")["rekey"]
        c = CipherState(H(v["key"]))
        c.rekey()
        self.assertEqual(bytes(c.k).hex(), v["rekeyed"])

    def test_channel_rekeys_every_10000(self):
        a, b = CipherState(bytes(32)), CipherState(bytes(32))
        tx, rx = Channel(a, CipherState(bytes(32))), Channel(CipherState(bytes(32)), b)
        for i in range(10001):
            ct = tx.seal(b"x")
            if i in (9999, 10000):
                self.assertEqual(rx.open(ct), b"x")
            else:
                rx.rx.n += 1                              # skip the decryptions: only the counters matter here
        self.assertNotEqual(bytes(a.k), bytes(32))


if __name__ == "__main__":
    unittest.main()
