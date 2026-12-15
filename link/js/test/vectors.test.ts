// This library still writes link/vectors/*.json byte for byte (the C device is checked against those files).
import { test } from "node:test";
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

test("the committed Link vectors are what this library produces", () => {
  const dir = mkdtempSync(join(tmpdir(), "figlink-vec-"));
  execFileSync(process.execPath, [...process.execArgv, fileURLToPath(new URL("gen-vectors.ts", import.meta.url))], { env: { ...process.env, LINK_VECTORS_OUT: dir } });
  for (const f of ["pairing.json", "session.json", "frames.json", "durable.json"])
    assert.equal(readFileSync(join(dir, f), "utf8"), readFileSync(new URL(`../../vectors/${f}`, import.meta.url), "utf8"), f);
});
