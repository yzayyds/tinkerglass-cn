// clip_poll.c on the host: the question for the last background clip is asked once while analog runs, all others pass.
// Run: pnpm test (or tsx --test mods/analog/test/clip_poll.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-clip-poll-");

before(() => {
  execFileSync("cc", [
    "-O1", "-Wall", "-Wextra", "-std=gnu11", "-I", join(DIR, "../../../device/sdk"),
    "-o", join(BIN, "clip_poll_test"), join(DIR, "clip_poll_test.c"), "-ldl", "-lpthread",
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("one question, its answer kept while analog, everything else passed on", () => {
  const r = spawnSync(join(BIN, "clip_poll_test"), { encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
