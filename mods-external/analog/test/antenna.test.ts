// The choice between the antennas: takes the best one, does not flutter, leaves no step in the phase.
// Run: pnpm test (or tsx --test mods/analog/test/antenna.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { linuxC } from "../../../host/testing.ts";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-antenna-");

before(() => {
  execFileSync("cc", [
    "-O2", "-Wall", "-Wextra", "-std=gnu11",
    "-o", join(BIN, "antenna_test"), join(DIR, "antenna_test.c"), "-lm",
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("the best of four antennas", () => {
  const r = spawnSync(join(BIN, "antenna_test"), { encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
