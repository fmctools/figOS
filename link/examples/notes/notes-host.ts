// The Notes host's work, apart from its command line (notes.ts) so the tests drive it: it serves the device app "notes"
// (message version 1, README.md), takes notes in crash-safe, and puts each one in Apple Notes or a Markdown folder once.
//
//   intake    onMessage writes note/add and note/voice into a spool (<dataDir>/inbox/<msgId>.json, the audio in
//             <dataDir>/audio/<msgId>.wav), each file flushed and renamed into place, then returns: only then does the
//             library record the message as handled and acknowledge it, so a note the device was told is safe is on disk.
//   worker    takes the spool in order; a msgId already in done.json is never made again (a resend, or a restart between
//             making the note and removing its spool entry); makes the note, records it in done.json, queues note/saved
//             to the device, removes the spool entry. Not authorized by macOS: status.needs, retried every 15 s.
//   status    a request, and a live message whenever it changes (needs, pending, the back end).
import { createHash } from "node:crypto";
import { existsSync, mkdirSync, readdirSync, readFileSync, renameSync, rmSync, statSync, writeFileSync } from "node:fs";
import { homedir } from "node:os";
import { join } from "node:path";
import { Host, LinkError, Errors, openMacSettings, responsibleApp, type DeviceInfo, type MacPane, type Message } from "../../js/src/index.ts";
import { appleNotes, linesOf, markdownFolder, normText, NotAuthorized, realOsascript, titleOf, type Backend, type Listed, type Note, type Osascript } from "./backends.ts";
import { rulesCleaner, type Cleaner } from "./clean.ts";
import { asBusy, atomicWrite, tilde } from "./files.ts";
import { promptFrom, type Transcriber } from "./transcribe.ts";

export const APP = "notes";
export const DEFAULT_CHIPS = ["Call back", "Buy groceries", "Idea for later", "Follow up", "Remember this"];
export const SAVED_TTL_MS = 7 * 24 * 3600 * 1000;
export const DICTATED_TTL_MS = 24 * 3600 * 1000;
export const TEXT_CHUNK = 2800;
export const LIVE_WAIT_MS = 1500;               // a live dictation's request waits this long for audio still on its way
export const LIVE_CHUNK_MAX = 3900;             // bytes of audio in one note/dictate/audio message (bodies are ≤ 4,000)                 // bytes of a note's text in one message or reply (bodies are ≤ 4,000)

export interface Config { backend: "apple" | "markdown"; folder: string; dir: string; chips: string[]; showMac: boolean }

export function loadConfig(dataDir: string): Config {
  const p = join(dataDir, "notes.json");
  const c = existsSync(p) ? (JSON.parse(readFileSync(p, "utf8")) as Partial<Config>) : {};
  return {
    backend: c.backend === "markdown" ? "markdown" : "apple",
    folder: typeof c.folder === "string" && c.folder.trim() ? c.folder : "figOS",
    dir: typeof c.dir === "string" && c.dir ? c.dir : join(homedir(), "Documents", "figOS Notes"),
    chips: Array.isArray(c.chips) ? c.chips.filter((x): x is string => typeof x === "string").slice(0, 12) : DEFAULT_CHIPS,
    showMac: c.showMac !== false,
  };
}
export function saveConfig(dataDir: string, c: Config): void { atomicWrite(join(dataDir, "notes.json"), JSON.stringify(c, null, 2)); }

/** A note taken in, waiting for the back end. */
interface Spooled {
  msgId: string; order: number; device: string; from: string;
  id: string; text: string; at: number; src: string; receivedAt: number;
  voice?: { ms: number; transcript?: string | null };   // transcript: undefined not tried yet, null none (later)
  kind?: "edit" | "dictate";                              // version 2 (none: a new note)
  edit?: { base: number; rev: number; ops: Op[]; bsum?: string };
  dict?: { d: string; ms: number; before: string; after: string; sel?: string; transcript?: string | null; firstAt?: number; gotAt?: number; bytes?: number };
}
/** An edit: at and del in UTF-8 bytes of the text at the base revision, ins the new text. */
export type Op = [number, number, string];
/** What this host made, by msgId: the only notes and files it will ever touch again. */
export interface Done {
  backend: "apple" | "markdown"; ref: string; title: string; at: number; later: boolean;
  device: string; id: string; from: string; where: string; notified: boolean;
  audio?: string; seconds?: number; text?: string;
  rev?: number;                    // version 2: the note's revision (1 when made; each edit, from the device or the Mac, +1)
  raw?: string;                    // a voice note's transcript before cleaning
  gone?: boolean;                  // deleted on the Mac
  hist?: { rev: number; text: string }[];   // the last few revisions (an edit made on one of them still applies)
}

export interface NotesOptions {
  host: Host;
  dataDir: string;
  config: Config;
  osascript?: Osascript;                  // tests: a fake; nothing reaches Notes
  transcriber?: Transcriber | null;
  cleaner?: Cleaner | null;              // cleans transcripts (clean.ts); undefined: the rules; null: none
  log?: (line: string) => void;
  authRetryMs?: number;                   // 15 s
  backoffMs?: number;                     // the first retry after another failure (doubles, at most 5 min)
  inApp?: () => string;                   // whose name macOS asks in (responsibleApp)
  openSettings?: (pane: MacPane) => Promise<void>;
  /** The note's words before a dictation as Whisper's prompt (off by default: on a clip, Whisper sometimes gave the
   *  prompt's words back instead of what was said; FIGOS_WHISPER_PROMPT=1 turns it on). The cleaner reads them anyway. */
  whisperPrompt?: boolean;
}

const NEEDS_PANES = new Set(["automation", "accessibility", "localNetwork"]);

