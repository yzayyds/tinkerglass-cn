import { readLocalModRelease, type LocalModRelease } from "#core/mod/compose.ts";
import { localizedArchive } from "./localized-versions.ts";

/**
 * Load one of the older Chinese localized plugin builds kept by this site.
 * The version dropdown still points at the matching official release's
 * identity, but the installer swaps in this reviewed Chinese archive instead
 * of downloading the English official one.
 */
export async function loadLocalizedArchive(id: string, version: string, platform: string,
  resolveUrl: (path: string) => string): Promise<LocalModRelease> {
  const clean = version.replace(/^v/, "");
  const entry = localizedArchive.releases[id]?.[clean]?.[platform];
  if (!entry) throw new Error(`${id} ${version} (${platform}): no archived Chinese build`);
  const url = resolveUrl(`localized-archive/${entry.file}`);
  const response = await fetch(url, { cache: "force-cache" });
  if (!response.ok) throw new Error(`${id} ${version}: archived Chinese build unavailable (HTTP ${response.status})`);
  const archive = new Uint8Array(await response.arrayBuffer());
  if (archive.length !== entry.size) throw new Error(`${id} ${version}: archived Chinese build has the wrong size`);
  const local = await readLocalModRelease(archive);
  if (local.sha256 !== entry.sha256) throw new Error(`${id} ${version}: archived Chinese build has the wrong hash`);
  if (local.mod.meta.manifest.id !== id || local.mod.meta.manifest.version !== clean) {
    throw new Error(`${id} ${version}: archived Chinese build identifies as another version`);
  }
  return local;
}
