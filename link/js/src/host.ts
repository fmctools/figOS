// A figOS Link host (link/SPEC.md): the program on a computer that serves one or more device apps. It pairs with
// devices (Noise XX with a 6-digit code the user compares), accepts their sessions (Noise IK: the device connects),
// and exchanges messages and requests with the apps it serves.
//
//   const host = await Host.open({ appId: "dev.example.hello", name: "Hello host" });
//   host.serve("hello", { caps: ["hello.ping"], onRequest: (r) => r.path === "ping" ? "pong" : undefined });
//   await host.start();
//   await host.pair({ onCode: async (code, w) => askUser(`Does ${w.name} show ${code}?`) });
//
// Safe defaults the library enforces: pairing waits for the host's own confirmation (onCode must say yes after the
// user compared the code; there's no auto-accept); one key per installation in the Keychain (a file only on request);
// forgetDevice() is durable and refuses that device from then on; requests past their deadline never reach a handler.
//
// Durable messages (SPEC §5.8, the feature "durable"): what a device queues (a note made while this computer slept)
// arrives at onMessage once its session is up, in order, with m.durable set; the library acknowledges it when the
// handler returns, after it has recorded on disk that it was handled, and drops resends by sequence number. The other
// way, host.queue() keeps a message for a device on disk until the device acknowledges it.
import { EventEmitter } from "node:events";
import { spawnSync } from "node:child_process";
import { createConnection, createServer, type Server, type Socket } from "node:net";
import { chmodSync, existsSync, mkdirSync, readFileSync, renameSync, writeFileSync } from "node:fs";
import { homedir, hostname, networkInterfaces } from "node:os";
import { join } from "node:path";
import { concat, equal, fromHex, hash, randomBytes, toHex, utf8, wipe } from "./crypto.ts";
import { AppBridge, type AppSwitch } from "./app.ts";
import { DurableStore, rxDecide, writeDurable, type OutEntry } from "./durable.ts";
import { dpapiStore, fileStore, keychainStore, type KeyStore, KeyStoreError } from "./keystore.ts";
import { advertise, browse, type Found } from "./mdns.ts";
import { Handshake } from "./noise.ts";
import {
  AB, Channel, E, E_NAMES, FILE_MAX, FLAG_DURABLE, FLAG_FILE, FLAG_PONG, KIND, LinkError, NEVER, PAIR_PREAMBLE, PAYLOAD_MAX, PK,
  T, VERSION, codeOf, commitOf, decodeAck, decodeDurable, decodeFrame, decodeMsg, decodeReq, encodeAck, encodeDurable,
  encodeFrame, encodeMsg, encodeReq, fingerprint, macOf, parseSessionPreamble, pathOk, prettyCode, prettyFingerprint,
  type Durable, type Frame,
} from "./proto.ts";
import { RecordReader, writeRecord } from "./records.ts";

export { LinkError, E as Errors, prettyFingerprint };
export type Body = Uint8Array | string | object;

export interface HostOptions {
  /** A stable id for this host program ([A-Za-z0-9._-]): names its key and its state. "dev.example.notes". */
  appId: string;
  /** What the device shows: "Notes host". A label the user sees; the device marks it "name not verified". */
  name: string;
  /** "keychain" (default on macOS), "dpapi" (default on Windows: a file in dataDir encrypted for this Windows user),
   *  "file" (opt-in: a 0600 file in dataDir), or your own store. */
  keyStore?: "keychain" | "dpapi" | "file" | KeyStore;
  /** Where the paired devices are kept (default ~/Library/Application Support/figos-link/<appId>; Windows:
   *  %APPDATA%\figos-link\<appId>; elsewhere ~/.config/figos-link/<appId>). */
  dataDir?: string;
  /**
   * TCP port for sessions. Default: the port this host used last time (kept in dataDir/port.json), so a device's cached
   * address stays right across restarts; the first run lets the OS pick one, and a port someone else took meanwhile is
   * replaced by a new one (the device finds it through DNS-SD). 0: a new port every start.
   */
  port?: number;
  /** Advertise _figlink._tcp on the LAN (default true). */
  advertise?: boolean;
  /** What host.queue() may hold for all devices, at most (default 8 MiB, 4,096 messages): past it, FULL. */
  outboxBytes?: number;
  outboxMessages?: number;
  log?: (line: string) => void;
  /**
   * What the device says to open when this host isn't running ("Notes Host"): the name of the app it's packaged as.
   * Set for you when it runs inside a packaged app (FIGOS_LINK_APP_NAME, link/README.md "A Mac app in one command").
   */
  appName?: string;
}

/** How this host has been keeping up (host.health()): the event loop's stalls and the devices' silences. */
export interface Health {
  /** Event-loop stalls over 100 ms since start (each one logged), and the longest, in ms. */
  stalls: number;
  worstStallMs: number;
  /** Sessions closed because the device went silent; gaps of over 5 s between a device's records (each one logged). */
  silentCloses: number;
  rxGaps: number;
}

export interface DeviceInfo {
  id: string;                    // the device's key fingerprint (16 hex digits)
  name: string;
  fingerprint: string;           // "ABCD EF01 2345 6789"
  granted: string[];             // the device apps its user let this host reach (as of pairing; HELLO says now)
  pairedAt: string;
  connected: boolean;
}

export interface Message {
  device: DeviceInfo;
  app: string;
  path: string;
  body: Uint8Array;
  /** Unique per sender (a durable message: the same for every resend): the idempotency key for side effects. */
  msgId: bigint;
  text(): string;
  json<J = unknown>(): J;
  /** A durable message (§5.8): queued on the device, delivered at least once (resends are dropped by the library). */
  durable: boolean;
  kind?: "queue" | "latest";
  /** performance.now() past which it mustn't be acted on (Infinity: never expires): the clock that doesn't jump. */
  deadline: number;
  /** Milliseconds left before its deadline (Infinity: never; 0 or less: don't act on it). */
  leftMs(): number;
  /** A file (a durable message sent in chunks): body is the whole file, meta what the device said about it. */
  file?: { meta: Uint8Array; metaText(): string; metaJson<J = unknown>(): J; firstAt?: number };
  /** Date.now() when it arrived (a file: its last chunk; file.firstAt its first). */
  receivedAt?: number;
}
export interface Request extends Message {
  timeoutMs: number;
  /** performance.now() past which the device has given up: don't start anything with an effect after it (leftMs() <= 0). */
  deadline: number;
}

export interface ServeOptions {
  caps?: string[];
  /** This app's own message version (separate from Link's). */
  version?: number;
  /** Return the reply body (bytes, a string, or an object sent as JSON); throw LinkError(code) to fail it. */
  onRequest?: (r: Request) => Body | void | Promise<Body | void>;
  /**
   * A message. A durable one is acknowledged when this returns (or its promise resolves), after the library has recorded
   * on disk that it was handled; throw LinkError(code) to refuse it for good (the device is told that code), or
   * LinkError(Errors.BUSY) to leave it for later (not acknowledged: the session closes and the device sends it again).
   * Any other exception refuses it as REMOTE. Use m.msgId to make side effects idempotent.
   */
  onMessage?: (m: Message) => unknown;
  /** The largest file this app takes from a device (default and at most 1 MiB); bigger ones are refused (TOO_BIG). */
  maxFileBytes?: number;
  onConnect?: (w: DeviceInfo) => void;
  onDisconnect?: (w: DeviceInfo) => void;
}

export interface RequestOptions {
  /** 1…60,000 ms: the time the device gets from when it arrives (default 5,000). */
  timeoutMs?: number;
  /** The operation's id, what the device app sees as msg_id. Omitted: a new one. Pass the same one when repeating something safe to repeat. */
  opId?: bigint;
}

