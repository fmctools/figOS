// Where the notes go: Apple Notes (AppleScript through osascript, the default) or a folder of Markdown files.
// Neither ever edits or deletes something this host didn't make: the only edit is the "transcribe later" one, on a
// note or a file whose id or path is in done.json (the host's own record of what it made).
import { spawn } from "node:child_process";
import { existsSync, mkdirSync, readdirSync, readFileSync, statSync } from "node:fs";
import { join, basename } from "node:path";
import { atomicCreate, atomicWrite, tilde } from "./files.ts";

/** A note as the host builds it from what the device sent. */
export interface Note {
  text: string;                    // the note's text; a voice note: its transcript ("" while it waits for one)
  at: number;                      // unix seconds
  from: string;                    // the device's name
  voice?: { seconds: number; audio: string; later: boolean; name?: string };   // audio: a WAV file on this Mac; name: the device's note id
  raw?: string;                    // a voice note's transcript before cleaning (version 2)
}
export interface Made { ref: string; audio?: string }           // ref: the Apple Notes id, or the Markdown file's path

/** A note in the folder, as the back end lists it (for the device's list: the ones this host didn't make are read only). */
export interface Listed { ref: string; title: string; text: string; at: number }

export interface Backend {
  kind: "apple" | "markdown";
  where: string;                   // "Apple Notes › figOS", "~/Documents/figOS Notes"
  folder: string;
  create(n: Note): Promise<Made>;
  /** The transcript came: only for a ref from done.json. false: the note is gone or was rewritten (left as it is). */
  addTranscript(ref: string, n: Note): Promise<boolean>;
  /** A note's text now, as plain lines (the first is its title); null: it's gone. */
  read(ref: string): Promise<string | null>;
  /** Replaces a note's text: only for a ref from done.json (a note this host made). false: it's gone. */
  write(ref: string, text: string): Promise<boolean>;
  /** The notes in the folder now (newest first; the text cut to 400 characters). */
  list(): Promise<Listed[]>;
}

/** Text compared the way Notes keeps it: line endings, spaces in a line, blank lines at the end don't count. */
export const normText = (s: string): string =>
  s.replace(/\r\n?/g, "\n").replace(/\u00a0/g, " ").split("\n").map((l) => l.replace(/[ \t]+/g, " ").trim()).join("\n").replace(/\n+$/, "").trim();

/** The note's title: its first line, at most 60 characters. */
export function titleOf(n: Note): string {
  const first = n.text.split("\n").map((l) => l.replace(/\s+/g, " ").trim()).find((l) => l) ?? "";
  if (!first) return n.voice ? voiceLine(n) : "Note";
  if (first.length <= 60) return first.replace(/(?<![.])[.]$/, "");
  const cut = first.slice(0, 59);
  const sp = cut.lastIndexOf(" ");
  return (sp > 30 ? cut.slice(0, sp) : cut) + "…";
}

const voiceLine = (n: Note): string => `Voice note${n.voice!.seconds ? `, ${n.voice!.seconds} s` : ""}, from ${n.from}`;
export const LATER_MARK = "Transcribe later: the audio is in";

/** The note's lines, as both back ends write them (plain words, no emoji). */
export function linesOf(n: Note, audioShown?: string): string[] {
  if (!n.voice) return n.text.split("\n");
  if (n.voice.later) return [`${voiceLine(n)}.`, `${LATER_MARK} ${audioShown ?? tilde(n.voice.audio)}.`];
  return n.text.split("\n");                      // cleaned and titled (version 2): the note is what was said
}

// ----- Apple Notes -----

export const escapeHtml = (s: string): string =>
  s.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;").replace(/'/g, "&#39;");

/** The body Notes gets: one <div> a line (the first is the note's title), an empty line as <div><br></div>. */
export function noteHtml(lines: string[]): string {
  return lines.map((l) => (l.trim() ? `<div>${escapeHtml(l)}</div>` : "<div><br></div>")).join("");
}

// The scripts never contain anything the user wrote: every value comes in as argv. The first argument is a fixed word
// (never user text), so osascript's option parsing stops before any argument that starts with "-".
export const CREATE_SCRIPT = `on run argv
	if (count of argv) is not 3 or item 1 of argv is not "create" then error "figOS Notes host: bad arguments" number 1
	set folderName to item 2 of argv
	set noteBody to item 3 of argv
	tell application "Notes"
		set acc to default account
		if not (exists folder folderName of acc) then make new folder at acc with properties {name:folderName}
		set n to make new note at folder folderName of acc with properties {body:noteBody}
		return id of n
	end tell
end run`;

