// Durable messages and files (SPEC §5.8) between the library's Host and the TypeScript device (test/device.ts), over
// real TCP: in order, acknowledged once recorded, resends dropped across a dropped session and a host restart, expiry,
// files in chunks, refusals, BUSY; and host.queue() to the device: kept until acked, LATEST, TTL, resent after a drop.
import { test } from "node:test";
import assert from "node:assert/strict";
import { mkdtempSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createConnection } from "node:net";
import { randomBytes, utf8 } from "../src/crypto.ts";
import { Host, LinkError, type Message, type QueueEvent } from "../src/host.ts";
import { DurableStore } from "../src/durable.ts";
import {
  E, FLAG_DURABLE, FLAG_FILE, KIND, NEVER, T, decodeAck, decodeDurable, decodeFrame, encodeDurable, encodeFrame, fingerprint, type Frame,
} from "../src/proto.ts";
import { RecordReader, writeRecord } from "../src/records.ts";
import { DevicePairing, DeviceSession } from "./device.ts";
import { createServer, type Socket } from "node:net";

const dec = new TextDecoder();

/** A host with a device paired (the device's key and the host's public key), in dataDir. */
async function paired(dataDir = mkdtempSync(join(tmpdir(), "figlink-dur-")), wkey = randomBytes(32), serve?: (h: Host) => void) {
  const host = await Host.open({ appId: "test.durable", name: "Durable host", keyStore: "file", dataDir, advertise: false });
  serve?.(host);
  await host.start();
  if (host.devices().length) return { host, wkey, hostPub: host.pub, dataDir };
  const port: number = await new Promise((ready) => {
    const srv = createServer((sock: Socket) => {
      const w = new DevicePairing(wkey, { name: "figOS-DUR" });
      const rd = new RecordReader(sock);
      let first = true, allowed = false;
      rd.onRecord = (r) => {
        if (first) { first = false; return; }
        for (const out of w.input(r)) writeRecord(sock, out);
        if (w.code && !allowed) { allowed = true; writeRecord(sock, w.allow(["notes"])); }
      };
      sock.on("close", () => srv.close());
    });
    srv.listen(0, () => ready((srv.address() as { port: number }).port));
  });
  await host.pair({ address: `127.0.0.1:${port}`, onCode: () => true });
  return { host, wkey, hostPub: host.pub, dataDir };
}

/** A session from the device, naming "durable"; frames from the host are collected. */
async function connect(port: number, wkey: Uint8Array, hostPub: Uint8Array, features = ["durable"]) {
  const sock = createConnection({ port, host: "127.0.0.1" });
  await new Promise((r) => sock.once("connect", r));
  const rd = new RecordReader(sock);
  const ws = new DeviceSession(wkey, hostPub);
  for (const r of ws.start()) writeRecord(sock, r);
  ws.finish(await rd.next(3000));
  const send = (f: Frame): void => writeRecord(sock, ws.ch.seal(encodeFrame(f)));
  send({ type: T.HELLO, flags: 0, app: 0, id: 0, ref: 0, payload: utf8(JSON.stringify({ link: [1, 0], device: "figOS-DUR", apps: [{ id: "notes", i: 1 }], features })) });
  const hello = decodeFrame(ws.ch.open(await rd.next(3000)));
  const got: Frame[] = [];
  let wake: (() => void) | null = null;
  let closed = false;
  rd.onRecord = (r) => { got.push(decodeFrame(ws.ch.open(r))); wake?.(); };
  rd.drain();
  sock.on("close", () => { closed = true; wake?.(); });
  const until = async (pred: () => boolean, ms = 3000): Promise<void> => {
    const end = Date.now() + ms;
    while (!pred()) {
      if (Date.now() > end) throw new Error("timed out waiting");
      await new Promise<void>((r) => { wake = r; setTimeout(r, 50); });
    }
  };
  const acks = () => got.filter((f) => f.type === T.ACK).map((f) => ({ id: f.id, ref: f.ref, stream: decodeAck(f.payload) }));
  const msg = (stream: number, seq: number, path: string, body: string, o: { kind?: number; left?: number; expires?: number } = {}) =>
    send({ type: T.MSG, flags: FLAG_DURABLE, app: 1, id: seq, ref: 0,
      payload: encodeDurable({ stream, kind: o.kind ?? KIND.QUEUE, expires: o.expires ?? 0, left: o.left ?? NEVER, path, body: utf8(body) }) });
  return { sock, send, got, until, acks, msg, hello: JSON.parse(dec.decode(hello.payload)), isClosed: () => closed, close: () => sock.destroy() };
}

