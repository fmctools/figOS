// The TypeScript Noise state machine against the published vectors (link/vectors/noise/cacophony.json).
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { fromHex, toHex } from "../src/crypto.ts";
import { Handshake, type Pattern } from "../src/noise.ts";

const vectors = JSON.parse(readFileSync(new URL("../../vectors/noise/cacophony.json", import.meta.url), "utf8")).vectors;

for (const v of vectors) {
  test(v.protocol_name, () => {
    const pattern = v.protocol_name.split("_")[1] as Pattern;
    const psk = v.init_psks ? fromHex(v.init_psks[0]) : undefined;
    const I = new Handshake({ pattern, initiator: true, prologue: fromHex(v.init_prologue), s: fromHex(v.init_static), e: fromHex(v.init_ephemeral),
      rs: v.init_remote_static ? fromHex(v.init_remote_static) : undefined, psk });
    const R = new Handshake({ pattern, initiator: false, prologue: fromHex(v.resp_prologue), s: fromHex(v.resp_static), e: fromHex(v.resp_ephemeral), psk });
    let ciphers: ReturnType<Handshake["split"]>[] | null = null;
    v.messages.forEach((m: { payload: string; ciphertext: string }, i: number) => {
      const fromI = i % 2 === 0;
      if (!ciphers) {
        const [w, r] = fromI ? [I, R] : [R, I];
        const c = w.writeMessage(fromHex(m.payload));
        assert.equal(toHex(c), m.ciphertext);
        assert.equal(toHex(r.readMessage(c)), m.payload);
        if (I.done && R.done) {
          assert.equal(toHex(I.h), v.handshake_hash);
          ciphers = [I.split(), R.split()];
        }
      } else {
        const [ic, rc] = ciphers;
        const w = fromI ? ic[0] : rc[1], r = fromI ? rc[0] : ic[1];
        const c = w.encrypt(fromHex(m.payload));
        assert.equal(toHex(c), m.ciphertext);
        assert.equal(toHex(r.decrypt(c)), m.payload);
      }
    });
  });
}
