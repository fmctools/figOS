// Packages a figOS Link host as a Mac app, in one command (link/README.md, "A Mac app in one command"):
//
//   node link/js/mac/make-app.ts link/examples/notes [--out ~/Applications] [--open] [--arch universal|arm64]
//
// The launcher is universal (Apple silicon and Intel) unless --arch arm64 asks otherwise, and macOS 13 or newer. The
// host itself runs on the Mac's own Node.js (what link/js/package.json's engines ask for, checked here): the app holds
// no copy of it (link/README.md, "What the Mac apps run on").
//
// The host's folder has an app.json:
//   { "name": "Notes Host",                  the app's name (what the device says to open when the host isn't running)
//     "id": "dev.figos.example.notes",       its bundle id: the same as the host's appId, so its key and pairings carry over
//     "entry": "notes.ts",                   the host's script, in that folder
//     "settings": "automation",              optional: the System Settings pane it needs (automation, accessibility, localNetwork)
//     "why": "…",                            optional: what macOS shows when it asks for Automation (NSAppleEventsUsageDescription)
//     "symbol": "note.text",                 optional: the SF Symbol for the menu bar and the icon
//     "version": "0.1.0" }                   optional: the app's version, shown by macOS
//
// It builds <out>/<name>.app: the launcher (HostApp.swift, compiled with the Command Line Tools' swiftc), the host's
// folder and @figos/link copied into Resources/host (so the app keeps working while the repository changes), node found
// on this Mac (Homebrew's, or the one running this), an icon, an Info.plist that keeps App Nap off and names the local
// network services, and a signature: the Apple Development certificate in the keychain when there is one (macOS then
// keeps the permissions across rebuilds), else ad hoc (a rebuild has to be allowed again).
import { spawnSync } from "node:child_process";
import { cpSync, existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, renameSync, rmSync, statSync, writeFileSync } from "node:fs";
import { homedir, tmpdir } from "node:os";
import { basename, dirname, join, relative, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));   // (a path with spaces: "Controller Host.app")
const jsRoot = resolve(here, "..");                 // link/js
const linkRoot = resolve(jsRoot, "..");             // link

const args = process.argv.slice(2);
const flag = (n: string): boolean => { const i = args.indexOf(n); if (i < 0) return false; args.splice(i, 1); return true; };
const opt = (n: string): string | undefined => { const i = args.indexOf(n); return i >= 0 ? args.splice(i, 2)[1] : undefined; };
const open = flag("--open");
const arch = opt("--arch") ?? "universal";
if (arch !== "universal" && arch !== "arm64") { console.error("--arch: universal or arm64"); process.exit(2); }
const out = resolve((opt("--out") ?? join(homedir(), "Applications")).replace(/^~(?=\/|$)/, homedir()));
const dir = args[0] ? resolve(args[0]) : "";
if (!dir || !existsSync(join(dir, "app.json"))) { console.error("usage: node link/js/mac/make-app.ts HOST_FOLDER (with an app.json) [--out DIR] [--open]"); process.exit(2); }
if (process.platform !== "darwin") { console.error("a Mac app is built on a Mac"); process.exit(2); }

interface Manifest { name: string; id: string; entry: string; settings?: string; why?: string; symbol?: string; args?: string[]; version?: string }
const m = JSON.parse(readFileSync(join(dir, "app.json"), "utf8")) as Manifest;
if (!/^[A-Za-z0-9][A-Za-z0-9 ._-]{0,40}$/.test(m.name)) throw new Error("app.json name: letters, digits, spaces . _ -");
if (!/^[A-Za-z0-9.-]{1,96}$/.test(m.id)) throw new Error("app.json id: a bundle id (letters, digits, . -)");
if (!existsSync(join(dir, m.entry))) throw new Error(`app.json entry: ${m.entry} isn't in ${dir}`);
const PANES: Record<string, string> = { automation: "Automation", accessibility: "Accessibility", localNetwork: "Local Network" };
if (m.settings && !PANES[m.settings]) throw new Error(`app.json settings: one of ${Object.keys(PANES).join(", ")}`);

