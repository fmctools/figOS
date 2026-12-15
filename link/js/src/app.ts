// The host's side of a packaged Mac app (link/README.md, "A Mac app in one command"; tools/mac-app.ts builds it): when
// a host runs inside one (FIGOS_LINK_APP=1), the app's menu-bar item shows what the host says here and sends back what
// the user picks. Nothing to call: Host.start() turns it on. A host may add one switch per device to the menu
// (host.appSwitch: the Controller's "Can control this Mac").
//
//   host → app   lines on stdout: "@figlink {json}" (status, a pairing code to compare, a pairing's end); any other line
//                is the host's log, which the app keeps in ~/Library/Logs/figOS/<App>.log
//   app → host   JSON lines on stdin: pair, the user's answer to the code, forget, a device's switch
import { writeSync } from "node:fs";
import { createInterface } from "node:readline";
import type { DeviceInfo, Host } from "./host.ts";

export interface AppSwitch {
  /** The item under each device in the menu: "Can control this Mac". */
  label: string;
  get(deviceId: string): boolean;
  set(deviceId: string, on: boolean): void | Promise<void>;
}

type Cmd = { cmd: "pair" } | { cmd: "code"; ok: boolean } | { cmd: "forget"; id: string } | { cmd: "switch"; id: string; on: boolean } | { cmd: "status" };

export class AppBridge {
  private host: Host;
  private sw: AppSwitch | null = null;
  private answer: ((ok: boolean) => void) | null = null;
  private pairing = false;
  private last = "";
  private timer: NodeJS.Timeout;

  constructor(host: Host) {
    this.host = host;
    const rl = createInterface({ input: process.stdin });
    rl.on("line", (l) => { let c: Cmd; try { c = JSON.parse(l) as Cmd; } catch { return; } void this.on(c); });
    // the app closing its end means it quit: so does the host (no orphan holding the port)
    rl.on("close", () => { this.host.log("the app closed: stopping"); void this.host.close().finally(() => process.exit(0)); });
    for (const ev of ["connect", "disconnect"]) host.on(ev, () => this.status());
    // a dead child would leave the menu saying "Connected": the app restarts the host when it exits, so exit cleanly
    // (written synchronously: a pipe's writes are asynchronous, and exit would lose the last lines)
    process.on("uncaughtException", (e) => { writeSync(1, `uncaught: ${e.stack ?? e}\n`); process.exit(70); });
    process.on("unhandledRejection", (e) => { writeSync(1, `unhandled: ${(e as Error)?.stack ?? e}\n`); process.exit(70); });
    // SIGTERM from the app: close (DNS-SD's goodbye, sessions told) and go
    process.on("SIGTERM", () => { void this.host.close().finally(() => process.exit(0)); });
    this.timer = setInterval(() => this.status(), 5000);
    this.timer.unref();
    this.status(true);
  }

  setSwitch(s: AppSwitch): void { this.sw = s; this.status(true); }

  private send(o: object): void { process.stdout.write(`@figlink ${JSON.stringify(o)}\n`); }

  status(force = false): void {
    const devices = this.host.devices().map((d: DeviceInfo) => ({ id: d.id, name: d.name, connected: d.connected, on: this.sw ? this.sw.get(d.id) : undefined }));
    const s = { t: "status", name: this.host.name, port: this.host.port, pairing: this.pairing, devices, switch: this.sw?.label ?? null, health: this.host.health() };
    const j = JSON.stringify({ ...s, health: undefined });
    if (!force && j === this.last) return;
    this.last = j;
    this.send(s);
  }

  private async on(c: Cmd): Promise<void> {
    if (c.cmd === "status") this.status(true);
    else if (c.cmd === "code") { this.answer?.(c.ok); this.answer = null; }
    else if (c.cmd === "forget") { await this.host.forgetDevice(c.id); this.status(true); }
    else if (c.cmd === "switch") { await this.sw?.set(c.id, c.on); this.status(true); }
    else if (c.cmd === "pair" && !this.pairing) {
      this.pairing = true; this.status(true);
      try {
        const d = await this.host.pair({
          onCode: (code, w) => new Promise<boolean>((resolve) => { this.answer = resolve; this.send({ t: "code", code, device: w.name, fingerprint: w.fingerprint }); }),
        });
        this.send({ t: "paired", device: d.name, granted: d.granted });
      } catch (e) { this.send({ t: "pairEnded", why: (e as Error).message }); }
      this.answer = null;
      this.pairing = false; this.status(true);
    }
  }
}
