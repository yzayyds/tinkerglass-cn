// The page's own log (USB, ADB and install steps), kept across a reload of the page in
// sessionStorage: a support report made after a reload still has what happened before it.
// Bounded (the last LINES lines), and gone with the tab.
const KEY = "tg.log";
export const LINES = 400;
/** A line with its time, as the goggles' log has it (UTC). */
export const stamped = (s: string, now = new Date()) => `${now.toISOString()} ${s}`;
// the time is optional: lines an older version saved have none
export const maskDeviceLabel = (l: string) => l.replace(/^(\d{4}-\S+Z )?connected \(USB [\s\S]*\)$/, "$1connected (goggles)");

// the store is resolved inside the try: reading sessionStorage throws where the browser denies it
export function keptLog(store?: Pick<Storage, "getItem">): string[] {
  try {
    const v = JSON.parse((store ?? globalThis.sessionStorage)?.getItem(KEY) ?? "[]");
    return Array.isArray(v) ? v.filter((l): l is string => typeof l === "string").slice(-LINES).map(maskDeviceLabel) : [];
  } catch { return []; }
}

export function keepLog(lines: string[], store?: Pick<Storage, "setItem">) {
  try { (store ?? globalThis.sessionStorage)?.setItem(KEY, JSON.stringify(lines.slice(-LINES).map(maskDeviceLabel))); } catch { /* private mode, quota */ }
}