const run = (cmd: string, a: string[], o: { quiet?: boolean } = {}): string => {
  const r = spawnSync(cmd, a, { encoding: "utf8" });
  if (r.status !== 0 && !o.quiet) throw new Error(`${cmd} ${a.join(" ")}: ${(r.stderr || r.stdout).trim()}`);
  return r.status === 0 ? r.stdout : "";
};

// node: the stable paths first (Homebrew's link survives an upgrade; a Cellar path doesn't), then the one running this
const engines = (JSON.parse(readFileSync(join(jsRoot, "package.json"), "utf8")) as { engines: { node: string } }).engines.node;
const want = engines.replace(/[^0-9.]/g, "").split(".").map(Number);
const newEnough = (p: string): boolean => {
  const v = run(p, ["--version"], { quiet: true }).trim().replace(/^v/, "").split(".").map(Number);
  return v[0] > want[0] || (v[0] === want[0] && (v[1] ?? 0) >= (want[1] ?? 0));
};
const nodes = ["/opt/homebrew/bin/node", "/usr/local/bin/node", process.execPath].filter((p, i, a) => a.indexOf(p) === i && existsSync(p) && newEnough(p));
if (!nodes.length) throw new Error(`no Node.js ${engines} on this Mac (brew install node)`);

const tmp = mkdtempSync(join(tmpdir(), "figos-app-"));
const app = join(tmp, `${m.name}.app`);
const contents = join(app, "Contents"), res = join(contents, "Resources");
mkdirSync(join(contents, "MacOS"), { recursive: true });
mkdirSync(res, { recursive: true });
const exe = m.name.replace(/[^A-Za-z0-9]/g, "") || "Host";

console.log(`building ${m.name}.app (${m.id})`);
const launcher = join(contents, "MacOS", exe);
const compile = (a: string, to: string): void => { run("/usr/bin/xcrun", ["swiftc", "-O", "-target", `${a}-apple-macos13`, join(here, "HostApp.swift"), "-o", to]); };
if (arch === "universal") {
  const slices = ["arm64", "x86_64"].map((a) => join(tmp, `launcher-${a}`));
  compile("arm64", slices[0]);
  compile("x86_64", slices[1]);
  run("/usr/bin/lipo", ["-create", ...slices, "-output", launcher]);
} else compile("arm64", launcher);
const archs = run("/usr/bin/lipo", ["-archs", launcher]).trim().replace(" ", " + ");

// the host and the library, laid out as in the repository so its imports (../../js/src/index.ts) resolve
const hostRoot = join(res, "host");
const skip = (p: string): boolean => /(^|\/)(node_modules|test|\.git|build)(\/|$)/.test(p) || /\.(command|log)$/.test(p);
const copyTree = (from: string, to: string, filter: (rel: string) => boolean = (r) => !skip(r)): void => {
  cpSync(from, to, { recursive: true, filter: (src) => src === from || filter(relative(from, src)) });
};
const rel = relative(linkRoot, dir);
if (rel.startsWith("..")) throw new Error("the host's folder must be inside link/ (link/examples/NAME) for now");
copyTree(dir, join(hostRoot, rel));
copyTree(join(jsRoot, "src"), join(hostRoot, "js", "src"));
cpSync(join(jsRoot, "package.json"), join(hostRoot, "js", "package.json"));
cpSync(join(jsRoot, "node_modules", "@noble"), join(hostRoot, "js", "node_modules", "@noble"), { recursive: true });
writeFileSync(join(res, "app.json"), JSON.stringify({
  name: m.name, node: nodes, entry: join(rel, m.entry), args: m.args ?? [], settings: m.settings ?? null,
  settingsName: m.settings ? PANES[m.settings] : null, symbol: m.symbol ?? "laptopcomputer",
}, null, 2));

