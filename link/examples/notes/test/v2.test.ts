// Notes version 2 (design/round-shell/notes.md): a Quick note cleaned and titled, the list and a note's text for the
// device, edits written back to Apple Notes (only notes this host made; a note changed on the Mac is never overwritten),
// dictation into a note. The host on the library's Host, the TypeScript device over TCP, a fake osascript.
import { afterEach, test } from "node:test";
import assert from "node:assert/strict";
import { noteHtml } from "../backends.ts";
import { rulesCleaner, type Cleaner } from "../clean.ts";
import { readFileSync } from "node:fs";
import { applyOps, chunk, parseOps, textSum } from "../notes-host.ts";
import { cleanup, device, E, FakeNotes, notesHost, plainOf, sleep, until } from "./helpers.ts";

afterEach(cleanup);
const S = 0x13572468;

function wav(blocks: number): Uint8Array {
  const data = blocks * 256, b = Buffer.alloc(60 + data);
  b.write("RIFF", 0); b.writeUInt32LE(52 + data, 4); b.write("WAVE", 8);
  b.write("fmt ", 12); b.writeUInt32LE(20, 16); b.writeUInt16LE(0x11, 20); b.writeUInt16LE(1, 22); b.writeUInt32LE(16000, 24);
  b.writeUInt32LE(8110, 28); b.writeUInt16LE(256, 32); b.writeUInt16LE(4, 34); b.writeUInt16LE(2, 36); b.writeUInt16LE(505, 38);
  b.write("fact", 40); b.writeUInt32LE(4, 44); b.writeUInt32LE(blocks * 505, 48);
  b.write("data", 52); b.writeUInt32LE(data, 56);
  return new Uint8Array(b);
}
const bytes = (s: string, sub: string): number => Buffer.byteLength(s.slice(0, s.indexOf(sub)));

test("ops: UTF-8 offsets, in order, never splitting a character; chunks of a long note", () => {
  const t = "Café at noon\nAsk Ana";
  assert.equal(applyOps(t, [[bytes(t, "noon"), 4, "5 pm"]]), "Café at 5 pm\nAsk Ana");
  assert.equal(applyOps(t, [[0, 0, "x"], [bytes(t, "Ask"), 3, "Tell"]]), "xCafé at noon\nTell Ana");
  assert.equal(applyOps(t, [[4, 1, ""]]), null);                         // inside "é"
  assert.equal(applyOps(t, [[0, 999, ""]]), null);
  assert.equal(parseOps([[5, 0, "a"], [2, 0, "b"]]), null);              // not in order
  assert.equal(parseOps([[0, 0]]), null);
  assert.deepEqual(parseOps([[0, 1, ""]]), [[0, 1, ""]]);
  const long = "é".repeat(2000);                                          // 4,000 bytes
  const a = chunk(long, 0), b = chunk(long, a.from + Buffer.byteLength(a.text));
  assert.equal(a.more, true); assert.equal(b.more, undefined);
  assert.equal(a.text + b.text, long);
  assert.equal(chunk(long, 1).from, 2);                                   // a continuation byte: on to the next character
});

test("a Quick note: transcribed, cleaned and titled on the Mac; note/saved carries the whole text", async () => {
  const fake = new FakeNotes();
  const seen: string[] = [];
  const cleaner: Cleaner = { name: "apple", note: async (raw) => { seen.push(raw); return { text: "The plumber is coming Thursday between 8 and 10. Someone has to be home.", title: "Plumber on Thursday", by: "apple" }; },
    insert: async (raw) => ({ text: raw, by: "apple" }) };
  const raw = "um so the plumber is coming thursday between eight and ten uh someone has to be home";
  const h = await notesHost({ notes: { osascript: fake.run, cleaner, transcriber: { name: "whisperkit", transcribe: async () => raw } } });
  const d = await device(h.host.port, h.wkey, h.host.pub);
  await until(() => d.statuses().length >= 1);
  assert.equal(d.statuses()[0].cleaner, "apple");
  d.file(S, 1, wav(30), { id: "q1", at: 1792392233, ms: 4200, rate: 16000, codec: "ima-adpcm" });
  await until(() => d.queued().length === 1, 4000, "note/saved");
  assert.deepEqual(seen, [raw]);
  assert.deepEqual(fake.creates()[0], ["create", "figOS", noteHtml(["Plumber on Thursday", "The plumber is coming Thursday between 8 and 10. Someone has to be home."])]);
  assert.deepEqual(d.queued()[0].body, { id: "q1", title: "Plumber on Thursday", text: "Plumber on Thursday\nThe plumber is coming Thursday between 8 and 10. Someone has to be home.", rev: 1, where: "Apple Notes › figOS" });
  assert.equal(Object.values(h.notes.made()).find((x) => x.id === "q1")!.raw, raw);   // the transcript before cleaning is kept
  d.close(); await h.close();
});

