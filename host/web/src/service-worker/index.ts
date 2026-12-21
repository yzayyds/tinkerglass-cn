// The service worker: offline use and one version at a time (logic in lib/offline.ts).
// Built by SvelteKit for production only; the page registers it (lib/update.svelte.ts).
import { version } from "$app/env";
import { assets, immutable, prerendered } from "$app/manifest";
import { self } from "$app/service-worker";
import { serviceWorker } from "#web/offline.ts";
import { BUNDLES } from "#web/site.ts";

serviceWorker(self, {
  version,
  prerendered: prerendered.map((f) => f.path),
  immutable: immutable.map((f) => f.path),
  // A static file at `dir/index.html` is served as `dir/`; cache it under
  // the URL that the browser actually requests (needed by the downloads page).
  assets: assets.map((f) => f.path).map((p) => p.replace(/(^|\/)index\.html$/, "$1")),
  bundles: Object.values(BUNDLES).filter((b) => b.sha256),
});
