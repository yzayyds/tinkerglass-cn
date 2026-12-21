// SPDX-License-Identifier: AGPL-3.0-or-later
// The fast ways through the picture's blocks, the stretch and the unpacking of IQ66 against the plain ones.
// Run: from a tinkerglass checkout with this mod in mods-external/open_ofdm: tsx --test mods-external/open_ofdm/test/fast_paths.test.ts
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../host/leftovers.ts";
import { linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-ofdm-fast-");

before(() => {
  execFileSync("cc", [
    "-O2", "-ffast-math", "-Wall", "-Wextra", "-std=gnu11", "-D_GNU_SOURCE", "-I", join(DIR, "../view"), "-I", join(DIR, "../gen"),
    "-o", join(BIN, "fast_paths_test"), join(DIR, "fast_paths_test.c"),
    ...["ofdm_blocks.c", "ofdm_tables.c", "ofdm_resample.c", "upscale.c"].map((f) => join(DIR, "../view", f)), "-lm",
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("the fast ways through blocks, stretch and unpacking give what the plain ones give", () => {
  const r = spawnSync(join(BIN, "fast_paths_test"), { encoding: "utf8", timeout: 60_000 });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
