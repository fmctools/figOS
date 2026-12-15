// The firmware's own Link code (tools/link/figlink, a fake device built from components/figos/link) against this
// library over TCP: pairing with the same code on both sides, the conformance checks, a script of traffic.
import { test } from "node:test";
import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import { mkdtempSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { delimiter, join } from "node:path";
import { fileURLToPath } from "node:url";
import { Host, LinkError, Errors } from "../src/index.ts";

const tools = fileURLToPath(new URL("../../../tools/link/", import.meta.url));
// Windows: figlink.exe, built with MSYS2's make and clang64 (C:\msys64, or MSYS2_ROOT)
const win = process.platform === "win32";
const exe = win ? ".exe" : "";
const figlink = join(tools, "build", "figlink" + exe);
const msys2 = process.env.MSYS2_ROOT ?? "C:\\msys64";
const make = win ? join(msys2, "usr", "bin", "make.exe") : "make";
const makeEnv = win
  ? { ...process.env, MSYSTEM: "CLANG64", PATH: [join(msys2, "clang64", "bin"), join(msys2, "usr", "bin"), process.env.PATH ?? ""].join(delimiter) }
  : process.env;
// the host runs in this process: the fake device must run beside it, never blocking it
const run = (args: string[]): Promise<string> => new Promise((resolve, reject) => {
  const p = spawn(figlink, args, { env: makeEnv });
  let o = "";
  p.stdout.on("data", (d) => { o += d; });
  p.stderr.on("data", (d) => { o += d; });
  p.on("close", (code) => (code === 0 ? resolve(o) : reject(new Error(o))));
});

test("the C device and this library: pair, check, run", async (t) => {
  execFileSync(make, ["-s", "-C", tools.replaceAll("\\", "/"), "build/figlink" + exe], { env: makeEnv });
  const state = mkdtempSync(join(tmpdir(), "figlink-state-"));
  const host = await Host.open({ appId: "test.interop", name: "Interop host", keyStore: "file", dataDir: mkdtempSync(join(tmpdir(), "figlink-host-")), advertise: false });
  const durable: { path: string; body: string; msgId: bigint; file: boolean }[] = [];
  host.serve("hello", {
    caps: ["hello.ping"],
    onRequest: (r) => { if (r.path === "ping") return { pong: 1 }; throw new LinkError(Errors.UNKNOWN_PATH); },
    onMessage: (m) => { if (m.durable) durable.push({ path: m.path, body: m.file ? `${m.body.length} ${m.file.metaText()}` : m.text(), msgId: m.msgId, file: !!m.file }); },
    onConnect: (w) => host.send(w.id, "hello", "time", "now"),
  });
  await host.start();
  // --port 0: the device binds a port the system picks and prints it in its "pairing mode on port N" line
  const device = spawn(figlink, ["pair", "--port", "0", "--state", state], { env: makeEnv });
  let out = "";
  let exited: number | null | undefined;
  device.stdout.on("data", (d) => { out += d; });
  device.stderr.on("data", (d) => { out += d; });
  const closed = new Promise((r) => device.on("close", (c) => { exited = c; r(c); }));
  t.after(() => { if (exited === undefined) device.kill(); });
  let port = 0;
  for (let i = 0; i < 200; i++) {
    const m = out.match(/pairing mode on port (\d+)/);
    if (m) { port = Number(m[1]); break; }
    if (exited !== undefined) assert.fail(`the device exited before pairing mode (exit ${exited}): ${out}`);
    await new Promise((r) => setTimeout(r, 50));
  }
  assert.ok(port, `the device never reached pairing mode: ${out}`);
  // the user compares the two codes: here, the device's printed code with the one the host shows
  const info = await host.pair({
    address: `127.0.0.1:${port}`,
    onCode: async (code) => {
      for (let i = 0; i < 200 && !/code \d{3} \d{3}/.test(out); i++) await new Promise((r) => setTimeout(r, 50));
      return out.match(/code (\d{3} \d{3})/)?.[1] === code;
    },
  });
  await closed;
  assert.match(out, /ok {3}paired with Interop host/);
  assert.deepEqual(info.granted, ["hello"]);
  const check = await run(["check", "--state", state, "--app", "hello"]);
  assert.match(check, /every check passes/);
  const script = await run(["run", fileURLToPath(new URL("../../examples/hello/hello.figlink", import.meta.url)), "--state", state]);
  assert.match(script, /script passes/);
  // durable messages from the firmware's own queue and store (a flash image in the state folder): each once, in order,
  // across a dropped session and a restart of the device
  const dur = await run(["run", fileURLToPath(new URL("../../examples/hello/durable.figlink", import.meta.url)), "--state", state]);
  assert.match(dur, /script passes/, dur);
  assert.deepEqual(durable.map((d) => d.body), ['{"text":"one"}', '{"text":"two"}', '{"text":"after a drop"}', '{"text":"after a reboot"}', '9000 {"ms":1200}']);
  assert.equal(new Set(durable.map((d) => d.msgId)).size, 5);
  // and the host's own queue to the device
  const id = host.devices()[0].id;
  host.queue(id, "hello", "note/saved", { id: "n1" });
  const sc = join(state, "back.figlink");
  writeFileSync(sc, "expect-durable hello note/saved within 5\n");
  const back = await run(["run", sc, "--state", state]);
  assert.match(back, /durable hello note\/saved: \{"id":"n1"\}/, back);
  for (let i = 0; i < 40 && host.outbox().length; i++) await new Promise((r) => setTimeout(r, 50));
  assert.equal(host.outbox().length, 0, "the device acknowledged it");
  await host.close();
});
