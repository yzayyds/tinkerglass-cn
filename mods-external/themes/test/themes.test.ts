import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { test } from "node:test";
import contract from "../contract.json" with { type: "json" };

const HERE = dirname(fileURLToPath(import.meta.url));
const MOD = resolve(HERE, "..");
const PLATFORM = process.env.TG_PLATFORM ?? resolve(MOD, "../tinkerglass");
const manifestJson = JSON.parse(readFileSync(join(MOD, "mod.json"), "utf8"));

const modImport = (rel: string) => import(pathToFileURL(join(PLATFORM, rel)).href);

test("stock hooks, custom.conf, and dynamic run/ui/palette updates work end-to-end", async (t) => {
  const { ccSanitized } = await modImport("host/testing.ts");
  const { tmpDir } = await modImport("host/leftovers.ts");
  if (process.platform !== "linux") {
    t.skip("requires Linux cc");
    return;
  }
  const tmp = tmpDir("theme-");
  try {
    const bin = join(tmp, "driver");
    ccSanitized(bin, join(HERE, "driver.c"), [
      "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-parameter",
      "-I", MOD, "-I", join(PLATFORM, "device/sdk"),
    ]);
    execFileSync(bin, [], { env: { ...process.env, TG_TEST_RUN_DIR: tmp }, stdio: "inherit" });
  } finally {
    rmSync(tmp, { recursive: true, force: true });
  }
});

test("manifest validates with live palette config and custom.conf data slot", async () => {
  const { needsReload, validateManifest } = await modImport("host/core/src/mod/manifest.ts");
  const { settingsText } = await modImport("host/core/src/plan.ts");
  const manifest = validateManifest(manifestJson);
  assert.equal(manifest.schema, 3);
  assert.equal(manifest.sdk, "^1.3.0");
  assert.equal(manifest.requires?.["core.settings"], "^1.5.0");
  assert.equal(manifest.default, false);
  const config = manifest.config!;
  assert.deepEqual(config.palette.options, contract.theme.names);
  assert.equal(config.palette.default, "Tinkerglass");
  assert.equal(needsReload(manifest, ["palette", "dark"]), false);
  assert.equal(config.dark.default, true);
  assert.deepEqual(config.dark.when, { palette: contract.theme.names.filter((n) => n !== "Original" && n !== "Custom") });
  assert.equal(manifest.data?.custom.file, "custom.conf");
  const lines = settingsText([{ id: manifest.id, manifest, files: [] } as never]);
  assert.match(lines, /^live\tthemes\tpalette$/m);
  assert.match(lines, /^live\tthemes\tdark$/m);
});

const key = (name: string) => name.toLowerCase().replace(/[^a-z0-9]/g, "_");
const named = contract.theme.names.filter((n) => n !== "Original" && n !== "Custom").map(key);

const luminance = (argb: number) => [16, 8, 0].map((s) => {
  const v = ((argb >>> s) & 255) / 255;
  return v <= 0.04045 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4;
}).reduce((n, v, i) => n + v * [0.2126, 0.7152, 0.0722][i], 0);
const contrast = (a: number, b: number) =>
  (Math.max(luminance(a), luminance(b)) + 0.05) / (Math.min(luminance(a), luminance(b)) + 0.05);

test("every palette has a light variant, and a style has a value for each tg_style field", () => {
  assert.deepEqual(Object.keys(contract.theme_light), named);
  for (const block of [contract.theme_style, contract.theme_light_style])
    for (const [name, style] of Object.entries(block)) {
      assert.ok(named.includes(name), name);
      assert.equal(style.length, contract.theme.style_fields.length, name);
    }
  assert.deepEqual(Object.keys(contract.theme_style), Object.keys(contract.theme_light_style));
  for (const [name, colors] of Object.entries(contract.theme_console)) {
    assert.ok(named.includes(name), name);
    assert.equal(colors.length, contract.theme.roles.length, name);
  }
});

test("each named palette keeps body text and selected controls readable", () => {
  const all = [...named.map((n) => [n, (contract.theme as unknown as Record<string, number[]>)[n]] as const),
               ...named.map((n) => [`${n} (light)`, (contract.theme_light as Record<string, number[]>)[n]] as const)];
  for (const [name, colors] of all) {
    assert.equal(colors.length, contract.theme.roles.length, name);
    const at = (role: string) => colors[contract.theme.roles.indexOf(role)];
    for (const fg of ["text", "muted"])
      for (const bg of ["card", "rail", "tile", "selection", "chip"])
        assert.ok(contrast(at(fg), at(bg)) >= 4.5, `${name}: ${fg} on ${bg}`);
    assert.ok(contrast(at("accent"), at("accent_ink")) >= 4.5, name);
  }
});

