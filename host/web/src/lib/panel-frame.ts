import { PANEL_THEME_MESSAGE, type ThemeMode } from "./theme.ts";

const HEIGHT_MESSAGE = "tinkerglass-panel-height";
const MAX_HEIGHT = 1_000_000;

export function panelHeight(event: MessageEvent<unknown>, source: Window | null): number | null {
  if (!source || event.source !== source || !event.data || typeof event.data !== "object") return null;
  const data = event.data as Record<string, unknown>;
  if (data.type !== HEIGHT_MESSAGE || typeof data.height !== "number" ||
      !Number.isFinite(data.height) || data.height < 0 || data.height > MAX_HEIGHT) return null;
  return Math.max(1, Math.ceil(data.height));
}

function panelChineseScript(translations: Record<string, string>): string {
  const table = JSON.stringify(translations).replace(/</g, "\\u003c");
  return `<script>
(() => {
  const exact = ${table};
  const SKIP = "script,style,noscript,template,pre,code,kbd,samp,textarea,[translate='no'],.notranslate";
  const normalize = (value) => value.replace(/\\s+/g, " ").trim();
  const isHan = (value) => /[\\u3400-\\u9fff\\uf900-\\ufaff]/.test(value);
  const written = new WeakMap();
  const writtenAttrs = new WeakMap();
  const ATTRS = ["title", "aria-label", "placeholder", "alt", "aria-description"];
  function skipped(node) { const el = node.parentElement; return !el || !!el.closest(SKIP); }
  function translateNode(node) {
    if (skipped(node)) return;
    const raw = node.data;
    if (written.get(node) === raw) return;
    const normalized = normalize(raw);
    if (!normalized || isHan(normalized) || !/[A-Za-z]/.test(normalized)) return;
    const target = exact[normalized];
    if (target === undefined) return;
    const option = node.parentElement;
    if (option && option.tagName === "OPTION" && !option.hasAttribute("value")) option.setAttribute("value", normalized);
    let leading = raw.match(/^\\s*/)[0], trailing = raw.match(/\\s*$/)[0];
    if (/[，。；：、！？）】》”]$/.test(target)) trailing = "";
    if (/^[，。；：、！？（【《“]/.test(target)) leading = "";
    const output = leading + target + trailing;
    if (output === raw) return;
    written.set(node, output);
    node.data = output;
  }
  function translateAttr(el, name) {
    if (el.closest(SKIP)) return;
    const raw = el.getAttribute(name);
    if (!raw) return;
    if (writtenAttrs.get(el)?.get(name) === raw) return;
    const normalized = normalize(raw);
    if (!normalized || isHan(normalized) || !/[A-Za-z]/.test(normalized)) return;
    const target = exact[normalized];
    if (target === undefined) return;
    const seen = writtenAttrs.get(el) ?? new Map();
    seen.set(name, target);
    writtenAttrs.set(el, seen);
    el.setAttribute(name, target);
  }
  function walk(root) {
    if (root.nodeType === Node.TEXT_NODE) { translateNode(root); return; }
    if (!(root instanceof Element) && root.nodeType !== Node.DOCUMENT_NODE && root.nodeType !== Node.DOCUMENT_FRAGMENT_NODE) return;
    const text = document.createTreeWalker(root, NodeFilter.SHOW_TEXT);
    for (let node = text.nextNode(); node; node = text.nextNode()) translateNode(node);
    if (root instanceof Element) {
      if (root.matches(SKIP)) return;
      for (const name of ATTRS) if (root.hasAttribute(name)) translateAttr(root, name);
    }
    for (const el of root.querySelectorAll ? root.querySelectorAll("*") : []) {
      if (el.closest(SKIP)) continue;
      for (const name of ATTRS) if (el.hasAttribute(name)) translateAttr(el, name);
    }
  }
  function start() {
    walk(document.documentElement);
    new MutationObserver((records) => {
      for (const record of records) {
        if (record.type === "characterData") translateNode(record.target);
        else if (record.type === "attributes") translateAttr(record.target, record.attributeName);
        else for (const added of record.addedNodes) walk(added);
      }
    }).observe(document.documentElement, {
      subtree: true, childList: true, characterData: true, attributes: true,
      attributeFilter: [...ATTRS],
    });
  }
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", start);
  else start();
})();
</script>`;
}

export function panelDocument(html: string, css: string, theme: ThemeMode = "system", translations?: Record<string, string>): string {
  const styles = JSON.stringify(`${css}\nhtml { scrollbar-gutter: auto; overflow: hidden; }\nbody { background: transparent; display: flow-root; }`)
    .replace(/</g, "\\u003c");
  const initialTheme = JSON.stringify(theme).replace(/</g, "\\u003c");
  const themeMessage = JSON.stringify(PANEL_THEME_MESSAGE).replace(/</g, "\\u003c");
  const script = `<script>
(() => {
  const applyTheme = (mode) => {
    if (mode === "light" || mode === "dark") document.documentElement.dataset.theme = mode;
    else delete document.documentElement.dataset.theme;
  };
  applyTheme(${initialTheme});
  window.addEventListener("message", (event) => {
    if (event.source === parent && event.data && event.data.type === ${themeMessage}) applyTheme(event.data.theme);
  });
  document.addEventListener("DOMContentLoaded", () => {
    const style = document.createElement("style");
    style.textContent = ${styles};
    document.head.append(style);
    const body = document.body;
    let last = -1;
    const report = () => {
      const height = Math.ceil(Math.max(body.scrollHeight, body.getBoundingClientRect().height));
      if (height === last) return;
      last = height;
      parent.postMessage({ type: "${HEIGHT_MESSAGE}", height }, "*");
    };
    new ResizeObserver(report).observe(body);
    window.addEventListener("load", report);
    report();
  });
})();
</script>`;
  const localized = translations ? script + panelChineseScript(translations) : script;
  return html.replace(/^(\s*<!doctype\s+html[^>]*>)?/i, (doctype) => doctype + localized);
}
