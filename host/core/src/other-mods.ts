// Read-only detection of other modding frameworks and leftover shims on the goggles.
// Shared by install refusal (versioned and flat backends), `tg doctor`, and diagnostics.
// Works over any Device (plain ADB or LinkDevice) under enforcing or permissive SELinux.
import { device } from "./contract.ts";
import type { Device } from "./device.ts";

export type ModFindingSeverity = "blocking" | "warning";
export type ModFindingKind = "dir" | "file" | "shim" | "prop" | "trigger" | "process";

export interface ModFinding {
  mod: string;
  severity: ModFindingSeverity;
  kind: ModFindingKind;
  path: string;
  detail: string;
}

export interface OtherModsReport {
  findings: ModFinding[];
  blocking: ModFinding[];
  warnings: ModFinding[];
  unreadable: string[];
}

export interface OtherModsProbeInput {
  vendorRoot: string[];
  vendorLib64: string[];
  vendorLib: string[];
  vendorEtcInit: string[];
  vendorDefaultProp: string;
  propBootJson: string;
  propInitRc: string;
  knownPaths: string[];
  gpsStatus: string[];
  gpsBytes?: Uint8Array | null;
  gpsUnreadable?: boolean;
  cacheCmd: string;
  cacheCmdUnreadable?: boolean;
  procs: string[];
}

export class OtherModInstalledError extends Error {
  readonly findings: ModFinding[];
  constructor(findings: ModFinding[]) {
    super(formatOtherModsError(findings));
    this.name = "OtherModInstalledError";
    this.findings = findings;
  }
}

export function formatOtherModsError(findings: ModFinding[]): string {
  const lines = findings.map((f) => `- [${f.mod}] ${f.path} (${f.kind}): ${f.detail}`);
  return (
    "Refusing to install: another mod or leftover shim was detected on the goggles. " +
    "Remove it completely using the uninstaller of the tool you originally used before installing tinkerglass:\n" +
    lines.join("\n")
  );
}

const CACHE_CMD_PATH = `${device.paths.cache_dir}/${device.files.cache_block}`;
const GPS_SHIM_PATH = "/vendor/lib64/gps.default.so";
const GPS_SHIM_MAX_BYTES = 256 * 1024;
const GPS_SHIM_MARKERS =
  /LD_PRELOAD|natartos|inject\.sh|helmid|\/data\/helmi|thirdparty|pluginloader|wtfos|opendji|\/dev\/mem/i;
const FOREIGN_TRIGGER_RE =
  /ctl\.loadrc|LD_PRELOAD|helmi|natartos|thirdparty|wtfos|opendji|\/data\//i;

interface KnownPathRule {
  path: string;
  mod: string;
  severity: ModFindingSeverity;
  kind: ModFindingKind;
  detail: string;
}