test("standalone panel renders active theme preview, selector, and conditional Custom pickers", async () => {
  const { validateManifest } = await modImport("host/core/src/mod/manifest.ts");
  const { compile } = await modImport("node_modules/svelte/src/compiler/index.js");
  const { render } = await modImport("node_modules/svelte/src/server/index.js");
  const manifest = validateManifest(manifestJson);

  const source = join(HERE, "../web/Panel.svelte");
  const tmp = mkdtempSync(join(PLATFORM, ".panel-test-"));
  try {
    const compiled = join(tmp, "Panel.mjs");
    const raw = readFileSync(source, "utf8")
      .replace(`import type { PanelClient } from "#tg/panel";`, "")
      .replace(`import contract from "../contract.json" with { type: "json" };`,
        `const contract = ${JSON.stringify(contract)};`);
    writeFileSync(compiled, compile(raw, { filename: source, generate: "server" }).js.code);
    const { default: Panel } = await import(pathToFileURL(compiled).href);
    const mockClient = (m: typeof manifest) => ({
      manifest: m,
      getConfig: async () => ({}),
      setConfig: async () => {},
      readData: async () => null,
      writeData: async () => {},
    });

    const html = render(Panel, { props: { client: mockClient(manifest) } }).body;
    const cards = [...html.matchAll(/<article\b[^>]*data-theme="([^"]+)"[\s\S]*?<\/article>/g)];
    assert.deepEqual(cards.map((c) => c[1]), ["Tinkerglass"]);
    assert.match(cards[0][0], /Default/);
    assert.match(html, /<select\b[^>]*id="themes-palette"/);
    assert.match(html, /<input\b[^>]*id="themes-dark"[^>]*checked/);
    const lightManifest = { ...manifest, config: { ...manifest.config!, dark: { ...manifest.config!.dark, default: false } } };
    const light = render(Panel, { props: { client: mockClient(lightManifest) } }).body;
    const lightCard = (contract.theme_light.tinkerglass[contract.theme.roles.indexOf("card")] & 0xffffff).toString(16).padStart(6, "0");
    assert.match(light, new RegExp(`--card:\\s*#${lightCard}`), "Dark mode off previews the light variant");
    assert.doesNotMatch(html, /type="color"/);

    const palettes = Object.fromEntries(Object.entries(contract.theme)
      .filter((entry): entry is [string, number[]] => typeof entry[1][0] === "number"));
    for (const name of contract.theme.names) {
      const m = { ...manifest, config: { ...manifest.config!, palette: { ...manifest.config!.palette, default: name } } };
      const selected = render(Panel, { props: { client: mockClient(m) } }).body;
      const previews = [...selected.matchAll(/<article\b[^>]*data-theme="([^"]+)"[\s\S]*?<\/article>/g)];
      assert.equal(previews.length, 1, name);
      assert.equal(previews[0][1], name);
      if (name !== "Custom") assert.doesNotMatch(selected, /type="color"/);
      const palette = palettes[["Original", "Custom"].includes(name) ? "tinkerglass" : key(name)];
      for (const [css, role] of [["card", "card"], ["edge", "card_edge"], ["accent", "accent"], ["ink", "accent_ink"]]) {
        const hex = (palette[contract.theme.roles.indexOf(role)] & 0xffffff).toString(16).padStart(6, "0");
        assert.match(previews[0][0], new RegExp(`--${css}:\\s*#${hex}`), name);
      }
    }

    const customManifest = {
      ...manifest,
      config: { ...manifest.config!, palette: { ...manifest.config!.palette, default: "Custom" } },
    };
    const custom = render(Panel, { props: { client: mockClient(customManifest) } }).body;
    const pickers = [...custom.matchAll(/<input\b[^>]*type="color"[^>]*>/g)].map((m) => m[0]);
    assert.equal(pickers.length, contract.theme.roles.length);
    for (const role of contract.theme.roles)
      assert.ok(pickers.some((p) => p.includes(`id="themes-${role}"`)), role);
    assert.match(custom, /data-theme="Custom"/);
    assert.match(pickers.find((p) => p.includes('id="themes-card"'))!, /value="#0b1315"/);
  } finally {
    rmSync(tmp, { recursive: true, force: true });
  }
});
