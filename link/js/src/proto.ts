// figOS Link's wire format (link/SPEC.md): records, preambles, frames, MSG/REQ payloads, the pairing values.
import { concat, hash, mac, utf8 } from "./crypto.ts";
import { CipherState } from "./noise.ts";

export const VERSION: [number, number] = [1, 0];
export const PAYLOAD_MAX = 4096;
export const FRAME_HDR = 12;
export const RECORD_MAX = FRAME_HDR + PAYLOAD_MAX + 16;
export const PATH_MAX = 47;
export const REKEY_EVERY = 10000n;

export const T = { HELLO: 0, MSG: 1, ACK: 2, REQ: 3, RSP: 4, ITEMS: 5, CURSOR: 6, CHAN_OPEN: 7, CHAN_ACCEPT: 8,
  CHAN_DATA: 9, CHAN_CREDIT: 10, CHAN_CLOSE: 11, ERR: 12, PING: 13 } as const;
export const FLAG_PONG = 0x01;
/** MSG flags (§5.8): a durable message, a file chunk. */
export const FLAG_DURABLE = 0x02;
export const FLAG_FILE = 0x04;
export const KIND = { QUEUE: 1, LATEST: 2 } as const;
export const NEVER = 0xffffffff;               // `left` of a message that never expires
export const FILE_MAX = 1024 * 1024;           // a file's length, at most (§5.8)
export const META_MAX = 512;

/** Error codes: RSP's status and ERR's code (§5.6). */
export const E = { OK: 0, DENIED: 1, OFFLINE: 2, NO_HOST: 3, TIMEOUT: 4, FULL: 5, TOO_BIG: 6, BUSY: 7, EXPIRED: 8,
  REMOTE: 9, UNKNOWN_APP: 10, UNKNOWN_PATH: 11, BAD_FRAME: 12, VERSION: 13 } as const;
export const E_NAMES: Record<number, string> = Object.fromEntries(Object.entries(E).map(([k, v]) => [v, k]));

/** Pairing message kinds (§4.4) and abort reasons. */
export const PK = { REQ: 1, COMMIT: 2, NONCE: 3, REVEAL: 4, CONFIRM: 5, DONE: 6, STORED: 7, ABORT: 15 } as const;
export const AB = { DECLINED: 1, TIMEOUT: 2, COMMIT: 3, BAD: 4, BUSY: 5, MAC: 6 } as const;

export class LinkError extends Error {
  code: number;
  constructor(code: number, message?: string) { super(message ?? E_NAMES[code] ?? `error ${code}`); this.code = code; }
}

export interface Frame { type: number; flags: number; app: number; id: number; ref: number; payload: Uint8Array }

export function encodeFrame(f: Frame): Uint8Array {
  if (f.payload.length > PAYLOAD_MAX) throw new LinkError(E.TOO_BIG);
  const b = new Uint8Array(FRAME_HDR + f.payload.length);
  const v = new DataView(b.buffer);
  b[0] = (1 << 4) | f.type; b[1] = f.flags; b[2] = f.app; b[3] = 0;
  v.setUint32(4, f.id >>> 0); v.setUint16(8, f.ref); v.setUint16(10, f.payload.length);
  b.set(f.payload, FRAME_HDR);
  return b;
}

/** Throws on a malformed frame (fatal: close the session). */
export function decodeFrame(b: Uint8Array): Frame {
  if (b.length < FRAME_HDR || b.length > FRAME_HDR + PAYLOAD_MAX) throw new LinkError(E.BAD_FRAME, "frame length");
  if (b[0] >> 4 !== 1) throw new LinkError(E.BAD_FRAME, "frame version");
  const v = new DataView(b.buffer, b.byteOffset, b.byteLength);
  const len = v.getUint16(10);
  if (len !== b.length - FRAME_HDR) throw new LinkError(E.BAD_FRAME, "frame length field");
  return { type: b[0] & 15, flags: b[1], app: b[2], id: v.getUint32(4), ref: v.getUint16(8), payload: b.subarray(FRAME_HDR) };
}

