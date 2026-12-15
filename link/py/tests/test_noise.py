# The Noise state machine against the published vectors (link/vectors/noise/cacophony.json): IK, XX and XXpsk3, as
# link/js/test/noise.test.ts checks them.
import json
import os
import unittest

from device import VECTORS
from figlink.noise import Handshake, NoiseError

H = bytes.fromhex
with open(os.path.join(VECTORS, "noise", "cacophony.json")) as f:
    CACOPHONY = json.load(f)["vectors"]


class Cacophony(unittest.TestCase):
    def test_vectors(self):
        self.assertTrue(CACOPHONY)
        for v in CACOPHONY:
            with self.subTest(v["protocol_name"]):
                pattern = v["protocol_name"].split("_")[1]
                psk = H(v["init_psks"][0]) if v.get("init_psks") else None
                I = Handshake(pattern, True, H(v["init_prologue"]), H(v["init_static"]), e=H(v["init_ephemeral"]),
                              rs=H(v["init_remote_static"]) if v.get("init_remote_static") else None, psk=psk)
                R = Handshake(pattern, False, H(v["resp_prologue"]), H(v["resp_static"]), e=H(v["resp_ephemeral"]), psk=psk)
                ciphers = None
                for i, m in enumerate(v["messages"]):
                    from_i = i % 2 == 0
                    if ciphers is None:
                        w, r = (I, R) if from_i else (R, I)
                        c = w.write_message(H(m["payload"]))
                        self.assertEqual(c.hex(), m["ciphertext"])
                        self.assertEqual(r.read_message(c).hex(), m["payload"])
                        if I.done and R.done:
                            self.assertEqual(I.h.hex(), v["handshake_hash"])
                            ciphers = (I.split(), R.split())
                    else:
                        ic, rc = ciphers
                        w, r = (ic[0], rc[0]) if from_i else (rc[1], ic[1])
                        c = w.encrypt(H(m["payload"]))
                        self.assertEqual(c.hex(), m["ciphertext"])
                        self.assertEqual(r.decrypt(c).hex(), m["payload"])

    def test_tampered_handshake_fails(self):
        a, b = os.urandom(32), os.urandom(32)
        I = Handshake("XX", True, b"p", a)
        R = Handshake("XX", False, b"p", b)
        R.read_message(I.write_message())
        m2 = bytearray(R.write_message())
        m2[40] ^= 1
        with self.assertRaises(NoiseError):
            I.read_message(bytes(m2))
        with self.assertRaises(NoiseError):                 # failed for good
            I.write_message()

    def test_turns(self):
        I = Handshake("IK", True, b"", os.urandom(32), rs=os.urandom(32))
        with self.assertRaises(NoiseError):
            I.read_message(b"x" * 64)


if __name__ == "__main__":
    unittest.main()
