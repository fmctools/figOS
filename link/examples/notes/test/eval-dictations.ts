// The cleaning, judged on realistic dictations (fixtures/dictations.json): what each cleaner makes of each one, whether
// it is one of the accepted answers, and how long it took. Not a test (a model's wording varies): run it by hand.
//   node test/eval-dictations.ts [rules|apple|both]        (apple: the helper built into a temporary folder)
import { readFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { appleCleaner, buildFmHelper, rulesCleaner, type Cleaner } from "../clean.ts";

interface Case { name: string; mode: "insert" | "note"; raw: string; before: string; after: string; want: string[] }
const cases: Case[] = JSON.parse(readFileSync(new URL("./fixtures/dictations.json", import.meta.url), "utf8"));
const which = process.argv[2] ?? "both";
const norm = (s: string) => s.replace(/[ \t]+/g, " ").trim();
const loose = (s: string) => s.toLowerCase().replace(/[^\p{L}\p{N}$:]+/gu, " ").trim();

async function evaluate(c: Cleaner, label: string): Promise<void> {
  let exact = 0, close = 0, fell = 0, total = 0;
  const times: number[] = [];
  console.log(`\n== ${label} ==`);
  for (const k of cases) {
    const t0 = performance.now();
    const r = k.mode === "note" ? await c.note(k.raw) : await c.insert(k.raw, { before: k.before, after: k.after });
    const ms = performance.now() - t0;
    times.push(ms); total++;
    const ok = k.want.some((w) => norm(w) === norm(r.text));
    const near = ok || k.want.some((w) => loose(w) === loose(r.text));
    if (ok) exact++; if (near) close++; if (r.by !== c.name) fell++;
    console.log(`${ok ? "PASS " : near ? "near " : "FAIL "} ${ms.toFixed(0).padStart(5)} ms ${r.by.padEnd(5)} ${k.name}\n        ${JSON.stringify(r.text)}${ok ? "" : `\n  want  ${JSON.stringify(k.want[0])}`}`);
  }
  times.sort((a, b) => a - b);
  console.log(`${label}: ${exact}/${total} exact, ${close}/${total} same words (casing/punctuation aside), ${fell} answered by the rules (no model needed, or its answer refused); ` +
    `median ${times[times.length >> 1].toFixed(0)} ms, max ${times[times.length - 1].toFixed(0)} ms`);
}

if (which !== "apple") await evaluate(rulesCleaner, "rules");
if (which !== "rules") {
  const bin = await buildFmHelper(join(tmpdir(), "figos-notes-fm-eval"));
  if (!bin) { console.log("no Apple Intelligence helper"); process.exit(0); }
  const logs: string[] = [];
  const a = appleCleaner(bin, undefined, (l) => logs.push(l));
  const t0 = performance.now(); await a.warm?.(); console.log(`apple helper started in ${(performance.now() - t0).toFixed(0)} ms`);
  await evaluate(a, "apple");
  if (logs.length) console.log(logs.map((l) => `  log: ${l}`).join("\n"));
  a.close?.();
}
process.exit(0);
