// The Mac host's life with no board: pair, restart, upgrade, forget, against the whole simulator as a device on real
// sockets (bin/figos sim --link). The host uses a file key in a temporary folder; the simulator's state is in a
// temporary HOME, so nothing of yours is touched. It needs port 7790 free.
//
//   node link/js/mac/flows.ts            (link/README.md, "What the Mac apps run on")
import assert from "node:assert/strict";
import { spawn, spawnSync, type ChildProcess } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { Host } from "../src/index.ts";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..", "..", "..");
const tmp = mkdtempSync(join(tmpdir(), "figos-flows-"));
const env = { ...process.env, HOME: tmp };
const sleep = (ms: number): Promise<void> => new Promise((r) => setTimeout(r, ms));
const dev = (...words: string[]): string => {
  const r = spawnSync(join(root, "bin", "figos"), ["dev", ...words], { env, encoding: "utf8" });
  assert.equal(r.status, 0, `figos dev ${words.join(" ")}: ${r.stdout}${r.stderr}`);
  return r.stdout.trim();
};
const until = async (what: string, f: () => boolean, ms = 20000): Promise<void> => {
  const t0 = Date.now();
  while (!f()) {
    if (Date.now() - t0 > ms) throw new Error(`timed out: ${what}`);
    await sleep(100);
  }
};
const step = (s: string): void => console.log(`ok   ${s}`);

const dataDir = join(tmp, "host");
const open = async (): Promise<Host> => {
  const h = await Host.open({ appId: "dev.figos.test.flows", name: "Flows host", keyStore: "file", dataDir, log: () => {} });
  h.serve("notes", { caps: ["notes.apple"], onMessage: () => {} });
  await h.start();
  return h;
};

let sim: ChildProcess | undefined;
let code = 1;
try {
  sim = spawn(join(root, "bin", "figos"), ["sim", "--link", "--headless"], { env, stdio: "ignore", detached: true });
  await until("the simulator", () => {
    const r = spawnSync(join(root, "bin", "figos"), ["dev", "info"], { env, encoding: "utf8" });
    return r.status === 0 && r.stdout.startsWith("ok");
  }, 240000);

  // ----- pair -----
  let host = await open();
  dev("console", "link", "pair");
  await sleep(1500);
  const paired = host.pair({
    address: "127.0.0.1:7790",
    onCode: async () => {
      await sleep(1000);
      // the device's dialog: scroll to the app's switch, turn it on, scroll to Allow (tools/host/scenarios/p3-link.scn)
      for (const a of ["drag 233 400 233 60 0.3", "wait 1.2", "tap 233 292", "wait 0.5", "drag 233 400 233 60 0.3", "wait 1.2", "tap 233 400", "wait 0.6"]) dev(...a.split(" "));
      return true;
    },
  });
  const device = await paired;
  assert.deepEqual(host.devices().map((d) => d.id), [device.id]);
  step(`paired with ${device.name}`);
  const key = readFileSync(join(dataDir, "identity.key"));

  // ----- restart: the key and the pairing are on disk; the device finds the host again -----
  dev("open", "notes");
  await until("the device connecting", () => host.connected(device.id));
  step("connected");
  await host.close();
  host = await open();
  assert.deepEqual(host.devices().map((d) => d.id), [device.id]);
  await until("the device coming back after a restart", () => host.connected(device.id), 40000);
  step("a restart keeps the pairing, and the device reconnects");
  await host.close();

  // ----- upgrade: a new build of the app replaces the old in place and keeps what lives outside it -----
  const apps = join(tmp, "apps");
  const build = (): void => {
    const r = spawnSync("node", [join(here, "make-app.ts"), join(root, "link/examples/notes"), "--out", apps], { encoding: "utf8" });
    assert.equal(r.status, 0, r.stderr);
  };
  build();
  const plist = join(apps, "Notes Host.app/Contents/Info.plist");
  const stamp = (): string => readFileSync(plist, "utf8").match(/CFBundleVersion<\/key><string>(\d+)/)![1];
  const id = (): string => readFileSync(plist, "utf8").match(/CFBundleIdentifier<\/key><string>([^<]+)/)![1];
  const before = { id: id(), stamp: stamp() };
  await sleep(1100);
  build();
  assert.equal(id(), before.id);
  assert.notEqual(stamp(), before.stamp);
  assert.match(spawnSync("/usr/bin/lipo", ["-archs", join(apps, "Notes Host.app/Contents/MacOS/NotesHost")], { encoding: "utf8" }).stdout, /arm64/);
  step("a rebuild replaces the app in place with the same bundle id");
  host = await open();
  assert.deepEqual(readFileSync(join(dataDir, "identity.key")), key);
  assert.deepEqual(host.devices().map((d) => d.id), [device.id]);
  step("after an upgrade the host has the same key and devices");

  // ----- forget: durable, on both sides of a restart -----
  // (the screen has gone off during the builds, and the device backed off while the host was away: the app coming to
  // the front clears that)
  dev("tap", "233", "233");
  await sleep(1000);
  dev("open", "notes");
  await until("the device connecting", () => host.connected(device.id), 40000);
  await host.forgetDevice(device.id);
  assert.deepEqual(host.devices(), []);
  await host.close();
  host = await open();
  assert.deepEqual(host.devices(), []);
  await sleep(6000);
  assert.equal(host.connected(device.id), false);
  await host.close();
  step("a forgotten device stays forgotten and can't reconnect");
  code = 0;
} finally {
  try { dev("quit"); } catch { /* it may have gone */ }
  sim?.unref();
  rmSync(tmp, { recursive: true, force: true });
}
process.exit(code);