export class Notes {
  readonly backend: Backend;
  private o: NotesOptions;
  private host: Host;
  private dir: { inbox: string; audio: string; voice: string };
  private handled = new Set<string>();                    // edits and dictations done (their msgIds; in done.json's "_handled")
  private done: Record<string, Done>;
  private needs: { pane: "automation"; app: string; message: string } | null = null;
  private running = false;
  private again = false;
  private stopped = false;
  private timer: NodeJS.Timeout | null = null;
  private failures = 0;
  private lastStatus = "";
  private count = 0;
  private idleWaiters: (() => void)[] = [];
  private log: (l: string) => void;
  private cleaner: Cleaner | null;
  private macList: { at: number; notes: Listed[] } | null = null;
  private dictRunning = false;
  private dictAgain = false;
  /** Live dictations being received (note/dictate/audio), by device and d. */
  private live = new Map<string, { parts: Map<number, Uint8Array>; have: number; firstAt: number; lastAt: number }>();
  /** Dictations answered (live or from the file), by device, note and d: a file sent after a live request that timed
   *  out gets the same words at once. */
  private answered = new Map<string, { at: number; body: { id: string; d: string; text: string; raw?: string; error?: string } }>();
  /** note/dictated sent, by msgId: when the device acknowledges it, how long the whole trip took. */
  private dictSent = new Map<bigint, { d: string; t0: number; queuedAt: number }>();

  constructor(o: NotesOptions) {
    this.o = o;
    this.host = o.host;
    this.log = o.log ?? ((l) => console.log(`[notes] ${l}`));
    this.cleaner = o.cleaner === undefined ? rulesCleaner : o.cleaner;
    this.dir = { inbox: join(o.dataDir, "inbox"), audio: join(o.dataDir, "audio"), voice: join(o.dataDir, "voice") };
    for (const d of Object.values(this.dir)) mkdirSync(d, { recursive: true, mode: 0o700 });
    // a done.json that doesn't parse stops the host: going on would make every note in it again
    const dp = join(o.dataDir, "done.json");
    this.done = existsSync(dp) ? JSON.parse(readFileSync(dp, "utf8")) : {};
    const h = (this.done as unknown as Record<string, unknown>)._handled;
    if (Array.isArray(h)) for (const x of h) this.handled.add(String(x));
    delete (this.done as unknown as Record<string, unknown>)._handled;
    this.backend = o.config.backend === "markdown" ? markdownFolder(o.config.dir) : appleNotes(o.config.folder, o.osascript ?? realOsascript);
  }

  private saveDone(): void {
    const keep = [...this.handled].slice(-2000);                  // the last edits' msgIds: a resend after a restart is dropped
    atomicWrite(join(this.o.dataDir, "done.json"), JSON.stringify({ ...this.done, _handled: keep }, null, 1));
  }

  // ----- the status the device shows -----

  status(): object {
    return {
      backend: this.backend.kind, where: this.backend.where, folder: this.backend.folder,
      transcriber: this.o.transcriber?.name ?? null, cleaner: this.cleaner?.name ?? null, needs: this.needs, chips: this.o.config.chips, pending: this.pending(),
    };
  }
  pending(): number { return this.spool().filter((e) => e.kind !== "dictate").length; }

  private targets(): DeviceInfo[] { return this.host.devices().filter((w) => w.connected && w.granted.includes(APP)); }
  private sendStatus(to: DeviceInfo[], json: string): void {
    for (const w of to) {
      try { this.host.send(w.id, APP, "status", json); }
      catch (e) { if (!(e instanceof LinkError && e.code === Errors.OFFLINE)) this.log(`status to ${w.name}: ${(e as Error).message}`); }
    }
  }
  /** The live status message, when something in it changed. */
  private statusChanged(): void {
    const json = JSON.stringify(this.status());
    if (json === this.lastStatus) return;
    this.lastStatus = json;
    this.sendStatus(this.targets(), json);
  }

  // ----- serving -----

  serve(): this {
    this.host.serve(APP, {
      caps: [this.backend.kind === "apple" ? "notes.apple" : "notes.markdown", "notes.edit", "notes.dictate.live"],
      version: 2,
      onMessage: (m) => this.intake(m),
      onRequest: async (r) => {
        if (r.path === "status") {
          if (this.needs) this.retryNow();                        // the user may just have switched it on
          return this.status();
        }
        if (r.path === "note/dictate/live") return this.dictateLive(r);
        if (r.path === "note/list") return this.listReply(r.json<{ from?: number }>().from ?? 0);
        if (r.path === "note/get") { const j = r.json<{ id?: string; from?: number }>(); return this.getReply(String(j.id ?? ""), Number(j.from) || 0); }
        if (r.path === "settings") {                              // "Open on Mac": System Settings at that pane
          const pane = r.json<{ pane?: string }>().pane ?? "automation";
          if (!NEEDS_PANES.has(pane)) throw new LinkError(Errors.REMOTE, "No such pane.");
          await (this.o.openSettings ?? openMacSettings)(pane as MacPane);
          this.log(`${r.device.name}: opened System Settings › ${pane}`);
          return {};
        }
        throw new LinkError(Errors.UNKNOWN_PATH, `no ${r.path}`);
      },
      onConnect: (w) => { this.sendStatus([w], JSON.stringify(this.status())); },
    });
    this.host.on("acked", (e: { msgId: bigint; status: number }) => {
      const s = this.dictSent.get(e.msgId);
      if (!s) return;
      this.dictSent.delete(e.msgId);
      const now = Date.now();
      this.log(`dictation ${s.d}: the device had it ${now - s.queuedAt} ms after it was sent (${((now - s.t0) / 1000).toFixed(2)} s from the first audio here)`);
    });
    return this;
  }

  /** Starts the worker on what's waiting in the spool (after host.start()). */
  start(): void { this.kick(); this.kickDict(); }
  stop(): void { this.stopped = true; if (this.timer) clearTimeout(this.timer); this.timer = null; }

  // ----- intake: on disk before the library acknowledges -----

