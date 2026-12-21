// Local hardware-test helper: with ?fullbundle in the tab URL, allow the
// bundled all-plugin test installer even when other mods are already installed.
// The marker lives only in this tab's sessionStorage; ordinary installs keep
// their marketplace path unchanged.
// Plain Node tests may import this module without Vite's `import.meta.env`.
export const localizedDeploy = import.meta.env?.VITE_TG_LOCALIZED_DEPLOY === "1";

export function fullBundleTest(): boolean {
  if (localizedDeploy) return true;
  if (typeof window === "undefined") return false;
  try {
    if (new URLSearchParams(location.search).has("fullbundle")) {
      sessionStorage.setItem("tg.fullbundle-test", "1");
      return true;
    }
    return sessionStorage.getItem("tg.fullbundle-test") === "1";
  } catch { return false; }
}
