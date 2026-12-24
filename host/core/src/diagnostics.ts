// Read-only diagnostics collector: streams broad system info, recursive directory listings,
// tinkerglass logs/state/configs/metadata, other-mod & Android crash artifacts, and /blackbox
// (all of /blackbox/system/, /blackbox/camera/, /blackbox/info/, and latest flight diagnostics
// by default; the entire /blackbox partition with `fullBlackbox: true`) into a ZIP via fflate.
// Never writes to the goggles or changes SELinux. The archive may contain device identifiers
// (serial numbers, full getprop) and config files (including Wi-Fi passwords) and is intended
// to be shared only privately with developers.
import { Zip, ZipDeflate, ZipPassThrough, strToU8 } from "fflate";
import {
  detectPlatform,
  device,
  firmwareFromBuild,
  firmwareFromIncremental,
  firmwareInfo,
} from "./contract.ts";
import { shq, type Device } from "./device.ts";
import { detectOtherMods, splitSections, type OtherModsReport } from "./other-mods.ts";
import type { TgdStatus } from "./tgd.ts";

export interface TinkerglassCheck {
  installed: boolean;
  layout: "versioned" | "flat" | "legacy" | "none";
  vendorPaths: string[];
  dataPaths: string[];
  currentTarget: string | null;
  version: string | null;
  armed: boolean;
  disabled: boolean;
  attempts: string | null;
  lastBoot: string | null;
  lastCrash: string | null;
  bootTrigger: "tinkerglass" | "foreign" | "none" | "unreadable";
  runningProcesses: string[];
}

export interface CollectedFile {
  archivePath: string;
  devicePath: string;
  bytes: number;
  truncated: boolean;
  totalBytes?: number;
}

export interface DiagnosticsDeviceInfo {
  platform: string | null;
  firmware: string | null;
  firmwareStatus: string | null;
  buildVersion: string | null;
  incremental: string | null;
  fingerprint: string | null;
  slotSuffix: string | null;
  bootJson: string | null;
  bootInitRc: string | null;
  selinux: string;
  uname: string | null;
  uptime: string | null;
}

export interface DiagnosticsSummary {
  diagnostics: 1;
  created: string;
  client: string;
  platform?: string;
  fullBlackbox: boolean;
  device: DiagnosticsDeviceInfo;
  tinkerglass: TinkerglassCheck;
  otherMods: OtherModsReport;
  collected: CollectedFile[];
  skipped: { path: string; reason: string }[];
  host?: string[];
  appStatus?: TgdStatus | null;
}

export interface DiagnosticsSink {
  write(chunk: Uint8Array): void | Promise<void>;
  close?(): void | Promise<void>;
}

export interface DiagnosticsResult {
  summary: DiagnosticsSummary;
  /** ZIP bytes when collected in memory; null when streamed directly to `opts.sink`. */
  zip: Uint8Array | null;
  /** Total compressed ZIP bytes produced. */
  archiveBytes: number;
  filename: string;
}

export interface DiagnosticsProgress {
  step: string;
  detail?: string;
  done?: number;
  total?: number;
  /** Compressed ZIP bytes written so far. */
  archiveBytes?: number;
  /** Uncompressed source bytes pulled so far. */
  collectedBytes?: number;
}

const KIB = 1024;
const MIB = 1024 * 1024;
const DEFAULT_MAX_COMPRESSED_BYTES = 256 * MIB;
const ZIP32_MAX_BYTES = 0xffffffff;
/** Kept free below the size limit for summary.json and what deflate still holds. */
const ARCHIVE_RESERVE_BYTES = 4 * MIB;
/** ZIP32 counts entries in 16 bits; a few are left for our own texts. */
const ZIP32_MAX_ENTRIES = 0xffff - 100;
/** A ZIP directory record without its file name. */
const ZIP_DIR_RECORD_BYTES = 46;
const BUDGET_REACHED = "archive size budget reached";
const STAT_CMD_MAX_BYTES = 4096;
const FALLBACK_CHUNK_BYTES = 256 * KIB;
const DMESG_MAX = 1 * MIB;
const LOGCAT_MAX = 2 * MIB;

const TG_PROC_RE = /\b(tgd|tg_tgd|tinkerglass_link|tinkerglass_hub|tg-usbd)\b/;
const RUN_BINARY_EXT_RE = /\.(bgra|raw|yuv|bin)$/i;
const COMPRESSED_EXT_RE = /\.(gz|tgz|zip|xz|zst|bz2|jpg|jpeg|png|mp4|h264|h265)$/i;
/** Kernel and process memory dumps: by far the largest files, so the last to use the size budget. */
const BULK_DUMP_RE = /\/(vmcore[^/]*|coredump|sys_perf)(\/|$)/;
const METADATA_CAPTURE_MAX = 128 * KIB;

const SYSTEM_PULL_TARGETS: readonly { devicePath: string; archivePath: string }[] = [
  { devicePath: "/vendor/default.prop", archivePath: "system/vendor-default.prop" },
  { devicePath: "/vendor/build.prop", archivePath: "system/vendor-build.prop" },
  { devicePath: "/system/build.prop", archivePath: "system/build.prop" },
  { devicePath: "/vendor/etc/fstab.e3t", archivePath: "system/fstab.e3t" },
  { devicePath: "/data/dji/amt/state", archivePath: "system/dji-amt-state" },
  { devicePath: "/data/dji/tg-adb.sh", archivePath: "system/tg-adb.sh" },
  { devicePath: "/data/dji/boot-adb.sh", archivePath: "system/boot-adb.sh" },
];

const BLACKBOX_DEFAULT_FILES: readonly string[] = [
  "/blackbox/flight_latest",
  "/blackbox/flight_oldest",
  "/blackbox/last_drone_info",
];

const BLACKBOX_DEFAULT_DIRS: readonly string[] = [
  "/blackbox/info",
  "/blackbox/tags",
  "/blackbox/wlm_persistent",
  "/blackbox/system",
  "/blackbox/camera",
  "/blackbox/codec",
  "/blackbox/codec_debug_hub",
  "/blackbox/flyctrl",
  "/blackbox/upgrade",
  "/blackbox/wl",
];

