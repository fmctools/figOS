// The Notes example host: it serves the device app "notes" and puts what you note on the
// device (a chip, dictated text, a voice note) into Apple Notes, in a "figOS" folder, or into a folder of Markdown files.
// A note made while this Mac is away waits on the device and lands once, however often it's sent (README.md):
//   - a note is on disk here (a spool, flushed) before the device is told it arrived;
//   - done.json records every note this host made, so a resend or a restart never makes a second one;
//   - it never edits or deletes a note it didn't make; voice notes are transcribed on this Mac or left to "transcribe".
//
//   node notes.ts pair [HOST:PORT]     pair with a device in pairing mode (compare the code, then y)
//   node notes.ts                      serve (in the foreground; Ctrl-C stops it); nothing is installed to start at login
//   node notes.ts devices | forget ID
//   node notes.ts transcribe           transcribe the voice notes saved as "transcribe later" and update them
//   options (remembered): --backend apple|markdown; --folder NAME (Apple Notes, default figOS);
//                         --dir PATH (Markdown, default ~/Documents/figOS Notes)
import { existsSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { homedir } from "node:os";
import { join, resolve } from "node:path";
import { createInterface } from "node:readline/promises";
import { Host } from "../../js/src/index.ts";
import { loadConfig, Notes, saveConfig } from "./notes-host.ts";
import { tilde, untilde } from "./files.ts";
import { findTranscriber } from "./transcribe.ts";
import { findCleaner } from "./clean.ts";

// FIGOS_NOTES_APP_ID / FIGOS_NOTES_PORT: a second, test host beside the real one (its own key, pairings and data folder)
const APP_ID = process.env.FIGOS_NOTES_APP_ID || "dev.figos.example.notes";
const args = process.argv.slice(2);
const opt = (name: string): string | undefined => { const i = args.indexOf(name); return i >= 0 ? args.splice(i, 2)[1] : undefined; };
const backendOpt = opt("--backend"), folderOpt = opt("--folder"), dirOpt = opt("--dir");
const [cmd, arg] = args;

if (cmd && !["pair", "devices", "forget", "transcribe"].includes(cmd)) {
  console.error("usage: node notes.ts [pair [HOST:PORT] | devices | forget ID | transcribe] [--backend apple|markdown] [--folder NAME] [--dir PATH]");
  process.exit(2);
}

const host = await Host.open({ appId: APP_ID, name: process.env.FIGOS_NOTES_NAME || "Notes host", log: (l) => console.log(`[link] ${l}`),
  ...(Number(process.env.FIGOS_NOTES_PORT) ? { port: Number(process.env.FIGOS_NOTES_PORT) } : {}) });
const dataDir = join(homedir(), "Library", "Application Support", "figos-link", APP_ID);

// the back end: what's on the command line, remembered for the next start (notes.json in the data dir, 0600)
const config = loadConfig(dataDir);
if (backendOpt) {
  if (backendOpt !== "apple" && backendOpt !== "markdown") { console.error("--backend apple or markdown"); process.exit(2); }
  config.backend = backendOpt;
}
if (folderOpt !== undefined) { if (!folderOpt.trim()) { console.error("--folder NAME"); process.exit(2); } config.folder = folderOpt.trim(); }
if (dirOpt !== undefined) config.dir = resolve(untilde(dirOpt));
if (backendOpt || folderOpt !== undefined || dirOpt !== undefined) saveConfig(dataDir, config);

if (cmd === "devices") {
  for (const w of host.devices()) console.log(`${w.id}  ${w.name}  key ${w.fingerprint}  paired ${w.pairedAt.slice(0, 10)}`);
  if (!host.devices().length) console.log("no paired device: node notes.ts pair");
  process.exit(0);
}
if (cmd === "forget") {
  if (!arg) { console.error("node notes.ts forget ID (from devices)"); process.exit(2); }
  await host.forgetDevice(arg);
  console.log(`forgot ${arg}`);
  process.exit(0);
}

// one host at a time on this data dir: two would write over each other's records
const lock = join(dataDir, "serve.lock");
const alive = (pid: number): boolean => { try { process.kill(pid, 0); return true; } catch (e) { return (e as NodeJS.ErrnoException).code === "EPERM"; } };
if (existsSync(lock)) {
  const pid = Number(readFileSync(lock, "utf8"));
  if (pid && pid !== process.pid && alive(pid)) {
    console.error(`the Notes host is running already (pid ${pid}): stop it first${cmd === "transcribe" ? " (it transcribes what it can when it starts)" : ""}`);
    process.exit(1);
  }
}
writeFileSync(lock, String(process.pid), { mode: 0o600 });
const unlock = (): void => { try { if (readFileSync(lock, "utf8") === String(process.pid)) rmSync(lock); } catch { /* gone */ } };
process.on("exit", unlock);

const transcriber = findTranscriber({ log: (l) => console.log(`[notes] ${l}`), server: !cmd || cmd === "pair" });
// transcripts cleaned and titled on this Mac (Apple Intelligence, kept running), else by rules (clean.ts)
const cleaner = cmd === "transcribe" || !cmd || cmd === "pair" ? await findCleaner({ binDir: join(dataDir, "bin"), log: (l) => console.log(`[notes] ${l}`) }) : null;
const notes = new Notes({ host, dataDir, config, transcriber, cleaner });

if (cmd === "transcribe") {
  if (!transcriber) {
    console.log("No transcriber on this Mac: install WhisperKit (brew install whisperkit-cli) with a model in " +
      `${tilde(join(homedir(), "Documents", "huggingface", "models", "argmaxinc", "whisperkit-coreml", "openai_whisper-base"))} (or $FIGOS_WHISPER_MODEL), ` +
      "or whisper.cpp with $FIGOS_WHISPER_CPP_MODEL.");
  }
  const r = await notes.transcribeLater();
  console.log(`transcribed ${r.done}; ${r.left} still to transcribe later`);
  console.log("the device hears about it the next time the host serves it (node notes.ts)");
  transcriber?.close?.(); cleaner?.close?.();
  process.exit(0);
}

notes.serve();
await host.start();

if (cmd === "pair") {
  const rl = createInterface({ input: process.stdin, output: process.stdout });
  try {
    const w = await host.pair({
      address: arg,
      onCode: async (code, device) => (await rl.question(`${device.name} (key ${device.fingerprint}) shows ${code}? Same code on the device? [y/N] `)).trim().toLowerCase() === "y",
    });
    console.log(`paired with ${w.name}${w.granted.includes("notes") ? "" : ": switch Notes on for this host on the device (Settings › Connected devices)"}`);
  } catch (e) { console.error(`not paired: ${(e as Error).message}`); }
  rl.close();
}

notes.start();
// warm now, so the first dictation is as quick as the next: the Whisper server loads its model, Apple's helper starts
void transcriber?.warm?.();
void cleaner?.warm?.();
if (transcriber) void notes.transcribeLater().catch((e) => console.log(`[notes] transcribe later: ${(e as Error).message}`));
console.log(`Notes host: notes go to ${notes.backend.where}; transcription ${transcriber ? `with ${transcriber.name}` : "off (voice notes are saved to transcribe later)"}; ` +
  `clean-up ${cleaner ? cleaner.name : "off"}; ` +
  `${notes.pending()} waiting; serving on port ${host.port}`);
for (const w of host.devices()) console.log(`  ${w.name} (${w.id})${w.granted.includes("notes") ? "" : ": Notes not switched on for this host on the device"}`);
if (!host.devices().length) console.log("  no paired device yet: node notes.ts pair");
for (const sig of ["SIGINT", "SIGTERM", "SIGHUP"] as const) process.on(sig, () => { notes.stop(); transcriber?.close?.(); cleaner?.close?.(); void host.close().then(() => process.exit(0)); });
