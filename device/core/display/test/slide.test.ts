// The popup's slide-in (slide.h): from off the right edge onto its place, fast at first, and
// exactly on its place once the time is up.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { hostC } from "../../../../host/testing.ts";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../../host/leftovers.ts";
import device from "../../../../contract/device.json" with { type: "json" };

const { after, before, test } = hostC;

const HERE = dirname(fileURLToPath(import.meta.url));
const TMP = tmpDir("slide-");
const BIN = join(TMP, "slide");
before(() => {
  execFileSync("cc", ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-o", BIN, resolve(HERE, "slide_driver.c")]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

/** x at t = -1, 0, 1 .. dur + 1 */
const xs = (from: number, to: number, dur: number) =>
  execFileSync(BIN, [String(from), String(to), String(dur)]).toString().trim().split("\n").map(Number);

test("the console's slide: starts off screen, ends on its place, never moves back", () => {
  const dur = device.limits.popup_slide_ms, from = device.screen.w, to = 340;
  const x = xs(from, to, dur);
  assert.equal(x[0], from, "before the start");
  assert.equal(x[1], from, "at the start: off the right edge");
  assert.equal(x.at(-2), to, "at the end");
  assert.equal(x.at(-1), to, "after the end");
  for (let i = 1; i < x.length; i++) assert.ok(x[i] <= x[i - 1], `t=${i - 1}: ${x[i]} after ${x[i - 1]}`);
});

test("ease-out: past seven eighths of the way at half time", () => {
  const x = xs(1000, 0, 200);
  assert.ok(x[1 + 100] <= 125, `at half time: ${x[101]}`);
});

test("a slow UI makes the slide longer, not its steps bigger", () => {
  const rounds = (ms: number) => execFileSync(BIN, ["1920", "340", "220", String(ms)]).toString().trim().split("\n").map(Number);
  assert.equal(rounds(16).length, 14, "at full speed: 220 ms");
  assert.deepEqual(rounds(120), rounds(34), "a 120 ms round moves the card as a 34 ms one does");
  assert.equal(rounds(120).at(-1), 340);
});
