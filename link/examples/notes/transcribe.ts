// Voice notes to text, on this Mac only (nothing leaves it): WhisperKit with a model on disk, else whisper.cpp with a
// model you name, else none (the note is saved as "transcribe later").
//
// WhisperKit runs as a warm server (`whisperkit-cli serve`, started with the host, on localhost:$FIGOS_WHISPER_PORT,
// default 50071): the model is loaded once, so a clip costs about 0.1–0.3 s instead of a cold start each time (0.6 s
// with the model in the OS's cache, 15–25 s after a restart). The host restarts it if it dies, and uses the CLI for a
// clip only while the server isn't ready. A server already answering on that port (one left by an earlier host, or
// another program's, with FIGOS_WHISPER_PORT set to its port) is used as it is.
import { spawn, type ChildProcess } from "node:child_process";
import { accessSync, constants, existsSync, mkdtempSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { homedir, tmpdir } from "node:os";
import { delimiter, join } from "node:path";

export interface Transcriber {
  name: "whisperkit" | "whisper.cpp";
  /** The text of a WAV file ("" when there's no speech in it). `prompt`: text the speech probably follows (the note's
   *  words before the cursor), so names and terms in it are heard right. */
  transcribe(wav: string, o?: { prompt?: string }): Promise<string>;
  /** Starts (and warms) what it needs, if anything; resolves when it's ready or has given up. */
  warm?(): Promise<void>;
  /** "server" while the warm server answers, else "cli". */
  mode?(): string;
  close?(): void;
}

/** A program on PATH (and Homebrew's folders, which a Finder-started Terminal may not have yet). */
export function which(cmd: string): string | null {
  const dirs = [...(process.env.PATH ?? "").split(delimiter), "/opt/homebrew/bin", "/usr/local/bin"];
  for (const d of dirs) {
    if (!d) continue;
    const p = join(d, cmd);
    try { accessSync(p, constants.X_OK); if (statSync(p).isFile()) return p; } catch { /* not there */ }
  }
  return null;
}

function run(bin: string, args: string[], timeoutMs: number, input?: Uint8Array): Promise<Buffer> {
  return new Promise((resolve, reject) => {
    // HF_HUB_OFFLINE: never fetch anything (the model is on disk; the tokenizer too, next to where it came from)
    const p = spawn(bin, args, { stdio: [input ? "pipe" : "ignore", "pipe", "pipe"], timeout: timeoutMs, env: { ...process.env, HF_HUB_OFFLINE: "1" } });
    const out: Buffer[] = [];
    let err = "";
    p.stdout!.on("data", (d: Buffer) => { out.push(d); });
    p.stderr!.on("data", (d) => { err += d; });
    p.on("error", reject);
    p.on("close", (code, sig) => (code === 0 ? resolve(Buffer.concat(out)) : reject(new Error(`${bin.split("/").pop()} ${sig ? `stopped (${sig})` : `exited ${code}`}: ${err.trim().split("\n").pop() ?? ""}`))));
    if (input) p.stdin!.end(input);
  });
}

const PAD_ARGS = ["-af", "adelay=500:all=1,apad=pad_dur=1", "-ac", "1", "-ar", "16000", "-c:a", "pcm_s16le", "-f", "wav"];

/** The clip as 16 kHz mono PCM, with 0.5 s of silence before and 1 s after: Whisper returns nothing for very short clips. */
export async function padToWav(input: string, output: string): Promise<void> {
  const ffmpeg = which("ffmpeg");
  if (!ffmpeg) throw new Error("ffmpeg isn't installed (brew install ffmpeg)");
  await run(ffmpeg, ["-nostdin", "-loglevel", "error", "-y", "-i", input, ...PAD_ARGS, output], 30_000);
}
/** The same, in memory (no files): the padded WAV's bytes. */
export async function padWav(input: Uint8Array): Promise<Buffer> {
  const ffmpeg = which("ffmpeg");
  if (!ffmpeg) throw new Error("ffmpeg isn't installed (brew install ffmpeg)");
  return run(ffmpeg, ["-nostdin", "-loglevel", "error", "-i", "pipe:0", ...PAD_ARGS, "pipe:1"], 30_000, input);
}

/** Whisper's tags for what isn't speech ([BLANK_AUDIO], (music), *beep*) are never part of a note. */
export const cleanTranscript = (t: string): string =>
  t.replace(/<\|[^|]*\|>/g, " ").replace(/\[[^\]]*\]|\([^)]*\)|\*[^*]*\*/g, " ").replace(/\s+/g, " ").trim();

