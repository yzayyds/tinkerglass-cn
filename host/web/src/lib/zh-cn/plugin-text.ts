// Scoped wording for plugin-owned manifest fields and sandboxed panel bodies.
// Unlike the page-level overlay this is display-only and keeps raw option
// values intact (the settings form writes value={option} explicitly).
import data from "./plugin-text.json" with { type: "json" };
import { allExactTranslations, zh } from "./index.ts";

type TextTable = { shared: Record<string, string>; mods: Record<string, Record<string, string>> };
const { shared, mods } = data as TextTable;
const clean = (s: string) => s.replace(/\s+/g, " ").trim();

/** Translate one label shown for a particular installed plugin. */
export function pluginText(id: string, source: string): string {
  const normalized = clean(source);
  return mods[id]?.[normalized] ?? shared[normalized] ?? zh(source);
}

/** Exact strings used inside the sandboxed panel's own document. */
export function pluginPanelText(id: string): Record<string, string> {
  return { ...shared, ...allExactTranslations(), ...(mods[id] ?? {}) };
}
