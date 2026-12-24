<script lang="ts">
  import { onDestroy, onMount } from "svelte";
  import { goto } from "$app/navigation";
  import { resolve } from "$app/paths";
  import { app, localMods, type MarketplacePreview } from "#web/app.svelte.ts";
  import { fitsRamInstall } from "#core/plan.ts";
  import { isCore } from "#core/mod/manifest.ts";
  import type { KnownMod } from "#core/mod/proxy.ts";
  import type { InstalledMods } from "#core/mod/installed.ts";
  import {
    DEFAULT_MODS,
    isLegacyMod,
    marketplaceSelection,
    modSelectionKey,
    modVariantKey,
  } from "#web/mod-catalog.ts";
  import AddRepository from "./AddRepository.svelte";
  import ModCatalog from "./ModCatalog.svelte";
  import ErrorNote from "./ErrorNote.svelte";
  import ExperimentalWarning from "./ExperimentalWarning.svelte";
  import InstallSpace from "./InstallSpace.svelte";
  import ModReview from "./ModReview.svelte";
  import UsbClaimNote from "./UsbClaimNote.svelte";
  import { localizedDeploy } from "#web/test-bundle.ts";
  import { guideIds } from "#web/plugin-guide.ts";

  let selectedMods = $state<KnownMod[]>([]);
  let selectedLocal = $state<string[]>([]);
  let files = $state<File[]>([]);
  let remove = $state<string[]>([]);
  let busy = $state(false);
  let adding = $state(false);
  let error = $state("");
  let catalogRevision = $state(0);
  let preview = $state<MarketplacePreview | null>(null);
  let snapshot = $state<InstalledMods | null>(null);
  let snapshotLoading = $state(true);
  let snapshotError = $state("");
  const installed = $derived(snapshot?.mods ?? []);
  const installedPlugins = $derived(installed.filter((mod) => !isCore(mod.id)));
  const allInstalledDeselected = $derived(
    installedPlugins.length > 0 &&
      selectedMods.length === 0 &&
      selectedLocal.length === 0 &&
      installedPlugins.every((mod) => remove.includes(mod.id)),
  );
  const locals = $derived(
    [
      ...localMods.map(({ id, directory }) => ({
        id,
        directory,
        manifest: app.bundle?.meta.mods.find((mod) => mod.manifest.id === id)
          ?.manifest,
      })),
      ...(localizedDeploy ? (app.bundle?.meta.mods ?? []) : [])
        .filter((mod) => !isCore(mod.manifest.id))
        .map((mod) => ({ id: mod.manifest.id, directory: "", manifest: mod.manifest })),
    ],
  );
  const selected = $derived(selectedMods.map(modSelectionKey));
  const selectedVariants = $derived(
    Object.fromEntries(
      selectedMods.map((mod) => [modSelectionKey(mod), modVariantKey(mod)]),
    ),
  );
  const sources = $derived([
    ...new Set(selectedMods.map((mod) => mod.source.url)),
  ]);

  async function loadInstalled() {
    snapshotLoading = true;
    snapshotError = "";
    try {
      snapshot = await app.installedSnapshot();
    } catch (e) {
      snapshotError = e instanceof Error ? e.message : String(e);
    } finally {
      snapshotLoading = false;
    }
  }
  onMount(() => {
    void loadInstalled();
    if (localMods.length || localizedDeploy) void app.loadBundle().catch(() => {});
  });
  onDestroy(() => {
    void app.releaseMarketplace();
  });

  function toggleMod(mod: KnownMod, isSelected: boolean) {
    const next = marketplaceSelection(
      mod,
      isSelected,
      installed,
      selectedMods,
      remove,
    );
    selectedMods = next.requests;
    remove = next.removed;
    selectedLocal = selectedLocal.filter((id) => id !== mod.id);
    preview = null;
  }
  function toggleLocal(id: string) {
    const wasSelected = selectedLocal.includes(id);
    selectedLocal = wasSelected
      ? selectedLocal.filter((item) => item !== id)
      : [...selectedLocal, id];
    selectedMods = selectedMods.filter((item) => item.id !== id);
    remove =
      wasSelected && installed.some((item) => item.id === id)
        ? [...new Set([...remove, id])]
        : remove.filter((item) => item !== id);
    preview = null;
  }
  function selectVersion(mod: KnownMod) {
    const key = modSelectionKey(mod);
    const previous = installed.find(
      (item) =>
        item.id === mod.id && item.release?.identity.source === mod.source.url,
    );
    if (
      selected.includes(key) ||
      (previous && !remove.includes(mod.id) && !selectedLocal.includes(mod.id))
    ) {
      selectedMods = selectedMods.filter((item) => item.id !== mod.id);
      if (
        !previous?.release ||
        previous.release.identity.tag !== mod.tag ||
        previous.release.identity.sha256 !== mod.sha256
      )
        selectedMods = [...selectedMods, mod];
    }
    preview = null;
  }
  function addMods(mods: KnownMod[]) {
    for (const mod of mods) {
      selectedMods = [
        ...selectedMods.filter((item) => item.id !== mod.id),
        mod,
      ];
      selectedLocal = selectedLocal.filter((id) => id !== mod.id);
      remove = remove.filter((id) => id !== mod.id);
    }
    preview = null;
    catalogRevision++;
  }
  function removeSource(url: string) {
    selectedMods = selectedMods.filter((mod) => mod.source.url !== url);
    preview = null;
  }
  function keepVersion(id: string) {
    selectedMods = selectedMods.filter((mod) => mod.id !== id);
    remove = remove.filter((item) => item !== id);
    preview = null;
  }
  async function prepare() {
    busy = true;
    error = "";
    preview = null;
    const requested = selectedMods, removals = remove, chosenFiles = files, installed = snapshot, local = selectedLocal;
    try {
      const ready = await app.previewMarketplace(requested, removals, chosenFiles, installed, local);
      // a selection that changed while it ran makes this plan stale
      if (requested !== selectedMods || removals !== remove || chosenFiles !== files || installed !== snapshot || local !== selectedLocal) return;
      preview = ready;
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
    } finally {
      busy = false;
      catalogRevision++;
    }
  }
  function apply(ram: boolean) {
    if (!preview) return;
    const selected = preview.prepared.plan.mods
      .filter((mod) => !mod.manifest.id.startsWith("core."))
      .map((mod) => mod.manifest.id);
    void app.install(selected, {
      ram,
      marketplace: preview,
      downgrade: !!preview.downgrade,
    });
  }