const KNOWN_PATH_RULES: readonly KnownPathRule[] = [
  { path: "/vendor/natartos", mod: "natartos", severity: "blocking", kind: "dir", detail: "natartos directory on /vendor" },
  // its uninstallers leave this one behind; without natartos nothing reads it
  { path: "/vendor/custom/extern_bitmap", mod: "natartos", severity: "warning", kind: "dir", detail: "pictures left by natartos (unused without it)" },
  { path: "/vendor/etc/init/persist_adb.rc", mod: "natartos", severity: "blocking", kind: "file", detail: "natartos persistent ADB init script" },
  { path: "/data/natartos", mod: "natartos", severity: "blocking", kind: "dir", detail: "natartos directory on /data" },
  { path: "/data/.natartos_bootcount", mod: "natartos", severity: "blocking", kind: "file", detail: "natartos boot counter file" },
  { path: "/data/.natartos_status", mod: "natartos", severity: "blocking", kind: "file", detail: "natartos status file" },
  { path: "/data/.natartos_disabled", mod: "natartos", severity: "blocking", kind: "file", detail: "natartos disabled flag file" },

  { path: "/data/helmi/helmi-boot.sh", mod: "helmi-mod", severity: "blocking", kind: "file", detail: "helmi-mod boot script" },
  { path: "/data/helmi/current", mod: "helmi-mod", severity: "blocking", kind: "dir", detail: "installed helmi-mod release" },
  { path: "/data/helmi/releases", mod: "helmi-mod", severity: "blocking", kind: "dir", detail: "installed helmi-mod releases" },
  // its uninstaller keeps this directory with settings and assets unless told to purge
  { path: "/data/helmi", mod: "helmi-mod", severity: "warning", kind: "dir", detail: "helmi-mod directory on /data (settings stay after its uninstall)" },
  { path: "/vendor/helmi", mod: "helmi-mod", severity: "blocking", kind: "dir", detail: "helmi-mod directory on /vendor" },

  { path: "/vendor/thirdparty", mod: "wtfosG3 / ThirdParty", severity: "blocking", kind: "dir", detail: "ThirdParty directory on /vendor" },
  { path: "/vendor/wtfos", mod: "wtfosG3 / ThirdParty", severity: "blocking", kind: "dir", detail: "wtfos directory on /vendor" },
  { path: "/data/thirdparty", mod: "wtfosG3 / ThirdParty", severity: "blocking", kind: "dir", detail: "ThirdParty directory on /data" },
  { path: "/data/wtfos", mod: "wtfosG3 / ThirdParty", severity: "blocking", kind: "dir", detail: "wtfos directory on /data" },

  { path: "/data/opendji", mod: "OpenDJI", severity: "blocking", kind: "dir", detail: "OpenDJI directory on /data" },
  { path: "/data/analog_n3", mod: "analog-n3", severity: "blocking", kind: "dir", detail: "analog-n3 directory on /data" },
  { path: "/data/dji/perma_root.sh", mod: "OpenDJI / root script", severity: "blocking", kind: "shim", detail: "persistent root hook script" },
  { path: "/data/dji/n3_root.sh", mod: "OpenDJI / root script", severity: "blocking", kind: "shim", detail: "N3 root hook script" },

  { path: "/data/dji/boot-adb.sh", mod: "OpenDJI / N3 ROOT", severity: "warning", kind: "file", detail: "existing boot-adb.sh script (not touched by tinkerglass)" },
  { path: "/data/local/tmp/eyepiece", mod: "natartos", severity: "warning", kind: "file", detail: "leftover natartos-era bridge binary in /data/local/tmp" },
  { path: "/data/local/tmp/open_log.txt", mod: "natartos", severity: "warning", kind: "file", detail: "leftover natartos log file in /data/local/tmp" },
];

const KNOWN_PATHS_SH = KNOWN_PATH_RULES.map((r) => `[ -e "\${R}/${r.path.slice(1)}" ] && printf '/%s\\n' '${r.path.slice(1)}'`).join("\n");

// "${R}/<rel>" works on real goggles (TG_ROOT empty), under core.link -DTG_HOST, and under FakeGoggles.map().
export const OTHER_MODS_PROBE_SH = [
  'R="${TG_ROOT:-}"',
  'echo "@@VENDOR_ROOT"',
  'ls -1A "${R}/vendor" 2>/dev/null || true',
  'echo "@@VENDOR_LIB64"',
  'ls -1A "${R}/vendor/lib64" 2>/dev/null || true',
  'echo "@@VENDOR_LIB"',
  'ls -1A "${R}/vendor/lib" 2>/dev/null || true',
  'echo "@@VENDOR_ETC_INIT"',
  'ls -1A "${R}/vendor/etc/init" 2>/dev/null || true',
  'echo "@@VENDOR_DEFAULT_PROP"',
  'cat "${R}/vendor/default.prop" 2>/dev/null || true; echo',
  'echo "@@PROP_BOOT_JSON"',
  'getprop ro.boot.json 2>/dev/null || true; echo',
  'echo "@@PROP_INIT_RC"',
  'getprop ro.boot.init_rc 2>/dev/null || true; echo',
  'echo "@@KNOWN_PATHS"',
  KNOWN_PATHS_SH,
  'echo "@@GPS_STATUS"',
  `[ -L "\${R}/${GPS_SHIM_PATH.slice(1)}" ] && echo SYMLINK; [ -f "\${R}/${GPS_SHIM_PATH.slice(1)}" ] && echo FILE`,
  'echo "@@CACHE_CMD"',
  `if [ -r "\${R}/${CACHE_CMD_PATH.slice(1)}" ]; then cat "\${R}/${CACHE_CMD_PATH.slice(1)}" 2>/dev/null; echo; elif [ -e "\${R}/${CACHE_CMD_PATH.slice(1)}" ]; then echo __UNREADABLE__; fi`,
  'echo "@@PROCS"',
  'ps -A 2>/dev/null || ps 2>/dev/null || true',
  'echo "@@END"',
].join("\n");

