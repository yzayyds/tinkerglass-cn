// The Motion 3 pointer: the ext_touch decoder, and the console driven by POINT and CLICK.
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../../host/testing.ts";
import { device } from "../../../../host/core/src/contract.ts";
import { tmpDir } from "../../../../host/leftovers.ts";
import { buildConsole } from "../../../core/settings/test/rig.ts";

const { after, before, test } = linuxC;

const REPO = resolve(dirname(fileURLToPath(import.meta.url)), "../../../..");
const TMP = tmpDir("motion-");
const BIN = join(TMP, "tinkerglass_settings");
const DECODER = join(TMP, "motion");

before(() => {
  buildConsole(BIN);
  execFileSync("cc", ["-Wall", "-Wextra", "-Werror", "-std=gnu11", "-I", join(REPO, "device/lib/ui"),
    "-o", DECODER, join(REPO, "device/lib/ui/test/motion_driver.c")], { stdio: "inherit" });
});
after(() => rmSync(TMP, { recursive: true, force: true }));

test("positions move without a contact; a click is on the release, aimed where the trigger was pressed", () => {
  const p = spawnSync(DECODER, [], { encoding: "utf8" });
  assert.equal(p.status, 0, p.stderr);
  assert.equal(p.stdout, "move -200 50\nmove 300 400\nmove 320 430\nclick 300 400\nclick 320 430\n");
});

// the popup: 1240x940 at 340,70; the rail's tabs from y 188 every 110. System's rows: Reboot at 221,
// Power off at 327, a header, Stop until reboot at 479. A dialog's buttons: ok at 787,663.
const SYSTEM = `CLICK@500:${188 + 3 * 110 + 50}`;
const POWER_OFF = "900:375", STOP = "900:527", DIALOG_OK = "787:663";

// a mod's page: Volume (slider, its bar at x 1250..1530) at y 269, Mode (choice) at y 375
const SETTINGS = "tinkerglass-settings\t1\nmod\tm\tM\nint\tm\tvolume\t40\tVolume\t10|200|5|%\n" +
  "enum\tm\tmode\talpha\tMode\talpha|bravo|charlie\n";
const PAGE = `CLICK@500:${188 + 110 + 50},CLICK@900:269`;

function drive(keys: string, settings = SETTINGS) {
  const r = mkdtempSync(join(TMP, "root-"));
  mkdirSync(join(r, "vendor/tinkerglass/v1"), { recursive: true });
  symlinkSync("v1", join(r, "vendor/tinkerglass/current"));
  writeFileSync(join(r, "vendor/tinkerglass/v1/settings"), settings);
  for (const d of ["config", "run/display", "log"]) mkdirSync(join(r, "data/tinkerglass", d), { recursive: true });
  const text = join(r, "screens");
  const p = spawnSync(BIN, [], {
    env: { ...process.env, TG_ROOT: r, TG_UI_KEYS: keys, TG_UI_TEXT: text, TG_UI_FONTS: join(REPO, "device/lib/ui/font") },
    encoding: "utf8", timeout: 20000,
  });
  assert.equal(p.status, 0, p.stderr);
  const conf = join(r, "data/tinkerglass/config/m.conf");
  return {
    screen: readFileSync(text, "utf8").split("\nscreen\t").at(-1)!,
    stop: existsSync(join(r, "data/tinkerglass/run", device.files.stop_req)),
    conf: existsSync(conf) ? readFileSync(conf, "utf8") : "",
  };
}
const selected = (screen: string) => screen.split("\n").find((l) => l.endsWith("\t*"))?.split("\t")[2];

test("a click on a category shows it, pointing at a row selects it", () => {
  assert.match(drive(SYSTEM).screen, /^System\t/);
  assert.equal(selected(drive(`${SYSTEM},POINT@${POWER_OFF}`).screen), "Power off");
});

test("a click opens a row's dialog; a click picks its button, one off the card cancels", () => {
  assert.ok(drive(`${SYSTEM},CLICK@${STOP},CLICK@${DIALOG_OK}`).stop);
  assert.ok(!drive(`${SYSTEM},CLICK@${STOP},CLICK@5:5`).stop);
});

test("pointing off every target and clicking off the screen or on bare card changes nothing", () => {
  assert.equal(drive("CLICK@-200:5,POINT@-2000:40,CLICK@700:80").screen.replace(/^screen\t/, ""), drive("").screen.replace(/^screen\t/, ""));
});

test("a click beside the card closes the console", () => {
  assert.match(drive(`CLICK@5:5,${SYSTEM}`).screen, /Home\t/);
});

test("a click on a slider's bar sets that value, elsewhere on the row nothing; closing applies it", () => {
  assert.match(drive(`${PAGE},CLICK@1530:269,CLICK@5:5`).conf, /^volume=200$/m);
  assert.match(drive(`${PAGE},CLICK@1390:269,CLICK@5:5`).conf, /^volume=105$/m);
  assert.match(drive(`${PAGE},CLICK@1254:269,CLICK@5:5`).conf, /^volume=15$/m);   // 12.66: the nearer step
  assert.doesNotMatch(drive(`${PAGE},CLICK@800:269,CLICK@5:5`).conf, /volume/);
});

test("a click leaves no hover behind: the same row number on the page it opens is a new target", () => {
  const two = SETTINGS.replace("mod\tm\tM\n", "mod\ta\tA\nint\ta\tn\t1\tN\t0|2|1|\nmod\tm\tM\n");
  const s = drive(`CLICK@500:${188 + 110 + 50},CLICK@900:375,POINT@900:375`, two).screen;
  assert.equal(selected(s), "Mode");
});

test("a click on Info shows its readings at once, as the buttons do", () => {
  const readings = (keys: string) => drive(keys).screen.split("\n").filter((l) => l.startsWith("item\t"))
    .map((l) => l.split("\t").slice(2, 4)).filter(([label]) => label === "Version" || label === "Uptime");
  const clicked = readings(`CLICK@500:${188 + 4 * 110 + 50}`);
  assert.equal(clicked.length, 2);
  assert.ok(clicked.every(([, value]) => value), JSON.stringify(clicked));
});

test("a choice steps back on its left arrow and forward elsewhere", () => {
  assert.match(drive(`${PAGE},CLICK@800:375,CLICK@5:5`).conf, /^mode=bravo$/m);
  assert.match(drive(`${PAGE},CLICK@1330:375,CLICK@5:5`).conf, /^mode=charlie$/m);
});