export interface PairOptions {
  /** The device's address ("192.168.1.20:7790"); omitted: the one device in pairing mode on the LAN. */
  address?: string;
  /**
   * Show the code where the user sees it and resolve true only after they said it matches the device. Required:
   * the library never confirms on its own.
   */
  onCode: (code: string, device: { name: string; fingerprint: string; address: string }) => boolean | Promise<boolean>;
  /** Devices found in pairing mode when there's more than one and no address: pick one. */
  pick?: (found: Found[]) => Found | undefined | Promise<Found | undefined>;
  timeoutMs?: number;
}

export interface Reply { status: number; body: Uint8Array; text(): string; json<J = unknown>(): J }

export interface QueueOptions {
  /** Keep only the newest message for this path (a state): a pending one is replaced. Needs ttlMs. */
  latest?: boolean;
  /** Its time to live; omitted: it never expires (a QUEUE message only). */
  ttlMs?: number;
}
/** What host.queue() is holding for a device. */
export interface Queued { device: string; app: string; path: string; msgId: bigint; kind: "queue" | "latest"; deadline: number }
/** "acked": a queued message reached the device app (status 0) or was refused (an Errors code); "expired": it ran out
 *  of time before (unknown: it had been sent, so the device may have it). */
export interface QueueEvent { device: string; app: string; path: string; msgId: bigint; status: number; unknown?: boolean }

interface DeviceRecord { pub: string; name: string; pairedAt: string; granted: string[]; pendingUntil?: number }
interface State { devices: DeviceRecord[]; forgotten: string[] }

const decoder = new TextDecoder();
const toBytes = (b: Body | void): Uint8Array =>
  b === undefined ? new Uint8Array(0) : b instanceof Uint8Array ? b : typeof b === "string" ? utf8(b) : utf8(JSON.stringify(b));
const SAFE_ID = /^[A-Za-z0-9._-]{1,96}$/;
// per address, before any DH (§7). A device redials every few seconds while its app is in front, and a host that was
// stopped (a sleeping Mac, a paused process) wakes to a backlog of its dials: 10 locked it out for a minute (the soak
// found it), so 30, and a connection that closed before sending anything (a dial it gave up on) isn't counted
const HANDSHAKES_PER_MINUTE = 30;
const HANDSHAKES_AT_ONCE = 8;               // unauthenticated connections in progress, all addresses
const PENDING_MS = 60_000;                  // a pairing the device hasn't said it stored is dropped after this (§4.6)
// a session's keepalive (SPEC §5.4): the host pings when it has heard nothing for PING_AFTER_MS, the device answers, and
// a device silent for IDLE_CLOSE_MS is gone (its Wi-Fi dropped, it slept): the session closes, so the next connection
// from it isn't held up behind a dead one. The device pings too (every 3 s of its own silence).
const PING_AFTER_MS = 4_000;
const IDLE_CLOSE_MS = 35_000;               // (the device closes at 30 s of silence)
const STALL_MS = 100;                       // an event-loop stall worth a log line
const SESSION_MAX_MS = 3_660_000;           // a fresh handshake at least every hour (§5.4; the device reconnects at 60 min)
const REQUESTS_AT_ONCE = 8;                 // a device's requests being handled at once, per session
const OUTPUT_MAX = 256 * 1024;              // bytes waiting to go out to a device that stopped reading
const PENDING_REQUESTS = 64;                // requests to a device waiting for their answers, per session
const OUTBOX_BYTES = 8 * 1024 * 1024;       // what host.queue() keeps, by default (base64 bytes)
const OUTBOX_MESSAGES = 4096;
const TIMEOUT_MAX = 60_000;                 // a request's timeout, ms (§5.5)
/** The clock for everything in-process: it never jumps when the wall clock is corrected. */
const mono = (): number => performance.now();

function computerName(): string {
  if (process.platform === "darwin") {
    const r = spawnSync("/usr/sbin/scutil", ["--get", "ComputerName"], { encoding: "utf8" });
    if (r.status === 0 && r.stdout.trim()) return r.stdout.trim();
  }
  return hostname();
}

class Session {
  app2idx = new Map<string, number>();
  idx2app = new Map<number, string>();
  pending = new Map<number, { app: number; resolve: (r: Reply) => void; reject: (e: Error) => void; timer: NodeJS.Timeout }>();
  nextReq = 1;
  lastRx = mono();
  started = mono();
  lastPing = 0;
  lastTx = mono();
  handling = 0;
  idle: NodeJS.Timeout;
  closed = false;
  host: Host; sock: Socket; reader: RecordReader; ch: Channel; pub: Uint8Array; deviceName: string;
  /** Both sides named "durable" in HELLO. */
  durable = false;
  /** Durable frames waiting to be handled (bounded: a flood closes the session). */
  waiting = 0;
  waitingBytes = 0;
  /** A file being received, per app. */
  files = new Map<string, { stream: number; seq: number; total: number; meta: Uint8Array; parts: Uint8Array[]; have: number; deadline: number; firstAt: number }>();
  /** Queued messages sent and not yet acknowledged in this session, per app. */
  inflight = new Map<string, { seq: number; bytes: number }[]>();
  constructor(host: Host, sock: Socket, reader: RecordReader, ch: Channel, pub: Uint8Array, deviceName: string) {
    this.host = host; this.sock = sock; this.reader = reader; this.ch = ch; this.pub = pub; this.deviceName = deviceName;
    this.idle = setInterval(() => {
      const now = mono(), quiet = now - this.lastRx;
      if (quiet > IDLE_CLOSE_MS) { this.host._silent(); this.close(`the device was silent for ${Math.round(quiet / 1000)} s`); }
      else if (now - this.started > SESSION_MAX_MS) this.close("an hour old");
      else if ((quiet > PING_AFTER_MS || now - this.lastTx > PING_AFTER_MS) && now - this.lastPing > PING_AFTER_MS) {
        this.lastPing = now;
        try { this.send({ type: T.PING, flags: 0, app: 0, id: Math.floor(now) >>> 0, ref: 0, payload: new Uint8Array(0) }); } catch { /* closed */ }
      }
    }, 1000);
    this.idle.unref();
  }
  send(f: Frame): void {
    if (this.closed) throw new LinkError(E.OFFLINE);
    if (this.sock.writableLength > OUTPUT_MAX) { this.close("the device stopped reading"); throw new LinkError(E.OFFLINE); }
    writeRecord(this.sock, this.ch.seal(encodeFrame(f)));
    this.lastTx = mono();
  }
  close(why: string): void {
    if (this.closed) return;
    this.closed = true;
    clearInterval(this.idle);
    for (const [, p] of this.pending) { clearTimeout(p.timer); p.reject(new LinkError(E.OFFLINE, `session closed (${why})`)); }
    this.pending.clear();
    this.files.clear();
    this.inflight.clear();
    this.ch.wipe();
    this.sock.destroy();
    this.host._closed(this, why);
  }
}

export class Host extends EventEmitter {
  readonly appId: string;
  readonly name: string;
  readonly computer = computerName();
  private key!: Uint8Array;
  pub!: Uint8Array;
  private keyStore!: KeyStore;
  private dataDir: string;
  private state: State = { devices: [], forgotten: [] };
  private apps = new Map<string, ServeOptions>();
  private sessions = new Map<string, Session>();     // by device id
  private server: Server | null = null;
  private adv: { stop(): void } | null = null;
  private attempts = new Map<string, number[]>();
  private handshaking = 0;
  private epoch = randomBytes(4).reduce((a, b) => (a << 8) | b, 0) >>> 0;
  private msgCount = 0;
  private durable!: DurableStore;
  /** Durable frames per device and app, handled one at a time in arrival order, across sessions (an old session's
   *  handler finishes before a new session's frames are looked at). */
  private chains = new Map<string, Promise<void>>();
  private sentOnce = new Set<bigint>();            // queued messages sent at least once (expiring: outcome unknown)
  private opts: HostOptions;
  private lag: NodeJS.Timeout | null = null;
  private bridge: AppBridge | null = null;
  private appSw: AppSwitch | null = null;
  private healthNow: Health = { stalls: 0, worstStallMs: 0, silentCloses: 0, rxGaps: 0 };
  port = 0;
  log: (line: string) => void;

