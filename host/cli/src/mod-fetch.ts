import { mkdirSync, writeFileSync } from "node:fs";
import { join, relative, resolve } from "node:path";
import { modSource } from "../../core/src/mod/source.ts";
import { compareModCounts, listKnownMods, proxiedTrust } from "../../core/src/mod/proxy.ts";
import { isTrusted, matchesTrust, type TrustFilter } from "../../core/src/mod/trust.ts";
import { serveProxy } from "../../proxy/src/server.ts";
import { modReader, modSelection } from "./mod-reader.ts";
import { proxyOptions } from "./proxy-options.ts";
import { INSTALLED, MOD, register, ROOT } from "./registry.ts";

register(`${MOD}list`, {
  summary: "list trusted marketplace mods (built in the tinkerglass-org organization or trusted by maintainers; --allow-untrusted: all; --trust=provenance|org|maintainer: only mods with that verified attestation)",
  usage: "tg mod list [--all] [--sort=downloads|stars] [--allow-untrusted] [--trust=provenance|org|maintainer] [--mod-proxy=<url>] [--proxy-dir=<dir>] [--proxy-config=<file>]",
  run: async (a, out) => {
    for (const flag of a.flags.keys())
      if (!["mod-proxy", "proxy-dir", "proxy-config", "sort", "all", "allow-untrusted", "trust", "json"].includes(flag)) throw new Error(`unknown mod list option --${flag}`);
    if (a.pos.length) throw new Error("mod list takes no arguments");
    if (typeof a.flags.get("all") === "string") throw new Error("--all takes no value");
    if (typeof a.flags.get("allow-untrusted") === "string") throw new Error("--allow-untrusted takes no value");
    const trustFlag = a.flags.get("trust");
    if (trustFlag !== undefined && trustFlag !== "provenance" && trustFlag !== "org" && trustFlag !== "maintainer")
      throw new Error("--trust must be provenance, org or maintainer");
    const trustFilter: TrustFilter = trustFlag ?? "all";
    for (const key of ["proxy-dir", "proxy-config", "mod-proxy"]) {
      const value = a.flags.get(key);
      if (value === true || value === "") throw new Error(`--${key} needs a value`);
    }
    const url = a.flags.get("mod-proxy");
    const sort = a.flags.get("sort");
    if (sort !== undefined && sort !== "downloads" && sort !== "stars")
      throw new Error("--sort must be downloads or stars");
    if (url && (a.flags.has("proxy-dir") || a.flags.has("proxy-config")))
      throw new Error("--proxy-dir and --proxy-config require a local proxy");
    const proxy = url ? null : await serveProxy({ ...proxyOptions(a, 0), port: 0, refresh: false });
    try {
      if (proxy) await proxy.proxy.refresh();
      const proxyUrl = proxy ? proxy.url : String(url);
      const verified = await Promise.all((await listKnownMods(proxyUrl, a.flags.has("all"))).map(async (mod) =>
        ({ mod, trust: await proxiedTrust(proxyUrl, mod) })));
      const mods = verified.filter(({ trust }) => (a.flags.has("allow-untrusted") || isTrusted(trust)) && matchesTrust(trust, trustFilter))
        .map(({ mod, trust }) => ({ ...mod, trust }));
      if (sort) mods.sort((a, b) => compareModCounts(a[sort], b[sort]) ||
        a.name.localeCompare(b.name) || a.source.url.localeCompare(b.source.url));
      const lines = mods.map((mod) =>
        `${mod.id} ${mod.version} ${mod.source.url} ${mod.tag} sha256:${mod.sha256} downloads=${mod.downloads} stars=${mod.stars ?? "unknown"} trust=${(["org", "maintainer", "provenance"] as const).filter((role) => mod.trust[role]).join(",") || "none"}${mod.yanked !== undefined ? ` (yanked${mod.yanked ? `: ${mod.yanked}` : ""})` : ""}`);
      out(lines.join("\n") || "no mods available", { ok: true, mods });
      return 0;
    } finally { await proxy?.close(); }
  },
});

register(`${MOD}fetch`, {
  summary: "cache/register and download a mod release (shared mod proxy cache; --mod-proxy: running proxy)",
  usage: "tg mod fetch <repository URL> [--id=<id> --tag=<tag> --sha256=<digest>] [--out=<file>] [--mod-proxy=<url>] [--proxy-dir=<dir>] [--proxy-config=<file>] [--allow-untrusted]",
  run: async (a, out) => {
    for (const flag of a.flags.keys())
      if (!["out", "mod-proxy", "proxy-dir", "proxy-config", "allow-untrusted", "id", "tag", "sha256", "json"].includes(flag)) throw new Error(`unknown mod fetch option --${flag}`);
    if (a.pos.length !== 1) throw new Error("provide one mod repository URL");
    const selection = modSelection(a);
    const output = a.flags.get("out");
    if (output === true || output === "") throw new Error("--out needs a file path");
    for (const key of ["proxy-dir", "proxy-config", "mod-proxy"]) {
      const value = a.flags.get(key);
      if (value === true || value === "") throw new Error(`--${key} needs a value`);
    }
    const source = modSource(a.pos[0]);
    const release = await (async () => {
      if (a.flags.has("mod-proxy")) return modReader(a)(source, selection?.tag, selection);
      const proxy = await serveProxy({ ...proxyOptions(a, 0), port: 0, refresh: false });
      const flags = new Map(a.flags);
      flags.set("mod-proxy", proxy.url);
      try { return await modReader({ ...a, flags })(source, selection?.tag, selection); }
      finally { await proxy.close(); }
    })();
    // a checkout keeps downloads in its out/; an installed package's folder is not the user's to write to
    const dir = INSTALLED ? process.cwd() : join(ROOT, "out");
    const file = output ? resolve(output) : join(dir, `${release.source.repo}-${release.mod.meta.manifest.version}.zip`);
    if (!output) mkdirSync(dir, { recursive: true });
    writeFileSync(file, release.archive, { flag: "wx" });
    const path = relative(process.cwd(), file);
    out(`${path}: ${release.mod.meta.manifest.id} ${release.mod.meta.manifest.version}`, {
      ok: true, path, source: release.source.url, tag: release.tag, releaseId: release.releaseId,
      assetId: release.assetId, sha256: release.digest,
    });
    return 0;
  },
});