/** 1…47 bytes of a-z 0-9 . _ - in segments separated by single '/', none empty, none "." or "..". */
export function pathOk(p: string): boolean {
  return p.length >= 1 && p.length <= PATH_MAX && /^[a-z0-9._\/\-]+$/.test(p) && p.split("/").every((s) => s !== "" && s !== "." && s !== "..");
}

function pathBody(head: Uint8Array, path: string, body: Uint8Array): Uint8Array {
  if (!pathOk(path)) throw new LinkError(E.BAD_FRAME, `bad path ${JSON.stringify(path)}`);
  const p = utf8(path);
  const out = concat(head, Uint8Array.of(p.length), p, body);
  if (out.length > PAYLOAD_MAX) throw new LinkError(E.TOO_BIG);
  return out;
}
function parsePathBody(b: Uint8Array, at: number): { path: string; body: Uint8Array } {
  if (b.length < at + 1) throw new LinkError(E.BAD_FRAME, "short payload");
  const pl = b[at];
  if (pl < 1 || pl > PATH_MAX || b.length < at + 1 + pl) throw new LinkError(E.BAD_FRAME, "bad path length");
  const path = new TextDecoder().decode(b.subarray(at + 1, at + 1 + pl));
  if (!pathOk(path)) throw new LinkError(E.BAD_FRAME, "bad path");
  return { path, body: b.subarray(at + 1 + pl) };
}
const u32 = (n: number): Uint8Array => { const b = new Uint8Array(4); new DataView(b.buffer).setUint32(0, n >>> 0); return b; };
const getU32 = (b: Uint8Array): number => new DataView(b.buffer, b.byteOffset, 4).getUint32(0);

export const encodeMsg = (idHi: number, path: string, body: Uint8Array): Uint8Array => pathBody(u32(idHi), path, body);
export function decodeMsg(b: Uint8Array): { idHi: number; path: string; body: Uint8Array } {
  if (b.length < 4) throw new LinkError(E.BAD_FRAME, "short MSG");
  return { idHi: getU32(b), ...parsePathBody(b, 4) };
}
const u64 = (n: bigint): Uint8Array => { const b = new Uint8Array(8); new DataView(b.buffer).setBigUint64(0, BigInt.asUintN(64, n)); return b; };
/** A request: its timeout, the sender's operation id (the same when the sender repeats the operation), path, body. */
export const encodeReq = (timeoutMs: number, op: bigint, path: string, body: Uint8Array): Uint8Array => pathBody(concat(u32(timeoutMs), u64(op)), path, body);
export function decodeReq(b: Uint8Array): { timeoutMs: number; op: bigint; path: string; body: Uint8Array } {
  if (b.length < 12) throw new LinkError(E.BAD_FRAME, "short REQ");
  return { timeoutMs: getU32(b), op: new DataView(b.buffer, b.byteOffset, 12).getBigUint64(4), ...parsePathBody(b, 12) };
}

// ----- durable messages and files (§5.8) -----
export interface Durable {
  stream: number; kind: number; expires: number; left: number; path: string; body: Uint8Array;
  file?: { total: number; offset: number; meta: Uint8Array };
}
const u16 = (n: number): Uint8Array => Uint8Array.of(n >> 8, n & 255);
/** A durable MSG's payload (a file chunk when d.file is set). */
export function encodeDurable(d: Durable): Uint8Array {
  if (!pathOk(d.path)) throw new LinkError(E.BAD_FRAME, `bad path ${JSON.stringify(d.path)}`);
  const p = utf8(d.path);
  const head = concat(u32(d.stream), Uint8Array.of(d.kind), u32(d.expires), u32(d.left), Uint8Array.of(p.length), p);
  const out = d.file
    ? concat(head, u32(d.file.total), u32(d.file.offset), u16(d.file.meta.length), d.file.meta, d.body)
    : concat(head, d.body);
  if (out.length > PAYLOAD_MAX) throw new LinkError(E.TOO_BIG);
  return out;
}
/** Parses a durable MSG's payload; throws BAD_FRAME when malformed. */
export function decodeDurable(b: Uint8Array, file: boolean): Durable {
  if (b.length < 14) throw new LinkError(E.BAD_FRAME, "short durable MSG");
  const v = new DataView(b.buffer, b.byteOffset, b.byteLength);
  const stream = v.getUint32(0), kind = b[4], expires = v.getUint32(5), left = v.getUint32(9);
  if (!stream || (kind !== KIND.QUEUE && kind !== KIND.LATEST) || (left === NEVER && kind !== KIND.QUEUE)) throw new LinkError(E.BAD_FRAME, "durable header");
  const { path, body } = parsePathBody(b, 13);
  if (!file) return { stream, kind, expires, left, path, body };
  if (body.length < 10) throw new LinkError(E.BAD_FRAME, "short file chunk");
  const fv = new DataView(body.buffer, body.byteOffset, body.byteLength);
  const total = fv.getUint32(0), offset = fv.getUint32(4), ml = fv.getUint16(8);
  if (!total || total > FILE_MAX || ml > META_MAX || (ml && offset) || body.length < 10 + ml + 1 || offset + body.length - 10 - ml > total)
    throw new LinkError(E.BAD_FRAME, "file chunk");
  return { stream, kind, expires, left, path, body: body.subarray(10 + ml), file: { total, offset, meta: body.subarray(10, 10 + ml) } };
}
export const encodeAck = (stream: number): Uint8Array => u32(stream);
export function decodeAck(b: Uint8Array): number {
  if (b.length < 4) throw new LinkError(E.BAD_FRAME, "short ACK");
  return getU32(b);
}

