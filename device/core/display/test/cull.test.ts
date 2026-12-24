// What an open popup hides (cull.h), so core.display does not draw it. Run: pnpm test
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../../host/testing.ts";
import { tmpDir } from "../../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const TMP = tmpDir("cull-");
const BIN = join(TMP, "cull");
before(() => {
  execFileSync("cc", ["-O2", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-o", BIN, resolve(HERE, "cull_driver.c")]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

test("a view counts as hidden only where every pixel of the card is opaque, also after changes; the lines to copy are the longest opaque run", () => {
  const p = spawnSync(BIN, { encoding: "utf8" });
  assert.equal(p.status, 0, p.stdout + p.stderr);
  const [, hidden, bands] = /^ok (\d+) (\d+)$/m.exec(p.stdout) ?? [];
  assert.ok(Number(hidden) > 1000 && Number(bands) > 100, p.stdout);
});
