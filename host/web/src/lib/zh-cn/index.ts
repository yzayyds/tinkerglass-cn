// Simplified Chinese overlay for the upstream web UI.
//
// The app keeps its upstream DOM, styles and behaviour. This module only
// replaces display text after Svelte renders it, which means upstream changes
// can be merged without editing every component. Strings without a translation
// deliberately stay in English: a stale dictionary entry can never change app
// state, and new upstream text is easy to audit from the browser.
import ui from "./ui.json" with { type: "json" };
import app from "./app.json" with { type: "json" };
import catalog from "./catalog.json" with { type: "json" };
import { rules } from "./rules.ts";

export const LOCALE = "zh-CN";
export const SOURCE_LOCALE = "en";

type Dictionary = { exact: Record<string, string> };

// Later files add domain vocabulary; exact UI sentences win over smaller terms.
const dictionaries: Dictionary[] = [ui as Dictionary, app as Dictionary, catalog as Dictionary];

const exact = new Map<string, string>();
for (const dictionary of dictionaries) {
  for (const [source, translated] of Object.entries(dictionary.exact)) {
    exact.set(source.replace(/\s+/g, " ").trim(), translated);
  }
}

/** Read-only snapshot for contexts whose DOM is in a sandboxed iframe. */
export function allExactTranslations(): Record<string, string> {
  return Object.fromEntries(exact);
}

const SKIP = [
  "script", "style", "noscript", "template", "pre", "code", "kbd", "samp",
  "textarea", ".xterm", "[contenteditable='true']", "[translate='no']", ".notranslate",
].join(",");
const TRANSLATED_ATTRIBUTES = ["title", "aria-label", "placeholder", "alt", "aria-description"] as const;

let observer: MutationObserver | undefined;
let active = false;
const written = new WeakMap<Node, string>();
const writtenAttributes = new WeakMap<Element, Map<string, string>>();
const missing = new Set<string>();
let translatedCount = 0;

const isHan = (value: string) => /[\u3400-\u9fff\uf900-\ufaff]/.test(value);

function lookup(source: string): string | undefined {
  const direct = exact.get(source);
  if (direct !== undefined) return direct;
  for (const [pattern, replacement] of rules) {
    const output = source.replace(pattern, (...args: any[]) =>
      typeof replacement === "string"
        ? replacement.replace(/\$(\d+)/g, (_: string, index: string) => args[Number(index)] ?? "")
        : replacement(args[0], ...args.slice(1, -2).map((value: unknown) => value === undefined ? "" : String(value))),
    );
    if (output !== source) return output;
  }
  // Svelte often appends an ellipsis through a separate expression ("Working…").
  if (source.endsWith("…")) {
    const stem = lookup(source.slice(0, -1).trim());
    if (stem !== undefined) return stem + "…";
  }
  // Detail-page titles add the project name to the (translated) mod name.
  if (source.endsWith(" — tinkerglass")) {
    const title = lookup(source.slice(0, -" — tinkerglass".length));
    if (title !== undefined) return title + " — tinkerglass";
  }
  return undefined;
}

/** Translate one normalized display string. Exported for unit tests. */
export function zh(source: string): string {
  const normalized = source.replace(/\s+/g, " ").trim();
  if (!normalized || isHan(normalized)) return source;
  return lookup(normalized) ?? source;
}

function skipped(node: Node): boolean {
  const element = node.parentElement;
  if (!element) return true;
  if (element.closest(SKIP)) return true;
  return false;
}

function translateNode(node: Text): void {
  if (skipped(node)) return;
  const raw = node.data;
  if (written.get(node) === raw) return;
  const normalized = raw.replace(/\s+/g, " ").trim();
  if (!normalized || isHan(normalized) || !/[A-Za-z]/.test(normalized)) return;
  const target = lookup(normalized);
  if (target === undefined) {
    if (normalized.length >= 2) missing.add(normalized);
    return;
  }
  let leading = raw.match(/^\s*/)?.[0] ?? "";
  let trailing = raw.match(/\s*$/)?.[0] ?? "";
  // Chinese punctuation already separates phrases; keeping the source's
  // inter-element spaces here produces a visible gap after "，" or "。".
  if (/[，。；：、！？）】》”]$/.test(target)) trailing = "";
  if (/^[，。；：、！？（【《“]/.test(target)) leading = "";
  const output = leading + target + trailing;
  if (output === raw) return;
  written.set(node, output);
  node.data = output;
  translatedCount++;
}

