#!/usr/bin/env node
// Publish the reviewed per-plugin wording for the web app's generic settings
// form and for panels embedded in its sandboxed iframe.
import { readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";

const root = join(import.meta.dirname, "..", "..");
const source = JSON.parse(readFileSync(join(root, "localization/plugins/zh-CN.json"), "utf8"));
const panels = JSON.parse(readFileSync(join(root, "localization/plugins/panels-zh-CN.json"), "utf8"));
const device = JSON.parse(readFileSync(join(root, "localization/device/zh-CN.json"), "utf8")).exact;
const normalized = (s) => s.replace(/\s+/g, " ").trim();
const mods = {};
for (const [id, entries] of Object.entries(source.mods)) {
  mods[id] = {};
  for (const [from, to] of Object.entries(entries)) mods[id][normalized(from)] = to;
}
for (const [id, entries] of Object.entries(panels.mods)) {
  mods[id] ??= {};
  for (const [from, to] of Object.entries(entries)) mods[id][normalized(from)] = to;
}
const shared = Object.fromEntries(Object.entries(device).map(([from, to]) => [normalized(from), to]));
writeFileSync(join(root, "host/web/src/lib/zh-cn/plugin-text.json"),
  JSON.stringify({ shared, mods }, null, 2) + "\n");
console.log(`plugin text: ${Object.keys(mods).length} plugins, ${Object.values(mods).reduce((n, m) => n + Object.keys(m).length, 0)} scoped + ${Object.keys(shared).length} shared entries`);
