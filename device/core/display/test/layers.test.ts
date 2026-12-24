// The GUI's place in the display's layers (layers.h): never the one dji_arhome's layer has, or the
// display drops the GUI and an app over analog video opens unseen.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { hostC } from "../../../../host/testing.ts";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../../host/leftovers.ts";

const { after, before, test } = hostC;

const HERE = dirname(fileURLToPath(import.meta.url));
const TMP = tmpDir("layers-");
const BIN = join(TMP, "layers");
before(() => {
  execFileSync("cc", ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-o", BIN, resolve(HERE, "layers_driver.c")]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

/** /proc/display/plane as a Goggles 3 prints it; null: the layer is off */
const plane = (id: number, name: string, order: number | null) => `\tplane ${id} - ${name}:
\t\tstatus   : ${order === null ? "user disabled, actually disabled" : "user enabled, actually enabled"}, src: offline
\t\tcrop     : disabled
\t\tblending : ${order === null ? "disabled" : `pos: 0-0, order: ${order}, alpha: pixel, alg: 0`}
`;
const planes = (gfx0: number | null, gfx1: number | null) =>
  "VOP 0 - vop_lcdc0:\n" + plane(4, "video", 0) + plane(5, "gfx0", gfx0) + plane(6, "gfx1", gfx1) +
  "VOP 1 - vop_lcdc1:\n" + plane(4, "video", null) + plane(5, "gfx0", 2) + plane(6, "gfx1", 2);
const place = (text: string, id: number) => +execFileSync(BIN, [String(id)], { input: text }).toString();

test("the GUI keeps its place from power-on while the other layer has its own, is off or is unknown", () => {
  assert.equal(place(planes(2, 1), 5), 2);
  assert.equal(place(planes(2, null), 5), 2, "off, and VOP 1's layer of the same number does not count");
  assert.equal(place("", 5), 2, "/proc/display not readable");
  assert.equal(place(planes(2, 1), 6), 1);
});

test("the GUI goes to the other place when dji_arhome, started again, has the GUI's", () => {
  assert.equal(place(planes(1, 2), 5), 1);
  assert.equal(place(planes(2, 2), 5), 1, "both asked for one place, as seen with the GUI gone from the panel");
});
