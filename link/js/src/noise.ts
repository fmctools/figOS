// The Noise Protocol Framework (revision 34) for figOS Link: XX (pairing), IK (sessions), XXpsk3 (QR pairing, later),
// 25519 / ChaChaPoly / SHA256. The same state machine as the device's (components/figos/link/noise.c), checked against
// the published vectors (link/vectors/noise).
import { LinkCryptoError, TAGLEN, concat, dh, hash, hkdf, open, publicKey, randomBytes, seal, utf8, wipe } from "./crypto.ts";

export type Pattern = "XX" | "IK" | "XXpsk3";
type Tok = "e" | "s" | "ee" | "es" | "se" | "ss" | "psk";
const PATTERNS: Record<Pattern, Tok[][]> = {
  XX: [["e"], ["e", "ee", "s", "es"], ["s", "se"]],
  IK: [["e", "es", "s", "ss"], ["e", "ee", "se"]],
  XXpsk3: [["e"], ["e", "ee", "s", "es"], ["s", "se", "psk"]],
};
const MAXNONCE = 0xffffffffffffffffn;

export class NoiseError extends Error {}

export class CipherState {
  k: Uint8Array | null = null;
  n = 0n;
  constructor(k?: Uint8Array) { if (k) this.k = k; }
  encryptAd(ad: Uint8Array, pt: Uint8Array): Uint8Array {
    if (!this.k) return pt.slice();
    if (this.n === MAXNONCE) throw new NoiseError("nonce exhausted");
    const c = seal(this.k, this.n, ad, pt);
    this.n++;
    return c;
  }
  decryptAd(ad: Uint8Array, ct: Uint8Array): Uint8Array {
    if (!this.k) return ct.slice();
    if (this.n === MAXNONCE) throw new NoiseError("nonce exhausted");
    if (ct.length < TAGLEN) throw new NoiseError("short ciphertext");
    const p = open(this.k, this.n, ad, ct);
    this.n++;
    return p;
  }
  /** Transport messages: a cipher without a key (wiped, or never split) refuses, never passes plaintext through. */
  encrypt(pt: Uint8Array): Uint8Array { if (!this.k) throw new NoiseError("no key"); return this.encryptAd(new Uint8Array(0), pt); }
  decrypt(ct: Uint8Array): Uint8Array { if (!this.k) throw new NoiseError("no key"); return this.decryptAd(new Uint8Array(0), ct); }
  rekey(): void {
    if (!this.k) return;
    const out = seal(this.k, MAXNONCE, new Uint8Array(0), new Uint8Array(32));
    wipe(this.k);
    this.k = out.slice(0, 32);
  }
  wipe(): void { wipe(this.k ?? undefined); this.k = null; }
}

export interface HandshakeOptions {
  pattern: Pattern;
  initiator: boolean;
  prologue: Uint8Array;
  s: Uint8Array;                 // this side's static private key
  rs?: Uint8Array;               // the responder's static public key (an IK initiator knows it)
  psk?: Uint8Array;              // XXpsk3
  e?: Uint8Array;                // tests only: a fixed ephemeral private key
}

export class Handshake {
  private cs = new CipherState();
  private ck: Uint8Array;
  h: Uint8Array;
  private s: Uint8Array;
  readonly spub: Uint8Array;
  private e: Uint8Array | null = null;
  private fixedE: Uint8Array | null;
  rs: Uint8Array | null = null;
  private re: Uint8Array | null = null;
  private psk: Uint8Array | null;
  readonly initiator: boolean;
  private readonly msgs: Tok[][];
  private i = 0;
  private failed = false;

  constructor(o: HandshakeOptions) {
    const name = utf8(`Noise_${o.pattern}_25519_ChaChaPoly_SHA256`);
    this.h = name.length <= 32 ? concat(name, new Uint8Array(32 - name.length)) : hash(name);
    this.ck = this.h.slice();
    this.initiator = o.initiator;
    this.msgs = PATTERNS[o.pattern];
    this.s = o.s.slice();
    this.spub = publicKey(this.s);
    this.psk = o.psk ? o.psk.slice() : null;
    this.fixedE = o.e ? o.e.slice() : null;
    if (o.pattern === "XXpsk3" && !this.psk) throw new NoiseError("XXpsk3 needs a psk");
    this.mixHash(o.prologue);
    if (o.pattern === "IK") {
      if (o.initiator) {
        if (!o.rs) throw new NoiseError("IK initiator needs the responder's key");
        this.rs = o.rs.slice();
        this.mixHash(this.rs);
      } else this.mixHash(this.spub);
    }
  }

