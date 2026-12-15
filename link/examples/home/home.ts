// The Home host (README.md): Apple Home for the figOS app "home", through figOS Home, the HomeKit bridge app on
// this Mac (bridge/). The device has little RAM, so everything it gets is compact: short keys, small numeric ids
// (kept in ids.json, the same across restarts), only what a control needs, pages under 3,800 bytes.
// When the device may act:
//   - reading the home is open to a paired device whose user switched Home on for this host;
//   - changing anything (set, scene/run) is off until you turn the device on here (`enable`, or the menu's switch);
//   - a lock, a garage door, a door or a window, and a scene that touches one, only with the device's confirm ("ok": 1);
//   - a request past its deadline is dropped before it reaches HomeKit.
//
//   node home.ts pair [HOST:PORT]     pair with a device in pairing mode, then say whether it may change your home
//   node home.ts                      serve (in the foreground; Ctrl-C stops it)
//   node home.ts enable|disable ID    let a paired device change your home, or not (ID from `devices`; "all")
//   node home.ts devices | forget ID
//   node home.ts list                 what the device would see: rooms, their controls and scenes (read only)
import { chmodSync, existsSync, mkdirSync, readFileSync, renameSync, writeFileSync } from "node:fs";
import { homedir } from "node:os";
import { join } from "node:path";
import { createInterface } from "node:readline/promises";
import { Host, LinkError, Errors, type DeviceInfo, type Request } from "../../js/src/index.ts";
import { Bridge, BridgeError, type Accessory, type BridgeEvent, type Char, type Service } from "./bridge.ts";

const APP_ID = process.env.FIGOS_HOME_APP_ID || "dev.figos.example.home";
const dataDir = join(homedir(), "Library", "Application Support", "figos-link", APP_ID);
mkdirSync(dataDir, { recursive: true, mode: 0o700 });
const [cmd, arg] = process.argv.slice(2);
const bridge = new Bridge();
const PAGE = 3800;                                    // a reply's body: Link allows 4,000 bytes

// ----- short ids: a UUID from HomeKit ↔ a small number, kept across restarts -----

const idsPath = join(dataDir, "ids.json");
const ids: { next: number; byUuid: Record<string, number> } = existsSync(idsPath) ? JSON.parse(readFileSync(idsPath, "utf8")) : { next: 1, byUuid: {} };
const byShort = new Map<number, string>(Object.entries(ids.byUuid).map(([u, n]) => [n, u]));
let idsDirty = false;
function sid(uuid: string): number {
  let n = ids.byUuid[uuid];
  if (n === undefined) { n = ids.byUuid[uuid] = ids.next++; byShort.set(n, uuid); idsDirty = true; }
  return n;
}
function saveIds(): void {
  if (!idsDirty) return;
  writeFileSync(idsPath + ".tmp", JSON.stringify(ids), { mode: 0o600 }); renameSync(idsPath + ".tmp", idsPath); idsDirty = false;
}
const uuidOf = (n: unknown): string | undefined => (typeof n === "number" ? byShort.get(n) : undefined);

// ----- which devices may change the home (off by default) -----

const allowPath = join(dataDir, "home.json");
const allowed = (): Set<string> => new Set(existsSync(allowPath) ? (JSON.parse(readFileSync(allowPath, "utf8")).enabled ?? []) : []);
function setAllowed(s: Set<string>): void { writeFileSync(allowPath, JSON.stringify({ enabled: [...s] }, null, 2), { mode: 0o600 }); chmodSync(allowPath, 0o600); }

// ----- compact forms -----

/** keys the device may write, by kind of control (anything else it gets is read only) */
const WRITABLE = new Set(["on", "active", "bri", "hue", "sat", "ct", "tgt", "thc", "heat", "cool", "tlock", "tdoor", "tpos", "speed"]);
/** keys whose range the device needs (others are 0…100, hue 0…360, or enums) */
const RANGED = new Set(["tgt", "heat", "cool", "ct"]);
const SECURE = new Set(["lock", "garage", "door", "window"]);

function compactValue(v: unknown): number | null {
  if (typeof v === "boolean") return v ? 1 : 0;
  if (typeof v === "number") return Number.isInteger(v) ? v : Math.round(v * 10) / 10;
  return null;
}
const short = (s: string, n = 28): string => (s.length > n ? s.slice(0, n - 1) + "…" : s);

