<script lang="ts">
  import type { PanelClient } from "#tg/panel";
  import contract from "../contract.json" with { type: "json" };

  let { client }: { client: PanelClient } = $props();

  // The hidden "Clock" entry in mod.json's menu, which takes the program's arguments.
  const ENTRY = 1;
  const WAIT_MS = contract.duss.timeout_ms * 2 + contract.ntp.timeout_ms + 5000;

  const zone = -new Date().getTimezoneOffset();
  const hours = Math.trunc(zone / 60) * 60;
  const utc = (minutes: number) => {
    const abs = Math.abs(minutes);
    return `UTC${minutes < 0 ? "-" : "+"}${Math.floor(abs / 60)}:${String(abs % 60).padStart(2, "0")}`;
  };

  let busy = $state(false);
  let note = $state("");
  let error = $state("");

  async function result(id: string): Promise<Record<string, string> | null> {
    const text = await client.readFile(contract.panel.result_path).then((b) => new TextDecoder().decode(b), () => "");
    const fields = Object.fromEntries(text.split("\n").filter((l) => l.includes("=")).map((l) => {
      const eq = l.indexOf("=");
      return [l.slice(0, eq), l.slice(eq + 1)];
    }));
    return fields.id === id ? fields : null;
  }

  async function run(args: string[]) {
    const id = String(Date.now());
    busy = true;
    note = error = "";
    try {
      await client.launch(ENTRY, [...args, `--id=${id}`]);
      for (const end = Date.now() + WAIT_MS; Date.now() < end; ) {
        await new Promise((resolve) => setTimeout(resolve, 150));
        const fields = await result(id);
        if (!fields) continue;
        if (fields.ok !== "1") throw new Error(fields.error);
        const offset = Number(fields.offset_minutes);
        const local = new Date((Number(fields.epoch) + offset * 60) * 1000).toISOString().slice(0, 19).replace("T", " ");
        note = `时钟已设为 ${local} ${utc(offset)}`;
        return;
      }
      throw new Error("时钟插件没有应答");
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
    } finally {
      busy = false;
    }
  }
</script>

<div class="stack">
  <div class="row">
    <button type="button" disabled={busy} onclick={() => run(["set", `--epoch=${(Date.now() / 1000).toFixed(3)}`, `--offset=${hours}`])}>Set to this computer's time</button>
    <button type="button" disabled={busy} onclick={() => run(["ntp"])}>Sync over NTP</button>
  </div>
  <p class="small muted">The NTP server is in this mod's settings. Don't sync while recording or flying.</p>
  {#if zone !== hours}
    <p class="small muted">The goggles keep whole hours only: this computer's {utc(zone)} sets {utc(hours)}.</p>
  {/if}
  {#if busy}<p class="small" role="status">Working</p>{/if}
  {#if note}<p class="small mono" role="status">{note}</p>{/if}
  {#if error}<p class="small note warn" role="alert">{error}</p>{/if}
</div>
