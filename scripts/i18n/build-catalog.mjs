#!/usr/bin/env node
// Generate the runtime English → Chinese overlay for plugin metadata from the
// reviewed localization/catalog/zh-CN.json. The source snapshot is kept beside
// it so a sync can report new/changed upstream text instead of showing a stale
// translation. Only text that exactly matches the snapshot is mapped.
import { readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";

const root = join(import.meta.dirname, "..", "..");
const source = JSON.parse(readFileSync(join(root, "localization/catalog/source.json"), "utf8"));
const translated = JSON.parse(readFileSync(join(root, "localization/catalog/zh-CN.json"), "utf8"));
const normalize = (value) => value.replace(/\s+/g, " ").trim();
const exact = new Map();
const conflicts = [];
let added = 0;
let skipped = 0;
const missing = [];

function add(english, chinese, where) {
  const from = normalize(english);
  const to = normalize(chinese);
  if (!from || !to) return;
  if (from === to) { skipped++; return; }
  const old = exact.get(from);
  if (old !== undefined && old !== to) conflicts.push({ from, old, to, where });
  else if (old === undefined) { exact.set(from, to); added++; }
  else skipped++;
}

for (const mod of source) {
  const zh = translated[mod.id];
  if (!zh) { missing.push(mod.id); continue; }
  add(mod.name, zh.name ?? mod.name, `${mod.id}.name`);
  add(mod.summary, zh.summary ?? mod.summary, `${mod.id}.summary`);
  add(mod.description, zh.description ?? mod.description, `${mod.id}.description`);
  if ((zh.capabilities?.length ?? 0) !== mod.capabilities.length) {
    throw new Error(`${mod.id}: translation has ${zh.capabilities?.length ?? 0}/${mod.capabilities.length} capabilities`);
  }
  mod.capabilities.forEach((capability, index) => add(capability, zh.capabilities[index], `${mod.id}.capabilities[${index}]`));
}

if (conflicts.length) {
  console.error(JSON.stringify(conflicts, null, 2));
  throw new Error(`${conflicts.length} conflicting translations`);
}
if (missing.length) console.error("missing localization entries (left in English):", missing.join(", "));
const sorted = Object.fromEntries([...exact].sort(([a], [b]) => a.localeCompare(b)));
writeFileSync(join(root, "host/web/src/lib/zh-cn/catalog.json"), JSON.stringify({ exact: sorted }, null, 2) + "\n");
console.log(`catalog overlay: ${added} entries, ${skipped} identities, ${missing.length} mods without translations`);
