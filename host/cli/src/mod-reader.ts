import { fetchGitHubMod, fetchPublicMod, type GitHubRelease } from "../../core/src/github-mod.ts";
import { downloadProxiedMod, modProxyUrl, type ProxiedDownloadOptions } from "../../core/src/mod/proxy.ts";
import { githubModSource, type ModSource } from "../../core/src/mod/source.ts";
import { assessTrust, githubMaintainers, isTrusted, TRUST_POLICY, untrustedError } from "../../core/src/mod/trust.ts";
import { attestationsOf, makeForge } from "../../proxy/src/forge.ts";
import type { Args } from "./registry.ts";

export function modSelection(a: Args): { id: string; tag: string; sha256: string } | undefined {
  const id = a.flags.get("id"), tag = a.flags.get("tag"), sha256 = a.flags.get("sha256");
  if (id === undefined && tag === undefined && sha256 === undefined) return undefined;
  if (typeof id !== "string" || !/^[a-z][a-z0-9_]{1,31}$/.test(id) ||
      typeof tag !== "string" || !/^v?\d[0-9A-Za-z.+-]{0,63}$/.test(tag) ||
      typeof sha256 !== "string" || !/^[0-9a-f]{64}$/.test(sha256))
    throw new Error("--id, --tag and --sha256 must specify one exact mod variant");
  return { id, tag, sha256 };
}

export function modReader(a: Args) {
  const value = a.flags.get("mod-proxy");
  if (value === true || value === "") throw new Error("--mod-proxy needs a URL");
  const proxy = value ? modProxyUrl(value) : undefined;
  if (typeof a.flags.get("allow-untrusted") === "string") throw new Error("--allow-untrusted takes no value");
  const allowUntrusted = a.flags.has("allow-untrusted");
  return (source: ModSource, tag?: string, variant?: { id?: string; sha256?: string;
    installed?: ProxiedDownloadOptions["installed"]; compatibility?: ProxiedDownloadOptions["compatibility"] }) => {
    const choice = { ...(variant?.sha256 ? { sha256: variant.sha256 } : {}), ...(variant?.compatibility ? { platform: variant.compatibility.platform } : {}) };
    const token = process.env.TG_PROXY_TOKEN_GITHUB_COM || process.env.GITHUB_TOKEN;
    if (proxy) return downloadProxiedMod(proxy, source, tag, {
      allowUntrusted, ...(variant?.id ? { modId: variant.id } : {}), ...(variant?.sha256 ? { sha256: variant.sha256 } : {}),
      ...(variant?.installed ? { installed: variant.installed } : {}),
      ...(variant?.compatibility ? { compatibility: variant.compatibility } : {}),
    });
    if (new URL(source.url).hostname !== "github.com")
      throw new Error(`${source.url} is not on github.com; use a proxy supporting this host`);
    const github = githubModSource(source.url);
    const checkSelection = async (release: GitHubRelease) => {
      if (variant?.id && release.mod.meta.manifest.id !== variant.id ||
          variant?.sha256 && release.digest !== variant.sha256)
        throw new Error(`${source.url}@${release.tag} does not match the selected mod variant`);
      if (!allowUntrusted) {
        const controller = new AbortController();
        const forge = makeForge({ fetch, signal: controller.signal, timeoutMs: 60_000, env: process.env });
        try {
          const bundles = await attestationsOf(forge, `${github.owner}/${github.repo}`, release.digest, githubMaintainers(TRUST_POLICY));
          const { trust, reasons } = await assessTrust(bundles, source, release.tag, release.digest);
          if (!isTrusted(trust)) throw untrustedError(source, release.tag, reasons);
        } finally { controller.abort(); }
      }
      return release;
    };
    if (!token) return fetchPublicMod(github, fetch, tag, choice).then(checkSelection);
    const headers = { Authorization: `Bearer ${token}` };
    return fetchGitHubMod(github, {
      repository: (repo) => fetch(`https://api.github.com/repos/${repo.owner}/${repo.repo}`, {
        headers: { ...headers, Accept: "application/vnd.github+json" }, redirect: "error",
      }),
      release: (repo, requested) => fetch(`https://api.github.com/repos/${repo.owner}/${repo.repo}/releases/${requested === undefined ? "latest" : `tags/${encodeURIComponent(requested)}`}`, {
        headers: { ...headers, Accept: "application/vnd.github+json" }, redirect: "error",
      }),
      asset: async (repo, _tag, id) => {
        const apiUrl = `https://api.github.com/repos/${repo.owner}/${repo.repo}/releases/assets/${id}`;
        const response = await fetch(apiUrl, {
          headers: { ...headers, Accept: "application/octet-stream" }, redirect: "manual",
        });
        if (response.status < 300 || response.status >= 400) return response;
        const location = response.headers.get("location");
        if (!location) throw new Error("GitHub asset redirect has no location");
        const url = new URL(location, apiUrl);
        if (url.protocol !== "https:" || !["github.com", "release-assets.githubusercontent.com"].includes(url.hostname) ||
            url.username || url.password)
          throw new Error("unexpected GitHub release download host");
        return fetch(url, { credentials: "omit", redirect: "error" });
      },
      allowApiAsset: true,
    }, tag, choice).then(checkSelection);
  };
}