test("device → host: in order, acked once recorded, resends dropped across a drop and a host restart", async () => {
  const seen: Message[] = [];
  const serve = (h: Host) => h.serve("notes", { onMessage: (m) => { seen.push(m); } });
  const { host, wkey, hostPub, dataDir } = await paired(undefined, undefined, serve);
  let d = await connect(host.port, wkey, hostPub);
  assert.deepEqual(d.hello.features, ["durable"]);
  const S = 0x1234abcd;
  d.msg(S, 1, "note/add", '{"text":"one"}');
  d.msg(S, 2, "note/add", '{"text":"two"}');
  await d.until(() => d.acks().length === 2);
  assert.deepEqual(d.acks(), [{ id: 1, ref: 0, stream: S }, { id: 2, ref: 0, stream: S }]);
  assert.deepEqual(seen.map((m) => [m.durable, m.kind, m.msgId, m.text(), m.deadline]),
    [[true, "queue", (BigInt(S) << 32n) | 1n, '{"text":"one"}', Infinity], [true, "queue", (BigInt(S) << 32n) | 2n, '{"text":"two"}', Infinity]]);
  // the ACK for 2 was "lost": the device sends 2 again, and 3, in a new session
  d.close();
  d = await connect(host.port, wkey, hostPub);
  d.msg(S, 2, "note/add", '{"text":"two"}');
  d.msg(S, 3, "note/add", '{"text":"three"}');
  await d.until(() => d.acks().length === 2);
  assert.deepEqual(d.acks(), [{ id: 2, ref: 0, stream: S }, { id: 3, ref: 0, stream: S }]);
  assert.equal(seen.length, 3);
  d.close();
  await host.close();
  // the host restarts: what it handled is still known
  const again = await paired(dataDir, wkey, serve);
  d = await connect(again.host.port, wkey, hostPub);
  d.msg(S, 3, "note/add", '{"text":"three"}');
  d.msg(S, 5, "note/add", '{"text":"five"}');        // 4 expired on the device: numbers may be skipped
  await d.until(() => d.acks().length === 2);
  assert.deepEqual(d.acks(), [{ id: 3, ref: 0, stream: S }, { id: 5, ref: 0, stream: S }]);
  assert.deepEqual(seen.map((m) => JSON.parse(m.text()).text), ["one", "two", "three", "five"]);
  // a new stream (the device was reset): numbers start over
  d.msg(0x55, 1, "note/add", '{"text":"fresh"}');
  await d.until(() => d.acks().length === 3);
  assert.equal(seen.at(-1)!.text(), '{"text":"fresh"}');
  d.close();
  await again.host.close();
});

