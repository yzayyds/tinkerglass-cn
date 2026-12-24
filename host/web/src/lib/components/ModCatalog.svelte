<script lang="ts">
  import { onMount, tick, untrack } from "svelte";
  import { resolve } from "$app/paths";
  import { app } from "#web/app.svelte.ts";
  import { PREVIEW_PR } from "#web/site.ts";
  import { device, targetPlatform } from "#core/contract.ts";
  import { supportsPlatform, type Manifest, type ModMaturity } from "#core/mod/manifest.ts";
  import type { InstalledMod } from "#core/mod/installed.ts";
  import {
    listKnownMods,
    type CatalogMod,
    type KnownMod,
  } from "#web/mod-proxy.ts";
  import {
    availableUpdates,
    catalogChoices,
    catalogReleases,
    compatibleManifest,
    dependencySatisfied,
    filterMods,
    isInstalledRelease,
    needsReplacement,
    isUntrustedItem,
    mergeRepositories,
    modSelectionKey,
    modVariantKey,
    pickDependencyRelease,
    replacedOwner,
    repositoryOptions,
    sourceLabel,
    versionOptions,
    LOCAL_VERSION,
    type ListedMod,
  } from "#web/mod-catalog.ts";
  import AvailableMod from "./AvailableMod.svelte";
  import { TRUST_POLICY, type TrustRole } from "#core/mod/trust.ts";
  import ErrorNote from "./ErrorNote.svelte";
  import MultiSelect from "./MultiSelect.svelte";
  import Icon from "./Icon.svelte";
  import ChineseGuide from "./ChineseGuide.svelte";
  import { chineseLabels, pluginGuide, type ChineseState, type UserFit } from "#web/plugin-guide.ts";
  import { localizedDeploy } from "#web/test-bundle.ts";
  import { hasLocalizedVersion, localizedArchive } from "#web/localized-versions.ts";

  type LocalMod = { id: string; directory: string; manifest?: Manifest };
  let {
    onselect,
    onversion,
    onkeep,
    selectedVariants = {},
    disabled = false,
    selected = [],
    revision = 0,
    locals = [],
    selectedLocal = [],
    onselectLocal,
    browseAllWhenDisconnected = false,
    installed = [],
    removed = [],
    onselectInstalled,
    recommended = [],
    preselectLocalized = false,
  }: {
    onselect?: (mod: KnownMod, selected: boolean) => void;
    onversion?: (mod: KnownMod) => void;
    onkeep?: (id: string) => void;
    selectedVariants?: Record<string, string>;
    disabled?: boolean;
    selected?: string[];
    revision?: number;
    locals?: LocalMod[];
    selectedLocal?: string[];
    onselectLocal?: (id: string) => void;
    browseAllWhenDisconnected?: boolean;
    installed?: InstalledMod[];
    removed?: string[];
    onselectInstalled?: (id: string, selected: boolean) => void;
    recommended?: string[];
    preselectLocalized?: boolean;
  } = $props();
  let mods = $state<CatalogMod[]>([]);
  const firmwareVersion = $derived(app.fw?.version ?? "");
  const platform = $derived(app.fw?.platform ?? targetPlatform());
  const sdk = $derived(app.bundle?.meta.sdk ?? device.sdk);
  let variants = $state<Record<string, string>>({});
  // the repository a card shows for a mod ID that more than one repository lists
  let repositories = $state<Record<string, string>>({});
  let loading = $state(true);
  // the list stays as it is while a reload runs, and stays hidden until the first load is done
  let loaded = $state(false);
  let error = $state("");
  let query = $state("");
  // each filter is the set of checked values; none checked means no restriction
  let origin = $state<("local" | "remote" | "installed" | "updates")[]>([]);
  let status = $state<ModMaturity[]>([]);
  let trust = $state<TrustRole[]>([]);
  let chineseFilter = $state<"all" | ChineseState>("all");
  let fitFilter = $state<"all" | UserFit>("all");
  let deviceFilter = $state<"all" | "zv902" | "zv300">("all");
  let sort = $state<"name" | "stars" | "downloads" | "attestations" | "author">(
    "name",
  );
  let loadRevision = 0;
  const permitted = $derived(
    mods.filter((mod) => app.allowUntrusted || mod.trusted),
  );
  const choices = $derived(
    catalogChoices(
      mods,
      installed,
      app.allowUntrusted,
      platform,
      firmwareVersion,
      browseAllWhenDisconnected,
      sdk,
      app.devMode || PREVIEW_PR !== undefined,
      // The Chinese edition has already reviewed and translated Snow 2.x,
      // which upstream marks alpha. Keep our recommended item visible without
      // exposing every other trusted alpha plugin by default.
      (mod) => {
        if (!localizedDeploy) return false;
        const guide = pluginGuide(mod.id, mod.version);
        return guide?.chinese === "verified" && guide.fit === "recommended";
      },
    ),
  );
  // The connected app's choices are already limited to its own model. When
  // browsing without goggles, let the visitor split the catalog by model and
  // keep each model's versions separate.
  const activeDevice = $derived(
    firmwareVersion ? (platform === "zv902" || platform === "zv300" ? platform : "all") : deviceFilter,
  );
  $effect(() => {
    if (firmwareVersion && (platform === "zv902" || platform === "zv300")) deviceFilter = platform;
  });
  const deviceChoices = $derived.by(() => {
    const available = activeDevice === "all"
      ? choices
      : choices.filter((mod) => supportsPlatform(mod.manifest, activeDevice));
    if (!localizedDeploy) return available;
    // Most archived versions are still official choices and keep their
    // original identity. A few were withdrawn upstream after we translated
    // them; add those back from our verified archive so "kept" also means
    // selectable, still only when compatible with the current device/SDK.
    const anchor = new Map<string, CatalogMod>();
    const seen = new Map<string, Set<string>>();
    for (const mod of available) {
      if (!anchor.has(mod.id)) anchor.set(mod.id, mod);
      (seen.get(mod.id) ?? seen.set(mod.id, new Set()).get(mod.id)!).add(mod.version);
    }
    const archivedOnly: CatalogMod[] = [];
    for (const [id, versions] of Object.entries(localizedArchive.releases)) {
      const base = anchor.get(id);
      if (!base) continue;
      for (const [version, platforms] of Object.entries(versions)) {
        if (seen.get(id)?.has(version)) continue;
        for (const [archivePlatform, entry] of Object.entries(platforms)) {
          if (activeDevice !== "all" && archivePlatform !== activeDevice) continue;
          if (!entry.manifest.platforms?.[archivePlatform]) continue;
          const manifest = {
            ...entry.manifest,
            platforms: { [archivePlatform]: entry.manifest.platforms[archivePlatform] },
          };
          if (!compatibleManifest(manifest, platform, firmwareVersion, browseAllWhenDisconnected, sdk)) continue;
          archivedOnly.push({
            ...base,
            tag: `v${version}`,
            sha256: entry.sha256,
            version,
            name: manifest.name,
            summary: manifest.summary ?? "",
            manifest,
            downloads: 0,
            stars: null,
            attestations: 0,
            yanked: undefined,
          });
        }
      }
    }
    return [...available, ...archivedOnly];
  });
  const choicesByMod = $derived.by(() => {
    const map = new Map<string, CatalogMod[]>();
    for (const choice of deviceChoices) {
      const key = modSelectionKey(choice);
      const list = map.get(key);
      if (list) list.push(choice);
      else map.set(key, [choice]);
    }
    return map;
  });
  const installedBySourceKey = $derived.by(() => {
    const map = new Map<string, InstalledMod>();
    for (const mod of installed) {
      if (mod.release) map.set(`${mod.release.identity.source}\0${mod.id}`, mod);
    }
    return map;
  });
  const installedReleaseKeys = $derived(
    new Set(
      installed.flatMap((mod) =>
        mod.release
          ? [`${mod.release.identity.source}\0${mod.id}\0${modVariantKey(mod.release.identity)}`]
          : [],
      ),
    ),
  );
  const installedVariants = $derived(
    Object.fromEntries(
      deviceChoices
        .filter((mod) => isInstalledRelease(mod, installed))
        .map((mod) => [modSelectionKey(mod), modVariantKey(mod)]),
    ),
  );
  function versionsFor(mod: KnownMod) {
    return choicesByMod.get(modSelectionKey(mod)) ?? [];
  }
  // a local build counts as chosen when picked, or when it is installed and nothing else replaces it
  function localActive(id: string): boolean {
    return (
      selectedLocal.includes(id) ||
      (installed.some((mod) => mod.id === id && !!mod.local) &&
        !removed.includes(id) &&
        !selected.some((key) => key.endsWith(`\0${id}`)))
    );
  }
  function toggleLocalItem(id: string) {
    if (!selectedLocal.includes(id) && localActive(id))
      onselectInstalled?.(id, true);
    else onselectLocal?.(id);
  }
  function chooseVersion(mod: KnownMod) {
    variants = { ...variants, [modSelectionKey(mod)]: modVariantKey(mod) };
    if (localActive(mod.id)) onselect?.(mod, false);
    else onversion?.(mod);
  }
  // installed before the marketplace or built for another tinkerglass version (both without a release), or installed
  // locally without Developer mode: replaced by a marketplace release, or removed
  const legacyIds = $derived(
    new Set(installed.filter(needsReplacement).map((mod) => mod.id)),
  );
  const localUntrustedIds = $derived(
    new Set(
      installed
        .filter((mod) => !!mod.local && !app.allowUntrusted && !locals.some((item) => item.id === mod.id))
        .map((mod) => mod.id),
    ),
  );
  const localMods = $derived(
    locals.filter(
      (mod) =>
        !!mod.manifest &&
        compatibleManifest(
          mod.manifest,
          platform,
          firmwareVersion,
          browseAllWhenDisconnected,
          sdk,
        ),
    ),
  );
  // one release per repository and mod ID
  const releases = $derived.by(() => {
    if (!loaded || error) return [];
    const listed = catalogReleases(deviceChoices, {
      ...variants,
      ...installedVariants,
      ...selectedVariants,
    });
    // Archived Chinese versions are ordinary choices in the version menu.
    // Keep them even after the latest localized build is installed, so a
    // user can deliberately return to an older Chinese version.
    return listed;
  });
  const releaseItems = $derived(
    releases.map(
      (mod): ListedMod => ({
        kind: "remote",
        mod,
        local: localMods.find((item) => item.id === mod.id &&
          (!localizedDeploy || item.manifest?.version === mod.version)),
      }),
    ),
  );
  // a card shows the repository that is selected, else the installed one while it stays installed, its release is one
  // of the choices and no local checkout is active (cancelling a replacement returns to it), else the one picked in
  // its dropdown
  function shownRepository(id: string): string | undefined {
    const key = selected.find((value) => value.split("\0")[1] === id);
    if (key) return key.split("\0")[0];
    const own = installed.find((mod) => mod.id === id);
    const source = own?.release?.identity.source ?? own?.incompatible?.source;
    if (source && !removed.includes(id) && !localActive(id) && `${source}\0${id}` in installedVariants) return source;
    return repositories[id] || source;
  }
  const available = $derived.by<ListedMod[]>(() => {
    if (!loaded) return [];
    const remote = mergeRepositories(releases, shownRepository);
    // These IDs were renamed upstream. Keep them out of the picker even when
    // the user allows untrusted plugins, unless an old copy is installed.
    const superseded = new Set(["clock", "raw_stream_unlocker"]);
    const items: ListedMod[] = [
      // a local checkout of a listed mod is one more version in that mod's dropdown
      ...localMods
        .filter((mod) => {
          const remoteHasId = remote.some((item) => item.id === mod.id);
          if (!localizedDeploy) return !remoteHasId;
          // Public Chinese site: do not add local-only extras to the official
          // catalog. Keep only a localized plugin that is already installed.
          // Keep local-only extras out of the default catalog, but never hide
          // a localized plugin that is already installed on the goggles.
          // Screen Cast 0.4.1 on the official catalog still names the removed
          // usbvideo build library, so compatibility filtering drops it. Our
          // bundled 0.4.1 is the compatible build and must stay selectable.
          return !remoteHasId && (installed.some((item) => item.id === mod.id) || mod.id === "screencast");
        })
        .map((mod): ListedMod => ({ kind: "local", mod })),
      ...(onselectInstalled
        ? installed
            .filter((mod) =>
              needsReplacement(mod) || localUntrustedIds.has(mod.id)
                ? !remote.some((item) => item.id === mod.id) &&
                  !localMods.some((item) => item.id === mod.id)
                : !(mod.local && localMods.some((item) => item.id === mod.id)) &&
                  !permitted.some(
                    (item) =>
                      item.id === mod.id &&
                      item.source.url === mod.release?.identity.source &&
                      item.tag === mod.release.identity.tag &&
                      item.sha256 === mod.release.identity.sha256,
                  ),
            )
            .map((mod): ListedMod => ({ kind: "installed", mod }))
        : []),
      ...remote
        .filter((mod) => !superseded.has(mod.id) || installed.some((item) => item.id === mod.id))
        .map(
        (mod): ListedMod => ({
          kind: "remote",
          mod,
          local: localMods.find((item) => item.id === mod.id &&
            (!localizedDeploy || item.manifest?.version === mod.version)),
        }),
      ),
    ];
    if (activeDevice === "all") return items;
    return items.filter((item) => {
      const manifest = item.kind === "remote" || item.kind === "local"
        ? item.mod.manifest
        : item.mod.release?.manifest ?? item.mod.local?.meta.manifest;
      return !manifest || supportsPlatform(manifest, activeDevice);
    });
  });
  const previousOf = (mod: KnownMod) => installedBySourceKey.get(modSelectionKey(mod));
  const updatesOf = (mod: KnownMod) => {
    const previous = previousOf(mod);
    return previous ? availableUpdates(previous, versionsFor(mod)) : [];
  };
  // updates not chosen yet: one release each, only where the update is unambiguous
  const pendingUpdates = $derived(
    releases.flatMap((mod) => {
      const updates = onversion ? updatesOf(mod) : [];
      return updates.length === 1 &&
        selectedVariants[modSelectionKey(mod)] !== modVariantKey(updates[0])
        ? [updates[0]]
        : [];
    }),
  );
  function matchesState(
    item: ListedMod,
    state: "installed" | "updates",
  ): boolean {
    if (state === "installed")
      return (
        item.kind === "installed" ||
        (item.kind === "remote" &&
          installed.some((mod) => mod.id === item.mod.id && !!mod.release)) ||
        (item.kind === "remote" && (legacyIds.has(item.mod.id) || localUntrustedIds.has(item.mod.id))) ||
        (item.kind === "local" &&
          installed.some((mod) => mod.id === item.mod.id))
      );
    return (
      item.kind === "remote" &&
      releases.some(
        (mod) => mod.id === item.mod.id && updatesOf(mod).length > 0,
      )
    );
  }
  const stateFiltered = $derived.by(() => {
    if (!origin.length) return available;
    const sources = origin.filter((value) => value === "local" || value === "remote");
    const bySource = sources.length
      ? new Set(filterMods(available, "", sources, "all", "name"))
      : new Set<ListedMod>();
    const states = origin.filter(
      (value) => value === "installed" || value === "updates",
    );
    return available.filter(
      (item) =>
        bySource.has(item) || states.some((state) => matchesState(item, state)),
    );
  });
  // a card switched to its local checkout installs the user's own build, not the untrusted release
  const shownUntrusted = (item: ListedMod) =>
    isUntrustedItem(item) && !(item.kind === "remote" && item.local && localActive(item.mod.id));
  function guideForRelease(id: string, version: string, manifest?: Manifest) {
    if (manifest?.schema === 3) {
      const supported = Object.keys(manifest.platforms);
      const platform = activeDevice === "all"
        ? supported.find((candidate) => hasLocalizedVersion(id, version, candidate))
        : activeDevice;
      return pluginGuide(id, version, platform && hasLocalizedVersion(id, version, platform) ? platform : "__none__");
    }
    return pluginGuide(id, version);
  }
  function guideOf(item: ListedMod) {
    if (item.kind === "local") return pluginGuide(item.mod.id, item.mod.manifest?.version);
    if (item.kind === "remote") return guideForRelease(item.mod.id, item.mod.version, item.mod.manifest);
    return pluginGuide(item.mod.id, item.mod.version);
  }
  const visible = $derived(
    filterMods(stateFiltered, query, "all", status, sort, "all", trust, shownUntrusted)
      .filter((item) => chineseFilter === "all" || guideOf(item)?.chinese === chineseFilter)
      .filter((item) => fitFilter === "all" || guideOf(item)?.fit === fitFilter),
  );
  const trustedVisible = $derived(visible.filter((item) => !shownUntrusted(item)));
  const untrustedVisible = $derived(visible.filter(shownUntrusted));
  const itemKey = (item: ListedMod) =>
    item.kind === "local"
      ? `local:${item.mod.id}`
      : item.kind === "installed"
        ? `installed:${item.mod.id}`
        : `remote:${item.mod.id}`;
  // switching to a local checkout or another repository can move a card between the lists, which draws it anew
  function keepFocus(item: ListedMod, dropdown: "version" | "repository") {
    const card = encodeURIComponent(itemKey(item));
    void tick().then(() => {
      if (document.activeElement && document.activeElement !== document.body) return;
      document.querySelector<HTMLSelectElement>(`li[data-card="${card}"] select[name="${dropdown}"]`)?.focus();
    });
  }
  function chooseRepository(item: ListedMod, url: string) {
    const id = item.mod.id;
    const mod = releases.find((release) => release.id === id && release.source.url === url);
    if (!mod) return;
    keepFocus(item, "repository");
    const moves = itemSelected(item) && !localActive(id);
    repositories = { ...repositories, [id]: url };
    if (moves) onselect?.(mod, false);
  }
  const filtered = $derived(
    !!query.trim() ||
      origin.length > 0 ||
      status.length > 0 ||
      trust.length > 0 ||
      chineseFilter !== "all" ||
      deviceFilter !== "all" ||
      fitFilter !== "all",
  );
  // a legacy, incompatible or locally-installed mod (without Developer mode) starts out migrating to its marketplace release
  const preselected = new Set<string>();
  $effect(() => {
    if (!onselect || loading || error) return;
    for (const item of available) {
      if (
        item.kind !== "remote" ||
        item.mod.yanked !== undefined ||
        (!legacyIds.has(item.mod.id) && !localUntrustedIds.has(item.mod.id)) ||
        preselected.has(item.mod.id)
      )
        continue;
      preselected.add(item.mod.id);
      untrack(() => onselect(item.mod, false));
    }
  });
  // recommended: repository URLs; their mods start out selected (once, so unselecting one sticks)
  const recommendedDone = new Set<string>();
  $effect(() => {
    if (!onselect || loading || error || !recommended.length) return;
    for (const item of releaseItems) {
      if (
        item.kind !== "remote" ||
        !recommended.includes(item.mod.source.url) ||
        recommendedDone.has(modSelectionKey(item.mod))
      )
        continue;
      recommendedDone.add(modSelectionKey(item.mod));
      if (item.mod.yanked === undefined && !untrack(() => itemSelected(item)))
        untrack(() => onselect(item.mod, false));
    }
  });
  // For the Chinese deployment's first visit, start from the verified
  // localized versions of the verified plugins (not the 4 upstream defaults).
  const localizedPreselected = new Set<string>();
  $effect(() => {
    if (!preselectLocalized || loading || error) return;
    const presetDependencies = new Set<string>();
    const dependencyRanges = new Map<string, string[]>();
    const require = (manifest: Manifest) => {
      for (const [id, range] of Object.entries(manifest.requires ?? {})) {
        if (id.startsWith("core.")) continue;
        presetDependencies.add(id);
        dependencyRanges.set(id, [...(dependencyRanges.get(id) ?? []), range]);
      }
    };
    for (const item of releaseItems) {
      if (item.kind !== "remote" || item.mod.yanked !== undefined) continue;
      const itemGuide = guideForRelease(item.mod.id, item.mod.version, item.mod.manifest);
      if (itemGuide?.chinese !== "verified" || itemGuide.fit !== "recommended") continue;
      require(item.mod.manifest);
    }
    for (const local of localMods) {
      if (releaseItems.some((item) => item.kind === "remote" && item.mod.id === local.id && item.mod.version === local.manifest?.version)) continue;
      const localGuide = pluginGuide(local.id, local.manifest?.version);
      if (localGuide?.chinese !== "verified" || localGuide.fit !== "recommended" || !local.manifest) continue;
      require(local.manifest);
    }
    if (onselect) for (const item of releaseItems) {
      if (item.kind !== "remote" || item.mod.yanked !== undefined) continue;
      const itemGuide = guideForRelease(item.mod.id, item.mod.version, item.mod.manifest);
      if (itemGuide?.chinese !== "verified" || (itemGuide.fit !== "recommended" && !presetDependencies.has(item.mod.id))) continue;
      const key = modSelectionKey(item.mod);
      if (localizedPreselected.has(key)) continue;
      localizedPreselected.add(key);
      const compatible = pickDependencyRelease(versionsFor(item.mod), dependencyRanges.get(item.mod.id) ?? []) ?? item.mod;
      if (!untrack(() => itemSelected(item))) untrack(() => onselect(compatible, false));
    }
    // A few localized plugins are not listed by the official catalog API
    // (currently Clock dgalants_clock and StereoDoom). Keep them available as
    // embedded local builds so the Chinese install page still offers them.
    if (onselectLocal) for (const local of localMods) {
      if (releaseItems.some((item) => item.kind === "remote" && item.mod.id === local.id && item.mod.version === local.manifest?.version)) continue;
      const localGuide = pluginGuide(local.id, local.manifest?.version);
      if (localGuide?.chinese !== "verified" || (localGuide.fit !== "recommended" && !presetDependencies.has(local.id))) continue;
      const key = `local:${local.id}`;
      if (localizedPreselected.has(key)) continue;
      localizedPreselected.add(key);
      if (!selectedLocal.includes(local.id)) untrack(() => onselectLocal(local.id));
    }
  });
  // Keep mandatory plugin dependencies checked. For example Screen Cast
  // requires Network even though Network itself is optional / on demand.
  $effect(() => {
    if (!localizedDeploy || loading || error) return;
    const chosen = new Set<string>(selectedLocal);
    for (const key of selected) {
      const id = key.split("\0").at(-1);
      if (id) chosen.add(id);
    }
    const needed = new Map<string, string[]>();
    for (const item of releaseItems) {
      if (item.kind !== "remote" || !chosen.has(item.mod.id)) continue;
      for (const [id, range] of Object.entries(item.mod.manifest.requires ?? {})) {
        if (id.startsWith("core.")) continue;
        needed.set(id, [...(needed.get(id) ?? []), range]);
      }
    }
    for (const local of localMods) {
      if (!chosen.has(local.id) || !local.manifest) continue;
      for (const [id, range] of Object.entries(local.manifest.requires ?? {})) {
        if (id.startsWith("core.")) continue;
        needed.set(id, [...(needed.get(id) ?? []), range]);
      }
    }
    for (const [id, ranges] of needed) {
      const item = releaseItems.find((candidate) => candidate.kind === "remote" && candidate.mod.id === id && candidate.mod.yanked === undefined);
      if (item?.kind !== "remote") {
        if (onselectLocal && localMods.some((local) => local.id === id)) untrack(() => onselectLocal(id));
        continue;
      }
      // A previously selected newer version (for example Network 0.4.0)
      // may not satisfy Screen Cast's ^0.3.0. Keep the dependency checked,
      // but move it to the newest release satisfying every selected range.
      if (chosen.has(id) && dependencySatisfied(item.mod.version, ranges)) continue;
      const choice = pickDependencyRelease(versionsFor(item.mod), ranges);
      if (choice && onselect) untrack(() => onselect(choice, false));
    }
  });
  function migration(
    item: ListedMod,
    isSelected: boolean,
  ): "migrate" | "remove" | "unlisted" | "local-untrusted" | "incompatible" | undefined {
    const id = item.mod.id;
    if (removed.includes(id)) return "remove";
    if (item.kind === "installed" && item.mod.incompatible) return "incompatible";
    if (legacyIds.has(id))
      return !isSelected ? "remove" : item.kind === "installed" ? "unlisted" : "migrate";
    if (localUntrustedIds.has(id))
      return !isSelected ? "remove" : item.kind === "installed" ? "local-untrusted" : "migrate";
    return undefined;
  }
  function itemSelected(item: ListedMod): boolean {
    const id = item.mod.id;
    const other = (key: string | null) =>
      selected.some((value) => value !== key && value.endsWith(`\0${id}`));
    if (item.kind === "local") return localActive(id);
    if (item.kind === "installed")
      return (
        !removed.includes(id) && !selectedLocal.includes(id) && !other(null)
      );
    const key = modSelectionKey(item.mod);
    return (
      (!!item.local && localActive(id)) ||
      selected.includes(key) ||
      (!!installedVariants[key] &&
        !removed.includes(id) &&
        !selectedLocal.includes(id) &&
        !other(key))
    );
  }
  // what select all acts on: the shown mods that can be toggled, one per mod ID
  const toggleable = $derived.by(() => {
    const ids = new Set<string>();
    return visible.filter((item) => {
      const handler =
        item.kind === "local"
          ? onselectLocal
          : item.kind === "installed"
            ? onselectInstalled
            : onselect || onselectLocal;
      if (
        !handler ||
        ids.has(item.mod.id) ||
        (item.kind === "remote" &&
          item.mod.yanked !== undefined &&
          !itemSelected(item))
      )
        return false;
      ids.add(item.mod.id);
      return true;
    });
  });
  const anySelected = $derived(toggleable.some(itemSelected));
  const allSelected = $derived(toggleable.every(itemSelected));
  function toggleAll(select: boolean) {
    for (const item of toggleable.filter(
      (entry) => itemSelected(entry) !== select,
    )) {
      const id = item.mod.id;
      if (item.kind === "local") toggleLocalItem(id);
      else if (item.kind === "installed")
        onselectInstalled?.(id, itemSelected(item));
      else if (item.local && localActive(id)) toggleLocalItem(id);
      else onselect?.(item.mod, itemSelected(item));
    }
  }
  const selectedCount = $derived(available.filter(itemSelected).length);
  function resetFilters() {
    query = "";
    origin = [];
    status = [];
    trust = [];
    chineseFilter = "all";
    deviceFilter = firmwareVersion && (platform === "zv902" || platform === "zv300") ? platform : "all";
    fitFilter = "all";
  }

  async function load() {
    const current = ++loadRevision;
    loading = true;
    error = "";
    try {
      const result = await listKnownMods();
      if (current === loadRevision) mods = result;
    } catch (e) {
      if (current === loadRevision)
        error = e instanceof Error ? e.message : String(e);
    } finally {
      if (current === loadRevision) {
        loading = false;
        loaded = true;
      }
    }
  }
  onMount(() => {
    void load();
  });
  $effect(() => {
    if (revision) void load();
  });
