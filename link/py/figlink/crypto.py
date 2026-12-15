# figOS Link's primitives for hosts (link/SPEC.md §2): X25519 (RFC 7748), ChaCha20-Poly1305 (RFC 8439) with Noise's
# nonce, SHA-256, HMAC and Noise's HKDF. Pure Python on the standard library, checked against the RFCs' own vectors and
# Noise's (tests/test_crypto.py, tests/test_noise.py).
#
# X25519 runs the Montgomery ladder with the same steps for every key (a conditional swap made of arithmetic, never a
# branch on a key bit). CPython's big integers don't promise constant time, so this is constant structure, not a
# guarantee against a local timing attacker; the keys it handles are a host's, on the host's own computer.
#
# FIGLINK_CRYPTO=native switches ChaCha20-Poly1305 and X25519 to the `cryptography` package when it is installed
# (faster); the default, and what the tests exercise, is the pure path.
from __future__ import annotations

import hashlib
import hmac as _hmac
import os
import struct

DHLEN = 32
TAGLEN = 16


class LinkCryptoError(Exception):
    """A DH result that is zero, or a ciphertext that does not authenticate."""


def wipe(b) -> None:
    """Zeroes a bytearray in place (bytes are immutable: keys this library holds are bytearrays)."""
    if isinstance(b, bytearray):
        for i in range(len(b)):
            b[i] = 0


def random_bytes(n: int) -> bytearray:
    return bytearray(os.urandom(n))


def equal(a, b) -> bool:
    """Constant-time comparison of two byte strings."""
    return len(a) == len(b) and _hmac.compare_digest(bytes(a), bytes(b))


def hash_(*parts) -> bytes:
    h = hashlib.sha256()
    for p in parts:
        h.update(p)
    return h.digest()


def mac(key, *parts) -> bytes:
    m = _hmac.new(bytes(key), digestmod=hashlib.sha256)
    for p in parts:
        m.update(p)
    return m.digest()


def hkdf(ck, ikm, n: int) -> list[bytearray]:
    """Noise's HKDF(ck, ikm, n): n (2 or 3) outputs of 32 bytes."""
    temp = bytearray(mac(ck, ikm))
    try:
        o1 = mac(temp, b"\x01")
        o2 = mac(temp, o1, b"\x02")
        if n == 2:
            return [bytearray(o1), bytearray(o2)]
        return [bytearray(o1), bytearray(o2), bytearray(mac(temp, o2, b"\x03"))]
    finally:
        wipe(temp)


# ----- X25519 (RFC 7748 §5) -----
_P = 2**255 - 19
_A24 = 121665
_MASK255 = (1 << 255) - 1


def _x25519_pure(k, u) -> bytes:
    if len(k) != 32 or len(u) != 32:
        raise LinkCryptoError("X25519 takes 32-byte values")
    kb = bytearray(k)
    kb[0] &= 248
    kb[31] &= 127
    kb[31] |= 64
    scalar = int.from_bytes(kb, "little")
    wipe(kb)
    x1 = (int.from_bytes(u, "little") & _MASK255) % _P
    x2, z2, x3, z3 = 1, 0, x1, 1
    swap = 0
    P = _P
    for t in range(254, -1, -1):
        kt = (scalar >> t) & 1
        swap ^= kt
        # conditional swap without a branch: mask is all ones or zero
        mask = -swap & _MASK255
        d = mask & (x2 ^ x3); x2 ^= d; x3 ^= d
        d = mask & (z2 ^ z3); z2 ^= d; z3 ^= d
        swap = kt
        a = x2 + z2; aa = a * a % P
        b = x2 - z2; bb = b * b % P
        e = aa - bb
        c = x3 + z3; dd = x3 - z3
        da = dd * a % P; cb = c * b % P
        x3 = (da + cb) ** 2 % P
        z3 = x1 * ((da - cb) ** 2) % P
        x2 = aa * bb % P
        z2 = e * (aa + _A24 * e) % P
    mask = -swap & _MASK255
    d = mask & (x2 ^ x3); x2 ^= d
    d = mask & (z2 ^ z3); z2 ^= d
    scalar = 0
    return (x2 * pow(z2, P - 2, P) % P).to_bytes(32, "little")


