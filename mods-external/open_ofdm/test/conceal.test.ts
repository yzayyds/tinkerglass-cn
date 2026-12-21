// SPDX-License-Identifier: AGPL-3.0-or-later
// Hiding of single broken blocks ("Hide broken blocks"): what came well stays, broken blocks are replaced, within its time.
// Run: from a tinkerglass checkout with this mod in mods-external/open_ofdm: tsx --test mods-external/open_ofdm/test/conceal.test.ts
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../host/leftovers.ts";
import { linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-ofdm-conceal-");

before(() => {
  execFileSync("cc", [
    "-O2", "-ffast-math", "-Wall", "-Wextra", "-std=gnu11", "-D_GNU_SOURCE", "-I", join(DIR, "../view"), "-I", join(DIR, "../gen"),
    "-o", join(BIN, "conceal_test"), join(DIR, "conceal_test.c"),
    ...["ofdm_conceal.c", "ofdm_blocks.c", "ofdm_tables.c"].map((f) => join(DIR, "../view", f)), "-lm",
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("broken blocks are hidden, good ones and details stay", () => {
  const r = spawnSync(join(BIN, "conceal_test"), { encoding: "utf8", timeout: 60_000 });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
