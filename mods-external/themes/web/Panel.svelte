<script lang="ts">
  import { onDestroy } from "svelte";
  import type { PanelClient } from "#tg/panel";
  import contract from "../contract.json" with { type: "json" };

  let { client }: { client: PanelClient } = $props();
  const manifest = client.manifest;

  const theme = contract.theme;
  const palettes = Object.fromEntries(Object.entries(theme)
    .filter((entry): entry is [string, number[]] => typeof entry[1][0] === "number"));
  const lights: Record<string, number[]> = contract.theme_light;
  const key = (name: string) => name.toLowerCase().replace(/[^a-z0-9]/g, "_");
  const index = Object.fromEntries(theme.roles.map((role, i) => [role, i]));
  const swatches = ["bg_bottom", "card", "rail", "tile", "selection", "card_edge", "accent", "text", "muted"];
  const rgbPattern = /^#[0-9a-f]{6}$/i;
  const labels: Record<string, string> = {
    bg_bottom: "Background bottom",
    line: "Divider",
    text: "Text",
    muted: "Muted text",
    accent: "Accent",
    accent_ink: "Accent text",
    mark_end: "Logo gradient end",
    off: "Inactive controls",
    card: "Panel background",
    card_edge: "Panel border",
    rail: "Sidebar background",
    rail_row: "Sidebar row",
    tile: "Tile background",
    selection: "Selected row",
    chip: "Chip background",
    deep: "Deep accent",
  };

  const hex = (colors: number[], role: string) =>
    `#${(colors[index[role]] & 0xffffff).toString(16).padStart(6, "0")}`;
  const defaults = () => Object.fromEntries(theme.roles.map((role) => [role, hex(theme.tinkerglass, role)]));

  let chosen = $state(String(manifest.config?.palette?.default ?? "Tinkerglass"));
  let dark = $state(manifest.config?.dark?.default !== false);
  let customColors = $state<Record<string, string>>(defaults());
  let saving = $state(false);
  let error = $state("");

  const paletteOptions = $derived(manifest.config?.palette?.options ?? theme.names);
  const invalidRoles = $derived(theme.roles.filter((role) => !rgbPattern.test(customColors[role] ?? "")));
  const custom = $derived(theme.roles.map((role, i) => {
    const value = customColors[role] ?? "";
    const fallback = hex(theme.tinkerglass, role);
    return (theme.tinkerglass[i] & 0xff000000) |
      Number.parseInt((rgbPattern.test(value) ? value : fallback).slice(1), 16);
  }));
  const named = $derived(chosen !== "Custom" && chosen !== "Original");
  const palette = $derived(chosen === "Custom" ? custom
    : (named && !dark ? lights : palettes)[named ? key(chosen) : "tinkerglass"] ?? palettes.tinkerglass);

  function parseCustomConf(text: string): Record<string, string> {
    const next = defaults();
    for (const raw of text.split(/\r?\n/)) {
      const line = raw.trim();
      if (!line || line.startsWith("#")) continue;
      const eq = line.indexOf("=");
      if (eq <= 0) continue;
      const key = line.slice(0, eq).trim();
      const value = line.slice(eq + 1).trim();
      if (key in next) next[key] = value;
    }
    return next;
  }

  let alive = true;
  const refresh = async () => {
    try {
      const [config, data] = await Promise.all([client.getConfig(), client.readData("custom")]);
      if (!alive || saving) return;
      chosen = config.palette ?? String(manifest.config?.palette?.default ?? "Tinkerglass");
      dark = (config.dark ?? (manifest.config?.dark?.default === false ? "0" : "1")) !== "0";
      if (data) customColors = parseCustomConf(new TextDecoder().decode(data));
    } catch (e) {
      if (alive) error = e instanceof Error ? e.message : String(e);
    }
  };
  void refresh();
  const poll = setInterval(() => void refresh(), 5000);
  onDestroy(() => { alive = false; clearInterval(poll); });

  async function setTheme(next: string) {
    saving = true;
    error = "";
    const prev = chosen;
    chosen = next;
    try {
      await client.setConfig({ palette: next });
    } catch (e) {
      chosen = prev;
      error = e instanceof Error ? e.message : String(e);
    } finally {
      saving = false;
    }
  }

  async function setDark(next: boolean) {
    saving = true;
    error = "";
    const prev = dark;
    dark = next;
    try {
      await client.setConfig({ dark: next ? "1" : "0" });
    } catch (e) {
      dark = prev;
      error = e instanceof Error ? e.message : String(e);
    } finally {
      saving = false;
    }
  }

  async function setColor(role: string, value: string) {
    saving = true;
    error = "";
    const prev = customColors;
    const next = { ...customColors, [role]: value };
    customColors = next;
    try {
      const body = theme.roles.map((r) => `${r}=${next[r]}`).join("\n") + "\n";
      await client.writeData("custom", new TextEncoder().encode(body));
    } catch (e) {
      customColors = prev;
      error = e instanceof Error ? e.message : String(e);
    } finally {
      saving = false;
    }
  }
