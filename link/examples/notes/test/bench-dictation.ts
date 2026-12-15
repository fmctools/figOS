// Dictation timings over a real Link session (the TypeScript device on loopback), with this Mac's WhisperKit server and
// Apple Intelligence: the durable file (today's path) and the live path (note/dictate/audio + note/dictate/live).
// Not a test: run it by hand, `node test/bench-dictation.ts CLIP.aiff…` (any audio; made into the device's WAV).
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { findCleaner } from "../clean.ts";
import { findTranscriber } from "../transcribe.ts";
import { device, FakeNotes, imaWav, notesHost, tmp, until } from "./helpers.ts";

const clips = process.argv.slice(2);
const dir = tmp("bench-");
const transcriber = findTranscriber({ server: true, log: (l) => console.log(`  [${l}]`) });
const cleaner = await findCleaner({ binDir: join(dir, "bin") });
await transcriber?.warm?.(); await cleaner?.warm?.();
const fake = new FakeNotes();
const h = await notesHost({ notes: { osascript: fake.run, transcriber, cleaner, log: (l) => console.log(`  ${l}`) } });
const d = await device(h.host.port, h.wkey, h.host.pub);
const S = 0x2468;
let seq = 1, n = 100;
d.add(S, seq++, { id: "n1", text: "Review\nThe slides are almost done.", at: 1792392233, src: "text" });
await until(() => d.queued().length === 1);
for (const [i, c] of clips.entries()) {
  const wav = join(dir, `c${i}.wav`);
  await imaWav(c, wav);
  const data = new Uint8Array(readFileSync(wav));
  for (let round = 0; round < 2; round++) {
    // the durable file
    const before = d.queued().length;
    let t0 = performance.now();
    d.file(S, seq++, data, { id: "n1", d: `f${i}${round}`, ms: 2000, before: "Review\nThe slides are almost done. ", after: "" }, "note/dictate");
    await until(() => d.queued().length > before, 20_000, "note/dictated");
    const file = performance.now() - t0;
    // the live path: the audio in 3,900-byte live messages, then the request
    t0 = performance.now();
    for (let at = 0; at < data.length; at += 3900) d.msg("note/dictate/audio", new Uint8Array(Buffer.concat([Buffer.from(JSON.stringify({ d: `l${i}${round}`, at }) + "\n"), data.subarray(at, at + 3900)])), n++);
    const r = await d.request("note/dictate/live", { id: "n1", d: `l${i}${round}`, ms: 2000, before: "Review\nThe slides are almost done. ", after: "", bytes: data.length }, 10_000);
    const live = performance.now() - t0;
    console.log(`${c.split("/").pop()} (${Math.round(data.length / 1024)} KB): file → note/dictated ${file.toFixed(0)} ms; live → reply ${live.toFixed(0)} ms: ${JSON.stringify(r.body.text)}`);
  }
}
d.close(); await h.close(); transcriber?.close?.(); cleaner?.close?.();
process.exit(0);
