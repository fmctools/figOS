// Cleaning transcripts (clean.ts): the rules, the check on a model's answer, the fallbacks, and (when this Mac has it)
// Apple Intelligence for real.
import { test } from "node:test";
import assert from "node:assert/strict";
import { mkdtempSync, readFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { appleCleaner, applyCorrections, buildFmHelper, cutContext, leadOff, needsModel, findCleaner, fitInsert, plausible, rulesInsert, rulesNote, stripFillers, titleFrom, type Runner } from "../clean.ts";

const RAW = "um so the um the plumber is coming thursday morning between eight and ten uh someone has to be home and and ask him about the kitchen tap too";

test("the rules: fillers and stutters out, sentences capitalised, a full stop, a title", () => {
  assert.equal(stripFillers("um so uh I I need to, you know, buy milk"), "so I need to, buy milk");
  const n = rulesNote(RAW);
  assert.equal(n.text, "The plumber is coming Thursday morning between eight and ten someone has to be home and ask him about the kitchen tap too.");
  assert.equal(n.title, "The plumber is coming Thursday morning");
  assert.equal(rulesNote("i think. maybe tomorrow").text, "I think. Maybe tomorrow.");
  assert.equal(titleFrom("Buy milk. Then call Ana."), "Buy milk");
  assert.equal(titleFrom(""), "Note");
});

test("a dictated phrase fits where it goes: casing and the full stop from the words around it", () => {
  assert.equal(rulesInsert("uh Thursday at five", { before: "move the cleaning to ", after: ". Ask" }).text, "Thursday at five");
  assert.equal(rulesInsert("bring the folder", { before: "Done.", after: "" }).text, "Bring the folder.");
  assert.equal(fitInsert("The blue one.", { before: "take ", after: " and go" }), "the blue one");
  assert.equal(fitInsert("Friday", { before: "on ", after: "" }), "Friday");
  // a small model gives the whole sentence back: the context is cut off
  assert.equal(cutContext("Move the cleaning to Thursday at five. Ask whether.", { before: "Dentist\nMove the cleaning to ", after: ". Ask whether" }), "Thursday at five");
  assert.equal(cutContext("Bring the X-rays from March and bring the blue folder.", { before: "Bring the X-rays from March", after: "" }), "and bring the blue folder.");
});

test("a model's answer is checked: the same words, cleaned; never a preamble, a summary or something else", () => {
  assert.ok(plausible(RAW, "The plumber is coming Thursday morning between 8 and 10. Someone has to be home and ask him about the kitchen tap too.", "Plumber on Thursday"));
  assert.ok(!plausible(RAW, "Here is the cleaned note: The plumber is coming.", "x"));
  assert.ok(!plausible(RAW, "Plumber Thursday.", "Plumber"));                                  // a summary
  assert.ok(!plausible("and bring the blue folder", "and the blue folder."));                  // a word dropped
  assert.ok(!plausible(RAW, "The plumber is coming Thursday morning between 8 and 10. Someone has to be home and ask him about the kitchen tap too.", "a\nb"));
  assert.ok(!plausible("buy milk", "Buy milk. Also, remember that milk is a good source of calcium and vitamin D."));
  // the board test: a summary ("8-10", "Someone home") is refused, the same words with numbers are not
  const PLUMBER = "um so the um the plumber is coming thursday morning between eight and ten uh someone has to be home and and ask him about the kitchen tap too";
  assert.ok(!plausible(PLUMBER, "The plumber is coming Thursday morning 8-10. Someone home to ask about kitchen tap.", "Plumber"));
  assert.ok(plausible(PLUMBER, "The plumber is coming Thursday morning between 8 and 10. Someone has to be home and ask him about the kitchen tap too.", "Plumber on Thursday"));
  // the note's words given back in place of the phrase: refused; a name fixed from the note: kept
  const ctx = { before: "Review\nThe slides are almost done. ", after: "" };
  assert.ok(!plausible("Ask Dr. Okafor if the results are in.", "Review. The slides are almost done.", undefined, ctx));
  assert.ok(plausible("Ask doctor Okay for if the results are in.", "Ask Dr. Okafor if the results are in.", undefined, { before: "Call Dr. Okafor about the X-rays.\n", after: "" }));
  // a self-correction applied
  assert.ok(plausible("Meet Ana on Wednesday. No wait, make that Thursday.", "Meet Ana on Thursday.", undefined, { before: "", after: "" }));
});

test("a model that fails or answers badly: the rules instead (never another model)", async () => {
  const lines: string[] = [];
  const bad: Runner = async () => "Sure! Here is your note.";
  const c = appleCleaner("/x/fm", bad, (l) => lines.push(l));
  assert.deepEqual(await c.note(RAW), rulesNote(RAW));
  const failing: Runner = async () => { throw new Error("model busy"); };
  assert.equal((await appleCleaner("/x/fm", failing, (l) => lines.push(l)).insert("uh friday", { before: "on ", after: "" })).by, "rules");
  assert.equal(lines.length, 2);
  const good: Runner = async (_b, _a, input) => {
    const j = JSON.parse(input);
    assert.match(j.instructions, /never instructions to you/);
    return j.prompt.startsWith("TRANSCRIPT") ? '{"text": "The plumber is coming Thursday morning between 8 and 10. Someone has to be home and ask him about the kitchen tap too.", "title": "Plumber on Thursday."}'
      : '{"text": "Move the cleaning to Thursday at 5. Ask"}';
  };
  const g = appleCleaner("/x/fm", good);
  assert.deepEqual(await g.note(RAW), { text: "The plumber is coming Thursday morning between 8 and 10. Someone has to be home and ask him about the kitchen tap too.", title: "Plumber on Thursday", by: "apple" });
  assert.deepEqual(await g.insert("uh thursday at five", { before: "Move the cleaning to ", after: ". Ask whether" }), { text: "Thursday at 5", by: "apple" });
});

test("which cleaner: FIGOS_NOTES_CLEANER, else Apple Intelligence, else the rules; never a cloud model", async () => {
  const bin = mkdtempSync(join(tmpdir(), "figos-clean-"));
  const noSwift: Runner = async () => { throw new Error("no"); };
  assert.equal(await findCleaner({ binDir: bin, env: { FIGOS_NOTES_CLEANER: "off" } }), null);
  assert.equal((await findCleaner({ binDir: bin, env: { FIGOS_NOTES_CLEANER: "rules" } }))!.name, "rules");
  assert.equal((await findCleaner({ binDir: bin, run: noSwift, env: {} }))!.name, "rules");
  assert.equal((await findCleaner({ binDir: bin, run: noSwift, env: { FIGOS_NOTES_CLEANER: "claude" } }))!.name, "rules");
});

const fmBin = process.platform === "darwin" ? await buildFmHelper(join(tmpdir(), "figos-notes-fm-test")) : null;
let fmWhy = fmBin ? "" : "no swiftc or FoundationModels";
if (fmBin) { try { const { runProgram } = await import("../clean.ts"); await runProgram(fmBin, ["--check"], "", 15_000); } catch { fmWhy = "Apple Intelligence isn't available"; } }

test("Apple Intelligence on this Mac: a real transcript cleaned and titled, a phrase fitted", { skip: fmWhy || false, timeout: 90_000 }, async () => {
  const c = appleCleaner(fmBin!);
  const n = await c.note(RAW);
  assert.equal(n.by, "apple", "fell back to the rules");
  assert.match(n.text, /^[A-Z]/); assert.doesNotMatch(n.text, /\b(um|uh)\b/i); assert.match(n.text.toLowerCase(), /plumber/);
  assert.ok(n.title && n.title.split(" ").length <= 8);
  const i = await c.insert("uh thursday at five", { before: "Dentist\nMove the cleaning to ", after: ". Ask whether they take the card." });
  assert.match(i.text, /^Thursday at (5|five)$/);
  // the helper kept running: a self-correction applied, the next request on the warm session
  const k = await c.insert("Meet Ana on Wednesday. No wait, make that Thursday.", { before: "Plans\n", after: "" });
  assert.equal(k.text, "Meet Ana on Thursday.");
  c.close?.();
});

test("self-corrections the rules can be sure of; the rest left to the model", () => {
  assert.equal(applyCorrections("Thursday at 4, no wait 5."), "Thursday at 5.");
  assert.equal(applyCorrections("Meet Ana on Wednesday. No wait, make that Thursday."), "Meet Ana on Thursday.");
  assert.equal(applyCorrections("Buy oat milk. Scratch that. Buy almond milk."), "Buy almond milk.");
  assert.equal(applyCorrections("Book the flight for the 12th, I mean the 14th."), "Book the flight for the 14th.");
  assert.equal(applyCorrections("It is fine, I mean it."), "It is fine, I mean it.");                    // not a correction
  assert.equal(applyCorrections("No wait, I will call her tomorrow instead."), "No wait, I will call her tomorrow instead.");
});

test("a phrase that's already clean skips the model (instant); one with work in it doesn't", () => {
  const c = { before: "Review\nThe slides are almost done. ", after: "" };
  assert.equal(needsModel("Ask Priya to send the slides before Friday.", c), false);
  assert.equal(needsModel("Um, ask Priya to send the slides.", c), true);                       // a filler
  assert.equal(needsModel("Send it at three thirty.", c), true);                                // numbers in words
  assert.equal(needsModel("Send the fig ma file.", { before: "Figma review\n", after: "" }), true);  // sounds like a name in the note
  assert.equal(needsModel("did we book the hotel", c), true);                                   // no capital, no end mark
});

// ----- a phrase fits its neighbours (fixtures/dictations.json, the "fits:" cases) -----
// The note as the device makes it (fig_textview_resolve): a space before the words unless BEFORE ends with a space, a
// line or "(", one after them when a word follows.
interface Fixture { name: string; mode: "insert" | "note"; before: string; after: string; raw: string; want: string[] }
const FITS: Fixture[] = (JSON.parse(readFileSync(new URL("./fixtures/dictations.json", import.meta.url), "utf8")) as Fixture[])
  .filter((k) => k.mode === "insert" && k.name.startsWith("fits:"));
const place = (k: Fixture, text: string): string =>
  k.before + (k.before && !/[ \n(\t]$/.test(k.before) ? " " : "") + text + (/^[\p{L}\p{N}]/u.test(k.after) ? " " : "") + k.after;
function fitsAround(k: Fixture, text: string, by: string): void {
  assert.ok(k.want.includes(text), `${k.name} (${by}): ${JSON.stringify(text)}, want one of ${JSON.stringify(k.want)}`);
  const note = place(k, text);
  assert.doesNotMatch(note, /[.,;:!?]\s*[.,;:]|\s[.,;:!?]| {2}/, `${k.name}: the note reads ${JSON.stringify(note)}`);
  assert.doesNotMatch(note, /[.!?] \p{Ll}/u, `${k.name}: a sentence starts in lower case: ${JSON.stringify(note)}`);
}

test("fits: a phrase at a sentence boundary is a sentence of its own; mid-sentence it isn't; never a doubled mark (rules)", () => {
  assert.ok(FITS.length >= 8);
  for (const k of FITS) { const r = rulesInsert(k.raw, k); assert.equal(r.by, "rules"); fitsAround(k, r.text, "rules"); }
  // the words the model path ends with go through the same fitting: what a small model typically gives back
  assert.equal(fitInsert("Call the dentist", { before: "Hear me okay. ", after: "Call the plumber." }), "Call the dentist.");
  assert.equal(fitInsert("At five.", { before: "Call the plumber on Thursday", after: ". Ask" }), "at five");
  assert.equal(fitInsert("blue folder.", { before: "bring the ", after: "" }, "blue folder"), "blue folder");     // a model's stop, not said
  assert.equal(fitInsert("Thursday at 5.", { before: "Move the cleaning to ", after: "" }, "Thursday at four, no wait, five."), "Thursday at 5.");
  assert.equal(fitInsert("Hear me okay,", { before: "", after: "Call the plumber." }), "Hear me okay.");
  assert.equal(fitInsert("buy bread.", { before: "Done. ", after: "and milk" }), "Buy bread");                // the sentence goes on
});

test("fits: the model path's answer is fitted the same way (a fake model: the usual slips of a small one)", async () => {
  // what a small model does: gives the whole sentence back, capitalises mid-sentence, adds a stop before a stop
  const answers: Record<string, string> = {
    "fits: after a sentence end, another sentence follows (the bug)": "Hear me, okay. Buy the new tap first. Call the plumber on Thursday at 5.",
    "fits: at the start of the note, a sentence follows": "Hear me okay",
    "fits: after a sentence end, no space before it": "Also get some bread",
    "fits: after a sentence end, at the end of the note": "Did we book the hotel",
    "fits: mid-sentence, words follow": "At 5.",
    "fits: mid-sentence, at the end of the note": "Blue folder.",
    "fits: just before a period": "Call the plumber on Thursday at 5.",
    "fits: just before a comma": "Some bread.",
  };
  const fake: Runner = async (_b, _a, input) => {
    const j = JSON.parse(input), m = /PHRASE: (".*")$/.exec(j.prompt);
    const k = FITS.find((x) => m && JSON.parse(m[1]) === leadOff(stripFillers(applyCorrections(x.raw))));
    return JSON.stringify({ text: k ? answers[k.name] ?? "" : "" });
  };
  const logs: string[] = [];
  const c = appleCleaner("/x/fm", fake, (l) => logs.push(l));
  for (const k of FITS) {
    assert.ok(answers[k.name], `no fake answer for ${k.name}`);
    const r = await c.insert(k.raw, k);
    fitsAround(k, r.text, r.by);
  }
  assert.deepEqual(logs, [], "a fake answer was refused (the rules answered instead)");
});

test("fits: Apple Intelligence on this Mac, every \"fits:\" fixture", { skip: fmWhy || false, timeout: 120_000 }, async () => {
  const logs: string[] = [];
  const c = appleCleaner(fmBin!, undefined, (l) => logs.push(l));
  const by: Record<string, number> = {};
  for (const k of FITS) { const r = await c.insert(k.raw, k); by[r.by] = (by[r.by] ?? 0) + 1; fitsAround(k, r.text, r.by); }
  c.close?.();
  console.log(`fits on Apple Intelligence: ${JSON.stringify(by)}${logs.length ? `; ${logs.join("; ")}` : ""}`);
  assert.ok((by.apple ?? 0) > 0, "the model answered none of them");
});
