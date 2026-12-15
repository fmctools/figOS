// A Notes host paired with the TypeScript device stand-in (link/js/test/device.ts) over real TCP, as
// link/js/test/durable.test.ts does: a session that names "durable", durable note/add frames and note/voice files from
// the device, and what the host sends back (the live status, note/saved). A fake osascript: nothing reaches Notes.
import { mkdtempSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createConnection, createServer, type Socket } from "node:net";
import { randomBytes, utf8 } from "../../../js/src/crypto.ts";
import { Host } from "../../../js/src/host.ts";
import {
  E, FLAG_DURABLE, FLAG_FILE, KIND, NEVER, T, decodeAck, decodeDurable, decodeFrame, decodeMsg, encodeDurable, encodeFrame, encodeMsg, encodeReq, type Frame,
} from "../../../js/src/proto.ts";
import { RecordReader, writeRecord } from "../../../js/src/records.ts";
import { DevicePairing, DeviceSession } from "../../../js/test/device.ts";
import type { Osascript, OsaResult } from "../backends.ts";
import { loadConfig, Notes, type Config, type NotesOptions } from "../notes-host.ts";

export { E };
/** Whatever a test opened (hosts, sessions), closed after it even when it failed: a listening host keeps node running. */
const opened: (() => Promise<void> | void)[] = [];
export async function cleanup(): Promise<void> { for (const c of opened.splice(0).reverse()) { try { await c(); } catch { /* closed */ } } }
const dec = new TextDecoder();
export const tmp = (p = "notes-"): string => mkdtempSync(join(tmpdir(), `figos-${p}`));
export const sleep = (ms: number): Promise<void> => new Promise((r) => setTimeout(r, ms));
export async function until(pred: () => boolean, ms = 4000, what = "a condition"): Promise<void> {
  const end = Date.now() + ms;
  while (!pred()) { if (Date.now() > end) throw new Error(`timed out waiting for ${what}`); await sleep(20); }
}