</script>

<div class="install-page">
  <header class="card intro">
    <div class="heading">
      <span class="eyebrow">Marketplace</span>
      <h2>{installed.length ? "Install or remove mods" : "Install mods"}</h2>
      <p class="muted">
        Check mods to install or keep them, uncheck installed mods to remove them, then review the plan.
      </p>
    </div>
    {#if !app.status?.installed}<ExperimentalWarning />{/if}
    <p class="note info">
      Mods run with device privileges. Check each repository or ZIP before
      installing. Settings and data are kept.
    </p>
  </header>

  {#if localizedDeploy}
    <div class="note info zh-version-note" role="note">
      <p><strong>选版本就是选语言：</strong>版本菜单里标 <strong>“已汉化（中文版）”</strong> 的版本会安装本站的中文构建，包括保留下来的旧版本；标 <strong>“未汉化（英文原版）”</strong> 的版本会从官方市场下载英文原版。</p>
      <p>首次安装默认勾选 {guideIds(undefined, "recommended").length} 个推荐插件，并自动附带必需的依赖；如果已经安装过，默认保留当前已安装的插件，不会额外多选。如果官方刚发布了还没汉化的新版，展开该插件的版本下拉框即可看到并选择它；这时装到的是英文原版。</p>
      <p>屏幕投送必须搭配网络插件：勾选屏幕投送时，网络会被自动保留为勾选状态。</p>
    </div>
  {/if}

  <section class="section" aria-labelledby="marketplace-heading">
    <div class="section-heading">
      <h3 id="marketplace-heading">Available mods</h3>
    </div>
    <p class="small muted">
      Click on a title for details and manifest.
    </p>
    {#if installed.some((mod) => mod.incompatible)}
      <p class="note warn">
        {installed.filter((mod) => mod.incompatible).map((mod) => `${mod.id} ${mod.version}`).join(", ")}
        是为旧版 tinkerglass 构建的，不能继续留在新核心中。页面已自动为每个插件选中当前市场里的兼容版本作为替换；没有可用版本的插件会被移除。
      </p>
    {/if}
    {#if installed.some(isLegacyMod)}
      <p class="note info">
        部分已安装的插件早于插件市场。页面会为它们选中同一插件的市场版本并迁移过去；取消勾选则改为移除。
      </p>
    {/if}
    {#if allInstalledDeselected}
      <p class="note warn" role="alert">
        当前把已安装的插件全部取消了勾选。这只是“将被移除”的预览，尚未真的卸载。
        <button type="button" onclick={() => location.reload()}>恢复已安装选择</button>
      </p>
    {/if}
    {#if snapshotLoading}<p class="small muted" role="status">
        Loading installed mods…
      </p>
    {:else if snapshotError}<ErrorNote
        title="Could not read the installed mods"
        text={snapshotError}
        onretry={loadInstalled}
      />
    {:else}
      <ModCatalog
        recommended={localizedDeploy || app.status?.installed ? [] : DEFAULT_MODS}
        preselectLocalized={localizedDeploy && installed.length === 0}
        onselect={toggleMod}
        onversion={selectVersion}
        onkeep={keepVersion}
        {selectedVariants}
        disabled={busy || adding}
        {selected}
        {installed}
        {locals}
        {selectedLocal}
        onselectLocal={toggleLocal}
        removed={remove}
        onselectInstalled={(id, isSelected) => {
          remove = isSelected
            ? [...new Set([...remove, id])]
            : remove.filter((item) => item !== id);
          selectedMods = selectedMods.filter((item) => item.id !== id);
          selectedLocal = selectedLocal.filter((item) => item !== id);
          preview = null;
        }}
        revision={catalogRevision}
      />
    {/if}
  </section>

  {#if app.allowUntrusted}
    <AddRepository
      {sources}
      disabled={busy || !!app.busy || snapshotLoading || !!snapshotError}
      onadd={addMods}
      onremove={removeSource}
      onbusychange={(value) => {
        adding = value;
      }}
    />
  {/if}

  {#if app.allowUntrusted}<section
      class="card options"
      aria-labelledby="zip-heading"
    >
      <div>
        <h3 id="zip-heading">Add Mod from ZIP file</h3>
        <p class="small muted">Choose mod release ZIPs not listed above.</p>
      </div>
      <label class="source-input">
        Mod ZIP files
        <input
          type="file"
          accept=".zip,application/zip"
          multiple
          disabled={busy || adding}
          onchange={(e) => {
            files = Array.from(e.currentTarget.files ?? []);
            preview = null;
          }}
        />
      </label>
    </section>{/if}

  {#if !preview}
    <section class="card options" aria-labelledby="review-heading">
      <div class="heading">
        <span class="eyebrow">Next step</span>
        <h2 id="review-heading">Review changes</h2>
        <p class="small muted">Check the exact plan before anything is installed.</p>
      </div>
      {#if selectedLocal.length}<p class="small muted">
          Local checkouts can only be tried until restart.
        </p>{/if}
      <div class="row">
        <button
          class="primary"
          onclick={prepare}
          disabled={busy ||
            adding ||
            !!app.busy ||
            snapshotLoading ||
            !!snapshotError}
        >
          Preview
        </button>
        {#if app.status?.installed}<button
            class="ghost"
            onclick={() => {
              app.screen = "overview";
              void goto(resolve("/app"));
            }}
            disabled={busy || adding || !!app.busy}
          >
            Cancel
          </button>{/if}
      </div>
      {#if error}<ErrorNote
          title="Could not prepare the preview"
          text={error}
          ondismiss={() => {
            error = "";
          }}
          scroll
        />{/if}
      {#if app.claimError !== null}<UsbClaimNote scroll />{/if}
      {#if app.error}<ErrorNote
          text={app.error}
          ondismiss={() => {
            app.error = null;
          }}
          scroll
        />{/if}
    </section>
  {:else}
    <section class="card options" aria-label="Prepared plan">
      {#if preview.downgrade}
        <p class="note warn" role="alert">
          Platform downgrade: {preview.downgrade.from} → {preview.downgrade.to}.
          Review the retained mods before installing.
        </p>
      {/if}
      <ModReview
        prepared={preview.prepared}
        localIds={selectedLocal}
        trustedIds={preview.trustedIds}
        currentVersion={preview.snapshot?.version ?? null}
        downgrade={!!preview.downgrade}
        endsTry={!!preview.snapshot?.ram}
      />
      {#if !preview.localBuild}<InstallSpace plan={preview.prepared.plan} />{/if}
      <div class="row">
        {#if !preview.localBuild}<button
            class:primary={!preview.downgrade}
            class:danger={!!preview.downgrade}
            onclick={() => apply(false)}
            disabled={busy ||
              adding ||
              !!app.busy}
          >
            {preview.downgrade
              ? "Downgrade permanently"
              : preview.snapshot?.ram
                ? "End try and apply this plan"
                : "Apply this plan"}
          </button>{/if}
        {#if app.backend.ram}<button
          onclick={() => apply(true)}
          disabled={busy ||
            adding ||
            !!app.busy ||
            !fitsRamInstall(preview.prepared.plan)}
        >
          Try until restart
        </button>{/if}
        <button
          class="ghost"
          onclick={() => {
            preview = null;
          }}
          disabled={busy || !!app.busy}
        >
          Cancel
        </button>
      </div>
      {#if !fitsRamInstall(preview.prepared.plan)}<ErrorNote
          title="Too large for a temporary install"
          text="This plan exceeds the RAM install size limit."
        />{/if}
      {#if app.claimError !== null}<UsbClaimNote scroll />{/if}
      {#if app.error}<ErrorNote
          text={app.error}
          ondismiss={() => {
            app.error = null;
          }}
          scroll
        />{/if}
    </section>
  {/if}
</div>

<style>
  .install-page,
  .section {
    display: grid;
    gap: 18px;
    min-width: 0;
  }
  .intro,
  .options {
    gap: 14px;
  }
  .section-heading {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    justify-content: space-between;
    gap: 10px;
  }
  .options h3 + p {
    margin-top: 5px;
  }
  .heading {
    display: grid;
    gap: 6px;
  }
  .heading p {
    margin: 0;
  }
  .source-input {
    display: grid;
    gap: 6px;
    min-width: 0;
    font-weight: 620;
  }
  input[type="file"] {
    width: 100%;
    min-width: 0;
  }
</style>
