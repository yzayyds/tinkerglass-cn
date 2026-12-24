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
  releases: Record<string, Record<string, LocalizedArchiveEntry>>;
};

export function localizedVersions(id: string): string[] {
  return Object.keys(localizedArchive.releases[id] ?? {});
}

export function hasLocalizedVersion(id: string, version: string): boolean {
  return Object.hasOwn(localizedArchive.releases[id] ?? {}, version.replace(/^v/, ""));
}
