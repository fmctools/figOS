// What keeps a connection to the device reliable (link/README.md, "Staying connected"): the same port across restarts
// (the device's cached address stays right), a new one only when another program took it, the host's keepalive ping
// after a silence, a silent device's session closed, and HELLO's "where" (what the device says when this host is away).
import { test } from "node:test";
import assert from "node:assert/strict";
import { mkdtempSync, readFileSync } from "node:fs";
import { createServer } from "node:net";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { randomBytes } from "../src/crypto.ts";
import { T, decodeFrame } from "../src/proto.ts";
import { newHost, pairingDevice, session } from "./helpers.ts";

test("the port is kept across restarts, and replaced when another program took it", async () => {
  const dir = mkdtempSync(join(tmpdir(), "figlink-"));
  const a = await newHost("Test host", dir);
  const first = a.port;
  assert.equal(JSON.parse(readFileSync(join(dir, "port.json"), "utf8")).port, first);
  await a.close();
  const b = await newHost("Test host", dir);
  assert.equal(b.port, first, "the same port after a restart");
  await b.close();
  // someone else is on it now: a new port, kept for next time
  const squatter = createServer();
  await new Promise<void>((r) => squatter.listen(first, r));
  const c = await newHost("Test host", dir);
  assert.notEqual(c.port, first);
  assert.equal(JSON.parse(readFileSync(join(dir, "port.json"), "utf8")).port, c.port);
  await c.close();
  squatter.close();
  // an explicit port is used as given (0: a new one every start, nothing kept)
  const d = await newHost("Test host", mkdtempSync(join(tmpdir(), "figlink-")), 0);
  assert.ok(d.port > 0);
  await d.close();
});

test("HELLO says where this host is; the host pings a quiet device and closes a silent one", async () => {
  const host = await newHost();
  try {
  const wkey = randomBytes(32);
  const pw = await pairingDevice(wkey, ["hello"]);
  await host.pair({ address: `127.0.0.1:${pw.port}`, onCode: () => true });
  const w = await pw.done;
  const s = await session(host.port, wkey, w.hostPub, [{ id: "hello", i: 1 }]);
  assert.equal(s.hello.where.ip, "127.0.0.1");
  assert.equal(typeof s.hello.where.login, "boolean");
  // quiet for 4 s: the host pings (the device's answer would keep it open)
  const ping = decodeFrame(s.ws.ch.open(await s.rd.next(8000)));
  assert.equal(ping.type, T.PING);
  assert.equal(ping.flags, 0);
  // never answered: closed within 35 s of the last thing the device said (IDLE_CLOSE_MS)
  const t0 = Date.now();
  await new Promise<void>((r) => s.sock.once("close", () => r()));
  assert.ok(Date.now() - t0 < 33_000, `closed ${Date.now() - t0} ms after the ping`);
  assert.equal(host.health().silentCloses, 1);
  } finally { await host.close(); }
});
