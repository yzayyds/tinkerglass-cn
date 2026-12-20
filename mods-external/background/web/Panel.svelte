<script lang="ts">
  // Background panel: one tile per background, the chosen one marked; a click chooses it and the
  // goggles show it at once. The presets show their real pictures (the shipped JPEGs, bundled in
  // the site); "Custom" shows your uploaded picture, or asks for one: a picked picture is
  // converted to a 1920×1080 JPEG in the browser, uploaded and chosen.
  import { onDestroy } from "svelte";
  import type { PanelClient } from "#tg/panel";
  import { toScreenJpeg } from "./image.ts";

  const MINE = "My picture", STOCK = "DJI picture";

  // the presets' pictures (assets/<name in lower case>.jpg, 60–170 KB each), by file name
  const pictures = import.meta.glob("../assets/*.jpg", { eager: true, query: "?url", import: "default" }) as Record<string, string>;
  const pictureOf = (name: string) => pictures[`../assets/${name.toLowerCase()}.jpg`];

  let { client }: { client: PanelClient } = $props();
  const manifest = client.manifest;

  let chosen = $state<string | null>(null);
  let mine = $state<string | null>(null);     // object URL of the uploaded picture, null: none
  let file = $state<File | null>(null);       // the picture picked in this visit (fill/fit redo it)
  let fit = $state<"cover" | "contain">("cover");
  let working = $state(false);
  let input: HTMLInputElement | undefined = $state();
  let error = $state("");

  const presets = $derived((manifest.config?.picture.options ?? []).filter((o) => pictureOf(o)));
  const locked = $derived(working);

  const toUrl = (bytes: Uint8Array) => URL.createObjectURL(new Blob([bytes as BlobPart], { type: "image/jpeg" }));
  function setMine(url: string | null) { if (mine) URL.revokeObjectURL(mine); mine = url; }

  let alive = true;
  const refresh = async () => {
    try {
      const config = await client.getConfig();
      if (alive && !working) chosen = config.picture ?? String(manifest.config?.picture.default ?? "");
    } catch (e) { if (alive) error = e instanceof Error ? e.message : String(e); }
  };
  void refresh();
  void client.readData("image").then((bytes) => {
    if (alive && bytes?.length) setMine(toUrl(bytes));
  }, (e) => { if (alive) error = e instanceof Error ? e.message : String(e); });
  const poll = setInterval(() => void refresh(), 5000);
  onDestroy(() => { alive = false; clearInterval(poll); setMine(null); });

  async function choose(name: string) {
    if (chosen === name) return;
    try { await client.setConfig({ picture: name }); chosen = name; error = ""; }
    catch (e) { error = e instanceof Error ? e.message : String(e); }
  }

  // upload first, then choose it: the mod never sees "My picture" without the picture
  async function upload(f: File) {
    working = true;
    try {
      const jpg = await toScreenJpeg(f, fit);
      await client.writeData("image", jpg);
      setMine(toUrl(jpg));
      await choose(MINE);
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
    } finally { working = false; }
  }

  function picked(el: HTMLInputElement) {
    const f = el.files?.[0];
    el.value = "";
    if (!f) return;
    file = f;
    void upload(f);
  }

  function setFit(v: "cover" | "contain") {
    if (fit === v) return;
    fit = v;
    if (file) void upload(file);
  }

  function customClick() {
    if (mine) void choose(MINE);
    else input?.click();
  }

  async function remove() {
    working = true;
    try {
      await client.removeData("image");
      setMine(null);
      file = null;
      if (chosen === MINE) await choose(String(manifest.config?.picture.default ?? presets[0]));
    } catch (e) { error = e instanceof Error ? e.message : String(e); }
    finally { working = false; }
  }
</script>

<div class="stack tight">
  <div class="tiles" role="radiogroup" aria-label="Background">
    {#each presets as name (name)}
      <button type="button" class="tile" class:on={chosen === name} role="radio" aria-checked={chosen === name}
        onclick={() => choose(name)} disabled={locked}>
        <img src={pictureOf(name)} alt="" loading="lazy" width="1920" height="1080" />
        <span class="small">{name}</span>
      </button>
    {/each}
    <button type="button" class="tile" class:on={chosen === MINE && !!mine} role="radio" aria-checked={chosen === MINE && !!mine}
      onclick={customClick} disabled={locked} title={mine ? "Your picture" : "Upload a picture of your own"}>
      {#if mine}
        <img src={mine} alt="" width="1920" height="1080" />
      {:else}
        <span class="empty" aria-hidden="true">{working ? "…" : "+"}</span>
      {/if}
      <span class="small">Custom</span>
    </button>
    <button type="button" class="tile" class:on={chosen === STOCK} role="radio" aria-checked={chosen === STOCK}
      onclick={() => choose(STOCK)} disabled={locked}>
      <span class="empty" aria-hidden="true"></span>
      <span class="small">DJI</span>
    </button>
  </div>
  <input bind:this={input} id="bg-file" type="file" accept="image/*" hidden onchange={(e) => picked(e.currentTarget)} />
  {#if mine}
    <div class="row small acts">
      <button class="link" onclick={() => input?.click()} disabled={locked}>Upload another picture</button>
      <button class="link" onclick={remove} disabled={locked}>Delete it</button>
      {#if file}
        <span class="fit" role="radiogroup" aria-label="Scaling">
          <label><input type="radio" name="bg-fit" checked={fit === "cover"} onchange={() => setFit("cover")} disabled={locked} /> fill</label>
          <label><input type="radio" name="bg-fit" checked={fit === "contain"} onchange={() => setFit("contain")} disabled={locked} /> fit</label>
        </span>
      {/if}
    </div>
  {/if}
  <p class="small muted">Shows on the goggles at once. Also chosen there: More → tinkerglass → Mods → Background.</p>
  {#if error}<p class="small" role="alert">{error}</p>{/if}
</div>

<style>
  .tight { gap: 8px; }
  .tiles { display: grid; grid-template-columns: repeat(auto-fill, minmax(96px, 1fr)); gap: 8px; }
  .tile { display: grid; grid-template-columns: 100%; align-content: start; gap: 4px; padding: 4px; text-align: center; background: var(--surface-2); border: 2px solid transparent; border-radius: 10px; min-height: 0; }
  .tile.on { border-color: var(--accent); }
  .tile img, .empty { width: 100%; height: auto; aspect-ratio: 16 / 9; border-radius: 6px; object-fit: cover; }
  .empty { display: grid; place-items: center; border: 1px dashed var(--line-strong); color: var(--muted); font-size: 22px; box-sizing: border-box; }
  .acts { gap: 6px 14px; }
  .fit { display: inline-flex; gap: 10px; }
</style>