  private intake(m: Message): void {
    if (m.path === "note/dictate/audio" && !m.durable) return this.liveAudio(m);
    const paths = ["note/add", "note/voice", "note/edit", "note/dictate"];
    if (!paths.includes(m.path)) throw new LinkError(Errors.UNKNOWN_PATH, `no ${m.path}`);
    const msgId = m.msgId.toString();
    if (this.done[msgId] || this.handled.has(msgId)) return;     // made already: nothing to do (acked again)
    const isFile = m.path === "note/voice" || m.path === "note/dictate";
    let j: { id?: unknown; text?: unknown; at?: unknown; src?: unknown; ms?: unknown; base?: unknown; rev?: unknown; ops?: unknown; d?: unknown; before?: unknown; after?: unknown };
    try { j = isFile ? (m.file ? m.file.metaJson() : {}) : m.json(); }
    catch { throw new LinkError(Errors.REMOTE, `${m.path}: the ${isFile ? "meta" : "body"} isn't JSON`); }
    if (!j || typeof j !== "object") throw new LinkError(Errors.REMOTE, `${m.path}: not a JSON object`);
    const id = typeof j.id === "string" && j.id ? j.id.slice(0, 64) : msgId;
    const at = typeof j.at === "number" && Number.isFinite(j.at) && j.at > 0 ? Math.floor(j.at) : 0;
    const e: Spooled = { msgId, order: Date.now() * 1000 + (this.count++ % 1000), device: m.device.id, from: m.device.name,
      id, text: "", at, src: typeof j.src === "string" ? j.src.slice(0, 16) : "", receivedAt: Math.floor(Date.now() / 1000) };
    const wav = (): Uint8Array => {
      if (!m.file) throw new LinkError(Errors.REMOTE, `${m.path}: not a file`);
      const b = m.body;
      const tag = (o: number) => String.fromCharCode(b[o], b[o + 1], b[o + 2], b[o + 3]);
      if (b.length < 44 || tag(0) !== "RIFF" || tag(8) !== "WAVE") throw new LinkError(Errors.REMOTE, `${m.path}: not a WAV file`);
      return b;
    };
    // an edit or a dictation names a note this host made, and only those (a note made on the Mac is read only)
    const ownNote = (): void => {
      if (typeof j.id !== "string" || !j.id) throw new LinkError(Errors.REMOTE, `${m.path}: no id`);
      if (j.id.startsWith("mac:")) throw new LinkError(Errors.REMOTE, `${m.path}: that note was made on the Mac (read only)`);
      if (!this.noteById(j.id)) throw new LinkError(Errors.REMOTE, `${m.path}: no note ${j.id} here`);
    };
    let audio: Uint8Array | null = null;
    if (m.path === "note/add") {
      if (typeof j.text !== "string" || !j.text.trim()) throw new LinkError(Errors.REMOTE, "note/add: no text");
      e.text = j.text.slice(0, 8000);
    } else if (m.path === "note/voice") {
      audio = wav();
      e.voice = { ms: typeof j.ms === "number" && j.ms > 0 ? Math.round(j.ms) : 0 };
    } else if (m.path === "note/edit") {
      ownNote();
      const ops = parseOps(j.ops);
      if (!ops || typeof j.base !== "number" || typeof j.rev !== "number" || j.rev <= j.base) throw new LinkError(Errors.REMOTE, "note/edit: needs base, rev > base and ops [[at, del, ins], …]");
      e.kind = "edit"; e.edit = { base: j.base, rev: j.rev, ops, ...(typeof (j as { bsum?: unknown }).bsum === "string" ? { bsum: (j as { bsum: string }).bsum } : {}) };
    } else {
      ownNote();
      audio = wav();
      if (typeof j.d !== "string" || !j.d) throw new LinkError(Errors.REMOTE, "note/dictate: no dictation id (d)");
      e.kind = "dictate";
      const sel = (j as { sel?: unknown }).sel;
      e.dict = { d: j.d.slice(0, 32), ms: typeof j.ms === "number" && j.ms > 0 ? Math.round(j.ms) : 0,
        before: typeof j.before === "string" ? j.before.slice(-200) : "", after: typeof j.after === "string" ? j.after.slice(0, 120) : "",
        ...(typeof sel === "string" && sel ? { sel: sel.slice(0, 200) } : {}),
        firstAt: m.file?.firstAt, gotAt: m.receivedAt ?? Date.now(), bytes: m.body.length };
    }
    try {
      if (audio) atomicWrite(join(this.dir.audio, `${msgId}.wav`), audio);    // the audio first: an entry never points at nothing
      atomicWrite(join(this.dir.inbox, `${msgId}.json`), JSON.stringify(e));
    } catch (err) { throw asBusy(err); }                          // a full disk: not acknowledged, sent again later
    this.statusChanged();
    if (e.kind === "dictate") this.kickDict(); else this.kick();
  }

  /** The note this host made with this (device) id. */
  private noteById(id: string): [string, Done] | null {
    for (const [k, d] of Object.entries(this.done)) if (d.id === id && !d.gone) return [k, d];
    return null;
  }

  private spool(): Spooled[] {
    const list: Spooled[] = [];
    for (const f of readdirSync(this.dir.inbox)) {
      if (!/^\d+\.json$/.test(f)) continue;
      try { list.push(JSON.parse(readFileSync(join(this.dir.inbox, f), "utf8"))); }
      catch (e) { this.log(`skipping ${f}: ${(e as Error).message}`); }
    }
    return list.sort((a, b) => a.order - b.order);
  }

  // ----- the worker -----

  kick(): void {
    if (this.stopped) return;
    if (this.running) { this.again = true; return; }
    this.running = true;
    void (async () => {
      try { do { this.again = false; await this.drain(); } while (this.again && !this.stopped); }
      finally {
        this.running = false;
        if (!this.dictRunning) for (const w of this.idleWaiters.splice(0)) w();
      }
    })();
  }
  private retryNow(): void { if (this.timer) { clearTimeout(this.timer); this.timer = null; } this.kick(); }
  private retryIn(ms: number): void {
    if (this.timer || this.stopped) return;
    this.timer = setTimeout(() => { this.timer = null; this.kick(); }, ms);
    this.timer.unref();
  }
  /** Resolves once the worker isn't running (a retry may still be due: tests). */
  idle(): Promise<void> {
    if (!this.running && !this.dictRunning) return Promise.resolve();
    return new Promise((r) => this.idleWaiters.push(r));
  }