/** a control: one service of an accessory, as the device draws it */
function control(a: Accessory, s: Service, many: boolean): object {
  const v: Record<string, number | null> = {};
  const g: Record<string, number[]> = {};
  for (const c of s.characteristics) {
    v[c.key] = compactValue(c.value);
    if (RANGED.has(c.key) && c.min !== undefined && c.max !== undefined) g[c.key] = [c.min, c.max, c.step ?? 1];
  }
  const name = many && s.name && s.name !== a.name ? s.name : a.name;
  return { i: sid(s.id), n: short(name), t: s.kind, v, ...(Object.keys(g).length ? { g } : {}), ...(a.reachable ? {} : { x: 1 }), ...(SECURE.has(s.kind) ? { s: 1 } : {}) };
}
function controls(list: Accessory[]): object[] {
  const out: object[] = [];
  for (const a of list) {
    const svcs = a.services.slice().sort((x, y) => Number(y.primary) - Number(x.primary));
    for (const s of svcs) out.push(control(a, s, svcs.length > 1));
  }
  return out;
}

/** a page of items under PAGE bytes, from offset o: { [key]: items, m: next offset when there are more } */
function page(head: object, key: string, items: object[], o: number): object {
  const out: object[] = [];
  let size = JSON.stringify({ ...head, [key]: [], m: 9999 }).length;
  for (let i = o; i < items.length; i++) {
    const n = JSON.stringify(items[i]).length + 1;
    if (size + n > PAGE && out.length) return { ...head, [key]: out, m: i };
    out.push(items[i]); size += n;
  }
  return { ...head, [key]: out };
}

// ----- the structure, cached: which characteristic is (control, key), which accessory a control is -----

interface Where { char: Char; service: Service; accessory: Accessory }
let index = new Map<string, Where>();                  // `${serviceUuid}/${key}` → it
let byChar = new Map<string, Where>();                 // characteristic uuid → it
let svcOfAcc = new Map<string, string[]>();            // accessory uuid → its services' uuids
let indexedAt = 0;
async function reindex(): Promise<void> {
  const homes = await bridge.homes();
  const ni = new Map<string, Where>(), nc = new Map<string, Where>(), ns = new Map<string, string[]>();
  for (const h of homes) {
    sid(h.id);
    for (const a of (await bridge.accessories({ home: h.id })).accessories) {
      ns.set(a.id, a.services.map((s) => s.id));
      for (const s of a.services) { sid(s.id); for (const c of s.characteristics) { const w = { char: c, service: s, accessory: a }; ni.set(`${s.id}/${c.key}`, w); nc.set(c.id, w); } }
    }
  }
  index = ni; byChar = nc; svcOfAcc = ns; indexedAt = Date.now(); saveIds();
}
async function where(service: string, key: string): Promise<Where | undefined> {
  if (!index.has(`${service}/${key}`) && Date.now() - indexedAt > 2000) await reindex();
  return index.get(`${service}/${key}`);
}

// ----- errors as the device shows them -----

function remote(e: unknown): LinkError {
  if (e instanceof LinkError) return e;
  if (e instanceof BridgeError) return new LinkError(Errors.REMOTE, e.message);
  return new LinkError(Errors.REMOTE, (e as Error).message);
}
async function ready(): Promise<void> {
  const st = await bridge.status();
  if (st.authorization === "denied") throw new LinkError(Errors.REMOTE, "Allow figOS Home to use Home data: System Settings › Privacy & Security › Home.");
  if (!st.ready) throw new LinkError(Errors.REMOTE, st.authorization === "undetermined" ? "Open figOS Home on your Mac and click Allow." : "figOS Home is still loading Apple Home.");
}
function mayChange(d: DeviceInfo): void {
  if (!allowed().has(d.id)) throw new LinkError(Errors.DENIED, host.inApp ? "Turn on \"Can change your home\" for this device in Home Host's menu on your Mac."
    : `Turn this device on in the Home host: node home.ts enable ${d.id}`);
}
const homeArg = (r: Request): string | undefined => uuidOf(r.json<{ h?: number }>().h);
const off = (r: Request): number => Math.max(0, Number(r.json<{ o?: number }>().o) || 0);

// ----- the requests -----

