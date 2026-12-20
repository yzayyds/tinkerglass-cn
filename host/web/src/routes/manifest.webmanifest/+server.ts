// The web app manifest (lib/pwa.ts), prerendered to <base>/manifest.webmanifest.
import { webManifest } from "#web/pwa.ts";
import { IS_DEV, PREVIEW_PR, SOURCE } from "#web/site.ts";
import { zh } from "#web/zh-cn/index.ts";

export const prerender = true;

export const GET = () => {
  const manifest = webManifest({ preview: SOURCE === "preview", pr: PREVIEW_PR, dev: IS_DEV });
  return new Response(JSON.stringify({
    ...manifest,
    lang: "zh-CN",
    description: zh(manifest.description),
  }, null, 2), {
    headers: { "content-type": "application/manifest+json" },
  });
};
