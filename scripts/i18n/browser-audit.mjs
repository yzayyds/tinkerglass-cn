#!/usr/bin/env node
// Harness-agnostic browser smoke test / screenshot capture for the Chinese web
// overlay. PLAYWRIGHT_CORE points at a playwright-core installation; CHROME or
// EDGE at a Chromium-based browser. No browser is bundled by this repository.
import { mkdirSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { pathToFileURL } from "node:url";

const core = process.env.PLAYWRIGHT_CORE || "playwright-core";
const { chromium } = await import(core.startsWith(".") || core.includes(":\\") ? pathToFileURL(resolve(core)).href : core);
const browserPath = process.env.CHROME || process.env.EDGE
  || "C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe";
const base = process.env.TG_BASE_URL || "http://127.0.0.1:4173";
const shots = process.env.TG_SHOTS || join(tmpdir(), "tinkerglass-zh-audit");
const wanted = (process.argv.slice(2).length ? process.argv.slice(2) : ["home: /", "about: /about/", "mods: /mods/", "app: /app/"]);
mkdirSync(shots, { recursive: true });

const browser = await chromium.launch({ executablePath: browserPath, headless: true });
const report = [];
for (const entry of wanted) {
  const split = entry.indexOf(":");
  const name = split < 0 ? entry : entry.slice(0, split);
  const path = split < 0 ? entry : entry.slice(split + 1).trim();
  const page = await browser.newPage({
    viewport: { width: Number(process.env.TG_WIDTH || 1360), height: Number(process.env.TG_HEIGHT || 950) },
    colorScheme: process.env.TG_COLOR_SCHEME || "light",
  });
  const errors = [];
  page.on("pageerror", (error) => errors.push(String(error)));
  page.on("console", (message) => { if (message.type() === "error") errors.push(message.text()); });
  let status = null;
  try {
    const response = await page.goto(base + path, { waitUntil: "domcontentloaded", timeout: 45000 });
    status = response?.status() ?? null;
    await page.waitForTimeout(Number(process.env.TG_SETTLE_MS || 3500));
    await page.screenshot({ path: join(shots, `${name}.png`), fullPage: true });
    const snapshot = await page.evaluate(() => ({
      lang: document.documentElement.lang,
      title: document.title,
      text: document.body.innerText,
      state: document.readyState,
      overflow: document.documentElement.scrollWidth > window.innerWidth,
      zh: (window).__TG_ZH__ ? {
        ready: window.__TG_ZH__.ready,
        translated: window.__TG_ZH__.translated(),
        pending: window.__TG_ZH__.pending(),
      } : null,
    }));
    report.push({ name, path, status, errors, ...snapshot });
  } catch (error) {
    report.push({ name, path, status, errors: [...errors, String(error)] });
  }
  await page.close();
}
await browser.close();
writeFileSync(join(shots, "audit.json"), JSON.stringify(report, null, 2) + "\n");
for (const item of report) {
  console.log(`=== ${item.name} ${item.path} status=${item.status} lang=${item.lang} overflow=${item.overflow} title=${JSON.stringify(item.title)} ===`);
  console.log((item.text || "").slice(0, Number(process.env.TG_SHOW_CHARS || 4500)));
  if (process.env.TG_SHOW_PENDING === "1" && item.zh) {
    console.log(`ZH ready=${item.zh.ready} translated=${item.zh.translated} pending=${item.zh.pending.length}`);
    for (const value of item.zh.pending) console.log(`  UNTRANSLATED ${JSON.stringify(value)}`);
  }
  if (item.errors?.length) console.log("ERRORS:", item.errors.join(" | "));
}
console.log(`screenshots: ${shots}`);