  private async drain(): Promise<void> {
    for (const e of this.spool()) {
      if (e.kind === "dictate") continue;                         // dictations have their own worker (kickDict): never behind a note
      if (this.stopped) return;
      try {
        await this.handle(e);
        this.failures = 0;
        if (this.needs) { this.needs = null; this.log("Notes is allowed now"); }
        this.statusChanged();
      } catch (err) {
        if (err instanceof NotAuthorized) {
          if (!this.needs) {
            const app = (this.o.inApp ?? responsibleApp)();
            this.needs = { pane: "automation", app, message: `Switch on Notes under ${app} in Privacy & Security › Automation.` };
            this.log(`macOS doesn't let this host use Notes (${err.message}): switch on Notes under ${app} in System Settings › Privacy & Security › Automation`);
          }
          this.statusChanged();
          this.retryIn(this.o.authRetryMs ?? 15_000);
        } else {
          const wait = Math.min(300_000, (this.o.backoffMs ?? 2000) * 2 ** this.failures++);
          this.log(`couldn't save ${e.msgId} yet (${(err as Error).message}); trying again in ${Math.round(wait / 1000)} s`);
          this.retryIn(wait);
        }
        return;                                                   // in order: nothing after it goes first
      }
    }
  }

  private async handle(e: Spooled): Promise<void> {
    if (e.kind === "edit") return this.handleEdit(e);
    let d = this.done[e.msgId];
    if (!d) {
      const note = await this.noteOf(e);
      const made = await this.backend.create(note);
      const kept = note.voice?.audio;
      const audio = made.audio ?? kept;                           // the Markdown folder keeps its own copy
      d = { backend: this.backend.kind, ref: made.ref, title: titleOf(note), at: note.at, later: !!note.voice?.later,
        device: e.device, id: e.id, from: e.from, where: this.backend.where, notified: false,
        text: linesOf(note).join("\n"), rev: 1, ...(note.raw ? { raw: note.raw } : {}),
        ...(note.voice ? { audio, seconds: note.voice.seconds } : {}) };
      this.done[e.msgId] = d;
      this.saveDone();
      if (made.audio && kept) rmSync(kept, { force: true });
      this.log(`saved ${note.voice ? `a voice note (${note.voice.seconds} s) ` : ""}"${d.title}" to ${d.where} (from ${e.from})${d.later ? ", transcribe later" : ""}`);
    }
    if (!d.notified) {
      this.tell(d);
      d.notified = true;
      this.saveDone();
    }
    rmSync(join(this.dir.inbox, `${e.msgId}.json`), { force: true });
    rmSync(join(this.dir.audio, `${e.msgId}.wav`), { force: true });
  }

  /** note/saved to the device the note came from (queued on disk: it gets it when it next connects, within 7 days). */
  private tell(d: Done): void {
    const { text, more } = chunk(d.text ?? "", 0);
    try {
      this.host.queue(d.device, APP, "note/saved", { id: d.id, title: d.title, ...(text ? { text } : {}), ...(more ? { more: true } : {}), rev: d.rev ?? 1,
        where: d.where, ...(d.later ? { later: true } : {}) }, { ttlMs: SAVED_TTL_MS });
    } catch (err) { this.log(`couldn't tell ${d.from} (${(err as Error).message})`); }
  }
  private queueTo(d: { device: string; from: string }, path: string, body: object, ttlMs = SAVED_TTL_MS): bigint | null {
    try { return this.host.queue(d.device, APP, path, body, { ttlMs }); }
    catch (err) { this.log(`couldn't tell ${d.from} (${(err as Error).message})`); return null; }
  }

  private async noteOf(e: Spooled): Promise<Note> {
    const at = e.at || e.receivedAt;
    if (!e.voice) return { text: e.text, at, from: e.from };
    // the audio is kept with the host (a voice note's recording is the user's): moved out of the spool first
    const kept = join(this.dir.voice, `${e.msgId}.wav`), spooled = join(this.dir.audio, `${e.msgId}.wav`);
    if (existsSync(spooled)) renameSync(spooled, kept);
    if (!existsSync(kept)) throw new Error("the voice note's audio is missing");
    if (e.voice.transcript === undefined) {
      e.voice.transcript = await this.transcribe(kept);
      atomicWrite(join(this.dir.inbox, `${e.msgId}.json`), JSON.stringify(e));    // not again after a retry
    }
    let t = e.voice.transcript, raw: string | undefined;
    if (t) { const c = await this.cleanNote(t); raw = t; t = c; }
    const seconds = e.voice.ms ? Math.max(1, Math.round(e.voice.ms / 1000)) : Math.max(1, Math.round((statSync(kept).size - 60) / 8128));
    return { text: t ?? "", at, from: e.from, raw, voice: { seconds, audio: kept, later: !t, name: e.id } };
  }

  /** The transcript, or null: none here, a failure, or no speech heard (the note says "transcribe later"). */
  private async transcribe(wav: string, prompt?: string): Promise<string | null> {
    const tr = this.o.transcriber;
    if (!tr) return null;
    try {
      const t = await tr.transcribe(wav, prompt ? { prompt } : undefined);
      if (!t) this.log("no speech heard in a voice note: saved to transcribe later");
      return t || null;
    } catch (err) { this.log(`transcription failed (${(err as Error).message}): saved to transcribe later`); return null; }
  }

