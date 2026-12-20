// Host unit tests for lookup_imu, lookup_patch, zero-libm build, and IPC protocols.
// Runs natively with cc and under ASan + UBSan when TG_ASAN=1.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { readFileSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../host/leftovers.ts";
import { linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const MOD = resolve(HERE, "..");
const TMP = tmpDir("lookup-test-");
const BIN = join(TMP, "lookup_driver");
const NOLIBM_SRC = join(TMP, "nolibm_check.c");
const NOLIBM_BIN = join(TMP, "nolibm_check");
const CTL_BIN = join(TMP, "lookup_ctl");

before(() => {
  const asan = process.env.TG_ASAN === "1" ? ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] : [];

  // 1. Compile lookup_imu.c + lookup_patch.c + lookup_ctl.c WITHOUT -lm to prove zero libm calls.
  writeFileSync(
    NOLIBM_SRC,
    `#include "${resolve(MOD, "lookup_imu.h")}"\n` +
    `#include "${resolve(MOD, "lookup_patch.h")}"\n` +
    `int main(void) {\n` +
    `  lookup_imu_state imu; lookup_imu_init(&imu);\n` +
    `  lookup_cfg cfg = {1, 15, 2000, 1, 1, 0, 1};\n` +
    `  lookup_imu_sample(&imu, &cfg, 0, 1.0f, 0.0f, 0.0f, 0.0f, 1000000ULL);\n` +
    `  lookup_visual vis = lookup_imu_tick_visual(&imu, &cfg, 0, 1050000ULL);\n` +
    `  float c = 0.0f, s = 0.0f; lookup_fast_cos_sin_deg(15.0f, &c, &s);\n` +
    `  lookup_patch_state ps; lookup_patch_init(&ps);\n` +
    `  lookup_patch_restore(&ps);\n` +
    `  lookup_backoff bo; lookup_backoff_init(&bo);\n` +
    `  return vis.visible && (c > 0.0f || s > 0.0f) ? 0 : 0;\n` +
    `}\n`,
  );
  execFileSync("cc", [
    ...asan, "-O2", "-Wall", "-Wextra", "-Werror", "-std=gnu11",
    "-o", NOLIBM_BIN,
    NOLIBM_SRC,
    resolve(MOD, "lookup_imu.c"),
    resolve(MOD, "lookup_patch.c"),
  ]);
  execFileSync("cc", [
    ...asan, "-O2", "-Wall", "-Wextra", "-Werror", "-std=gnu11",
    "-o", CTL_BIN,
    resolve(MOD, "lookup_ctl.c"),
  ]);

  // 2. Compile full unit test driver (-lm used ONLY by test reference trig).
  execFileSync("cc", [
    ...asan, "-O2", "-Wall", "-Wextra", "-Werror", "-std=gnu11",
    "-o", BIN,
    resolve(HERE, "lookup_driver.c"),
    resolve(MOD, "lookup_imu.c"),
    resolve(MOD, "lookup_patch.c"),
    "-lm",
  ]);
});

after(() => rmSync(TMP, { recursive: true, force: true }));

test("lookup_imu, lookup_patch, zero-libm check, contract sync, backoff, and IPC", () => {
  execFileSync(NOLIBM_BIN);

  // Verify contract.json matches C fallbacks in lookup_contract.h.
  const contract = JSON.parse(readFileSync(resolve(MOD, "contract.json"), "utf8")).lookup;
  const header = readFileSync(resolve(MOD, "lookup_contract.h"), "utf8");
  assert.match(header, new RegExp(`#define TG_LOOKUP_CTL_SOCKET "${contract.ctl_socket}"`));
  assert.match(header, new RegExp(`#define TG_LOOKUP_CTL_MAGIC ${contract.ctl_magic}u`));
  assert.match(header, new RegExp(`#define TG_LOOKUP_BEEP_SOCKET "${contract.beep_socket}"`));
  assert.match(header, new RegExp(`#define TG_LOOKUP_BEEP_MAGIC ${contract.beep_magic}u`));
  assert.match(header, new RegExp(`#define TG_LOOKUP_FPS ${contract.fps}\\b`));
  assert.match(header, new RegExp(`#define TG_LOOKUP_HYST_DEG ${contract.hyst_deg}\\b`));
  assert.match(header, new RegExp(`#define TG_LOOKUP_BEEP_COOLDOWN_MS ${contract.beep_cooldown_ms}\\b`));
  assert.match(header, new RegExp(`#define TG_LOOKUP_BEEP_REPEAT_MS ${contract.beep_repeat_ms}\\b`));

  const out = execFileSync(BIN, { encoding: "utf8" }).trim().split("\n");
  assert.equal(out.length, 5);
  assert.match(out[0], /^PASS quat_pitch_roll_accuracy_and_double_cover/);
  assert.match(out[1], /^PASS set_neutral_calibration_and_reset$/);
  assert.match(out[2], /^PASS delay_hysteresis_menu_and_beep_cooldown/);
  assert.match(out[3], /^PASS patch_glow_reticle_bit_for_bit_restore/);
  assert.match(out[4], /^PASS backoff_no_hub_no_spam_and_ipc_protocols/);
});