def x25519(k, u) -> bytes:
    """The raw X25519 function (scalar k, u-coordinate u)."""
    if _native:
        return _native_x25519(k, u)
    return _x25519_pure(k, u)


_BASE = (9).to_bytes(32, "little")


def public_key(priv) -> bytes:
    return x25519(priv, _BASE)


def dh(priv, pub) -> bytearray:
    """DH(priv, pub); raises on an all-zero result (a low-order point), which is fatal (§2)."""
    out = bytearray(x25519(priv, pub))
    if not any(out):
        raise LinkCryptoError("DH result is zero")
    return out


# ----- ChaCha20 (RFC 8439 §2.3) -----
_M = 0xFFFFFFFF


def _gen_block_fn():
    # The block function, unrolled into plain statements on local ints (generated once, here, so the 80 quarter rounds
    # are written by one template instead of by hand): it is the inner loop of every record.
    def qr(a, b, c, d):
        return (
            f"  x{a}=(x{a}+x{b})&M; x{d}^=x{a}; x{d}=((x{d}<<16)&M)|(x{d}>>16)\n"
            f"  x{c}=(x{c}+x{d})&M; x{b}^=x{c}; x{b}=((x{b}<<12)&M)|(x{b}>>20)\n"
            f"  x{a}=(x{a}+x{b})&M; x{d}^=x{a}; x{d}=((x{d}<<8)&M)|(x{d}>>24)\n"
            f"  x{c}=(x{c}+x{d})&M; x{b}^=x{c}; x{b}=((x{b}<<7)&M)|(x{b}>>25)\n"
        )
    rounds = "".join(qr(*q) for q in [(0, 4, 8, 12), (1, 5, 9, 13), (2, 6, 10, 14), (3, 7, 11, 15),
                                       (0, 5, 10, 15), (1, 6, 11, 12), (2, 7, 8, 13), (3, 4, 9, 14)])
    body = "\n".join("    " + line for line in rounds.splitlines())
    names = ", ".join(f"x{i}" for i in range(16))
    inits = ", ".join(f"s[{i}]" for i in range(16))
    adds = ", ".join(f"(x{i}+s[{i}])&M" for i in range(16))
    src = (
        "def _blocks(s, counter, n):\n"
        "  out = []\n"
        "  for _ in range(n):\n"
        "    s[12] = counter & M\n"
        f"    {names} = {inits}\n"
        "    for _r in range(10):\n"
        f"{body}\n"
        f"    out.append(pack({adds}))\n"
        "    counter += 1\n"
        "  return b''.join(out)\n"
    )
    ns = {"M": _M, "pack": struct.Struct("<16I").pack}
    exec(src, ns)  # noqa: S102 (the source is the template above, nothing from outside)
    return ns["_blocks"]


_blocks = _gen_block_fn()
_SIGMA = (0x61707865, 0x3320646E, 0x79622D32, 0x6B206574)


def chacha20_block(key, counter: int, nonce) -> bytes:
    """One 64-byte block (RFC 8439 §2.3)."""
    return chacha20_stream(key, counter, nonce, 64)


def chacha20_stream(key, counter: int, nonce, n: int) -> bytes:
    s = list(_SIGMA) + list(struct.unpack("<8I", bytes(key))) + [0] + list(struct.unpack("<3I", bytes(nonce)))
    blocks = (n + 63) // 64
    return _blocks(s, counter, blocks)[:n]