export const DEFAULT_WHISPERKIT_MODEL = join(homedir(), "Documents", "huggingface", "models", "argmaxinc", "whisperkit-coreml", "openai_whisper-base");
export const DEFAULT_WHISPER_PORT = 50071;      // whisperkit-cli's default is 50060

/** The whisperkit-cli command line for a padded clip (never downloads: --model-path is a folder on disk). */
export function whisperkitArgs(wav: string, model: string, language = process.env.FIGOS_WHISPER_LANG, prompt?: string): string[] {
  return ["transcribe", "--audio-path", wav, "--model-path", model, "--without-timestamps", "--skip-special-tokens",
    ...(language ? ["--language", language] : []), ...(prompt ? ["--prompt", prompt] : [])];
}

/** What Whisper is given as the text before the speech: the note's last words, at most 200 characters, whole words. */
export function promptFrom(before: string): string {
  const t = before.replace(/\s+/g, " ").trim();
  if (t.length <= 200) return t;
  const cut = t.slice(-200);
  const sp = cut.indexOf(" ");
  return (sp >= 0 ? cut.slice(sp + 1) : cut).trim();
}

/** One second of 16 kHz mono silence as a WAV: what warms the server (its first clip loads the model). */
export function silenceWav(seconds = 1): Buffer {
  const n = Math.round(16000 * seconds), b = Buffer.alloc(44 + n * 2);
  b.write("RIFF", 0); b.writeUInt32LE(36 + n * 2, 4); b.write("WAVE", 8); b.write("fmt ", 12);
  b.writeUInt32LE(16, 16); b.writeUInt16LE(1, 20); b.writeUInt16LE(1, 22); b.writeUInt32LE(16000, 24);
  b.writeUInt32LE(32000, 28); b.writeUInt16LE(2, 32); b.writeUInt16LE(16, 34); b.write("data", 36); b.writeUInt32LE(n * 2, 40);
  return b;
}

/** `whisperkit-cli serve`, kept warm: started once, warmed with a second of silence, restarted when it dies. */
export class WhisperServer {
  readonly port: number;
  private child: ChildProcess | null = null;
  private ready = false;
  private starting: Promise<void> | null = null;
  private stopped = false;
  private restarts = 0;
  private gaveUp = false;
  private bin: string;
  private model: string;
  private log: (l: string) => void;
  constructor(bin: string, model: string, o: { port?: number; log?: (l: string) => void } = {}) {
    this.bin = bin; this.model = model;
    this.port = o.port ?? DEFAULT_WHISPER_PORT;
    this.log = o.log ?? (() => {});
  }
  get isReady(): boolean { return this.ready; }

  /** Posts a WAV; the text, or throws (not listening, an error status, too slow). */
  async post(wav: Uint8Array, o: { prompt?: string; timeoutMs?: number } = {}): Promise<string> {
    const form = new FormData();
    form.append("file", new Blob([wav], { type: "audio/wav" }), "clip.wav");
    form.append("model", "base");
    const lang = process.env.FIGOS_WHISPER_LANG;
    if (lang) form.append("language", lang);
    if (o.prompt) form.append("prompt", o.prompt);
    const res = await fetch(`http://localhost:${this.port}/v1/audio/transcriptions`, { method: "POST", body: form, signal: AbortSignal.timeout(o.timeoutMs ?? 20_000) });
    if (!res.ok) throw new Error(`whisper server: HTTP ${res.status}`);
    const j = (await res.json()) as { text?: string; segments?: { text: string }[] };
    return j.text ?? j.segments?.map((s) => s.text).join("") ?? "";
  }

  /** Started (or found already answering) and warm. Resolves when ready, or when it gave up (then the CLI is used). */
  start(): Promise<void> {
    if (this.ready || this.gaveUp || this.stopped) return Promise.resolve();
    return (this.starting ??= this.boot().finally(() => { this.starting = null; }));
  }

  private async boot(): Promise<void> {
    const t0 = Date.now();
    // one already answering on the port (an earlier host's, or a hub's): used as it is
    try { await this.post(silenceWav(), { timeoutMs: 30_000 }); this.ready = true; this.log(`whisper server on port ${this.port}: already running, warm`); return; } catch { /* not there */ }
    if (!this.child) this.spawnChild();
    for (let i = 0; i < 120 && !this.stopped && this.child; i++) {
      try { await this.post(silenceWav(), { timeoutMs: 60_000 }); this.ready = true; this.restarts = 0; this.log(`whisper server on port ${this.port}: warm in ${((Date.now() - t0) / 1000).toFixed(1)} s`); return; }
      catch { await new Promise((r) => setTimeout(r, 500)); }
    }
    if (!this.ready) this.log(`whisper server on port ${this.port} didn't come up: clips go through whisperkit-cli`);
  }

