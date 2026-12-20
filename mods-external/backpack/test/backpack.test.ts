// What the backpack mod hears and does, on the host: ESP-NOW frames, messages, the chip's buffers, the analog mod's files.
// Run: pnpm test (or tsx --test mods/backpack/test/backpack.test.ts)
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdirSync, rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../host/leftovers.ts";
import { ccSanitized, linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-backpack-");

before(() => {
  ccSanitized(join(BIN, "backpack_test"), join(DIR, "backpack_test.c"), [
    "-O1", "-Wall", "-Wextra", "-std=gnu11", "-I", join(DIR, "../gen"), "-I", join(DIR, "../../../device/sdk"),
  ]);
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("the radio's frames and messages, the chip's buffers, and what they ask of analog", () => {
  const data = join(BIN, "analog");
  mkdirSync(data);
  const r = spawnSync(join(BIN, "backpack_test"), [data], { encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