  private mixHash(d: Uint8Array): void { this.h = hash(this.h, d); }
  private mixKey(ikm: Uint8Array): void {
    const [ck, k] = hkdf(this.ck, ikm, 2);
    wipe(this.ck); this.cs.wipe();
    this.ck = ck; this.cs = new CipherState(k);
  }
  private mixKeyAndHash(ikm: Uint8Array): void {
    const [ck, th, k] = hkdf(this.ck, ikm, 3);
    wipe(this.ck); this.cs.wipe();
    this.ck = ck; this.mixHash(th); wipe(th); this.cs = new CipherState(k);
  }
  /** Wipes every secret (after a failure; split() does it on success). */
  destroy(): void { wipe(this.ck); wipe(this.s); wipe(this.e ?? undefined); wipe(this.psk ?? undefined); this.cs.wipe(); this.failed = true; }
  private encryptAndHash(pt: Uint8Array): Uint8Array { const c = this.cs.encryptAd(this.h, pt); this.mixHash(c); return c; }
  private decryptAndHash(ct: Uint8Array): Uint8Array { const h = this.h; this.mixHash(ct); return this.cs.decryptAd(h, ct); }

  private dhTok(t: Tok): void {
    const need = (x: Uint8Array | null): Uint8Array => { if (!x) throw new NoiseError("missing key"); return x; };
    let priv: Uint8Array, pub: Uint8Array;
    if (t === "ee") { priv = need(this.e); pub = need(this.re); }
    else if (t === "ss") { priv = this.s; pub = need(this.rs); }
    else if (t === "es") { if (this.initiator) { priv = need(this.e); pub = need(this.rs); } else { priv = this.s; pub = need(this.re); } }
    else { if (this.initiator) { priv = this.s; pub = need(this.re); } else { priv = need(this.e); pub = need(this.rs); } }
    const d = dh(priv, pub);
    this.mixKey(d);
    wipe(d);
  }

  get done(): boolean { return this.i >= this.msgs.length && !this.failed; }
  private myTurn(): boolean { return (this.i % 2 === 0) === this.initiator; }

  writeMessage(payload: Uint8Array = new Uint8Array(0)): Uint8Array {
    if (this.failed || this.i >= this.msgs.length || !this.myTurn()) throw new NoiseError("not this side's turn");
    try {
      const out: Uint8Array[] = [];
      for (const t of this.msgs[this.i]) {
        if (t === "e") {
          this.e = this.fixedE ?? randomBytes(32);
          const epub = publicKey(this.e);
          out.push(epub); this.mixHash(epub);
          if (this.psk) this.mixKey(epub);
        } else if (t === "s") out.push(this.encryptAndHash(this.spub));
        else if (t === "psk") this.mixKeyAndHash(this.psk!);
        else this.dhTok(t);
      }
      out.push(this.encryptAndHash(payload));
      this.i++;
      return concat(...out);
    } catch (e) { this.failed = true; throw e; }
  }

  readMessage(msg: Uint8Array): Uint8Array {
    if (this.failed || this.i >= this.msgs.length || this.myTurn()) throw new NoiseError("not the peer's turn");
    try {
      let at = 0;
      const take = (n: number): Uint8Array => {
        if (msg.length - at < n) throw new NoiseError("short handshake message");
        const b = msg.subarray(at, at + n); at += n; return b;
      };
      for (const t of this.msgs[this.i]) {
        if (t === "e") {
          if (this.re) throw new NoiseError("ephemeral twice");
          this.re = take(32).slice(); this.mixHash(this.re);
          if (this.psk) this.mixKey(this.re);
        } else if (t === "s") {
          if (this.rs) throw new NoiseError("static twice");
          this.rs = this.decryptAndHash(take(this.cs.k ? 32 + TAGLEN : 32).slice());
        } else if (t === "psk") this.mixKeyAndHash(this.psk!);
        else this.dhTok(t);
      }
      const rest = msg.subarray(at);
      if (this.cs.k && rest.length < TAGLEN) throw new NoiseError("short handshake message");
      const p = this.decryptAndHash(rest.slice());
      this.i++;
      return p;
    } catch (e) {
      this.failed = true;
      if (e instanceof LinkCryptoError) throw new NoiseError(e.message);
      throw e;
    }
  }

  /** [c1 (initiator → responder), c2, extra (HKDF's third output: the pairing confirmation key)]. Wipes the secrets. */
  split(): [CipherState, CipherState, Uint8Array] {
    if (!this.done) throw new NoiseError("handshake not finished");
    const [k1, k2, k3] = hkdf(this.ck, new Uint8Array(0), 3);
    wipe(this.ck); wipe(this.s); wipe(this.e ?? undefined); wipe(this.psk ?? undefined); this.cs.wipe();
    return [new CipherState(k1), new CipherState(k2), k3];
  }
}