async function onRequest(r: Request): Promise<object> {
  const path = r.path;
  if (path === "homes") {
    await ready();
    const hs = await bridge.homes(); const out = { h: hs.map((h) => ({ i: sid(h.id), n: short(h.name), ...(h.primary ? { p: 1 } : {}) })) }; saveIds();
    return out;
  }
  if (path === "rooms") {
    await ready();
    const rs = await bridge.rooms(homeArg(r));
    const items = rs.rooms.map((x) => ({ i: sid(x.id), n: short(x.name), c: x.accessories }));
    saveIds();
    return page({ h: sid(rs.home), e: allowed().has(r.device.id) ? 1 : 0 }, "r", items, off(r));
  }
  const m = /^room\/(\d+)$/.exec(path);
  if (m) {
    await ready();
    const room = uuidOf(Number(m[1]));
    if (!room) throw new LinkError(Errors.REMOTE, "That room isn't in your home any more.");
    // a fresh read (up to 2 s in the bridge) only when the device waits long enough for it
    const fresh = r.leftMs() > 2600;
    const as = await bridge.accessories({ room, read: fresh }, Math.max(500, r.leftMs() - 100));
    const out = page({ r: Number(m[1]) }, "c", controls(as.accessories), off(r));
    saveIds();
    return out;
  }
  if (path === "scenes") {
    await ready();
    const ss = await bridge.scenes(homeArg(r));
    const items = ss.scenes.map((s) => ({ i: sid(s.id), n: short(s.name), ...(s.secure ? { s: 1 } : {}) }));
    saveIds();
    return page({ h: sid(ss.home) }, "s", items, off(r));
  }
  if (path === "set") {
    const b = r.json<{ i?: number; k?: string; v?: number | boolean; ok?: number | boolean }>();
    mayChange(r.device);
    const svc = uuidOf(b.i);
    if (!svc || typeof b.k !== "string" || (typeof b.v !== "number" && typeof b.v !== "boolean")) throw new LinkError(Errors.REMOTE, "set needs i, k and v.");
    if (!WRITABLE.has(b.k)) throw new LinkError(Errors.REMOTE, `${b.k} can't be changed from the device.`);
    const w = await where(svc, b.k);
    if (!w) throw new LinkError(Errors.REMOTE, "That control isn't in your home any more.");
    if (!w.char.writable) throw new LinkError(Errors.REMOTE, `${w.accessory.name} doesn't take ${b.k}.`);
    const secure = SECURE.has(w.service.kind);
    if (secure && !b.ok) throw new LinkError(Errors.DENIED, `Confirm on the device: this changes ${w.accessory.name}.`);
    if (r.leftMs() <= 0) throw new LinkError(Errors.EXPIRED);               // never start it late
    const t0 = performance.now();
    const res = await bridge.write(w.char.id, b.v, secure, Math.max(500, r.leftMs()));
    console.log(`${r.device.name}: ${w.accessory.name} ${b.k} = ${JSON.stringify(res.value)} in ${(performance.now() - t0).toFixed(0)} ms`);
    return { v: compactValue(res.value) };
  }
  if (path === "scene/run") {
    const b = r.json<{ i?: number; ok?: number | boolean }>();
    mayChange(r.device);
    const id = uuidOf(b.i);
    if (!id) throw new LinkError(Errors.REMOTE, "That scene isn't in your home any more.");
    const sc = (await bridge.scenes()).scenes.find((s) => s.id === id) ?? (await Promise.all((await bridge.homes()).map((h) => bridge.scenes(h.id)))).flatMap((x) => x.scenes).find((s) => s.id === id);
    if (!sc) throw new LinkError(Errors.REMOTE, "That scene isn't in your home any more.");
    if (sc.secure && !b.ok) throw new LinkError(Errors.DENIED, `Confirm on the device: ${sc.name} locks, unlocks or opens something.`);
    if (r.leftMs() <= 0) throw new LinkError(Errors.EXPIRED);
    await bridge.runScene(id, sc.secure, Math.max(500, r.leftMs()));
    console.log(`${r.device.name}: ran ${sc.name}`);
    return {};
  }
  throw new LinkError(Errors.UNKNOWN_PATH, `no ${path}`);
}

// ----- the host -----

const host = await Host.open({ appId: APP_ID, name: process.env.FIGOS_HOME_NAME || "Home host", log: (l) => console.log(`[link] ${l}`) });

if (cmd === "devices") {
  const on = allowed();
  for (const w of host.devices()) console.log(`${w.id}  ${w.name}  key ${w.fingerprint}  ${on.has(w.id) ? "can change" : "read only"}`);
  process.exit(0);
}
if (cmd === "enable" || cmd === "disable") {
  const s = allowed();
  const list = arg === "all" ? host.devices().map((w) => w.id) : [arg];
  for (const id of list) { if (!host.devices().some((w) => w.id === id)) { console.error(`no paired device ${id}`); process.exit(1); } if (cmd === "enable") s.add(id); else s.delete(id); }
  setAllowed(s);
  console.log(`${cmd === "enable" ? "can change your home" : "read only"}: ${list.join(", ")}`);
  process.exit(0);
}
if (cmd === "forget") {
  await host.forgetDevice(arg);
  const s = allowed(); s.delete(arg); setAllowed(s);
  console.log(`forgot ${arg}`);
  process.exit(0);
}
if (cmd === "list") {                                  // read only: what the device would see
  try {
    const st = await bridge.status();
    console.log(st.status);
    if (!st.ready) process.exit(1);
    for (const h of await bridge.homes()) {
      console.log(`home ${sid(h.id)} ${h.name}${h.primary ? " (primary)" : ""}`);
      for (const room of (await bridge.rooms(h.id)).rooms) {
        console.log(`  room ${sid(room.id)} ${room.name}`);
        for (const c of controls((await bridge.accessories({ home: h.id, room: room.id })).accessories) as any[]) console.log(`    ${JSON.stringify(c)}`);
      }
      for (const s of (await bridge.scenes(h.id)).scenes) console.log(`  scene ${sid(s.id)} ${s.name}${s.secure ? " (secure)" : ""}`);
    }
    saveIds();
  } catch (e) { console.error((e as Error).message); process.exit(1); }
  process.exit(0);
}