  private constructor(o: HostOptions) {
    super();
    if (!SAFE_ID.test(o.appId)) throw new Error("appId: letters, digits, . _ - (a stable id such as dev.example.notes)");
    if (!o.name || utf8(o.name).length > 47) throw new Error("name: 1 to 47 bytes");
    this.opts = o;
    this.appId = o.appId;
    this.name = o.name;
    this.log = o.log ?? (() => {});
    this.dataDir = o.dataDir ?? (process.platform === "darwin"
      ? join(homedir(), "Library", "Application Support", "figos-link", o.appId)
      : process.platform === "win32" ? join(process.env.APPDATA || join(homedir(), "AppData", "Roaming"), "figos-link", o.appId)
      : join(homedir(), ".config", "figos-link", o.appId));
  }

  /** Loads (or makes, on the first run) this installation's key, and the devices it paired with. */
  static async open(o: HostOptions): Promise<Host> {
    const h = new Host(o);
    mkdirSync(h.dataDir, { recursive: true, mode: 0o700 });
    chmodSync(h.dataDir, 0o700);
    const ks = o.keyStore ?? (process.platform === "darwin" ? "keychain" : process.platform === "win32" ? "dpapi" : undefined);
    if (!ks) throw new KeyStoreError("no secret store on this platform: pass keyStore: \"file\" (a 0600 file) or your own");
    h.keyStore = ks === "keychain" ? keychainStore("figos-link", o.appId) : ks === "dpapi" ? dpapiStore(join(h.dataDir, "identity.dpapi"))
      : ks === "file" ? fileStore(join(h.dataDir, "identity.key")) : ks;
    let k = await h.keyStore.load();
    if (!k) {
      k = randomBytes(32);
      await h.keyStore.save(k);                       // throws rather than falling back to something weaker
      h.log(`made this host's key (${h.keyStore.kind})`);
    }
    h.key = k;
    h.pub = (await import("./crypto.ts")).publicKey(k);
    h.loadState();
    h.durable = new DurableStore(join(h.dataDir, "durable.json"));
    return h;
  }

  get fingerprint(): string { return fingerprint(this.pub); }

  // ----- state -----
  private statePath(): string { return join(this.dataDir, "devices.json"); }
  private loadState(): void {
    if (!existsSync(this.statePath())) return;
    const s = JSON.parse(readFileSync(this.statePath(), "utf8")) as Partial<State>;
    const ok = (w: unknown): w is DeviceRecord => !!w && typeof (w as DeviceRecord).pub === "string" && /^[0-9a-f]{64}$/.test((w as DeviceRecord).pub)
      && typeof (w as DeviceRecord).name === "string" && Array.isArray((w as DeviceRecord).granted);
    this.state = {
      devices: Array.isArray(s.devices) ? s.devices.filter(ok) : [],
      forgotten: Array.isArray(s.forgotten) ? s.forgotten.filter((x): x is string => typeof x === "string") : [],
    };
  }
  /** Whom this host trusts: on disk (the rename flushed too) before anything depends on it. */
  private saveState(): void { writeDurable(this.statePath(), JSON.stringify(this.state, null, 2)); }
  private record(pub: Uint8Array): DeviceRecord | undefined {
    const p = toHex(pub);
    const now = Date.now();
    const w = this.state.devices.find((x) => x.pub === p && (!x.pendingUntil || x.pendingUntil > now));
    return w;
  }
  private isForgotten(pub: Uint8Array): boolean { return this.state.forgotten.includes(toHex(hash(pub))); }
  private info(r: DeviceRecord): DeviceInfo {
    const fp = fingerprint(fromHex(r.pub));
    return { id: fp, name: r.name, fingerprint: prettyFingerprint(fp), granted: r.granted, pairedAt: r.pairedAt, connected: this.sessions.has(fp) };
  }

  /** The devices this host paired with. */
  devices(): DeviceInfo[] { return this.state.devices.filter((r) => !r.pendingUntil).map((r) => this.info(r)); }
  /** Connected now (to any device, or to that one). */
  connected(deviceId?: string): boolean { return deviceId ? this.sessions.has(deviceId) : this.sessions.size > 0; }

  // ----- serving -----
  serve(app: string, o: ServeOptions): this {
    if (!pathOk(app) || app.includes("/") || app.length > 23) throw new Error("app id: 1 to 23 of a-z 0-9 . _ -");
    for (const c of o.caps ?? []) if (!pathOk(c)) throw new Error(`capability ${c}: a-z 0-9 . _ - /`);
    this.apps.set(app, o);
    return this;
  }

  /** Listens for sessions and advertises the host on the LAN. */
  async start(): Promise<{ port: number }> {
    const listen = (port: number): Promise<number> => new Promise((res, rej) => {
      const srv = createServer((sock) => { this.accept(sock).catch((e) => { this.log(`session refused: ${e.message}`); sock.destroy(); }); });
      srv.once("error", rej);
      srv.listen(port, () => { srv.removeListener("error", rej); this.server = srv; res((srv.address() as { port: number }).port); });
    });
    // the port this host had last time, so the device's cached address is still right; taken meanwhile: a new one
    const kept = this.opts.port === undefined ? this.keptPort() : this.opts.port;
    try { this.port = await listen(kept); }
    catch (e) {
      if (this.opts.port !== undefined || (e as NodeJS.ErrnoException).code !== "EADDRINUSE") throw e;
      this.log(`port ${kept} is taken by another program: a new one (the device finds it on the LAN)`);
      this.port = await listen(0);
    }
    // kept for next time (a new one only when another program took the old one: run one copy of a host per appId)
    if (this.opts.port === undefined && this.port !== kept) this.keepPort(this.port);
    this.watchLag();
    // inside a packaged Mac app (tools/mac-app.ts): its menu-bar item shows this host and pairs from it
    if (process.env.FIGOS_LINK_APP === "1" && !this.bridge) { this.bridge = new AppBridge(this); if (this.appSw) this.bridge.setSwitch(this.appSw); }
    if (this.opts.advertise !== false) {
      const inst = `${this.name} (${this.fingerprint.slice(0, 4)})`;
      this.adv = advertise(inst, "_figlink._tcp", this.port, { v: "1", fp: this.fingerprint });
    }
    this.log(`listening on port ${this.port}`);
    return { port: this.port };
  }

  private keptPort(): number {
    try {
      const p = (JSON.parse(readFileSync(join(this.dataDir, "port.json"), "utf8")) as { port?: unknown }).port;
      return Number.isInteger(p) && (p as number) > 1023 && (p as number) < 65536 ? (p as number) : 0;
    } catch { return 0; }
  }
  private keepPort(port: number): void {
    const p = join(this.dataDir, "port.json");
    try { writeFileSync(`${p}.tmp`, JSON.stringify({ port }), { mode: 0o600 }); renameSync(`${p}.tmp`, p); }
    catch (e) { this.log(`couldn't keep the port (${(e as Error).message}): the device finds the next one on the LAN`); }
  }

  /** Logs every stall of the event loop over 100 ms: while it's stalled, nothing reads the devices' sockets. */
  private watchLag(): void {
    if (this.lag) return;
    let at = performance.now();
    this.lag = setInterval(() => {
      const now = performance.now(), late = now - at - 250;
      at = now;
      if (late < STALL_MS) return;
      this.healthNow.stalls++;
      this.healthNow.worstStallMs = Math.max(this.healthNow.worstStallMs, Math.round(late));
      this.log(`the event loop stalled for ${Math.round(late)} ms (nothing read the device meanwhile)`);
    }, 250);
    this.lag.unref();
  }

