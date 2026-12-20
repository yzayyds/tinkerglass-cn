<script lang="ts">
  // osd_fonts: two parts, two sections. The flight controller's overlay: its typeface and its symbols,
  // independently, and any font file turned into a text layer (.dpf). The goggles' own readouts: one
  // typeface, and any font file turned into an atlas (.ofa). The goggles cannot rasterise a font:
  // both files hold the finished pixels.
  import type { PanelClient } from "#tg/panel";
  import { drawRow, fontToTextLayer, loadFontFace, readSheets } from "./dpf.ts";
  import { buildOfa, drawSample, fontToFaces, ofaGlyphs } from "./ofa.ts";

  let { client }: { client: PanelClient } = $props();
  const manifest = client.manifest;

  const fonts = $derived(manifest.config?.font?.options ?? []);
  const icons = $derived(manifest.config?.icons?.options ?? []);
  const gfonts = $derived(manifest.config?.goggles_font?.options ?? []);
  const maxKb = $derived(manifest.data?.goggles_pack?.max_kb ?? 512);
  let font = $state("auto");
  let icon = $state("auto");
  let gfont = $state("dji");
  let working = $state("");
  let note = $state({ part: "", text: "" });
  let canvas: HTMLCanvasElement | undefined = $state();
  let gcanvas: HTMLCanvasElement | undefined = $state();
  let previewError = $state("");
  let gpreviewNote = $state("");
  let error = $state("");
  const busy = $derived(!!working);

  const errText = (e: unknown) => (e instanceof Error ? e.message : String(e));

  // what the overlay will look like: the chosen text layer, read from the goggles and drawn with
  // the codes a Betaflight OSD sends (a text layer's cells are the ASCII slots only)
  const SAMPLE = "ALT 32M  LQ 99  0.0V 99%";
  const native = (name: string) => (name === "auto" ? "inav" : name);
  const layerPath = (name: string) => `assets/text-${name}.dpf`;

  $effect(() => {
    const name = native(font);
    if (!canvas) return;
    let live = true;
    previewError = "";
    (async () => {
      const bytes = name === "uploaded" ? await client.readData("pack") : await client.asset(layerPath(name));
      if (!bytes?.length) throw new Error("眼镜上没有这个图层");
      const sheet = readSheets(bytes)[0];
      if (!live) return;
      drawRow(canvas!, sheet, [...SAMPLE].map((ch) => ch.charCodeAt(0)));
    })().catch((e) => { if (live) previewError = errText(e); });
    return () => { live = false; };
  });

  // the goggles' readouts: the chosen atlas, read back from the goggles and drawn with the 32 px face
  const GSAMPLE = "15.2V 99% 12:34 RC 9 Mbps";
  $effect(() => {
    const name = gfont;
    if (!gcanvas) return;
    let live = true;
    gpreviewNote = "";
    if (name === "dji") {
      gcanvas.width = gcanvas.height = 0;
      gpreviewNote = "DJI 原厂字体：未提供替换字体。";
      return;
    }
    (async () => {
      const bytes = name === "uploaded" ? await client.readData("goggles_pack") : await client.asset(`assets/goggles-${name}.ofa`);
      if (!bytes?.length) throw new Error(name === "uploaded" ? "尚未上传" : "眼镜上没有这个图层");
      if (live) drawSample(gcanvas!, bytes, 2, GSAMPLE);
    })().catch((e) => { if (live) { gcanvas!.width = gcanvas!.height = 0; gpreviewNote = `无预览：${errText(e)}`; } });
    return () => { live = false; };
  });

  $effect(() => {
    client.getConfig().then((c) => {
      font = c.font ?? String(manifest.config?.font?.default ?? "auto");
      icon = c.icons ?? String(manifest.config?.icons?.default ?? "auto");
      gfont = c.goggles_font ?? String(manifest.config?.goggles_font?.default ?? "dji");
    }).catch((e) => { error = errText(e); });
  });

  async function set(key: "font" | "icons" | "goggles_font", value: string) {
    await client.setConfig({ [key]: value });
    if (key === "font") font = value; else if (key === "icons") icon = value; else gfont = value;
  }

  /** The overlay's typeface: a font file becomes a text layer; the change is live. */
  async function convertOverlay(file: File) {
    const layer = fontToTextLayer(await loadFontFace(file));
    await client.writeData("pack", layer);
    await set("font", "uploaded");
    note = { part: "overlay", text: `${file.name}：已向眼镜写入 ${(layer.length / 1024).toFixed(0)} KB。` };
  }

  /** The readouts' typeface: a font file is converted, an .ofa is sent as it is. The mod reads the
   *  atlas when the UI starts: choosing `uploaded` reloads the UI, and so does a new file when it
   *  is already chosen. */
  async function convertGoggles(file: File) {
    let atlas: Uint8Array;
    if (/\.ofa$/i.test(file.name)) {
      atlas = new Uint8Array(await file.arrayBuffer());
      if (!ofaGlyphs(atlas)) throw new Error(`${file.name} 不是 .ofa 图集`);
    } else {
      atlas = buildOfa(fontToFaces(await loadFontFace(file)));
    }
    if (atlas.length > maxKb * 1024) throw new Error(`图集有 ${(atlas.length / 1024).toFixed(0)} KB，超过上限 ${maxKb} KB`);
    await client.writeData("goggles_pack", atlas);
    let restartNeeded = false;
    const currentGfont = (await client.getConfig()).goggles_font ?? gfont;
    if (currentGfont !== "uploaded") await set("goggles_font", "uploaded");
    else {
      gfont = currentGfont;
      if ((await client.status()).running) restartNeeded = !(await client.requestRestart());
    }
    note = { part: "goggles", text: `${file.name}：${ofaGlyphs(atlas)![0]} 个字形，${(atlas.length / 1024).toFixed(0)} KB 已写入眼镜。${restartNeeded ? " 请重启眼镜 UI 以应用。" : ""}` };
  }

  async function picked(el: HTMLInputElement, part: "overlay" | "goggles") {
    const f = el.files?.[0];
    el.value = "";
    if (!f) return;
    working = part;
    error = "";
    note = { part: "", text: "" };
    try {
      await (part === "overlay" ? convertOverlay(f) : convertGoggles(f));
    } catch (e) {
      error = errText(e);
    } finally {
      working = "";
    }
  }
