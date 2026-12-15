// Crash-safe files for the Notes host: everything it depends on after a restart is written to a temporary file, flushed
// to disk, renamed over the old one, and the folder flushed too, so a crash leaves either the old file or the new one.
import { closeSync, fsyncSync, linkSync, openSync, renameSync, unlinkSync, writeSync } from "node:fs";
import { dirname } from "node:path";
import { homedir } from "node:os";
import { LinkError, Errors } from "../../js/src/index.ts";

function flushDir(dir: string): void {
  try { const fd = openSync(dir, "r"); try { fsyncSync(fd); } finally { closeSync(fd); } } catch { /* not every fs allows it */ }
}

function writeTmp(tmp: string, data: Uint8Array | string, mode: number): void {
  const fd = openSync(tmp, "w", mode);
  try {
    const b = typeof data === "string" ? Buffer.from(data) : data;
    let off = 0;
    while (off < b.length) off += writeSync(fd, b, off, b.length - off);
    fsyncSync(fd);
  } finally { closeSync(fd); }
}

/** Writes the file whole, or not at all. */
export function atomicWrite(path: string, data: Uint8Array | string, mode = 0o600): void {
  const tmp = `${path}.tmp-${process.pid}`;
  writeTmp(tmp, data, mode);
  renameSync(tmp, path);
  flushDir(dirname(path));
}

/** Writes a new file whole, never over one that exists (false: the name is taken). */
export function atomicCreate(path: string, data: Uint8Array | string, mode = 0o644): boolean {
  const tmp = `${path}.tmp-${process.pid}`;
  writeTmp(tmp, data, mode);
  try { linkSync(tmp, path); }
  catch (e) { if ((e as NodeJS.ErrnoException).code === "EEXIST") return false; throw e; }
  finally { try { unlinkSync(tmp); } catch { /* gone */ } }
  flushDir(dirname(path));
  return true;
}

/** A disk that is full (or a failure that should pass): the device sends the note again later. */
export function asBusy(e: unknown): unknown {
  const code = (e as NodeJS.ErrnoException)?.code;
  if (code && ["ENOSPC", "EDQUOT", "EIO", "EMFILE", "ENFILE", "EAGAIN", "EROFS", "EACCES", "EPERM"].includes(code))
    return new LinkError(Errors.BUSY, `can't write the note now (${code})`);
  return e;
}

/** A path as the user reads it: ~ for the home folder. */
export const tilde = (p: string): string => (p === homedir() || p.startsWith(homedir() + "/") ? "~" + p.slice(homedir().length) : p);
export const untilde = (p: string): string => (p === "~" || p.startsWith("~/") ? homedir() + p.slice(1) : p);