  /** A switch per device in the packaged app's menu ("Can control this Mac"); ignored outside one. */
  appSwitch(s: AppSwitch): this { this.appSw = s; this.bridge?.setSwitch(s); return this; }
  /** Running inside a packaged Mac app (its menu bar item pairs, forgets and quits). */
  get inApp(): boolean { return process.env.FIGOS_LINK_APP === "1"; }

  /** The event loop's stalls and the devices' silences so far (also logged as they happen). */
  health(): Health { return { ...this.healthNow }; }
  /** @internal */
  _silent(): void { this.healthNow.silentCloses++; }

  async close(): Promise<void> {
    if (this.lag) { clearInterval(this.lag); this.lag = null; }
    this.adv?.stop();
    for (const s of [...this.sessions.values()]) s.close("host closed");
    await new Promise<void>((res) => (this.server ? this.server.close(() => res()) : res()));
    wipe(this.key);
  }

  // ----- sessions (the device connects; §5) -----
  // a fixed window per address (at most HANDSHAKES_PER_MINUTE timestamps kept), at most 1024 addresses
  private rateOk(addr: string): boolean {
    const now = mono();
    if (this.attempts.size >= 1024) {
      for (const [k, v] of this.attempts) if (!v.some((t) => now - t < 60_000)) this.attempts.delete(k);
      if (this.attempts.size >= 1024) return false;
    }
    const a = (this.attempts.get(addr) ?? []).filter((t) => now - t < 60_000);
    if (a.length >= HANDSHAKES_PER_MINUTE) { this.attempts.set(addr, a); return false; }
    a.push(now);
    this.attempts.set(addr, a);
    return true;
  }

  private async accept(sock: Socket): Promise<void> {
    sock.setNoDelay(true);
    sock.setKeepAlive(true, 5000);             // the kernel notices a peer that vanished even if neither side writes
    const addr = sock.remoteAddress ?? "?";
    if (!this.rateOk(addr)) throw new Error(`too many handshakes from ${addr}`);
    if (this.handshaking >= HANDSHAKES_AT_ONCE) throw new Error("too many handshakes at once");
    this.handshaking++;
    try { await this.handshake(sock); }
    catch (e) {
      if (sock.bytesRead === 0) this.attempts.get(addr)?.pop();      // the device gave up on it before we read it
      throw e;
    } finally { this.handshaking--; }
  }

  private async handshake(sock: Socket): Promise<void> {
    const reader = new RecordReader(sock);
    const pre = await reader.next(5000);
    const p = parseSessionPreamble(pre);
    if (!p) throw new Error("not a Link session");
    const ver = p.versions.find(([maj]) => maj === VERSION[0]);
    const hs = new Handshake({ pattern: "IK", initiator: false, prologue: pre, s: this.key });
    let ch: Channel | null = null, ok = false;
    try {
    if (hs.readMessage(await reader.next(5000)).length) throw new Error("IK message 1 carries no payload");
    const pub = hs.rs!;
    const rec = this.record(pub);
    if (!rec || this.isForgotten(pub)) throw new Error(`a device this host doesn't know (${fingerprint(pub)})`);
    // the version chosen (0.0: none in common; the device tells its user which host to update)
    writeRecord(sock, hs.writeMessage(ver ? Uint8Array.of(VERSION[0], Math.min(VERSION[1], ver[1])) : Uint8Array.of(0, 0)));
    if (!ver) throw new Error("no Link version in common");
    const [c1, c2, k3] = hs.split();
    wipe(k3);
    ch = new Channel(c2, c1);
    // the device's HELLO first
    const hf = decodeFrame(ch.open(await reader.next(10_000)));
    if (hf.type !== T.HELLO) throw new Error("the device didn't start with HELLO");
    const hello = JSON.parse(decoder.decode(hf.payload)) as { device?: string; apps?: { id: string; i: number; v?: number }[]; features?: unknown };
    const s = new Session(this, sock, reader, ch, pub, hello.device ?? rec.name);
    s.durable = Array.isArray(hello.features) && hello.features.includes("durable");
    const serves: { id: string; caps: string[]; v: number }[] = [];
    for (const a of hello.apps ?? []) {
      if (typeof a.id !== "string" || !Number.isInteger(a.i) || a.i < 1 || a.i > 255) continue;
      s.app2idx.set(a.id, a.i); s.idx2app.set(a.i, a.id);
      const o = this.apps.get(a.id);
      if (o) serves.push({ id: a.id, caps: o.caps ?? [], v: o.version ?? 1 });
    }
    // what the device needs to say what's wrong when this host isn't there (link/SPEC.md §5.3, "where"): the app to
    // open, whether it starts at login, and this Mac's address (to tell "asleep" from "another network", and to wake it)
    const where = { app: this.opts.appName ?? process.env.FIGOS_LINK_APP_NAME ?? null, login: process.env.FIGOS_LINK_APP_LOGIN === "1", ...macAddress(sock.localAddress) };
    s.send({ type: T.HELLO, flags: 0, app: 0, id: 0, ref: 0, payload: utf8(JSON.stringify({ link: VERSION, name: this.name, computer: this.computer, serves, features: ["durable"], where })) });
    const id = fingerprint(pub);
    this.sessions.get(id)?.close("replaced by a new session");
    this.sessions.set(id, s);
    if (typeof hello.device === "string" && hello.device !== rec.name) rec.name = hello.device.slice(0, 47);
    rec.granted = [...s.app2idx.keys()];
    delete rec.pendingUntil;              // a pairing whose STORED got lost: the device's session proves it stored it
    this.saveState();
    const info = this.info(rec);
    this.log(`${info.name} connected (${[...s.app2idx.keys()].join(", ") || "no apps granted"})`);
    // apps the device no longer grants this host: what was queued for them is dropped, never sent elsewhere (§5.8)
    for (const e of this.durable.outbox(id)) if (!s.app2idx.has(e.app)) this.dropped(this.durable.revoke(id, e.app), E.DENIED);
    reader.onRecord = (r) => this.onRecord(s, r);
    reader.drain();
    sock.on("close", () => s.close("connection closed"));
    ok = true;
    for (const app of s.app2idx.keys()) this.apps.get(app)?.onConnect?.(info);
    this.emit("connect", info);
    this.pump(s);
    } finally { if (!ok) { hs.destroy(); ch?.wipe(); } }
  }

  /** @internal */
  _closed(s: Session, why: string): void {
    const id = fingerprint(s.pub);
    if (this.sessions.get(id) === s) this.sessions.delete(id);
    const rec = this.record(s.pub);
    if (!rec) return;
    const info = this.info(rec);
    this.log(`${info.name} disconnected (${why})`);
    for (const app of s.app2idx.keys()) this.apps.get(app)?.onDisconnect?.(info);
    this.emit("disconnect", info);
  }

  private onRecord(s: Session, r: Uint8Array): void {
    if (s.closed) return;
    let f: Frame;
    try { f = decodeFrame(s.ch.open(r)); } catch (e) { s.close(`bad record: ${(e as Error).message}`); return; }
    const now = mono(), gap = now - s.lastRx;
    // the device pings every 3 s of silence: a longer gap is the network (or this Mac) holding its packets back
    if (gap > 5000) { this.healthNow.rxGaps++; this.log(`${s.deviceName}: nothing came for ${(gap / 1000).toFixed(1)} s`); }
    s.lastRx = now;
    if (f.type === T.HELLO) { s.close("HELLO twice"); return; }
    try { this.onFrame(s, f); } catch (e) {
      if (e instanceof LinkError && e.code === E.BAD_FRAME) { s.close(e.message); return; }
      this.log(`frame: ${(e as Error).message}`);
    }
  }

