// tg_ui_pane's partial redraw against a full one (pane_driver.c). Run: pnpm test
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { mkdirSync, rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../../host/testing.ts";
import { tmpDir } from "../../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const REPO = resolve(dirname(fileURLToPath(import.meta.url)), "../../../..");
const TMP = tmpDir("tg-pane-");
const BIN = join(TMP, "pane");

before(() => {
  execFileSync("cc", [
    "-DTG_HOST", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-format-truncation", "-std=gnu11",
    "-I", join(REPO, "device/sdk"), "-I", join(REPO, "device/runtime/common"), "-I", join(REPO, "device/lib/ui"),
    "-o", BIN, join(REPO, "device/lib/ui/test/pane_driver.c"), join(REPO, "device/lib/ui/ui.c"),
    join(REPO, "device/lib/ui/draw.c"), join(REPO, "device/runtime/common/tgc.c"), "-lm", "-lpthread",
  ], { stdio: "inherit" });
});
after(() => rmSync(TMP, { recursive: true, force: true }));

for (const seed of [1, 2, 3])
  test(`random panes drawn and published in part equal full ones (seed ${seed})`, () => {
    const root = join(TMP, `root${seed}`), run = join(root, "data/tinkerglass/run");
    mkdirSync(join(run, "display"), { recursive: true });
    mkdirSync(join(root, "data/tinkerglass/log"), { recursive: true });
    const p = spawnSync(BIN, [String(seed), "400"], {
      env: { ...process.env, TG_ROOT: root, TG_RUN_ROOT: run, TG_UI_FONTS: join(REPO, "device/lib/ui/font") },
      encoding: "utf8",
    });
    assert.equal(p.status, 0, p.stdout + p.stderr);
    const partial = Number(/^ok (\d+)$/m.exec(p.stdout)?.[1]);
    assert.ok(partial > 100, `only ${partial} of 400 panes were drawn in part`);
  });
