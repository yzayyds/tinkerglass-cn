#!/usr/bin/env node
// Static safety checks for the Chinese device overlay and its small glyph
// atlases. This complements the host preview; it does not touch goggles.
import { readFileSync, statSync } from "node:fs";
import { join } from "node:path";

const root = join(import.meta.dirname, "..", "..");
const fontDir = join(root, "device/lib/ui/font");
const required = new Set();
for (let cp = 32; cp < 127; cp++) required.add(cp);
for (const character of readFileSync(join(fontDir, "zh-chars.txt"), "utf8")) {
  if (character.codePointAt(0) > 0x7f) required.add(character.codePointAt(0));
}
const names = ["body", "strong", "small", "title", "mono"];
let failed = false;
for (const name of names) {
  const path = join(fontDir, `${name}.tgf`);
  const data = readFileSync(path);
  const count = data.readUInt16LE(10);
  const glyphs = new Set();
  for (let i = 0; i < count; i++) glyphs.add(data.readUInt32LE(16 + i * 20));
  const missing = [...required].filter((cp) => !glyphs.has(cp));
  const size = statSync(path).size;
  if (missing.length || size > 4 * 1024 * 1024) failed = true;
  console.log(`${name}.tgf: ${count} glyphs, ${(size / 1024).toFixed(0)} KiB` +
    (missing.length ? `, MISSING ${missing.length} codepoints` : ", complete") +
    (size > 4 * 1024 * 1024 ? ", exceeds 4 MiB" : ""));
}
const license = readFileSync(join(fontDir, "OFL.txt"), "utf8");
if (!license.includes("Atkinson") || !license.includes("Noto Sans SC")) {
  console.error("OFL.txt lacks one of the font attributions");
  failed = true;
}
const table = readFileSync(join(root, "device/lib/ui/zh_cn_table.h"), "utf8");
for (const requiredString of ["显示", "网络", "设置", "状态"]) {
  if (!table.includes(requiredString)) { console.error(`device table lacks ${requiredString}`); failed = true; }
}
if (failed) process.exit(1);
console.log("font coverage, atlas limits, attribution and device table: OK");
