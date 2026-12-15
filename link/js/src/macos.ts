// macOS helpers for hosts that need a permission (link/README.md, "Packaging a host on macOS"): which app macOS asks
// in the name of, and System Settings opened at the exact pane, so the device can say "switch on Terminal" and offer
// "Open on Mac". Opening System Settings needs no permission itself.
import { spawn, spawnSync } from "node:child_process";

export type MacPane = "accessibility" | "automation" | "localNetwork" | "screenRecording";

const PANES: Record<MacPane, string> = {
  accessibility: "Privacy_Accessibility",
  automation: "Privacy_Automation",
  localNetwork: "Privacy_LocalNetwork",
  screenRecording: "Privacy_ScreenCapture",
};

/** Opens System Settings › Privacy & Security at that pane, on this Mac. */
export function openMacSettings(pane: MacPane): Promise<void> {
  if (process.platform !== "darwin") return Promise.reject(new Error("System Settings is macOS only"));
  const url = `x-apple.systempreferences:com.apple.preference.security?${PANES[pane]}`;
  return new Promise((resolve, reject) => {
    const p = spawn("/usr/bin/open", [url], { stdio: "ignore" });
    p.on("error", reject);
    p.on("close", (code) => (code === 0 ? resolve() : reject(new Error(`open exited ${code}`))));
  });
}

/**
 * The app macOS asks permissions in the name of: the first app bundle among this process's ancestors ("Terminal",
 * "iTerm", "Visual Studio Code"), or "node" when there's none (a LaunchAgent).
 */
export function responsibleApp(): string {
  if (process.platform !== "darwin") return "";
  let pid = process.pid;
  for (let i = 0; i < 16 && pid > 1; i++) {
    const r = spawnSync("/bin/ps", ["-o", "ppid=,comm=", "-p", String(pid)], { encoding: "utf8" });
    const m = r.stdout.trim().match(/^(\d+)\s+(.*)$/);
    if (!m) break;
    const app = m[2].match(/\/([^/]+)\.app\/Contents\/MacOS\//);
    if (app) return app[1];
    pid = Number(m[1]);
  }
  return "node";
}