// Replaces the body of one note, by its id (one this host made, from done.json), and only while it still says it waits
// for its transcript: a note the user rewrote meanwhile is left alone.
export const UPDATE_SCRIPT = `on run argv
	if (count of argv) is not 4 or item 1 of argv is not "update" then error "figOS Notes host: bad arguments" number 1
	set noteId to item 2 of argv
	set noteBody to item 3 of argv
	set mark to item 4 of argv
	tell application "Notes"
		if not (exists note id noteId) then return "gone"
		if (plaintext of note id noteId) does not contain mark then return "edited"
		set body of note id noteId to noteBody
		return "ok"
	end tell
end run`;

// A note's text now, by id: "ok" and a line feed, then its plain text; "gone" when there's no such note.
export const GET_SCRIPT = `on run argv
	if (count of argv) is not 2 or item 1 of argv is not "get" then error "figOS Notes host: bad arguments" number 1
	set noteId to item 2 of argv
	tell application "Notes"
		if not (exists note id noteId) then return "gone"
		return "ok" & linefeed & (plaintext of note id noteId)
	end tell
end run`;

// Replaces the body of one note, by its id: only a note this host made (its id is in done.json), after the host has read
// it and found it as it last wrote it.
export const SET_SCRIPT = `on run argv
	if (count of argv) is not 3 or item 1 of argv is not "set" then error "figOS Notes host: bad arguments" number 1
	set noteId to item 2 of argv
	set noteBody to item 3 of argv
	tell application "Notes"
		if not (exists note id noteId) then return "gone"
		set body of note id noteId to noteBody
		return "ok"
	end tell
end run`;

// The folder's notes: id, seconds since it changed, name, the start of its text; fields split by ASCII 31, notes by 30.
// (Seconds since, not a date: AppleScript's dates print in the Mac's own language.)
export const LIST_SCRIPT = `on run argv
	if (count of argv) is not 2 or item 1 of argv is not "list" then error "figOS Notes host: bad arguments" number 1
	set folderName to item 2 of argv
	set US to ASCII character 31
	set RS to ASCII character 30
	set out to ""
	tell application "Notes"
		set acc to default account
		if not (exists folder folderName of acc) then return ""
		set now to current date
		repeat with n in notes of folder folderName of acc
			set p to plaintext of n
			if (length of p) > 400 then set p to text 1 thru 400 of p
			set out to out & (id of n) & US & ((now - (modification date of n)) as integer) & US & (name of n) & US & p & RS
		end repeat
	end tell
	return out
end run`;

/** osascript's arguments for a script and its argv: the script as -e lines, then the arguments. */
export function osascriptArgs(script: string, argv: string[]): string[] {
  return [...script.split("\n").flatMap((l) => ["-e", l]), ...argv];
}

export interface OsaResult { code: number; stdout: string; stderr: string }
/** Runs one AppleScript (one process a call). Injectable: tests pass a fake, nothing ever reaches Notes. */
export type Osascript = (script: string, argv: string[]) => Promise<OsaResult>;

export const realOsascript: Osascript = (script, argv) => new Promise((resolve, reject) => {
  const bin = process.env.FIGOS_NOTES_OSASCRIPT || "/usr/bin/osascript";     // a stand-in program, for trying the host
  const p = spawn(bin, osascriptArgs(script, argv), { stdio: ["ignore", "pipe", "pipe"], timeout: 180_000 });   // the first time, macOS waits for the user to answer its question
  let out = "", err = "";
  p.stdout.on("data", (d) => { out += d; });
  p.stderr.on("data", (d) => { err += d; });
  p.on("error", reject);
  p.on("close", (code) => resolve({ code: code ?? 1, stdout: out, stderr: err }));
});

/** macOS refused this program the Automation permission for Notes (or it hasn't been asked yet). */
export class NotAuthorized extends Error {}
export const isNotAuthorized = (stderr: string): boolean => /-174[34]\b|not authori[sz]ed to send apple events/i.test(stderr);

