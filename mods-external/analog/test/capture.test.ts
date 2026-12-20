// capture.c on the host: one branch in another process' memory changed and put back, and what is left alone.
// Run: pnpm test (or tsx --test mods/analog/test/capture.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-capture-");

before(() => {
  execFileSync("cc", [
    "-O1", "-Wall", "-Wextra", "-std=gnu11", "-I", join(DIR, "../gen"),
    "-o", join(BIN, "capture_test"), join(DIR, "capture_test.c"),
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("the capture's rate: set, given back, and only in code we know", () => {
  const r = spawnSync(join(BIN, "capture_test"), [BIN], { encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
