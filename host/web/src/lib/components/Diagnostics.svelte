<script lang="ts">
  // Read-only scan: collect logs, directory listings, system info, and check for
  // tinkerglass and other mods or leftover shims over plain ADB.
  import { resolve } from "$app/paths";
  import { app } from "#web/app.svelte.ts";
  import { diagnostics } from "#web/diagnostics.svelte.ts";
  import Icon from "./Icon.svelte";
  import Message from "./Message.svelte";
  import UsbClaimNote from "./UsbClaimNote.svelte";

  let copied = $state(false);
  let confirmRemove = $state(false);
  const connected = $derived(!!app.dev || (!!app.g && !app.g.link.lost));
  const res = $derived(diagnostics.result);
  const summary = $derived(res?.summary ?? null);

  function fmtBytes(n: number): string {
    if (n >= 1024 * 1024) return `${(n / (1024 * 1024)).toFixed(1)} MiB`;
    if (n >= 1024) return `${(n / 1024).toFixed(1)} KiB`;
    return `${n} B`;
  }

  async function remove(purge: boolean) {
    confirmRemove = false;
    await diagnostics.removeTinkerglass(purge);
  }

  async function copy() {
    if (await diagnostics.copySummary()) {
      copied = true;
      setTimeout(() => (copied = false), 2000);
    }
  }
</script>

