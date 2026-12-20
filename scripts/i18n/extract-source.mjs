#!/usr/bin/env node
// Inventory of source text that can become visible in the web UI. This is a
// development aid for the Chinese overlay; it does not modify the upstream app.
import { readFileSync, readdirSync, statSync } from "node:fs";
import { join, relative } from "node:path";
import ts from "typescript";
import { parse } from "svelte/compiler";

const root = join(import.meta.dirname, "..", "..");
const web = join(root, "host", "web", "src");
const core = join(root, "host", "core", "src");
const out = [];
const seen = new Map();

function walkFiles(dir, exts, acc = []) {
  for (const name of readdirSync(dir)) {
    const path = join(dir, name);
    if (statSync(path).isDirectory()) walkFiles(path, exts, acc);
    else if (exts.some((ext) => name.endsWith(ext))) acc.push(path);
  }
  return acc;
}

function normalize(text) {
  return text.replace(/\s+/g, " ").trim();
}

function add(text, path, node, kind) {
  const value = normalize(text);
  if (!value || !/\p{L}/u.test(value) || value.length < 2) return;
  const line = node?.start != null ? readFileSync(path, "utf8").slice(0, node.start).split("\n").length : 0;
  const key = value;
  const prev = seen.get(key);
  if (prev) {
    if (!prev.files.includes(`${relative(root, path)}:${line}`) && prev.files.length < 3) {
      prev.files.push(`${relative(root, path)}:${line}`);
    }
    return;
  }
  const item = { key, kind, files: [`${relative(root, path)}:${line}`] };
  seen.set(key, item);
  out.push(item);
}

function walkNode(node, visit) {
  if (!node || typeof node !== "object") return;
  visit(node);
  for (const [key, value] of Object.entries(node)) {
    if (key === "parent" || key === "loc" || key === "start" || key === "end") continue;
    if (Array.isArray(value)) {
      for (const item of value) if (item && typeof item === "object") walkNode(item, visit);
    } else if (value && typeof value === "object" && typeof value.type === "string") {
      walkNode(value, visit);
    }
  }
}

function stringsFromTs(path, text, start = 0, end = text.length) {
  const source = ts.createSourceFile(path, text, ts.ScriptTarget.Latest, true, ts.ScriptKind.TS);
  function visit(node) {
    const inside = node.getStart(source, false) >= start && node.getEnd() <= end;
    if (inside && (ts.isStringLiteral(node) || ts.isNoSubstitutionTemplateLiteral(node))) {
      add(node.text, path, node, "ts-string");
    }
    if (inside && ts.isTemplateExpression(node)) {
      // The static pieces can be sentences split by an interpolation. They are
      // reported so the browser audit can decide whether a pattern is needed.
      add(node.head.text, path, node.head, "ts-template-head");
      for (const span of node.templateSpans) add(span.literal.text, path, span.literal, "ts-template");
    }
    ts.forEachChild(node, visit);
  }
  visit(source);
}

for (const path of walkFiles(web, [".ts"])) {
  if (path.endsWith(".d.ts")) continue;
  stringsFromTs(path, readFileSync(path, "utf8"));
}

for (const path of walkFiles(web, [".svelte"])) {
  const text = readFileSync(path, "utf8");
  const ast = parse(text, { modern: true });
  walkNode(ast.fragment, (node) => {
    if (node.type === "Text") add(node.data, path, node, "svelte-text");
    if (node.type === "Attribute" && typeof node.value === "string") add(node.value, path, node, "svelte-attr");
    if (node.type === "Attribute" && Array.isArray(node.value)) {
      for (const part of node.value) if (part.type === "Text") add(part.data, path, part, "svelte-attr");
    }
    if (node.type === "ExpressionTag") stringsFromTs(path, text, node.expression.start, node.expression.end);
  });
  walkNode(ast.instance, (node) => {
    if (node.type === "Text") stringsFromTs(path, text, node.start, node.end);
  });
  walkNode(ast.module, (node) => {
    if (node.type === "Text") stringsFromTs(path, text, node.start, node.end);
  });
}

// Shared code can throw or format messages that the web UI displays.
for (const path of walkFiles(core, [".ts"])) {
  if (path.endsWith(".d.ts") || path.includes(`${join("core", "src", "gen")}`)) continue;
  stringsFromTs(path, readFileSync(path, "utf8"));
}

// Show only human-prose candidates by default. --all prints every literal for
// tuning the heuristic; the browser audit remains the source of truth.
const all = process.argv.includes("--all");
const likely = out.filter(({ key }) => {
  if (all) return true;
  if (/^(?:[a-z][A-Za-z0-9]*|[A-Z_]+|[a-z0-9_-]+)$/.test(key) && !/^(?:[A-Z][a-z]+)$/.test(key)) return false;
  if (/^(?:https?:|mailto:|www\.)/.test(key)) return false;
  if (/^[.#/]?[A-Za-z0-9_:/.[\]()"= -]+$/.test(key) && /[.#_/\\]/.test(key) && !/\s/.test(key)) return false;
  if (/^(?:[a-z]+(?:[A-Z][a-z]*)+)$/.test(key)) return false;
  if (key.length > 500) return false;
  return true;
});
const target = process.argv.find((arg) => !arg.startsWith("-") && arg.endsWith(".json"));
if (target) {
  const { mkdirSync, writeFileSync } = await import("node:fs");
  const { dirname } = await import("node:path");
  mkdirSync(dirname(target), { recursive: true });
  writeFileSync(target, JSON.stringify(likely, null, 2) + "\n");
  console.error(`wrote ${likely.length} candidates (${out.length} total) to ${target}`);
} else {
  for (const { key, kind, files } of likely) process.stdout.write(`${kind}\t${files[0]}\t${JSON.stringify(key)}\n`);
  console.error(`${likely.length} candidates, ${out.length} total`);
}