test("device → host: expired, refused, BUSY, without the feature", async () => {
  const seen: string[] = [];
  let busy = true;
  const { host, wkey, hostPub } = await paired(undefined, undefined, (h) => h.serve("notes", {
    onMessage: (m) => {
      if (m.path === "bad") throw new LinkError(E.UNKNOWN_PATH);
      if (m.path === "later" && busy) { busy = false; throw new LinkError(E.BUSY); }
      seen.push(m.path);
    },
  }));
  let d = await connect(host.port, wkey, hostPub);
  d.msg(7, 1, "old", "{}", { left: 0 });
  d.msg(7, 2, "stale", "{}", { left: 60, expires: Math.floor(Date.now() / 1000) - 5 });
  d.msg(7, 3, "bad", "{}");
  await d.until(() => d.acks().length === 3);
  assert.deepEqual(d.acks().map((a) => [a.id, a.ref]), [[1, E.EXPIRED], [2, E.EXPIRED], [3, E.UNKNOWN_PATH]]);
  assert.deepEqual(seen, []);
  // BUSY: no ACK, the session closes, nothing after it is handled; sent again, it goes through
  d.msg(7, 4, "later", "{}");
  d.msg(7, 5, "after", "{}");
  await d.until(() => d.isClosed());
  assert.equal(d.acks().length, 3);
  assert.deepEqual(seen, []);
  d = await connect(host.port, wkey, hostPub);
  d.msg(7, 4, "later", "{}");
  d.msg(7, 5, "after", "{}");
  await d.until(() => d.acks().length === 2);
  assert.deepEqual(seen, ["later", "after"]);
  // a msg's deadline is passed on
  d.msg(7, 6, "soon", "{}", { left: 30 });
  await d.until(() => d.acks().length === 3);
  d.close();
  // a device that doesn't name the feature mustn't send durable frames: the session closes
  d = await connect(host.port, wkey, hostPub, []);
  d.msg(7, 7, "x", "{}");
  await d.until(() => d.isClosed());
  await host.close();
});

test("device → host: a file in chunks, its meta; too big refused; out of order closes", async () => {
  const files: Message[] = [];
  const { host, wkey, hostPub } = await paired(undefined, undefined, (h) => h.serve("notes", { maxFileBytes: 100_000, onMessage: (m) => { files.push(m); } }));
  let d = await connect(host.port, wkey, hostPub);
  const data = randomBytes(9000), meta = utf8('{"ms":4200}');
  const chunk = (seq: number, off: number, n: number, total = data.length, m = off === 0 ? meta : new Uint8Array(0)) =>
    d.send({ type: T.MSG, flags: FLAG_DURABLE | FLAG_FILE, app: 1, id: seq, ref: 0, payload: encodeDurable({
      stream: 9, kind: KIND.QUEUE, expires: 0, left: NEVER, path: "note/voice", body: data.subarray(off, off + n), file: { total, offset: off, meta: m } }) });
  chunk(1, 0, 4000); chunk(1, 4000, 4000); chunk(1, 8000, 1000);
  await d.until(() => d.acks().length === 1);
  assert.deepEqual(d.acks(), [{ id: 1, ref: 0, stream: 9 }]);
  assert.equal(files.length, 1);
  assert.deepEqual(files[0].body, data);
  assert.deepEqual(files[0].file!.metaJson(), { ms: 4200 });
  // sent again (its ACK lost): acked at its first chunk, the rest ignored
  chunk(1, 0, 4000); chunk(1, 4000, 4000); chunk(1, 8000, 1000);
  await d.until(() => d.acks().length === 2);
  await new Promise((r) => setTimeout(r, 100));
  assert.equal(d.acks().length, 2);
  assert.equal(files.length, 1);
  // too big: TOO_BIG at the first chunk, its later chunks ignored
  chunk(2, 0, 4000, 200_000);
  chunk(2, 4000, 4000, 200_000);
  await d.until(() => d.acks().length === 3);
  await new Promise((r) => setTimeout(r, 100));
  assert.deepEqual(d.acks()[2], { id: 2, ref: E.TOO_BIG, stream: 9 });
  assert.equal(d.acks().length, 3);
  // a chunk out of order closes the session
  chunk(3, 0, 4000);
  chunk(3, 6000, 1000);
  await d.until(() => d.isClosed());
  // a partial file is dropped with its session; sent whole again, it arrives
  d = await connect(host.port, wkey, hostPub);
  chunk(3, 0, 4000); chunk(3, 4000, 4000); chunk(3, 8000, 1000);
  await d.until(() => d.acks().length === 1);
  assert.equal(files.length, 2);
  d.close();
  await host.close();
});

