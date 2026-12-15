// The AppleScript the host runs and the arguments it passes: user text only ever in argv (never in the script), escaped
// as HTML, the folder made when missing, an update only by id; and the Markdown back end's names. Nothing runs osascript.
import { test } from "node:test";
import assert from "node:assert/strict";
import { existsSync, readFileSync, readdirSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import {
  appleNotes, CREATE_SCRIPT, escapeHtml, isNotAuthorized, LATER_MARK, linesOf, markdownFolder, NotAuthorized, noteHtml, osascriptArgs,
  safeName, stamp, titleOf, UPDATE_SCRIPT, type Note,
} from "../backends.ts";
import { cleanTranscript, whisperkitArgs } from "../transcribe.ts";
import { FakeNotes, tmp } from "./helpers.ts";

test("the body is escaped HTML, one <div> a line", () => {
  assert.equal(escapeHtml(`<b>"Tom" & 'Jerry'</b>`), "&lt;b&gt;&quot;Tom&quot; &amp; &#39;Jerry&#39;&lt;/b&gt;");
  assert.equal(noteHtml(["Buy milk", "", "and <eggs>"]), "<div>Buy milk</div><div><br></div><div>and &lt;eggs&gt;</div>");
  const voice: Note = { text: "Buy milk tomorrow", at: 0, from: "figOS-6EF4", voice: { seconds: 7, audio: "/x/a.wav", later: false } };
  assert.deepEqual(linesOf(voice), ["Buy milk tomorrow"]);              // version 2: a transcribed note is what was said
  const later: Note = { ...voice, text: "", voice: { ...voice.voice!, later: true } };
  assert.deepEqual(linesOf(later, "~/v/a.wav"), ["Voice note, 7 s, from figOS-6EF4.", `${LATER_MARK} ~/v/a.wav.`]);
  assert.equal(titleOf(later), "Voice note, 7 s, from figOS-6EF4");
  assert.equal(titleOf({ text: "\n  Call   back \nlater", at: 0, from: "x" }), "Call back");
  const long = titleOf({ text: "word ".repeat(30), at: 0, from: "x" });
  assert.ok(long.length <= 60 && long.endsWith("…"));
});

test("the scripts take every value from argv; osascript gets -e lines, then a fixed word, then the values", () => {
  for (const s of [CREATE_SCRIPT, UPDATE_SCRIPT]) {
    assert.match(s, /^on run argv\n/);
    assert.match(s, /end run$/);
    assert.ok(!/do shell script|run script|delete/.test(s), "nothing but making a note and setting its body");
  }
  assert.match(CREATE_SCRIPT, /if not \(exists folder folderName of acc\) then make new folder at acc with properties \{name:folderName\}/);
  assert.match(CREATE_SCRIPT, /make new note at folder folderName of acc with properties \{body:noteBody\}/);
  assert.match(UPDATE_SCRIPT, /set body of note id noteId to noteBody/);
  const a = osascriptArgs("line one\nline two", ["create", "-e evil", "x"]);
  assert.deepEqual(a, ["-e", "line one", "-e", "line two", "create", "-e evil", "x"]);
});

test("Apple Notes: create in the folder, update only by id, not authorized", async () => {
  const fake = new FakeNotes();
  const be = appleNotes("figOS", fake.run);
  assert.equal(be.where, "Apple Notes › figOS");
  const evil = `"; tell application "Finder" to delete every file --\n<script>`;
  const made = await be.create({ text: evil, at: 0, from: "figOS-6EF4" });
  assert.equal(made.ref, "x-coredata://FAKE/ICNote/p1");
  assert.equal(fake.calls[0].script, CREATE_SCRIPT);              // the script never changes with the text
  assert.deepEqual(fake.calls[0].argv, ["create", "figOS", noteHtml(evil.split("\n"))]);
  assert.ok(!fake.calls[0].script.includes("Finder"));
  const n: Note = { text: "Buy milk", at: 0, from: "figOS-6EF4", voice: { seconds: 3, audio: "/a.wav", later: false } };
  assert.equal(await be.addTranscript(made.ref, n), true);
  assert.equal(fake.calls[1].script, UPDATE_SCRIPT);
  assert.deepEqual(fake.calls[1].argv, ["update", made.ref, noteHtml(linesOf(n)), LATER_MARK]);
  assert.equal(await be.addTranscript("x-coredata://FAKE/ICNote/p99", n), false);   // gone: nothing made in its place
  fake.mode = "deny";
  await assert.rejects(be.create({ text: "x", at: 0, from: "d" }), NotAuthorized);
  fake.mode = "fail";
  await assert.rejects(be.create({ text: "x", at: 0, from: "d" }), (e: Error) => !(e instanceof NotAuthorized) && /timed out/.test(e.message));
  assert.ok(isNotAuthorized("execution error: Not authorized to send Apple events to Notes. (-1743)"));
  assert.ok(isNotAuthorized("Notes got an error: (-1744)"));
  assert.ok(!isNotAuthorized("Can't get note id (-1728)"));
});

test("Markdown: one file a note, names made safe and unique, never over a file it didn't make", async () => {
  const dir = tmp("md-");
  writeFileSync(join(dir, `${stamp(1792392233)} Buy milk.md`), "the user's own file\n");
  const be = markdownFolder(dir);
  const a = await be.create({ text: "Buy milk", at: 1792392233, from: "figOS-6EF4" });
  assert.equal(a.ref, join(dir, `${stamp(1792392233)} Buy milk 2.md`));
  assert.equal(readFileSync(join(dir, `${stamp(1792392233)} Buy milk.md`), "utf8"), "the user's own file\n");
  assert.equal(readFileSync(a.ref, "utf8"), "Buy milk\n");
  assert.equal(safeName(`../a/b:c*?"<>|\u0007 d`), "a b c d");
  assert.equal(safeName("..."), "Note");
  assert.match(stamp(1792392233), /^\d{4}-\d\d-\d\d \d{4}$/);
  // a voice note waiting for its transcript, then with it: only the line this host wrote is replaced
  const wav = join(tmp("wav-"), "1.wav");
  writeFileSync(wav, "RIFF....WAVE");
  const later: Note = { text: "", at: 1792392233, from: "figOS-6EF4", voice: { seconds: 2, audio: wav, later: true, name: "n/1" } };
  const v = await be.create(later);
  assert.equal(v.audio, join(dir, "audio", "n-1.wav"));
  assert.equal(readFileSync(v.ref, "utf8"), `Voice note, 2 s, from figOS-6EF4.\n\n${LATER_MARK} [the audio](audio/n-1.wav).\n`);
  writeFileSync(v.ref, readFileSync(v.ref, "utf8") + "\nmy own line\n");
  const done: Note = { ...later, text: "Buy milk", voice: { ...later.voice!, audio: v.audio!, later: false } };
  assert.equal(await be.addTranscript(v.ref, done), true);
  assert.equal(readFileSync(v.ref, "utf8"), "Buy milk\n\nVoice note, 2 s, from figOS-6EF4: [the audio](audio/n-1.wav).\n\nmy own line\n");
  assert.equal(await be.addTranscript(v.ref, done), false);         // already done: left alone
  assert.equal(await be.addTranscript(join(dir, "nope.md"), done), false);
  assert.ok(!existsSync(join(dir, "nope.md")));
  assert.equal(readdirSync(dir).filter((f) => f.includes(".tmp-")).length, 0);
});

test("the whisperkit-cli command line and the transcript's cleanup", () => {
  assert.deepEqual(whisperkitArgs("/t/clip.wav", "/m/openai_whisper-base", undefined),
    ["transcribe", "--audio-path", "/t/clip.wav", "--model-path", "/m/openai_whisper-base", "--without-timestamps", "--skip-special-tokens"]);
  assert.deepEqual(whisperkitArgs("/c.wav", "/m", "pt").slice(-2), ["--language", "pt"]);
  assert.equal(cleanTranscript(" [BLANK_AUDIO]\n Buy milk (music) *beep* tomorrow. <|endoftext|>"), "Buy milk tomorrow.");
});
