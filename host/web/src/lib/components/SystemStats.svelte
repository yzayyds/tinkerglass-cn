<script lang="ts">
  // Memory (RAM) and per-partition storage of the goggles, compact, with tinkerglass' share as a
  // part of its own; read-only (/proc/meminfo, df, du), by the overview.
  import { formatKb, sdCard, storagePurpose, type SystemInfo } from "#core/sysinfo.ts";

  let { info }: { info: SystemInfo | null } = $props();

  interface Row { label: string; used: number; total: number; detail: string; own: number; purpose: string; fixed?: boolean }
  const rows = $derived.by(() => {
    if (!info) return [];
    const out: Row[] = [];
    const m = info.memory, own = info.own ?? {};
    if (m)
      out.push({ label: "RAM", used: m.totalKb - m.availableKb, total: m.totalKb, own: 0, purpose: "",
        detail: `${formatKb(m.availableKb)} available of ${formatKb(m.totalKb)}` });
    const sd = sdCard(info.disks);
    for (const d of info.disks)
      out.push({ label: d === sd ? "SD card" : d.mount, used: d.usedKb, total: d.totalKb, own: own[d.mount] ?? 0,
        purpose: d === sd ? "Recordings and media" : storagePurpose(d.mount), fixed: d.mount === "/system",
        detail: `${formatKb(d.freeKb)} free of ${formatKb(d.totalKb)}` });
    return out;
  });
</script>

{#if rows.length}
  <div class="card sys">
    <h3>Memory and storage</h3>
    <div class="rows small">
      {#each rows as r (r.label)}
        {@const pct = Math.min(100, Math.round((r.used / r.total) * 100))}
        {@const own = Math.min(r.own, r.used)}
        <div class="name mono">{r.label}</div>
        <div class="bar" class:warn={pct >= 80 && !r.fixed} class:bad={pct >= 95 && !r.fixed} role="meter" aria-label={r.label} aria-valuemin="0" aria-valuemax="100" aria-valuenow={pct}>
          {#if own}<span class="own" style:width="{(own / r.total) * 100}%" title="tinkerglass: {formatKb(own)}"></span>{/if}
          <span style:width="{((r.used - own) / r.total) * 100}%" title="{own ? "Everything else" : "In use"}: {formatKb(r.used - own)}"></span>
        </div>
        <div class="muted">{pct}% · {r.detail}</div>
        {#if own || r.purpose}
          <div class="purpose muted">
            {#if own}<span class="key"><i aria-hidden="true"></i>tinkerglass {formatKb(own)}</span>{/if}
            {#if r.purpose}<span>{r.purpose}</span>{/if}
          </div>
        {/if}
      {/each}
    </div>
  </div>
{/if}

<style>
  .sys { gap: 10px; }
  .rows { display: grid; grid-template-columns: max-content minmax(60px, 1fr) minmax(0, max-content); gap: 6px 14px; align-items: center; }
  .purpose { grid-column: 1 / -1; margin: -4px 0 6px; display: flex; flex-wrap: wrap; gap: 2px 14px; }
  .key { display: inline-flex; align-items: center; gap: 6px; color: var(--ink); }
  .key i { width: 10px; height: 10px; border-radius: 3px; background: var(--accent-2); }
  .bar { height: 8px; border-radius: 4px; background: var(--surface-2); overflow: hidden; display: flex; gap: 2px; }
  .bar span { height: 100%; background: color-mix(in srgb, var(--muted) 60%, var(--surface-2)); }
  .bar.warn span { background: var(--warn); }
  .bar.bad span { background: var(--bad); }
  /* a few hundred KB still show */
  .bar .own { background: var(--accent-2); min-width: 3px; }
  @media (max-width: 600px) {
    .rows { grid-template-columns: max-content 1fr; }
    .rows .muted { grid-column: 1 / -1; margin-top: -4px; }
  }
</style>
