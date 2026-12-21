// SPDX-License-Identifier: AGPL-3.0-or-later
// What goes wrong around the picture: damaged frames, the log that is posted, the viewer's lock, a recorder that refuses.
// Run: from a tinkerglass checkout with this mod in mods-external/open_ofdm: tsx --test mods-external/open_ofdm/test/robust.test.ts
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../host/leftovers.ts";
import { linuxC } from "../../../host/testing.ts";

const { after, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-ofdm-robust-");
after(() => rmSync(BIN, { recursive: true, force: true }));

const TESTS: [string, string, string[]][] = [
  ["resample_odd_test", "frames with an odd number of samples stay in their block", ["../view/ofdm_resample.c"]],
  ["osd_log_test", "the log has the OSD's places, not its text", []],
  ["one_view_test", "a look at the lock keeps no viewer from starting", []],
  ["record_stop_test", "a recording is stopped although the recorder refuses at first", []],
  ["c2d_test", "the 2D unit gives the same picture, and the processor takes over when it does not", ["../view/ofdm_blocks.c", "../view/ofdm_tables.c", "../view/upscale.c"]],
];

for (const [name, what, more] of TESTS) {
  test(what, () => {
    execFileSync("cc", [
      "-O1", "-g", "-Wall", "-Wextra", "-std=gnu11", "-D_GNU_SOURCE", "-pthread", "-fsanitize=address",
      "-I", join(DIR, "../../../device/sdk"), "-I", join(DIR, "../gen"), "-I", join(DIR, "../view"),
      "-o", join(BIN, name), join(DIR, `${name}.c`), ...more.map((f) => join(DIR, f)), "-lm",
    ], { stdio: "inherit" });
    const r = spawnSync(join(BIN, name), { encoding: "utf8", timeout: 60_000 });
    assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
  });
}
