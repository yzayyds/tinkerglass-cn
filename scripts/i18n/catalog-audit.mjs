#!/usr/bin/env node
// Exercise the marketplace, cards and a detail view in the real Chinese app
// without depending on the public proxy's latency. Playwright fulfils the
// public catalog API with its snapshot; local links, Svelte and the overlay
// are the real running app. Requires a dev server and DEV-only demo state.
//
//   TG_BASE_URL=http://localhost:5173 TG_REPOS_JSON=/path/to/repos.json \
//   PLAYWRIGHT_CORE=/path/to/playwright-core node scripts/i18n/catalog-audit.mjs
import { mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { pathToFileURL } from "node:url";

const core = process.env.PLAYWRIGHT_CORE || "playwright-core";
const { chromium } = await import(core.includes(":\\") ? pathToFileURL(resolve(core)).href : core);
const base = process.env.TG_BASE_URL || "http://localhost:5173";
const browserPath = process.env.CHROME || process.env.EDGE || "C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe";
const shots = process.env.TG_SHOTS || join(tmpdir(), "tinkerglass-zh-catalog");
const repos = process.env.TG_REPOS_JSON ? readFileSync(process.env.TG_REPOS_JSON, "utf8") : await (await fetch("https://api.tinkerglass.org/repos")).text();
JSON.parse(repos);
mkdirSync(shots, { recursive: true });

const browser = await chromium.launch({ executablePath: browserPath, headless: true });
const page = await browser.newPage({ viewport: { width: 1400, height: 1000 }, colorScheme: "light" });
const errors = [];
page.on("pageerror", (error) => errors.push(String(error)));
page.on("console", (message) => { if (message.type() === "error") errors.push(message.text()); });
const cors = { "access-control-allow-origin": "*", "content-type": "application/json" };
await page.route("https://api.tinkerglass.org/**", async (route) => {
  const request = route.request();
  const path = new URL(request.url()).pathname;
  if (request.method() === "OPTIONS") return route.fulfill({ status: 204, headers: cors });
  if (path === "/repos") return route.fulfill({ status: 200, headers: cors, body: repos });
  if (path.endsWith("/-/stars")) return route.fulfill({ status: 200, headers: cors, body: "{\"stars\":0}" });
  if (path.includes("/-/mods/") && path.endsWith("/downloads")) return route.fulfill({ status: 200, headers: cors, body: "{\"downloads\":123}" });
  if (path.includes("/attestations")) return route.fulfill({ status: 200, headers: cors, body: "{\"bundles\":[],\"githubIds\":[],\"next\":null}" });
  console.log("UNMOCKED", path);
  return route.fulfill({ status: 404, headers: cors, body: "{\"error\":\"not mocked in this audit\"}" });
});

const report = {};
try {
  await page.goto(`${base}/app/?demo=more`, { waitUntil: "domcontentloaded", timeout: 45000 });
  await page.waitForTimeout(2000);
  // The fake demo device does not implement indexed installed metadata, which
  // would block the marketplace with an error. An empty installed snapshot is
  // enough to exercise cards; the app's rendering and translation stay real.
  await page.evaluate(async () => {
    const m = await import("/src/lib/app.svelte.ts");
    const version = m.app.bundle?.meta.version ?? "0.5.0-dev";
    m.app.installedSnapshot = async () => ({ dir: `v${version}`, version, ram: false, mods: [] });
    m.app.allowUntrusted = true;
  });
  await page.locator(".tabs button").nth(2).click(); // 更多
  await page.waitForTimeout(800);
  await page.screenshot({ path: join(shots, "more.png"), fullPage: true });
  report.more = (await page.locator("body").innerText()).slice(0, 12000);
  report.morePending = await page.evaluate(() => window.__TG_ZH__?.pending() ?? null);
  await page.locator(".tabs button").nth(0).click(); // 插件
  await page.waitForTimeout(500);
  await page.locator("button").filter({ hasText: "添加或移除插件" }).first().click();
  await page.waitForSelector("article.available", { timeout: 30000 });
  await page.waitForTimeout(1000);
  await page.screenshot({ path: join(shots, "catalog.png"), fullPage: true });
  report.cards = await page.locator("article.available").count();
  report.items = await page.locator("article.available").evaluateAll((cards) => cards.map((card) => ({
    name: card.querySelector("h3")?.textContent?.trim(),
    author: card.querySelector(".byline")?.textContent?.trim(),
    summary: card.querySelector(".summary")?.textContent?.trim(),
    version: card.querySelector("select option:checked")?.textContent?.trim(),
    origin: card.querySelector(".origin")?.textContent?.trim(),
    href: card.querySelector("h3 a")?.getAttribute("href"),
  })));
  report.visible = (await page.locator("body").innerText()).slice(0, 12000);
  report.pending = await page.evaluate(() => window.__TG_ZH__?.pending() ?? null);
  console.log(`cards=${report.cards} pending=${report.pending?.length}`);
  console.log(report.visible.slice(0, 5500));
  console.log("PENDING:");
  for (const value of report.pending ?? []) console.log("  " + JSON.stringify(value));

  // Open the first card's detail view; its data comes from the same mocked catalog.
  const href = await page.locator("article.available h3 a").first().getAttribute("href");
  if (href) {
    await page.goto(new URL(href, base).href, { waitUntil: "domcontentloaded", timeout: 45000 });
    await page.waitForTimeout(3000);
    await page.screenshot({ path: join(shots, "detail.png"), fullPage: true });
    report.detail = (await page.locator("body").innerText()).slice(0, 16000);
    report.detailPending = await page.evaluate(() => window.__TG_ZH__?.pending() ?? null);
    console.log("\n=== DETAIL ===\n" + report.detail.slice(0, 7000));
    console.log("DETAIL PENDING:");
    for (const value of report.detailPending ?? []) console.log("  " + JSON.stringify(value));
  }
} catch (error) {
  report.failure = String(error);
  console.log("FAILED", String(error));
  await page.screenshot({ path: join(shots, "failure.png"), fullPage: true }).catch(() => {});
} finally {
  report.errors = errors;
  report.failure && errors.length && console.log("ERRORS", errors.join("\n"));
  writeFileSync(join(shots, "audit.json"), JSON.stringify(report, null, 2) + "\n");
  await browser.close();
}
