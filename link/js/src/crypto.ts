// figOS Link's primitives for hosts (link/SPEC.md §2): X25519, ChaCha20-Poly1305 with Noise's nonce, SHA-256, HMAC and
// Noise's HKDF, from the audited @noble libraries. Nothing here is hand-rolled.
import { x25519 } from "@noble/curves/ed25519";
import { chacha20poly1305 } from "@noble/ciphers/chacha";
import { sha256 } from "@noble/hashes/sha2";
import { hmac } from "@noble/hashes/hmac";
import { randomBytes as nodeRandom, timingSafeEqual } from "node:crypto";

export const DHLEN = 32;
export const TAGLEN = 16;

export function concat(...parts: Uint8Array[]): Uint8Array {
  let n = 0;
  for (const p of parts) n += p.length;
  const out = new Uint8Array(n);
  let at = 0;
  for (const p of parts) { out.set(p, at); at += p.length; }
  return out;
}

export const utf8 = (s: string): Uint8Array => new TextEncoder().encode(s);

export function hash(...parts: Uint8Array[]): Uint8Array { return sha256(concat(...parts)); }
export function mac(key: Uint8Array, ...parts: Uint8Array[]): Uint8Array { return hmac(sha256, key, concat(...parts)); }

/** Noise's HKDF(ck, ikm, n): n outputs of 32 bytes. */
export function hkdf(ck: Uint8Array, ikm: Uint8Array, n: 2 | 3): Uint8Array[] {
  const temp = mac(ck, ikm);
  try {
    const o1 = mac(temp, Uint8Array.of(1));
    const o2 = mac(temp, o1, Uint8Array.of(2));
    if (n === 2) return [o1, o2];
    return [o1, o2, mac(temp, o2, Uint8Array.of(3))];
  } finally { temp.fill(0); }
}

export function publicKey(priv: Uint8Array): Uint8Array { return x25519.getPublicKey(priv); }

/** DH(priv, pub); throws on an all-zero result (a low-order point), which is fatal. */
export function dh(priv: Uint8Array, pub: Uint8Array): Uint8Array {
  let out: Uint8Array;
  try { out = x25519.getSharedSecret(priv, pub); } catch { throw new LinkCryptoError("DH result is zero"); }
  if (out.every((b) => b === 0)) throw new LinkCryptoError("DH result is zero");
  return out;
}

function nonce(n: bigint): Uint8Array {
  const b = new Uint8Array(12);
  new DataView(b.buffer).setBigUint64(4, n, true);
  return b;
}
export function seal(key: Uint8Array, n: bigint, ad: Uint8Array, pt: Uint8Array): Uint8Array {
  return chacha20poly1305(key, nonce(n), ad).encrypt(pt);
}
/** Throws LinkCryptoError when it doesn't authenticate. */
export function open(key: Uint8Array, n: bigint, ad: Uint8Array, ct: Uint8Array): Uint8Array {
  try { return chacha20poly1305(key, nonce(n), ad).decrypt(ct); } catch { throw new LinkCryptoError("ciphertext did not authenticate"); }
}

export function randomBytes(n: number): Uint8Array { return new Uint8Array(nodeRandom(n)); }
export function equal(a: Uint8Array, b: Uint8Array): boolean { return a.length === b.length && timingSafeEqual(a, b); }
export function wipe(b: Uint8Array | undefined): void { if (b) b.fill(0); }

export class LinkCryptoError extends Error {}

export const toHex = (b: Uint8Array): string => Buffer.from(b).toString("hex");
export const fromHex = (s: string): Uint8Array => new Uint8Array(Buffer.from(s, "hex"));