test("host → device: queued until acked, in order, LATEST replaces, TTL, resent after a drop", async () => {
  const { host, wkey, hostPub, dataDir } = await paired(undefined, undefined, (h) => h.serve("notes", {}));
  const events: [string, QueueEvent][] = [];
  host.on("acked", (e) => events.push(["acked", e]));
  host.on("expired", (e) => events.push(["expired", e]));
  const id = host.devices()[0].id;
  const a = host.queue(undefined, "notes", "note/saved", { id: "a" });
  const b = host.queue(id, "notes", "status", { n: 1 }, { latest: true, ttlMs: 60_000 });
  const c = host.queue(id, "notes", "status", { n: 2 }, { latest: true, ttlMs: 60_000 });   // replaces b
  host.queue(id, "notes", "gone", "x", { ttlMs: 1 });
  assert.equal(host.outbox().length, 3);
  await new Promise((r) => setTimeout(r, 1100));
  let d = await connect(host.port, wkey, hostPub);
  await d.until(() => d.got.filter((f) => f.type === T.MSG).length === 2);
  const msgs = d.got.filter((f) => f.type === T.MSG).map((f) => ({ f, d: decodeDurable(f.payload, false) }));
  assert.deepEqual(msgs.map((m) => [m.f.flags, m.d.path, dec.decode(m.d.body), m.d.kind]),
    [[FLAG_DURABLE, "note/saved", '{"id":"a"}', KIND.QUEUE], [FLAG_DURABLE, "status", '{"n":2}', KIND.LATEST]]);
  assert.equal(msgs[0].d.left, NEVER);
  assert.ok(msgs[1].d.left > 50 && msgs[1].d.left <= 60 && msgs[1].d.expires > 0);
  assert.deepEqual(events.map(([k, e]) => [k, e.path, e.status]), [["expired", "gone", E.EXPIRED]]);
  assert.equal((BigInt(msgs[0].d.stream) << 32n) | BigInt(msgs[0].f.id), a);
  assert.equal((BigInt(msgs[1].d.stream) << 32n) | BigInt(msgs[1].f.id), c);
  assert.notEqual(b, c);
  // the device acks only the first, then the session drops: the second comes again in the next one
  d.send({ type: T.ACK, flags: 0, app: 1, id: msgs[0].f.id, ref: 0, payload: Uint8Array.of(0, 0, 0, 0).map((_, i) => (msgs[0].d.stream >>> (24 - 8 * i)) & 255) });
  await new Promise((r) => setTimeout(r, 100));
  assert.equal(host.outbox().length, 1);
  d.close();
  await new Promise((r) => setTimeout(r, 100));
  await host.close();
  // and after a host restart too
  const again = await paired(dataDir, wkey);
  assert.equal(again.host.outbox().length, 1);
  d = await connect(again.host.port, wkey, hostPub);
  await d.until(() => d.got.filter((f) => f.type === T.MSG).length === 1);
  const m2 = decodeDurable(d.got.find((f) => f.type === T.MSG)!.payload, false);
  assert.equal(m2.path, "status");
  const acked: QueueEvent[] = [];
  again.host.on("acked", (e) => acked.push(e));
  const ackFrame = d.got.find((f) => f.type === T.MSG)!;
  d.send({ type: T.ACK, flags: 0, app: 1, id: ackFrame.id, ref: E.OK, payload: Uint8Array.of(m2.stream >>> 24, (m2.stream >>> 16) & 255, (m2.stream >>> 8) & 255, m2.stream & 255) });
  await d.until(() => acked.length === 1);
  assert.equal(acked[0].msgId, c);
  assert.equal(again.host.outbox().length, 0);
  // a new message keeps counting in the same stream
  const n = again.host.queue(undefined, "notes", "note/saved", { id: "d" });
  assert.equal(n >> 32n, c >> 32n);
  assert.ok((n & 0xffffffffn) > (c & 0xffffffffn));
  d.close();
  await again.host.close();
});

test("the durable store keeps what it was told across a reopen", () => {
  const dir = mkdtempSync(join(tmpdir(), "figlink-store-"));
  const s = new DurableStore(join(dir, "durable.json"));
  s.setRx("DEV", "notes", { S: 5, H: 9 });
  assert.deepEqual(new DurableStore(join(dir, "durable.json")).rx("DEV", "notes"), { S: 5, H: 9 });
  assert.equal(fingerprint(randomBytes(32)).length, 16);
});
