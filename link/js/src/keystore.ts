// Where a host keeps its identity key (link/SPEC.md §7.2): the platform's secret store by default (the macOS Keychain
// through `security`), a 0600 file only when the developer opts in, or the developer's own store. A failing secret
// store stops with an error: the key is never written somewhere weaker on its own.
import { spawn, spawnSync } from "node:child_process";
import { chmodSync, existsSync, mkdirSync, readFileSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { randomBytes as nodeRandom } from "node:crypto";
import { dirname } from "node:path";
import { fromHex, toHex } from "./crypto.ts";

export interface KeyStore {
  /** The stored private key, or null when there is none yet. */
  load(): Promise<Uint8Array | null>;
  save(key: Uint8Array): Promise<void>;
  remove(): Promise<void>;
  readonly kind: string;
}

export class KeyStoreError extends Error {}

const SAFE = /^[A-Za-z0-9._-]{1,128}$/;

/**
 * The macOS login Keychain: a generic password (service, account) holding the key as hex. Made by /usr/bin/security,
 * its access list trusts that tool, so other software running as the same user can read it with it too: better than
 * a file (encrypted at rest, locked with the Keychain), not isolation. A signed host app should keep its key through
 * the Keychain API under its own identity (link/README.md, "Packaging a host").
 */
export function keychainStore(service: string, account: string): KeyStore {
  if (process.platform !== "darwin") throw new KeyStoreError("the Keychain store is macOS only: pass keyStore: \"file\" or your own");
  if (!SAFE.test(service) || !SAFE.test(account)) throw new KeyStoreError("Keychain service and account: letters, digits, . _ -");
  return {
    kind: "keychain",
    async load() {
      const r = spawnSync("/usr/bin/security", ["find-generic-password", "-s", service, "-a", account, "-w"], { encoding: "utf8" });
      if (r.status === 44) return null;                  // errSecItemNotFound
      if (r.status !== 0) throw new KeyStoreError(`the Keychain refused to read the key (security exited ${r.status})`);
      const hex = r.stdout.trim();
      if (!/^[0-9a-f]{64}$/.test(hex)) throw new KeyStoreError("the Keychain item doesn't hold a key");
      return fromHex(hex);
    },
    async save(key: Uint8Array) {
      // the secret goes in on stdin (security -i), never on a command line other processes can read
      await new Promise<void>((resolve, reject) => {
        const p = spawn("/usr/bin/security", ["-i"], { stdio: ["pipe", "ignore", "pipe"] });
        let err = "";
        p.stderr.on("data", (d) => { err += d; });
        p.on("error", reject);
        p.on("close", (code) => (code === 0 && !err.trim() ? resolve() : reject(new KeyStoreError(`the Keychain refused to store the key: ${err.trim() || code}`))));
        p.stdin.end(`add-generic-password -U -s ${service} -a ${account} -l "figOS Link host key" -w ${toHex(key)}\n`);
      });
      const back = await this.load();
      if (!back || toHex(back) !== toHex(key)) throw new KeyStoreError("the Keychain didn't keep the key");
    },
    async remove() { spawnSync("/usr/bin/security", ["delete-generic-password", "-s", service, "-a", account], { stdio: "ignore" }); },
  };
}

/**
 * Windows: the key in a file encrypted with DPAPI for the current user (ProtectedData, CurrentUser scope), so only this
 * Windows account on this computer can read it. The default on Windows. Through PowerShell; the key goes in and out on
 * stdin and stdout, never on a command line other processes can read.
 */
export function dpapiStore(path: string): KeyStore {
  if (process.platform !== "win32") throw new KeyStoreError("the DPAPI store is Windows only: pass keyStore: \"file\" or your own");
  const ps = (script: string, input: string): string => {
    const r = spawnSync("powershell", ["-NoProfile", "-NonInteractive", "-Command",
      `$ErrorActionPreference='Stop'; Add-Type -AssemblyName System.Security; ${script}`], { input, encoding: "utf8" });
    if (r.status !== 0) throw new KeyStoreError(`DPAPI refused: ${(r.stderr || "").trim().split("\n").pop() || r.status}`);
    return r.stdout.trim();
  };
  return {
    kind: "dpapi",
    async load() {
      if (!existsSync(path)) return null;
      const hex = ps("$b = [Convert]::FromBase64String([Console]::In.ReadToEnd().Trim()); " +
        "$k = [Security.Cryptography.ProtectedData]::Unprotect($b, $null, 'CurrentUser'); " +
        "[BitConverter]::ToString($k).Replace('-', '').ToLower()", readFileSync(path, "utf8"));
      if (!/^[0-9a-f]{64}$/.test(hex)) throw new KeyStoreError(`${path} doesn't hold a key`);
      return fromHex(hex);
    },
    async save(key: Uint8Array) {
      const blob = ps("$h = [Console]::In.ReadToEnd().Trim(); $k = [byte[]]($h -split '(..)' -ne '' | ForEach-Object { [Convert]::ToByte($_, 16) }); " +
        "[Convert]::ToBase64String([Security.Cryptography.ProtectedData]::Protect($k, $null, 'CurrentUser'))", toHex(key));
      mkdirSync(dirname(path), { recursive: true });
      const tmp = `${path}.${nodeRandom(6).toString("hex")}.tmp`;
      writeFileSync(tmp, blob + "\n", { flag: "wx" });
      renameSync(tmp, path);
      const back = await this.load();
      if (!back || toHex(back) !== toHex(key)) throw new KeyStoreError("DPAPI didn't keep the key");
    },
    async remove() { rmSync(path, { force: true }); },
  };
}

/** A file only the user can read (0600, its folder 0700). Opt-in: keyStore: "file". */
export function fileStore(path: string): KeyStore {
  return {
    kind: "file",
    async load() {
      if (!existsSync(path)) return null;
      const hex = readFileSync(path, "utf8").trim();
      if (!/^[0-9a-f]{64}$/.test(hex)) throw new KeyStoreError(`${path} doesn't hold a key`);
      return fromHex(hex);
    },
    async save(key: Uint8Array) {
      mkdirSync(dirname(path), { recursive: true, mode: 0o700 });
      const tmp = `${path}.${nodeRandom(6).toString("hex")}.tmp`;
      writeFileSync(tmp, toHex(key) + "\n", { mode: 0o600, flag: "wx" });   // a new file (no symlink followed)
      chmodSync(tmp, 0o600);
      renameSync(tmp, path);
    },
    async remove() { rmSync(path, { force: true }); },
  };
}
