// The choice between the fold-out and the headband antennas (view/headband.h) on the host.
// Run: pnpm test (or tsx --test mods/analog/test/headband.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { linuxC } from "../../../host/testing.ts";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-headband-");

before(() => {
  execFileSync("cc", [
    "-O2", "-Wall", "-Wextra", "-std=gnu11",
    "-o", join(BIN, "headband_test"), join(DIR, "headband_test.c"), "-lm",
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("the headband's antennas: a look counts the signal and not the noise, a change is worth it, and falls into the blanking", () => {
  const r = spawnSync(join(BIN, "headband_test"), { encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