  private message(s: Session, app: string, path: string, body: Uint8Array, msgId: bigint): Message {
    const rec = this.record(s.pub)!;
    return { device: this.info(rec), app, path, body, msgId, text: () => decoder.decode(body), json: () => JSON.parse(decoder.decode(body)),
      durable: false, deadline: Infinity, leftMs() { return this.deadline - mono(); }, receivedAt: Date.now() };
  }

  private onFrame(s: Session, f: Frame): void {
    if (f.type === T.PING) { if (!(f.flags & FLAG_PONG)) s.send({ ...f, flags: FLAG_PONG, payload: new Uint8Array(0) }); return; }
    if (f.type === T.RSP) {
      const p = s.pending.get(f.id);
      if (!p || p.app !== f.app) return;                 // late, or not the answer to it (same session, app and id: §5.5)
      s.pending.delete(f.id); clearTimeout(p.timer);
      const body = f.payload.slice();
      p.resolve({ status: f.ref, body, text: () => decoder.decode(body), json: () => JSON.parse(decoder.decode(body)) });
      return;
    }
    if (f.type === T.ERR) {
      const p = s.pending.get(f.id);
      if (p && p.app === f.app) { s.pending.delete(f.id); clearTimeout(p.timer); p.reject(new LinkError(f.ref, decoder.decode(f.payload))); return; }
      this.log(`the device says ${E_NAMES[f.ref] ?? f.ref}: ${decoder.decode(f.payload)}`);
      return;
    }
    if (f.type === T.ACK) { if (s.durable && f.app) this.onAck(s, f); return; }
    if (f.app === 0) {
      if (f.type === T.MSG) {
        const m = decodeMsg(f.payload);
        if (m.path === "sys/forget") {                   // the device forgot this host: drop it (not a refusal)
          const p = toHex(s.pub);
          this.state.devices = this.state.devices.filter((w) => w.pub !== p);
          this.saveState();
          this.dropped(this.durable.forget(fingerprint(s.pub)), E.DENIED);
          this.log("the device forgot this host");
          s.close("forgotten by the device");
        }
      }
      return;
    }
    const app = s.idx2app.get(f.app);
    const o = app ? this.apps.get(app) : undefined;
    if (f.type === T.MSG && f.flags & FLAG_DURABLE) {
      if (!s.durable) throw new LinkError(E.BAD_FRAME, "a durable message without the feature");
      const d = decodeDurable(f.payload, !!(f.flags & FLAG_FILE));
      if (!app || !o) { s.send({ type: T.ERR, flags: 0, app: f.app, id: f.id, ref: E.UNKNOWN_APP, payload: new Uint8Array(0) }); return; }
      if (s.waiting >= 64 || s.waitingBytes >= 2 * FILE_MAX) throw new LinkError(E.BAD_FRAME, "too many durable frames waiting");
      s.waiting++; s.waitingBytes += f.payload.length;
      // its deadline counts from when it came, not from when its turn comes
      const arrived = mono(), arrivedAt = Date.now();
      const key = `${fingerprint(s.pub)}/${app}`;
      const next = (this.chains.get(key) ?? Promise.resolve())
        .then(() => this.onDurable(s, f.app, f.id, d, app, o, arrived, arrivedAt))
        .catch((e: unknown) => s.close(`${app} ${d.path}: ${(e as Error)?.message ?? e}`))
        .finally(() => { s.waiting--; s.waitingBytes -= f.payload.length; });
      this.chains.set(key, next);
      return;
    }
    if (f.type === T.MSG) {
      const m = decodeMsg(f.payload);
      if (!app || !o) { s.send({ type: T.ERR, flags: 0, app: f.app, id: f.id, ref: E.UNKNOWN_APP, payload: new Uint8Array(0) }); return; }
      Promise.resolve()
        .then(() => o.onMessage?.(this.message(s, app, m.path, m.body.slice(), (BigInt(m.idHi) << 32n) | BigInt(f.id))))
        .catch((e: unknown) => this.log(`${app} ${m.path}: ${(e as Error)?.message ?? e}`));
      return;
    }
    if (f.type === T.REQ) {
      const q = decodeReq(f.payload);
      const deadline = mono() + q.timeoutMs;
      const reply = (status: number, body: Uint8Array): void => {
        if (mono() > deadline || s.closed) return;       // the device gave up: say nothing
        const big = body.length > PAYLOAD_MAX;
        try { s.send({ type: T.RSP, flags: 0, app: f.app, id: f.id, ref: big ? E.TOO_BIG : status, payload: big ? new Uint8Array(0) : body }); }
        catch { /* closed meanwhile */ }
      };
      if (!app || !o?.onRequest) { s.send({ type: T.RSP, flags: 0, app: f.app, id: f.id, ref: app ? E.UNKNOWN_PATH : E.UNKNOWN_APP, payload: new Uint8Array(0) }); return; }
      if (q.timeoutMs < 1 || q.timeoutMs > TIMEOUT_MAX) { s.send({ type: T.RSP, flags: 0, app: f.app, id: f.id, ref: E.EXPIRED, payload: new Uint8Array(0) }); return; }
      if (s.handling >= REQUESTS_AT_ONCE) { reply(E.BUSY, new Uint8Array(0)); return; }
      const req: Request = { ...this.message(s, app, q.path, q.body.slice(), q.op), timeoutMs: q.timeoutMs, deadline };
      s.handling++;
      Promise.resolve()
        .then(() => {
          // never start an effect for a device that gave up or went away (the deadline is checked right before)
          if (s.closed || mono() >= deadline) throw new LinkError(E.EXPIRED);
          return o.onRequest!(req);
        })
        .then((b) => reply(E.OK, toBytes(b)))
        .catch((e: unknown) => {
          if (e instanceof LinkError) reply(e.code, utf8(e.message));
          else { this.log(`${app} ${q.path}: ${(e as Error)?.message ?? e}`); reply(E.REMOTE, utf8((e as Error)?.message ?? "failed")); }
        })
        .finally(() => { s.handling--; });
      return;
    }
    // ITEMS, CURSOR, CHAN_*: features this library doesn't offer yet (none negotiated): ignored (§8)
  }

