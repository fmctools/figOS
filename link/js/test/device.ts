// The device's side of Link in TypeScript, for tests and for writing the vectors: the same steps as the firmware
// (components/figos/link/lk_proto.c), so the C code is checked against what this produces byte for byte. Not a
// public API: hosts never play the device (figos link test does, from the firmware's own code).
import { concat, publicKey, randomBytes, utf8 } from "../src/crypto.ts";
import { Handshake } from "../src/noise.ts";
import { Channel, PAIR_PREAMBLE, PK, codeOf, commitOf, macOf, sessionPreamble } from "../src/proto.ts";

export class DevicePairing {
  hs: Handshake;
  ch!: Channel;
  h!: Uint8Array;
  kc!: Uint8Array;
  nw: Uint8Array;
  nm!: Uint8Array;
  code = "";
  hostPub!: Uint8Array;
  request: unknown;
  key: Uint8Array; info: object;
  constructor(key: Uint8Array, info: object, o: { e?: Uint8Array; nw?: Uint8Array } = {}) {
    this.key = key; this.info = info;
    this.hs = new Handshake({ pattern: "XX", initiator: false, prologue: PAIR_PREAMBLE, s: key, e: o.e });
    this.nw = o.nw ?? randomBytes(16);
  }
  /** Feeds a record from the host; returns the records to send back. */
  input(rec: Uint8Array): Uint8Array[] {
    if (!this.hs.done) {
      this.hs.readMessage(rec);
      if (this.hs.done) {
        this.h = this.hs.h.slice();
        this.hostPub = this.hs.rs!.slice();
        const [c1, c2, kc] = this.hs.split();
        this.ch = new Channel(c2, c1);
        this.kc = kc;
        return [];
      }
      return [this.hs.writeMessage()];
    }
    const pt = this.ch.open(rec);
    const k = pt[0], b = pt.subarray(1);
    if (k === PK.REQ) {
      this.request = JSON.parse(new TextDecoder().decode(b));
      return [this.send(PK.COMMIT, concat(commitOf(this.h, this.nw), utf8(JSON.stringify(this.info))))];
    }
    if (k === PK.NONCE) { this.nm = b.slice(); this.code = codeOf(this.h, this.nm, this.nw); return [this.send(PK.REVEAL, this.nw)]; }
    if (k === PK.CONFIRM) { if (Buffer.compare(Buffer.from(b), Buffer.from(macOf(this.kc, "H", this.h, this.code)))) throw new Error("host MAC"); return []; }
    if (k === PK.DONE) return [this.send(PK.STORED, new Uint8Array(0))];
    if (k === PK.ABORT) throw new Error(`host aborted ${b[0]}`);
    throw new Error(`unexpected ${k}`);
  }
  allow(granted: string[]): Uint8Array { return this.send(PK.CONFIRM, concat(macOf(this.kc, "W", this.h, this.code), utf8(JSON.stringify({ granted })))); }
  send(kind: number, body: Uint8Array): Uint8Array { return this.ch.seal(concat(Uint8Array.of(kind), body)); }
  get pub(): Uint8Array { return publicKey(this.key); }
}

export class DeviceSession {
  hs: Handshake;
  ch!: Channel;
  preamble = sessionPreamble();
  constructor(key: Uint8Array, hostPub: Uint8Array, e?: Uint8Array) {
    this.hs = new Handshake({ pattern: "IK", initiator: true, prologue: this.preamble, s: key, rs: hostPub, e });
  }
  start(): Uint8Array[] { return [this.preamble, this.hs.writeMessage()]; }
  finish(rec: Uint8Array): Uint8Array {
    const v = this.hs.readMessage(rec);
    const [c1, c2] = this.hs.split();
    this.ch = new Channel(c1, c2);
    return v;
  }
}