/** The first 8 bytes of SHA-256(public key), as 16 upper-case hex digits. */
export function fingerprint(pub: Uint8Array): string { return Buffer.from(hash(pub).subarray(0, 8)).toString("hex").toUpperCase(); }
export function prettyFingerprint(fp: string): string { return fp.match(/.{4}/g)!.join(" "); }

// ----- preambles (the prologues) -----
export const PAIR_PREAMBLE = concat(utf8("figlink-pair"), Uint8Array.of(1));
export function sessionPreamble(kind = 1, versions: [number, number][] = [VERSION]): Uint8Array {
  return concat(utf8("figlink"), Uint8Array.of(kind, versions.length), ...versions.map(([a, b]) => Uint8Array.of(a, b)));
}
/** Parses a session preamble; null when it isn't one. */
export function parseSessionPreamble(b: Uint8Array): { kind: number; versions: [number, number][] } | null {
  if (b.length < 9 || new TextDecoder().decode(b.subarray(0, 7)) !== "figlink") return null;
  const n = b[8];
  if (n < 1 || b.length !== 9 + 2 * n) return null;
  const versions: [number, number][] = [];
  for (let i = 0; i < n; i++) versions.push([b[9 + 2 * i], b[10 + 2 * i]]);
  return { kind: b[7], versions };
}

// ----- pairing values (§4.5) -----
export const commitOf = (h: Uint8Array, nw: Uint8Array): Uint8Array => hash(utf8("figlink-commit"), h, nw);
export function codeOf(h: Uint8Array, nm: Uint8Array, nw: Uint8Array): string {
  const v = hash(utf8("figlink-sas"), h, nm, nw);
  const x = new DataView(v.buffer, v.byteOffset, 4).getUint32(0);
  return String(x % 1000000).padStart(6, "0");
}
export const macOf = (kc: Uint8Array, role: "W" | "H", h: Uint8Array, code: string): Uint8Array =>
  mac(kc, utf8("figlink-confirm"), utf8(role), h, utf8(code));
export const prettyCode = (c: string): string => `${c.slice(0, 3)} ${c.slice(3)}`;

/** A transport cipher pair with §5.4's rekeying. */
export class Channel {
  tx: CipherState; rx: CipherState;
  constructor(tx: CipherState, rx: CipherState) { this.tx = tx; this.rx = rx; }
  seal(pt: Uint8Array): Uint8Array { if (this.tx.n && this.tx.n % REKEY_EVERY === 0n) this.tx.rekey(); return this.tx.encrypt(pt); }
  open(ct: Uint8Array): Uint8Array { if (this.rx.n && this.rx.n % REKEY_EVERY === 0n) this.rx.rekey(); return this.rx.decrypt(ct); }
  wipe(): void { this.tx.wipe(); this.rx.wipe(); }
}
