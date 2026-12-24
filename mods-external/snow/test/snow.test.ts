// Host unit tests for snow_sim, snow_mask, snow_render, and snow_ctl protocol.
// Runs natively with cc and under ASan + UBSan when TG_ASAN=1.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { rmSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../host/leftovers.ts";
import { linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const MOD = resolve(HERE, "..");
const TMP = tmpDir("snow-test-");
const BIN = join(TMP, "snow_driver");
const NOLIBM_SRC = join(TMP, "snow_nolibm.c");
const NOLIBM_BIN = join(TMP, "snow_nolibm");

before(() => {
  const asan = process.env.TG_ASAN === "1" ? ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] : [];
  writeFileSync(
    NOLIBM_SRC,
    `#include "${resolve(MOD, "snow_sim.h")}"\n` +
    `#include "${resolve(MOD, "snow_patch.h")}"\n` +
    `#include "${resolve(MOD, "snow_mask.h")}"\n` +
    `#include "${resolve(MOD, "snow_render.h")}"\n` +
    `#include "${resolve(MOD, "snow_imu.h")}"\n` +
    `int main(void) {\n` +
    `  snow_patch_state *ps = 0; snow_patch_restore(ps);\n` +
    `  snow_excl_rect r = { 10, 10, 100, 40 }; snow_patch_set_exclusions(ps, &r, 1);\n` +
    `  return 0;\n` +
    `}\n`,
  );
  execFileSync("cc", [
    ...asan, "-O2", "-Wall", "-Wextra", "-Werror", "-std=gnu11",
    "-o", NOLIBM_BIN, NOLIBM_SRC,
    resolve(MOD, "snow_sim.c"),
    resolve(MOD, "snow_mask.c"),
    resolve(MOD, "snow_render.c"),
    resolve(MOD, "snow_patch.c"),
    resolve(MOD, "snow_imu.c"),
  ]);
  execFileSync("cc", [
    ...asan,
    "-O2",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-std=gnu11",
    "-o",
    BIN,
    resolve(HERE, "snow_driver.c"),
    resolve(MOD, "snow_sim.c"),
    resolve(MOD, "snow_mask.c"),
    resolve(MOD, "snow_render.c"),
    resolve(MOD, "snow_patch.c"),
    resolve(MOD, "snow_imu.c"),
    "-lm",
  ]);
});

after(() => rmSync(TMP, { recursive: true, force: true }));

test("snow physics, accumulation, melt, window-close avalanche, mask, sparse render, Xmas/Rain/Confetti, IMU, menu scroll, hide-in-flight, persistent patch, and exclusion zones", () => {
  execFileSync(NOLIBM_BIN);
  const out = execFileSync(BIN, { encoding: "utf8" }).trim().split("\n");
  assert.equal(out.length, 11);
  assert.match(out[0], /^PASS falling_and_parallax$/);
  assert.match(out[1], /^PASS accumulation_smoothness_and_caps/);
  assert.match(out[2], /^PASS window_close_avalanche_and_reland/);
  assert.match(out[3], /^PASS move_shrink_and_shake$/);
  assert.match(out[4], /^PASS mask_bgra_and_renderer_no_ghosts/);
  assert.match(out[5], /^PASS stress_bounds_and_protocol/);
  assert.match(out[6], /^PASS xmas_sprites_and_patch_restore/);
  assert.match(out[7], /^PASS imu_head_tracking_and_shake_cooldown/);
  assert.match(out[8], /^PASS menu_scroll_shift_and_rapid_shake/);
  assert.match(out[9], /^PASS v120_melt_themes_sparks_flight_and_persistent_patch/);
  assert.match(out[10], /^PASS exclusion_zones_zero_overlap_and_restore$/);
});