  /** `notes.ts transcribe`: the notes this host saved as "transcribe later", transcribed now and updated in place. */
  async transcribeLater(): Promise<{ done: number; left: number }> {
    let done = 0, left = 0;
    for (const [msgId, d] of Object.entries(this.done)) {
      if (!d.later) continue;
      if (!this.o.transcriber) { left++; continue; }
      if (!d.audio || !existsSync(d.audio)) { this.log(`${msgId}: its audio is gone (${tilde(d.audio ?? "?")})`); d.later = false; this.saveDone(); continue; }
      const t = await this.transcribe(d.audio);
      if (!t) { left++; continue; }
      const note: Note = { text: await this.cleanNote(t), at: d.at, from: d.from, voice: { seconds: d.seconds ?? 0, audio: d.audio, later: false } };
      const be = d.backend === "apple" ? appleNotes(this.o.config.folder, this.o.osascript ?? realOsascript) : markdownFolder(this.o.config.dir);
      let ok: boolean;
      try { ok = await be.addTranscript(d.ref, note); }
      catch (err) {
        this.log(`couldn't update "${d.title}" (${(err as Error).message})${err instanceof NotAuthorized ? ": switch on Notes under " + (this.o.inApp ?? responsibleApp)() + " in System Settings › Privacy & Security › Automation" : ""}`);
        left++;
        continue;
      }
      d.later = false; d.raw = t; d.text = linesOf(note).join("\n"); d.rev = (d.rev ?? 1) + 1;
      if (ok) {
        d.title = titleOf(note);
        this.log(`transcribed "${d.title}" in ${d.where}`);
        this.tell(d);
      } else this.log(`"${d.title}" was deleted or rewritten since: left as it is (transcript: ${t})`);
      this.saveDone();
      done++;
    }
    return { done, left };
  }

  // ----- version 2: cleaning, edits, dictation, the list -----

  /** A transcript as a note: cleaned, its title as the first line (Apple Notes' title is the first line). */
  private async cleanNote(raw: string): Promise<string> {
    if (!this.cleaner) return raw;
    const c = await this.cleaner.note(raw);
    if (!c.text) return raw;
    this.log(`cleaned a transcript (${c.by})`);
    // a short note is its own title (a title over "Buy milk tomorrow." would only repeat it)
    const short = c.text.length <= 60 && !/[.!?]\s+\S/.test(c.text);
    return c.title && !short ? `${c.title}\n${c.text}` : c.text;
  }

  /** note/edit: the device's ops, applied to the note as the host last wrote it, then written to the back end. If the
   *  note changed on the Mac since (or the device edited an older revision), nothing is overwritten: the device's version
   *  becomes a new note ("… (edited on figOS-3A7C)") and the device gets the Mac's version (note/changed). */
  private async handleEdit(e: Spooled): Promise<void> {
    const ed = e.edit!, found = this.noteById(e.id);
    const done = (): void => { this.handled.add(e.msgId); this.saveDone(); rmSync(join(this.dir.inbox, `${e.msgId}.json`), { force: true }); };
    if (!found) { this.log(`an edit for ${e.id}, which isn't here any more: dropped`); return done(); }
    const [, d] = found;
    const be = this.backendOf(d);
    const now = await be.read(d.ref);
    if (now === null) {
      d.gone = true; this.queueTo(d, "note/gone", { id: d.id });
      this.log(`"${d.title}" was deleted on the Mac: the edit from ${e.from} is dropped`);
      return done();
    }
    if (d.text === undefined) d.text = now;
    const macChanged = normText(now) !== normText(d.text);
    // the text the device edited: the one the host has, or one of the last few it sent
    // (bsum: the device's fingerprint of the text its ops are against: two texts can carry one revision number, e.g. the
    // Mac's version stored as base + 1 after a conflict while the device's next edit names its own base + 1)
    const sumOk = (t: string | undefined): boolean => t !== undefined && (ed.bsum === undefined || textSum(t) === ed.bsum);
    let base = ed.base === (d.rev ?? 1) ? d.text : d.hist?.find((h) => h.rev === ed.base)?.text;
    if (base !== undefined && !sumOk(base)) { this.log(`an edit from ${e.from} to "${d.title}" against another text of rev ${ed.base}: not applied`); base = undefined; }
    if (base === undefined) this.log(`an edit from ${e.from} to "${d.title}" against rev ${ed.base}, too old to apply`);
    if (macChanged || ed.base !== (d.rev ?? 1) || base === undefined) {
      const mine = base === undefined ? null : applyOps(base, ed.ops);
      if (macChanged) setText(d, now);
      this.queueTo(d, "note/changed", { id: d.id, rev: d.rev, title: d.title, ...chunk(d.text ?? "", 0) });
      if (mine !== null) {
        const copy: Note = { text: withTitleSuffix(mine, ` (edited on ${e.from})`), at: Math.floor(Date.now() / 1000), from: e.from };
        const made = await this.backend.create(copy);
        const key = `${e.msgId}c`;
        this.done[key] = { backend: this.backend.kind, ref: made.ref, title: titleOf(copy), at: copy.at, later: false, device: e.device,
          id: `${d.id}c${ed.rev}`.slice(0, 64), from: e.from, where: this.backend.where, notified: true, text: linesOf(copy).join("\n"), rev: 1 };
        this.tell(this.done[key]);
        this.log(`"${d.title}" changed on the Mac too: ${e.from}'s version saved as "${this.done[key].title}"`);
      }
      return done();
    }
    const next = applyOps(d.text, ed.ops);
    if (next === null) { this.log(`an edit from ${e.from} to "${d.title}" doesn't fit its text: dropped`); this.queueTo(d, "note/changed", { id: d.id, rev: d.rev ?? 1, title: d.title, ...chunk(d.text, 0) }); return done(); }
    if (!(await be.write(d.ref, next))) { d.gone = true; this.queueTo(d, "note/gone", { id: d.id }); return done(); }
    setText(d, next, ed.rev); d.later = d.later && next.includes("Transcribe later");
    this.queueTo(d, "note/synced", { id: d.id, rev: d.rev });
    this.log(`edited "${d.title}" in ${d.where} (rev ${d.rev}, from ${e.from})`);
    done();
  }

  // ----- dictation: its own worker, so a phrase never waits behind notes and edits going to the back end -----

