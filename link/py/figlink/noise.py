# The Noise Protocol Framework (revision 34) for figOS Link: XX (pairing), IK (sessions), XXpsk3 (QR pairing, later),
# 25519 / ChaChaPoly / SHA256. The same state machine as the device's (components/figos/link/noise.c) and the
# TypeScript library's (link/js/src/noise.ts), checked against the published vectors (link/vectors/noise).
from __future__ import annotations

from .crypto import TAGLEN, LinkCryptoError, dh, hash_, hkdf, open_, public_key, random_bytes, seal, wipe

PATTERNS = {
    "XX": [["e"], ["e", "ee", "s", "es"], ["s", "se"]],
    "IK": [["e", "es", "s", "ss"], ["e", "ee", "se"]],
    "XXpsk3": [["e"], ["e", "ee", "s", "es"], ["s", "se", "psk"]],
}
MAXNONCE = 0xFFFFFFFFFFFFFFFF


class NoiseError(Exception):
    pass


class CipherState:
    def __init__(self, k=None):
        self.k: bytearray | None = bytearray(k) if k is not None else None
        self.n = 0

    def encrypt_ad(self, ad, pt) -> bytes:
        if self.k is None:
            return bytes(pt)
        if self.n == MAXNONCE:
            raise NoiseError("nonce exhausted")
        c = seal(self.k, self.n, ad, pt)
        self.n += 1
        return c

    def decrypt_ad(self, ad, ct) -> bytes:
        if self.k is None:
            return bytes(ct)
        if self.n == MAXNONCE:
            raise NoiseError("nonce exhausted")
        if len(ct) < TAGLEN:
            raise NoiseError("short ciphertext")
        p = open_(self.k, self.n, ad, ct)
        self.n += 1
        return p

    # Transport messages: a cipher without a key (wiped, or never split) refuses, never passes plaintext through.
    def encrypt(self, pt) -> bytes:
        if self.k is None:
            raise NoiseError("no key")
        return self.encrypt_ad(b"", pt)

    def decrypt(self, ct) -> bytes:
        if self.k is None:
            raise NoiseError("no key")
        return self.decrypt_ad(b"", ct)

    def rekey(self) -> None:
        if self.k is None:
            return
        out = seal(self.k, MAXNONCE, b"", bytes(32))
        wipe(self.k)
        self.k = bytearray(out[:32])

    def wipe(self) -> None:
        wipe(self.k)
        self.k = None


