// Report English source strings that do not yet have a dictionary entry or a
// rule. This is deliberately a heuristic inventory: the browser audits in
// this directory are the source of truth for what actually becomes visible.
//
//   node scripts/i18n/extract-source.mjs "$TMPDIR/ui-strings.json"
//   pnpm exec tsx scripts/i18n/coverage.ts "$TMPDIR/ui-strings.json"
import { readFileSync } from "node:fs";
import { zh } from "../../host/web/src/lib/zh-cn/index.ts";

const file = process.argv[2];
if (!file) throw new Error("usage: tsx scripts/i18n/coverage.ts <extract-source output>");
const items = JSON.parse(readFileSync(file, "utf8")) as { key: string; kind: string; files: string[] }[];
const missing = items.filter((item) =>
  !item.files[0].includes("zh-cn") && item.kind !== "svelte-attr" &&
  (item.kind === "svelte-text" || (item.kind.startsWith("ts-") && item.files[0].includes("host\\web"))) &&
  zh(item.key) === item.key);
for (const item of missing) console.log(`${item.kind}\t${item.files[0]}\t${JSON.stringify(item.key)}`);
console.error(`${missing.length} untranslated web candidates (includes code, identifiers and product names)`);