const DATA_LISTING_DIRS: readonly string[] = [
  "/data",
  "/data/dji",
  device.paths.shell_tmp,
  "/data/tombstones",
  "/data/anr",
  "/data/misc/wifi",
  "/data/helmi",
  "/data/thirdparty",
  "/data/wtfos",
  "/data/opendji",
  "/data/analog_n3",
  "/data/natartos",
];

const BLACKBOX_LISTING_DIRS: readonly string[] = [
  "/blackbox",
  "/blackbox/info",
  "/blackbox/system",
  "/blackbox/system/crash_log",
  "/blackbox/system/tombstones",
  "/blackbox/system/dontpanic",
  "/blackbox/system/pstore",
  "/blackbox/system/coredump",
  "/blackbox/system/hms",
  "/blackbox/system/event_track",
  "/blackbox/system/info",
  "/blackbox/system/sys_perf",
  "/blackbox/camera/log",
];

export function formatDiagnosticsFilename(now: Date = new Date()): string {
  const p = (n: number) => String(n).padStart(2, "0");
  return (
    `tinkerglass-diagnostics-${now.getUTCFullYear()}${p(now.getUTCMonth() + 1)}${p(now.getUTCDate())}` +
    `-${p(now.getUTCHours())}${p(now.getUTCMinutes())}${p(now.getUTCSeconds())}.zip`
  );
}

/** A section's line on its own, also after a file without a last newline (/sys/fs/selinux/enforce). */
const mark = (name: string) => `printf '\\n@@${name}\\n'`;

function nonEmpty(s: string | undefined): string | null {
  const t = (s ?? "").trim();
  return t.length > 0 ? t : null;
}

function extractVersion(indexText: string | null, currentTarget: string | null): string | null {
  if (indexText) {
    for (const line of indexText.split(/\r?\n/)) {
      const m = /^version[ \t=]+(\S+)/.exec(line.trim());
      if (m) return m[1];
    }
  }
  if (currentTarget) {
    const base = currentTarget.split("/").filter(Boolean).at(-1) ?? "";
    const m = /^v(\d+\.\d+\.\d+(?:[-+.\w]*)?)/.exec(base);
    if (m) return m[1];
  }
  return null;
}

function formatListingScript(dirs: readonly string[], recursive = false): string {
  const flag = recursive ? "-laR" : "-la";
  const parts = ['R="${TG_ROOT:-}"'];
  for (const d of dirs) {
    const rel = d.replace(/^\/+/, "");
    parts.push(`printf '=== /%s ===\\n' ${shq(rel)}`);
    parts.push(`if [ -e "\${R}/${rel}" ]; then ls ${flag} "\${R}/${rel}" 2>&1; else echo "(absent)"; fi`);
  }
  return parts.join("\n");
}

function relPath(devicePath: string): string {
  return devicePath.replace(/^\/+/, "");
}

function stripPrefix(path: string, prefix: string): string {
  return path.startsWith(prefix) ? path.slice(prefix.length) : path.replace(/^\/+/, "");
}

function concatChunks(parts: Uint8Array[], total: number): Uint8Array {
  const out = new Uint8Array(total);
  let off = 0;
  for (const p of parts) {
    out.set(p, off);
    off += p.length;
  }
  return out;
}

function makeZipEntry(archivePath: string, sizeHint: number | null): ZipPassThrough | ZipDeflate {
  if (COMPRESSED_EXT_RE.test(archivePath)) {
    return new ZipPassThrough(archivePath);
  }
  return new ZipDeflate(archivePath, { level: sizeHint !== null && sizeHint > 4 * MIB ? 3 : 6 });
}

type ProbeOutcome =
  | { kind: "ok"; size: number | null }
  | { kind: "missing" }
  | { kind: "skipped"; reason: string }
  | { kind: "unreadable"; reason: string };

async function probeFile(dev: Device, devicePath: string, skipIfLargerThan?: number): Promise<ProbeOutcome> {
  const q = shq(relPath(devicePath));
  const probe = await dev.sh(
    `R="\${TG_ROOT:-}"; p="\${R}/"${q}; ` +
      'if [ ! -e "$p" ]; then echo MISSING; ' +
      'elif [ -d "$p" ]; then echo DIR; ' +
      'elif [ ! -r "$p" ]; then echo UNREADABLE; ' +
      'else stat -c \'%s\' "$p" 2>/dev/null || wc -c < "$p" 2>/dev/null || echo UNKNOWN; fi',
  );
  const status = probe.out.trim().split(/\r?\n/).at(-1)?.trim() ?? "";
  if (status === "MISSING" || status === "DIR" || status === "") {
    return { kind: "missing" };
  }
  if (status === "UNREADABLE") {
    return { kind: "unreadable", reason: "permission denied" };
  }
  const parsed = Number.parseInt(status, 10);
  const size = Number.isFinite(parsed) && parsed >= 0 ? parsed : null;
  if (skipIfLargerThan !== undefined && size !== null && size > skipIfLargerThan) {
    return { kind: "skipped", reason: `binary/large file skipped (${size} bytes)` };
  }
  return { kind: "ok", size };
}

