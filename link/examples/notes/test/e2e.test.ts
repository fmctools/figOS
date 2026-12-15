// End to end: the Notes host on the library's Host, the TypeScript device over TCP, a fake osascript. A note lands
// once (a resend after a dropped session, after the library lost its record, after a restart between making the note
// and clearing the spool), note/saved goes back, the not-authorized error shows on the device and clears, voice notes,
// and the Markdown back end.
import { afterEach, test } from "node:test";
import assert from "node:assert/strict";
import { cpSync, existsSync, mkdirSync, readFileSync, readdirSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { LATER_MARK, noteHtml } from "../backends.ts";
import { cleanup, device, E, FakeNotes, notesHost, sleep, tmp, until } from "./helpers.ts";

afterEach(cleanup);

const S = 0x2468ace0;

/** A small WAV with the header the device writes (IMA ADPCM, 16 kHz mono, block align 256) and silent blocks. */
function deviceWav(blocks: number): Uint8Array {
  const data = blocks * 256, b = Buffer.alloc(60 + data);
  b.write("RIFF", 0); b.writeUInt32LE(52 + data, 4); b.write("WAVE", 8);
  b.write("fmt ", 12); b.writeUInt32LE(20, 16); b.writeUInt16LE(0x11, 20); b.writeUInt16LE(1, 22); b.writeUInt32LE(16000, 24);
  b.writeUInt32LE(8110, 28); b.writeUInt16LE(256, 32); b.writeUInt16LE(4, 34); b.writeUInt16LE(2, 36); b.writeUInt16LE(505, 38);
  b.write("fact", 40); b.writeUInt32LE(4, 44); b.writeUInt32LE(blocks * 505, 48);
  b.write("data", 52); b.writeUInt32LE(data, 56);
  return new Uint8Array(b);
}

test("a note lands once: resends, a lost record, a restart; note/saved goes back; status", async () => {
  const fake = new FakeNotes();
  let spoolCopy = "";
  const h = await notesHost({ notes: { osascript: fake.run } });
  fake.onCreate = () => { spoolCopy = tmp("spool-"); cpSync(join(h.dataDir, "inbox"), spoolCopy, { recursive: true }); };
  let d = await device(h.host.port, h.wkey, h.host.pub);
  assert.deepEqual(d.hello.serves, [{ id: "notes", caps: ["notes.apple", "notes.edit", "notes.dictate.live"], v: 2 }]);
  await until(() => d.statuses().length >= 1, 2000, "the status on connect");
  assert.deepEqual(d.statuses()[0], { backend: "apple", where: "Apple Notes › figOS", folder: "figOS", transcriber: null, cleaner: "rules", needs: null,
    chips: ["Call back", "Buy groceries", "Idea for later", "Follow up", "Remember this"], pending: 0 });

  d.add(S, 1, { id: "n1", text: "Buy milk", at: 1792392233, src: "chip" });
  await until(() => d.acks().length === 1);
  assert.deepEqual(d.acks()[0], { id: 1, ref: E.OK, stream: S });
  await until(() => d.queued().length === 1, 4000, "note/saved");
  assert.deepEqual(fake.creates(), [["create", "figOS", "<div>Buy milk</div>"]]);
  assert.deepEqual(d.queued()[0].body, { id: "n1", title: "Buy milk", text: "Buy milk", rev: 1, where: "Apple Notes › figOS" });
  assert.equal(d.queued()[0].path, "note/saved");
  assert.ok(d.queued()[0].left > 6 * 86400 && d.queued()[0].left <= 7 * 86400);
  const done = JSON.parse(readFileSync(join(h.dataDir, "done.json"), "utf8"));
  assert.deepEqual(Object.entries(done).filter(([k]) => k !== "_handled").map(([, x]) => x).map((x: any) => [x.backend, x.ref, x.title, x.later, x.notified]), [["apple", "x-coredata://FAKE/ICNote/p1", "Buy milk", false, true]]);
  assert.deepEqual(readdirSync(join(h.dataDir, "inbox")), []);
  assert.ok(h.lines.includes(`saved "Buy milk" to Apple Notes › figOS (from figOS-DUR)`), h.lines.join("\n"));
  assert.deepEqual(await d.request("status"), { status: E.OK, body: { ...d.statuses()[0], pending: 0 } });

  // the ACK was lost and the session dropped: the device sends it again (the library drops it: acked, not delivered)
  d.close();
  d = await device(h.host.port, h.wkey, h.host.pub);
  d.add(S, 1, { id: "n1", text: "Buy milk", at: 1792392233, src: "chip" });
  await until(() => d.acks().length === 1);
  await sleep(100);
  assert.equal(fake.creates().length, 1);
  d.close();
  await h.close();

  // a crash before the library recorded it: it's handed to the host again; done.json keeps it from landing twice
  const dur = JSON.parse(readFileSync(join(h.dataDir, "durable.json"), "utf8"));
  for (const apps of Object.values(dur.rx) as any[]) apps.notes.H = 0;
  writeFileSync(join(h.dataDir, "durable.json"), JSON.stringify(dur));
  // and a crash after making the note, before clearing its spool entry: the entry is back on disk
  cpSync(spoolCopy, join(h.dataDir, "inbox"), { recursive: true });
  assert.equal(readdirSync(join(h.dataDir, "inbox")).length, 1);
  const h2 = await notesHost({ dataDir: h.dataDir, wkey: h.wkey, notes: { osascript: fake.run } });
  await until(() => readdirSync(join(h.dataDir, "inbox")).length === 0, 2000, "the spool entry cleared");
  d = await device(h2.host.port, h2.wkey, h2.host.pub);
  d.add(S, 1, { id: "n1", text: "Buy milk", at: 1792392233, src: "chip" });
  d.add(S, 2, { id: "n2", text: "Call <Ana> & Bo", at: 0, src: "text" });
  await until(() => d.acks().length === 2);
  await until(() => fake.creates().length === 2, 2000, "the second note");
  await h2.notes.idle();
  assert.deepEqual(fake.creates().map((c) => c[2]), ["<div>Buy milk</div>", "<div>Call &lt;Ana&gt; &amp; Bo</div>"]);
  // what's wrong with a message: refused for good with a code, never retried
  d.add(S, 3, "{not json");
  d.add(S, 4, { id: "n4", text: "x" }, "note/delete");
  d.add(S, 5, { id: "n5", text: "" });
  await until(() => d.acks().length === 5);
  assert.deepEqual(d.acks().slice(2).map((a) => a.ref), [E.REMOTE, E.UNKNOWN_PATH, E.REMOTE]);
  assert.equal(fake.creates().length, 2);
  d.close();
  await h2.close();
});

test("not authorized: the device is told what to switch on; the note lands once it's on", async () => {
  const fake = new FakeNotes();
  fake.mode = "deny";
  const opened: string[] = [];
  const h = await notesHost({ notes: { osascript: fake.run, openSettings: async (p) => { opened.push(p); } } });
  const d = await device(h.host.port, h.wkey, h.host.pub);
  d.add(S, 1, { id: "a", text: "Idea for later", at: 0, src: "chip" });
  await until(() => d.acks().length === 1);                       // on disk here: acknowledged, whatever Notes says
  await until(() => d.statuses().some((s) => s.needs), 2000, "needs");
  const st = d.statuses().at(-1);
  assert.deepEqual(st.needs, { pane: "automation", app: "Terminal", message: "Switch on Notes under Terminal in Privacy & Security › Automation." });
  assert.equal(st.pending, 1);
  assert.deepEqual(await d.request("settings", { pane: "automation" }), { status: E.OK, body: {} });
  assert.deepEqual(opened, ["automation"]);
  assert.equal((await d.request("settings", { pane: "camera" })).status, E.REMOTE);
  assert.equal((await d.request("nope")).status, E.UNKNOWN_PATH);
  const tries = fake.calls.length;
  await sleep(400);
  assert.ok(fake.calls.length > tries, "retried every authRetryMs");
  assert.equal(fake.notes.size, 0);
  // switched on: the next retry (or a status request) makes it, once; needs clears, pending goes to 0
  fake.mode = "ok";
  const r = await d.request("status");
  assert.equal(r.status, E.OK);
  await until(() => fake.notes.size === 1, 2000, "the note");
  await until(() => d.statuses().at(-1).needs === null && d.statuses().at(-1).pending === 0, 2000, "needs cleared");
  await until(() => d.queued().length === 1);
  assert.equal(d.queued()[0].body.title, "Idea for later");
  await sleep(300);
  assert.equal(fake.notes.size, 1);
  // another failure: retried with backoff, the entry stays, nothing after it goes first
  fake.mode = "fail";
  d.add(S, 2, { id: "b", text: "first", at: 0 });
  d.add(S, 3, { id: "c", text: "second", at: 0 });
  await until(() => d.acks().length === 3);
  await sleep(250);
  assert.equal(readdirSync(join(h.dataDir, "inbox")).length, 2);
  fake.mode = "ok";
  await until(() => fake.notes.size === 3, 3000, "both, after the backoff");
  assert.deepEqual([...fake.notes.values()].slice(1), ["<div>first</div>", "<div>second</div>"]);
  d.close();
  await h.close();
});

test("a voice note: transcribed, or saved to transcribe later and updated by `transcribe`", async () => {
  const fake = new FakeNotes();
  let say: string | Error = "Buy milk tomorrow";
  const transcriber = { name: "whisperkit" as const, transcribe: async () => { if (say instanceof Error) throw say; return say; } };
  const h = await notesHost({ notes: { osascript: fake.run, transcriber } });
  const d = await device(h.host.port, h.wkey, h.host.pub);
  await until(() => d.statuses().length >= 1);
  assert.equal(d.statuses()[0].transcriber, "whisperkit");
  const wav = deviceWav(40);
  d.file(S, 1, wav, { id: "v1", at: 1792392233, ms: 7200, rate: 16000, codec: "ima-adpcm" });
  await until(() => d.queued().length === 1, 4000, "note/saved");
  assert.deepEqual(fake.creates()[0], ["create", "figOS", noteHtml(["Buy milk tomorrow."])]);
  assert.deepEqual(d.queued()[0].body, { id: "v1", title: "Buy milk tomorrow", text: "Buy milk tomorrow.", rev: 1, where: "Apple Notes › figOS" });
  const kept = readdirSync(join(h.dataDir, "voice"));
  assert.equal(kept.length, 1);
  assert.deepEqual(new Uint8Array(readFileSync(join(h.dataDir, "voice", kept[0]))), wav);
  assert.deepEqual(readdirSync(join(h.dataDir, "audio")), []);
  // the transcriber fails: the note says "transcribe later", nothing is lost
  say = new Error("whisperkit-cli exited 1");
  d.file(S, 2, deviceWav(20), { id: "v2", at: 1792392300, ms: 2600, rate: 16000, codec: "ima-adpcm" });
  await until(() => d.queued().length === 2, 4000, "note/saved");
  const body = fake.creates()[1][2];
  assert.match(body, /^<div>Voice note, 3 s, from figOS-DUR\.<\/div><div>Transcribe later: the audio is in .*voice\/\d+\.wav\.<\/div>$/);
  const { text: laterText, ...rest } = d.queued()[1].body;
  assert.deepEqual(rest, { id: "v2", title: "Voice note, 3 s, from figOS-DUR", rev: 1, where: "Apple Notes › figOS", later: true });
  assert.match(laterText, /^Voice note, 3 s, from figOS-DUR\.\nTranscribe later: the audio is in .*\.wav\.$/);
  // a WAV that isn't one: refused (REMOTE), not retried
  d.file(S, 3, new Uint8Array(100), { id: "v3", ms: 1 });
  await until(() => d.acks().length === 3);
  assert.equal(d.acks()[2].ref, E.REMOTE);
  // later, with a transcriber that works: only that note, by its id
  say = "Call the dentist";
  const r = await h.notes.transcribeLater();
  assert.deepEqual(r, { done: 1, left: 0 });
  const upd = fake.calls.filter((c) => c.argv[0] === "update");
  assert.equal(upd.length, 1);
  assert.equal(upd[0].argv[1], "x-coredata://FAKE/ICNote/p2");
  assert.equal(upd[0].argv[2], noteHtml(["Call the dentist."]));
  assert.equal(upd[0].argv[3], LATER_MARK);
  await until(() => d.queued().length === 3);
  assert.deepEqual(d.queued()[2].body, { id: "v2", title: "Call the dentist", text: "Call the dentist.", rev: 2, where: "Apple Notes › figOS" });
  assert.deepEqual(await h.notes.transcribeLater(), { done: 0, left: 0 });
  d.close();
  await h.close();
});

test("the Markdown back end writes the files it should", async () => {
  const dir = join(tmp("mdh-"), "figOS Notes");
  const h = await notesHost({ config: { backend: "markdown", dir }, notes: { transcriber: { name: "whisperkit", transcribe: async () => "Pick up the parcel" } } });
  const d = await device(h.host.port, h.wkey, h.host.pub);
  assert.deepEqual(d.hello.serves[0].caps, ["notes.markdown", "notes.edit", "notes.dictate.live"]);
  await until(() => d.statuses().length >= 1);
  assert.equal(d.statuses()[0].backend, "markdown");
  assert.equal(d.statuses()[0].folder, "figOS Notes");
  d.add(S, 1, { id: "m1", text: "Buy milk\nand bread", at: 1792392233, src: "text" });
  d.add(S, 2, { id: "m1", text: "Buy milk\nand bread", at: 1792392233, src: "text" });   // a second note, same title
  d.file(S, 3, deviceWav(10), { id: "m3", at: 1792392233, ms: 1300, rate: 16000, codec: "ima-adpcm" });
  await until(() => d.queued().length === 3, 4000, "three note/saved");
  const files = readdirSync(dir).sort();
  const { stamp } = await import("../backends.ts");
  const t = stamp(1792392233);
  assert.deepEqual(files, [`${t} Buy milk 2.md`, `${t} Buy milk.md`, `${t} Pick up the parcel.md`, "audio"]);
  assert.equal(readFileSync(join(dir, `${t} Buy milk.md`), "utf8"), "Buy milk\nand bread\n");
  assert.equal(readFileSync(join(dir, `${t} Pick up the parcel.md`), "utf8"), "Pick up the parcel.\n\nVoice note, 1 s, from figOS-DUR: [the audio](audio/m3.wav).\n");
  assert.ok(existsSync(join(dir, "audio", "m3.wav")));
  assert.deepEqual(readdirSync(join(h.dataDir, "voice")), []);     // the folder keeps the audio
  assert.equal(d.queued()[0].body.where, d.statuses()[0].where);
  d.close();
  await h.close();
  rmSync(dir, { recursive: true, force: true });
  mkdirSync(dir);
});
