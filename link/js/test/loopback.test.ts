// A whole exchange over real TCP on this Mac: the library's Host against the TypeScript device (test/device.ts):
// pairing with the code, a session, HELLO, requests both ways, a message, refusals, forget.
import { test } from "node:test";
import assert from "node:assert/strict";
import { randomBytes, utf8 } from "../src/crypto.ts";
import { LinkError } from "../src/host.ts";
import { E, T, decodeFrame, decodeMsg, encodeFrame, encodeReq, fingerprint, decodeReq, encodeMsg } from "../src/proto.ts";
import { createConnection } from "node:net";
import { RecordReader, writeRecord } from "../src/records.ts";
import { DeviceSession } from "./device.ts";
import { newHost, pairingDevice, session } from "./helpers.ts";

test("pair, session, requests both ways, message, forget", async () => {
  const host = await newHost();
  const wkey = randomBytes(32);
  const pw = await pairingDevice(wkey, ["hello"]);
  let shown = "";
  const info = await host.pair({ address: `127.0.0.1:${pw.port}`, onCode: (code) => { shown = code; return true; } });
  const w = await pw.done;
  assert.equal(shown.replace(" ", ""), w.code);
  assert.deepEqual(info.granted, ["hello"]);
  assert.equal(fingerprint(w.hostPub), host.fingerprint);
  assert.deepEqual((w.req as { apps: unknown }).apps, [{ id: "hello", caps: ["hello.ping"] }]);

  const s = await session(host.port, wkey, w.hostPub, [{ id: "hello", i: 1 }]);
  assert.deepEqual(s.hello.serves, [{ id: "hello", caps: ["hello.ping"], v: 1 }]);
  // device → host request
  s.send(T.REQ, 1, 7, encodeReq(1000, 7n, "ping", utf8('{"n":5}')));
  const rsp = await s.next();
  assert.equal(rsp.type, T.RSP); assert.equal(rsp.id, 7); assert.equal(rsp.ref, E.OK);
  assert.deepEqual(JSON.parse(new TextDecoder().decode(rsp.payload)), { pong: 5 });
  // unknown path
  s.send(T.REQ, 1, 8, encodeReq(1000, 8n, "nope", new Uint8Array(0)));
  assert.equal((await s.next()).ref, E.UNKNOWN_PATH);
  // a message to the host
  const got = new Promise((r) => host.once("got", r));
  s.send(T.MSG, 1, 3, encodeMsg(9, "note/add", utf8("hi")));
  const m = (await got) as { path: string; msgId: bigint; text(): string };
  assert.equal(m.path, "note/add"); assert.equal(m.text(), "hi"); assert.equal(m.msgId, (9n << 32n) | 3n);
  // host → device request, answered by the device
  const deviceId = info.id;
  const p = host.request(deviceId, "hello", "time", "", { timeoutMs: 2000 });
  const q = await s.next();
  assert.equal(q.type, T.REQ);
  assert.equal(decodeReq(q.payload).path, "time");
  s.send(T.RSP, 1, q.id, utf8("12:00"));
  assert.equal((await p).text(), "12:00");
  // host → device message
  host.send(deviceId, "hello", "time/now", "12:01");
  const mm = await s.next();
  assert.equal(decodeMsg(mm.payload).path, "time/now");
  // an app the device didn't grant
  assert.throws(() => host.send(deviceId, "notes", "x"), (e: unknown) => e instanceof LinkError && e.code === E.DENIED);
  // PING
  writeRecord(s.sock, s.ws.ch.seal(encodeFrame({ type: T.PING, flags: 0, app: 0, id: 42, ref: 0, payload: new Uint8Array(0) })));
  const pong = await s.next();
  assert.equal(pong.type, T.PING); assert.equal(pong.flags, 1); assert.equal(pong.id, 42);
  // forget: the host tells the device and refuses it from then on
  await host.forgetDevice(deviceId);
  const bye = await s.next();
  assert.equal(decodeMsg(bye.payload).path, "sys/forget");
  await assert.rejects(session(host.port, wkey, w.hostPub, []));
  await host.close();
});

