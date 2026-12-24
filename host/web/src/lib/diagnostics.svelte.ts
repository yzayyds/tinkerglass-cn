// Reactive state for read-only diagnostics (/app/diagnostics).
// Reuses an active app connection if present, otherwise opens plain ADB directly
// without pushing tinkerglass_link or touching SELinux. Streams the archive
// to a file with showSaveFilePicker; browsers without it (Brave, Android) keep it in memory.
import { sleep, type Device } from "#core/device.ts";
import {
  collectDiagnostics,
  formatDiagnosticsFilename,
  type DiagnosticsProgress,
  type DiagnosticsResult,
  type DiagnosticsSink,
} from "#core/diagnostics.ts";
import { reportEnvironment } from "#core/report-environment.ts";
import { enableAdb, UsbClaimError } from "#core/usb.ts";
import { app } from "./app.svelte.ts";
import { VERSION } from "./site.ts";
import { WebAdbDevice, grantedAdbDevice } from "./webadb.ts";

export type DiagnosticsStage = "idle" | "usb" | "waiting" | "scanning" | "done";

interface SaveWritable {
  write(data: BufferSource): Promise<void>;
  close(): Promise<void>;
  abort(): Promise<void>;
}
interface SaveHandle {
  readonly name: string;
  createWritable(): Promise<SaveWritable>;
}
type SavePickerFn = (opts: {
  suggestedName?: string;
  types?: { description?: string; accept: Record<string, string[]> }[];
}) => Promise<SaveHandle>;

function getSavePicker(): SavePickerFn | null {
  if (typeof window === "undefined") return null;
  const fn = (window as unknown as { showSaveFilePicker?: SavePickerFn }).showSaveFilePicker;
  return typeof fn === "function" ? fn.bind(window) : null;
}

const sanitizeLines = (lines: string[]) =>
  lines.map((l) => l.replace(/^connected \(USB .*\)$/, "connected (goggles)"));

class DiagnosticsState {
  running = $state(false);
  needClick = $state(false);
  stage = $state<DiagnosticsStage>("idle");
  progress = $state<DiagnosticsProgress | null>(null);
  lines = $state<string[]>([]);
  error = $state<string | null>(null);
  claimError = $state<string | null>(null);
  result = $state<DiagnosticsResult | null>(null);
  fullBlackbox = $state(false);
  savedFileName = $state<string | null>(null);
  /** tinkerglass was uninstalled from here after the scan: its results show the state before */
  removed = $state(false);
  /** the uninstall from here failed: why is in app.error or app.claimError */
  removeFailed = $state(false);
  readonly supportsFilePicker = getSavePicker() !== null;
  private platformHint: string | undefined;
  private pendingHandle: SaveHandle | null = null;

  log = (line: string) => {
    this.lines = [...this.lines, line];
  };

  reset() {
    this.running = false;
    this.needClick = false;
    this.stage = "idle";
    this.progress = null;
    this.lines = [];
    this.error = null;
    this.claimError = null;
    this.result = null;
    this.savedFileName = null;
    this.removed = this.removeFailed = false;
    this.pendingHandle = null;
  }

  private async runWithDevice(dev: Device, owned: WebAdbDevice | null) {
    let writable: SaveWritable | null = null;
    const handle = this.pendingHandle;
    try {
      this.stage = "scanning";
      let sink: DiagnosticsSink | undefined;
      if (handle) {
        writable = await handle.createWritable();
        const w = writable;
        sink = {
          write: (chunk) => w.write(chunk as BufferSource),
          close: () => w.close(),
        };
      }
      this.log(`running read-only scan (${dev.label.replace(/^USB .*$/, "goggles")})…`);
      const diagnosticsLines = sanitizeLines(this.lines);
      const host = app.hostLog.length
        ? [...app.hostLog, "--- diagnostics ---", ...diagnosticsLines]
        : diagnosticsLines;
      let lastDetail = "";
      const res = await collectDiagnostics(dev, {
        client: `web ${VERSION}`,
        platform:
          typeof navigator !== "undefined"
            ? reportEnvironment(navigator.userAgent, navigator.maxTouchPoints)
            : undefined,
        host,
        appStatus: app.status,
        fullBlackbox: this.fullBlackbox,
        sink,
        onProgress: (p) => {
          this.progress = p;
          if (p.detail && p.step !== "blackbox" && p.detail !== lastDetail) {
            lastDetail = p.detail;
            this.log(p.detail);
          }
        },
      });
      this.result = res;
      this.savedFileName = handle ? handle.name : null;
      this.pendingHandle = null;
      writable = null;
      this.stage = "done";
      this.log(
        `done: ${res.summary.collected.length} file(s), ` +
          `${res.summary.otherMods.blocking.length} blocking finding(s), ` +
          `${res.summary.otherMods.warnings.length} warning(s)`,
      );
    } catch (e) {
      if (writable) await writable.abort().catch(() => {});
      throw e;
    } finally {
      this.progress = null;
      if (owned) await owned.close().catch(() => {});
    }
  }