def chacha20_xor(key, counter: int, nonce, data) -> bytes:
    """data XOR the keystream from counter (encryption and decryption alike)."""
    n = len(data)
    if n == 0:
        return b""
    ks = chacha20_stream(key, counter, nonce, n)
    return (int.from_bytes(data, "little") ^ int.from_bytes(ks, "little")).to_bytes(n, "little")


# ----- Poly1305 (RFC 8439 §2.5) -----
_P1305 = (1 << 130) - 5


def poly1305(key, msg) -> bytes:
    r = int.from_bytes(key[:16], "little") & 0x0FFFFFFC0FFFFFFC0FFFFFFC0FFFFFFF
    s = int.from_bytes(key[16:32], "little")
    acc = 0
    m = memoryview(bytes(msg))
    n = len(m)
    full = n - n % 16
    hibit = 1 << 128
    p = _P1305
    for i in range(0, full, 16):
        acc = (acc + int.from_bytes(m[i:i + 16], "little") + hibit) * r % p
    if full < n:
        last = m[full:]
        acc = (acc + int.from_bytes(last, "little") + (1 << (8 * len(last)))) * r % p
    return ((acc + s) & ((1 << 128) - 1)).to_bytes(16, "little")


# ----- the AEAD (RFC 8439 §2.8) -----
def _pad16(n: int) -> bytes:
    return b"\x00" * (-n % 16)


def _tag(otk, ad, ct) -> bytes:
    data = b"".join([bytes(ad), _pad16(len(ad)), bytes(ct), _pad16(len(ct)), struct.pack("<QQ", len(ad), len(ct))])
    return poly1305(otk, data)


def aead_encrypt(key, nonce, ad, pt) -> bytes:
    if _native:
        return _native_aead(bytes(key)).encrypt(bytes(nonce), bytes(pt), bytes(ad))
    otk = chacha20_stream(key, 0, nonce, 32)
    ct = chacha20_xor(key, 1, nonce, pt)
    return ct + _tag(otk, ad, ct)


def aead_decrypt(key, nonce, ad, ct) -> bytes:
    """Raises LinkCryptoError when it doesn't authenticate."""
    if len(ct) < TAGLEN:
        raise LinkCryptoError("ciphertext did not authenticate")
    if _native:
        try:
            return _native_aead(bytes(key)).decrypt(bytes(nonce), bytes(ct), bytes(ad))
        except Exception:
            raise LinkCryptoError("ciphertext did not authenticate") from None
    body, tag = bytes(ct[:-TAGLEN]), bytes(ct[-TAGLEN:])
    otk = chacha20_stream(key, 0, nonce, 32)
    if not _hmac.compare_digest(_tag(otk, ad, body), tag):
        raise LinkCryptoError("ciphertext did not authenticate")
    return chacha20_xor(key, 1, nonce, body)


def _noise_nonce(n: int) -> bytes:
    """Noise's ChaChaPoly nonce: 32 zero bits, then the 64-bit counter little-endian."""
    return b"\x00\x00\x00\x00" + struct.pack("<Q", n)


def seal(key, n: int, ad, pt) -> bytes:
    return aead_encrypt(key, _noise_nonce(n), ad, pt)


def open_(key, n: int, ad, ct) -> bytes:
    return aead_decrypt(key, _noise_nonce(n), ad, ct)


# ----- the optional native path -----
_native = False
_native_aead = None
_native_x25519 = None
if os.environ.get("FIGLINK_CRYPTO") == "native":
    try:
        from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
        from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305

        def _native_x25519(k, u):  # noqa: F811
            pk = X25519PrivateKey.from_private_bytes(bytes(k))
            try:
                return pk.exchange(X25519PublicKey.from_public_bytes(bytes(u)))
            except ValueError:
                return bytes(32)      # an all-zero result: dh() refuses it

        _native_aead = ChaCha20Poly1305
        _native = True
    except ImportError:
        pass


def to_hex(b) -> str:
    return bytes(b).hex()


def from_hex(s: str) -> bytes:
    return bytes.fromhex(s)
