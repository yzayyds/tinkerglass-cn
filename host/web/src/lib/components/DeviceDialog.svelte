<script lang="ts">
  // The explicit "yes" for a device whose handshake names no goggles we know, before ADB is
  // enabled over DUML. Apart from the firmware question: a tested version says nothing about the model.
  import { onMount } from "svelte";
  import { app } from "#web/app.svelte.ts";
  import { platformName } from "#core/contract.ts";
  import Icon from "./Icon.svelte";
  const q = $derived(app.deviceQuestion!);
  let dlg = $state<HTMLDialogElement>();
  let stop = $state<HTMLButtonElement>();
  // showModal() contains focus and makes the page inert; leaving the page or Escape answers as "Stop
  // here". An answer removes the dialog without close(), which would put the focus back: done here
  onMount(() => {
    const back = document.activeElement instanceof HTMLElement ? document.activeElement : null;
    dlg?.showModal();
    stop?.focus();
    return () => {
      app.answerDevice(false);
      back?.focus();
      // Connect is disabled while its connect runs, and may be gone: the page's content instead
      if (document.activeElement !== back) {
        const main = document.querySelector("main");
        if (main) { main.tabIndex = -1; main.focus({ preventScroll: true }); }
      }
    };
  });
</script>

<dialog bind:this={dlg} class="card dialog" role="alertdialog" aria-labelledby="dev-title" aria-describedby="dev-body"
  oncancel={(e) => { e.preventDefault(); app.answerDevice(false); }}>
    <span class="ico"><Icon name="alert" size={28} /></span>
    <h2 id="dev-title">This device is not recognized</h2>
    <div id="dev-body" class="stack tight">
      <p>
        {#if q.id.raw}It identifies itself as <strong>{q.id.raw}</strong>, which is not a model tinkerglass knows.{:else}It did not say which model it is.{/if}
        If you continue, it is treated as <strong>{platformName(q.id.assumedPlatform)}</strong> and gets the command that turns on
        developer access there. On another device nobody has tested what that does.
      </p>
      <p><strong>The safe choice:</strong> stop here and check that you picked your goggles, not a drone or a controller.</p>
      <p class="small muted">So far only the device's identity was read; nothing was changed.</p>
    </div>
    <div class="row">
      <button class="primary" bind:this={stop} onclick={() => app.answerDevice(false)}>Stop here</button>
      <button class="danger" onclick={() => app.answerDevice(true)}>Continue anyway</button>
    </div>
</dialog>

<style>
  dialog::backdrop { background: color-mix(in srgb, var(--bg) 60%, rgb(0 0 0 / 0.35)); backdrop-filter: blur(3px); }
  .dialog { margin: auto; width: min(560px, calc(100% - 32px)); max-height: calc(100dvh - 32px); overflow-y: auto; color: inherit; box-shadow: var(--shadow-lg); border-top: 5px solid var(--warn); padding: 26px; }
  .dialog[open] { display: grid; }
  .tight { gap: 8px; }
  .ico { display: inline-grid; place-items: center; width: 52px; height: 52px; border-radius: 14px; background: var(--warn-soft); color: var(--warn); }
</style>
