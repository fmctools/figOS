// Writes link/vectors/{pairing,session,frames}.json: Link's own vectors, from fixed keys, ephemerals and nonces.
// The C device (tools/link/test_link.c) must produce every device record byte for byte; test/vectors.test.ts checks
// this library against the same file. Run: node test/gen-vectors.ts
import { writeFileSync } from "node:fs";
import { pathToFileURL } from "node:url";
import { concat, fromHex, hash, publicKey, toHex, utf8 } from "../src/crypto.ts";
import { CipherState, Handshake } from "../src/noise.ts";
import {
  Channel, E, FLAG_DURABLE, FLAG_FILE, FLAG_PONG, KIND, NEVER, PAIR_PREAMBLE, PK, T, codeOf, commitOf, encodeAck, encodeDurable, encodeFrame,
  encodeMsg, encodeReq, fingerprint, macOf, sessionPreamble, type Durable,
} from "../src/proto.ts";
import { rxDecide, type RxState } from "../src/durable.ts";
import { DevicePairing, DeviceSession } from "./device.ts";

const k = (label: string): Uint8Array => hash(utf8(`figlink vectors ${label}`));   // deterministic 32-byte values
const deviceKey = k("device static"), hostKey = k("host static");
const out = process.env.LINK_VECTORS_OUT ? pathToFileURL(process.env.LINK_VECTORS_OUT.replace(/[\\/]?$/, "/")) : new URL("../../vectors/", import.meta.url);
type Rec = { from: "host" | "device"; hex: string; note: string };

// ----- pairing -----
{
  const recs: Rec[] = [];
  const hostE = k("pair host e"), deviceE = k("pair device e"), nm = hash(utf8("nm")).slice(0, 16), nw = hash(utf8("nw")).slice(0, 16);
  const deviceInfo = { name: "figOS-" + fingerprint(publicKey(deviceKey)).slice(0, 4), os: "figOS" };
  const W = new DevicePairing(deviceKey, deviceInfo, { e: deviceE, nw });
  const H = new Handshake({ pattern: "XX", initiator: true, prologue: PAIR_PREAMBLE, s: hostKey, e: hostE });
  const host = (hex: Uint8Array, note: string): Uint8Array[] => { recs.push({ from: "host", hex: toHex(hex), note }); return note === "preamble" ? [] : W.input(hex); };
  const device = (r: Uint8Array, note: string): Uint8Array => { recs.push({ from: "device", hex: toHex(r), note }); return r; };
  host(PAIR_PREAMBLE, "preamble");
  const m2 = host(H.writeMessage(), "XX message 1 (e)");
  H.readMessage(device(m2[0], "XX message 2 (e, ee, s, es)"));
  host(H.writeMessage(), "XX message 3 (s, se)");
  const h = H.h.slice();
  const [c1, c2, kc] = H.split();
  const ch = new Channel(c1, c2);
  const req = { name: "Hello host", computer: "Test Mac", platform: "macos", port: 49152, apps: [{ id: "hello", caps: ["hello.ping"] }, { id: "notes", caps: [] }], lib: "@figos/link 0.1" };
  const commit = host(ch.seal(concat(Uint8Array.of(PK.REQ), utf8(JSON.stringify(req)))), "REQ");
  ch.open(device(commit[0], "COMMIT (Cw ‖ device info)"));
  const reveal = host(ch.seal(concat(Uint8Array.of(PK.NONCE), nm)), "NONCE (Nm)");
  ch.open(device(reveal[0], "REVEAL (Nw)"));
  const code = codeOf(h, nm, nw);
  ch.open(device(W.allow(["hello"]), "the device's CONFIRM, after Allow (MAC ‖ granted)"));
  host(ch.seal(concat(Uint8Array.of(PK.CONFIRM), macOf(kc, "H", h, code))), "the host's CONFIRM");
  const stored = host(ch.seal(Uint8Array.of(PK.DONE)), "DONE");
  ch.open(device(stored[0], "STORED"));
  writeFileSync(new URL("pairing.json", out), JSON.stringify({
    about: "A whole pairing (link/SPEC.md §4) from fixed keys: every record in order, as it goes on the wire (without TCP's length prefix).",
    device_static: toHex(deviceKey), host_static: toHex(hostKey), device_ephemeral: toHex(deviceE), host_ephemeral: toHex(hostE),
    nm: toHex(nm), nw: toHex(nw), device_info: JSON.stringify(deviceInfo), granted: ["hello"],
    handshake_hash: toHex(h), commitment: toHex(commitOf(h, nw)), code, confirm_key: toHex(kc),
    mac_device: toHex(macOf(kc, "W", h, code)), mac_host: toHex(macOf(kc, "H", h, code)),
    host_request: req, records: recs,
  }, null, 1) + "\n");
}