function translateAttribute(element: Element, name: string): void {
  const isDescription = name === "content" && element.tagName === "META" && element.getAttribute("name") === "description";
  if (!isDescription && !(TRANSLATED_ATTRIBUTES as readonly string[]).includes(name)) return;
  if (element.closest(SKIP)) return;
  const raw = element.getAttribute(name);
  if (!raw) return;
  if (writtenAttributes.get(element)?.get(name) === raw) return;
  const normalized = raw.replace(/\s+/g, " ").trim();
  if (!normalized || isHan(normalized) || !/[A-Za-z]/.test(normalized)) return;
  const target = lookup(normalized);
  if (target === undefined) {
    if (normalized.length >= 2) missing.add(normalized);
    return;
  }
  const leading = raw.match(/^\s*/)?.[0] ?? "";
  const trailing = raw.match(/\s*$/)?.[0] ?? "";
  const output = leading + target + trailing;
  if (output === raw) return;
  const seen = writtenAttributes.get(element) ?? new Map<string, string>();
  seen.set(name, output);
  writtenAttributes.set(element, seen);
  element.setAttribute(name, output);
  translatedCount++;
}

function translateMeta(element: Element): void {
  if (element.tagName === "META" && element.getAttribute("name") === "description") {
    translateAttribute(element, "content");
  }
}

function walk(root: Node): void {
  if (root.nodeType === Node.TEXT_NODE) {
    translateNode(root as Text);
    return;
  }
  if (!(root instanceof Element) && root.nodeType !== Node.DOCUMENT_NODE && root.nodeType !== Node.DOCUMENT_FRAGMENT_NODE) return;
  if (root instanceof Element) {
    if (root.matches(SKIP)) return;
    for (const name of TRANSLATED_ATTRIBUTES) if (root.hasAttribute(name)) translateAttribute(root, name);
    translateMeta(root);
  }
  const text = document.createTreeWalker(root, NodeFilter.SHOW_TEXT);
  for (let node = text.nextNode(); node; node = text.nextNode()) translateNode(node as Text);
  if (root instanceof Element) {
    for (const element of root.querySelectorAll("*")) {
      if (element.closest(SKIP)) continue;
      for (const name of TRANSLATED_ATTRIBUTES) if (element.hasAttribute(name)) translateAttribute(element, name);
      translateMeta(element);
    }
  }
}

function start(): void {
  if (active || typeof window === "undefined") return;
  active = true;
  document.documentElement.lang = LOCALE;
  const meta = document.createElement("meta");
  meta.name = "tg-locale";
  meta.content = LOCALE;
  document.head.append(meta);
  translateCountersReset();
  walk(document.documentElement);
  observer = new MutationObserver((records) => {
    for (const record of records) {
      if (record.type === "characterData") translateNode(record.target as Text);
      else if (record.type === "attributes") translateAttribute(record.target as Element, record.attributeName ?? "");
      else {
        for (const added of record.addedNodes) walk(added);
      }
    }
  });
  observer.observe(document.documentElement, {
    subtree: true, childList: true, characterData: true, attributes: true,
    attributeFilter: ["title", "aria-label", "placeholder", "alt", "aria-description", "content"],
  });
  Object.assign(window, {
    __TG_ZH__: {
      locale: LOCALE,
      ready: true,
      translated: () => translatedCount,
      pending: () => [...missing].sort((a, b) => a.localeCompare(b)),
    },
  });
  document.documentElement.dataset.tgLocale = LOCALE;
}

function stop(): void {
  observer?.disconnect();
  observer = undefined;
  active = false;
  delete document.documentElement.dataset.tgLocale;
}

function translateCountersReset(): void {
  translatedCount = 0;
  missing.clear();
}

/** Install the observer and translate what is already on the page. */
export function startChineseTranslation(): () => void {
  start();
  return stop;
}

/** Source strings the current page showed without a translation. */
export function pendingChineseTranslations(): string[] {
  return [...missing].sort((a, b) => a.localeCompare(b));
}
