// What a host keeps for durable delivery (link/SPEC.md §5.8), in one file in its data dir (durable.json, 0600),
// written whole to a temporary file, flushed to disk and renamed over the old one before anything depends on it:
//   rx      per device and app: the stream S being read and the highest seq H handled (recorded before each ACK)
//   tx      per device and app: the stream this host sends in, the next seq (never reused), the highest acked
//   outbox  the durable messages for devices, until acked (or dropped: expired, replaced, revoked, forgotten)
import { closeSync, existsSync, fsyncSync, openSync, readFileSync, renameSync, writeSync } from "node:fs";
import { dirname } from "node:path";
import { randomBytes } from "./crypto.ts";

export interface RxState { S: number; H: number }
export interface TxState { stream: number; next: number; acked: number }
export interface OutEntry {
  device: string; app: string; stream: number; seq: number; kind: number; path: string;
  body: string;                 // base64
  deadline: number | null;      // Date.now() past which it expires; null: never
}
interface File { rx: Record<string, Record<string, RxState>>; tx: Record<string, Record<string, TxState>>; outbox: OutEntry[] }

/**
 * The receiver's rules (SPEC §5.8) for a durable frame of stream/seq (a file: its first chunk), given what was handled
 * (st): "dup" (a resend: ack H again), "expired" (record seq as handled, ack EXPIRED), or "deliver" (hand it to the app,
 * then record seq and ack the outcome). st is the state to use from then on (S changed for a new stream).
 */
export function rxDecide(st: RxState, stream: number, seq: number, left: number, expires: number, nowS: number, clockValid = true):
  { decision: "dup" | "expired" | "deliver"; st: RxState } {
  const cur = stream === st.S ? st : { S: stream, H: 0 };
  if (seq <= cur.H) return { decision: "dup", st: cur };
  if (left === 0 || (expires !== 0 && clockValid && nowS > expires)) return { decision: "expired", st: cur };
  return { decision: "deliver", st: cur };
}

/** Writes a file so a crash leaves the old one or the new one, whole: a temporary file, flushed to disk, renamed over it, and the rename itself flushed. */
export function writeDurable(path: string, data: string): void {
  const tmp = `${path}.tmp`;
  const fd = openSync(tmp, "w", 0o600);
  try {
    // every byte, however many writeSync takes (it may write fewer than asked)
    const buf = Buffer.from(data, "utf8");
    for (let at = 0; at < buf.length;) at += writeSync(fd, buf, at, buf.length - at);
    fsyncSync(fd);
  } finally { closeSync(fd); }
  renameSync(tmp, path);
  if (process.platform === "win32") return;            // (NTFS journals the rename; Windows can't fsync a folder)
  const dir = openSync(dirname(path), "r");
  try { fsyncSync(dir); } finally { closeSync(dir); }
}

const u32ok = (n: unknown): n is number => typeof n === "number" && Number.isInteger(n) && n >= 0 && n <= 0xffffffff;

/** A random stream id: 32 bits, never 0. */
export function newStream(): number {
  for (;;) { const b = randomBytes(4); const n = ((b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]) >>> 0; if (n) return n; }
}

export class DurableStore {
  private path: string;
  private f: File = { rx: {}, tx: {}, outbox: [] };
  constructor(path: string) {
    this.path = path;
    if (!existsSync(path)) return;
    // a file that doesn't parse stops the host: writing over it would forget what was handled (and repeat it)
    const j = JSON.parse(readFileSync(path, "utf8")) as Partial<File>;
    for (const [d, apps] of Object.entries(j.rx ?? {})) for (const [a, s] of Object.entries(apps ?? {}))
      if (u32ok(s?.S) && u32ok(s?.H)) (this.f.rx[d] ??= {})[a] = { S: s.S, H: s.H };
    for (const [d, apps] of Object.entries(j.tx ?? {})) for (const [a, s] of Object.entries(apps ?? {}))
      if (u32ok(s?.stream) && s.stream && u32ok(s?.next) && u32ok(s?.acked)) (this.f.tx[d] ??= {})[a] = { stream: s.stream, next: s.next, acked: s.acked };
    for (const e of j.outbox ?? []) {
      if (e && typeof e.device === "string" && typeof e.app === "string" && u32ok(e.stream) && u32ok(e.seq) && typeof e.path === "string"
        && typeof e.body === "string" && (e.deadline === null || typeof e.deadline === "number") && (e.kind === 1 || e.kind === 2)) this.f.outbox.push(e);
    }
  }

  /** Written, flushed to disk and renamed into place: when this returns, a crash can't undo it. */
  save(): void { writeDurable(this.path, JSON.stringify(this.f)); }
  /** The state as it is, to put back with restore() when a save after a change fails. */
  snapshot(): string { return JSON.stringify(this.f); }
  restore(s: string): void { this.f = JSON.parse(s) as File; }

  rx(device: string, app: string): RxState { return this.f.rx[device]?.[app] ?? { S: 0, H: 0 }; }
  setRx(device: string, app: string, s: RxState): void { (this.f.rx[device] ??= {})[app] = { S: s.S, H: s.H }; this.save(); }

  /** This host's sending state for a device and app (a new stream when there's none). Not saved here. */
  tx(device: string, app: string): TxState {
    const t = this.f.tx[device]?.[app];
    if (t) return t;
    const n = { stream: newStream(), next: 1, acked: 0 };
    (this.f.tx[device] ??= {})[app] = n;
    return n;
  }

  /** Bytes the outbox holds (bodies, base64). */
  outboxBytes(): number { return this.f.outbox.reduce((n, e) => n + e.body.length, 0); }
  outbox(device?: string): OutEntry[] { return this.f.outbox.filter((e) => !device || e.device === device); }
  add(e: OutEntry): void { this.f.outbox.push(e); }
  /** Removes entries; returns them. Not saved here. */
  remove(pred: (e: OutEntry) => boolean): OutEntry[] {
    const gone = this.f.outbox.filter(pred);
    if (gone.length) this.f.outbox = this.f.outbox.filter((e) => !pred(e));
    return gone;
  }

  /** Everything about a device (it was forgotten, or paired again: its streams start over). */
  forget(device: string): OutEntry[] {
    delete this.f.rx[device];
    delete this.f.tx[device];
    const gone = this.remove((e) => e.device === device);
    this.save();
    return gone;
  }
  /** An app the device no longer grants: its queued messages are dropped, and a later grant starts a new stream. */
  revoke(device: string, app: string): OutEntry[] {
    const gone = this.remove((e) => e.device === device && e.app === app);
    if (this.f.tx[device]?.[app]) delete this.f.tx[device][app];
    if (this.f.rx[device]?.[app]) delete this.f.rx[device][app];
    this.save();
    return gone;
  }
}
