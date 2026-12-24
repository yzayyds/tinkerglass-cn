// The service worker from the page's side (lib/offline.ts is the worker): register it in
// production builds, notice when a new version waits, and switch only when the user asks and
// nothing runs. `tg web` (vite dev) registers none and removes any left on its origin.
import { dev } from "$app/env";
import { resolve } from "$app/paths";
import { SKIP_WAITING } from "./offline.ts";

/** Every operation (app.svelte.ts `guard`) holds this Web Lock in shared mode, so a tab that
 *  wants to switch versions sees when another tab of this site is in the middle of something. */
export const BUSY_LOCK = "tinkerglass-busy";
/** how often an open page asks the server for a new version (browsers also check on every visit) */
const CHECK_MS = 30 * 60_000;
/** a new version that finishes installing this soon after the page opened switches without asking, if idle */
const AUTO_MS = 10_000;

class Updates {
  /** a new version is installed and waits for a reload */
  waiting = $state<ServiceWorker | null>(null);
  /** another tab switched to a new version: this page runs the old code */
  stale = $state(false);
  /** the whole site is cached: it works offline */
  offline = $state(false);
  /** the reload waits: another tab of this site is busy */
  blocked = $state(false);
  /** "Later": hidden until the next new version */
  dismissed = $state(false);
  private switching = false;
  /** set by the layout: nothing is connected or running (not imported here: app.svelte.ts imports this file) */
  idle: () => boolean = () => false;
  /** set by the layout: this page runs an operation */
  busy: () => boolean = () => false;
  private readonly loaded = Date.now();

  async start() {
    const sw = typeof navigator !== "undefined" ? navigator.serviceWorker : undefined;
    if (!sw) return;
    if (dev) {
      for (const r of await sw.getRegistrations()) await r.unregister();
      return;
    }
    const scope = new URL(resolve("/"), location.href);
    let reg: ServiceWorkerRegistration;
    try {
      reg = await sw.register(new URL("service-worker.js", scope), { scope: scope.pathname, type: "module" });
    } catch { return; }   // no service worker (private mode, unsupported): the site works online as before

    let controlled = !!sw.controller;
    sw.addEventListener("controllerchange", () => {
      if (this.switching) {
        // the page may refuse to unload (an operation started, "leave site?" cancelled): it is then stale
        this.switching = false; this.waiting = null; this.stale = true;
        location.reload();
      }
      else if (controlled) this.stale = true;   // another tab switched; the first install only takes control
      controlled = true;
    });
    const track = (w: ServiceWorker | null) => {
      if (!w) return;
      const check = () => {
        if (w.state === "installed" && sw.controller) {
          this.waiting = w;
          this.dismissed = false;
          // at page load, with nothing connected, switch right away instead of asking
          if (Date.now() - this.loaded < AUTO_MS && this.idle()) void this.reload();
        }
        if (w.state === "redundant" && this.waiting === w) this.waiting = null;
      };
      check();
      w.addEventListener("statechange", check);
    };
    track(reg.waiting);
    track(reg.installing);
    reg.addEventListener("updatefound", () => track(reg.installing));
    void sw.ready.then(() => (this.offline = true));
    setInterval(() => void reg.update().catch(() => {}), CHECK_MS);
  }

  /** Switch to the waiting version (or reload a stale page). The caller makes sure this page
   *  is idle (app.busy); other tabs are asked through the Web Lock. */
  async reload() {
    if (!(await othersIdle())) { this.blocked = true; return; }
    if (this.busy()) return;   // an operation started while the other tabs were asked
    this.blocked = false;
    if (this.waiting && !this.stale) {
      this.switching = true;   // the new worker takes over, then controllerchange reloads
      this.waiting.postMessage(SKIP_WAITING);
    } else location.reload();
  }
}

/** No other tab holds the busy lock (it is free for us exclusively right now). */
async function othersIdle(): Promise<boolean> {
  if (!navigator.locks) return true;
  return navigator.locks.request(BUSY_LOCK, { mode: "exclusive", ifAvailable: true }, (lock) => lock !== null);
}

export const updates = new Updates();
