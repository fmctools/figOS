// Transcription with a real clip: `say` makes "buy milk tomorrow", ffmpeg turns it into the WAV the device sends
// (IMA ADPCM, 16 kHz mono, block align 256), and the host's own path (pad, whisperkit-cli) reads it back. Skipped when
// WhisperKit or its model isn't on this Mac. Nothing is downloaded.
import { test } from "node:test";
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { findTranscriber, which } from "../transcribe.ts";
import { imaWav, tmp } from "./helpers.ts";

const tr = findTranscriber({ server: false });
const why = !which("say") ? "no say" : !which("ffmpeg") ? "no ffmpeg" : !tr ? "no whisperkit-cli or model" : tr.name !== "whisperkit" ? "not whisperkit" : "";

test("a voice note from the device's WAV, transcribed on this Mac", { skip: why || false, timeout: 60_000 }, async () => {
  const dir = tmp("tr-");
  const aiff = join(dir, "x.aiff"), wav = join(dir, "x.wav");
  assert.equal(spawnSync("say", ["-o", aiff, "buy milk tomorrow"]).status, 0);
  await imaWav(aiff, wav);
  const b = readFileSync(wav);
  assert.equal(b.toString("latin1", 0, 4), "RIFF");
  assert.equal(b.readUInt16LE(20), 0x11);          // IMA ADPCM
  assert.equal(b.readUInt16LE(22), 1);             // mono
  assert.equal(b.readUInt32LE(24), 16000);
  assert.equal(b.readUInt16LE(32), 256);           // block align
  const t0 = Date.now();
  const text = await tr!.transcribe(wav);
  assert.match(text.toLowerCase(), /buy milk tomorrow/);
  assert.ok(Date.now() - t0 < 30_000, `took ${Date.now() - t0} ms`);
});

test("the warm Whisper server: started, then each clip through it", { skip: why || false, timeout: 120_000 }, async () => {
  const dir = tmp("trs-");
  const aiff = join(dir, "x.aiff"), wav = join(dir, "x.wav");
  assert.equal(spawnSync("say", ["-o", aiff, "call the dentist on thursday"]).status, 0);
  await imaWav(aiff, wav);
  const port = 50171 + Math.floor(Math.random() * 100);
  const { whisperKit, DEFAULT_WHISPERKIT_MODEL } = await import("../transcribe.ts");
  const s = whisperKit(which("whisperkit-cli")!, process.env.FIGOS_WHISPER_MODEL || DEFAULT_WHISPERKIT_MODEL, { port });
  try {
    await s.warm!();
    assert.equal(s.mode!(), "server");
    const t0 = Date.now();
    assert.match((await s.transcribe(wav)).toLowerCase(), /dentist on thursday/);
    assert.ok(Date.now() - t0 < 3000, `took ${Date.now() - t0} ms`);
  } finally { s.close!(); }
});
