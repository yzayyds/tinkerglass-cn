<script lang="ts">
  // Why the browser could not claim the goggles' USB interface, and what to do about it.
  import { app } from "#web/app.svelte.ts";
  import Icon from "./Icon.svelte";

  const ua = typeof navigator !== "undefined" ? navigator.userAgent : "";
  const mobile = /iPhone|iPad|iPod|Android/.test(ua);
  let { scroll = false, reason = undefined, ondismiss = undefined }: { scroll?: boolean; reason?: string | null; ondismiss?: () => void } = $props();
  const detail = $derived(reason === undefined ? app.claimError : reason);
  const dismiss = () => (ondismiss ? ondismiss() : (app.claimError = null));
  let note = $state<HTMLElement>();
  $effect(() => { if (scroll) note?.scrollIntoView({ block: "center", behavior: "smooth" }); });
</script>

<div class="note bad" role="alert" bind:this={note}>
  <Icon name="alert" />
  <strong>Could not access the goggles over USB</strong>
  {#if detail}<span class="small muted">{detail}</span>{/if}
  <ul class="claim-list small">
    {#if !mobile}
      <li><strong>Windows:</strong> Interface 4 needs the <b>WinUSB</b> driver. Open <a href="https://zadig.akeo.ie" target="_blank" rel="noopener">Zadig</a>,
        <b>Options → List All Devices</b>, select <b>BULK Interface (Interface 4)</b> (<code>2CA3 0020 04</code>), choose <b>WinUSB</b>, click <b>Replace Driver</b>, then replug.
        Also close DJI Assistant, any running <code>adb</code> (<code>adb kill-server</code>), or another tab using the goggles.</li>
      <li><strong>Linux:</strong> Run these two commands, then replug the goggles:
        <pre class="cmd">echo 'SUBSYSTEM=="usb", ATTR&#123;idVendor&#125;=="2ca3", MODE="0660", TAG+="uaccess"' | sudo tee /etc/udev/rules.d/51-dji-goggles.rules
sudo udevadm control --reload</pre></li>
    {:else}
      <li>Another app on this phone may be holding the USB connection, or USB access was denied. Unplug and replug the goggles and try again.</li>
    {/if}
  </ul>
  <div><button class="link" onclick={dismiss}>Dismiss</button></div>
</div>

<style>
  .claim-list { margin: 4px 0 0; padding-left: 18px; display: grid; gap: 6px; min-width: 0; }
  .claim-list li { min-width: 0; }
  .cmd { margin: 6px 0 2px; padding: 8px 10px; border: 1px solid var(--line); border-radius: 8px; background: var(--surface-2); font-size: 12px; line-height: 1.5; white-space: pre-wrap; overflow-wrap: anywhere; max-width: 100%; }
</style>
