// The aircraft list's view (view.h): which rows of DJI's list it leaves out (only hidden types of
// DJI's own table, never another mod's rows), and that mod.json has one setting per type, in the
// table's order.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { readFileSync, rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { hostC } from "../../../host/testing.ts";
import { validateManifest } from "../../../host/core/src/mod/manifest.ts";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = hostC;

const HERE = dirname(fileURLToPath(import.meta.url));
const TMP = tmpDir("aircraft-list-");
const BIN = join(TMP, "view");
before(() => {
  execFileSync("cc", ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-o", BIN, resolve(HERE, "driver.c")]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

function run(...cmds: string[][]): string[][] {
  const out = execFileSync(BIN, { input: cmds.map((c) => c.join("\t")).join("\n") + "\n" }).toString();
  return out.split("--\n").slice(0, -1).map((b) => b.split("\n").filter(Boolean));
}

const manifest = validateManifest(JSON.parse(readFileSync(resolve(HERE, "../mod.json"), "utf8")));
/** DJI's table as the stock UI logs it at start (ConfigLUT) on 01.00.1600 */
const LUT = "152,159,182,158,289,124,140,141,120,126";
const types = () => run(["types"])[0].map(Number);
const bit = (type: number) => 1 << types().indexOf(type);
/** the indices of rows 0..count-1 that stay in the list; marked: the row the radio mark is on;
 * selected: DJI's selected index; the default count is the table's length */
const shown = (marked: number, hide: number, lut = LUT, count = lut.split(",").length, selected = -1) =>
  run(["shown", lut, String(marked), String(selected), String(hide), String(count)])[0]?.[0] ?? "";
const ALL = () => (1 << types().length) - 1;

test("mod.json has a show_<type> switch per type, in the table's order, all on by default", () => {
  assert.deepEqual(Object.keys(manifest.config!), types().map((t) => `show_${t}`));
  assert.deepEqual(types().join(","), LUT);
  for (const f of Object.values(manifest.config!)) {
    assert.equal(f.type, "bool");
    assert.equal(f.default, true);
    assert.equal(f.live, true);
  }
});

test("nothing hidden shows the whole table", () => {
  assert.equal(shown(7, 0), "0 1 2 3 4 5 6 7 8 9");
});

test("hidden types drop out, the others keep their table indices", () => {
  assert.equal(shown(-1, bit(159) | bit(289) | bit(120)), "0 2 3 5 6 7 9");
});

test("the marked aircraft stays listed when hidden", () => {
  assert.equal(shown(7, bit(141) | bit(140)), "0 1 2 3 4 5 7 8 9");
});

test("a mark outside the table (analog's ANALOG at the table's length) keeps no hidden row", () => {
  assert.equal(shown(10, bit(126) | bit(141), LUT, 11), "0 1 2 3 4 5 6 8 10");
});

test("everything hidden, the mark inside the table: only the marked row stays", () => {
  assert.equal(shown(7, ALL(), LUT, 10, 3), "7");
});

test("everything hidden, the mark on ANALOG: DJI's selected row stays, so the list keeps a tile", () => {
  assert.equal(shown(10, ALL(), LUT, 11, 9), "9 10");
});

test("everything hidden, neither mark nor selection in the table: row 0 stays", () => {
  assert.equal(shown(-1, ALL()), "0");
  assert.equal(shown(10, ALL(), LUT, 11, 10), "0 10");
});

test("a row left visible: the selected row is not kept as well", () => {
  assert.equal(shown(10, ALL() & ~bit(140), LUT, 11, 9), "6 10");
});

test("a type the mod doesn't know is always shown", () => {
  assert.equal(shown(-1, ALL(), "152,999,126"), "1");
});

test("rows past the table (another mod's, like analog's ANALOG) are never left out", () => {
  assert.equal(shown(-1, ALL() & ~bit(152), LUT, 11), "0 10");
  assert.equal(shown(-1, bit(152), "152,126", 4), "1 2 3");
});
