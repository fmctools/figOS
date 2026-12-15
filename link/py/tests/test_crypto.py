# The primitives against their RFCs' own test vectors: X25519 (RFC 7748 §5.2, §6.1) and ChaCha20, Poly1305 and the
# AEAD (RFC 8439 §2.3.2, §2.4.2, §2.5.2, §2.8.2). The pure path, unless FIGLINK_CRYPTO=native says otherwise.
import os
import time
import unittest

import device  # noqa: F401 (puts link/py on the path)
from figlink import crypto
from figlink.crypto import (LinkCryptoError, aead_decrypt, aead_encrypt, chacha20_block, chacha20_xor, dh, poly1305,
                            public_key, x25519)

H = bytes.fromhex
SUNSCREEN = (b"Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, "
             b"sunscreen would be it.")


class X25519(unittest.TestCase):
    def test_rfc7748_5_2(self):
        self.assertEqual(x25519(H("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4"),
                                H("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c")).hex(),
                         "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552")
        self.assertEqual(x25519(H("4b66e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba0d"),
                                H("e5210f12786811d3f4b7959d0538ae2c31dbe7106fc03c3efc4cd549c715a493")).hex(),
                         "95cbde9476e8907d7aade45cb4b873f88b595a68799fa152e6f8f7647aac7957")

    def test_rfc7748_iterated(self):
        k = u = (9).to_bytes(32, "little")
        for i in range(1000):
            k, u = x25519(k, u), k
            if i == 0:
                self.assertEqual(k.hex(), "422c8e7a6227d7bca1350b3e2bb7279f7897b87bb6854b783c60e80311ae3079")
        self.assertEqual(k.hex(), "684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51")

    def test_rfc7748_6_1(self):
        a = H("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a")
        b = H("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb")
        self.assertEqual(public_key(a).hex(), "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a")
        self.assertEqual(public_key(b).hex(), "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f")
        shared = "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742"
        self.assertEqual(dh(a, public_key(b)).hex(), shared)
        self.assertEqual(dh(b, public_key(a)).hex(), shared)

    def test_zero_result_is_refused(self):
        for low in (bytes(32), (1).to_bytes(32, "little")):        # points of small order
            with self.assertRaises(LinkCryptoError):
                dh(os.urandom(32), low)

    def test_fast_enough(self):
        t = time.monotonic()
        for _ in range(6):                                             # more than a handshake's DHs
            public_key(os.urandom(32))
        self.assertLess(time.monotonic() - t, 0.5)


class ChaChaPoly(unittest.TestCase):
    def test_block_2_3_2(self):
        self.assertEqual(chacha20_block(bytes(range(32)), 1, H("000000090000004a00000000")).hex(),
                         "10f1e7e4d13b5915500fdd1fa32071c4c7d1f4c733c068030422aa9ac3d46c4e"
                         "d2826446079faa0914c2d705d98b02a2b5129cd1de164eb9cbd083e8a2503c4e")

    def test_encryption_2_4_2(self):
        self.assertEqual(chacha20_xor(bytes(range(32)), 1, H("000000000000004a00000000"), SUNSCREEN).hex(),
                         "6e2e359a2568f98041ba0728dd0d6981e97e7aec1d4360c20a27afccfd9fae0bf91b65c5524733ab8f593dabcd62b357"
                         "1639d624e65152ab8f530c359f0861d807ca0dbf500d6a6156a38e088a22b65e52bc514d16ccf806818ce91ab7793736"
                         "5af90bbf74a35be6b40b8eedf2785e42874d")

    def test_poly1305_2_5_2(self):
        self.assertEqual(poly1305(H("85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b"),
                                  b"Cryptographic Forum Research Group").hex(), "a8061dc1305136c6c22b8baf0c0127a9")

    def test_aead_2_8_2(self):
        key = H("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f")
        nonce, ad = H("070000004041424344454647"), H("50515253c0c1c2c3c4c5c6c7")
        ct = aead_encrypt(key, nonce, ad, SUNSCREEN)
        self.assertEqual(ct.hex(),
                         "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d63dbea45e8ca9671282fafb69da92728b"
                         "1a71de0a9e060b2905d6a5b67ecd3b3692ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc"
                         "3ff4def08e4b7a9de576d26586cec64b6116" "1ae10b594f09e26a7e902ecbd0600691")
        self.assertEqual(aead_decrypt(key, nonce, ad, ct), SUNSCREEN)
        bad = bytearray(ct)
        bad[5] ^= 1
        with self.assertRaises(LinkCryptoError):
            aead_decrypt(key, nonce, ad, bytes(bad))
        with self.assertRaises(LinkCryptoError):
            aead_decrypt(key, nonce, ad + b"x", ct)

    def test_a_file_in_a_few_seconds(self):
        data = os.urandom(256 * 1024)
        t = time.monotonic()
        ct = crypto.seal(bytes(32), 7, b"", data)
        self.assertEqual(crypto.open_(bytes(32), 7, b"", ct), data)
        self.assertLess(time.monotonic() - t, 3)

    def test_pure_by_default(self):
        if os.environ.get("FIGLINK_CRYPTO") != "native":
            self.assertFalse(crypto._native)


if __name__ == "__main__":
    unittest.main()