// ----- a session -----
{
  const recs: Rec[] = [];
  const deviceE = k("session device e"), hostE = k("session host e");
  const ws = new DeviceSession(deviceKey, publicKey(hostKey), deviceE);
  const [pre, m1] = ws.start();
  recs.push({ from: "device", hex: toHex(pre), note: "preamble (the prologue): figlink, TCP, one version 1.0" });
  recs.push({ from: "device", hex: toHex(m1), note: "IK message 1 (e, es, s, ss)" });
  const H = new Handshake({ pattern: "IK", initiator: false, prologue: sessionPreamble(), s: hostKey, e: hostE });
  H.readMessage(m1);
  const m2 = H.writeMessage(Uint8Array.of(1, 0));
  recs.push({ from: "host", hex: toHex(m2), note: "IK message 2 (e, ee, se), payload: version 1.0" });
  ws.finish(m2);
  const [c1, c2] = H.split();
  const hostCh = new Channel(c2, c1);
  const frames: { from: "host" | "device"; frame: object; note: string }[] = [];
  const send = (from: "host" | "device", f: { type: number; flags?: number; app?: number; id?: number; ref?: number; payload: Uint8Array }, note: string): void => {
    const fr = { type: f.type, flags: f.flags ?? 0, app: f.app ?? 0, id: f.id ?? 0, ref: f.ref ?? 0, payload: f.payload };
    const pt = encodeFrame(fr);
    const rec = from === "device" ? ws.ch.seal(pt) : hostCh.seal(pt);
    (from === "device" ? hostCh : ws.ch).open(rec);
    recs.push({ from, hex: toHex(rec), note });
    frames.push({ from, frame: { ...fr, payload: toHex(fr.payload) }, note });
  };
  send("device", { type: T.HELLO, payload: utf8(JSON.stringify({ link: [1, 0], device: "figOS-TEST", os: "figOS", apps: [{ id: "hello", i: 1, v: 1 }] })) }, "the device's HELLO");
  send("host", { type: T.HELLO, payload: utf8(JSON.stringify({ link: [1, 0], name: "Hello host", computer: "Test Mac", serves: [{ id: "hello", caps: ["hello.ping"], v: 1 }], features: [] })) }, "the host's HELLO");
  send("device", { type: T.REQ, app: 1, id: 1, payload: encodeReq(1000, 0x0102030405060708n, "ping", utf8('{"n":1}')) }, "REQ hello ping");
  send("host", { type: T.RSP, app: 1, id: 1, payload: utf8('{"pong":1}') }, "RSP ok");
  send("host", { type: T.MSG, app: 1, id: 1, payload: encodeMsg(0x01020304, "time", utf8("12:00")) }, "MSG hello time");
  send("device", { type: T.PING, id: 9, payload: new Uint8Array(0) }, "PING");
  send("host", { type: T.PING, flags: FLAG_PONG, id: 9, payload: new Uint8Array(0) }, "PONG");
  send("device", { type: T.MSG, app: 0, id: 2, payload: encodeMsg(7, "sys/forget", new Uint8Array(0)) }, "MSG sys/forget (the device forgot the host)");
  writeFileSync(new URL("session.json", out), JSON.stringify({
    about: "A session (link/SPEC.md §5) from fixed keys: the device connects, IK, HELLOs, a request, a message, PING, forget. Records without TCP's length prefix.",
    device_static: toHex(deviceKey), host_static: toHex(hostKey), host_public: toHex(publicKey(hostKey)), device_ephemeral: toHex(deviceE), host_ephemeral: toHex(hostE),
    handshake_hash: toHex(H.h), records: recs, frames,
  }, null, 1) + "\n");
}