/** Discover regular files via a shell snippet, rank newest-first with stat (or path), and normalize to anchorPrefix. */
async function discoverFiles(
  dev: Device,
  script: string,
  anchorPrefix: string,
  limit = Infinity,
  sortBy: "mtime" | "path" = "mtime",
): Promise<string[]> {
  const res = await dev.sh(`R="\${TG_ROOT:-}"\n${script}`);
  const candidates = res.out
    .split(/\r?\n/)
    .map((l) => l.trim())
    .filter(Boolean);
  if (candidates.length === 0) return [];

  if (sortBy === "path") {
    const seen = new Set<string>();
    const paths: string[] = [];
    for (const rawPath of candidates) {
      const idx = rawPath.indexOf(anchorPrefix);
      if (idx < 0) continue;
      const norm = rawPath.slice(idx);
      if (seen.has(norm)) continue;
      seen.add(norm);
      paths.push(norm);
    }
    return paths.sort().slice(0, limit);
  }

  const utf8 = new TextEncoder();
  const batches: string[][] = [];
  const statLines: string[] = [];
  let cur: string[] = [];
  let curBytes = 0;
  for (const p of candidates) {
    const line = `stat -c '%Y %n' ${shq(p)} 2>/dev/null || printf '0 %s\\n' ${shq(p)}`;
    const lineBytes = utf8.encode(line).length + 1;
    if (lineBytes > STAT_CMD_MAX_BYTES) {   // one path alone may pass the control link's limit: rank it last
      statLines.push(`0 ${p}`);
      continue;
    }
    if (cur.length > 0 && curBytes + lineBytes > STAT_CMD_MAX_BYTES) {
      batches.push(cur);
      cur = [];
      curBytes = 0;
    }
    cur.push(line);
    curBytes += lineBytes;
  }
  if (cur.length > 0) batches.push(cur);

  for (const batch of batches) {
    const statRes = await dev.sh(batch.join("\n"));
    statLines.push(...statRes.out.split(/\r?\n/));
  }
  const seen = new Set<string>();
  const ranked: { mtime: number; path: string }[] = [];
  for (const line of statLines) {
    const sp = line.indexOf(" ");
    if (sp <= 0) continue;
    const rawPath = line.slice(sp + 1).trim();
    const idx = rawPath.indexOf(anchorPrefix);
    if (idx < 0) continue;
    const norm = rawPath.slice(idx);
    if (seen.has(norm)) continue;
    seen.add(norm);
    ranked.push({ mtime: Number.parseInt(line.slice(0, sp), 10) || 0, path: norm });
  }
  return ranked
    .sort((a, b) => b.mtime - a.mtime || a.path.localeCompare(b.path))
    .slice(0, limit)
    .map((x) => x.path);
}

function resolveFlightDirName(rawLatest: string | null, flightListing: string): string | null {
  const trimmed = (rawLatest ?? "").trim();
  if (/^\d+$/.test(trimmed)) {
    return `flight${trimmed.padStart(4, "0")}`;
  }
  if (/^flight\d+$/i.test(trimmed)) {
    return trimmed;
  }
  const names = flightListing
    .split(/\r?\n/)
    .map((l) => l.trim().split("/").at(-1) ?? "")
    .filter((n) => /^flight\d+$/i.test(n))
    .sort();
  return names.at(-1) ?? null;
}

/** The flight folder before `latest`: goggles restarted after a crash log into a new one. */
function previousFlightDirName(latest: string | null, flightListing: string): string | null {
  const num = (name: string) => Number(/^flight(\d+)$/i.exec(name)?.[1] ?? NaN);
  if (!latest) return null;
  return flightListing
    .split(/\r?\n/)
    .map((l) => l.trim().split("/").at(-1) ?? "")
    .filter((n) => num(n) < num(latest))
    .sort((a, b) => num(a) - num(b))
    .at(-1) ?? null;
}