  run = async () => {
    if (this.running || app.busy) return;
    this.running = true;
    this.error = null;
    this.claimError = null;
    this.needClick = false;
    this.result = null;
    this.savedFileName = null;
    this.removed = this.removeFailed = false;
    this.pendingHandle = null;
    this.lines = [];
    try {
      // The archive goes straight to a file where the browser can; the picker needs the click, so it comes first.
      const picker = getSavePicker();
      if (picker) {
        try {
          this.pendingHandle = await picker({
            suggestedName: formatDiagnosticsFilename(),
            types: [{ description: "ZIP archive", accept: { "application/zip": [".zip"] } }],
          });
        } catch (e) {
          if (e instanceof Error && e.name === "AbortError") {
            this.stage = "idle";
            return;
          }
          throw e;
        }
      }

      // Reuse an existing connection without disrupting it.
      if (app.dev) {
        await this.runWithDevice(app.dev, null);
        return;
      }
      if (app.g && !app.g.link.lost) {
        await this.runWithDevice(app.g.device(), null);
        return;
      }

      // Otherwise connect plain ADB (no control server, no SELinux patch).
      this.stage = "usb";
      let dev: WebAdbDevice | null = null;
      if (await grantedAdbDevice()) {
        dev = await WebAdbDevice.connect(false, undefined, this.platformHint);
      } else {
        const r = await enableAdb(navigator.usb, {
          log: this.log,
          allowScan: app.devMode,
          confirmEnable: () => app.confirmRisks(),
          confirmFirmware: async () => true,
        });
        this.platformHint = r.alreadyEnabled ? undefined : r.firmware.platform;
        const twice = !r.alreadyEnabled && !!r.firmware.blackbox;
        this.stage = "waiting";
        this.log("waiting for the goggles to come back in ADB mode…");
        let seen: USBDevice | undefined;
        let same = 0;
        for (let i = 0; i < (twice ? 60 : 30) && !dev; i++) {
          await sleep(500);
          const d = (await grantedAdbDevice().catch(() => undefined))?.raw;
          same = d && d === seen ? same + 1 : 0;
          seen = d;
          try {
            if (d && same >= (twice ? 4 : 0)) {
              dev = await WebAdbDevice.connect(false, undefined, this.platformHint);
            }
          } catch {
            /* still settling */
          }
        }
        if (!dev) {
          this.needClick = true;
          this.stage = "idle";
          this.log("click Choose the goggles to grant ADB access");
          return;
        }
      }
      await this.runWithDevice(dev, dev);
    } catch (e) {
      this.stage = "idle";
      if (!this.needClick) this.pendingHandle = null;
      if (e instanceof UsbClaimError) {
        this.claimError = e.reason ?? "";
      } else {
        this.error = e instanceof Error ? e.message : String(e);
      }
      this.log(`error: ${e instanceof Error ? e.message : String(e)}`);
    } finally {
      this.running = false;
    }
  };

  pickDevice = async () => {
    if (this.running) return;
    this.running = true;
    this.error = null;
    this.claimError = null;
    try {
      const dev = await WebAdbDevice.connect(true, undefined, this.platformHint);
      this.needClick = false;
      await this.runWithDevice(dev, dev);
    } catch (e) {
      this.stage = "idle";
      if (!this.needClick) this.pendingHandle = null;
      if (e instanceof UsbClaimError) {
        this.claimError = e.reason ?? "";
      } else {
        this.error = e instanceof Error ? e.message : String(e);
      }
      this.log(`error: ${e instanceof Error ? e.message : String(e)}`);
    } finally {
      this.running = false;
    }
  };

  /** The app's own uninstall (the scan itself stays read-only and leaves no connection open). */
  removeTinkerglass = async (purge: boolean) => {
    if (this.running || app.busy) return;
    this.removed = this.removeFailed = false;
    if (!app.dev && !(app.g && !app.g.link.lost)) {
      await app.connect();
      if (!app.dev && !app.g) {
        if (app.claimError === null) app.error ??= "The goggles did not connect. Connect them in the app, then try again.";
        this.removeFailed = true;
        return;
      }
    }
    await app.remove(purge);
    this.removeFailed = app.error !== null || app.claimError !== null;
    this.removed = !this.removeFailed;
  };

  download() {
    if (!this.result?.zip) return;
    const blob = new Blob([this.result.zip as BlobPart], { type: "application/zip" });
    const url = URL.createObjectURL(blob);
    const a = document.createElement("a");
    a.href = url;
    a.download = this.result.filename;
    a.click();
    URL.revokeObjectURL(url);
  }

  async copySummary(): Promise<boolean> {
    if (!this.result) return false;
    try {
      await navigator.clipboard.writeText(JSON.stringify(this.result.summary, null, 2));
      return true;
    } catch {
      this.error = "copy failed; use Download archive instead";
      return false;
    }
  }
}

export const diagnostics = new DiagnosticsState();
