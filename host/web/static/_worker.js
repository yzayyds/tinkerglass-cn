// Cloudflare Pages advanced-mode worker. Static requests fall through to the
// uploaded site; eyepiece-pc installers are streamed through our own domain so
// visitors never need to reach GitHub directly.
const RELEASE = "https://github.com/tinkerglass-org/eyepiece-pc/releases/download/v0.4.0/";
const PREFIX = "/downloads/eyepiece-pc/";
const FILES = new Set([
  "eyepiece-pc-v0.4.0-windows-x86_64.zip",
  "eyepiece-pc-v0.4.0-linux-x86_64.AppImage",
  "eyepiece-pc-v0.4.0-linux-x86_64.tar.gz",
  "eyepiece-pc-v0.4.0-macos-arm64.dmg",
]);

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    if ((request.method === "GET" || request.method === "HEAD") && url.pathname.startsWith(PREFIX)) {
      const name = decodeURIComponent(url.pathname.slice(PREFIX.length));
      if (FILES.has(name)) {
        try {
          // Cloudflare fetches the official asset server-side and streams it
          // to the browser from tinkerglass-cn.pages.dev.
          const upstream = await fetch(RELEASE + name, {
            method: request.method,
            redirect: "follow",
            cf: { cacheEverything: true, cacheTtl: 86400 },
          });
          if (!upstream.ok) {
            return new Response(`下载源暂时不可用（HTTP ${upstream.status}），请稍后重试。`, {
              status: 502,
              headers: { "content-type": "text/plain; charset=utf-8" },
            });
          }
          const headers = new Headers();
          headers.set("content-type", upstream.headers.get("content-type") || "application/octet-stream");
          headers.set("content-disposition", `attachment; filename="${name}"`);
          headers.set("cache-control", "public, max-age=86400");
          const length = upstream.headers.get("content-length");
          if (length) headers.set("content-length", length);
          return new Response(upstream.body, { status: upstream.status, headers });
        } catch {
          return new Response("下载源暂时不可用，请稍后重试。", {
            status: 502,
            headers: { "content-type": "text/plain; charset=utf-8" },
          });
        }
      }
    }
    return env.ASSETS.fetch(request);
  },
};
