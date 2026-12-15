// Shared by the loopback tests: a host, a device in pairing mode, a device's session (test/device.ts plays the device).
import assert from "node:assert/strict";
import { mkdtempSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createConnection, createServer, type Socket } from "node:net";
import { utf8 } from "../src/crypto.ts";
import { Host, LinkError } from "../src/host.ts";
import { E, T, decodeFrame, encodeFrame } from "../src/proto.ts";
import { RecordReader, writeRecord } from "../src/records.ts";
import { DevicePairing, DeviceSession } from "./device.ts";

export async function newHost(name = "Test host", dataDir = mkdtempSync(join(tmpdir(), "figlink-")), port?: number): Promise<Host> {
  const h = await Host.open({ appId: "test.host", name, keyStore: "file", dataDir, advertise: false, ...(port !== undefined ? { port } : {}) });
  h.serve("hello", { caps: ["hello.ping"], onRequest: (r) => { if (r.path !== "ping") throw new LinkError(E.UNKNOWN_PATH); return { pong: r.json<{ n: number }>().n }; },
    onMessage: (m) => h.emit("got", m) });
  await h.start();
  return h;
}

/** A device in pairing mode on a local port; the user "allows" with these apps once the code is shown. */
export function pairingDevice(key: Uint8Array, granted: string[], allow = true): Promise<{ port: number; done: Promise<{ code: string; hostPub: Uint8Array; req: unknown }> }> {
  return new Promise((ready) => {
    let resolveDone!: (v: { code: string; hostPub: Uint8Array; req: unknown }) => void, rejectDone!: (e: Error) => void;
    const done = new Promise<{ code: string; hostPub: Uint8Array; req: unknown }>((a, b) => { resolveDone = a; rejectDone = b; });
    const srv = createServer((sock: Socket) => {
      const w = new DevicePairing(key, { name: "figOS-TEST" });
      const rd = new RecordReader(sock);
      let first = true;
      rd.onRecord = (r) => {
        try {
          if (first) { first = false; assert.equal(Buffer.from(r).toString("latin1"), "figlink-pair\x01"); return; }
          for (const out of w.input(r)) writeRecord(sock, out);
          if (w.code && !(w as unknown as { allowed?: boolean }).allowed) {
            (w as unknown as { allowed?: boolean }).allowed = true;
            if (allow) writeRecord(sock, w.allow(granted)); else writeRecord(sock, w.send(15, Uint8Array.of(1)));
          }
          if (w.hostPub && w.code && sock.writable) resolveDone({ code: w.code, hostPub: w.hostPub, req: w.request });
        } catch (e) { rejectDone(e as Error); sock.destroy(); }
      };
      sock.on("close", () => srv.close());
    });
    srv.listen(0, () => ready({ port: (srv.address() as { port: number }).port, done }));
  });
}

export const sessionDurable = (port: number, key: Uint8Array, hostPub: Uint8Array, apps: { id: string; i: number }[]) => session(port, key, hostPub, apps, ["durable"]);
export async function session(port: number, key: Uint8Array, hostPub: Uint8Array, apps: { id: string; i: number }[], features: string[] = []) {
  const sock = createConnection({ port, host: "127.0.0.1" });
  await new Promise((r) => sock.once("connect", r));
  const rd = new RecordReader(sock);
  const ws = new DeviceSession(key, hostPub);
  for (const r of ws.start()) writeRecord(sock, r);
  const v = ws.finish(await rd.next(3000));
  assert.deepEqual([...v], [1, 0]);
  const send = (type: number, app: number, id: number, payload: Uint8Array, ref = 0): void => writeRecord(sock, ws.ch.seal(encodeFrame({ type, flags: 0, app, id, ref, payload })));
  send(T.HELLO, 0, 0, utf8(JSON.stringify({ link: [1, 0], device: "figOS-TEST", apps, features })));
  const hello = decodeFrame(ws.ch.open(await rd.next(3000)));
  assert.equal(hello.type, T.HELLO);
  const next = async () => decodeFrame(ws.ch.open(await rd.next(3000)));
  return { sock, rd, ws, send, next, hello: JSON.parse(new TextDecoder().decode(hello.payload)) };
}

