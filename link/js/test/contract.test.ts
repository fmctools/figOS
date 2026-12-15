// What a request and a stored trust state promise (link/SPEC.md §5.5, §7): answers matched by session, app and id,
// timeouts checked both ways, the sender's operation id, bounded queues, the clock that doesn't jump, durable trust.
import { test } from "node:test";
import assert from "node:assert/strict";
import { existsSync, mkdtempSync, readFileSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { randomBytes, utf8 } from "../src/crypto.ts";
import { Host, LinkError, type Request } from "../src/host.ts";
import { E, T, decodeReq, encodeAck, encodeReq } from "../src/proto.ts";
import { newHost, pairingDevice, session } from "./helpers.ts";

async function paired(dataDir?: string) {
  const host = await newHost("Test host", dataDir);
  const key = randomBytes(32);
  const pw = await pairingDevice(key, ["hello"]);
  const info = await host.pair({ address: `127.0.0.1:${pw.port}`, onCode: () => true });
  const w = await pw.done;
  const s = await session(host.port, key, w.hostPub, [{ id: "hello", i: 1 }, { id: "other", i: 2 }]);
  return { host, s, id: info.id };
}

test("an answer counts only for its own app and id", async () => {
  const { host, s, id } = await paired();
  const p = host.request(id, "hello", "time", "", { timeoutMs: 3000 });
  const q = await s.next();
  s.send(T.RSP, 2, q.id, utf8("from the wrong app"));
  s.send(T.RSP, 0, q.id, utf8("from the system"));
  s.send(T.RSP, 1, q.id + 1, utf8("the wrong id"));
  s.send(T.RSP, 1, q.id, utf8("right"));
  assert.equal((await p).text(), "right");
  s.sock.destroy(); await host.close();
});

test("an ERR for a request ends it at once", async () => {
  const { host, s, id } = await paired();
  const p = host.request(id, "hello", "time", "", { timeoutMs: 3000 });
  const q = await s.next();
  s.send(T.ERR, 1, q.id, utf8("no such app"), E.UNKNOWN_APP);
  await assert.rejects(p, (e: LinkError) => e.code === E.UNKNOWN_APP);
  s.sock.destroy(); await host.close();
});

test("timeouts are checked both ways; a request's id is the sender's", async () => {
  const { host, s, id } = await paired();
  for (const t of [0, -1, 60_001, 1.5]) assert.throws(() => host.request(id, "hello", "x", "", { timeoutMs: t }), RangeError);
  let handled = 0;
  host.serve("hello", { caps: [], onRequest: (r: Request) => { handled++; return String(r.msgId); } });
  for (const [i, t] of [0, 60_001, 0xffffffff].entries()) {
    s.send(T.REQ, 1, 20 + i, encodeReq(t, 5n, "ping", new Uint8Array(0)));
    const r = await s.next();
    assert.equal(r.type, T.RSP); assert.equal(r.ref, E.EXPIRED);
  }
  assert.equal(handled, 0);
  const op = 0x1234567890abcdefn;
  s.send(T.REQ, 1, 30, encodeReq(60_000, op, "ping", new Uint8Array(0)));
  const r = await s.next();
  assert.equal(r.ref, E.OK); assert.equal(new TextDecoder().decode(r.payload), String(op));
  // and a host's own: new each time, or the one the caller gives
  const a = host.request(id, "hello", "a", "", { timeoutMs: 50 }).catch(() => {});
  const b = host.request(id, "hello", "b", "", { timeoutMs: 50, opId: 77n }).catch(() => {});
  const oa = decodeReq((await s.next()).payload).op, ob = decodeReq((await s.next()).payload).op;
  assert.notEqual(oa, 0n); assert.equal(ob, 77n);
  await a; await b;
  s.sock.destroy(); await host.close();
});

test("requests waiting and the outbox are bounded", async () => {
  const dir = mkdtempSync(join(tmpdir(), "figlink-"));
  const host0 = await newHost("Test host", dir);
  await host0.close();
  const { host, s, id } = await paired();
  const all = Array.from({ length: 64 }, () => host.request(id, "hello", "wait", "", { timeoutMs: 100 }).catch(() => {}));
  assert.throws(() => host.request(id, "hello", "wait", "", { timeoutMs: 100 }), (e: LinkError) => e.code === E.BUSY);
  await Promise.all(all);
  const small = await Host.open({ appId: "test.small", name: "Small", keyStore: "file", dataDir: dir, advertise: false, outboxMessages: 2 });
  small.serve("hello", {});
  await small.start();
  const key = randomBytes(32);
  const pw = await pairingDevice(key, ["hello"]);
  const info = await small.pair({ address: `127.0.0.1:${pw.port}`, onCode: () => true });
  await pw.done;
  small.queue(info.id, "hello", "a", "1"); small.queue(info.id, "hello", "b", "2");
  assert.throws(() => small.queue(info.id, "hello", "c", "3"), (e: LinkError) => e.code === E.FULL);
  s.sock.destroy(); await host.close(); await small.close();
});

test("a wall clock that jumps moves no deadline", async () => {
  const { host, s, id } = await paired();
  const real = Date.now;
  let seen = -1;
  host.serve("hello", { caps: [], onRequest: (r: Request) => { seen = r.leftMs(); return "ok"; } });
  try {
    Date.now = () => real() + 3_600_000;           // an hour ahead: every wall-clock deadline would be gone
    s.send(T.REQ, 1, 40, encodeReq(5000, 1n, "ping", new Uint8Array(0)));
    assert.equal((await s.next()).ref, E.OK);
    assert.ok(seen > 4000 && seen <= 5000, `left ${seen}`);
    const p = host.request(id, "hello", "time", "", { timeoutMs: 2000 });
    const q = await s.next();
    Date.now = () => real() - 3_600_000;
    s.send(T.RSP, 1, q.id, utf8("still"));
    assert.equal((await p).text(), "still");
    assert.ok(host.connected(id));
  } finally { Date.now = real; }
  s.sock.destroy(); await host.close();
});

test("whom it trusts survives a crash in the middle of a save", async () => {
  const dir = mkdtempSync(join(tmpdir(), "figlink-"));
  const { host, s, id } = await paired(dir);
  const path = join(dir, "devices.json");
  const before = readFileSync(path, "utf8");
  assert.ok(!existsSync(`${path}.tmp`), "no temporary file left behind");
  s.sock.destroy(); await host.close();
  writeFileSync(`${path}.tmp`, '{"devices":[{"pub":"torn');      // the power went while the next one was being written
  const again = await newHost("Test host", dir);
  assert.equal(readFileSync(path, "utf8"), before);
  assert.deepEqual(again.devices().map((d) => d.id), [id]);
  await again.close();
});

test("an ACK covers only what went out in this session; a too long reply says so", async () => {
  const { host, s, id } = await paired();
  await s.sock.destroy();
  const dir = mkdtempSync(join(tmpdir(), "figlink-"));
  const h2 = await newHost("Test host", dir);
  const key = randomBytes(32);
  const pw = await pairingDevice(key, ["hello"]);
  const info = await h2.pair({ address: `127.0.0.1:${pw.port}`, onCode: () => true });
  const w = await pw.done;
  const ids = Array.from({ length: 12 }, (_, i) => h2.queue(info.id, "hello", "n", String(i)));
  const d = await session(h2.port, key, w.hostPub, [{ id: "hello", i: 1 }]);
  // (the helper's device names no features: with "durable" named, the window is 8)
  d.sock.destroy();
  const { sessionDurable } = await import("./helpers.ts");
  const d2 = await sessionDurable(h2.port, key, w.hostPub, [{ id: "hello", i: 1 }]);
  const sent: number[] = [];
  for (let i = 0; i < 8; i++) sent.push((await d2.next()).id);
  assert.deepEqual(sent, [1, 2, 3, 4, 5, 6, 7, 8]);
  const stream = (ids[0] >> 32n);
  d2.send(T.ACK, 1, 12, encodeAck(Number(stream)));              // all twelve, though four haven't gone
  await d2.next();                                                // the window moves: the ninth goes
  assert.equal(h2.outbox().length, 4, "what never went out stays");
  // a handler's reply over a frame: TOO_BIG, not success with made-up text
  h2.serve("hello", { caps: [], onRequest: () => new Uint8Array(5000) });
  d2.send(T.REQ, 1, 50, encodeReq(1000, 1n, "x", new Uint8Array(0)));
  for (;;) { const r = await d2.next(); if (r.type === T.RSP) { assert.equal(r.ref, E.TOO_BIG); break; } }
  // a named device that hasn't granted the app
  assert.throws(() => h2.queue(info.id, "other", "n", "1"), (e: LinkError) => e.code === E.DENIED);
  d2.sock.destroy(); await h2.close(); await host.close(); void id;
});