  private kickDict(): void {
    if (this.stopped) return;
    if (this.dictRunning) { this.dictAgain = true; return; }
    this.dictRunning = true;
    void (async () => {
      try {
        do {
          this.dictAgain = false;
          for (const e of this.spool()) {
            if (this.stopped) break;
            if (e.kind !== "dictate") continue;
            try { await this.handleDictate(e); }
            catch (err) { this.log(`dictation ${e.dict?.d}: ${(err as Error).message}`); }
          }
        } while (this.dictAgain && !this.stopped);
      } finally {
        this.dictRunning = false;
        if (!this.running) for (const w of this.idleWaiters.splice(0)) w();
      }
    })();
  }

  /** The words of a dictation: transcribed, then cleaned to fit
   *  between before and after. Each stage timed. */
  private async dictation(wav: string, c: { before: string; after: string; sel?: string }): Promise<{ raw: string | null; text: string; by: string | null; tTr: number; tCl: number }> {
    const t0 = Date.now();
    const raw = await this.transcribe(wav, (this.o.whisperPrompt ?? process.env.FIGOS_WHISPER_PROMPT === "1") ? promptFrom(c.before) : undefined);
    const t1 = Date.now();
    let text = "", by: string | null = null;
    if (raw && this.cleaner) { const r = await this.cleaner.insert(raw, c); text = r.text; by = r.by; }
    else if (raw) text = raw;
    return { raw, text, by, tTr: t1 - t0, tCl: Date.now() - t1 };
  }
  private answerOf(id: string, d: string, r: { raw: string | null; text: string }): { id: string; d: string; text: string; raw?: string; error?: string } {
    return { id, d, text: r.text, ...(r.raw ? { raw: r.raw } : {}), ...(r.raw ? {} : { error: this.o.transcriber ? "no speech" : "no transcriber" }) };
  }
  private remember(key: string, body: { id: string; d: string; text: string; raw?: string; error?: string }): void {
    const now = Date.now();
    for (const [k, v] of this.answered) if (now - v.at > 10 * 60_000) this.answered.delete(k);
    this.answered.set(key, { at: now, body });
  }

  /** note/dictate: a phrase said into a note; transcribed, cleaned to fit between the words around it, sent back as
   *  note/dictated. The device puts it in (it owns the cursor) and sends the change as a note/edit like any other. */
  private async handleDictate(e: Spooled): Promise<void> {
    const dc = e.dict!, wav = join(this.dir.audio, `${e.msgId}.wav`);
    const key = `${e.device}/${e.id}/${dc.d}`;
    const t0 = Date.now();
    let body = this.answered.get(key)?.body, timing = "answered live already";
    if (!body) {
      let r: { raw: string | null; text: string; by: string | null; tTr: number; tCl: number };
      if (dc.transcript === undefined) {
        r = existsSync(wav) ? await this.dictation(wav, dc) : { raw: null, text: "", by: null, tTr: 0, tCl: 0 };
        dc.transcript = r.raw;
      } else {                                                    // transcribed before a restart: cleaned again
        const t1 = Date.now();
        const c = dc.transcript && this.cleaner ? await this.cleaner.insert(dc.transcript, dc) : null;
        r = { raw: dc.transcript, text: c?.text ?? dc.transcript ?? "", by: c?.by ?? null, tTr: 0, tCl: Date.now() - t1 };
      }
      body = this.answerOf(e.id, dc.d, r);
      this.remember(key, body);
      timing = `transcribed in ${r.tTr} ms, cleaned in ${r.tCl} ms${r.by ? ` (${r.by})` : ""}`;
    }
    const msgId = this.queueTo(e as unknown as Done, "note/dictated", body, DICTATED_TTL_MS);
    const sent = Date.now();
    const first = dc.firstAt ?? dc.gotAt ?? t0;
    if (msgId !== null) this.dictSent.set(msgId, { d: dc.d, t0: first, queuedAt: sent });
    const kb = dc.bytes ? `${Math.round(dc.bytes / 1024)} KB, ` : "";
    this.log(`dictation ${dc.d} into ${e.id} (${kb}${(dc.ms / 1000).toFixed(1)} s): ` +
      (body.raw ? `"${body.text}"` : body.error ?? "nothing") +
      ` · file in ${dc.firstAt && dc.gotAt ? dc.gotAt - dc.firstAt : "?"} ms (first chunk → last), waited ${t0 - (dc.gotAt ?? t0)} ms, ${timing}, ` +
      `note/dictated sent ${sent - (dc.gotAt ?? t0)} ms after the file came`);
    this.handled.add(e.msgId); this.saveDone();
    rmSync(join(this.dir.inbox, `${e.msgId}.json`), { force: true });
    rmSync(wav, { force: true });                                 // dictation audio isn't kept: its words are in the note
  }

  // ----- live dictation (the fast path): the audio as live messages, then a request answered with the words -----
  //   device → host MSG (live) note/dictate/audio   body: {"d", "at"} + "\n" + bytes: the clip's bytes from offset at
  //                                                  (a WAV from its start, or IMA ADPCM blocks of 256 bytes with no header)
  //   device → host REQ note/dictate/live           {"id", "d", "ms", "before", "after", "sel"?, "bytes"}
  //                                                  → {"id", "d", "text", "raw"?, "error"?} (as note/dictated)
  // The device falls back to the durable note/dictate file when a send fails, the request times out or the reply is an
  // error (REMOTE "incomplete": audio missing); a file after a live answer gets the same answer at once.