test("an unknown device is refused before anything is said", async () => {
  const host = await newHost();
  await assert.rejects(session(host.port, randomBytes(32), host.pub, []));
  await host.close();
});

test("the device says no: pairing fails and nothing is kept", async () => {
  const host = await newHost();
  const pw = await pairingDevice(randomBytes(32), [], false);
  await assert.rejects(host.pair({ address: `127.0.0.1:${pw.port}`, onCode: () => true }), /declined on the device/);
  assert.equal(host.devices().length, 0);
  await host.close();
});

test("the host says no", async () => {
  const host = await newHost();
  const pw = await pairingDevice(randomBytes(32), ["hello"]);
  await assert.rejects(host.pair({ address: `127.0.0.1:${pw.port}`, onCode: () => false }), /not confirmed/);
  assert.equal(host.devices().length, 0);
  await host.close();
});

test("pair() refuses to run without onCode", async () => {
  const host = await newHost();
  await assert.rejects(host.pair({} as never), /onCode/);
  await host.close();
});

test("a frame before HELLO, a bad record: the host closes", async () => {
  const host = await newHost();
  const wkey = randomBytes(32);
  const pw = await pairingDevice(wkey, ["hello"]);
  await host.pair({ address: `127.0.0.1:${pw.port}`, onCode: () => true });
  const w = await pw.done;
  const sock = createConnection({ port: host.port, host: "127.0.0.1" });
  await new Promise((r) => sock.once("connect", r));
  const rd = new RecordReader(sock);
  const ws = new DeviceSession(wkey, w.hostPub);
  for (const r of ws.start()) writeRecord(sock, r);
  ws.finish(await rd.next(3000));
  writeRecord(sock, ws.ch.seal(encodeFrame({ type: T.PING, flags: 0, app: 0, id: 1, ref: 0, payload: new Uint8Array(0) })));
  await new Promise((r) => sock.once("close", r));
  // tampered record after HELLO
  const s = await session(host.port, wkey, w.hostPub, [{ id: "hello", i: 1 }]);
  const rec = s.ws.ch.seal(encodeFrame({ type: T.PING, flags: 0, app: 0, id: 1, ref: 0, payload: new Uint8Array(0) }));
  rec[3] ^= 1;
  writeRecord(s.sock, rec);
  await new Promise((r) => s.sock.once("close", r));
  await host.close();
});

test("after a bad record nothing more is read: a plaintext frame behind it never reaches a handler", async () => {
  const host = await newHost();
  const wkey = randomBytes(32);
  const pw = await pairingDevice(wkey, ["hello"]);
  await host.pair({ address: `127.0.0.1:${pw.port}`, onCode: () => true });
  const w = await pw.done;
  const s = await session(host.port, wkey, w.hostPub, [{ id: "hello", i: 1 }]);
  let got = 0;
  host.on("got", () => { got++; });
  const garbage = new Uint8Array(40).fill(7);
  const plain = encodeFrame({ type: T.MSG, flags: 0, app: 1, id: 1, ref: 0, payload: encodeMsg(1, "forged", utf8("x")) });
  const rec = (b: Uint8Array): Buffer => { const h = Buffer.alloc(2); h.writeUInt16BE(b.length); return Buffer.concat([h, b]); };
  s.sock.write(Buffer.concat([rec(garbage), rec(plain)]));
  await new Promise((r) => s.sock.once("close", r));
  await new Promise((r) => setTimeout(r, 50));
  assert.equal(got, 0);
  await host.close();
});

test("a flood of records during the handshake closes the connection", async () => {
  const host = await newHost();
  const sock = createConnection({ port: host.port, host: "127.0.0.1" });
  await new Promise((r) => sock.once("connect", r));
  const one = Buffer.from([0, 1, 0]);
  sock.write(Buffer.concat(Array(64).fill(one)));
  await new Promise((r) => sock.once("close", r));
  await host.close();
});