/** What Notes' "plaintext" gives for a body the host wrote (a <div> a line). */
export const plainOf = (html: string): string => html.replace(/<div><br><\/div>/g, "\n").replace(/<\/div>/g, "\n").replace(/<div>/g, "")
  .replace(/&lt;/g, "<").replace(/&gt;/g, ">").replace(/&quot;/g, '"').replace(/&#39;/g, "'").replace(/&amp;/g, "&").replace(/\n$/, "");
/** Stands in for /usr/bin/osascript: records every call; `mode` says what Notes would do. */
export class FakeNotes {
  calls: { script: string; argv: string[] }[] = [];
  notes = new Map<string, string>();        // id → body
  mode: "ok" | "deny" | "fail" = "ok";
  onCreate?: () => void;
  run: Osascript = async (script, argv): Promise<OsaResult> => {
    this.calls.push({ script, argv });
    if (this.mode === "deny") return { code: 1, stdout: "", stderr: "execution error: Not authorized to send Apple events to Notes. (-1743)\n" };
    if (this.mode === "fail") return { code: 1, stdout: "", stderr: "execution error: Notes got an error: AppleEvent timed out. (-1712)\n" };
    if (argv[0] === "create") {
      this.onCreate?.();
      const id = `x-coredata://FAKE/ICNote/p${this.notes.size + 1}`;
      this.notes.set(id, argv[2]);
      return { code: 0, stdout: id + "\n", stderr: "" };
    }
    if (argv[0] === "get") {
      const b = this.notes.get(argv[1]);
      return { code: 0, stdout: b === undefined ? "gone\n" : `ok\n${plainOf(b)}\n`, stderr: "" };
    }
    if (argv[0] === "set") {
      if (!this.notes.has(argv[1])) return { code: 0, stdout: "gone\n", stderr: "" };
      this.notes.set(argv[1], argv[2]);
      return { code: 0, stdout: "ok\n", stderr: "" };
    }
    if (argv[0] === "list") {
      const out = [...this.notes].map(([id, b], i) => [id, String(10 * (this.notes.size - i)), plainOf(b).split("\n")[0], plainOf(b)].join("\u001f") + "\u001e").join("");
      return { code: 0, stdout: out + "\n", stderr: "" };
    }
    if (argv[0] === "update") {
      if (!this.notes.has(argv[1])) return { code: 0, stdout: "gone\n", stderr: "" };
      this.notes.set(argv[1], argv[2]);
      return { code: 0, stdout: "ok\n", stderr: "" };
    }
    return { code: 1, stdout: "", stderr: "unexpected script" };
  };
  creates(): string[][] { return this.calls.filter((c) => c.argv[0] === "create").map((c) => c.argv); }
}

/** A Host (a file key, no mDNS) with the device paired, and a Notes on it. */
export async function notesHost(o: { dataDir?: string; wkey?: Uint8Array; config?: Partial<Config>; notes?: Partial<NotesOptions> } = {}) {
  const dataDir = o.dataDir ?? tmp();
  const wkey = o.wkey ?? randomBytes(32);
  const host = await Host.open({ appId: "test.notes", name: "Notes host", keyStore: "file", dataDir, advertise: false });
  const lines: string[] = [];
  const notes = new Notes({ host, dataDir, config: { ...loadConfig(dataDir), ...o.config }, inApp: () => "Terminal",
    log: (l) => lines.push(l), authRetryMs: 150, backoffMs: 100, transcriber: null, ...o.notes });
  notes.serve();
  await host.start();
  if (!host.devices().length) {
    const port: number = await new Promise((ready) => {
      const srv = createServer((sock: Socket) => {
        const w = new DevicePairing(wkey, { name: "figOS-DUR" });
        const rd = new RecordReader(sock);
        let first = true, allowed = false;
        rd.onRecord = (r) => {
          if (first) { first = false; return; }
          for (const out of w.input(r)) writeRecord(sock, out);
          if (w.code && !allowed) { allowed = true; writeRecord(sock, w.allow(["notes"])); }
        };
        sock.on("close", () => srv.close());
      });
      srv.listen(0, () => ready((srv.address() as { port: number }).port));
    });
    await host.pair({ address: `127.0.0.1:${port}`, onCode: () => true });
  }
  notes.start();
  let closed = false;
  const close = async (): Promise<void> => { if (closed) return; closed = true; notes.stop(); await notes.idle(); await host.close(); };
  opened.push(close);
  return { host, notes, wkey, dataDir, lines, close };
}

/** A session from the device (naming "durable"), and what it gets from the host. */
export async function device(port: number, wkey: Uint8Array, hostPub: Uint8Array) {
  const sock = createConnection({ port, host: "127.0.0.1" });
  await new Promise((r) => sock.once("connect", r));
  const rd = new RecordReader(sock);
  const ws = new DeviceSession(wkey, hostPub);
  for (const r of ws.start()) writeRecord(sock, r);
  ws.finish(await rd.next(3000));
  const send = (f: Frame): void => writeRecord(sock, ws.ch.seal(encodeFrame(f)));
  send({ type: T.HELLO, flags: 0, app: 0, id: 0, ref: 0, payload: utf8(JSON.stringify({ link: [1, 0], device: "figOS-DUR", apps: [{ id: "notes", i: 1, v: 1 }], features: ["durable"] })) });
  const hello = JSON.parse(dec.decode(decodeFrame(ws.ch.open(await rd.next(3000))).payload));
  const got: Frame[] = [];
  let closed = false;
  rd.onRecord = (r) => { got.push(decodeFrame(ws.ch.open(r))); };
  rd.drain();
  sock.on("close", () => { closed = true; });
  opened.push(() => { sock.destroy(); });
  let reqId = 1;
  const d = {
    hello, got, isClosed: () => closed, close: () => sock.destroy(),
    acks: () => got.filter((f) => f.type === T.ACK).map((f) => ({ id: f.id, ref: f.ref, stream: decodeAck(f.payload) })),
    /** Live status messages, parsed, oldest first. */
    statuses: () => got.filter((f) => f.type === T.MSG && !(f.flags & FLAG_DURABLE)).map((f) => decodeMsg(f.payload))
      .filter((m) => m.path === "status").map((m) => JSON.parse(dec.decode(m.body))),
    /** Durable messages from the host: [path, body JSON]. */
    queued: () => got.filter((f) => f.type === T.MSG && f.flags & FLAG_DURABLE).map((f) => decodeDurable(f.payload, false))
      .map((m) => ({ path: m.path, body: JSON.parse(dec.decode(m.body)), kind: m.kind, left: m.left })),
    add: (stream: number, seq: number, body: object | string, path = "note/add") =>
      send({ type: T.MSG, flags: FLAG_DURABLE, app: 1, id: seq, ref: 0, payload: encodeDurable({ stream, kind: KIND.QUEUE, expires: 0, left: NEVER, path,
        body: utf8(typeof body === "string" ? body : JSON.stringify(body)) }) }),
    /** A file in chunks of 3,000 bytes, its meta in the first. */
    file: (stream: number, seq: number, data: Uint8Array, meta: object, path = "note/voice") => {
      const m = utf8(JSON.stringify(meta));
      for (let off = 0; off < data.length; off += 3000) {
        send({ type: T.MSG, flags: FLAG_DURABLE | FLAG_FILE, app: 1, id: seq, ref: 0, payload: encodeDurable({ stream, kind: KIND.QUEUE, expires: 0, left: NEVER,
          path, body: data.subarray(off, off + 3000), file: { total: data.length, offset: off, meta: off === 0 ? m : new Uint8Array(0) } }) });
      }
    },
    /** A live message (NOW). */
    msg: (path: string, body: Uint8Array, n: number) => send({ type: T.MSG, flags: 0, app: 1, id: n, ref: 0, payload: encodeMsg(1, path, body) }),
    request: async (path: string, body: object = {}, timeoutMs = 2000): Promise<{ status: number; body: any }> => {
      const id = reqId++;
      send({ type: T.REQ, flags: 0, app: 1, id, ref: 0, payload: encodeReq(timeoutMs, BigInt(id), path, utf8(JSON.stringify(body))) });
      await until(() => got.some((f) => f.type === T.RSP && f.id === id), timeoutMs + 1000, `the reply to ${path}`);
      const f = got.find((x) => x.type === T.RSP && x.id === id)!;
      const t = dec.decode(f.payload);
      let j: unknown = t;
      try { j = JSON.parse(t); } catch { /* text */ }
      return { status: f.ref, body: j };
    },
  };
  return d;
}

/** A WAV as the device sends it: IMA ADPCM (format tag 0x11), 16 kHz mono, block align 256, from any audio file. */
export async function imaWav(input: string, out: string): Promise<void> {
  const { spawnSync } = await import("node:child_process");
  const r = spawnSync("ffmpeg", ["-nostdin", "-loglevel", "error", "-y", "-i", input, "-ac", "1", "-ar", "16000", "-c:a", "adpcm_ima_wav", "-block_size", "256", out]);
  if (r.status !== 0) throw new Error(`ffmpeg: ${r.stderr}`);
}
