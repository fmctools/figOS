// The Controller example host: it serves the device app "controller" with a deck of actions
// defined here, on the Mac, in deck.json (or your own --config FILE: .json, or .js/.ts exporting the same object).
// On Windows the same host runs with deck-windows.json and helper/figkeys.ps1 (keystrokes with SendInput, the volume
// with Core Audio; no Accessibility to ask for). Shortcuts and AppleScript actions are macOS only and refused there.
// The device sends an action's id, never keys; this host decides what that does, and when the device may act:
//   - off until you turn a device on here (`enable`); a device you forget is refused from then on;
//   - refused while the Mac is locked;
//   - dangerous actions (shell, applescript, and shortcuts unless marked otherwise) only after a confirm on the device;
//   - a press is a 1 s request, never queued: one that arrives late is dropped by the library before it runs.
//
//   node controller.ts pair [HOST:PORT]     pair with a device in pairing mode, then say whether it may control this Mac
//   node controller.ts                      serve (in the foreground; Ctrl-C stops it)
//   node controller.ts enable|disable ID    turn a paired device on or off (ID from `devices`; "all" for every one)
//   node controller.ts devices | forget ID
//   options: --config FILE; --no-ask (don't ask macOS for Accessibility now; keys and media keys fail until it's on)
import { spawn, spawnSync, type ChildProcessWithoutNullStreams } from "node:child_process";
import { createHash } from "node:crypto";
import { chmodSync, existsSync, mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { homedir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { createInterface } from "node:readline/promises";
import { Host, LinkError, Errors, openMacSettings, responsibleApp, type DeviceInfo, type MacPane, type Request } from "../../js/src/index.ts";

const here = dirname(fileURLToPath(import.meta.url));   // (a path with spaces: "Controller Host.app")
const args = process.argv.slice(2);
const opt = (name: string): string | undefined => { const i = args.indexOf(name); return i >= 0 ? args.splice(i, 2)[1] : undefined; };
const WIN = process.platform === "win32";
const configPath = resolve(opt("--config") ?? join(here, WIN ? "deck-windows.json" : "deck.json"));
const THIS = WIN ? "this PC" : "this Mac";
const noAsk = args.includes("--no-ask") ? (args.splice(args.indexOf("--no-ask"), 1), true) : false;
const [cmd, arg] = args;

// ----- the deck -----

type Kind = "media" | "keys" | "shortcut" | "shell" | "open" | "applescript";
interface Action {
  id: string; label: string; icon?: string; kind: Kind;
  key?: string;            // media: playpause next previous volup voldown mute; keys: "cmd+shift+4"
  shortcut?: string;       // shortcut: its name in the Shortcuts app
  command?: string;        // shell: run by /bin/sh -c
  target?: string;         // open: an app name or a URL
  script?: string;         // applescript
  app?: string;            // keys: only when this app (bundle id) is in front
  confirm?: boolean;       // ask on the device first (forced for shell and applescript)
  warn?: string;           // what the device says when it asks
  sub?: string;
}
// levels the device can drag: its sound and dial pages (the first two side by side)
interface Control { id: string; label: string; icon?: string; kind: "volume" | "brightness" }
interface Config { actions: Action[]; controls?: Control[]; apps?: Record<string, { name?: string; actions: Action[] }> }

async function loadConfig(): Promise<Config> {
  const c: Config = configPath.endsWith(".json") ? JSON.parse(readFileSync(configPath, "utf8")) : (await import(configPath)).default;
  const ids = new Set<string>();
  for (const a of [...c.actions, ...Object.values(c.apps ?? {}).flatMap((x) => x.actions)]) {
    if (!/^[a-z0-9._-]{1,23}$/.test(a.id)) throw new Error(`action id ${a.id}: 1 to 23 of a-z 0-9 . _ -`);
    if (a.kind === "shell" || a.kind === "applescript") a.confirm = true;        // never without a confirm
    if (a.kind === "shortcut" && a.confirm === undefined) a.confirm = true;      // a shortcut can run anything
    ids.add(a.id);
  }
  return c;
}

// ----- the Mac's side: figkeys (helper/figkeys.swift, compiled on first run) -----

// FIGOS_CONTROLLER_APP_ID / FIGOS_CONTROLLER_NAME: a second, test host beside the real one (its own key, pairings, data)
const APP_ID = process.env.FIGOS_CONTROLLER_APP_ID || "dev.figos.example.controller";
const dataDir = WIN ? join(process.env.APPDATA || join(homedir(), "AppData", "Roaming"), "figos-link", APP_ID)
  : join(homedir(), "Library", "Application Support", "figos-link", APP_ID);
mkdirSync(dataDir, { recursive: true, mode: 0o700 });

function helperPath(): string {
  const src = join(here, "helper", "figkeys.swift");
  const hash = createHash("sha256").update(readFileSync(src)).digest("hex").slice(0, 12);
  const bin = join(dataDir, `figkeys-${hash}`);
  if (!existsSync(bin)) {
    console.log("compiling the helper (swiftc, once)…");
    const r = spawnSync("/usr/bin/swiftc", ["-O", src, "-o", bin], { stdio: "inherit" });
    if (r.status !== 0) throw new Error("swiftc failed: install Xcode's command line tools (xcode-select --install)");
  }
  return bin;
}

class Helper {
  private p: ChildProcessWithoutNullStreams;
  private waiting: ((line: string) => void)[] = [];
  private buf = "";
  constructor(bin: string) {
    // Windows: helper/figkeys.ps1 (the same protocol as figkeys.swift), no compiler needed
    this.p = WIN ? spawn("powershell", ["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", join(here, "helper", "figkeys.ps1")],
                         { stdio: ["pipe", "pipe", "pipe"], windowsHide: true })
      : spawn(bin, [], { stdio: ["pipe", "pipe", "pipe"] });
    this.p.stdout.on("data", (d: Buffer) => {
      this.buf += d.toString();
      let i;
      while ((i = this.buf.indexOf("\n")) >= 0) { const l = this.buf.slice(0, i).replace(/\r$/, ""); this.buf = this.buf.slice(i + 1); this.waiting.shift()?.(l); }
    });
    this.p.on("exit", () => { for (const w of this.waiting.splice(0)) w("err the helper stopped"); });
  }
  ask(line: string): Promise<string> {
    return new Promise((res) => { this.waiting.push(res); this.p.stdin.write(line + "\n"); });
  }
  async ok(line: string): Promise<string> {
    const r = await this.ask(line);
    if (r === "err no Accessibility permission") { trusted = false; throw needs("accessibility"); }
    if (!r.startsWith("ok")) throw new LinkError(Errors.REMOTE, r.replace(/^err /, ""));
    return r.slice(3);
  }
  close(): void { this.p.kill(); }
}

// verbatim: Windows' cmd.exe gets its command line as written (Node's quoting is a C program's, which cmd doesn't read)
function run(file: string, a: string[], timeoutMs: number, verbatim = false): Promise<void> {
  return new Promise((res, rej) => {
    const p = spawn(file, a, { stdio: ["ignore", "ignore", "pipe"], timeout: timeoutMs, windowsVerbatimArguments: verbatim, windowsHide: true });
    let err = "";
    p.stderr.on("data", (d) => { err += d; });
    p.on("error", rej);
    p.on("close", (code) => (code === 0 ? res() : rej(new LinkError(Errors.REMOTE, err.trim().split("\n").pop() || `exited ${code}`))));
  });
}

// ----- which devices may act (off by default) -----

const allowPath = join(dataDir, "controller.json");
const allowed = (): Set<string> => new Set(existsSync(allowPath) ? (JSON.parse(readFileSync(allowPath, "utf8")).enabled ?? []) : []);
function setAllowed(s: Set<string>): void { writeFileSync(allowPath, JSON.stringify({ enabled: [...s] }, null, 2), { mode: 0o600 }); chmodSync(allowPath, 0o600); }

// ----- the host -----

const host = await Host.open({ appId: APP_ID, name: process.env.FIGOS_CONTROLLER_NAME || "Controller host", log: (l) => console.log(`[link] ${l}`) });

if (cmd === "devices") {
  const on = allowed();
  for (const w of host.devices()) console.log(`${w.id}  ${w.name}  key ${w.fingerprint}  ${on.has(w.id) ? "on" : "off"}`);
  process.exit(0);
}
if (cmd === "enable" || cmd === "disable") {
  const s = allowed();
  const ids = arg === "all" ? host.devices().map((w) => w.id) : [arg];
  for (const id of ids) { if (!host.devices().some((w) => w.id === id)) { console.error(`no paired device ${id}`); process.exit(1); } if (cmd === "enable") s.add(id); else s.delete(id); }
  setAllowed(s);
  console.log(`${cmd === "enable" ? "on" : "off"}: ${ids.join(", ")}`);
  process.exit(0);
}
if (cmd === "forget") {
  await host.forgetDevice(arg);
  const s = allowed(); s.delete(arg); setAllowed(s);
  console.log(`forgot ${arg}`);
  process.exit(0);
}

let config = await loadConfig();
const helper = new Helper(WIN ? "" : helperPath());
let front = { id: "", name: "" };
let locked = false;
let trusted = true;                       // Accessibility, for keys and media keys (checked at start and on every refusal)
const inApp = responsibleApp();           // the app macOS asks in the name of: the user switches it on

// A permission this Mac lacks, as the device shows it: what to switch on, and a button that opens the exact pane here
// (the pattern for every host: the device explains, the host opens System Settings where the switch is)
function needsInfo(pane: MacPane): { pane: MacPane; app: string; message: string } {
  const where = pane === "accessibility" ? "Accessibility" : pane === "automation" ? "Automation" : "Local Network";
  return { pane, app: inApp, message: `Switch on ${inApp} in Privacy & Security › ${where}.` };
}
function needs(pane: MacPane): LinkError { return new LinkError(Errors.REMOTE, JSON.stringify({ message: needsInfo(pane).message, needs: needsInfo(pane) })); }

// ----- the levels: read when a deck is built, set by "set" -----

function capture(file: string, a: string[]): Promise<string> {
  return new Promise((res, rej) => {
    const p = spawn(file, a, { stdio: ["ignore", "pipe", "pipe"], timeout: 900 });
    let out = "", err = "";
    p.stdout.on("data", (d) => { out += d; });
    p.stderr.on("data", (d) => { err += d; });
    p.on("error", rej);
    p.on("close", (code) => (code === 0 ? res(out.trim()) : rej(new LinkError(Errors.REMOTE, err.trim().split("\n").pop() || `exited ${code}`))));
  });
}
async function levelGet(c: Control): Promise<number> {
  if (c.kind === "volume" && WIN) return Number(await helper.ok("volume"));
  if (c.kind === "volume") return Number(await capture("/usr/bin/osascript", ["-e", "output volume of (get volume settings)"])) / 100;
  return Number(await helper.ok("brightness"));
}
async function levelSet(c: Control, v: number): Promise<void> {
  if (c.kind === "volume" && WIN) await helper.ok(`volume ${v.toFixed(3)}`);
  else if (c.kind === "volume") await run("/usr/bin/osascript", ["-e", `set volume output volume ${Math.round(v * 100)}`], 900);
  else await helper.ok(`brightness ${v.toFixed(3)}`);
}
let levels: Record<string, number> = {};
async function readLevels(): Promise<void> {
  for (const c of config.controls ?? []) { try { levels[c.id] = await levelGet(c); } catch { delete levels[c.id]; } }   // can't be read: not offered
}

function deckFor(w: DeviceInfo | null): object {
  const on = !!w && allowed().has(w.id);
  const per = config.apps?.[front.id];
  const tagged = [...config.actions.map((a) => ({ a, group: undefined as string | undefined })),
                  ...(per?.actions ?? []).map((a) => ({ a, group: per?.name ?? front.name }))];
  const actions = tagged.map(({ a, group }) => ({
    id: a.id, label: a.label, icon: a.icon ?? a.kind, confirm: !!a.confirm, sub: a.sub, group,
    warn: a.warn ?? (a.kind === "shell" ? `Runs "${a.command}" on ${THIS}.` : a.kind === "applescript" ? `Runs an AppleScript on ${THIS}.` : a.kind === "shortcut" ? `Runs the shortcut "${a.shortcut}".` : undefined),
  }));
  const usesKeys = tagged.some(({ a }) => a.kind === "media" || a.kind === "keys");
  return {
    enabled: on, locked, front: per?.name ?? front.name, actions: on ? actions : [],
    controls: on ? (config.controls ?? []).filter((c) => c.id in levels).map((c) => ({ id: c.id, label: c.label, icon: c.icon ?? c.kind, value: levels[c.id] })) : [],
    needs: on && !trusted && usesKeys ? needsInfo("accessibility") : undefined,
    why: on ? "" : host.inApp ? `Turn on "Can control this Mac" for this device in Controller Host's menu (the menu bar on your Mac).`
      : `Turn this device on in the Controller host: node controller.ts enable ${w?.id ?? "ID"}`,
  };
}
const findAction = (id: string): Action | undefined => [...(config.apps?.[front.id]?.actions ?? []), ...config.actions].find((a) => a.id === id);

async function perform(a: Action, leftMs: () => number): Promise<void> {
  const left = (): number => Math.max(50, leftMs());
  switch (a.kind) {
    case "media": await helper.ok(`media ${a.key}`); return;
    case "keys": {
      if (a.app) {
        const [id] = (await helper.ok("front")).split(" ");
        if (id !== a.app) throw new LinkError(Errors.REMOTE, `${a.app} isn't in front`);
      }
      await helper.ok(`keys ${a.key}`);
      return;
    }
    case "shortcut":
      if (WIN) throw new LinkError(Errors.REMOTE, "Shortcuts is a Mac app: this action can't run on Windows.");
      await run("/usr/bin/shortcuts", ["run", a.shortcut!], 15_000); return;   // its own time: it may be slow
    case "shell":
      if (WIN) { await run(process.env.ComSpec || "cmd.exe", ["/d", "/s", "/c", `"${a.command!}"`], 15_000, true); return; }
      await run("/bin/sh", ["-c", a.command!], 15_000); return;
    case "open":                     // an app, a file or a URL (Windows: start, a cmd built-in; "" is its window title)
      if (WIN) { await run(process.env.ComSpec || "cmd.exe", ["/d", "/c", `start "" "${a.target!}"`], left() + 2000, true); return; }
      await run("/usr/bin/open", [a.target!], left() + 2000); return;
    case "applescript":
      if (WIN) throw new LinkError(Errors.REMOTE, "AppleScript is macOS only: this action can't run on Windows.");
      try { await run("/usr/bin/osascript", ["-e", a.script!], 15_000); }
      catch (e) { if (/-1743|not authori[sz]ed/i.test((e as Error).message)) throw needs("automation"); throw e; }
      return;
  }
}

host.serve("controller", {
  caps: ["controller.deck"],
  version: 1,
  onRequest: async (r) => {
    if (r.path === "deck") { await readLevels(); return deckFor(r.device); }
    if (r.path === "set") return await setLevel(r);
    if (r.path === "settings") {             // "Open on Mac": System Settings at the pane the device names
      if (!allowed().has(r.device.id)) throw new LinkError(Errors.DENIED, "This device isn't turned on in the Controller host.");
      const pane = r.json<{ pane?: string }>().pane;
      if (pane !== "accessibility" && pane !== "automation" && pane !== "localNetwork") throw new LinkError(Errors.REMOTE, "No such pane.");
      if (WIN) throw new LinkError(Errors.REMOTE, "Windows asks for no such permission.");
      await openMacSettings(pane);
      console.log(`${r.device.name}: opened System Settings › ${pane}`);
      return {};
    }
    if (r.path !== "act") throw new LinkError(Errors.UNKNOWN_PATH, `no ${r.path}`);
    const t0 = performance.now();
    try { return await act(r, t0); }
    catch (e) { console.log(`${r.device.name}: ${r.json<{ id: string }>().id} refused in ${(performance.now() - t0).toFixed(1)} ms: ${(e as Error).message}`); throw e; }
  },
  onConnect: (w) => console.log(`${w.name} connected (${allowed().has(w.id) ? "on" : "off: node controller.ts enable " + w.id})`),
});

async function setLevel(r: Request): Promise<object> {
  const { id, value } = r.json<{ id: string; value: number }>();
  if (!allowed().has(r.device.id)) throw new LinkError(Errors.DENIED, "This device isn't turned on in the Controller host.");
  if ((locked = (await helper.ok("locked")) === "yes")) throw new LinkError(Errors.REMOTE, `${WIN ? "Your PC" : "Your Mac"} is locked.`);
  const c = (config.controls ?? []).find((x) => x.id === id);
  if (!c || !(value >= 0 && value <= 1)) throw new LinkError(Errors.REMOTE, "That level isn't on the deck any more.");
  if (r.leftMs() <= 0) throw new LinkError(Errors.EXPIRED);                       // never start it late
  levels[id] = value;                                  // first: a deck sent while this runs carries the new value
  const t0 = performance.now();
  await levelSet(c, value);
  if (process.env.FIGOS_CONTROLLER_TRACE) console.log(`${r.device.name}: set ${id} ${value.toFixed(3)} in ${(performance.now() - t0).toFixed(1)} ms (${r.leftMs()} ms left)`);
  return { value };
}

async function act(r: Request, t0: number): Promise<object> {
    const { id, confirmed } = r.json<{ id: string; confirmed?: boolean }>();
    if (!allowed().has(r.device.id)) throw new LinkError(Errors.DENIED, "This device isn't turned on in the Controller host.");
    if ((locked = (await helper.ok("locked")) === "yes")) throw new LinkError(Errors.REMOTE, `${WIN ? "Your PC" : "Your Mac"} is locked.`);
    const a = findAction(id);
    if (!a) throw new LinkError(Errors.REMOTE, "That action isn't on the deck any more.");
    if (a.confirm && confirmed !== true) throw new LinkError(Errors.DENIED, "This action needs a confirm on the device.");
    if (r.leftMs() <= 0) throw new LinkError(Errors.EXPIRED);                     // never start it late
    await perform(a, () => r.leftMs());
    const ms = performance.now() - t0;
    console.log(`${r.device.name}: ${a.id} in ${ms.toFixed(1)} ms`);
    return { ms: Math.round(ms * 10) / 10 };
}
// in the packaged app (Controller Host.app): the same switch per device in its menu
host.appSwitch({
  label: "Can control this Mac",
  get: (id) => allowed().has(id),
  set: (id, on) => {
    const s = allowed(); if (on) s.add(id); else s.delete(id); setAllowed(s);
    console.log(`${id}: ${on ? "on" : "off"} (from the menu)`);
    const w = host.devices().find((d) => d.id === id);
    if (w?.connected) { try { host.send(w.id, "controller", "deck", deckFor(w)); } catch { /* gone */ } }
  },
});
await host.start();

if (cmd === "pair") {
  const rl = createInterface({ input: process.stdin, output: process.stdout });
  const w = await host.pair({
    address: arg,
    onCode: async (code, device) => (await rl.question(`${device.name} (key ${device.fingerprint}) shows ${code}? Same code on the device? [y/N] `)).trim().toLowerCase() === "y",
  });
  console.log(`paired with ${w.name}`);
  if ((await rl.question(`Let ${w.name} control ${THIS} (the deck in ${configPath})? [y/N] `)).trim().toLowerCase() === "y") {
    const s = allowed(); s.add(w.id); setAllowed(s);
    console.log("on");
  } else console.log(`off: turn it on later with node controller.ts enable ${w.id}`);
  rl.close();
}

// Accessibility: asked once, in the name of the app this runs in (Terminal, say); keys and media keys need it
trusted = (await helper.ok("trusted")) === "yes";
if (!trusted && !noAsk) {
  console.log("Keystrokes and media keys need Accessibility: macOS asks now. Turn on the app this runs in under System Settings › Privacy & Security › Accessibility, then start the host again.");
  await helper.ok("trusted prompt");
}

// the front app and the lock, every second: a change sends the deck again to the devices connected
setInterval(async () => {
  try {
    const [id, ...name] = (await helper.ok("front")).split(" ");
    const l = (await helper.ok("locked")) === "yes";
    const t = (await helper.ok("trusted")) === "yes";        // switched on in System Settings meanwhile: say so
    if (id !== front.id || l !== locked || t !== trusted) {
      front = { id, name: name.join(" ") }; locked = l; trusted = t;
      for (const w of host.devices()) if (w.connected && w.granted.includes("controller")) { try { host.send(w.id, "controller", "deck", deckFor(w)); } catch { /* gone */ } }
    }
  } catch { /* the helper restarts with the host */ }
}, 1000);

console.log(`Controller host: ${config.actions.length} actions from ${configPath}; serving on port ${host.port}`);
for (const w of host.devices()) console.log(`  ${w.name} (${w.id}): ${allowed().has(w.id) ? "on" : "off"}`);
process.on("SIGINT", () => { helper.close(); void host.close().then(() => process.exit(0)); });
if (WIN) console.log("  (Windows has no mDNS advertiser here: pair with the device's address, node controller.ts pair IP:PORT)");
