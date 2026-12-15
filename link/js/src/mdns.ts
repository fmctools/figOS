// DNS-SD for Link (link/SPEC.md §6): a host advertises _figlink._tcp; a device in pairing mode advertises
// _figlink-pair._tcp. On macOS through mDNSResponder's dns-sd tool (no multicast socket of our own); elsewhere
// through Avahi's tools when they're installed; otherwise nothing is advertised and the device's cached or typed
// address is used.
import { spawn, spawnSync, type ChildProcess } from "node:child_process";

export interface Found { instance: string; host: string; port: number; address: string; txt: Record<string, string> }

const has = (cmd: string): boolean => spawnSync("/usr/bin/which", [cmd], { stdio: "ignore" }).status === 0;

export function advertise(instance: string, type: string, port: number, txt: Record<string, string>): { stop(): void } | null {
  const kv = Object.entries(txt).map(([k, v]) => `${k}=${v}`);
  const argv = process.platform === "darwin" ? ["/usr/bin/dns-sd", "-R", instance, type, "local", String(port), ...kv]
    : has("avahi-publish") ? ["avahi-publish", "-s", instance, type, String(port), ...kv] : null;
  if (!argv) return null;
  // through a shell that ends it when our stdin closes: the registration goes with this process, however it ends
  // (a dns-sd left behind would keep advertising a port nobody listens on)
  const p: ChildProcess | null = spawn("/bin/sh", ["-c", '"$@" & c=$!; read _; kill $c', "sh", ...argv], { stdio: ["pipe", "ignore", "ignore"] });
  p.on("error", () => {});
  let stopped = false;
  return { stop: () => { if (!stopped) { stopped = true; p.stdin?.end(); } } };
}

function run(cmd: string, args: string[], ms: number, until?: (out: string) => boolean): Promise<string> {
  return new Promise((resolve) => {
    let out = "";
    // dns-sd buffers its output into a pipe until it exits: give it a terminal (script), so lines come as they happen
    const p = process.platform === "darwin" ? spawn("/usr/bin/script", ["-q", "/dev/null", cmd, ...args], { stdio: ["ignore", "pipe", "ignore"] })
      : spawn(cmd, args, { stdio: ["ignore", "pipe", "ignore"] });
    const done = (): void => { clearTimeout(t); p.kill(); resolve(out); };
    const t = setTimeout(done, ms);
    p.stdout.on("data", (d) => { out += d; if (until?.(out)) done(); });
    p.on("error", done);
    p.on("close", () => { clearTimeout(t); resolve(out); });
  });
}

/** Instances of type on the LAN, resolved (macOS only for now). */
export async function browse(type: string, ms = 2500): Promise<Found[]> {
  if (process.platform !== "darwin") return [];
  const b = await run("/usr/bin/dns-sd", ["-B", type, "local"], ms);
  const names = new Set<string>();
  for (const line of b.replace(/\r/g, "").split("\n")) {
    const m = line.match(/\s+Add\s+\d+\s+\d+\s+\S+\s+\S+\s+(.+)$/);
    if (m) names.add(m[1].trim());
  }
  const found: Found[] = [];
  for (const instance of names) {
    const l = (await run("/usr/bin/dns-sd", ["-L", instance, type, "local"], 2000, (o) => /can be reached at .*\n.*\S/.test(o.replace(/\r/g, "")))).replace(/\r/g, "");
    const m = l.match(/can be reached at (\S+?)\.?:(\d+)/);
    if (!m) continue;
    const after = l.slice(l.indexOf(m[0]) + m[0].length).split("\n")[1] ?? "";
    const txt: Record<string, string> = {};
    for (const kv of after.trim().split(/\s+/)) { const i = kv.indexOf("="); if (i > 0) txt[kv.slice(0, i)] = kv.slice(i + 1); }
    const host = m[1];
    const g = await run("/usr/bin/dns-sd", ["-G", "v4", host], 2000, (o) => /\d+\.\d+\.\d+\.\d+/.test(o.split("\n").slice(1).join("\n")));
    const a = g.split("\n").slice(1).join("\n").match(/(\d+\.\d+\.\d+\.\d+)/);
    found.push({ instance, host, port: Number(m[2]), address: a ? a[1] : host, txt });
  }
  return found;
}
