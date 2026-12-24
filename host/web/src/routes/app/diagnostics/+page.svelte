<script lang="ts">
  import { app } from "#web/app.svelte.ts";
  import Icon from "#web/components/Icon.svelte";
  import Diagnostics from "#web/components/Diagnostics.svelte";
  import FirmwareDialog from "#web/components/FirmwareDialog.svelte";
  import RiskDialog from "#web/components/RiskDialog.svelte";

  const ua = typeof navigator !== "undefined" ? navigator.userAgent : "";
  const webusb = typeof navigator !== "undefined" && "usb" in navigator && window.isSecureContext;
  const ios = /iPhone|iPad|iPod/.test(ua) || (/Macintosh/.test(ua) && navigator.maxTouchPoints > 1);
  const connected = $derived(!!app.dev || (!!app.g && !app.g.link.lost));

  const demo = import.meta.env.DEV && typeof location !== "undefined" && location.search.includes("demo=");
  if (demo)
    void import("#web/demo.ts").then((m) => m.diagnosticsDemo(new URLSearchParams(location.search).get("demo") ?? "blocked"));
</script>

<svelte:head><title>tinkerglass — diagnostics</title></svelte:head>

<section class="wrap stack page">
  {#if !webusb && !connected && !demo}
    <div class="stack unsupported">
      <span class="ico bad"><Icon name="unlink" size={24} /></span>
      {#if ios}
        <h1>iPhone and iPad can't connect to the goggles</h1>
        <p class="lead">Apple lets no browser on iOS or iPadOS talk to USB devices (WebUSB).</p>
      {:else if typeof window !== "undefined" && !window.isSecureContext}
        <h1>Open this page over https</h1>
        <p class="lead">Browsers allow USB access only on secure pages (https, or localhost).</p>
      {:else}
        <h1>This browser can't talk to USB devices</h1>
        <p class="lead">Diagnostics needs WebUSB (Chrome, Edge, Brave, or Opera). You can run the same read-only scan from the command line:</p>
      {/if}
      <pre class="cmd">tg adb
tg diagnostics</pre>
    </div>
  {:else}
    <Diagnostics />
  {/if}
</section>

{#if app.riskQuestion}<RiskDialog />{/if}
{#if app.fwQuestion}<FirmwareDialog />{/if}

<style>
  .page { padding-block: 28px 40px; }
  .unsupported { max-width: 680px; gap: 14px; margin-inline: auto; }
  .lead { font-size: 1.05rem; margin: 0; }
  .cmd { margin: 0; padding: 14px 16px; border: 1px solid var(--line); border-radius: 10px; background: var(--surface-2); overflow-x: auto; font-size: 0.9rem; line-height: 1.6; }
  .ico { display: inline-grid; place-items: center; width: 48px; height: 48px; border-radius: 14px; }
  .ico.bad { background: var(--bad-soft); color: var(--bad); }
</style>