  // ----- durable messages from a device (§5.8, the receiver's rules) -----
  private async onDurable(s: Session, idx: number, seq: number, d: Durable, app: string, o: ServeOptions, arrived: number, arrivedAt: number): Promise<void> {
    if (s.closed) return;
    const dev = fingerprint(s.pub);
    // a file being put together takes only its own next chunk: anything else of the app's stream is out of order
    const asm = s.files.get(app);
    if (asm && !(d.file && d.file.offset > 0)) throw new LinkError(E.BAD_FRAME, "a durable frame inside a file");
    const ack = (id: number, ref: number): void => {
      try { s.send({ type: T.ACK, flags: 0, app: idx, id, ref, payload: encodeAck(d.stream) }); } catch { /* closed: it comes again */ }
    };
    // 1. a new stream (the device started again), 2. a resend (already handled: acked again), 3. past its time
    const { decision, st } = rxDecide(this.durable.rx(dev, app), d.stream, seq, d.left, d.expires, Date.now() / 1000);
    if (decision === "dup") { if (!d.file || d.file.offset === 0) ack(st.H, E.OK); return; }
    let body = d.body, meta: Uint8Array | undefined, fileDeadline: number | undefined, firstAt: number | undefined;
    if (d.file) {
      let a = s.files.get(app);
      if (d.file.offset === 0) {
        if (decision === "expired") {                                       // judged at its first chunk; the rest are ignored
          s.files.delete(app);
          this.recordRx(dev, app, d.stream, seq);
          ack(seq, E.EXPIRED);
          return;
        }
        if (d.file.total > Math.min(o.maxFileBytes ?? FILE_MAX, FILE_MAX)) {
          s.files.delete(app);
          this.recordRx(dev, app, d.stream, seq);
          ack(seq, E.TOO_BIG);                                               // its later chunks are resends now: ignored
          return;
        }
        a = { stream: d.stream, seq, total: d.file.total, meta: d.file.meta.slice(), parts: [], have: 0, deadline: d.left === NEVER ? Infinity : arrived + d.left * 1000, firstAt: arrivedAt };
        s.files.set(app, a);
      } else if (!a || a.stream !== d.stream || a.seq !== seq || a.have !== d.file.offset || a.total !== d.file.total) {
        throw new LinkError(E.BAD_FRAME, "a file chunk out of order");
      }
      a.parts.push(d.body.slice());
      a.have += d.body.length;
      if (a.have < a.total) return;
      s.files.delete(app);
      body = concat(...a.parts);
      meta = a.meta;
      fileDeadline = a.deadline;
      firstAt = a.firstAt;
    }
    if (decision === "expired") {                                             // never handled
      this.recordRx(dev, app, d.stream, seq);
      ack(seq, E.EXPIRED);
      return;
    }
    const deadline = fileDeadline ?? (d.left === NEVER ? Infinity : arrived + d.left * 1000);
    if (mono() >= deadline) {                                                 // its time ran out while it waited its turn
      this.recordRx(dev, app, d.stream, seq);
      ack(seq, E.EXPIRED);
      return;
    }
    const m: Message = {
      ...this.message(s, app, d.path, body, (BigInt(d.stream) << 32n) | BigInt(seq)),
      durable: true, kind: d.kind === KIND.LATEST ? "latest" : "queue", deadline, receivedAt: arrivedAt,
    };
    if (meta) { const mt = meta; m.file = { meta: mt, metaText: () => decoder.decode(mt), metaJson: () => JSON.parse(decoder.decode(mt)), firstAt }; }
    let status: number = E.OK;
    if (!o.onMessage) status = E.UNKNOWN_PATH;
    else {
      try { await o.onMessage(m); } catch (e) {
        if (e instanceof LinkError && e.code === E.BUSY) { s.close(`${app} can't take ${d.path} now (it will come again)`); return; }
        status = e instanceof LinkError ? e.code : E.REMOTE;
        this.log(`${app} ${d.path}: refused (${E_NAMES[status] ?? status}): ${(e as Error)?.message ?? e}`);
      }
    }
    this.recordRx(dev, app, d.stream, seq);                                   // 4. handled: recorded, then acknowledged
    ack(seq, status);
  }

  /** The high mark moves only forward in a stream (a new stream starts it again). */
  private recordRx(dev: string, app: string, stream: number, seq: number): void {
    const cur = this.durable.rx(dev, app);
    if (cur.S === stream && cur.H >= seq) return;
    this.durable.setRx(dev, app, { S: stream, H: seq });
  }

  // ----- durable messages to a device -----
  private dropped(gone: OutEntry[], status: number): void {
    for (const e of gone) {
      const msgId = (BigInt(e.stream) << 32n) | BigInt(e.seq);
      this.emit("acked", { device: e.device, app: e.app, path: e.path, msgId, status } satisfies QueueEvent);
    }
  }

  private onAck(s: Session, f: Frame): void {
    const app = s.idx2app.get(f.app);
    if (!app) return;
    const stream = decodeAck(f.payload), dev = fingerprint(s.pub);
    const t = this.durable.tx(dev, app);
    if (t.stream !== stream || f.id >= t.next) return;                       // a stream this host isn't using, a number never sent
    // an ACK covers only what went out in this session: past that (a resend's ACK of an older session's high mark, or a
    // device lying) it must not delete what's still waiting; the rest are acknowledged as they go out again
    const fl = s.inflight.get(app) ?? [];
    const top = fl.reduce((n, x) => Math.max(n, x.seq), 0), upto = Math.min(f.id, top);
    if (upto <= t.acked) return;
    const gone = this.durable.remove((e) => e.device === dev && e.app === app && e.stream === stream && e.seq <= upto);
    t.acked = upto;
    this.durable.save();
    s.inflight.set(app, fl.filter((x) => x.seq > upto));
    for (const e of gone) {
      const msgId = (BigInt(e.stream) << 32n) | BigInt(e.seq);
      this.sentOnce.delete(msgId);
      this.emit("acked", { device: dev, app, path: e.path, msgId, status: e.seq === f.id ? f.ref : E.OK } satisfies QueueEvent);
    }
    this.pump(s);
  }

  /** Sends what's queued for this session's device, oldest first, within the window (8 messages, 64 KB). */
  private pump(s: Session): void {
    if (s.closed || !s.durable) return;
    const dev = fingerprint(s.pub), now = Date.now();
    const list = this.durable.outbox(dev).sort((a, b) => a.seq - b.seq);
    let changed = false;
    for (const e of list) {
      const idx = s.app2idx.get(e.app);
      if (!idx) continue;
      const fl = s.inflight.get(e.app) ?? [];
      s.inflight.set(e.app, fl);
      if (fl.some((x) => x.seq >= e.seq)) continue;                          // sent in this session already
      if (fl.length >= 8 || fl.reduce((n, x) => n + x.bytes, 0) >= 65536) continue;
      const msgId = (BigInt(e.stream) << 32n) | BigInt(e.seq);
      const left = e.deadline === null ? NEVER : Math.floor((e.deadline - now) / 1000);
      if (e.deadline !== null && left <= 0) {
        this.durable.remove((x) => x === e);
        changed = true;
        this.emit("expired", { device: dev, app: e.app, path: e.path, msgId, status: E.EXPIRED, unknown: this.sentOnce.delete(msgId) } satisfies QueueEvent);
        continue;
      }
      const body = Buffer.from(e.body, "base64");
      try {
        s.send({ type: T.MSG, flags: FLAG_DURABLE, app: idx, id: e.seq, ref: 0,
          payload: encodeDurable({ stream: e.stream, kind: e.kind, expires: e.deadline === null ? 0 : Math.floor(e.deadline / 1000), left, path: e.path, body }) });
      } catch { return; }
      fl.push({ seq: e.seq, bytes: body.length });
      this.sentOnce.add(msgId);
    }
    if (changed) this.durable.save();
  }

  /**
   * A durable message for a device app (§5.8): kept on disk until the device acknowledges it, sent whenever it's
   * connected, in order, at least once (the device drops resends). deviceId omitted: the one paired device that granted
   * the app. Returns its msgId; "acked" and "expired" events say what became of it.
   */
  queue(deviceId: string | undefined, app: string, path: string, body: Body = new Uint8Array(0), o: QueueOptions = {}): bigint {
    if (!pathOk(path)) throw new LinkError(E.BAD_FRAME, `bad path ${JSON.stringify(path)}`);
    if (o.latest && o.ttlMs === undefined) throw new Error("a LATEST message needs ttlMs");
    if (o.ttlMs !== undefined && !(o.ttlMs > 0)) throw new Error("ttlMs: more than 0");
    const devs = this.devices().filter((w) => (deviceId ? w.id === deviceId : w.granted.includes(app)));
    if (devs.length !== 1) throw new LinkError(devs.length ? E.BUSY : E.NO_HOST, devs.length ? "more than one device: name one" : "no paired device grants that app");
    const dev = devs[0].id;
    if (!devs[0].granted.includes(app)) throw new LinkError(E.DENIED, `the device hasn't granted ${app} to this host`);
    const b = toBytes(body);
    if (b.length > PAYLOAD_MAX - 14 - 1 - utf8(path).length) throw new LinkError(E.TOO_BIG);
    const t = this.durable.tx(dev, app);
    if (t.next >= 0xfffffff0) throw new LinkError(E.FULL, "this stream's numbers are spent");
    if (this.durable.outbox().length >= (this.opts.outboxMessages ?? OUTBOX_MESSAGES) || this.durable.outboxBytes() + b.length * 4 / 3 > (this.opts.outboxBytes ?? OUTBOX_BYTES))
      throw new LinkError(E.FULL, "the outbox is full: wait for the device, or raise outboxBytes");
    // changed in memory, then saved; a save that fails puts the memory back as it was, so nothing is half done
    const before = this.durable.snapshot();
    if (o.latest) this.durable.remove((e) => e.device === dev && e.app === app && e.path === path && e.kind === KIND.LATEST);
    const seq = t.next++;
    this.durable.add({ device: dev, app, stream: t.stream, seq, kind: o.latest ? KIND.LATEST : KIND.QUEUE, path,
      body: Buffer.from(b).toString("base64"), deadline: o.ttlMs === undefined ? null : Date.now() + o.ttlMs });
    try { this.durable.save(); } catch (e) { this.durable.restore(before); throw e; }
    const s = this.sessions.get(dev);
    if (s) this.pump(s);
    return (BigInt(t.stream) << 32n) | BigInt(seq);
  }