  private liveAudio(m: Message): void {
    const b = m.body, nl = b.indexOf(10);
    if (nl < 0 || nl > 200) { this.log("note/dictate/audio without its header"); return; }
    let h: { d?: unknown; at?: unknown };
    try { h = JSON.parse(Buffer.from(b.subarray(0, nl)).toString("utf8")); } catch { this.log("note/dictate/audio: its header isn't JSON"); return; }
    if (typeof h.d !== "string" || !h.d || typeof h.at !== "number" || !(h.at >= 0) || h.at > 1_000_000) { this.log("note/dictate/audio: needs d and at"); return; }
    const key = `${m.device.id}/${h.d.slice(0, 32)}`, now = Date.now();
    for (const [k, v] of this.live) if (now - v.lastAt > 120_000) this.live.delete(k);
    let l = this.live.get(key);
    if (!l) { l = { parts: new Map(), have: 0, firstAt: m.receivedAt ?? now, lastAt: now }; this.live.set(key, l); }
    const data = b.slice(nl + 1);
    if (!l.parts.has(h.at)) { l.parts.set(h.at, data); l.have += data.length; }
    l.lastAt = now;
    if (l.have > 1_000_000) { this.live.delete(key); this.log(`live dictation ${h.d}: too much audio, dropped`); }
  }

  private async dictateLive(r: Message & { deadline: number }): Promise<object> {
    const t0 = Date.now();
    const j = r.json<{ id?: unknown; d?: unknown; ms?: unknown; before?: unknown; after?: unknown; sel?: unknown; bytes?: unknown }>();
    if (typeof j.id !== "string" || !j.id || typeof j.d !== "string" || !j.d || typeof j.bytes !== "number" || !(j.bytes > 0))
      throw new LinkError(Errors.REMOTE, "note/dictate/live: needs id, d and bytes");
    if (j.id.startsWith("mac:")) throw new LinkError(Errors.REMOTE, "that note was made on the Mac (read only)");
    if (!this.noteById(j.id)) throw new LinkError(Errors.REMOTE, `no note ${j.id} here`);
    const d = j.d.slice(0, 32), key = `${r.device.id}/${d}`, akey = `${r.device.id}/${j.id}/${d}`;
    const done = this.answered.get(akey);
    if (done) return done.body;
    // the audio came before the request on the same session; a moment more for anything still in the library's hands
    const end = Math.min(t0 + LIVE_WAIT_MS, r.deadline - 200);
    const complete = (): boolean => { const l = this.live.get(key); return !!l && l.have >= (j.bytes as number); };
    while (!complete() && Date.now() < end) await new Promise((res) => setTimeout(res, 10));
    const l = this.live.get(key);
    if (!l || !complete()) throw new LinkError(Errors.REMOTE, `incomplete: ${l?.have ?? 0} of ${j.bytes} bytes`);
    this.live.delete(key);
    const parts = [...l.parts].sort((a, b) => a[0] - b[0]);
    let data = Buffer.concat(parts.map(([, p]) => p)).subarray(0, j.bytes as number);
    if (data.toString("latin1", 0, 4) !== "RIFF") data = imaWavHeader(data);
    const wav = join(this.dir.audio, `live-${createHash("sha256").update(akey).digest("hex").slice(0, 12)}.wav`);
    writeFileSync(wav, data, { mode: 0o600 });
    let res: { raw: string | null; text: string; by: string | null; tTr: number; tCl: number };
    const ctx = { before: typeof j.before === "string" ? j.before.slice(-200) : "", after: typeof j.after === "string" ? j.after.slice(0, 120) : "",
      ...(typeof j.sel === "string" && j.sel ? { sel: j.sel.slice(0, 200) } : {}) };
    try { res = await this.dictation(wav, ctx); } finally { rmSync(wav, { force: true }); }
    const body = this.answerOf(j.id, d, res);
    this.remember(akey, body);
    this.log(`live dictation ${d} into ${j.id} (${Math.round(data.length / 1024)} KB, ${((Number(j.ms) || 0) / 1000).toFixed(1)} s): ` +
      `${body.raw ? `"${body.text}"` : body.error} · audio over ${l.lastAt - l.firstAt} ms, the request ${t0 - l.lastAt} ms after its last part, ` +
      `transcribed in ${res.tTr} ms, cleaned in ${res.tCl} ms${res.by ? ` (${res.by})` : ""}, answered ${Date.now() - l.firstAt} ms after the first audio`);
    return body;
  }

  private backendOf(d: Done): Backend {
    if (d.backend === this.backend.kind) return this.backend;
    return d.backend === "apple" ? appleNotes(this.o.config.folder, this.o.osascript ?? realOsascript) : markdownFolder(this.o.config.dir);
  }

  /** The folder's notes as the back end lists them (asked at most every 20 s). */
  private async macNotes(): Promise<Listed[]> {
    if (!this.o.config.showMac) return [];
    if (this.macList && Date.now() - this.macList.at < 20_000) return this.macList.notes;
    try { this.macList = { at: Date.now(), notes: await this.backend.list() }; }
    catch (e) { this.log(`couldn't list ${this.backend.where} (${(e as Error).message})`); return this.macList?.notes ?? []; }
    return this.macList.notes;
  }
  private macId = (ref: string): string => "mac:" + createHash("sha256").update(ref).digest("hex").slice(0, 12);

  /** note/list: newest first; the notes this host made, and (Settings: Show Mac notes) the folder's others, read only.
   *  As many as fit in a reply; `next` continues. */
  async listReply(from: number): Promise<object> {
    const mine = Object.values(this.done).filter((d) => !d.gone && d.backend === this.backend.kind);
    const refs = new Set(mine.map((d) => d.ref));
    type Row = { id: string; title: string; preview: string; at: number; rev: number; ro?: true; later?: true };
    const preview = (t: string): string => t.split("\n").slice(1).join(" ").replace(/\s+/g, " ").trim().slice(0, 80);
    const rows: Row[] = [
      ...mine.map((d) => ({ id: d.id, title: d.title, preview: preview(d.text ?? ""), at: d.at, rev: d.rev ?? 1, ...(d.later ? { later: true as const } : {}) })),
      ...(await this.macNotes()).filter((n) => !refs.has(n.ref)).map((n) => ({ id: this.macId(n.ref), title: n.title.slice(0, 60), preview: preview(n.text), at: n.at, rev: 0, ro: true as const })),
    ].sort((a, b) => b.at - a.at);
    const out: Row[] = [];
    let size = 40, i = from;
    for (; i < rows.length; i++) {
      const n = Buffer.byteLength(JSON.stringify(rows[i])) + 1;
      if (size + n > 3800) break;
      out.push(rows[i]); size += n;
    }
    return { notes: out, ...(i < rows.length ? { next: i } : {}), total: rows.length };
  }