// the icon: its SF Symbol on a rounded square, drawn by the launcher itself
const iconset = join(tmp, "icon.iconset");
mkdirSync(iconset);
const png = join(tmp, "icon.png");
run(join(contents, "MacOS", exe), ["--icon", png, m.symbol ?? "laptopcomputer"]);
for (const s of [16, 32, 128, 256, 512]) {
  run("/usr/bin/sips", ["-z", String(s), String(s), png, "--out", join(iconset, `icon_${s}x${s}.png`)]);
  run("/usr/bin/sips", ["-z", String(2 * s), String(2 * s), png, "--out", join(iconset, `icon_${s}x${s}@2x.png`)]);
}
run("/usr/bin/iconutil", ["-c", "icns", iconset, "-o", join(res, "AppIcon.icns")]);

const version = m.version ?? "0.1.0";
const esc = (s: string): string => s.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;");
const why = esc(m.why ?? `${m.name} does this on your Mac when you ask from your figOS device.`);
writeFileSync(join(contents, "Info.plist"), `<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleIdentifier</key><string>${esc(m.id)}</string>
  <key>CFBundleName</key><string>${esc(m.name)}</string>
  <key>CFBundleDisplayName</key><string>${esc(m.name)}</string>
  <key>CFBundleExecutable</key><string>${exe}</string>
  <key>CFBundleIconFile</key><string>AppIcon</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>${esc(version)}</string>
  <key>CFBundleVersion</key><string>${Math.floor(Date.now() / 1000)}</string>
  <key>LSMinimumSystemVersion</key><string>13.0</string>
  <key>LSUIElement</key><true/>
  <key>NSAppSleepDisabled</key><true/>
  <key>NSHighResolutionCapable</key><true/>
  <key>NSAppleEventsUsageDescription</key><string>${why}</string>
  <key>NSLocalNetworkUsageDescription</key><string>${esc(m.name)} talks to your figOS device on this network.</string>
  <key>NSBonjourServices</key><array><string>_figlink._tcp</string><string>_figlink-pair._tcp</string></array>
</dict></plist>
`);

// signed with the Apple Development certificate when there's one (permissions survive a rebuild), else ad hoc
const ids = run("/usr/bin/security", ["find-identity", "-v", "-p", "codesigning"], { quiet: true });
const dev = ids.split("\n").map((l) => l.match(/^\s*\d+\)\s+([0-9A-F]{40})\s+"Apple Development/)).find(Boolean)?.[1];
let signedBy = "ad hoc";
if (dev && spawnSync("/usr/bin/codesign", ["--force", "--deep", "--timestamp=none", "-s", dev, app]).status === 0) signedBy = "your Apple Development certificate";
else run("/usr/bin/codesign", ["--force", "--deep", "--timestamp=none", "-s", "-", app]);

// in place of the old copy (quit first: macOS checks a running program against its file)
mkdirSync(out, { recursive: true });
const dest = join(out, `${m.name}.app`);
const running = run("/usr/bin/pgrep", ["-f", `${dest}/Contents/MacOS/${exe}`], { quiet: true }).trim();
if (running) {
  run("/usr/bin/osascript", ["-e", `tell application id "${m.id}" to quit`], { quiet: true });
  for (let i = 0; i < 50 && run("/usr/bin/pgrep", ["-f", `${dest}/Contents/MacOS/${exe}`], { quiet: true }).trim(); i++) spawnSync("/bin/sleep", ["0.1"]);
}
const old = `${dest}.old`;
rmSync(old, { recursive: true, force: true });
if (existsSync(dest)) renameSync(dest, old);
run("/usr/bin/ditto", [app, dest]);
rmSync(old, { recursive: true, force: true });
rmSync(tmp, { recursive: true, force: true });
// System Settings lists an app's permissions only when LaunchServices knows where it is
spawnSync("/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister", ["-f", dest]);
const size = (p: string): number => statSync(p).isDirectory() ? readdirSync(p).reduce((n, f) => n + size(join(p, f)), 0) : statSync(p).size;
console.log(`${dest} (${(size(dest) / 1e6).toFixed(1)} MB, ${archs}, macOS 13+, signed with ${signedBy}; Node.js ${engines}: ${nodes[0]})`);
if (running || open) { run("/usr/bin/open", [dest]); console.log(`opened ${basename(dest)}`); }
else console.log(`open it: open "${dest}"`);
