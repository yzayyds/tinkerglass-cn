import archive from "./localized-archive.json" with { type: "json" };
import type { Manifest } from "#core/mod/manifest.ts";

export type LocalizedArchiveEntry = {
  file: string;
  sha256: string;
  size: number;
  source: string;
  manifest: Extract<Manifest, { schema: 3 }>;
};

export const localizedArchive = archive as {
  version: number;
  releases: Record<string, Record<string, Record<string, LocalizedArchiveEntry>>>;
};

export function localizedVersions(id: string, platform?: string): string[] {
  const versions = localizedArchive.releases[id] ?? {};
  return Object.keys(versions).filter((version) => !platform || !!versions[version][platform]);
}

export function hasLocalizedVersion(id: string, version: string, platform?: string): boolean {
  const platforms = localizedArchive.releases[id]?.[version.replace(/^v/, "")];
  return !!platforms && (platform ? !!platforms[platform] : Object.keys(platforms).length > 0);
}