<div class="diagnostics stack">
  <div class="card main">
    <div class="head">
      <span class="badge"><Icon name="shield" size={28} /></span>
      <div class="stack tight">
        <span class="eyebrow">Troubleshooting</span>
        <h2>Diagnostics</h2>
      </div>
    </div>

    <div class="note info" role="status">
      <Icon name="info" />
      <strong>The scan is read-only — nothing on the goggles is changed.</strong>
      <span>Collects system info, directory listings, tinkerglass files, crash dumps, and <code>/blackbox</code> logs
        over plain ADB, and checks for other mods or shims. Works even if normal connect fails or SELinux stays enforcing.</span>
    </div>

    <div class="note warn" role="alert">
      <Icon name="alert" />
      <strong>Private diagnostics — share only with trusted developers.</strong>
      <span>Saves broad device data so a second dump isn't needed: serial numbers, full system properties, mod configs
        (including Wi-Fi passwords), and system/camera/radio logs. Do not post publicly.</span>
    </div>

    <div class="stack tight">
      <label class="check small">
        <input type="checkbox" bind:checked={diagnostics.fullBlackbox} disabled={diagnostics.running || diagnostics.needClick} />
        Include full <code>/blackbox</code> partition (all <code>flight*</code> and <code>flight_record</code> folders — several GB, takes several minutes)
      </label>
      {#if diagnostics.supportsFilePicker}
        <p class="small muted">You choose where to save the ZIP first, then the scan writes straight to it.</p>
      {:else}
        <p class="small muted">This browser can't save straight to a file, so the ZIP is limited to 256 MiB and the largest files may be cut short. For everything, use Chrome or Edge on a computer, or <code>tg diagnostics{diagnostics.fullBlackbox ? " --full-blackbox" : ""}</code>.</p>
      {/if}
    </div>

    <div class="row actions">
      {#if diagnostics.needClick}
        <button class="primary big" onclick={diagnostics.pickDevice} disabled={diagnostics.running || !!app.busy}>
          <Icon name="plug" /> Choose the goggles
        </button>
      {:else}
        <button class="primary big" onclick={diagnostics.run} disabled={diagnostics.running || !!app.busy}>
          <Icon name={diagnostics.running ? "refresh" : "download"} />
          {diagnostics.running
            ? "Scanning…"
            : connected
              ? "Run scan"
              : "Connect & run scan"}
        </button>
      {/if}
      <a class="small" href={resolve("/app")}>Back to app</a>
    </div>

    {#if diagnostics.running}
      <p class="small muted progress-line" aria-live="polite">
        {#if diagnostics.stage === "usb"}
          Enabling ADB over USB…
        {:else if diagnostics.stage === "waiting"}
          Waiting for the goggles to reconnect in ADB mode…
        {:else}
          {diagnostics.progress?.detail ?? "Scanning…"}
          {#if diagnostics.progress?.total}
            ({(diagnostics.progress.done ?? 0) + 1}/{diagnostics.progress.total})
          {/if}
          {#if diagnostics.progress?.collectedBytes}
            · {fmtBytes(diagnostics.progress.collectedBytes)} read ({fmtBytes(diagnostics.progress.archiveBytes ?? 0)} zipped)
          {/if}
        {/if}
      </p>
    {/if}

    {#if diagnostics.claimError !== null && !diagnostics.running}
      <UsbClaimNote reason={diagnostics.claimError} ondismiss={() => (diagnostics.claimError = null)} />
    {/if}

    {#if diagnostics.error}
      <div class="note bad" role="alert">
        <Icon name="alert" />
        <strong>The scan failed</strong>
        <Message text={diagnostics.error} />
      </div>
    {/if}
  </div>

  {#if res && summary}
    {#if summary.otherMods.blocking.length > 0}
      <div class="note bad" role="alert">
        <Icon name="alert" />
        <strong>Other mods or leftover shims detected ({summary.otherMods.blocking.length})</strong>
        <span>Remove these using the uninstaller of the tool you originally used before installing tinkerglass. Installing is refused while any of these are present.</span>
        <ul class="findings small">
          {#each summary.otherMods.blocking as f (`${f.mod}:${f.path}:${f.kind}`)}
            <li>
              <span class="pill">{f.mod}</span>
              <span class="pill">{f.kind}</span>
              <code>{f.path}</code> — {f.detail}
            </li>
          {/each}
        </ul>
      </div>
    {:else if summary.otherMods.warnings.length > 0}
      <div class="note warn" role="status">
        <Icon name="alert" />
        <strong>No blocking mods found, {summary.otherMods.warnings.length} warning(s)</strong>
        <ul class="findings small">
          {#each summary.otherMods.warnings as f (`${f.mod}:${f.path}:${f.kind}`)}
            <li>
              <span class="pill">{f.mod}</span>
              <span class="pill">{f.kind}</span>
              <code>{f.path}</code> — {f.detail}
            </li>
          {/each}
        </ul>
      </div>
    {:else}
      <div class="note ok" role="status">
        <Icon name="check" />
        <strong>No other mods or leftover shims detected</strong>
        <span>None of the checked directories, boot properties, triggers, or shims showed another mod.</span>
      </div>
    {/if}

    <div class="card">
      <div class="row between">
        <div class="stack tight">
          <strong>Diagnostics archive ready</strong>
          <span class="small muted mono">{diagnostics.savedFileName ?? res.filename} · {summary.collected.length} file(s) · {fmtBytes(res.archiveBytes)}</span>
        </div>
        <div class="row">
          {#if diagnostics.savedFileName}
            <span class="small muted">Saved to <code>{diagnostics.savedFileName}</code></span>
          {:else if res.zip}
            <button class="primary" onclick={() => diagnostics.download()}>
              <Icon name="download" size={18} /> Download diagnostics archive
            </button>
          {/if}
          <button onclick={copy}>{copied ? "Copied" : "Copy summary JSON"}</button>
        </div>
      </div>
    </div>

    <div class="grid-2">
      <div class="card">
        <h3>Device info</h3>
        <dl class="kv small">
          <dt>Platform</dt><dd>{summary.device.platform ?? "unknown"}</dd>
          <dt>Firmware</dt><dd>{summary.device.firmware ?? "unknown"}{summary.device.firmwareStatus ? ` (${summary.device.firmwareStatus})` : ""}</dd>
          <dt>Build</dt><dd class="mono">{summary.device.buildVersion ?? "—"}</dd>
          <dt>Incremental</dt><dd class="mono">{summary.device.incremental ?? "—"}</dd>
          <dt>Active slot</dt><dd class="mono">{summary.device.slotSuffix ?? "—"}</dd>
          <dt>SELinux</dt><dd>{summary.device.selinux}</dd>
          <dt>Kernel</dt><dd class="mono">{summary.device.uname ?? "—"}</dd>
        </dl>
      </div>

      <div class="card">
        <h3>Tinkerglass files</h3>
        <dl class="kv small">
          <dt>Installed</dt><dd>{summary.tinkerglass.installed ? "yes" : "no"}</dd>
          <dt>Layout</dt><dd>{summary.tinkerglass.layout}</dd>
          <dt>Version</dt><dd class="mono">{summary.tinkerglass.version ?? "—"}</dd>
          <dt>Boot start</dt><dd>{summary.tinkerglass.disabled ? "disabled (kill switch)" : summary.tinkerglass.armed ? "armed" : "off"}</dd>
          <dt>Boot trigger</dt><dd>{summary.tinkerglass.bootTrigger}</dd>
          <dt>Attempts</dt><dd class="mono">{summary.tinkerglass.attempts ?? "—"}</dd>
          <dt>Last boot</dt><dd class="mono">{summary.tinkerglass.lastBoot ?? "—"}</dd>
          <dt>Last crash</dt><dd class="mono">{summary.tinkerglass.lastCrash ?? "—"}</dd>
        </dl>
        {#if summary.tinkerglass.vendorPaths.length}
          <p class="small muted">Vendor: <code>{summary.tinkerglass.vendorPaths.join(", ")}</code></p>
        {/if}
        {#if summary.tinkerglass.dataPaths.length}
          <p class="small muted">Data: <code>{summary.tinkerglass.dataPaths.join(", ")}</code></p>
        {/if}
      </div>
    </div>

    {#if summary.tinkerglass.vendorPaths.length}
      <div class="card danger-zone">
        <h3>Remove tinkerglass</h3>
        {#if app.busy}
          <p class="small" role="status"><strong>{app.busy}…</strong> Do not unplug the goggles or switch them off until this ends.</p>
        {:else if diagnostics.removed}
          <p class="small" role="status">The uninstall finished. The results on this page are from before it: run the scan again to see whether anything is left.</p>
        {:else}
          <p class="muted small">Uninstalls tinkerglass, also one that no longer starts. Only its own files go; other mods need their own uninstaller.
            Save the archive first: the uninstall deletes tinkerglass' state and crash records.</p>
          {#if !confirmRemove}
            <div><button class="danger" onclick={() => (confirmRemove = true)} disabled={diagnostics.running}><Icon name="trash" size={18} /> Uninstall…</button></div>
          {:else}
            <div class="row">
              <button class="danger" onclick={() => remove(false)} disabled={diagnostics.running}>Uninstall, keep settings</button>
              <button class="danger" onclick={() => remove(true)} disabled={diagnostics.running}>Uninstall and remove settings</button>
              <button class="ghost" onclick={() => (confirmRemove = false)}>Cancel</button>
            </div>
          {/if}
        {/if}
        {#if diagnostics.removeFailed && app.claimError !== null}<UsbClaimNote />{/if}
        {#if diagnostics.removeFailed && app.error}<div class="note bad" role="alert"><Icon name="alert" /><strong>Uninstall failed</strong><Message text={app.error} /></div>{/if}
      </div>
    {/if}

    <div class="card details-card">
      <details>
        <summary>Collected files ({summary.collected.length})</summary>
        <ul class="file-list small mono">
          {#each summary.collected as f (f.archivePath)}
            <li>
              <span>{f.archivePath}</span>
              <span class="muted">
                {fmtBytes(f.bytes)}{#if f.truncated} (truncated from {fmtBytes(f.totalBytes ?? f.bytes)}){/if}
              </span>
            </li>
          {/each}
        </ul>
      </details>

      {#if summary.skipped.length || summary.otherMods.unreadable.length}
        <details>
          <summary>Skipped / unreadable ({summary.skipped.length + summary.otherMods.unreadable.length})</summary>
          <ul class="file-list small mono">
            {#each summary.otherMods.unreadable as p (p)}
              <li><span>{p}</span><span class="muted">unreadable</span></li>
            {/each}
            {#each summary.skipped as s, i (i)}
              <li><span>{s.path}</span><span class="muted">{s.reason}</span></li>
            {/each}
          </ul>
        </details>
      {/if}

      <details>
        <summary>Raw summary.json</summary>
        <pre class="log">{JSON.stringify(summary, null, 2)}</pre>
      </details>

      {#if diagnostics.lines.length}
        <details>
          <summary>Scan log</summary>
          <pre class="log">{diagnostics.lines.join("\n")}</pre>
        </details>
      {/if}
    </div>
  {:else if diagnostics.lines.length && (diagnostics.needClick || diagnostics.error)}
    <div class="card">
      <details open><summary>Scan log</summary><pre class="log">{diagnostics.lines.join("\n")}</pre></details>
    </div>
  {/if}
</div>

<style>
  .diagnostics { max-width: 820px; margin-inline: auto; width: 100%; min-width: 0; }
  .diagnostics > *, .main > *, .details-card > *, .details-card details, .note > *, .grid-2 > * { min-width: 0; }
  .main { padding: 26px; gap: 16px; }
  .head { display: flex; gap: 16px; align-items: center; }
  .badge { display: inline-grid; place-items: center; width: 52px; height: 52px; border-radius: 14px; background: var(--accent-soft); color: var(--accent); flex: none; }
  .tight { gap: 4px; }
  .actions { gap: 14px; align-items: center; flex-wrap: wrap; }
  .progress-line { overflow-wrap: anywhere; }
  .findings { margin: 6px 0 0; padding-left: 18px; display: grid; gap: 6px; }
  .findings li { overflow-wrap: anywhere; min-width: 0; }
  .note.ok { background: var(--ok-soft); border-color: color-mix(in srgb, var(--ok) 30%, transparent); }
  .note.ok > :global(svg) { color: var(--ok); }
  .danger-zone { border-color: color-mix(in srgb, var(--bad) 35%, var(--line)); }
  .grid-2 { display: grid; grid-template-columns: repeat(auto-fit, minmax(min(300px, 100%), 1fr)); gap: 14px; }
  .card p { overflow-wrap: anywhere; }
  .kv { display: grid; grid-template-columns: auto 1fr; gap: 4px 12px; margin: 0; }
  .kv dt { color: var(--muted); }
  .kv dd { margin: 0; overflow-wrap: anywhere; }
  .details-card { display: grid; gap: 8px; }
  .file-list { list-style: none; margin: 8px 0 0; padding: 0; display: grid; gap: 4px; }
  .file-list li { display: flex; justify-content: space-between; gap: 12px; flex-wrap: wrap; overflow-wrap: anywhere; min-width: 0; }
  .file-list li > span:first-child { overflow-wrap: anywhere; min-width: 0; }
  @media (max-width: 600px) {
    .main { padding: 18px; }
    .actions .big { width: 100%; }
  }
</style>