export async function collectDiagnostics(
  dev: Device,
  opts: {
    client: string;
    platform?: string;
    host?: string[];
    appStatus?: TgdStatus | null;
    fullBlackbox?: boolean;
    sink?: DiagnosticsSink;
    maxCompressedBytes?: number;
    onProgress?: (p: DiagnosticsProgress) => void;
  },
): Promise<DiagnosticsResult> {
  const now = new Date();
  const filename = formatDiagnosticsFilename(now);
  const fullBlackbox = !!opts.fullBlackbox;
  const maxCompressedBytes = opts.sink ? Infinity : (opts.maxCompressedBytes ?? DEFAULT_MAX_COMPRESSED_BYTES);
  const hardLimit = opts.sink ? ZIP32_MAX_BYTES : Math.min(ZIP32_MAX_BYTES, maxCompressedBytes);
  let budget = hardLimit - Math.min(ARCHIVE_RESERVE_BYTES, Math.floor(hardLimit / 4));
  const report = (p: DiagnosticsProgress) =>
    opts.onProgress?.({ ...p, archiveBytes: compressedBytes, collectedBytes: totalCollectedBytes });

  const addedPaths = new Set<string>();
  const collected: CollectedFile[] = [];
  const skipped: { path: string; reason: string }[] = [];
  const capturedText = new Map<string, string>();
  const dec = new TextDecoder();

  let totalCollectedBytes = 0;
  let compressedBytes = 0;
  const zipChunks: Uint8Array[] = [];
  let writeChain: Promise<void> = Promise.resolve();
  let zipError: unknown = null;

  const zip = new Zip((err, chunk) => {
    if (err) {
      zipError ??= err;
      return;
    }
    if (chunk.length === 0) return;
    if (compressedBytes + chunk.length > hardLimit) {
      zipError ??= new Error(
        opts.sink
          ? "diagnostics archive exceeds the 4 GiB ZIP32 limit"
          : `in-memory diagnostics archive exceeded ${maxCompressedBytes} byte compressed limit`,
      );
      return;
    }
    compressedBytes += chunk.length;
    if (opts.sink) {
      const copy = new Uint8Array(chunk);
      writeChain = writeChain.then(() => opts.sink!.write(copy));
    } else {
      zipChunks.push(new Uint8Array(chunk));
    }
  });

  const flush = async () => {
    await writeChain.catch((e: unknown) => { zipError ??= e; });
    if (zipError) throw zipError;
  };

  /** Starts an entry; its record in the ZIP's directory, written at the end, comes off the budget. */
  const addEntry = (entry: ReturnType<typeof makeZipEntry>) => {
    zip.add(entry);
    budget -= ZIP_DIR_RECORD_BYTES + strToU8(entry.filename).length;
  };

  const putText = async (archivePath: string, devicePath: string, text: string) => {
    if (addedPaths.has(archivePath)) return;
    const data = strToU8(text);
    const entry = makeZipEntry(archivePath, data.length);
    addEntry(entry);
    entry.push(data, true);
    await flush();
    addedPaths.add(archivePath);
    totalCollectedBytes += data.length;
    collected.push({ archivePath, devicePath, bytes: data.length, truncated: false, totalBytes: data.length });
  };

  const addFile = async (
    devicePath: string,
    archivePath: string,
    o?: { skipIfLargerThan?: number; captureText?: boolean },
  ): Promise<boolean> => {
    if (addedPaths.has(archivePath)) return false;
    if (compressedBytes >= budget || addedPaths.size >= ZIP32_MAX_ENTRIES) {
      skipped.push({ path: devicePath, reason: BUDGET_REACHED });
      return false;
    }
    const probe = await probeFile(dev, devicePath, o?.skipIfLargerThan);
    if (probe.kind === "missing") return false;
    if (probe.kind === "skipped" || probe.kind === "unreadable") {
      skipped.push({ path: devicePath, reason: probe.reason });
      return false;
    }
    if (
      COMPRESSED_EXT_RE.test(archivePath) &&
      probe.size !== null &&
      compressedBytes + probe.size > budget
    ) {
      skipped.push({ path: devicePath, reason: BUDGET_REACHED });
      return false;
    }

    const entry = makeZipEntry(archivePath, probe.size);
    let added = false;
    let fileBytes = 0;
    const captureParts: Uint8Array[] = [];
    let captureLen = 0;
    let captureOk = !!o?.captureText;

    const pushChunk = async (chunk: Uint8Array) => {
      if (chunk.length === 0) return;
      if (fileBytes + chunk.length > ZIP32_MAX_BYTES) throw new Error(BUDGET_REACHED);
      if (!added) {
        addEntry(entry);
        added = true;
      }
      entry.push(chunk, false);
      await flush();
      fileBytes += chunk.length;
      totalCollectedBytes += chunk.length;
      if (captureOk) {
        if (captureLen + chunk.length <= METADATA_CAPTURE_MAX) {
          captureParts.push(new Uint8Array(chunk));
          captureLen += chunk.length;
        } else {
          captureOk = false;
        }
      }
      if (compressedBytes >= budget) throw new Error(BUDGET_REACHED);
    };

    let truncated = false;
    try {
      if (dev.pullStream) {
        await dev.pullStream(devicePath, pushChunk);
      } else {
        const data = await dev.pull(devicePath);
        for (let off = 0; off < data.length; off += FALLBACK_CHUNK_BYTES) {
          await pushChunk(data.subarray(off, Math.min(data.length, off + FALLBACK_CHUNK_BYTES)));
        }
      }
      if (!added) {
        addEntry(entry);
        added = true;
      }
      entry.push(new Uint8Array(0), true);
      await flush();
    } catch (e) {
      if (zipError) throw e;
      const reason = e instanceof Error ? e.message : String(e);
      if (!added) {
        skipped.push({ path: devicePath, reason });
        return false;
      }
      // one file cut short (the budget, a read error) keeps what it has and costs no other file
      truncated = true;
      skipped.push({ path: devicePath, reason: `cut short: ${reason}` });
      entry.push(new Uint8Array(0), true);
      await flush();
    }

    addedPaths.add(archivePath);
    if (captureOk) {
      capturedText.set(archivePath, dec.decode(concatChunks(captureParts, captureLen)));
    }
    collected.push({
      archivePath,
      devicePath,
      bytes: fileBytes,
      truncated,
      totalBytes: probe.size ?? fileBytes,
    });
    return true;
  };

  // 1. System info (broad & unfiltered)
  report({ step: "system", detail: "Collecting system properties and runtime info" });
  const sysRes = await dev.sh([
    'R="${TG_ROOT:-}"',
    mark("PROD_DEVICE"),
    'getprop ro.product.device 2>/dev/null || true',
    mark("PROD_NAME"),
    'getprop ro.product.name 2>/dev/null || true',
    mark("BUILD_VER"),
    'getprop ro.dji.build.version 2>/dev/null || true',
    mark("INCREMENTAL"),
    'getprop ro.build.version.incremental 2>/dev/null || true',
    mark("FINGERPRINT"),
    'getprop ro.build.fingerprint 2>/dev/null || true',
    mark("SLOT"),
    'getprop ro.boot.slot_suffix 2>/dev/null || true',
    mark("BOOT_JSON"),
    'getprop ro.boot.json 2>/dev/null || true',
    mark("BOOT_INIT_RC"),
    'getprop ro.boot.init_rc 2>/dev/null || true',
    mark("UNAME"),
    'uname -a 2>/dev/null || true',
    mark("UPTIME"),
    'uptime 2>/dev/null || true',
    mark("GETENFORCE"),
    'getenforce 2>/dev/null || true',
    mark("SELINUX_BYTE"),
    'cat "${R}/sys/fs/selinux/enforce" 2>/dev/null || true',
    mark("GETPROP"),
    'getprop 2>/dev/null || true',
    mark("MOUNTS"),
    'cat "${R}/proc/mounts" 2>/dev/null || mount 2>/dev/null || true',
    mark("DF"),
    'df -h 2>/dev/null || df 2>/dev/null || true',
    mark("PS"),
    'ps -A 2>/dev/null || ps 2>/dev/null || true',
    mark("CMDLINE"),
    'cat "${R}/proc/cmdline" 2>/dev/null || true',
    mark("MEMINFO"),
    'cat "${R}/proc/meminfo" 2>/dev/null || true',
    mark("PROC_VERSION"),
    'cat "${R}/proc/version" 2>/dev/null || true',
    mark("LOADAVG"),
    'cat "${R}/proc/loadavg" 2>/dev/null || true',
    mark("PARTITIONS"),
    'cat "${R}/proc/partitions" 2>/dev/null || true',
    mark("MODULES"),
    'cat "${R}/proc/modules" 2>/dev/null || true',
    mark("BOOTMODE"),
    `cat "\${R}/${relPath(device.paths.bootmode)}" 2>/dev/null || true`,
    mark("DISPLAY"),
    'for f in /proc/display/status /proc/display/plane /proc/display/regcfg; do ' +
      'if [ -r "${R}$f" ]; then printf "=== %s ===\\n" "${f}"; cat "${R}$f" 2>/dev/null; echo; fi; done',
    mark("DMESG"),
    `dmesg 2>/dev/null | tail -c ${DMESG_MAX} || true`,
    mark("LOGCAT"),
    `logcat -d 2>/dev/null | tail -c ${LOGCAT_MAX} || true`,
  ].join("\n"));

  const sys = splitSections(sysRes.out);
  const prodDevice = nonEmpty(sys.PROD_DEVICE);
  const prodName = nonEmpty(sys.PROD_NAME);
  const buildVersion = nonEmpty(sys.BUILD_VER);
  const incremental = nonEmpty(sys.INCREMENTAL);
  const detectedPlatform = detectPlatform(prodDevice) ?? detectPlatform(prodName);
  const fwVer = detectedPlatform
    ? (firmwareFromBuild(buildVersion ?? "", detectedPlatform) ??
      firmwareFromIncremental(incremental ?? "", detectedPlatform))
    : null;
  const fw = detectedPlatform ? firmwareInfo(fwVer, detectedPlatform) : null;

  const enforceByte = (sys.SELINUX_BYTE ?? "").trim();
  const getenforce = (sys.GETENFORCE ?? "").trim();
  const selinux =
    enforceByte === "0" || /^permissive$/i.test(getenforce)
      ? "Permissive"
      : enforceByte === "1" || /^enforcing$/i.test(getenforce)
        ? "Enforcing"
        : getenforce || "unknown";

  const deviceInfo: DiagnosticsDeviceInfo = {
    platform: detectedPlatform,
    firmware: fw?.version ?? null,
    firmwareStatus: fw?.status ?? null,
    buildVersion,
    incremental,
    fingerprint: nonEmpty(sys.FINGERPRINT),
    slotSuffix: nonEmpty(sys.SLOT),
    bootJson: nonEmpty(sys.BOOT_JSON),
    bootInitRc: nonEmpty(sys.BOOT_INIT_RC),
    selinux,
    uname: nonEmpty(sys.UNAME),
    uptime: nonEmpty(sys.UPTIME),
  };

  if (nonEmpty(sys.GETPROP)) await putText("system/props.txt", "getprop", (sys.GETPROP ?? "").trim() + "\n");
  else skipped.push({ path: "getprop", reason: "no readable properties" });

  const psText = sys.PS ?? "";
  for (const [key, archivePath, devicePath] of [
    ["MOUNTS", "system/mounts.txt", "/proc/mounts"],
    ["DF", "system/df.txt", "df"],
    ["PS", "system/ps.txt", "ps"],
    ["CMDLINE", "system/cmdline.txt", "/proc/cmdline"],
    ["MEMINFO", "system/meminfo.txt", "/proc/meminfo"],
    ["PROC_VERSION", "system/version.txt", "/proc/version"],
    ["LOADAVG", "system/loadavg.txt", "/proc/loadavg"],
    ["PARTITIONS", "system/partitions.txt", "/proc/partitions"],
    ["MODULES", "system/modules.txt", "/proc/modules"],
    ["BOOTMODE", "system/bootmode.txt", device.paths.bootmode],
    ["DISPLAY", "system/display.txt", "/proc/display"],
  ] as const) {
    if (nonEmpty(sys[key])) await putText(archivePath, devicePath, (sys[key] ?? "").trim() + "\n");
  }
  if (nonEmpty(sys.DMESG)) await putText("system/dmesg.txt", "dmesg", sys.DMESG ?? "");
  else skipped.push({ path: "dmesg", reason: "empty or permission denied" });
  if (nonEmpty(sys.LOGCAT)) await putText("system/logcat.txt", "logcat", sys.LOGCAT ?? "");
  else skipped.push({ path: "logcat", reason: "empty or permission denied" });

  // 2. Check tinkerglass & other mods early
  report({ step: "mods", detail: "Checking tinkerglass and other mods" });
  const otherMods = await detectOtherMods(dev);

  const tgRes = await dev.sh([
    'R="${TG_ROOT:-}"',
    mark("VENDOR_TG"),
    `[ -e "\${R}/${relPath(device.paths.vendor_root)}" ] && printf '/%s\\n' '${relPath(device.paths.vendor_root)}'`,
    `[ -e "\${R}/${relPath(device.paths.current)}" ] && printf '/%s\\n' '${relPath(device.paths.current)}'`,
    `[ -e "\${R}/${relPath(device.paths.boot_rc)}" ] && printf '/%s\\n' '${relPath(device.paths.boot_rc)}'`,
    'for f in "${R}"/vendor/tg_*; do [ -e "$f" ] && echo "${f#$R}"; done 2>/dev/null || true',
    mark("DATA_TG"),
    `[ -e "\${R}/${relPath(device.paths.data_root)}" ] && printf '/%s\\n' '${relPath(device.paths.data_root)}'`,
    `[ -e "\${R}/${relPath(device.paths.data_root)}/current/flat.index" ] && printf '/%s\\n' '${relPath(device.paths.data_root)}/current/flat.index'`,
    `[ -e "\${R}/${relPath(device.paths.legacy_data_root)}" ] && printf '/%s\\n' '${relPath(device.paths.legacy_data_root)}'`,
    mark("CURRENT_LINK"),
    `readlink "\${R}/${relPath(device.paths.current)}" 2>/dev/null || true`,
    mark("CACHE_STATUS"),
    `p="\${R}/${relPath(device.paths.cache_dir)}/${device.files.cache_block}"; ` +
      'if [ ! -e "$p" ]; then echo NONE; elif [ ! -r "$p" ]; then echo UNREADABLE; else cat "$p" 2>/dev/null; echo; fi',
    mark("STATE_FLAGS"),
    `[ -e "\${R}/${relPath(device.paths.state)}/armed" ] && echo ARMED || true`,
    `[ -e "\${R}/${relPath(device.paths.state)}/disabled" ] && echo DISABLED || true`,
    mark("STATE_ATTEMPTS"),
    `cat "\${R}/${relPath(device.paths.state)}/attempts" 2>/dev/null || true; echo`,
    mark("STATE_LAST_BOOT"),
    `cat "\${R}/${relPath(device.paths.state)}/last_boot" 2>/dev/null || true; echo`,
    mark("STATE_LAST_CRASH"),
    `cat "\${R}/${relPath(device.paths.state)}/last_crash" 2>/dev/null || true; echo`,
  ].join("\n"));

  const tgSec = splitSections(tgRes.out);
  const vendorPaths = (tgSec.VENDOR_TG ?? "").split(/\r?\n/).map((l) => l.trim()).filter(Boolean);
  const dataPaths = (tgSec.DATA_TG ?? "").split(/\r?\n/).map((l) => l.trim()).filter(Boolean);
  const currentTarget = nonEmpty(tgSec.CURRENT_LINK);
  const cacheStatusRaw = (tgSec.CACHE_STATUS ?? "").trim();
  const stateFlags = new Set((tgSec.STATE_FLAGS ?? "").split(/\r?\n/).map((l) => l.trim()).filter(Boolean));

  let bootTrigger: TinkerglassCheck["bootTrigger"] = "none";
  if (cacheStatusRaw === "UNREADABLE") bootTrigger = "unreadable";
  else if (!cacheStatusRaw || cacheStatusRaw === "NONE") bootTrigger = "none";
  else if (cacheStatusRaw.includes(device.paths.boot_rc) || cacheStatusRaw.includes("/vendor/tg_boot.rc")) {
    bootTrigger = "tinkerglass";
  } else {
    bootTrigger = "foreign";
  }

  const hasVersioned = vendorPaths.some((p) => p === device.paths.vendor_root || p === device.paths.current);
  const hasFlat = vendorPaths.some((p) => p.startsWith("/vendor/tg_")) || dataPaths.includes(`${device.paths.data_root}/current/flat.index`);
  const hasLegacy = dataPaths.includes(device.paths.legacy_data_root);
  const layout: TinkerglassCheck["layout"] = hasVersioned
    ? "versioned"
    : hasFlat
      ? "flat"
      : hasLegacy
        ? "legacy"
        : "none";

  // 3. Broad recursive directory listings
  report({ step: "listings", detail: "Reading directory listings" });
  const vendorLs = await dev.sh(
    'R="${TG_ROOT:-}"; if [ -e "${R}/vendor" ]; then find "${R}/vendor" -maxdepth 4 -ls 2>&1 || ls -laR "${R}/vendor" 2>&1; else echo "(absent)"; fi',
  );
  await putText("listings/vendor.txt", "/vendor", vendorLs.out);

  const dataTgLs = await dev.sh(formatListingScript([device.paths.data_root, device.paths.legacy_data_root], true));
  await putText("listings/data-tinkerglass.txt", `${device.paths.data_root},${device.paths.legacy_data_root}`, dataTgLs.out);

  const dataLs = await dev.sh(formatListingScript(DATA_LISTING_DIRS));
  await putText("listings/data.txt", DATA_LISTING_DIRS.join(","), dataLs.out);

  const flightProbe = await dev.sh(
    'R="${TG_ROOT:-}"\n' +
      'cat "${R}/blackbox/flight_latest" 2>/dev/null || true\n' +
      'echo "@@FLIGHT_DIRS"\n' +
      'for d in "${R}"/blackbox/flight[0-9]*; do [ -d "$d" ] && echo "${d}"; done 2>/dev/null || true',
  );
  const [flightLatestRaw = "", flightDirsRaw = ""] = flightProbe.out.split("@@FLIGHT_DIRS");
  const latestFlightName = resolveFlightDirName(flightLatestRaw, flightDirsRaw);
  const flights = [
    { name: latestFlightName, arch: "flight-latest" },
    { name: previousFlightDirName(latestFlightName, flightDirsRaw), arch: "flight-previous" },
  ].filter((f): f is { name: string; arch: string } => f.name !== null);
  const bbDirs = [...BLACKBOX_LISTING_DIRS, ...flights.map((f) => `/blackbox/${f.name}`)];
  const bbLs = await dev.sh(formatListingScript(bbDirs));
  await putText("listings/blackbox.txt", bbDirs.join(","), bbLs.out);

  const cacheLs = await dev.sh(formatListingScript(["/cache"], true));
  await putText("listings/cache.txt", "/cache", cacheLs.out);

  // The installed files' checksums, what DJI's app has loaded, and the USB gadget
  const probes = splitSections((await dev.sh([
    'R="${TG_ROOT:-}"',
    mark("SHA256"),
    `find "\${R}/${relPath(device.paths.vendor_root)}" "\${R}"/vendor/tg_* "\${R}/${relPath(device.paths.data_root)}/current/" -type f -exec sha256sum {} + 2>/dev/null || true`,
    mark("MAPS"),
    'for p in $(pidof dji_glasses); do echo "=== pid $p ==="; cat "${R}/proc/$p/maps" 2>&1; done',
    mark("USB"),
    'for f in "${R}"/config/usb_gadget/*/UDC "${R}"/config/usb_gadget/*/idVendor "${R}"/config/usb_gadget/*/idProduct ' +
      '"${R}"/sys/class/udc/*/state "${R}"/sys/class/udc/*/current_speed; do [ -e "$f" ] && echo "${f#$R}: $(cat "$f" 2>&1)"; done',
    'find "${R}"/config/usb_gadget -maxdepth 5 -type l -exec ls -l {} + 2>/dev/null || true',
  ].join("\n"))).out);
  for (const [key, archivePath, devicePath] of [
    ["SHA256", "tinkerglass/sha256.txt", "installed tinkerglass files"],
    ["MAPS", "system/dji_glasses-maps.txt", "/proc/<dji_glasses>/maps"],
    ["USB", "system/usb.txt", "/config/usb_gadget"],
  ] as const) {
    if (nonEmpty(probes[key])) await putText(archivePath, devicePath, (probes[key] ?? "").trim() + "\n");
  }

  // 4. System config, /cache/upgrade_test and past updates' logs
  for (const t of SYSTEM_PULL_TARGETS) {
    await addFile(t.devicePath, t.archivePath);
  }
  const cacheFiles = await discoverFiles(
    dev,
    `if [ -d "\${R}/${relPath(device.paths.cache_dir)}" ]; then find "\${R}/${relPath(device.paths.cache_dir)}" -maxdepth 3 -type f 2>/dev/null; fi`,
    `${device.paths.cache_dir}/`,
    40,
  );
  for (const p of cacheFiles) {
    await addFile(p, `system/cache-upgrade-test/${stripPrefix(p, `${device.paths.cache_dir}/`)}`);
  }

  for (const name of ["upgrade_info", "upgrade_info_temp"]) await addFile(`/cache/${name}`, `system/cache-${name}`);
  const updateLogs = await discoverFiles(
    dev,
    'if [ -d "${R}/cache/recovery" ]; then find "${R}/cache/recovery" -maxdepth 1 -type f 2>/dev/null; fi',
    "/cache/recovery/",
    40,
  );
  for (const p of updateLogs) await addFile(p, `system/cache-recovery/${stripPrefix(p, "/cache/recovery/")}`);

  // 5. All tinkerglass files (logs, state, config, run, metadata, legacy)
  report({ step: "tinkerglass", detail: "Collecting tinkerglass logs, state, and configs" });
  for (const group of [
    { dir: device.paths.log, prefix: `${device.paths.log}/`, arch: "tinkerglass/log", captureText: false },
    { dir: device.paths.state, prefix: `${device.paths.state}/`, arch: "tinkerglass/state", captureText: true },
    { dir: device.paths.config, prefix: `${device.paths.config}/`, arch: "tinkerglass/config", captureText: false },
  ] as const) {
    const found = await discoverFiles(
      dev,
      `if [ -d "\${R}/${relPath(group.dir)}" ]; then find "\${R}/${relPath(group.dir)}" -type f 2>/dev/null; fi`,
      group.prefix,
    );
    for (const p of found) {
      await addFile(p, `${group.arch}/${stripPrefix(p, group.prefix)}`, { captureText: group.captureText });
    }
  }

  const runFiles = await discoverFiles(
    dev,
    `if [ -d "\${R}/${relPath(device.paths.run)}" ]; then find "\${R}/${relPath(device.paths.run)}" -type f 2>/dev/null; fi`,
    `${device.paths.run}/`,
  );
  for (const p of runFiles) {
    await addFile(p, `tinkerglass/run/${stripPrefix(p, `${device.paths.run}/`)}`, {
      skipIfLargerThan: RUN_BINARY_EXT_RE.test(p) ? 1 * MIB : undefined,
    });
  }

  const legacyFiles = await discoverFiles(
    dev,
    `for d in log state config; do if [ -d "\${R}/${relPath(device.paths.legacy_data_root)}/$d" ]; then find "\${R}/${relPath(device.paths.legacy_data_root)}/$d" -type f 2>/dev/null; fi; done`,
    `${device.paths.legacy_data_root}/`,
  );
  for (const p of legacyFiles) {
    await addFile(p, `tinkerglass/legacy/${stripPrefix(p, `${device.paths.legacy_data_root}/`)}`);
  }

  await addFile(`${device.paths.current}/${device.files.index}`, "tinkerglass/index", { captureText: true });
  await addFile(`${device.paths.data_root}/current/flat.index`, "tinkerglass/index", { captureText: true });

  for (const devBase of [device.paths.current, `${device.paths.data_root}/current`]) {
    for (const meta of ["menu", "settings"]) {
      await addFile(`${devBase}/${meta}`, `tinkerglass/current/${meta}`);
    }
    const manifests = await discoverFiles(
      dev,
      `if [ -d "\${R}/${relPath(devBase)}/manifests" ]; then find "\${R}/${relPath(devBase)}/manifests" -maxdepth 1 -type f -name '*.json' 2>/dev/null; fi`,
      `${devBase}/manifests/`,
    );
    for (const p of manifests) {
      await addFile(p, `tinkerglass/current/manifests/${stripPrefix(p, `${devBase}/manifests/`)}`);
    }
  }

  await addFile(device.paths.boot_rc, "tinkerglass/boot.rc");
  if (!addedPaths.has("tinkerglass/boot.rc")) {
    await addFile("/vendor/tg_boot.rc", "tinkerglass/boot.rc");
  }

  const stateText = (name: string) => {
    const t = capturedText.get(`tinkerglass/state/${name}`);
    return t !== undefined ? t.trim() : null;
  };
  const runningProcesses = psText
    .split(/\r?\n/)
    .map((l) => l.trim())
    .filter((l) => TG_PROC_RE.test(l));

  const tinkerglass: TinkerglassCheck = {
    installed: layout !== "none",
    layout,
    vendorPaths,
    dataPaths,
    currentTarget,
    version: extractVersion(capturedText.get("tinkerglass/index") ?? null, currentTarget),
    armed: stateFlags.has("ARMED") || addedPaths.has("tinkerglass/state/armed"),
    disabled: stateFlags.has("DISABLED") || addedPaths.has("tinkerglass/state/disabled"),
    attempts: nonEmpty(tgSec.STATE_ATTEMPTS) ?? stateText("attempts"),
    lastBoot: nonEmpty(tgSec.STATE_LAST_BOOT) ?? stateText("last_boot"),
    lastCrash: nonEmpty(tgSec.STATE_LAST_CRASH) ?? stateText("last_crash"),
    bootTrigger,
    runningProcesses,
  };

  // 6. Other-mod & Android crash artifacts
  report({ step: "other-mods", detail: "Collecting other-mod and Android crash artifacts" });
  const initFiles = await discoverFiles(
    dev,
    'if [ -d "${R}/vendor/etc/init" ]; then find "${R}/vendor/etc/init" -maxdepth 2 -type f 2>/dev/null; fi',
    "/vendor/etc/init/",
  );
  for (const p of initFiles) {
    await addFile(p, `other-mods/vendor-etc-init/${stripPrefix(p, "/vendor/etc/init/")}`);
  }

  for (const [dir, archDir] of [
    ["/vendor/lib64", "other-mods/vendor-lib64"],
    ["/vendor/lib", "other-mods/vendor-lib"],
  ] as const) {
    const jsonFiles = await discoverFiles(
      dev,
      `if [ -d "\${R}/${relPath(dir)}" ]; then find "\${R}/${relPath(dir)}" -maxdepth 1 -type f -name '*.json' 2>/dev/null; fi`,
      `${dir}/`,
    );
    for (const p of jsonFiles) {
      await addFile(p, `${archDir}/${stripPrefix(p, `${dir}/`)}`);
    }
  }

  for (const name of [".natartos_bootcount", ".natartos_status", ".natartos_disabled"]) {
    await addFile(`/data/${name}`, `other-mods/data/${name}`);
  }

  const helmiFiles = await discoverFiles(
    dev,
    'for d in state log; do if [ -d "${R}/data/helmi/$d" ]; then find "${R}/data/helmi/$d" -type f 2>/dev/null; fi; done',
    "/data/helmi/",
  );
  for (const p of helmiFiles) {
    await addFile(p, `other-mods/helmi/${stripPrefix(p, "/data/helmi/")}`);
  }

  const androidTombstones = await discoverFiles(
    dev,
    'if [ -d "${R}/data/tombstones" ]; then find "${R}/data/tombstones" -maxdepth 2 -type f 2>/dev/null; fi',
    "/data/tombstones/",
  );
  for (const p of androidTombstones) {
    await addFile(p, `android/tombstones/${stripPrefix(p, "/data/tombstones/")}`);
  }

  const androidAnr = await discoverFiles(
    dev,
    'if [ -d "${R}/data/anr" ]; then find "${R}/data/anr" -maxdepth 2 -type f 2>/dev/null; fi',
    "/data/anr/",
  );
  for (const p of androidAnr) {
    await addFile(p, `android/anr/${stripPrefix(p, "/data/anr/")}`);
  }

  // 7. /blackbox collection
  if (fullBlackbox) {
    report({ step: "blackbox", detail: "Listing entire /blackbox partition" });
    const allBb = await discoverFiles(
      dev,
      'if [ -d "${R}/blackbox" ]; then find "${R}/blackbox" -type f 2>/dev/null; fi',
      "/blackbox/",
      Infinity,
      "path",
    );
    const ordered = [...allBb.filter((p) => !BULK_DUMP_RE.test(p)), ...allBb.filter((p) => BULK_DUMP_RE.test(p))];
    for (let i = 0; i < ordered.length; i++) {
      const p = ordered[i];
      report({ step: "blackbox", detail: p, done: i, total: ordered.length });
      await addFile(p, `blackbox/${stripPrefix(p, "/blackbox/")}`);
    }
  } else {
    const dirList = BLACKBOX_DEFAULT_DIRS.map((d) => `"\${R}/${relPath(d)}"`).join(" ");
    const defaultBb = await discoverFiles(
      dev,
      `for d in ${dirList}; do if [ -d "$d" ]; then find "$d" -type f 2>/dev/null; fi; done`,
      "/blackbox/",
      Infinity,
      "path",
    );
    const flightDiag: { path: string; archivePath: string }[] = [];
    for (const f of flights) {
      const fDir = `\${R}/blackbox/${f.name}`;
      const anchor = `/blackbox/${f.name}/`;
      const found = await discoverFiles(
        dev,
        `for sub in dji_dsp interconnect diag gls_gfsk; do if [ -d "${fDir}/$sub" ]; then find "${fDir}/$sub" -type f 2>/dev/null; fi; done\n` +
          `for f in "${fDir}"/sdrs/SDRUART-*.log; do [ -f "$f" ] && echo "$f"; done 2>/dev/null || true`,
        anchor,
        Infinity,
        "path",
      );
      flightDiag.push(...found.map((path) => ({ path, archivePath: `blackbox/${f.arch}/${stripPrefix(path, anchor)}` })));
    }

    const total = BLACKBOX_DEFAULT_FILES.length + defaultBb.length + flightDiag.length;
    let done = 0;
    for (const p of BLACKBOX_DEFAULT_FILES) {
      report({ step: "blackbox", detail: p, done: done++, total });
      await addFile(p, `blackbox/${stripPrefix(p, "/blackbox/")}`);
    }
    const addDefault = async (p: string) => {
      report({ step: "blackbox", detail: p, done: done++, total });
      await addFile(p, `blackbox/${stripPrefix(p, "/blackbox/")}`);
    };
    for (const p of defaultBb) if (!BULK_DUMP_RE.test(p)) await addDefault(p);
    for (const f of flightDiag) {
      report({ step: "blackbox", detail: f.path, done: done++, total });
      await addFile(f.path, f.archivePath);
    }
    for (const p of defaultBb) if (BULK_DUMP_RE.test(p)) await addDefault(p);
  }

  // 8. Finalize summary.json and close streaming ZIP
  report({ step: "zip", detail: "Finalizing diagnostics archive" });
  const summary: DiagnosticsSummary = {
    diagnostics: 1,
    created: now.toISOString(),
    client: opts.client,
    platform: opts.platform,
    fullBlackbox,
    device: deviceInfo,
    tinkerglass,
    otherMods,
    collected,
    skipped,
    host: opts.host,
    ...(opts.appStatus !== undefined ? { appStatus: opts.appStatus } : {}),
  };
  await putText("summary.json", "summary.json", JSON.stringify(summary, null, 2) + "\n");

  zip.end();
  await flush();
  await opts.sink?.close?.();

  const zipBytes = opts.sink ? null : concatChunks(zipChunks, compressedBytes);
  return { summary, zip: zipBytes, archiveBytes: compressedBytes, filename };
}