// ----- frames, payloads, rekey, refusals -----
{
  const ok = [
    { type: T.HELLO, flags: 0, app: 0, id: 0, ref: 0, payload: "7b7d" },
    { type: T.REQ, flags: 0, app: 3, id: 0xdeadbeef, ref: 0, payload: toHex(encodeReq(1000, 0x1122334455667788n, "act", utf8('{"id":"playpause"}'))) },
    { type: T.RSP, flags: 0, app: 3, id: 0xdeadbeef, ref: 9, payload: toHex(utf8("locked")) },
    { type: T.ERR, flags: 0, app: 2, id: 5, ref: 10, payload: "" },
  ].map((f) => ({ ...f, hex: toHex(encodeFrame({ ...f, payload: fromHex(f.payload) })) }));
  const bad = [
    { hex: "1000000000000000000000", why: "11 bytes: shorter than a header" },
    { hex: "200000000000000000000000", why: "frame version 2" },
    { hex: "1000000000000000000001", why: "length says 1, no payload" },
    { hex: "100000000000000000000000ff", why: "a byte past the length" },
  ];
  const badPaths = ["", "/abs", "UPPER", "sp ace", "a".repeat(48), "é", "a//b", "a/", "..", "a/../b", "./a"];
  const ck = k("rekey");
  const c = new CipherState(ck.slice());
  c.rekey();
  writeFileSync(new URL("frames.json", out), JSON.stringify({
    about: "Frame encodings (link/SPEC.md §5.2), frames that must be refused, paths that must be refused, Noise's Rekey.",
    frames: ok, refuse: bad, refuse_paths: badPaths, rekey: { key: toHex(ck), rekeyed: toHex(c.k!) },
  }, null, 1) + "\n");
}
// ----- durable messages and files (§5.8) -----
{
  const A = 0x0a0b0c0d, B = 0x77665544, NOW = 1792392233;
  type F = { type: number; flags: number; app: number; id: number; ref: number; payload: Uint8Array };
  const msg = (seq: number, d: Omit<Durable, "body"> & { body: string | Uint8Array }): F => ({ type: T.MSG, flags: FLAG_DURABLE | (d.file ? FLAG_FILE : 0), app: 1, id: seq, ref: 0,
    payload: encodeDurable({ ...d, body: typeof d.body === "string" ? utf8(d.body) : d.body }) });
  const ack = (seq: number, stream: number, ref = 0): F => ({ type: T.ACK, flags: 0, app: 1, id: seq, ref, payload: encodeAck(stream) });
  const fields = (d: Omit<Durable, "body"> & { body: string | Uint8Array }) => ({
    stream: d.stream, kind: d.kind, expires: d.expires, left: d.left, path: d.path, body: toHex(typeof d.body === "string" ? utf8(d.body) : d.body),
    ...(d.file ? { total: d.file.total, offset: d.file.offset, meta: toHex(d.file.meta) } : {}),
  });
  const hexOf = (f: F): string => toHex(encodeFrame(f));
  const q = (stream: number, path: string, body: string, o: Partial<Durable> = {}) => ({ stream, kind: KIND.QUEUE, expires: 0, left: NEVER, path, body, ...o });
  const audio = k("voice data 1").slice(0, 32), audio2 = k("voice data 2"), audioAll = concat(audio, audio2, audio);
  const fileParts = (stream: number) => [
    q(stream, "note/voice", "", { body: audio, file: { total: audioAll.length, offset: 0, meta: utf8('{"id":"n7","ms":2100}') } } as Partial<Durable>),
    q(stream, "note/voice", "", { body: audio2, file: { total: audioAll.length, offset: 32, meta: new Uint8Array(0) } } as Partial<Durable>),
    q(stream, "note/voice", "", { body: audio, file: { total: audioAll.length, offset: 64, meta: new Uint8Array(0) } } as Partial<Durable>),
  ];
  const named: { note: string; seq: number; d: ReturnType<typeof q> }[] = [
    { note: "QUEUE, never expires", seq: 1, d: q(A, "note/add", '{"id":"n1","text":"Buy milk"}') },
    { note: "LATEST with a UTC deadline and 600 s left", seq: 2, d: { ...q(A, "status", '{"n":2}'), kind: KIND.LATEST, expires: NOW + 600, left: 600 } },
    { note: "QUEUE with 30 s left and no UTC deadline (the device's clock isn't valid)", seq: 3, d: { ...q(A, "note/add", "{}"), left: 30 } },
    ...fileParts(A).map((d, i) => ({ note: `a file's chunk ${i + 1} of 3${i ? "" : ", with its meta"}`, seq: 4, d })),
  ];
  const frames = named.map(({ note, seq, d }) => { const f = msg(seq, d as never); return { note, type: f.type, flags: f.flags, app: f.app, id: f.id, ref: f.ref, payload: toHex(f.payload), hex: hexOf(f), fields: fields(d as never) }; });
  const acks = [
    { note: "handled, OK", ...ack(1, A) },
    { note: "past its time", ...ack(3, A, E.EXPIRED) },
    { note: "a file too big", ...ack(4, A, E.TOO_BIG) },
  ].map((a) => ({ note: a.note, app: a.app, id: a.id, ref: a.ref, stream: A, hex: hexOf(a) }));

  // the receiver's runs: what it delivers and acknowledges for a sequence of frames (handlers succeed)
  type Expect = { deliver: { path: string; body: string; msgId: string; meta?: string } } | { ack: { id: number; ref: number; stream: number } };
  const run = (note: string, start: RxState, list: [number, ReturnType<typeof q>][], o: { clockValid?: boolean; now?: number } = {}) => {
    let st = { ...start };
    const expect: Expect[] = [];
    let asm: { seq: number; parts: Uint8Array[]; meta: Uint8Array; total: number } | null = null;
    for (const [seq, d] of list) {
      const file = (d as Durable).file;
      const r = rxDecide(st, d.stream, seq, d.left, d.expires, o.now ?? NOW, o.clockValid ?? true);
      if (r.decision === "dup") { if (!file || file.offset === 0) expect.push({ ack: { id: r.st.H, ref: 0, stream: d.stream } }); st = r.st; continue; }
      let body = typeof d.body === "string" ? utf8(d.body) : d.body, meta: Uint8Array | undefined;
      if (file) {
        if (file.offset === 0) asm = { seq, parts: [], meta: file.meta, total: file.total };
        asm!.parts.push(body);
        if (asm!.parts.reduce((n, x) => n + x.length, 0) < asm!.total) continue;
        body = concat(...asm!.parts); meta = asm!.meta; asm = null;
      }
      st = { S: r.st.S, H: seq };
      if (r.decision === "expired") { expect.push({ ack: { id: seq, ref: E.EXPIRED, stream: d.stream } }); continue; }
      expect.push({ deliver: { path: d.path, body: toHex(body), msgId: ((BigInt(d.stream) << 32n) | BigInt(seq)).toString(), ...(meta ? { meta: toHex(meta) } : {}) } });
      expect.push({ ack: { id: seq, ref: 0, stream: d.stream } });
    }
    return { note, start, clock_valid: o.clockValid ?? true, now: o.now ?? NOW, frames: list.map(([seq, d]) => hexOf(msg(seq, d as never))), expect, end: st };
  };
  const receiver = [
    run("in order from a fresh state", { S: 0, H: 0 }, [[1, q(A, "note/add", "one")], [2, q(A, "note/add", "two")]]),
    run("a resend after a lost ACK is acked again, not delivered", { S: A, H: 2 }, [[2, q(A, "note/add", "two")], [3, q(A, "note/add", "three")]]),
    run("numbers may be skipped (expired or replaced on the sender)", { S: A, H: 3 }, [[6, q(A, "note/add", "six")]]),
    run("a new stream starts over", { S: A, H: 6 }, [[1, q(B, "note/add", "after a reset")]]),
    run("expired: no time left, or past its UTC deadline", { S: A, H: 6 }, [[7, { ...q(A, "x", "{}"), left: 0 }], [8, { ...q(A, "y", "{}"), left: 60, expires: NOW - 1 }], [9, { ...q(A, "z", "{}"), left: 60, expires: NOW + 60 }]]),
    run("a receiver whose clock isn't valid goes by left alone", { S: A, H: 6 }, [[7, { ...q(A, "y", "{}"), left: 60, expires: NOW - 1 }]], { clockValid: false }),
    run("a file in three chunks, delivered whole with its meta", { S: A, H: 3 }, fileParts(A).map((d) => [4, d] as [number, ReturnType<typeof q>])),
    run("a file sent again: acked at its first chunk, the rest ignored", { S: A, H: 4 }, fileParts(A).map((d) => [4, d] as [number, ReturnType<typeof q>])),
  ];
  writeFileSync(new URL("durable.json", out), JSON.stringify({
    about: "Durable messages and files (link/SPEC.md §5.8): frame encodings with their fields, ACKs, and receiver runs (from a start state {S, H} and a clock, the frames in order; what is delivered and what is acked, handlers succeeding; the end state).",
    frames, acks, receiver,
  }, null, 1) + "\n");
}
console.log("wrote link/vectors/pairing.json, session.json, frames.json, durable.json");