const REQUIRED_SECTIONS = ["VENDOR_ROOT", "KNOWN_PATHS", "GPS_STATUS", "CACHE_CMD", "PROCS", "END"] as const;

function cleanLines(text: string): string[] {
  return text
    .split(/\r?\n/)
    .map((l) => l.trim())
    .filter((l) => l && !/permission denied|no such file or directory/i.test(l));
}

/** The probe scripts' output, by its `@@NAME` lines. */
export function splitSections(raw: string): Record<string, string> {
  const out: Record<string, string> = {};
  let cur: string | null = null;
  let buf: string[] = [];
  for (const line of raw.split(/\r?\n/)) {
    if (line.startsWith("@@")) {
      if (cur !== null) out[cur] = buf.join("\n");
      cur = line.slice(2).trim();
      buf = [];
    } else if (cur !== null) {
      buf.push(line);
    }
  }
  if (cur !== null) out[cur] = buf.join("\n");
  return out;
}

function scanAsciiMarkers(bytes: Uint8Array): string | null {
  let run = "";
  for (let i = 0; i < bytes.length; i++) {
    const b = bytes[i];
    if (b >= 0x20 && b <= 0x7e) {
      run += String.fromCharCode(b);
    } else if (run.length >= 4) {
      const m = GPS_SHIM_MARKERS.exec(run);
      if (m) return m[0];
      run = "";
    } else {
      run = "";
    }
  }
  if (run.length >= 4) {
    const m = GPS_SHIM_MARKERS.exec(run);
    if (m) return m[0];
  }
  return null;
}

function parseProps(text: string): Map<string, string> {
  const props = new Map<string, string>();
  for (const line of text.split(/\r?\n/)) {
    const trimmed = line.trim();
    if (!trimmed || trimmed.startsWith("#")) continue;
    const eq = trimmed.indexOf("=");
    if (eq <= 0) continue;
    const key = trimmed.slice(0, eq).trim();
    const val = trimmed.slice(eq + 1).trim();
    if (key) props.set(key, val);
  }
  return props;
}