export function appleNotes(folder: string, osa: Osascript): Backend {
  const run = async (script: string, argv: string[]): Promise<string> => {
    const r = await osa(script, argv);
    if (r.code !== 0) {
      const msg = r.stderr.trim().split("\n").pop() || `osascript exited ${r.code}`;
      if (isNotAuthorized(r.stderr)) throw new NotAuthorized(msg);
      throw new Error(msg);
    }
    return r.stdout.trim();
  };
  return {
    kind: "apple", where: `Apple Notes › ${folder}`, folder,
    async create(n) {
      const id = await run(CREATE_SCRIPT, ["create", folder, noteHtml(linesOf(n))]);
      if (!id) throw new Error("Notes didn't give the new note's id");
      return { ref: id };
    },
    async addTranscript(ref, n) {
      return (await run(UPDATE_SCRIPT, ["update", ref, noteHtml(linesOf(n)), LATER_MARK])) === "ok";
    },
    async read(ref) {
      const out = await osa(GET_SCRIPT, ["get", ref]).then((r) => { if (r.code !== 0) throw r.stderr && isNotAuthorized(r.stderr) ? new NotAuthorized(r.stderr.trim()) : new Error(r.stderr.trim() || `osascript exited ${r.code}`); return r.stdout; });
      if (out.trim() === "gone") return null;
      return out.replace(/^ok\r?\n/, "").replace(/\r\n?/g, "\n").replace(/\n$/, "");
    },
    async write(ref, text) {
      return (await run(SET_SCRIPT, ["set", ref, noteHtml(text.split("\n"))])) === "ok";
    },
    async list() {
      const out = await osa(LIST_SCRIPT, ["list", folder]).then((r) => { if (r.code !== 0) throw isNotAuthorized(r.stderr) ? new NotAuthorized(r.stderr.trim()) : new Error(r.stderr.trim()); return r.stdout; });
      const now = Math.floor(Date.now() / 1000);
      return out.replace(/\n$/, "").split("\u001e").filter((x) => x.includes("\u001f")).map((rec) => {
        const [ref, ago, name, text] = rec.split("\u001f");
        return { ref, title: name, text: (text ?? "").replace(/\r\n?/g, "\n"), at: now - (Number(ago) || 0) };
      }).sort((a, b) => b.at - a.at);
    },
  };
}

// ----- a folder of Markdown files -----

const pad = (x: number): string => String(x).padStart(2, "0");
export function stamp(at: number): string {
  const d = new Date(at * 1000);
  return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())} ${pad(d.getHours())}${pad(d.getMinutes())}`;
}
/** A title as a file name: no / \ : * ? " < > | or control characters, no leading dot, at most 60 characters. */
export function safeName(s: string): string {
  const t = s.replace(/[\u0000-\u001f\u007f/\\:*?"<>|]/g, " ").replace(/\s+/g, " ").replace(/^[.\s]+/, "").trim().slice(0, 60).trim();
  return t || "Note";
}

export function markdownFolder(dir: string): Backend {
  const md = (n: Note, audioRel?: string): string => {
    if (!n.voice) return n.text.replace(/\s+$/, "") + "\n";
    const link = `[the audio](${encodeURI(audioRel!)})`;
    if (n.voice.later) return `${voiceLine(n)}.\n\n${LATER_MARK} ${link}.\n`;
    return `${n.text.trim()}\n\n${voiceLine(n)}: ${link}.\n`;
  };
  const audioRel = (audio: string): string => `audio/${basename(audio)}`;
  return {
    kind: "markdown", where: tilde(dir), folder: basename(dir),
    async create(n) {
      mkdirSync(dir, { recursive: true });
      let audio: string | undefined;
      if (n.voice) {
        mkdirSync(join(dir, "audio"), { recursive: true });
        const data = readFileSync(n.voice.audio);
        const base = safeName(n.voice.name ?? basename(n.voice.audio, ".wav")).replace(/ /g, "-");
        for (let i = 1; !audio; i++) {
          const p = join(dir, "audio", `${base}${i > 1 ? `-${i}` : ""}.wav`);
          if (atomicCreate(p, data)) audio = p;
        }
      }
      const name = `${stamp(n.at)} ${safeName(titleOf(n))}`;
      const text = md(n, audio && audioRel(audio));
      for (let i = 1; ; i++) {
        const p = join(dir, `${name}${i > 1 ? ` ${i}` : ""}.md`);
        if (atomicCreate(p, text)) return { ref: p, audio };
      }
    },
    async addTranscript(ref, n) {
      // only the file this host made, and only the line it wrote: whatever else the user wrote there stays
      if (!existsSync(ref) || !n.voice) return false;
      const cur = readFileSync(ref, "utf8");
      const rel = audioRel(n.voice.audio);
      const later = md({ ...n, voice: { ...n.voice, later: true } }, rel);
      if (!cur.includes(later.trimEnd())) return false;
      atomicWrite(ref, cur.replace(later.trimEnd(), md({ ...n, voice: { ...n.voice, later: false } }, rel).trimEnd()), 0o644);
      return true;
    },
    async read(ref) {
      if (!existsSync(ref)) return null;
      return readFileSync(ref, "utf8").replace(/\r\n?/g, "\n").replace(/\n$/, "");
    },
    async write(ref, text) {
      if (!existsSync(ref)) return false;
      atomicWrite(ref, text.replace(/\s+$/, "") + "\n", 0o644);
      return true;
    },
    async list() {
      if (!existsSync(dir)) return [];
      return readdirSync(dir).filter((f) => f.endsWith(".md")).map((f) => {
        const p = join(dir, f), text = readFileSync(p, "utf8").slice(0, 400);
        return { ref: p, title: (text.split("\n").find((l) => l.trim()) ?? f).replace(/^#+\s*/, "").trim().slice(0, 60), text, at: Math.floor(statSync(p).mtimeMs / 1000) };
      }).sort((a, b) => b.at - a.at);
    },
  };
}