host.serve("home", {
  caps: ["home.read", "home.set", "home.scenes"],
  version: 1,
  onRequest: async (r) => {
    try { return await onRequest(r); }
    catch (e) { const le = remote(e); console.log(`${r.device.name}: ${r.path} refused: ${le.message}`); throw le; }
  },
  onConnect: (w) => console.log(`${w.name} connected (${allowed().has(w.id) ? "can change your home" : "read only: node home.ts enable " + w.id})`),
});
host.appSwitch({
  label: "Can change your home",
  get: (id) => allowed().has(id),
  set: (id, on) => { const s = allowed(); if (on) s.add(id); else s.delete(id); setAllowed(s); console.log(`${id}: ${on ? "can change" : "read only"} (from the menu)`); },
});
await host.start();

if (cmd === "pair") {
  const rl = createInterface({ input: process.stdin, output: process.stdout });
  const w = await host.pair({
    address: arg,
    onCode: async (code, device) => (await rl.question(`${device.name} (key ${device.fingerprint}) shows ${code}? Same code on the device? [y/N] `)).trim().toLowerCase() === "y",
  });
  console.log(`paired with ${w.name}`);
  if ((await rl.question(`Let ${w.name} change your home (lights, scenes; locks and doors only with a confirm on it)? [y/N] `)).trim().toLowerCase() === "y") {
    const s = allowed(); s.add(w.id); setAllowed(s); console.log("can change your home");
  } else console.log(`read only: turn it on later with node home.ts enable ${w.id}`);
  rl.close();
}

// ----- changes, pushed: `changed` {"c": [[control, key, value], …]} and [control, "x", 0|1] for reachability;
// {"s": 1} when the home's structure changed (read the rooms again). Batched every 200 ms, under PAGE bytes. -----

let pending = new Map<string, [number, string, number | null]>();
let structure = false;
let timer: NodeJS.Timeout | undefined;
function queueChange(e: BridgeEvent): void {
  if (e.t === "structure") { structure = true; indexedAt = 0; }
  else if (e.t === "value") {
    const w = byChar.get(e.c); if (w) w.char.value = e.v;
    pending.set(`${e.s}/${e.k}`, [sid(e.s), e.k, compactValue(e.v)]);
  } else if (e.t === "reach") {
    for (const s of svcOfAcc.get(e.a) ?? []) pending.set(`${s}/x`, [sid(s), "x", e.r ? 0 : 1]);
  }
  timer ??= setTimeout(flush, 200);
}
function flush(): void {
  timer = undefined;
  const items = [...pending.values()]; pending = new Map();
  const bodies: object[] = [];
  if (structure) { bodies.push({ s: 1 }); structure = false; void reindex().catch(() => {}); }
  let cur: unknown[] = [];
  for (const it of items) {
    cur.push(it);
    if (JSON.stringify({ c: cur }).length > PAGE) { cur.pop(); bodies.push({ c: cur }); cur = [it]; }
  }
  if (cur.length) bodies.push({ c: cur });
  saveIds();
  for (const w of host.devices()) {
    if (!w.connected || !w.granted.includes("home")) continue;
    for (const b of bodies) { try { host.send(w.id, "home", "changed", b); } catch { /* gone */ } }
  }
}
bridge.events(queueChange, (up) => console.log(up ? "figOS Home: listening for changes" : "figOS Home: not reachable (it's opened when needed)"));
void reindex().catch((e) => console.log(`figOS Home: ${(e as Error).message}`));

console.log(`Home host: serving "home" on port ${host.port}`);
for (const w of host.devices()) console.log(`  ${w.name} (${w.id}): ${allowed().has(w.id) ? "can change your home" : "read only"}`);
process.on("SIGINT", () => { void host.close().then(() => process.exit(0)); });