</script>

<div class="stack fields">
  <h4>Flight controller overlay</h4>
  <div class="field">
    <span class="small">Preview</span>
    <canvas bind:this={canvas} class="preview" aria-label="Preview of the overlay typeface"></canvas>
  {#if previewError}<span class="small muted">无预览：{previewError}</span>{/if}
  </div>
  <div class="field">
    <label class="small">Typeface
      <select value={font} onchange={(e) => void set("font", e.currentTarget.value).catch((e) => { error = errText(e); })} disabled={busy}>
        {#each fonts as o (o)}<option value={o}>{o}</option>{/each}
      </select></label>
    <span class="small muted">{manifest.config?.font?.help}</span>
  </div>
  <div class="field">
    <label class="small">Symbols
      <select value={icon} onchange={(e) => void set("icons", e.currentTarget.value).catch((e) => { error = errText(e); })} disabled={busy}>
        {#each icons as o (o)}<option value={o}>{o}</option>{/each}
      </select></label>
    <span class="small muted">{manifest.config?.icons?.help}</span>
  </div>
  <div class="field">
    <label class="small">Your own typeface (.ttf, .otf)
      <input type="file" accept=".ttf,.otf,font/ttf,font/otf" onchange={(e) => picked(e.currentTarget, "overlay")} disabled={busy} /></label>
    <span class="small muted">
      Converted here into the goggles' own atlas format and chosen as <code>uploaded</code>; the
      symbols keep coming from the setting above. A wide font is shrunk until the widest glyph fits
      its cell.
    </span>
    {#if working === "overlay"}<span class="small">Converting…</span>{/if}
    {#if note.part === "overlay"}<span class="small muted">{note.text}</span>{/if}
  </div>

  <h4>Goggles' own readouts</h4>
  <div class="field">
    <span class="small">Preview</span>
    <canvas bind:this={gcanvas} class="preview" aria-label="Preview of the goggles' OSD typeface"></canvas>
    {#if gpreviewNote}<span class="small muted">{gpreviewNote}</span>{/if}
  </div>
  <div class="field">
    <label class="small">Typeface
      <select value={gfont} onchange={(e) => void set("goggles_font", e.currentTarget.value).catch((e) => { error = errText(e); })} disabled={busy}>
        {#each gfonts as o (o)}<option value={o}>{o}</option>{/each}
      </select></label>
    <span class="small muted">{manifest.config?.goggles_font?.help}</span>
  </div>
  <div class="field">
    <label class="small">Your own typeface (.ttf, .otf or .ofa)
      <input type="file" accept=".ttf,.otf,.ofa,font/ttf,font/otf,application/octet-stream" onchange={(e) => picked(e.currentTarget, "goggles")} disabled={busy} /></label>
    <span class="small muted">
      A font file is converted here into an atlas for the four OSD sizes and chosen as
      <code>uploaded</code>; the goggles' UI reloads to pick it up. Only the letters change: the
      spacing stays DJI's, and so do the OSD's icons.
    </span>
    {#if working === "goggles"}<span class="small">Converting…</span>{/if}
    {#if note.part === "goggles"}<span class="small muted">{note.text}</span>{/if}
  </div>
  {#if error}<p class="small" role="alert">{error}</p>{/if}
</div>

<style>
  .preview { max-width: 100%; border-radius: var(--r-sm); border: 1px solid var(--line); }
  .fields { gap: 14px; }
  .field { display: grid; gap: 4px; max-width: 460px; }
  h4 { margin: 4px 0 0; font-size: 0.95em; }
  label.small { display: grid; gap: 5px; font-weight: 560; }
</style>