  private spawnChild(): void {
    const c = spawn(this.bin, ["serve", "--model-path", this.model, "--port", String(this.port)],
      { stdio: ["ignore", "ignore", "pipe"], env: { ...process.env, HF_HUB_OFFLINE: "1" } });
    this.child = c;
    c.stderr!.resume();                                   // read and dropped: a full pipe would stop it mid-write
    c.unref();
    c.on("error", (e) => { this.log(`whisperkit-cli serve didn't start (${(e as NodeJS.ErrnoException).code ?? e.message})`); this.gaveUp = true; this.child = null; this.ready = false; });
    c.on("exit", (code, sig) => {
      if (this.child !== c) return;
      this.child = null; this.ready = false;
      if (this.stopped || this.gaveUp) return;
      const wait = Math.min(60_000, 3000 * 2 ** this.restarts++);
      this.log(`whisper server exited (${sig ?? code}); starting it again in ${Math.round(wait / 1000)} s`);
      setTimeout(() => { void this.start(); }, wait).unref();
    });
  }

  /** A request failed: it may have died; check again in the background. */
  suspect(): void { this.ready = false; void this.start(); }

  close(): void { this.stopped = true; this.ready = false; const c = this.child; this.child = null; c?.kill(); }
}

/** WhisperKit: the warm server when it answers, else the CLI (cold, but always there). */
export function whisperKit(bin: string, model: string, o: { port?: number; log?: (l: string) => void; server?: boolean } = {}): Transcriber {
  const server = o.server === false ? null : new WhisperServer(bin, model, o);
  if (server) process.once("exit", () => server.close());
  const viaCli = async (padded: Uint8Array, prompt?: string): Promise<string> => {
    const dir = mkdtempSync(join(tmpdir(), "figos-notes-"));
    try {
      const p = join(dir, "clip.wav");
      writeFileSync(p, padded);
      return (await run(bin, whisperkitArgs(p, model, undefined, prompt), 120_000)).toString("utf8");
    } finally { rmSync(dir, { recursive: true, force: true }); }
  };
  return {
    name: "whisperkit",
    async transcribe(wav, t = {}) {
      const padded = await padWav(readFileSync(wav));
      if (server?.isReady) {
        try { return cleanTranscript(await server.post(padded, { prompt: t.prompt })); }
        catch (e) { o.log?.(`whisper server: ${(e as Error).message}; this clip through whisperkit-cli`); server.suspect(); }
      } else if (server) void server.start();
      return cleanTranscript(await viaCli(padded, t.prompt));
    },
    warm: () => server?.start() ?? Promise.resolve(),
    mode: () => (server?.isReady ? "server" : "cli"),
    close: () => server?.close(),
  };
}

/** The transcriber this Mac has, or null. */
export function findTranscriber(o: { log?: (l: string) => void; server?: boolean } = {}): Transcriber | null {
  const wk = which("whisperkit-cli");
  const model = process.env.FIGOS_WHISPER_MODEL || DEFAULT_WHISPERKIT_MODEL;
  if (wk && existsSync(join(model, "TextDecoder.mlmodelc"))) {
    const port = Number(process.env.FIGOS_WHISPER_PORT) || DEFAULT_WHISPER_PORT;
    return whisperKit(wk, model, { port, log: o.log, server: o.server ?? process.env.FIGOS_WHISPER_SERVER !== "off" });
  }
  const cpp = which("whisper-cli") ?? which("whisper-cpp");
  const cppModel = process.env.FIGOS_WHISPER_CPP_MODEL;
  if (cpp && cppModel && existsSync(cppModel)) {
    const lang = process.env.FIGOS_WHISPER_LANG || "auto";
    return {
      name: "whisper.cpp",
      async transcribe(wav, t = {}) {
        const dir = mkdtempSync(join(tmpdir(), "figos-notes-"));
        try {
          const padded = join(dir, "clip.wav");
          await padToWav(wav, padded);
          return cleanTranscript((await run(cpp, ["-m", cppModel, "-f", padded, "-l", lang, "-nt", "-np", ...(t.prompt ? ["--prompt", t.prompt] : [])], 120_000)).toString("utf8"));
        } finally { rmSync(dir, { recursive: true, force: true }); }
      },
    };
  }
  return null;
}