  /** note/get: a note's text now (read from the back end: an edit on the Mac shows), TEXT_CHUNK bytes from `from`. */
  async getReply(id: string, from: number): Promise<object> {
    const found = this.noteById(id);
    if (found) {
      const [, d] = found;
      const now = await this.backendOf(d).read(d.ref);
      if (now === null) { d.gone = true; this.saveDone(); throw new LinkError(Errors.REMOTE, "That note was deleted on the Mac."); }
      if (d.text === undefined || normText(now) !== normText(d.text)) { setText(d, now); this.saveDone(); }
      return { id, title: d.title, rev: d.rev ?? 1, at: d.at, ...chunk(d.text ?? "", from) };
    }
    if (id.startsWith("mac:")) {
      const n = (await this.macNotes()).find((x) => this.macId(x.ref) === id);
      const text = n ? await this.backend.read(n.ref) : null;
      if (!n || text === null) throw new LinkError(Errors.REMOTE, "No such note on the Mac.");
      return { id, title: n.title, rev: 0, at: n.at, ro: true, ...chunk(text, from) };
    }
    throw new LinkError(Errors.REMOTE, "No such note.");
  }

  /** What done.json says this host made (for the CLI). */
  made(): Record<string, Done> { return this.done; }
}

// ----- helpers (exported for the tests) -----

/** IMA ADPCM blocks (16 kHz mono, 256 bytes a block, 505 samples each) as a WAV file, as the device's own files are. */
export function imaWavHeader(data: Uint8Array): Buffer {
  const h = Buffer.alloc(60);
  const blocks = Math.ceil(data.length / 256);
  h.write("RIFF", 0); h.writeUInt32LE(52 + data.length, 4); h.write("WAVE", 8);
  h.write("fmt ", 12); h.writeUInt32LE(20, 16); h.writeUInt16LE(0x11, 20); h.writeUInt16LE(1, 22); h.writeUInt32LE(16000, 24);
  h.writeUInt32LE(Math.round(16000 * 256 / 505), 28); h.writeUInt16LE(256, 32); h.writeUInt16LE(4, 34); h.writeUInt16LE(2, 36); h.writeUInt16LE(505, 38);
  h.write("fact", 40); h.writeUInt32LE(4, 44); h.writeUInt32LE(blocks * 505, 48);
  h.write("data", 52); h.writeUInt32LE(data.length, 56);
  return Buffer.concat([h, data]);
}

/** A new revision of a note's text (the old one kept in hist, the last 4). */
function setText(d: Done, text: string, rev = (d.rev ?? 1) + 1): void {
  if (d.text !== undefined) d.hist = [...(d.hist ?? []), { rev: d.rev ?? 1, text: d.text }].slice(-4);
  d.text = text; d.rev = rev; d.title = firstLine(text) || d.title;
}
const firstLine = (t: string): string => (t.split("\n").find((l) => l.trim()) ?? "").trim().slice(0, 60);
function withTitleSuffix(t: string, suffix: string): string { const [h, ...rest] = t.split("\n"); return [h + suffix, ...rest].join("\n"); }

/** FNV-1a (32 bits, 8 hex digits) of a text's UTF-8 bytes: note/edit's "bsum", the text its ops are against. */
export function textSum(t: string): string {
  let h = 0x811c9dc5;
  for (const b of Buffer.from(t, "utf8")) h = Math.imul(h ^ b, 16777619) >>> 0;
  return h.toString(16).padStart(8, "0");
}

/** [[at, del, ins], …]: offsets in UTF-8 bytes, at ascending, not overlapping; null if it isn't that. */
export function parseOps(x: unknown): Op[] | null {
  if (!Array.isArray(x) || x.length === 0 || x.length > 64) return null;
  const ops: Op[] = [];
  for (const o of x) {
    if (!Array.isArray(o) || o.length !== 3) return null;
    const [at, del, ins] = o;
    if (!Number.isInteger(at) || !Number.isInteger(del) || at < 0 || del < 0 || typeof ins !== "string" || ins.length > 3000) return null;
    if (ops.length && at < ops[ops.length - 1][0] + ops[ops.length - 1][1]) return null;
    ops.push([at, del, ins]);
  }
  return ops;
}
/** The text with the ops applied (each against the base text), or null when one falls outside it or splits a character. */
export function applyOps(text: string, ops: Op[]): string | null {
  const b = Buffer.from(text, "utf8"), parts: Buffer[] = [];
  const cont = (i: number): boolean => i < b.length && (b[i] & 0xc0) === 0x80;
  let pos = 0;
  for (const [at, del, ins] of ops) {
    if (at < pos || at + del > b.length || cont(at) || cont(at + del)) return null;
    parts.push(b.subarray(pos, at), Buffer.from(ins, "utf8"));
    pos = at + del;
  }
  parts.push(b.subarray(pos));
  return Buffer.concat(parts).toString("utf8");
}
/** TEXT_CHUNK bytes of the text from a byte offset, never splitting a character: {text, from, total, more?}. */
export function chunk(text: string, from: number): { text: string; from: number; total: number; more?: true } {
  const b = Buffer.from(text, "utf8");
  let start = Math.max(0, Math.min(from, b.length));
  while (start < b.length && (b[start] & 0xc0) === 0x80) start++;
  let end = Math.min(b.length, start + TEXT_CHUNK);
  while (end < b.length && (b[end] & 0xc0) === 0x80) end--;
  return { text: b.subarray(start, end).toString("utf8"), from: start, total: b.length, ...(end < b.length ? { more: true as const } : {}) };
}