test("note/list and note/get: this host's notes, the Mac's others read only, long text in chunks", async () => {
  const fake = new FakeNotes();
  fake.notes.set("x-coredata://MAC/1", noteHtml(["Packing list", "Passports, chargers"]));   // made on the Mac, not by this host
  const h = await notesHost({ notes: { osascript: fake.run } });
  const d = await device(h.host.port, h.wkey, h.host.pub);
  d.add(S, 1, { id: "n1", text: "Dentist\nCall before noon", at: 1792392233, src: "text" });
  d.add(S, 2, { id: "n2", text: "Long\n" + "word ".repeat(700), at: 1792392300, src: "text" });
  await until(() => d.queued().length === 2, 4000, "two note/saved");
  assert.equal(d.queued()[1].body.more, true);                            // 5,000 bytes: note/saved has the first chunk
  const l = await d.request("note/list");
  assert.equal(l.status, E.OK);
  const byTitle = Object.fromEntries(l.body.notes.map((n: any) => [n.title, n]));
  assert.deepEqual(Object.keys(byTitle).sort(), ["Dentist", "Long", "Packing list"]);
  assert.equal(byTitle.Dentist.id, "n1"); assert.equal(byTitle.Dentist.rev, 1); assert.equal(byTitle.Dentist.preview, "Call before noon");
  assert.equal(byTitle["Packing list"].ro, true); assert.match(byTitle["Packing list"].id, /^mac:[0-9a-f]{12}$/);
  const g = await d.request("note/get", { id: "n1" });
  assert.deepEqual(g.body, { id: "n1", title: "Dentist", rev: 1, at: 1792392233, text: "Dentist\nCall before noon", from: 0, total: 24 });
  const m = await d.request("note/get", { id: byTitle["Packing list"].id });
  assert.equal(m.body.ro, true); assert.equal(m.body.text, "Packing list\nPassports, chargers");
  let got = "", from = 0;
  for (;;) { const r = await d.request("note/get", { id: "n2", from }); got += r.body.text; if (!r.body.more) break; from = r.body.from + Buffer.byteLength(r.body.text); }
  assert.equal(got, "Long\n" + "word ".repeat(700));
  assert.equal((await d.request("note/get", { id: "nope" })).status, E.REMOTE);
  // an edit on the Mac shows in note/get, as a new revision
  const ref = Object.values(h.notes.made()).find((x) => x.id === "n1")!.ref;
  fake.notes.set(ref, noteHtml(["Dentist", "Call before noon on Friday"]));
  const g2 = await d.request("note/get", { id: "n1" });
  assert.equal(g2.body.rev, 2); assert.equal(g2.body.text, "Dentist\nCall before noon on Friday");
  d.close(); await h.close();
});

test("note/edit: applied and written to Apple Notes once; read-only and unknown notes refused", async () => {
  const fake = new FakeNotes();
  fake.notes.set("x-coredata://MAC/1", noteHtml(["Packing list"]));
  const h = await notesHost({ notes: { osascript: fake.run } });
  const d = await device(h.host.port, h.wkey, h.host.pub);
  const t = "Dentist\nMove the cleaning to Friday at 4. Ask about the card.";
  d.add(S, 1, { id: "n1", text: t, at: 1792392233, src: "text" });
  await until(() => d.queued().length === 1);
  const ref = Object.values(h.notes.made()).find((x) => x.id === "n1")!.ref;
  const edit = { id: "n1", base: 1, rev: 2, ops: [[bytes(t, "Friday at 4"), 11, "Thursday at 5"]] };
  d.add(S, 2, edit, "note/edit");
  await until(() => d.queued().length === 2, 4000, "note/synced");
  assert.deepEqual(d.queued()[1], { path: "note/synced", body: { id: "n1", rev: 2 }, kind: d.queued()[1].kind, left: d.queued()[1].left });
  assert.equal(plainOf(fake.notes.get(ref)!), "Dentist\nMove the cleaning to Thursday at 5. Ask about the card.");
  const sets = fake.calls.filter((c) => c.argv[0] === "set").length;
  // the same edit again (a resend after the ACK was lost): not applied twice
  d.close();
  const d2 = await device(h.host.port, h.wkey, h.host.pub);
  d2.add(S, 2, edit, "note/edit");
  await until(() => d2.acks().length === 1);
  await sleep(150);
  assert.equal(fake.calls.filter((c) => c.argv[0] === "set").length, sets);
  // refused for good: a note made on the Mac, a note that isn't here, ops that aren't ops
  const l = await d2.request("note/list");
  const mac = l.body.notes.find((n: any) => n.ro).id;
  d2.add(S, 3, { id: mac, base: 0, rev: 1, ops: [[0, 0, "x"]] }, "note/edit");
  d2.add(S, 4, { id: "zzz", base: 1, rev: 2, ops: [[0, 0, "x"]] }, "note/edit");
  d2.add(S, 5, { id: "n1", base: 2, rev: 3, ops: "replace all" }, "note/edit");
  await until(() => d2.acks().length === 4);
  assert.deepEqual(d2.acks().slice(1).map((a) => a.ref), [E.REMOTE, E.REMOTE, E.REMOTE]);
  assert.equal(plainOf(fake.notes.get("x-coredata://MAC/1")!), "Packing list");
  d2.close(); await h.close();
});