</script>

<ChineseGuide items={available.map((item) => {
  if (item.kind === "remote") return { id: item.mod.id, name: item.mod.name, version: item.mod.version };
  if (item.kind === "installed") return { id: item.mod.id, name: item.mod.release?.manifest.name ?? item.mod.local?.meta.manifest.name ?? item.mod.id, version: item.mod.version };
  return { id: item.mod.id, name: item.mod.manifest?.name ?? item.mod.id, version: item.mod.manifest?.version ?? "" };
})} />

<p class="small muted">
  Each mod lives in its own repository. Only mods from the {TRUST_POLICY.org} organization
  or trusted by maintainers are shown by default.
</p>
{#if browseAllWhenDisconnected && !firmwareVersion}<p class="small muted">
    Connect goggles to filter by firmware compatibility.
  </p>{/if}
<div class="catalog-controls">
  <label>
    Search mods
    <input
      type="search"
      bind:value={query}
      placeholder="Name, author, description…"
    />
  </label>
  <MultiSelect
    label="Source"
    placeholder="All sources"
    bind:selected={origin}
    options={[
      { value: "local", label: "Local" },
      { value: "remote", label: "Remote" },
      { value: "installed", label: "Installed" },
      { value: "updates", label: "Update available" },
    ]}
  />
  <MultiSelect
    label="Stability"
    placeholder="All mods"
    bind:selected={status}
    options={[
      { value: "stable", label: "Stable" },
      ...(app.devMode || PREVIEW_PR !== undefined ? [{ value: "alpha" as const, label: "Alpha" }] : []),
      { value: "beta", label: "Beta" },
      { value: "eol", label: "End of life" },
    ]}
  />
  <MultiSelect
    label="Trust"
    placeholder="Any"
    bind:selected={trust}
    options={[
      { value: "provenance", label: "Built by GitHub Actions" },
      { value: "org", label: "Built by tinkerglass" },
      { value: "maintainer", label: "Trusted by maintainers" },
    ]}
  />
  <label>
    适用设备
    <select bind:value={deviceFilter}>
      <option value="all" disabled={!!firmwareVersion}>全部设备</option>
      <option value="zv902" disabled={!!firmwareVersion && platform !== "zv902"}>大疆 G3</option>
      <option value="zv300" disabled={!!firmwareVersion && platform !== "zv300"}>大疆 N3</option>
    </select>
  </label>
  <label>
    Sort by
    <select bind:value={sort}>
      <option value="name">Name</option><option value="stars">
        Stars
      </option><option value="downloads">Downloads</option><option
        value="attestations"
      >
        Attestations
      </option>
      <option value="author">Author</option>
    </select>
  </label>
  <label>
    中文状态
    <select bind:value={chineseFilter}>
      <option value="all">全部</option>
      <option value="verified">{chineseLabels.verified}</option>
      <option value="pending">{chineseLabels.pending}</option>
    </select>
  </label>
  <label>
    安装建议
    <select bind:value={fitFilter}>
      <option value="all">全部</option>
      <option value="recommended">推荐安装</option>
      <option value="optional">非必要 · 按需</option>
      <option value="avoid">普通用户不建议</option>
    </select>
  </label>
</div>
{#if error}<ErrorNote
    title="Could not load the mods"
    text={error}
    onretry={load}
  />
{:else if loaded && !available.length}<p class="empty small muted" role="status">
    No mods available.
  </p>
{/if}
{#if available.length}
  <div class="list-head">
    <div class="chips">
      <span class="chip" aria-live="polite">
        <Icon name="filter" size={16} /> Showing {visible.length} of {available.length}
        mods
      </span>
      {#if selectedCount}<span class="chip accent">
          <Icon name="check" size={16} />
          {selectedCount}
          {selectedCount === 1 ? "mod" : "mods"} selected
        </span>{/if}
      {#if pendingUpdates.length}
        <button
          type="button"
          class="tool orange"
          {disabled}
          onclick={() => pendingUpdates.forEach(chooseVersion)}
        >
          <Icon name="download" size={16} /> Update all ({pendingUpdates.length})
        </button>
      {/if}
    </div>
    <div class="actions">
      {#if filtered}
        <button type="button" class="tool" onclick={resetFilters}>
          <Icon name="refresh" size={16} /> Reset filters
        </button>
      {/if}
      {#if toggleable.length && !allSelected}
        <button
          type="button"
          class="tool"
          {disabled}
          onclick={() => toggleAll(true)}
        >
          <Icon name="checks" size={16} /> Select all
        </button>
      {/if}
      {#if anySelected}
        <button
          type="button"
          class="tool"
          {disabled}
          onclick={() => toggleAll(false)}
        >
          <Icon name="close" size={16} /> Deselect all
        </button>
      {/if}
    </div>
  </div>
{/if}
{#if available.length && !visible.length}<p
    class="empty small muted"
    role="status"
  >
    No mods match these filters.
  </p>{/if}
{#snippet card(item: ListedMod)}
  {#if item.kind === "local"}
    <AvailableMod
      id={item.mod.id}
      manifest={item.mod.manifest}
      local
      selected={localActive(item.mod.id)}
      versions={localizedDeploy && item.mod.manifest
        ? [{ value: LOCAL_VERSION, label: `v${item.mod.manifest.version} · 已汉化（中文版）` }]
        : versionOptions([], () => false, item.mod)}
      versionValue={LOCAL_VERSION}
      migration={migration(item, localActive(item.mod.id))}
      detailHref={item.mod.directory ? resolve(
        "/mod/local/[[dir]]",
        { dir: encodeURIComponent(item.mod.directory) },
      ) : undefined}
      {disabled}
      onselect={onselectLocal
        ? () => toggleLocalItem(item.mod.id)
        : undefined}
    />
  {:else if item.kind === "installed"}
    {@const isSelected = itemSelected(item)}
    <AvailableMod
      id={item.mod.id}
      version={item.mod.version}
      manifest={item.mod.release?.manifest ??
        item.mod.local?.meta.manifest}
      local={!!item.mod.local}
      selected={isSelected}
      {disabled}
      migration={migration(item, isSelected)}
      onselect={() => onselectInstalled?.(item.mod.id, isSelected)}
    />
  {:else}
    {@const key = modSelectionKey(item.mod)}
    {@const previous = previousOf(item.mod)}
    {@const updates = updatesOf(item.mod)}
    {@const versions = versionsFor(item.mod)}
    {@const localSelected = !!item.local && localActive(item.mod.id)}
    {@const isSelected = itemSelected(item)}
    <AvailableMod
      id={item.mod.id}
      manifest={item.mod.manifest}
      source={item.mod.source}
      tag={item.mod.tag}
      stars={item.mod.stars}
      downloads={item.mod.downloads}
      attestations={localSelected ? null : item.mod.attestations}
      trust={localSelected ? undefined : item.mod.trust}
      origin={localSelected ? undefined : sourceLabel(item.mod) ?? undefined}
      replaces={replacedOwner(item.mod, installed) ?? undefined}
      migration={migration(item, isSelected)}
      versions={versionOptions(
        versions,
        (release) =>
          installedReleaseKeys.has(
            `${item.mod.source.url}\0${item.mod.id}\0${modVariantKey(release)}`,
          ),
        localizedDeploy ? undefined : item.local,
        (version, manifest) => guideForRelease(item.mod.id, version, manifest)?.chinese === "verified"
          ? "已汉化（中文版）" : "未汉化（英文原版）",
      )}
      versionValue={localSelected
        ? LOCAL_VERSION
        : modVariantKey(item.mod)}
      repositories={repositoryOptions(releases, item.mod.id)}
      repository={item.mod.source.url}
      onrepository={(url) => chooseRepository(item, url)}
      onversion={(variant) => {
        keepFocus(item, "version");
        if (variant === LOCAL_VERSION) {
          if (item.local && !localSelected) onselectLocal?.(item.mod.id);
          return;
        }
        const mod = versions.find(
          (choice) => modVariantKey(choice) === variant,
        );
        if (mod) chooseVersion(mod);
      }}
      detailHref={`${resolve("/mod/[host]/[owner]/[repo]/[tag]", { host: new URL(item.mod.source.url).hostname, owner: item.mod.source.owner, repo: item.mod.source.repo, tag: item.mod.tag })}?mod=${encodeURIComponent(item.mod.id)}&sha256=${item.mod.sha256}`}
      yanked={item.mod.yanked}
      update={updates.length
        ? {
            version: updates[0].version,
            chosen: selectedVariants[key] === modVariantKey(updates[0]),
          }
        : undefined}
      selected={isSelected}
      {disabled}
      onselect={localSelected
        ? () => toggleLocalItem(item.mod.id)
        : onselect
          ? () => onselect?.(item.mod, isSelected)
          : undefined}
    >
      {#if isSelected && !localSelected && selectedVariants[key] && selectedVariants[key] !== modVariantKey(item.mod)}
        <ErrorNote
          title="Version unavailable"
          text="Selected release variant is no longer available or compatible. Select another version."
        />
        <button
          type="button"
          {disabled}
          onclick={() => chooseVersion(item.mod)}
        >
          <Icon name="refresh" size={16} /> Use {item.mod.tag}
        </button>
      {/if}
      {#if onkeep && previous && updates.length && isSelected}
        <div class="update">
          <p class="small">
            Update available: {updates[0].version} (installed: {previous.version})
          </p>
          <div class="row">
            <button
              type="button"
              {disabled}
              aria-pressed={!selectedVariants[key]}
              onclick={() => onkeep?.(previous.id)}
            >
              <Icon name="check" size={16} /> Keep {previous.version}
            </button>
            {#if updates.length === 1}
              <button
                type="button"
                {disabled}
                aria-pressed={selectedVariants[key] ===
                  modVariantKey(updates[0])}
                onclick={() => chooseVersion(updates[0])}
              >
                <Icon name="download" size={16} /> Install {updates[0]
                  .version}
              </button>
            {:else}
              <span class="small">Choose an update variant above.</span>
            {/if}
          </div>
        </div>
      {/if}
    </AvailableMod>
  {/if}
{/snippet}
{#if trustedVisible.length}
  <ul class="mods" aria-label="Available mods">
    {#each trustedVisible as item (itemKey(item))}
      <li data-card={encodeURIComponent(itemKey(item))}>{@render card(item)}</li>
    {/each}
  </ul>
{/if}
{#if untrustedVisible.length}
  <div class="untrusted-head">
    <h3>Untrusted ({untrustedVisible.length})</h3>
    <p class="small muted">
      Not built in the {TRUST_POLICY.org} organization or trusted by maintainers; shown because
      untrusted mods are allowed in Developer settings.
    </p>
  </div>
  <ul class="mods" aria-label="Untrusted mods">
    {#each untrustedVisible as item (itemKey(item))}
      <li data-card={encodeURIComponent(itemKey(item))}>{@render card(item)}</li>
    {/each}
  </ul>
{/if}

<style>
  .catalog-controls {
    display: grid;
    grid-template-columns: minmax(200px, 2fr) repeat(4, minmax(135px, 1fr));
    gap: 12px;
  }
  .catalog-controls label {
    display: grid;
    gap: 5px;
    font-size: 13px;
    font-weight: 620;
    min-width: 0;
  }
  .catalog-controls input,
  .catalog-controls select {
    width: 100%;
    min-width: 0;
  }
  .catalog-controls select {
    box-sizing: border-box;
    font-weight: 400;
  }
  @media (min-width: 701px) {
    .catalog-controls input,
    .catalog-controls select {
      height: 41px;
    }
  }
  .catalog-controls input {
    font-size: 15px;
  }
  @media (pointer: coarse), (max-width: 600px) {
    .catalog-controls input {
      font-size: 16px;
    }
  }
  .list-head {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    justify-content: space-between;
    gap: 10px;
  }
  .chips,
  .actions {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 8px;
  }
  .tool,
  .chip {
    min-height: 34px;
    padding: 6px 12px;
    border-radius: 10px;
    font: 620 13px/1 var(--f-ui);
    gap: 6px;
  }
  .chip {
    display: inline-flex;
    align-items: center;
    border: 1px solid var(--line);
    background: var(--surface-2);
    color: var(--muted);
  }
  .chip.accent {
    border-color: color-mix(in srgb, var(--accent) 35%, transparent);
    background: var(--accent-soft);
    color: var(--accent);
  }
  @media (max-width: 700px) {
    .catalog-controls {
      grid-template-columns: repeat(2, minmax(0, 1fr));
    }
    .catalog-controls label:first-child {
      grid-column: 1 / -1;
    }
    .catalog-controls input {
      font-size: 16px;
    }
  }
  .mods {
    list-style: none;
    margin: 0;
    padding: 0;
    display: grid;
    gap: 14px;
    grid-template-columns: repeat(auto-fit, minmax(min(290px, 100%), 1fr));
  }
  .untrusted-head {
    display: grid;
    gap: 2px;
    margin-top: 10px;
  }
  .untrusted-head h3 {
    margin: 0;
    font-size: 16px;
    color: var(--bad);
  }
  .untrusted-head p {
    margin: 0;
  }
  .empty {
    display: grid;
    justify-items: start;
    gap: 10px;
    padding: 18px;
    border: 1px dashed var(--line-strong);
    border-radius: var(--r);
    background: var(--surface);
  }
  .update {
    display: grid;
    gap: 8px;
  }
  .orange {
    background: var(--update);
    border-color: transparent;
    color: var(--update-ink);
    font-weight: 700;
  }
  .orange:hover:not(:disabled) {
    background: var(--update-hover);
    border-color: transparent;
    color: var(--update-ink);
  }
</style>