  /** What's queued and not yet acknowledged (for one device, or all). */
  outbox(deviceId?: string): Queued[] {
    return this.durable.outbox(deviceId).map((e) => ({ device: e.device, app: e.app, path: e.path, msgId: (BigInt(e.stream) << 32n) | BigInt(e.seq),
      kind: e.kind === KIND.LATEST ? "latest" : "queue", deadline: e.deadline ?? Infinity }));
  }

  private session(deviceId: string | undefined, app: string): [Session, number] {
    const s = deviceId ? this.sessions.get(deviceId) : [...this.sessions.values()].find((x) => x.app2idx.has(app));
    if (!s) throw new LinkError(E.OFFLINE, "the device isn't connected");
    const idx = s.app2idx.get(app);
    if (!idx) throw new LinkError(E.DENIED, `the device hasn't granted ${app} to this host`);
    return [s, idx];
  }

  /** A live message (NOW): fails with OFFLINE at once when the device isn't connected. Returns its msgId. */
  send(deviceId: string | undefined, app: string, path: string, body: Body = new Uint8Array(0)): bigint {
    const [s, idx] = this.session(deviceId, app);
    const n = (this.msgCount = (this.msgCount + 1) >>> 0);
    s.send({ type: T.MSG, flags: 0, app: idx, id: n, ref: 0, payload: encodeMsg(this.epoch, path, toBytes(body)) });
    return (BigInt(this.epoch) << 32n) | BigInt(n);
  }

