// The analog viewer's small files: a write that hangs must not hold up the thread that hands it over.
// Run: pnpm test (or tsx --test mods/analog/test/later.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = linuxC;
const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-later-");

before(() => {
  execFileSync("cc", ["-O2", "-Wall", "-Wextra", "-std=gnu11", "-o", join(BIN, "later_test"), join(DIR, "later_test.c"), "-lpthread"], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("a write that hangs holds up nobody, and what was handed over is written", () => {
  const r = spawnSync(join(BIN, "later_test"), [BIN], { encoding: "utf8", timeout: 20000 });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