export function analyzeOtherModsProbe(input: OtherModsProbeInput): OtherModsReport {
  const findings: ModFinding[] = [];
  const seen = new Set<string>();
  const unreadable: string[] = [];
  const add = (f: ModFinding) => {
    const key = `${f.mod}\0${f.path}\0${f.kind}`;
    if (seen.has(key)) return;
    seen.add(key);
    findings.push(f);
  };

  // 1. Known paths (dirs, files, leftover state).
  const present = new Set(input.knownPaths);
  for (const rule of KNOWN_PATH_RULES) {
    if (present.has(rule.path)) {
      add({ mod: rule.mod, severity: rule.severity, kind: rule.kind, path: rule.path, detail: rule.detail });
    }
  }

  // 2. /vendor top-level entries.
  for (const name of input.vendorRoot) {
    if (name === "." || name === "..") continue;
    if (name.startsWith("helmi")) {
      add({ mod: "helmi-mod", severity: "blocking", kind: "dir", path: `/vendor/${name}`, detail: "helmi-mod entry on /vendor" });
    }
    if (/\.(so|rc|sh|json)$/i.test(name) && !name.startsWith("tg_") && !name.startsWith(".tg_")) {
      add({ mod: "other mod", severity: "blocking", kind: "shim", path: `/vendor/${name}`, detail: "unexpected executable/config/library in /vendor root" });
    }
  }

  // 3. /vendor/etc/init entries (stock has no /vendor/etc/init; tinkerglass never writes there).
  for (const name of input.vendorEtcInit) {
    if (name === "." || name === "..") continue;
    const isNatartos = name === "persist_adb.rc";
    add({
      mod: isNatartos ? "natartos" : "other mod",
      severity: "blocking",
      kind: "file",
      path: `/vendor/etc/init/${name}`,
      detail: isNatartos ? "natartos persistent ADB init script" : "unexpected init script in /vendor/etc/init",
    });
  }

  // 4. /vendor/lib64 and /vendor/lib entries.
  for (const [dir, entries] of [
    ["/vendor/lib64", input.vendorLib64],
    ["/vendor/lib", input.vendorLib],
  ] as const) {
    for (const name of entries) {
      if (name === "." || name === "..") continue;
      const full = `${dir}/${name}`;
      if (/thirdparty|pluginloader|wtfos/i.test(name) || /\.json$/i.test(name)) {
        add({ mod: "wtfosG3 / ThirdParty", severity: "blocking", kind: "shim", path: full, detail: "ThirdParty/wtfos library or manifest in " + dir });
      } else if (/\.(orig|bak|stock|real|old)$/i.test(name)) {
        add({ mod: "other mod", severity: "blocking", kind: "shim", path: full, detail: "backup copy of a stock library suggests a replaced shim" });
      } else if (/shim|natartos|helmi|odji|opendji|analog_n3/i.test(name)) {
        add({ mod: "other mod", severity: "blocking", kind: "shim", path: full, detail: "mod library or shim in " + dir });
      }
    }
  }

  // 5. /vendor/default.prop and live boot properties.
  const defaultProps = parseProps(input.vendorDefaultProp);
  const caughtProps = new Set<string>();
  for (const key of ["ro.boot.json", "ro.boot.init_rc"]) {
    const val = defaultProps.get(key);
    if (val) {
      caughtProps.add(key);
      add({ mod: "wtfosG3 / ThirdParty", severity: "blocking", kind: "prop", path: "/vendor/default.prop", detail: `${key}=${val}` });
    }
  }
  const liveProps: [string, string][] = [
    ["ro.boot.json", input.propBootJson.trim()],
    ["ro.boot.init_rc", input.propInitRc.trim()],
  ];
  for (const [key, val] of liveProps) {
    if (val && !caughtProps.has(key)) {
      add({ mod: "wtfosG3 / ThirdParty", severity: "blocking", kind: "prop", path: `prop:${key}`, detail: `${key}=${val}` });
    }
  }

  // 6. gps.default.so shim check (symlink or suspicious ASCII markers).
  if (input.gpsStatus.includes("SYMLINK")) {
    add({ mod: "other mod", severity: "blocking", kind: "shim", path: GPS_SHIM_PATH, detail: "gps.default.so is a symlink instead of the stock library" });
  } else if (input.gpsUnreadable) {
    unreadable.push(GPS_SHIM_PATH);
  } else if (input.gpsBytes && input.gpsBytes.length > 0) {
    const marker = scanAsciiMarkers(input.gpsBytes);
    if (marker) {
      add({ mod: "other mod", severity: "blocking", kind: "shim", path: GPS_SHIM_PATH, detail: `contains shim marker "${marker}"` });
    }
  }

  // 7. Foreign /cache/upgrade_test saved command.
  if (input.cacheCmdUnreadable) {
    unreadable.push(CACHE_CMD_PATH);
  } else {
    const cmd = input.cacheCmd.trim();
    const isOurs = cmd.includes(device.paths.boot_rc) || cmd.includes("/vendor/tg_boot.rc");
    if (cmd && !isOurs && FOREIGN_TRIGGER_RE.test(cmd)) {
      const mod = /helmi/i.test(cmd)
        ? "helmi-mod"
        : /natartos/i.test(cmd)
          ? "natartos"
          : /thirdparty|wtfos/i.test(cmd)
            ? "wtfosG3 / ThirdParty"
            : /opendji/i.test(cmd)
              ? "OpenDJI"
              : "other mod";
      add({ mod, severity: "blocking", kind: "trigger", path: CACHE_CMD_PATH, detail: "foreign boot trigger in /cache/upgrade_test" });
    }
  }

  // 8. Running processes (parsed host-side so the probe never matches its own command line).
  for (const line of input.procs) {
    if (line.includes("natartos/inject.sh")) {
      add({ mod: "natartos", severity: "blocking", kind: "process", path: "proc:natartos", detail: "natartos inject.sh is running" });
    }
    if (/\bhelmid\b/.test(line)) {
      add({ mod: "helmi-mod", severity: "blocking", kind: "process", path: "proc:helmid", detail: "helmid daemon is running" });
    }
    if (/\bpluginloaderd\b|thirdparty/i.test(line)) {
      add({ mod: "wtfosG3 / ThirdParty", severity: "blocking", kind: "process", path: "proc:pluginloaderd", detail: "ThirdParty/pluginloaderd process is running" });
    }
  }

  return {
    findings,
    blocking: findings.filter((f) => f.severity === "blocking"),
    warnings: findings.filter((f) => f.severity === "warning"),
    unreadable,
  };
}

