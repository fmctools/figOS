// The client for figOS Home, the HomeKit bridge app (bridge/, README.md "The bridge's API"): HTTP on
// 127.0.0.1:47231 with a bearer token. The token is ours: made once in ~/.figos/home/token (0600) and handed to the
// bridge with POST /claim, which keeps only its hash. It is never logged.
import { request as httpRequest, type IncomingMessage } from "node:http";
import { randomBytes } from "node:crypto";
import { chmodSync, existsSync, mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { homedir } from "node:os";
import { join } from "node:path";
import { spawn } from "node:child_process";

export const BRIDGE_PORT = Number(process.env.FIGOS_HOME_BRIDGE_PORT || 47231);
export const BRIDGE_ID = "dev.figos.home";
const dir = process.env.FIGOS_HOME_DIR || join(homedir(), ".figos", "home");
const tokenPath = join(dir, "token");

/** Why the bridge can't answer, in words the device shows. */
export class BridgeError extends Error {
  status: number;
  constructor(status: number, message: string) { super(message); this.status = status; }
}

function token(): string {
  mkdirSync(dir, { recursive: true, mode: 0o700 });
  chmodSync(dir, 0o700);
  if (!existsSync(tokenPath)) writeFileSync(tokenPath, randomBytes(32).toString("base64url") + "\n", { mode: 0o600, flag: "wx" });
  chmodSync(tokenPath, 0o600);
  return readFileSync(tokenPath, "utf8").trim();
}

// ----- characteristics as the bridge sends them -----

export interface Char { id: string; key: string; value: unknown; writable: boolean; format?: string; min?: number; max?: number; step?: number; units?: string }
export interface Service { id: string; name: string; kind: string; primary: boolean; secure: boolean; characteristics: Char[] }
export interface Accessory { id: string; name: string; room: string; reachable: boolean; category: string; services: Service[] }
export interface Room { id: string; name: string; accessories: number; default?: boolean }
export interface Scene { id: string; name: string; type: string; secure: boolean; actions: number }
export interface HomeInfo { id: string; name: string; primary: boolean }
export type BridgeEvent =
  | { t: "value"; a: string; s: string; c: string; k: string; v: unknown }
  | { t: "reach"; a: string; r: boolean }
  | { t: "structure" };

export class Bridge {
  private tok = token();
  private claimed = false;
  private lastLaunch = 0;

  /** One call; claims the bridge first when it has no token yet. */
  async call<T>(method: "GET" | "POST", path: string, body?: object, timeoutMs = 4000): Promise<T> {
    if (!this.claimed) await this.claim(timeoutMs);
    try { return await this.raw<T>(method, path, body, timeoutMs, true); }
    catch (e) {
      if (e instanceof BridgeError && e.status === 401) { this.claimed = false; await this.claim(timeoutMs); return await this.raw<T>(method, path, body, timeoutMs, true); }
      throw e;
    }
  }

  private async claim(timeoutMs: number): Promise<void> {
    try { await this.raw("POST", "/claim", { token: this.tok }, timeoutMs, false); this.claimed = true; }
    catch (e) {
      if (e instanceof BridgeError && e.status === 409)
        throw new BridgeError(409, "figOS Home is paired with another Home host. Remove figOS Home and build it again (bridge/build.sh) to reset it.");
      throw e;
    }
  }

  private raw<T>(method: string, path: string, body: object | undefined, timeoutMs: number, auth: boolean): Promise<T> {
    const data = body ? Buffer.from(JSON.stringify(body)) : undefined;
    return new Promise((res, rej) => {
      const req = httpRequest({ host: "127.0.0.1", port: BRIDGE_PORT, method, path, timeout: timeoutMs,
        headers: { ...(auth ? { Authorization: `Bearer ${this.tok}` } : {}), ...(data ? { "Content-Type": "application/json", "Content-Length": data.length } : {}) } },
        (r) => {
          const chunks: Buffer[] = [];
          r.on("data", (c: Buffer) => chunks.push(c));
          r.on("end", () => {
            let j: any = {};
            try { j = JSON.parse(Buffer.concat(chunks).toString("utf8") || "{}"); } catch { /* not JSON */ }
            if ((r.statusCode ?? 500) >= 300) rej(new BridgeError(r.statusCode ?? 500, j.error ?? `HTTP ${r.statusCode}`));
            else res(j as T);
          });
        });
      req.on("timeout", () => req.destroy(new BridgeError(504, "figOS Home didn't answer in time.")));
      req.on("error", (e: NodeJS.ErrnoException) => {
        if (e instanceof BridgeError) return rej(e);
        if (e.code === "ECONNREFUSED") { this.launch(); return rej(new BridgeError(503, "Open figOS Home on your Mac.")); }
        rej(new BridgeError(502, e.message));
      });
      req.end(data);
    });
  }

  /** figOS Home isn't running: open it in the background (at most once a minute). */
  launch(): void {
    if (process.env.FIGOS_HOME_NO_LAUNCH || Date.now() - this.lastLaunch < 60_000) return;
    this.lastLaunch = Date.now();
    spawn("/usr/bin/open", ["-g", "-b", BRIDGE_ID], { stdio: "ignore" }).on("error", () => {});
  }

  status() { return this.call<{ ready: boolean; authorization: string; homes: number; accessories: number; status: string }>("GET", "/status"); }
  homes() { return this.call<{ homes: HomeInfo[] }>("GET", "/homes").then((r) => r.homes); }
  rooms(home?: string) { return this.call<{ home: string; rooms: Room[] }>("GET", `/rooms${q({ home })}`); }
  accessories(o: { home?: string; room?: string; read?: boolean } = {}, timeoutMs = 4000) {
    return this.call<{ home: string; accessories: Accessory[] }>("GET", `/accessories${q({ home: o.home, room: o.room, read: o.read ? "1" : undefined })}`, undefined, timeoutMs);
  }
  scenes(home?: string) { return this.call<{ home: string; scenes: Scene[] }>("GET", `/scenes${q({ home })}`); }
  runScene(id: string, confirmed: boolean, timeoutMs = 8000) { return this.call<{ id: string }>("POST", "/scenes/run", { id, confirmed }, timeoutMs); }
  read(id: string) { return this.call<{ id: string; key: string; value: unknown }>("GET", `/characteristic${q({ id })}`); }
  write(id: string, value: number | boolean, confirmed: boolean, timeoutMs = 4000) {
    return this.call<{ id: string; key: string; value: unknown }>("POST", "/characteristic", { id, value, confirmed }, timeoutMs);
  }

  /** The change events, for as long as this runs: reconnects (1 s, then up to 30 s apart). */
  events(on: (e: BridgeEvent) => void, onState?: (up: boolean) => void): () => void {
    let stop = false, wait = 1000, cur: IncomingMessage | undefined;
    const go = async (): Promise<void> => {
      while (!stop) {
        try {
          if (!this.claimed) await this.claim(4000);
          await new Promise<void>((done) => {
            const req = httpRequest({ host: "127.0.0.1", port: BRIDGE_PORT, path: "/events", headers: { Authorization: `Bearer ${this.tok}`, Accept: "text/event-stream" } }, (r) => {
              if (r.statusCode !== 200) { if (r.statusCode === 401) this.claimed = false; r.resume(); done(); return; }
              cur = r; wait = 1000; onState?.(true);
              let buf = "";
              r.setEncoding("utf8");
              r.on("data", (d: string) => {
                buf += d;
                let i;
                while ((i = buf.indexOf("\n\n")) >= 0) {
                  const block = buf.slice(0, i); buf = buf.slice(i + 2);
                  for (const line of block.split("\n")) if (line.startsWith("data: ")) { try { on(JSON.parse(line.slice(6))); } catch { /* skip */ } }
                }
              });
              r.on("end", done); r.on("error", () => done());
            });
            req.on("error", (e: NodeJS.ErrnoException) => { if (e.code === "ECONNREFUSED") this.launch(); done(); });
            req.end();
          });
        } catch { /* claim failed: try again */ }
        cur = undefined;
        if (stop) return;
        onState?.(false);
        await new Promise((r) => setTimeout(r, wait));
        wait = Math.min(30_000, wait * 2);
      }
    };
    void go();
    return () => { stop = true; cur?.destroy(); };
  }
}

function q(o: Record<string, string | undefined>): string {
  const p = Object.entries(o).filter(([, v]) => v !== undefined && v !== "").map(([k, v]) => `${k}=${encodeURIComponent(v!)}`);
  return p.length ? `?${p.join("&")}` : "";
}