</script>

<section class="stack" aria-label="Theme preview">
  <article class="scheme" data-theme={chosen}
    style:--card={hex(palette, "card")} style:--edge={hex(palette, "card_edge")}
    style:--rail={hex(palette, "rail")} style:--selection={hex(palette, "selection")}
    style:--text={hex(palette, "text")} style:--muted={hex(palette, "muted")}
    style:--accent={hex(palette, "accent")} style:--ink={hex(palette, "accent_ink")}>
    <div class="mini" aria-hidden="true">
      <div class="rail"><span class="active">Home</span><span>Settings</span></div>
      <div class="pane"><strong>tinkerglass</strong><span class="selected">Theme</span><span>Menu preview</span></div>
    </div>
    <div class="name"><strong>{chosen}</strong>
      {#if chosen === manifest.config?.palette?.default}<span class="small muted">Default</span>{/if}
    </div>
    <div class="swatches">
      {#each swatches as role (role)}
        <span class="swatch" style:background={hex(palette, role)}
          title="{role.replaceAll("_", " ")}: {hex(palette, role)}"></span>
      {/each}
    </div>
    {#if chosen === "Original"}<span class="small muted">Original console; DJI unchanged.</span>{/if}
    {#if named && !dark}<span class="small muted">Light console; DJI menus keep the dark palette.</span>{/if}
  </article>

  <div class="field">
    <label class="small" for="themes-palette">{manifest.config?.palette?.label ?? "Theme"}
      <select id="themes-palette" value={chosen} disabled={saving}
        onchange={(e) => void setTheme(e.currentTarget.value)}>
        {#each paletteOptions as option (option)}<option value={option}>{option}</option>{/each}
      </select>
    </label>
    {#if manifest.config?.palette?.help}<span class="small muted">{manifest.config.palette.help}</span>{/if}
  </div>

  {#if named}
    <div class="field">
      <label class="small" for="themes-dark">
        <input id="themes-dark" type="checkbox" checked={dark} disabled={saving}
          onchange={(e) => void setDark(e.currentTarget.checked)} />
        {manifest.config?.dark?.label ?? "Dark mode"}
      </label>
      {#if manifest.config?.dark?.help}<span class="small muted">{manifest.config.dark.help}</span>{/if}
    </div>
  {/if}

  {#if chosen === "Custom"}
    <fieldset class="custom">
      <legend>Custom colors</legend>
      <p class="small muted">RGB colors; existing transparency is preserved. Warning and status colors stay unchanged.</p>
      {#if invalidRoles.length}
        <p class="small error" role="alert">Invalid RGB value for {invalidRoles.join(", ")}. Keeping fallback preview.</p>
      {/if}
      <div class="color-grid">
        {#each theme.roles as role (role)}
          <label class="small" for="themes-{role}">
            <span>{labels[role] ?? role}</span>
            <input id="themes-{role}" type="color" value={hex(custom, role)} disabled={saving}
              onchange={(e) => void setColor(role, e.currentTarget.value)} />
            <code>{hex(custom, role)}</code>
          </label>
        {/each}
      </div>
    </fieldset>
  {/if}

  {#if error}<p class="small error" role="alert">{error}</p>{/if}
  <p class="small muted">Changes auto-save and apply live without restarting the goggles UI.</p>
</section>

<style>
  .scheme { display: grid; align-content: start; gap: 8px; min-width: 0; }
  .mini { display: grid; grid-template-columns: 35% 1fr; min-height: 120px; overflow: hidden; border: 1px solid var(--edge); border-radius: 12px; background: var(--card); color: var(--text); font-size: 12px; }
  .rail, .pane { display: flex; flex-direction: column; gap: 8px; padding: 10px 8px; min-width: 0; }
  .rail { background: var(--rail); color: var(--muted); }
  .rail span, .selected { padding: 5px; border-radius: 5px; }
  .active { background: var(--accent); color: var(--ink); }
  .selected { background: var(--selection); border: 1px solid var(--accent); }
  .name { display: flex; align-items: baseline; justify-content: space-between; gap: 8px; }
  .swatches { display: flex; gap: 5px; }
  .swatch { width: 22px; height: 22px; border: 1px solid var(--line); border-radius: 50%; }
  .custom { min-width: 0; border: 1px solid var(--line); border-radius: 12px; padding: 16px; }
  .custom legend { padding: 0 6px; font-weight: 600; }
  .error { color: #b42318; }
  .color-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(200px, 1fr)); gap: 12px; margin-top: 12px; }
  .color-grid label { display: grid; grid-template-columns: 1fr auto; align-items: center; gap: 4px 8px; }
  .color-grid code { color: var(--muted); font-size: 11px; }
  .color-grid input { width: 44px; height: 32px; padding: 2px; grid-column: 2; grid-row: span 2; }
</style>