  /** One request on a session: at most PENDING_REQUESTS wait at once, and only this session's answer from this app ends it. */
  private ask(s: Session, idx: number, path: string, body: Uint8Array, timeoutMs: number, opId?: bigint): Promise<Reply> {
    if (!Number.isInteger(timeoutMs) || timeoutMs < 1 || timeoutMs > TIMEOUT_MAX) throw new RangeError(`timeoutMs: 1 to ${TIMEOUT_MAX}`);
    if (s.pending.size >= PENDING_REQUESTS) throw new LinkError(E.BUSY, "too many requests waiting");
    const id = s.nextReq;
    s.nextReq = (s.nextReq + 1) >>> 0 || 1;
    if (s.pending.has(id)) throw new LinkError(E.BUSY, "that request id is still waiting");
    const op = opId ?? ((BigInt(this.epoch) << 32n) | BigInt(this.msgCount = (this.msgCount + 1) >>> 0));
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => { s.pending.delete(id); reject(new LinkError(E.TIMEOUT, "no reply in time (outcome unknown)")); }, timeoutMs);
      s.pending.set(id, { app: idx, resolve, reject, timer });
      try { s.send({ type: T.REQ, flags: 0, app: idx, id, ref: 0, payload: encodeReq(timeoutMs, op, path, body) }); }
      catch (e) { clearTimeout(timer); s.pending.delete(id); reject(e); }
    });
  }

  /** A request to the device app; rejects with LinkError(TIMEOUT) (outcome unknown), OFFLINE or BUSY (too many waiting). */
  request(deviceId: string | undefined, app: string, path: string, body: Body = new Uint8Array(0), o: RequestOptions = {}): Promise<Reply> {
    const [s, idx] = this.session(deviceId, app);
    return this.ask(s, idx, path, toBytes(body), o.timeoutMs ?? 5000, o.opId);
  }

  /** The device's log, redacted (SPEC §5.7 sys/logs): every line it still keeps, read in chunks. The device asks its user first (DENIED until they allow it, for 10 minutes). */
  async deviceLogs(deviceId?: string, o: { timeoutMs?: number } = {}): Promise<string> {
    const s = deviceId ? this.sessions.get(deviceId) : [...this.sessions.values()][0];
    if (!s) throw new LinkError(E.OFFLINE, "the device isn't connected");
    const timeoutMs = o.timeoutMs ?? 5000;
    let from = 0, text = "";
    for (let guard = 0; guard < 64; guard++) {
      const body = new Uint8Array(4); new DataView(body.buffer).setUint32(0, from, true);
      const r = await this.ask(s, 0, "sys/logs", body, timeoutMs);
      if (r.status === E.DENIED) throw new LinkError(E.DENIED, "the device asks its user first: allow it there, then ask again (10 minutes)");
      if (r.status !== 0 || r.body.length < 8) throw new LinkError(r.status || E.REMOTE, "the device refused sys/logs");
      const v = new DataView(r.body.buffer, r.body.byteOffset, r.body.byteLength);
      const next = v.getUint32(0, true), total = v.getUint32(4, true);
      text += new TextDecoder().decode(r.body.subarray(8));
      if (next >= total || next === from) break;
      from = next;
    }
    return text;
  }

  /** Forgets a device for good: its key is deleted, its session closed, and it's refused from then on. */
  async forgetDevice(deviceId: string): Promise<void> {
    const rec = this.state.devices.find((w) => fingerprint(fromHex(w.pub)) === deviceId);
    if (!rec) return;
    const pub = fromHex(rec.pub);
    const s = this.sessions.get(deviceId);
    if (s) {
      try { s.send({ type: T.MSG, flags: 0, app: 0, id: 0, ref: 0, payload: encodeMsg(this.epoch, "sys/forget", new Uint8Array(0)) }); } catch { /* gone */ }
      s.close("forgotten");
    }
    this.state.devices = this.state.devices.filter((w) => w !== rec);
    this.state.forgotten.push(toHex(hash(pub)));
    this.saveState();
    this.dropped(this.durable.forget(deviceId), E.DENIED);
    this.log(`forgot ${rec.name}`);
  }

  // ----- pairing (the host connects to the device in pairing mode; §4) -----
  async pair(o: PairOptions): Promise<DeviceInfo> {
    if (typeof o.onCode !== "function") throw new Error("pair() needs onCode: show the code and resolve true only after the user confirms it");
    const deadline = mono() + (o.timeoutMs ?? 120_000);
    let target = o.address;
    if (!target) {
      const found = await browse("_figlink-pair._tcp");
      const f = found.length === 1 ? found[0] : found.length ? await o.pick?.(found) : undefined;
      if (!f) throw new Error(found.length ? "more than one device is in pairing mode: give its address" : "no device in pairing mode found (Settings › Connected devices › Pair new device), or give its address");
      target = `${f.address}:${f.port}`;
    }
    const i = target.lastIndexOf(":");
    const hostPart = target.slice(0, i), port = Number(target.slice(i + 1));
    if (!hostPart || !port) throw new Error("address: HOST:PORT");
    const sock = createConnection({ host: hostPart, port });
    await new Promise<void>((res, rej) => { sock.once("connect", res); sock.once("error", rej); });
    sock.setNoDelay(true);
    const reader = new RecordReader(sock);
    const left = (cap: number): number => Math.max(1, Math.min(cap, deadline - mono()));
    let ch: Channel | null = null;
    let pubW: Uint8Array | null = null;
    let wipeKc: (() => void) | null = null;
    const abort = (reason: number): void => { try { if (ch) writeRecord(sock, ch.seal(Uint8Array.of(PK.ABORT, reason))); } catch { /* gone */ } };
    try {
      writeRecord(sock, PAIR_PREAMBLE);
      const hs = new Handshake({ pattern: "XX", initiator: true, prologue: PAIR_PREAMBLE, s: this.key });
      wipeKc = () => hs.destroy();         // until the split: the handshake's secrets
      writeRecord(sock, hs.writeMessage());
      hs.readMessage(await reader.next(left(10_000)));
      writeRecord(sock, hs.writeMessage());
      pubW = hs.rs!.slice();
      const h = hs.h.slice();
      const [c1, c2, kc] = hs.split();
      wipeKc = () => wipe(kc);
      ch = new Channel(c1, c2);
      const c = ch;
      const sendP = (kind: number, body: Uint8Array = new Uint8Array(0)): void => writeRecord(sock, c.seal(concat(Uint8Array.of(kind), body)));
      const nextP = async (ms: number): Promise<[number, Uint8Array]> => {
        const pt = c.open(await reader.next(left(ms)));
        if (pt.length < 1) throw new Error("empty pairing message");
        if (pt[0] === PK.ABORT) throw new PairAborted(pt[1] ?? AB.DECLINED);
        return [pt[0], pt.subarray(1)];
      };
      const reqBody = utf8(JSON.stringify({
        name: this.name, computer: this.computer, platform: process.platform === "darwin" ? "macos" : process.platform === "win32" ? "windows" : process.platform, port: this.port,
        apps: [...this.apps].map(([id, a]) => ({ id, caps: a.caps ?? [] })), lib: "@figos/link 0.1",
      }));
      if (reqBody.length > 1000) throw new Error("too many apps or capabilities to pair (the request is over 1000 bytes)");
      sendP(PK.REQ, reqBody);
      let [k, b] = await nextP(10_000);
      if (k !== PK.COMMIT || b.length < 32) throw new Error("expected the device's commitment");
      const cw = b.slice(0, 32);
      let deviceName = "figOS device";
      try { const wi = JSON.parse(decoder.decode(b.subarray(32))) as { name?: string }; if (typeof wi.name === "string") deviceName = wi.name.slice(0, 47); } catch { /* none */ }
      const nm = randomBytes(16);
      sendP(PK.NONCE, nm);
      [k, b] = await nextP(10_000);
      if (k !== PK.REVEAL || b.length !== 16) throw new Error("expected the device's nonce");
      const nw = b.slice();
      if (!equal(commitOf(h, nw), cw)) { abort(AB.COMMIT); throw new Error("the device's nonce doesn't match its commitment"); }
      const code = codeOf(h, nm, nw);
      // the device's confirmation may come while the user is still looking at the code: keep reading
      const ev: { deviceOk: { granted: string[] } | null; stored: boolean; err: Error | null } = { deviceOk: null, stored: false, err: null };
      let notify = (): void => {};
      const changed = (): Promise<void> => new Promise<void>((res) => { notify = res; setTimeout(res, 250); });
      void (async () => {
        try {
          for (;;) {
            const [kk, bb] = await nextP(Math.max(1, deadline - mono()));
            if (kk === PK.CONFIRM && bb.length >= 32 && !ev.deviceOk) {
              if (!equal(bb.subarray(0, 32), macOf(kc, "W", h, code))) { abort(AB.MAC); throw new Error("the device's confirmation doesn't match"); }
              let granted: string[] = [];
              try { const g = JSON.parse(decoder.decode(bb.subarray(32))) as { granted?: unknown }; if (Array.isArray(g.granted)) granted = g.granted.filter((x): x is string => typeof x === "string"); } catch { /* none */ }
              ev.deviceOk = { granted };
            } else if (kk === PK.STORED && ev.deviceOk) ev.stored = true;
            else throw new Error(`unexpected pairing message ${kk}`);
            notify();
          }
        } catch (e) { ev.err = e as Error; notify(); }
      })();
      const waitFor = async (cond: () => boolean, by = deadline): Promise<void> => {
        while (!cond()) {
          if (ev.err) throw ev.err;
          if (mono() > by) throw new Error("pairing timed out");
          await changed();
        }
      };
      const fp = fingerprint(pubW);
      let settled = false;
      const yes = await new Promise<boolean>((resolve, reject) => {
        Promise.resolve().then(() => o.onCode(prettyCode(code), { name: deviceName, fingerprint: prettyFingerprint(fp), address: target! })).then(resolve, reject);
        void (async () => {               // the device may say no (or the time run out) while the user looks
          while (!settled) {
            if (ev.err) { reject(ev.err); return; }
            if (mono() > deadline) { reject(new Error("pairing timed out")); return; }
            await changed();
          }
        })();
      });
      settled = true;
      if (!yes) { abort(AB.DECLINED); throw new Error("not confirmed on this computer"); }
      sendP(PK.CONFIRM, macOf(kc, "H", h, code));
      await waitFor(() => ev.deviceOk !== null);
      // both confirmed: keep the device (pending until it says it stored this host), tell it
      // both confirmed: keep the device as pending (§4.6: the device writes last), tell it, and keep it for good when it
      // says it stored this host (or when it connects within a minute, if that message got lost)
      const rec: DeviceRecord = { pub: toHex(pubW), name: deviceName, pairedAt: new Date().toISOString(), granted: ev.deviceOk!.granted, pendingUntil: Date.now() + PENDING_MS };
      this.state.forgotten = this.state.forgotten.filter((x) => x !== toHex(hash(pubW!)));
      this.state.devices = this.state.devices.filter((w) => w.pub !== rec.pub).concat(rec);
      this.saveState();
      this.dropped(this.durable.forget(fp), E.DENIED);          // paired again: both sides' streams start over
      sendP(PK.DONE);
      const storedBy = Math.min(deadline, mono() + 10_000);   // a wire step: 10 s (§4.4)
      try { await waitFor(() => ev.stored, storedBy); }
      catch (e) {
        // no STORED: the record stays pending for its minute (a session from the device keeps it), then goes
        setTimeout(() => { if (rec.pendingUntil) { this.state.devices = this.state.devices.filter((w) => w !== rec); this.saveState(); } }, PENDING_MS).unref();
        throw e;
      }
      delete rec.pendingUntil;
      this.saveState();
      this.log(`paired with ${deviceName} (${prettyFingerprint(fp)})`);
      return this.info(rec);
    } catch (e) {
      if (e instanceof PairAborted) throw new Error(e.reason === AB.DECLINED ? "declined on the device" : `the device stopped pairing (${e.reason})`);
      throw e;
    } finally {
      ch?.wipe();
      wipeKc?.();
      sock.destroy();
    }
  }
}

class PairAborted extends Error { reason: number; constructor(reason: number) { super(`aborted ${reason}`); this.reason = reason; } }

/** This Mac's address on the interface a session came in on: its IPv4, netmask and hardware address (for Wake-on-LAN). */
function macAddress(local: string | undefined): { ip?: string; mask?: string; mac?: string } {
  const ip = (local ?? "").replace(/^::ffff:/, "");
  for (const list of Object.values(networkInterfaces())) {
    for (const a of list ?? []) {
      if (a.family === "IPv4" && a.address === ip) return { ip, mask: a.netmask, mac: a.mac && a.mac !== "00:00:00:00:00:00" ? a.mac : undefined };
    }
  }
  return ip ? { ip } : {};
}
