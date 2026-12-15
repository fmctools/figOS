// Records over a TCP stream: each one is preceded by its length, 2 bytes big-endian (link/SPEC.md §3.1).
import type { Socket } from "node:net";
import { RECORD_MAX } from "./proto.ts";

const MAX_QUEUED = 8;                    // records waiting to be read: more is a peer flooding a handshake

export class RecordReader {
  private buf = Buffer.alloc(0);
  private waiters: { resolve: (b: Uint8Array) => void; reject: (e: Error) => void; timer?: NodeJS.Timeout }[] = [];
  private queue: Uint8Array[] = [];
  private error: Error | null = null;
  private sock: Socket;
  private max: number;
  /** Set: records go here instead of next(). */
  onRecord: ((r: Uint8Array) => void) | null = null;

  constructor(sock: Socket, max = RECORD_MAX + 64) {
    this.sock = sock; this.max = max;
    sock.on("data", (d: Buffer) => this.feed(d));
    sock.on("close", () => this.fail(new Error("connection closed")));
    sock.on("error", (e: Error) => this.fail(e));
  }
  private feed(d: Buffer): void {
    if (this.error || this.sock.destroyed) return;
    this.buf = Buffer.concat([this.buf, d]);
    while (this.buf.length >= 2) {
      // once the connection is failed or closed (by a handler below, say), nothing more is handed out
      if (this.error || this.sock.destroyed) { this.buf = Buffer.alloc(0); return; }
      const n = this.buf.readUInt16BE(0);
      if (n === 0 || n > this.max) { this.abort(new Error("record too long")); return; }
      if (this.buf.length < 2 + n) break;
      const r = new Uint8Array(this.buf.subarray(2, 2 + n));
      this.buf = this.buf.subarray(2 + n);
      if (this.onRecord) this.onRecord(r);
      else {
        const w = this.waiters.shift();
        if (w) { if (w.timer) clearTimeout(w.timer); w.resolve(r); }
        else if (this.queue.length >= MAX_QUEUED) { this.abort(new Error("too many records")); return; }
        else this.queue.push(r);
      }
    }
    if (this.buf.length > this.max + 2) this.abort(new Error("record too long"));
  }
  private abort(e: Error): void { this.sock.destroy(); this.fail(e); }
  private fail(e: Error): void {
    if (this.error) return;
    this.error = e;
    this.buf = Buffer.alloc(0);
    this.queue = [];
    for (const w of this.waiters.splice(0)) { if (w.timer) clearTimeout(w.timer); w.reject(e); }
  }
  /** The next record, or a rejection after ms. */
  next(ms: number): Promise<Uint8Array> {
    const q = this.queue.shift();
    if (q) return Promise.resolve(q);
    if (this.error) return Promise.reject(this.error);
    return new Promise((resolve, reject) => {
      const w: (typeof this.waiters)[number] = { resolve, reject };
      w.timer = setTimeout(() => { this.waiters = this.waiters.filter((x) => x !== w); reject(new Error("timed out")); }, ms);
      this.waiters.push(w);
    });
  }
  /** Hand any queued records to onRecord (after switching to it). */
  drain(): void { if (this.onRecord) for (const r of this.queue.splice(0)) { if (this.error) return; this.onRecord(r); } }
}

export function writeRecord(sock: Socket, r: Uint8Array): void {
  if (r.length === 0 || r.length > 0xffff) throw new Error("record length");
  if (sock.destroyed) throw new Error("connection closed");
  const h = Buffer.alloc(2);
  h.writeUInt16BE(r.length);
  sock.write(Buffer.concat([h, r]));
}