class Handshake:
    def __init__(self, pattern: str, initiator: bool, prologue, s, rs=None, psk=None, e=None):
        """s: this side's static private key; rs: the responder's static public key (an IK initiator knows it);
        psk: XXpsk3's; e: tests only, a fixed ephemeral private key."""
        if pattern not in PATTERNS:
            raise NoiseError(f"unknown pattern {pattern}")
        name = f"Noise_{pattern}_25519_ChaChaPoly_SHA256".encode()
        self.h = name + bytes(32 - len(name)) if len(name) <= 32 else hash_(name)
        self._ck = bytearray(self.h)
        self._cs = CipherState()
        self.initiator = initiator
        self._msgs = PATTERNS[pattern]
        self._s = bytearray(s)
        self.spub = public_key(self._s)
        self._psk = bytearray(psk) if psk is not None else None
        self._fixed_e = bytearray(e) if e is not None else None
        self._e: bytearray | None = None
        self.rs: bytes | None = None
        self._re: bytes | None = None
        self._i = 0
        self._failed = False
        if pattern == "XXpsk3" and self._psk is None:
            raise NoiseError("XXpsk3 needs a psk")
        self._mix_hash(prologue)
        if pattern == "IK":
            if initiator:
                if rs is None:
                    raise NoiseError("IK initiator needs the responder's key")
                self.rs = bytes(rs)
                self._mix_hash(self.rs)
            else:
                self._mix_hash(self.spub)

    def _mix_hash(self, d) -> None:
        self.h = hash_(self.h, d)

    def _mix_key(self, ikm) -> None:
        ck, k = hkdf(self._ck, ikm, 2)
        wipe(self._ck)
        self._cs.wipe()
        self._ck = ck
        self._cs = CipherState(k)
        wipe(k)

    def _mix_key_and_hash(self, ikm) -> None:
        ck, th, k = hkdf(self._ck, ikm, 3)
        wipe(self._ck)
        self._cs.wipe()
        self._ck = ck
        self._mix_hash(th)
        wipe(th)
        self._cs = CipherState(k)
        wipe(k)

    def destroy(self) -> None:
        """Wipes every secret (after a failure; split() does it on success)."""
        wipe(self._ck)
        wipe(self._s)
        wipe(self._e)
        wipe(self._psk)
        self._cs.wipe()
        self._failed = True

    def _encrypt_and_hash(self, pt) -> bytes:
        c = self._cs.encrypt_ad(self.h, pt)
        self._mix_hash(c)
        return c

    def _decrypt_and_hash(self, ct) -> bytes:
        h = self.h
        self._mix_hash(ct)
        return self._cs.decrypt_ad(h, ct)

    def _dh_tok(self, t: str) -> None:
        def need(x):
            if x is None:
                raise NoiseError("missing key")
            return x
        if t == "ee":
            priv, pub = need(self._e), need(self._re)
        elif t == "ss":
            priv, pub = self._s, need(self.rs)
        elif t == "es":
            priv, pub = (need(self._e), need(self.rs)) if self.initiator else (self._s, need(self._re))
        else:  # se
            priv, pub = (self._s, need(self._re)) if self.initiator else (need(self._e), need(self.rs))
        d = dh(priv, pub)
        self._mix_key(d)
        wipe(d)

    @property
    def done(self) -> bool:
        return self._i >= len(self._msgs) and not self._failed

    def _my_turn(self) -> bool:
        return (self._i % 2 == 0) == self.initiator

    def write_message(self, payload=b"") -> bytes:
        if self._failed or self._i >= len(self._msgs) or not self._my_turn():
            raise NoiseError("not this side's turn")
        try:
            out = []
            for t in self._msgs[self._i]:
                if t == "e":
                    self._e = bytearray(self._fixed_e) if self._fixed_e is not None else random_bytes(32)
                    epub = public_key(self._e)
                    out.append(epub)
                    self._mix_hash(epub)
                    if self._psk is not None:
                        self._mix_key(epub)
                elif t == "s":
                    out.append(self._encrypt_and_hash(self.spub))
                elif t == "psk":
                    self._mix_key_and_hash(self._psk)
                else:
                    self._dh_tok(t)
            out.append(self._encrypt_and_hash(payload))
            self._i += 1
            return b"".join(out)
        except Exception:
            self._failed = True
            raise

    def read_message(self, msg) -> bytes:
        if self._failed or self._i >= len(self._msgs) or self._my_turn():
            raise NoiseError("not the peer's turn")
        msg = bytes(msg)
        at = 0
        try:
            def take(n):
                nonlocal at
                if len(msg) - at < n:
                    raise NoiseError("short handshake message")
                b = msg[at:at + n]
                at += n
                return b
            for t in self._msgs[self._i]:
                if t == "e":
                    if self._re is not None:
                        raise NoiseError("ephemeral twice")
                    self._re = take(32)
                    self._mix_hash(self._re)
                    if self._psk is not None:
                        self._mix_key(self._re)
                elif t == "s":
                    if self.rs is not None:
                        raise NoiseError("static twice")
                    self.rs = self._decrypt_and_hash(take(32 + TAGLEN if self._cs.k is not None else 32))
                elif t == "psk":
                    self._mix_key_and_hash(self._psk)
                else:
                    self._dh_tok(t)
            rest = msg[at:]
            if self._cs.k is not None and len(rest) < TAGLEN:
                raise NoiseError("short handshake message")
            p = self._decrypt_and_hash(rest)
            self._i += 1
            return p
        except LinkCryptoError as e:
            self._failed = True
            raise NoiseError(str(e)) from None
        except Exception:
            self._failed = True
            raise

    def split(self) -> tuple[CipherState, CipherState, bytearray]:
        """(c1: initiator → responder, c2, the third HKDF output: the pairing's confirmation key). Wipes the secrets."""
        if not self.done:
            raise NoiseError("handshake not finished")
        k1, k2, k3 = hkdf(self._ck, b"", 3)
        wipe(self._ck)
        wipe(self._s)
        wipe(self._e)
        wipe(self._psk)
        self._cs.wipe()
        c1, c2 = CipherState(k1), CipherState(k2)
        wipe(k1)
        wipe(k2)
        return c1, c2, k3