test("note/edit after the note changed on the Mac: nothing overwritten; the device's version saved as a copy", async () => {
  const fake = new FakeNotes();
  const h = await notesHost({ notes: { osascript: fake.run } });
  const d = await device(h.host.port, h.wkey, h.host.pub);
  const t = "Groceries\nMilk, eggs";
  d.add(S, 1, { id: "g1", text: t, at: 1792392233, src: "text" });
  await until(() => d.queued().length === 1);
  const ref = Object.values(h.notes.made()).find((x) => x.id === "g1")!.ref;
  fake.notes.set(ref, noteHtml(["Groceries", "Milk, eggs, lemons"]));             // edited on the Mac meanwhile
  d.add(S, 2, { id: "g1", base: 1, rev: 2, ops: [[Buffer.byteLength(t), 0, ", bread"]] }, "note/edit");
  await until(() => d.queued().length === 3, 4000, "note/changed and the copy's note/saved");
  assert.equal(plainOf(fake.notes.get(ref)!), "Groceries\nMilk, eggs, lemons");    // the Mac's version stays
  const changed = d.queued().find((q) => q.path === "note/changed")!.body;
  assert.deepEqual([changed.id, changed.rev, changed.text], ["g1", 2, "Groceries\nMilk, eggs, lemons"]);
  const copy = d.queued().find((q) => q.path === "note/saved" && q.body.id !== "g1")!.body;
  assert.equal(copy.text, "Groceries (edited on figOS-DUR)\nMilk, eggs, bread");
  assert.equal(fake.creates().length, 2);
  // the device's next edit names rev 2 too, but its own rev 2 (bsum: its text's fingerprint): never applied to the Mac's
  const mine2 = t + ", bread";
  d.add(S, 4, { id: "g1", base: 2, rev: 3, bsum: textSum(mine2), ops: [[Buffer.byteLength(mine2), 0, ", tea"]] }, "note/edit");
  await until(() => d.queued().filter((q) => q.path === "note/changed").length === 2, 4000, "a second note/changed");
  assert.equal(plainOf(fake.notes.get(ref)!), "Groceries\nMilk, eggs, lemons");
  // with the Mac's own rev 2 and its fingerprint, it applies
  const mac2 = "Groceries\nMilk, eggs, lemons";
  d.add(S, 5, { id: "g1", base: 2, rev: 3, bsum: textSum(mac2), ops: [[Buffer.byteLength(mac2), 0, ", tea"]] }, "note/edit");
  await until(() => d.queued().some((q) => q.path === "note/synced"), 4000, "note/synced");
  assert.equal(plainOf(fake.notes.get(ref)!), "Groceries\nMilk, eggs, lemons, tea");
  // deleted on the Mac: the next edit says so (note/gone) and writes nothing
  fake.notes.delete(ref);
  d.add(S, 6, { id: "g1", base: 3, rev: 4, ops: [[0, 0, "x"]] }, "note/edit");
  await until(() => d.queued().some((q) => q.path === "note/gone"), 4000, "note/gone");
  assert.equal(fake.creates().length, 2);
  d.close(); await h.close();
});