async function readGpsPrefix(dev: Device): Promise<{ bytes: Uint8Array | null; unreadable: boolean }> {
  if (dev.pullStream) {
    try {
      const parts: Uint8Array[] = [];
      let total = 0;
      await dev.pullStream(GPS_SHIM_PATH, (chunk) => {
        if (total >= GPS_SHIM_MAX_BYTES || chunk.length === 0) return;
        const take = Math.min(chunk.length, GPS_SHIM_MAX_BYTES - total);
        parts.push(new Uint8Array(chunk.subarray(0, take)));
        total += take;
      });
      const out = new Uint8Array(total);
      let off = 0;
      for (const p of parts) { out.set(p, off); off += p.length; }
      return { bytes: out, unreadable: false };
    } catch {
      return { bytes: null, unreadable: true };
    }
  }
  try {
    return { bytes: await dev.pull(GPS_SHIM_PATH, GPS_SHIM_MAX_BYTES), unreadable: false };
  } catch {
    return { bytes: null, unreadable: true };
  }
}

export async function detectOtherMods(dev: Device): Promise<OtherModsReport> {
  const res = await dev.sh(OTHER_MODS_PROBE_SH);
  const s = splitSections(res.out);
  if (res.code !== 0 || REQUIRED_SECTIONS.some((k) => !(k in s))) {
    throw new Error(`could not inspect goggles for other mods (exit ${res.code})`);
  }
  const gpsStatus = cleanLines(s.GPS_STATUS ?? "");
  let gpsBytes: Uint8Array | null = null;
  let gpsUnreadable = false;
  if (gpsStatus.includes("FILE") && !gpsStatus.includes("SYMLINK")) {
    const gps = await readGpsPrefix(dev);
    gpsBytes = gps.bytes;
    gpsUnreadable = gps.unreadable;
  }
  const cacheRaw = s.CACHE_CMD ?? "";
  const cacheCmdUnreadable = cacheRaw.trim() === "__UNREADABLE__";
  return analyzeOtherModsProbe({
    vendorRoot: cleanLines(s.VENDOR_ROOT ?? ""),
    vendorLib64: cleanLines(s.VENDOR_LIB64 ?? ""),
    vendorLib: cleanLines(s.VENDOR_LIB ?? ""),
    vendorEtcInit: cleanLines(s.VENDOR_ETC_INIT ?? ""),
    vendorDefaultProp: s.VENDOR_DEFAULT_PROP ?? "",
    propBootJson: s.PROP_BOOT_JSON ?? "",
    propInitRc: s.PROP_INIT_RC ?? "",
    knownPaths: cleanLines(s.KNOWN_PATHS ?? ""),
    gpsStatus,
    gpsBytes,
    gpsUnreadable,
    cacheCmd: cacheCmdUnreadable ? "" : cacheRaw,
    cacheCmdUnreadable,
    procs: (s.PROCS ?? "").split(/\r?\n/).filter((l) => l.trim().length > 0),
  });
}

export async function assertNoOtherMods(dev: Device): Promise<void> {
  const report = await detectOtherMods(dev);
  if (report.blocking.length > 0) throw new OtherModInstalledError(report.blocking);
}