test("note/dictate: transcribed, cleaned to fit the sentence, sent back as note/dictated; the audio isn't kept", async () => {
  const fake = new FakeNotes();
  let say = "uh thursday at five";
  const h = await notesHost({ notes: { osascript: fake.run, cleaner: rulesCleaner, transcriber: { name: "whisperkit", transcribe: async () => say } } });
  const d = await device(h.host.port, h.wkey, h.host.pub);
  d.add(S, 1, { id: "n1", text: "Dentist\nMove the cleaning to Friday at 4.", at: 1792392233, src: "text" });
  await until(() => d.queued().length === 1);
  d.file(S, 2, wav(20), { id: "n1", d: "d1", ms: 1500, before: "Dentist\nMove the cleaning to ", after: ". Ask" }, "note/dictate");
  await until(() => d.queued().length === 2, 4000, "note/dictated");
  assert.deepEqual(d.queued()[1].body, { id: "n1", d: "d1", text: "Thursday at five", raw: "uh thursday at five" });
  assert.ok(d.queued()[1].left <= 86400);
  assert.equal(fake.creates().length, 1);                                  // the host never puts it in itself
  say = "";
  d.file(S, 3, wav(10), { id: "n1", d: "d2", ms: 900, before: "", after: "" }, "note/dictate");
  await until(() => d.queued().length === 3, 4000, "the second note/dictated");
  assert.deepEqual(d.queued()[2].body, { id: "n1", d: "d2", text: "", error: "no speech" });
  // into a note made on the Mac: refused
  d.file(S, 4, wav(10), { id: "mac:0123456789ab", d: "d3", ms: 900 }, "note/dictate");
  await until(() => d.acks().length === 4);
  assert.equal(d.acks()[3].ref, E.REMOTE);
  d.close(); await h.close();
});

test("live dictation: the audio as live messages, a request answered with the words; a file after it gets the same answer", async () => {
  const fake = new FakeNotes();
  const heard: { wav: string; prompt?: string }[] = [];
  const h = await notesHost({ notes: { osascript: fake.run, cleaner: rulesCleaner, whisperPrompt: true,
    transcriber: { name: "whisperkit", transcribe: async (w, o) => { heard.push({ wav: readFileSync(w).toString("latin1", 0, 4), prompt: o?.prompt }); return "uh thursday at five"; } } } });
  const d = await device(h.host.port, h.wkey, h.host.pub);
  assert.ok(d.hello.serves[0].caps.includes("notes.dictate.live"));
  d.add(S, 1, { id: "n1", text: "Dentist\nMove the cleaning to Friday at 4.", at: 1792392233, src: "text" });
  await until(() => d.queued().length === 1);
  // ADPCM blocks with no header, in two parts sent out of order
  const audio = new Uint8Array(6000).fill(7);
  const part = (at: number, b: Uint8Array) => { const hd = Buffer.from(JSON.stringify({ d: "d1", at }) + "\n"); return new Uint8Array(Buffer.concat([hd, b])); };
  d.msg("note/dictate/audio", part(3900, audio.subarray(3900)), 11);
  d.msg("note/dictate/audio", part(0, audio.subarray(0, 3900)), 10);
  const r = await d.request("note/dictate/live", { id: "n1", d: "d1", ms: 1500, before: "Dentist\nMove the cleaning to ", after: ". Ask", bytes: 6000 }, 5000);
  assert.equal(r.status, E.OK);
  assert.deepEqual(r.body, { id: "n1", d: "d1", text: "Thursday at five", raw: "uh thursday at five" });
  assert.deepEqual(heard[0], { wav: "RIFF", prompt: "Dentist Move the cleaning to" });     // a header made; the note's words as the prompt
  // the request timed out on the device, so it sent the file: the same words, not transcribed again
  d.file(S, 2, wav(20), { id: "n1", d: "d1", ms: 1500, before: "Dentist\nMove the cleaning to ", after: ". Ask" }, "note/dictate");
  await until(() => d.queued().some((q) => q.path === "note/dictated"), 4000, "note/dictated");
  assert.deepEqual(d.queued().find((q) => q.path === "note/dictated")!.body, r.body);
  assert.equal(heard.length, 1);
  // audio missing: an error, so the device sends the file instead
  const miss = await d.request("note/dictate/live", { id: "n1", d: "d2", ms: 900, before: "", after: "", bytes: 4000 }, 4000);
  assert.equal(miss.status, E.REMOTE);
  assert.match(String(miss.body), /incomplete/);
  d.close(); await h.close();
});
