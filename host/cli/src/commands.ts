// Device commands of `tg`. Each prints a short human answer, or with --json
// one JSON object; exit code 0 means success.
import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { createInterface } from "node:readline/promises";
import { readBundle, requireBundleFor, sha256Hex, type Bundle } from "../../core/src/bundle.ts";
import { detectPlatform, device, devPath, firmwareFromBuild, firmwareInfo, INTERACTIVE_SHELL, targetPlatform, type FirmwareInfo } from "../../core/src/contract.ts";
import { shq, sleep, type Device } from "../../core/src/device.ts";
import { fromLink, isHealthy, suspect, type TgdStatus } from "../../core/src/tgd.ts";
import { connectAdb, serverOf, type Server } from "../../core/src/adblink.ts";
import { LinkGoggles, LogJoin } from "../../core/src/goggles.ts";
import { Code, Role, Topic, UsbAction } from "../../core/src/link.ts";
import { bootStartText, failedStarts } from "../../core/src/bootstart.ts";
import { launchApp } from "../../core/src/apps.ts";
import { backendOf, requirePart, type ServiceChannel } from "../../core/src/backend.ts";
import { installsEnforcing } from "../../core/src/selinux.ts";
import { BOOT_MODES, enterUsbMode, maybeEnterUsbMode, type BootMode, type Reconnect, type SessionOpts } from "../../core/src/install.ts";
import { isKey, KEYS, pressKeys, type KeyName } from "../../core/src/input.ts";
import type { ModReleaseIdentity } from "../../core/src/mod/identity.ts";
import { readInstalledLocalMod, readInstalledMods } from "../../core/src/mod/installed.ts";
import { planLocalMods, planMarketplace, planMarketplaceUpdates } from "../../core/src/mod/plan.ts";
import { readLocalModRelease } from "../../core/src/mod/compose.ts";
import { modSource, type ModSource } from "../../core/src/mod/source.ts";
import { hiddenSettings, type Manifest } from "../../core/src/mod/manifest.ts";
import { defaultSelection, fitsRamInstall } from "../../core/src/plan.ts";
import { encodePng } from "../../core/src/png.ts";
import { collectReport } from "../../core/src/report.ts";
import { panelShot, screenshot, type Shot } from "../../core/src/screen.ts";
import { sessionView } from "../../core/src/session.ts";
import { adbAvailable, connectDevice, type AdbDevice } from "./adb.ts";
import { build, buildVersion, discoverMods, findNdk, localBuildModDirs, ndkMissing, trackedBuildModDirs } from "./build.ts";
import { DEV, ghRepo, INSTALLED, MOD, ROOT, register, type Args, type Out } from "./registry.ts";
import { embeddedBundle } from "./packaged.ts";
import { containerRuntime, nativeComplete, noRuntimeReason } from "./devtest.ts";
import { ciBundle } from "./ci.ts";
import { treeServer } from "./treeserver.ts";
import { screencast } from "./screencast.ts";
import { serveNetwork, stopServing } from "./serve.ts";
import { installedNetwork, NETWORK_USAGE, networkChanges, networkJson, networkText } from "./network.ts";
import { toConfig } from "../../../mods/network/web/settings.ts";
import { explainUnopenable, windowsDrivers } from "./winusb.ts";
import { modReader, modSelection } from "./mod-reader.ts";
import { changeConfig, ConfigRefused, networkProblems } from "./config-cmd.ts";
import { connectCliUsb, openCliGoggles } from "./usblink.ts";
import { pickGoggles } from "./usbpick.ts";
import { DUML_PORTS } from "../../core/src/duml.ts";

/** `--serial S` (with a space) parses as a bare flag and a positional: refused, or the command would act on
 *  whichever goggles are connected */
const serial = (a: Args) => {
  const s = a.flags.get("serial");
  if (s === undefined) return undefined;
  if (typeof s !== "string" || !s) throw new Error("--serial needs a value: --serial=SERIAL");
  return s;
};
/** A bare switch such as --show-secrets; `--show-secrets=false` is refused, not taken as yes */
const shows = (a: Args, k: string) => {
  const v = a.flags.get(k);
  if (typeof v === "string") throw new Error(`--${k} takes no value`);
  return v === true;
};
const flagStr = (a: Args, k: string) => (typeof a.flags.get(k) === "string" ? String(a.flags.get(k)) : undefined);

/** A picture for snap / --snap: what the panel shows (video + UI: the display's planes blended
 *  here), or with --ui the UI canvas alone (needs a session; --alpha keeps its transparency). */
function snapShot(dev: Device, a: Args, scale: number): Promise<Shot> {
  const s = Number(flagStr(a, "scale") ?? scale);
  return a.flags.has("ui") ? screenshot(dev, { scale: s, opaque: !a.flags.has("alpha") }) : panelShot(dev, { scale: s });
}
/** Progress lines, each with the seconds since the command started (where the time goes). */
const T0 = Date.now();
const progress = (a: Args, out: Out) =>
  (a.json ? () => {} : (s: string) => out(`  ${((Date.now() - T0) / 1000).toFixed(1).padStart(5)}s ${s}`));

/** Read once when the connection opened (connectDevice). */
const deviceFirmware = (dev: Device): FirmwareInfo => (dev as AdbDevice).firmware;

async function loadBundle(a: Args, out: Out, platform: string, includeLocalMods: boolean, namedLocalMods: boolean): Promise<Bundle> {
  const file = flagStr(a, "bundle");
  if (file) return readBundle(new Uint8Array(readFileSync(file)), "local");
  // nothing to build from: the bundle this package carries (local mods and `dev push` still need a checkout)
  if (INSTALLED && !includeLocalMods && !namedLocalMods) return embeddedBundle(ROOT, platform);
  // every built file only with --verbose; otherwise what changed in the tree and a summary
  const verbose = a.flags.has("verbose");
  const r = await build(ROOT, {
    platform,
    coreOnly: !includeLocalMods,
    experimental: a.flags.has("experimental") || namedLocalMods,
    log: a.json ? undefined : (s) => { if (verbose || s.startsWith("updated ")) out(s); },
  });
  for (const w of r.warnings) out(`warning: ${w}`);
  progress(a, out)(`built ${r.version}: ${r.mods.join(", ")} (${r.files.length} files, ${Math.round(r.bytes / 1024)} KB)`);
  return readBundle(new Uint8Array(readFileSync(join(ROOT, r.zip))), "local");
}

/** The server of --bundle= (or --pr=), else the bundle an installed package carries, else this tree's
 *  (treeserver.ts), built for these goggles; found once per command. */
const serverFor = new Map<string, Promise<{ server: Server; version: string }>>();
function hostServer(a: Args, platform: string) {
  const file = flagStr(a, "bundle");
  let s = serverFor.get(platform);
  if (!s) {
    s = file
      ? readBundle(new Uint8Array(readFileSync(file)), "local").then((b) => { requireBundleFor(b, platform); return { server: serverOf(b), version: b.meta.version }; })
      : INSTALLED ? embeddedBundle(ROOT, platform).then((b) => ({ server: serverOf(b), version: b.meta.version }))
      : treeServer(ROOT, (line) => process.stderr.write(`${line}\n`), platform);
    serverFor.set(platform, s);
  }
  return s;
}

/** The goggles through the control protocol over ADB: the host's own server, run from the goggles'
 *  temp folder (on the Goggles 3 it makes SELinux permissive first, and refuses where that does not take). */
async function adbGoggles(a: Args, dev: AdbDevice): Promise<LinkGoggles> {
  const { server, version } = await hostServer(a, deviceFirmware(dev).platform);
  return new LinkGoggles(await connectAdb(dev, server, Role.CLI, `tg ${version}`), "adb");
}

/** The firmware a status' build identity is of. */
const buildFirmware = (build: string): FirmwareInfo => {
  const platform = detectPlatform(build) ?? targetPlatform();
  return firmwareInfo(firmwareFromBuild(build, platform), platform);
};

/** Opens the goggles' dji_services channel over USB, for the backend that works through it. */
const serviceChannel = (a: Args, out: Out, fw: FirmwareInfo) => async (): Promise<ServiceChannel> => {
  if (!fw.blackbox) throw new Error(`${fw.platform} has no dji_services channel`);
  let usbMod: UsbModule;
  try { usbMod = (await import("usb")) as unknown as UsbModule; }
  catch { throw new Error("the 'usb' package is not installed (pnpm install; it needs libusb on Linux)"); }
  const { openBlackboxLink } = await import("../../core/src/usb.ts");
  const { makeBlackboxServiceRunner } = await import("../../core/src/blackbox.ts");
  const usb = new usbMod.WebUSB({ allowAllDevices: true });
  const d = pickGoggles(await usb.getDevices(), serial(a) ?? process.env.ANDROID_SERIAL);
  if (!d) throw new Error("the dji_services channel needs the goggles on USB");
  const h = await openBlackboxLink(usb, { pick: async () => d, log: progress(a, out) });
  return { run: makeBlackboxServiceRunner(fw.blackbox, h.link), close: h.close };
};

/** Every device command: a USB link interface first (the lowest free one), falling back to ADB
 *  with the host's own server (same rule as the web app). `--adb`, `--serial=S` or
 *  $ANDROID_SERIAL forces ADB (USB picks the first goggles it finds, not the named ones). */
async function linked(a: Args, opts?: { forceAdb?: boolean }): Promise<{
  g: LinkGoggles;
  reconnect: Reconnect;
  firmware: (s: TgdStatus | null) => FirmwareInfo;
  dev: () => AdbDevice | null;
}> {
  const forceAdb = !!opts?.forceAdb || shows(a, "adb") || serial(a) !== undefined || !!process.env.ANDROID_SERIAL;
  let lastDev: AdbDevice | null = null;
  const { g, reconnect } = await openCliGoggles({
    forceAdb,
    tryUsb: async () => {
      // the client name as over ADB, where it is the server's build: this tree's
      const link = await connectCliUsb(`tg ${buildVersion(ROOT)}`);
      return link ? new LinkGoggles(link, "usb") : null;
    },
    connectAdb: async () => {
      const dev = await connectDevice(serial(a));
      lastDev = dev;
      return adbGoggles(a, dev);
    },
  });
  const fw = (s: TgdStatus | null): FirmwareInfo =>
    lastDev ? deviceFirmware(lastDev) : buildFirmware(s?.build?.current ?? "");
  return { g, reconnect, firmware: fw, dev: () => lastDev };
}

/** Run with the goggles linked; the link closes afterwards (also the one a reconnect made). */
export async function withGoggles<T>(
  a: Args,
  run: (l: { g: LinkGoggles; dev: Device; firmware: (s: TgdStatus | null) => FirmwareInfo; o: (out: Out) => SessionOpts & { log: (s: string) => void } }) => Promise<T>,
  opts?: { forceAdb?: boolean },
): Promise<T> {
  const { g, reconnect, firmware: fw } = await linked(a, opts);
  let live = g;
  const track: Reconnect = async (o) => (live = await reconnect(o));
  const dev = g.device(track);
  const o = (out: Out) => ({
    log: progress(a, out), reconnect: track,
    reconnected: (n: LinkGoggles) => { live = n; },
    detail: a.flags.has("verbose") ? (line: string, writing: boolean) => progress(a, out)(`  ${writing ? "[writing] " : ""}${line}`) : undefined,
  });
  try { return await run({ g, dev, firmware: fw, o }); } finally { await live.link.close().catch(() => {}); if (live !== g) await g.link.close().catch(() => {}); }
}

/** A command that reads through the control protocol: with --pr=<n>, that pull request's server. */
function reading(run: (a: Args, out: Out) => Promise<number>): (a: Args, out: Out) => Promise<number> {
  return (a, out) => {
    const pr = flagStr(a, "pr");
    return pr !== undefined ? withPrBundle(a, out, pr, () => run(a, out)) : run(a, out);
  };
}

/** tgd's check does not require frames (with the screens off the UI may draw nothing), but a
 *  healthy session that drew none is worth a word: a leftover app may hold the display. */
async function framesNote(g: LinkGoggles, out: Out): Promise<void> {
  const r = sessionView(await g.status().catch(() => null)).report;
  if (r && r.frames === 0)
    out(`warning: the UI drew no frames in its first ${r.t} s (screens off? something else holding the display? tg logs --all)`);
}

function describe(s: TgdStatus | null, fw: FirmwareInfo): string {
  if (!s) return "tinkerglass is not installed";
  const lines = [
    `tinkerglass ${s.version ?? "?"} (${s.dir ?? "no current version"}), tgd ${s.tgd}`,
    `session: ${s.session.running ? (isHealthy(s) ? "running, healthy" : "running, not yet healthy") : "not running"}; stock UI ${s.stock_ui || "?"}`,
    s.disabled ? "boot start: NEVER (the kill switch: no session starts, at power-on or by hand, until tg boot on or off)" :
    `boot start: ${s.armed ? `armed (${failedStarts(s)}/${s.attempts_max} failed starts)${s.boot_trigger === false ? ", but NO TRIGGER planted (tg boot on)" : ""}` : s.boot_start_installed ? "installed, not armed" : "off"}` +
      `${s.ram && s.armed ? " (from the /vendor install; the temporary install has no boot rc)" : ""}`,
    `mods: ${(s.mods ?? []).map((m) => `${m.id} ${m.version}`).join(", ") || "none"}${s.ram ? " (temporary install: a restart brings back what is on /vendor)" : ""}`,
    `/vendor: ${s.vendor_ro === null ? "unknown" : s.vendor_ro ? "read-only" : "READ-WRITE"}`,
  ];
  if (backendOf(fw).usbMode) lines.push(`USB mode: ${s.usb.enabled ? "on" : "off"} at boot start, ${s.usb.active ? "active now" : "not active now"}${s.usb.restart ? " (restart the goggles once: an older boot.rc is loaded)" : ""}`);
  if (s.tree) lines.push(`directories: ${s.tree} (repaired at the next start)`);
  if (s.last_boot) lines.push(`last boot: ${s.last_boot}`);
  if (s.last_crash) lines.push(`last crash: ${s.last_crash}`);
  if (s.other_versions.length) lines.push(`other versions: ${s.other_versions.join(", ")}`);
  return lines.join("\n");
}

const png = (w: number, h: number, rgba: Uint8Array) => Buffer.from(encodePng(w, h, rgba));

register("status", {
  summary: "what is installed and running on the goggles",
  usage: "tg status [--adb] [--serial=S] [--bundle=zip|--pr=<n>]",
  run: reading(async (a, out) => withGoggles(a, async ({ g, firmware: fw }) => {
    const s = await g.status();
    out(describe(s, fw(s)), { ok: true, installed: !!s, status: s, suspect: suspect(s) });
    return 0;
  }, { forceAdb: a.flags.has("pr") || a.flags.has("bundle") })),
});

register(`${MOD}installed`, {
  summary: "show installed mod release identities, legacy and incompatible mods",
  usage: "tg mod installed [--serial=S]",
  run: async (a, out) => {
    for (const flag of a.flags.keys())
      if (!["serial", "json"].includes(flag)) throw new Error(`unknown mod installed option --${flag}`);
    return withGoggles(a, async ({ g }) => {
      const snapshot = await readInstalledMods(g);
      const lines = snapshot?.mods.map((mod) => mod.release
        ? `${mod.id} ${mod.version} ${mod.release.identity.source} ${mod.release.identity.tag} sha256:${mod.release.identity.sha256}`
        : mod.local ? `${mod.id} ${mod.version} local ZIP sha256:${mod.local.sha256}`
        : mod.incompatible ? `${mod.id} ${mod.version} incompatible: built for another tinkerglass version (${mod.incompatible.reason})${mod.incompatible.source ? `; update it from ${mod.incompatible.source}` : ""}`
        : `${mod.id} ${mod.version} (legacy: no release source)`) ?? [];
      out(snapshot ? lines.join("\n") || "no mods installed" : "tinkerglass is not installed", {
        ok: true, snapshot,
      });
      return 0;
    });
  },
});

async function marketplaceCmd(a: Args, out: Out, apply: boolean): Promise<number> {
    for (const flag of a.flags.keys())
      if (!["bundle", "remove", "mod-proxy", "updates", "temporary", "serial", "json", "allow-untrusted", "id", "tag", "sha256", ...(apply ? ["confirm", "yes"] : [])].includes(flag))
        throw new Error(`unknown marketplace option --${flag}`);
    if (typeof a.flags.get("temporary") === "string") throw new Error("--temporary takes no value");
    const temporary = a.flags.has("temporary");
    const confirmation = a.flags.get("confirm");
    if (apply && confirmation !== undefined && (typeof confirmation !== "string" || !/^[0-9a-f]{64}$/.test(confirmation)))
      throw new Error("--confirm needs the full confirmation from mod plan");
    if (typeof a.flags.get("yes") === "string") throw new Error("--yes takes no value");
    if (apply && confirmation !== undefined && a.flags.has("yes")) throw new Error("--confirm and --yes cannot be combined");
    const file = a.flags.get("bundle");
    if (typeof file !== "string" || !file) throw new Error("--bundle needs a core-only platform zip");
    if (typeof a.flags.get("updates") === "string") throw new Error("--updates takes no value");
    if (a.flags.has("updates") && a.pos.length) throw new Error("--updates cannot be combined with repository URLs or mod ZIPs");
    const variant = modSelection(a);
    if (variant && (a.flags.has("updates") || a.pos.length !== 1 || !/^https?:\/\//i.test(a.pos[0]) || !a.flags.has("mod-proxy")))
      throw new Error("an exact mod variant requires one repository URL and --mod-proxy, without --updates");
    if (a.flags.has("serial") && !flagStr(a, "serial")) throw new Error("--serial needs a device serial");
    const remove = (a.modRemovals ?? []).flatMap((value) => {
      if (value === true || !value || value.split(",").some((id) => !/^[a-z][a-z0-9_]{1,31}$/.test(id)))
        throw new Error("--remove needs comma-separated mod IDs");
      return value.split(",");
    });
    const read = modReader(a);
    const sources = a.pos.filter((arg) => /^https?:\/\//i.test(arg))
      .map((arg) => variant ? { source: modSource(arg), ...variant } : modSource(arg));
    const local: Awaited<ReturnType<typeof readLocalModRelease>>[] = [];
    for (const path of a.pos.filter((arg) => !/^https?:\/\//i.test(arg))) {
      let stat: ReturnType<typeof statSync>;
      try { stat = statSync(path); }
      catch { throw new Error(`${path} is neither an https:// repository URL nor a mod ZIP file`); }
      if (!stat.isFile() || stat.size > device.limits.ram_bytes) throw new Error(`invalid or oversized mod ZIP: ${path}`);
      const archive = new Uint8Array(readFileSync(path));
      if (archive.length > device.limits.ram_bytes) throw new Error(`oversized mod ZIP: ${path}`);
      local.push(await readLocalModRelease(archive));
    }
    const platform = await readBundle(new Uint8Array(readFileSync(file)), "local");
    return withGoggles(a, async ({ g, firmware: fwOf, o }) => {
    const cur = await g.status();
    const firmware = fwOf(cur);
    const snapshot = await readInstalledMods(g);
    if (snapshot?.ram && !temporary) throw new Error("end the temporary install before previewing a persistent marketplace install");
    const readExact = (source: ModSource, identity: ModReleaseIdentity) =>
      read(source, identity.tag, { sha256: identity.sha256 });
    const readLatest = (source: ModSource, selection?: { id: string; tag?: string; sha256?: string; installed?: { tag: string; sha256: string } }) =>
      read(source, selection?.tag, { ...selection, compatibility: { platform: firmware.platform, firmware: firmware.version, sdk: platform.meta.sdk } });
    const readLocal = (mod: NonNullable<typeof snapshot>["mods"][number]) => {
      if (!snapshot) throw new Error("installed snapshot unavailable");
      return readInstalledLocalMod(snapshot, mod, (path, limit) => g.link.readWhole(path, limit + 1));
    };
    const prepared = a.flags.has("updates")
      ? await planMarketplaceUpdates(platform, snapshot, remove, firmware.version, readExact, readLatest, readLocal, firmware.platform)
      : await planMarketplace(platform, snapshot, sources, remove, firmware.version, readExact, readLatest, local, readLocal, firmware.platform);
    if (temporary && !fitsRamInstall(prepared.plan)) throw new Error("install exceeds RAM size limit");
    if (JSON.stringify(snapshot) !== JSON.stringify(await readInstalledMods(g)))
      throw new Error("installed set changed while preparing the preview");
    const bootStart = !!(await g.status())?.armed;
    const confirm = await sha256Hex(new TextEncoder().encode(JSON.stringify({
      snapshot, index: prepared.plan.index, changes: prepared.changes, firmware: firmware.version, bootStart, temporary,
    })));
    const lines = prepared.changes.map((change) => {
      const describe = (item: typeof change.from | typeof change.to) => item
        ? `${item.version} ${item.identity ? `${item.identity.source} ${item.identity.tag} sha256:${item.identity.sha256}` : "localSha256" in item && item.localSha256 ? `local ZIP sha256:${item.localSha256}` : "(local or legacy)"}`
        : "none";
      return `${change.action} ${change.id}: ${describe(change.from)} -> ${describe(change.to)}`;
    });
    lines.unshift(`${apply ? "plan" : "preview only"}: ${temporary ? "temporary install" : "tinkerglass"} ${platform.meta.version}, ${prepared.plan.dir}${apply ? "" : "; no device changes"}`);
    lines.push(`boot start: ${temporary ? "off for temporary install" : bootStart ? "keep armed" : "off"}`);
    for (const change of prepared.changes)
      if (change.to) {
        if (change.to.capabilities.length) lines.push(`${change.id} declared behavior: ${change.to.capabilities.join("; ")}`);
        if (change.to.panel) lines.push(`${change.id} includes a web panel`);
      }
    lines.push(...prepared.plan.warnings.map((warning) => `warning: ${warning}`));
    lines.push("mods run with device privileges; verify each repository or ZIP before installation");
    if (!apply) lines.push(`to install this exact plan, run mod apply with the same arguments (it asks first), or add --confirm=${confirm}`);
    if (apply) {
      if (confirmation !== undefined) {
        if (confirmation !== confirm) throw new Error("confirmation does not match the current plan; run mod plan again");
      } else if (!a.flags.has("yes")) {
        if (a.json || !process.stdin.isTTY)
          throw new Error("mod apply needs --confirm=<hash> from mod plan or --yes when it cannot ask");
        out(lines.join("\n"));
        const rl = createInterface({ input: process.stdin, output: process.stdout });
        const answer = await rl.question("apply this plan? [y/N] ").finally(() => rl.close());
        if (!/^y(es)?$/i.test(answer.trim())) {
          out("not installed; the goggles are unchanged", { ok: false, aborted: true });
          return 1;
        }
      } else if (!a.json) out(lines.join("\n"));
      if (JSON.stringify(snapshot) !== JSON.stringify(await readInstalledMods(g)))
        throw new Error("installed set changed before installation");
      let live = g;
      const base = o(out);
      const result = await backendOf(firmware).install(g, prepared.bundle, {
        mods: prepared.plan.mods.filter((mod) => !mod.manifest.id.startsWith("core.")).map((mod) => mod.manifest.id),
        bootStart: bootStart && !temporary,
      }, {
        ...base, firmware, service: serviceChannel(a, out, firmware), target: temporary ? "ram" : "vendor", client: `tg marketplace ${platform.meta.version}`,
        preflight: async () => {
          if (JSON.stringify(snapshot) !== JSON.stringify(await readInstalledMods(live)))
            throw new Error("installed set changed before installation");
          if (!!(await live.status())?.armed !== bootStart)
            throw new Error("boot start changed before installation");
        },
        usbSwitch: !temporary,
        reconnected: (n) => { live = n; base.reconnected?.(n); },
      });
      out(result.ok ? `${result.plan.dir} installed and healthy` : `failed: ${result.error}${result.rolledBack ? " (rolled back)" : ""}`, {
        ok: result.ok, dir: result.plan.dir, rolledBack: result.rolledBack, error: result.error, suspect: result.suspect,
      });
      return result.ok ? 0 : 1;
    }
    out(lines.join("\n"), {
      ok: true, preview: true, platform: platform.meta.version, dir: prepared.plan.dir,
      changes: prepared.changes, warnings: prepared.plan.warnings, bootStart: bootStart && !temporary, temporary, confirm,
    });
    return 0;
    });
}

register(`${MOD}plan`, {
  summary: "preview a complete marketplace mod set without installing it",
  usage: "tg mod plan --bundle=<core-only zip> [repository URL or mod ZIP ... | --updates] [--id=<id> --tag=<tag> --sha256=<digest>] [--remove=<id,...>] [--temporary] [--mod-proxy=<url>] [--allow-untrusted] [--serial=S]",
  run: (a, out) => marketplaceCmd(a, out, false),
});

register(`${MOD}apply`, {
  summary: "install a marketplace mod set: shows the plan and asks first (--yes: no question; --confirm=<hash>: install exactly the plan mod plan showed)",
  usage: "tg mod apply --bundle=<core-only zip> [repository URL or mod ZIP ... | --updates] [--id=<id> --tag=<tag> --sha256=<digest>] [--remove=<id,...>] [--temporary] [--mod-proxy=<url>] [--allow-untrusted] [--yes | --confirm=<confirmation>] [--serial=S]",
  run: (a, out) => marketplaceCmd(a, out, true),
});

/** --since: "90s", "5m", "2h", "session" (the running session's UI start) or a date → epoch ms */
async function sinceMs(g: LinkGoggles, v: string | undefined, now: number): Promise<number | null> {
  if (!v) return null;
  const m = /^(\d+)(s|m|h)$/.exec(v);
  if (m) return now - Number(m[1]) * { s: 1e3, m: 6e4, h: 36e5 }[m[2] as "s" | "m" | "h"];
  if (v === "session") {
    // a session is one tgd process: the first line of the tgd that logged the last start/boot
    const log = (await g.log(2000)).split("\n");
    const pid = log.findLast((l) => / tgd\[\d+\] (start|boot): /.test(l))?.match(/ tgd\[(\d+)\]/)?.[1];
    const first = pid ? log.find((l) => l.includes(` tgd[${pid}] `)) : undefined;
    const t = first ? Date.parse(first.slice(0, 24)) : NaN;
    if (Number.isNaN(t)) throw new Error("--since=session: no session start in the log");
    return t;
  }
  const t = Date.parse(v);
  if (Number.isNaN(t)) throw new Error(`--since=${v}: use 90s, 5m, 2h, session or a date`);
  return t;
}

/** One timeline: tinkerglass's log (wall time), the bridge's log (ms since boot) and the kernel
 *  log (s since boot), all in wall time, sorted. */
async function timeline(dev: Device, g: LinkGoggles, lines: number): Promise<{ t: number; line: string }[]> {
  const [first, up] = (await dev.sh("date +%s%3N; cat /proc/uptime 2>/dev/null")).out.trim().split("\n");
  const now = Number(first), boot = now - parseFloat(up) * 1000;
  // a line whose number is no time (or out of Date's range) must not end the whole command
  const iso = (t: number) => { const d = new Date(t); return Number.isNaN(d.getTime()) ? "????-??-??T??:??:??.???Z" : d.toISOString(); };
  const out: { t: number; line: string }[] = [];
  const note = (what: string) => { const t = Number.isFinite(now) ? now : Date.now(); out.push({ t, line: `${iso(t)} (tg) ${what}` }); };
  for (const l of (await g.log(lines)).split("\n")) {
    const t = Date.parse(l.slice(0, 24));
    if (l && !Number.isNaN(t)) out.push({ t, line: l });
  }
  // without a clock or an uptime the bridge and kernel lines can't be placed: leave them out
  if (!Number.isFinite(boot)) {
    note("bridge and kernel lines left out: the goggles' uptime is not readable");
    return out.sort((x, y) => x.t - y.t);
  }
  for (const [mod, tag] of [["pcdisplay", "bridge"], ["screencast", "screencast"]]) {
    const bridge = await dev.sh(`tail -n ${lines} ${shq(devPath("run", `${mod}/bridge.log`))} 2>/dev/null`);
    for (const l of bridge.out.split("\n")) {
      const m = /^(\d+) (.*)$/.exec(l);
      if (m) { const t = boot + Number(m[1]); out.push({ t, line: `${iso(t)} B ${tag} ${m[2]}` }); }
    }
  }
  // periodic chatter of the radio, the DSPs, the clock and /blackbox, at every few seconds
  const noise = "WCN BASE: info: (tx|rx):|\\[DSPF\\]: dsp:[0-9] monitor thread|\\(sys_time_record\\)|\\(spc_manager\\) INFO, path";
  // dmesg's own error (e.g. "klogctl: Permission denied") says the kernel log is unreadable,
  // unlike a readable log without matching lines
  const k = (await dev.sh(`dmesg 2>&1 | grep -Ev '${noise}' | tail -n ${lines}`)).out;
  for (const l of k.split("\n")) {
    const m = /^\[\s*(\d+\.\d+)\]\s*(.*)$/.exec(l);
    if (m) { const t = boot + parseFloat(m[1]) * 1000; out.push({ t, line: `${iso(t)} K ${m[2]}` }); }
    else if (l.startsWith("dmesg:")) note(`kernel log: ${l.slice(6).trim()}`);
  }
  return out.sort((x, y) => x.t - y.t);
}

register("logs", {
  summary: "the goggles' tinkerglass log (-f: follow; --mod=<id>: one module; --since=90s|5m|session|<date>; --grep=<regex>; --all: one timeline with the PC Display and Screen Cast bridge (B) and kernel (K) logs, in wall time; --bridge: PC Display bridge log alone; --report=file.json: every log, whole, as the app's report)",
  usage: "tg logs [-f|--follow] [--mod=<id>] [--lines=N] [--since=90s|5m|session|<date>] [--grep=<regex>] [--all] [--bridge] [--report=file.json] [--bundle=zip|--pr=<n>]",
  run: reading(async (a, out) => {
    const { g, reconnect, firmware: fw } = await linked(a, { forceAdb: a.flags.has("pr") || a.flags.has("bundle") });
    try {
    if (a.flags.has("report")) {
      const file = flagStr(a, "report") ?? `tinkerglass-report-${Date.now()}.json`;
      const s = await g.status().catch(() => null);
      const r = await collectReport(g, { client: "tg", platform: `${process.platform} ${process.arch}, node ${process.version}`, firmware: fw(s).version, status: s });
      writeFileSync(file, JSON.stringify(r, null, 2) + "\n");
      out(`${file}: ${Object.keys(r.logs).join(", ")}`, { ok: true, file });
      return 0;
    }
    const mod = flagStr(a, "mod");
    const lines = Number(flagStr(a, "lines") ?? 300);
    if (a.flags.has("bridge")) {
      const t = await g.tail(devPath("run", "pcdisplay/bridge.log"), lines);
      out(t, { ok: true, log: t });
      return 0;
    }
    const grep = flagStr(a, "grep") ? new RegExp(flagStr(a, "grep")!, "i") : null;
      const since = await sinceMs(g, flagStr(a, "since"), Date.now());
      const keep = (l: string) => !!l && (!mod || l.includes(` ${mod}[`)) && (!grep || grep.test(l)) &&
        (since === null || Date.parse(l.slice(0, 24)) >= since);
      if (a.flags.has("all")) {
        const all = (await timeline(g.device(reconnect), g, lines)).map((x) => x.line).filter(keep);
        out(all.join("\n"), { ok: true, lines: all });
        return 0;
      }
      const filter = (t: string) => t.split("\n").filter(keep);
      const follow = a.flags.has("follow") || a.flags.has("f") || a.pos.includes("-f");
      // the subscription first: no line between the history and the new ones is lost
      const fresh: string[] = [];
      let wake = () => {};
      g.link.onEvent((e) => {
        if (e.$case === "log") { fresh.push(...filter(e.value.text)); wake(); }
        if (e.$case === "closing") wake();
      });
      if (follow) await g.link.subscribe([Topic.LOG]);
      const seen = filter(await g.log(lines));
      out(seen.join("\n"), { ok: true, lines: seen });
      if (!follow) return 0;
      const join = new LogJoin(seen);
      for (;;) {
        while (fresh.length) for (const l of join.push(fresh.shift()!)) out(l, { line: l });
        if (g.link.lost) throw new Error(`the log subscription ended: ${g.link.lost.message}`);
        await new Promise<void>((r) => { wake = r; });
      }
    } finally { await g.link.close(); }
  }),
});

/** The USB mode for a command that starts or keeps a session (the same code the web app runs):
 * a session on goggles in DJI's USB mode switches them first. */
async function usbIfWanted(g: LinkGoggles, o: SessionOpts): Promise<LinkGoggles> {
  return maybeEnterUsbMode(g, o);
}

async function installCmd(a: Args, out: Out, target: "vendor" | "ram"): Promise<number> {
  const localMods = target === "ram" && !a.flags.has("bundle") && !a.flags.has("pr")
    ? [...trackedBuildModDirs(ROOT), ...localBuildModDirs(ROOT)] : [];
  const hasLocalMods = localMods.length > 0;
  const sources = hasLocalMods ? a.pos.filter((arg) => /^https?:\/\//i.test(arg)).map(modSource) : [];
  const localNames = hasLocalMods ? a.pos.filter((arg) => !/^https?:\/\//i.test(arg)) : a.pos;
  const pr = flagStr(a, "pr");
  if (pr !== undefined) return withPrBundle(a, out, pr, () => installCmd(a, out, target));
  return withGoggles(a, async ({ g, firmware: fwOf, o }) => {
  const cur = await g.status();
  const fw = fwOf(cur), backend = backendOf(fw);
  if (target === "ram") requirePart(fw, "ram", "a temporary install");
  const bundle = await loadBundle(a, out, fw.platform, hasLocalMods, localNames.length > 0);
  if (fw.status !== "supported") out(`warning: firmware ${fw.version ?? "unknown"} is ${fw.status}${fw.latest ? `; only ${fw.latest} is supported` : ` on ${fw.platform}`}`);
  const readInstalled = () => readInstalledMods(g);
  const installedSnapshot = await readInstalled();
  if (target === "vendor" && installedSnapshot?.ram)
    throw new Error("end the temporary install before installing persistently; the underlying install must be previewed");
  if ((a.flags.has("preview") || a.flags.has("confirm")) && !hasLocalMods)
    throw new Error("--preview and --confirm require development mods in ./mods or ./mods-external and a temporary install");
  if (hasLocalMods && (sources.length || installedSnapshot?.mods.length || a.flags.has("preview") || a.flags.has("confirm"))) {
    if (["boot-start", "no-boot-start"].some((flag) => a.flags.has(flag)))
      throw new Error("boot-start options cannot be combined with a local temporary install preview");
    if (a.flags.has("mods")) throw new Error("use positional local IDs instead of --mods for a local preview");
    if (typeof a.flags.get("preview") === "string") throw new Error("--preview takes no value");
    if (a.flags.has("preview") && a.flags.has("confirm")) throw new Error("--preview cannot be combined with --confirm");
    const localIds = bundle.meta.mods.filter((mod) => !mod.manifest.id.startsWith("core.")).map((mod) => mod.manifest.id);
    const selected = localNames.length ? localNames : localIds;
    if (selected.some((id) => !localIds.includes(id))) throw new Error("positional IDs must name local mods");
    const read = modReader(a);
    const prepared = await planLocalMods(bundle, installedSnapshot, selected, fw.version,
      (source, identity) => read(source, identity.tag, { sha256: identity.sha256 }),
      (mod) => {
        if (!installedSnapshot) throw new Error("installed snapshot unavailable");
        return readInstalledLocalMod(installedSnapshot, mod, (path, limit) => g.link.readWhole(path, limit + 1));
      }, { sources, readLatest: (source, selection) => read(source, undefined, selection) }, fw.platform);
    if (JSON.stringify(installedSnapshot) !== JSON.stringify(await readInstalled()))
      throw new Error("installed set changed while preparing the preview");
    const confirmation = await sha256Hex(new TextEncoder().encode(JSON.stringify({
      snapshot: installedSnapshot, index: prepared.plan.index, changes: prepared.changes,
      firmware: fw.version,
    })));
    if (a.flags.has("preview")) {
      const lines = prepared.changes.map((change) => {
        const from = change.from ? `${change.from.version} ${change.from.identity
          ? `${change.from.identity.source} ${change.from.identity.tag} sha256:${change.from.identity.sha256}`
          : change.from.localSha256 ? `local ZIP sha256:${change.from.localSha256}` : "(legacy or local source unknown)"}` : "none";
        const to = !change.to ? "none"
          : change.to.identity ? `${change.to.version} ${change.to.identity.source} ${change.to.identity.tag} sha256:${change.to.identity.sha256}`
          : change.to.localSha256 ? `${change.to.version} local ZIP sha256:${change.to.localSha256}` : `${change.to.version} local directory`;
        return `${change.action} ${change.id}: ${from} -> ${to}`;
      });
      lines.unshift(`preview only: temporary install ${prepared.plan.dir}; no device changes`);
      for (const change of prepared.changes) {
        if (change.to?.capabilities.length) lines.push(`${change.id} declared behavior: ${change.to.capabilities.join("; ")}`);
        if (change.to?.panel) lines.push(`${change.id} includes a web panel`);
      }
      lines.push(...prepared.plan.warnings.map((warning) => `warning: ${warning}`));
      lines.push(`repeat with --confirm=${confirmation} instead of --preview`);
      out(lines.join("\n"), { ok: true, preview: true, changes: prepared.changes, warnings: prepared.plan.warnings, confirm: confirmation });
      return 0;
    }
    if (flagStr(a, "confirm") !== confirmation)
      throw new Error("local temporary install needs the current confirmation; run dev push with --preview");
    const result = await backend.install(g, prepared.bundle, {
      mods: prepared.plan.mods.filter((mod) => !mod.manifest.id.startsWith("core.")).map((mod) => mod.manifest.id),
      bootStart: false,
    }, {
      ...o(out), firmware: fw, target: "ram", client: `tg local ${bundle.meta.version}`,
      preflight: async () => {
        if (JSON.stringify(installedSnapshot) !== JSON.stringify(await readInstalled()))
          throw new Error("installed set changed before installation");
      },
    });
    out(result.ok ? `${result.plan.dir} running from RAM and healthy` : `failed: ${result.error}${result.rolledBack ? " (rolled back)" : ""}`,
      { ok: result.ok, dir: result.plan.dir, rolledBack: result.rolledBack, error: result.error, suspect: result.suspect });
    return result.ok ? 0 : 1;
  }
  if (installedSnapshot?.mods.length)
    throw new Error("installed mods require mod plan and mod apply; this command would replace them without a preview");
  const listed = flagStr(a, "mods")?.split(",").filter(Boolean);
  const pushed = a.pos.filter((p) => !p.startsWith("-"));
  const installed = (cur?.mods ?? []).filter((m) => m.kind !== "core").map((m) => m.id);
  const mods = listed ?? (pushed.length ? [...new Set([...installed, ...pushed])]
    : hasLocalMods ? bundle.meta.mods.filter((mod) => !mod.manifest.id.startsWith("core.")).map((mod) => mod.manifest.id)
    : installed.length ? installed : defaultSelection(bundle, fw.platform));
  if (a.flags.has("boot-start") && !fw.bootStart)
    throw new Error(`boot start is not possible on firmware ${fw.version ?? "unknown"}: ${fw.bootStartNote ?? "untested"}`);
  // reinstalling keeps a boot start the user armed; it is never turned on implicitly
  const keep = !!cur?.armed && target === "vendor" && !a.flags.has("no-boot-start");
  if (a.flags.has("no-boot-start") && cur?.armed) out("boot start will be off after this install");
  let live = g;   // the USB switch replaces the ADB connection
  const base = o(out);
  const phase = progress(a, out);
  const res = await backend.install(g, bundle, { mods, bootStart: a.flags.has("boot-start") || keep }, {
    ...base, firmware: fw, service: serviceChannel(a, out, fw), target, client: `tg ${bundle.meta.version}${pr ? ` PR #${pr}` : ""}`,
    preflight: async () => {
      if (JSON.stringify(installedSnapshot) !== JSON.stringify(await readInstalled()))
        throw new Error("installed set changed before installation");
    },
    usbSwitch: target === "vendor",
    step: (st) => { if (st === "commit") phase(target === "ram" ? "commit (RAM)" : "commit: the dangerous write starts (keep the goggles powered)"); if (st === "start" && target === "vendor") phase("commit done: the dangerous write is over"); },
    reconnected: (n) => { live = n; base.reconnected?.(n); },
  });
  out(res.ok
    ? `${res.plan.dir} ${target === "ram" ? "running from RAM (a reboot restores the previous state)" : "installed"} and healthy`
    : `failed: ${res.error}${res.rolledBack ? " (rolled back)" : ""}`,
  { ok: res.ok, dir: res.plan.dir, mods: res.plan.mods.map((m) => m.manifest.id), rolledBack: res.rolledBack, error: res.error, suspect: res.suspect, warnings: res.plan.warnings });
  if (res.ok && !a.json) await framesNote(live, out);
  return res.ok ? 0 : 1;
  });
}

register("install", {
  summary: "install on /vendor (persistent); --bundle=zip, the working tree, or (an installed copy, without a checkout) the bundle it carries",
  usage: "tg install [--bundle=zip|--pr=<n>] [--mods=a,b] [--boot-start|--no-boot-start] [--adb]",
  run: (a, out) => installCmd(a, out, "vendor"),
});

register(`${DEV}push`, {
  summary: "build the working tree (or a pull request's CI bundle: --pr=<n>, needs gh) and install it to RAM (gone after a reboot) — the dev loop; --undo: end the temporary install now, as a restart would",
  usage: "tg dev push [mod or repository URL ...] [--experimental] [--bundle=zip|--pr=<n> [--repo=owner/name]] [--mod-proxy=<url>] [--allow-untrusted] [--preview|--confirm=<hash>] | tg dev push --undo",
  run: async (a, out) => {
    if (a.flags.has("undo") && (a.flags.has("preview") || a.flags.has("confirm")))
      throw new Error("--undo cannot be combined with --preview or --confirm");
    if (!a.flags.has("undo")) return installCmd(a, out, "ram");
    return withGoggles(a, async ({ g, firmware: fw }) => {
      requirePart(fw(await g.status()), "ram", "a temporary install");
      const r = await g.link.leaveRam();
      out(r.message + (/^RAM try ended/.test(r.message) ? " (tg start runs it)" : ""), { ok: true, message: r.message });
      return 0;
    });
  },
});

register("uninstall", {
  summary: "remove tinkerglass from the goggles (--purge: also settings and data)",
  usage: "tg uninstall [--purge]",
  run: async (a, out) => {
    const { left } = await withGoggles(a, async ({ g, firmware, o }) => {
      const fw = firmware(await g.status());
      return backendOf(fw).uninstall(g, a.flags.has("purge"), { ...o(out), service: serviceChannel(a, out, fw) });
    });
    out(left ? `removed; ${left} old version(s) were still in use and stay on /vendor. To delete now: restart the goggles, then run tg uninstall again.` : "removed", { ok: true, left });
    return 0;
  },
});

/** What boot start does by itself, for safety (the web app shows the same note, host/core). */
const ARMED_NOTE = `armed. ${bootStartText("with tg boot on")}\ntg status shows the last boot.`;

register("stop", {
  summary: "stop the mods; the stock UI comes back",
  usage: "tg stop",
  run: (a, out) => withGoggles(a, async ({ g }) => {
    const r = await g.link.stop();
    out(r.message || "stopped", { ok: true, message: r.message });
    return 0;
  }),
});

register("reboot", {
  summary: "reboot the goggles (the running session does it: init refuses that to the ADB shell)",
  usage: "tg reboot",
  run: (a, out) => withGoggles(a, async ({ g }) => {
    await g.link.power(false);
    out("the goggles are rebooting", { ok: true });
    return 0;
  }),
});

register("shutdown", {
  summary: "switch the goggles off (the running session does it, as for a reboot; the power button turns them on)",
  usage: "tg shutdown",
  run: (a, out) => withGoggles(a, async ({ g }) => {
    await g.link.power(true);
    out("the goggles are switching off", { ok: true });
    return 0;
  }),
});

register("rollback", {
  summary: "swap back to the previous version; running mods are not stopped",
  usage: "tg rollback",
  run: (a, out) => withGoggles(a, async ({ g, firmware: fw, o }) => {
    requirePart(fw(await g.status()), "rollback", "tg rollback");
    progress(a, out)("rolling back: this writes /vendor, do not switch the goggles off until it ends…");
    const r = await g.link.rollback(o(out).detail);
    out(r.message, { ok: r.code === Code.OK, swapped: !!r.rolled?.swapped, current: r.rolled?.current ?? null });
    return r.code === Code.OK ? 0 : 1;
  }),
});

register(`${DEV}usb`, {
  summary: "tinkerglass USB mode: two link interfaces next to DJI's interfaces, ADB without a DUML enable. on|off: the setting for boot start (on by default); switch: enter the mode now in this session, without a boot start (lasts until the goggles restart; ADB drops for a few seconds)",
  usage: "tg dev usb [on|off|switch]",
  run: async (a, out) => {
    const arg = a.pos[0];
    if (arg && !["on", "off", "switch"].includes(arg)) throw new Error("usage: tg dev usb [on|off|switch]");
    return withGoggles(a, async ({ g, firmware: fw, o }) => {
      requirePart(fw(await g.status()), "usbMode", "the tinkerglass USB mode");
      if (arg === "switch") {
        // the mode now, without a boot start (until the goggles restart): ADB drops for a few seconds
        let live = g;
        const d = await enterUsbMode(g, { ...o(out), reconnected: (n) => { live = n; } });
        const u = await d.link.usb();
        if (live !== d) await live.link.close().catch(() => {});
        await d.link.close().catch(() => {});
        out(u.active ? `in the tinkerglass USB mode (sys.usb.config ${u.config})` : "not switched (see above)", { ok: u.active, ...u });
        return u.active ? 0 : 1;
      }
      const r = await g.link.usb(arg === "on" ? UsbAction.ON : arg === "off" ? UsbAction.OFF : UsbAction.UNSPECIFIED);
      out(`USB mode ${r.enabled ? "on" : "off"} at boot start (${r.active ? "active now" : "not active now"}; sys.usb.config ${r.config})`, { ok: true, ...r });
      return 0;
    });
  },
});

register("boot", {
  summary: "start at power-on: on = at every normal power-on (also re-arms after it paused itself), off = only when started (tg start, the app), never = the kill switch: no session at all, at power-on or by hand, until on or off",
  usage: "tg boot on|off|never",
  run: async (a, out) => {
    const mode = a.pos[0] as BootMode;
    if (!BOOT_MODES.includes(mode)) throw new Error(`usage: tg boot ${BOOT_MODES.join("|")}`);
    return withGoggles(a, async ({ g, firmware, o }) => {
    const s = await g.status().catch(() => null), fw = firmware(s);
    if (mode === "on" && s?.ram) throw new Error("a temporary install is running: tg dev push --undo (or restart the goggles) first, then tg boot on");
    const r = { ok: true, message: await backendOf(fw).setBootMode(g, mode, { ...o(out), service: serviceChannel(a, out, fw) }) };
    if (mode === "on") await usbIfWanted(g, o(out));
    out(mode === "on" ? ARMED_NOTE
      : mode === "never" ? "never: no session starts, at power-on or by hand (the kill switch), until tg boot on or off"
      : `boot start off (the trigger is removed)${s?.ram ? "; to turn it on again: tg dev push --undo (or a restart), then tg boot on" : ""}`, r);
    return 0;
    });
  },
});

register("start", {
  summary: "start the mods exactly as at boot (stock UI's SELinux domain, permissive), wait until healthy; a running session reloads its UI instead (no stock UI in between, no settle wait); --full: stop it and start anew",
  usage: "tg start [--full]",
  run: (a, out) => withGoggles(a, async ({ g: g0, firmware, o }) => {
    let g = g0;
    const fw = firmware(await g.status()), backend = backendOf(fw);
    const opts = { ...o(out), service: serviceChannel(a, out, fw), reconnected: (n: LinkGoggles) => { g = n; } };
    g = await usbIfWanted(g, opts);
    const r = a.flags.has("full") ? await backend.start(g, opts) : await backend.reload(g, opts);
    out(r.ok ? "running and healthy"
      : r.status?.session.running ? "not healthy after 90 s; see tg logs" : `stopped: ${r.status?.last_crash ?? "see tg logs"}`,
    { ok: r.ok, status: r.status });
    if (r.ok && !a.json) await framesNote(g, out);
    if (g !== g0) await g.link.close().catch(() => {});
    return r.ok ? 0 : 1;
  }),
});

/** Show a mod's settings, or change some through the goggles' one writer once they pass the
 *  installed schema; a change that is not live reloads the session, or starts one. */
async function config(a: Args, out: Out, mod: string, values: Record<string, string>) {
  return withGoggles(a, async ({ g, firmware, o }) => {
    const r = await changeConfig(g, mod, values);
    if (r.reload) {
      const fw = firmware(await g.status()), s = await backendOf(fw).reload(g, { ...o(out), service: serviceChannel(a, out, fw) });
      if (!s.ok) throw new Error("the mods did not come back after the reload (tg logs)");
    }
    return r;
  });
}

/** This checkout's manifest of a mod; undefined when the checkout cannot say. */
function localManifest(mod: string): Manifest | undefined {
  try { return discoverMods(ROOT).find((m) => m.manifest.id === mod)?.manifest; }
  catch { return undefined; }   // a broken mod.json elsewhere must not fail a change already made
}

register("config", {
  summary: "show or change a mod's settings (every value is checked against the installed version's schema first: an unknown key or a value it does not allow refuses the whole change; a change that is not live reloads the UI with the mods); passwords, and settings neither the installed version nor this checkout's mod.json declares, show only with --show-secrets",
  usage: "tg config <mod> [key=value ...] [--show-secrets] [--bundle=zip|--pr=<n>]",
  run: reading(async (a, out) => {
    const [mod, ...sets] = a.pos;
    if (!mod) throw new Error("usage: tg config <mod> [key=value ...]");
    const values: Record<string, string> = {};
    for (const s of sets) {
      const i = s.indexOf("=");
      if (i < 1) throw new Error(`expected key=value, got ${s}`);
      values[s.slice(0, i)] = s.slice(i + 1);
    }
    const showAll = shows(a, "show-secrets");
    let r;
    try {
      if (mod === "network") {
        const problems = networkProblems(values);
        if (problems.length) throw new ConfigRefused(mod, problems);
        const enums = Object.entries(values).filter(([k]) => ["mode", "band", "channel_5g", "hotspot_5g", "country"].includes(k));
        if (values.channel_5g === "off") delete values.channel_5g;
        Object.assign(values, toConfig(networkChanges(new Map(enums))));
      }
      r = await config(a, out, mod, values);
    } catch (e) {
      if (!(e instanceof ConfigRefused)) throw e;
      out(`error: ${e.message}`, { ok: false, error: e.message, mod, refused: e.problems });
      return 1;
    }
    // the installed version describes its values; this checkout's mod.json only when the goggles cannot
    const declared = r.schema && Object.keys(r.schema).length ? r.schema : localManifest(mod)?.config;
    const hidden = showAll ? [] : hiddenSettings({ config: declared }, r.config);
    const shown = Object.fromEntries(Object.entries(r.config).filter(([k]) => !hidden.includes(k)));
    const text = Object.entries(r.config).map(([k, v]) => {
      if (!hidden.includes(k)) return `${k}=${v}`;
      const unknown = !(declared && Object.hasOwn(declared, k));
      return `${k}=(hidden: ${unknown ? "not declared by the installed version or this checkout; " : ""}--show-secrets shows it)`;
    });
    out(text.join("\n"), { ok: true, config: shown, hidden, reload: r.reload });
    return 0;
  }),
});

register(`${DEV}shell`, {
  summary: "run a command in the goggles' root shell, stdout and stderr together (no args: interactive root shell over the control link)",
  usage: "tg dev shell [command...] [--adb]",
  run: (a, out) => withGoggles(a, async ({ g }) => {
    if (!a.pos.length) {
      const rows = process.stdout.rows || 24, cols = process.stdout.columns || 80;
      const sh = await g.link.openShell({
        command: INTERACTIVE_SHELL, rows, cols, term: process.env.TERM || "xterm-256color",
        onData: (d) => { process.stdout.write(d); },
      });
      const tty = !!process.stdin.isTTY;
      let done = false, told = false;   // a shell that stops reading fails every write: say so once
      const onIn = (chunk: Buffer) => {
        process.stdin.pause();
        void sh.write(new Uint8Array(chunk.buffer, chunk.byteOffset, chunk.byteLength)).then(
          () => { if (!done) process.stdin.resume(); },
          (e) => {
            if (!told) process.stderr.write(`\r\n[input lost: ${(e as Error).message}]\r\n`);
            told = true;
            if (!done) process.stdin.resume();
          },
        );
      };
      const onResize = () => { void sh.resize(process.stdout.rows || 24, process.stdout.columns || 80).catch(() => {}); };
      if (tty) process.stdin.setRawMode(true);
      process.stdin.resume();
      process.stdin.on("data", onIn);
      process.stdout.on("resize", onResize);
      try {
        return await sh.exited;
      } finally {
        done = true;
        process.stdin.off("data", onIn);
        process.stdout.off("resize", onResize);
        if (tty) process.stdin.setRawMode(false);
        process.stdin.pause();
        await sh.close();
      }
    }
    const r = await g.link.shellExec(`{ ${a.pos.join(" ")}\n} 2>&1`, 0);   // no deadline: it runs as long as it takes
    out(r.out.trimEnd() + (r.code ? `${r.out.trim() ? "\n" : ""}(exit ${r.code})` : ""), { ok: r.code === 0, code: r.code, out: r.out });
    return r.code === 0 ? 0 : 1;
  }),
});

register(`${DEV}open`, {
  summary: "start a mod's app as a tap in the goggles' menu does (e.g. tg dev open pcdisplay); --args=\"-V -H\": extra arguments; --snap=file.png screenshots afterwards",
  usage: "tg dev open <entry|mod> [--args=\"...\"] [--snap=file.png] [--scale=1|2|4] [--ui] [--adb]",
  run: async (a, out) => {
    const name = a.pos[0];
    if (!name) throw new Error("usage: tg dev open <entry|mod> (see the menu file: tg dev shell cat /vendor/tinkerglass/current/menu)");
    return withGoggles(a, async ({ dev }) => {
      await launchApp(dev, name, (flagStr(a, "args") ?? "").split(/\s+/).filter(Boolean));
      const snap = flagStr(a, "snap");
      if (snap) {
        await sleep(Number(flagStr(a, "settle") ?? 1500));
        const shot = await snapShot(dev, a, 2);
        writeFileSync(snap, png(shot.w, shot.h, shot.rgba));
      }
      out(`started ${name}${snap ? `; ${snap}` : ""}`, { ok: true, app: name, snap });
      return 0;
    });
  },
});

register(`${DEV}snap`, {
  summary: "screenshot of what the goggles' panel shows (FPV video, cameras and UI) as PNG; --scale=2|4 for a smaller one; --ui: the UI canvas alone (needs a session); lists display effects the blend cannot draw",
  usage: "tg dev snap [file.png] [--scale=1|2|4] [--ui [--alpha]] [--adb]",
  run: (a, out) => withGoggles(a, async ({ dev }) => {
    const shot = await snapShot(dev, a, 1);
    const file = a.pos[0] ?? `snap-${Date.now()}.png`;
    writeFileSync(file, png(shot.w, shot.h, shot.rgba));
    const notes = shot.notes?.length ? `\n  note: ${shot.notes.join("\n  note: ")}` : "";
    out(`${file} (${shot.w}x${shot.h})${notes}`, { ok: true, file, w: shot.w, h: shot.h, notes: shot.notes ?? [] });
    return 0;
  }),
});

register(`${DEV}key`, {
  summary: `press goggle buttons (${KEYS.join(", ")}), e.g. tg dev key DOWN DOWN OK; --snap=file.png screenshots afterwards`,
  usage: "tg dev key <KEY>... [--hold=ms] [--gap=ms] [--snap=file.png] [--scale=1|2|4] [--ui] [--adb]",
  run: async (a, out) => {
    const keys = a.pos.map((k) => k.toUpperCase());
    const bad = keys.filter((k) => !isKey(k));
    if (!keys.length || bad.length) throw new Error(`usage: tg dev key <KEY>... (keys: ${KEYS.join(", ")})${bad.length ? `; unknown: ${bad.join(", ")}` : ""}`);
    return withGoggles(a, async ({ dev }) => {
      await pressKeys(dev, keys as KeyName[], { holdMs: Number(flagStr(a, "hold") ?? device.key_hold_ms), gapMs: Number(flagStr(a, "gap") ?? 250) });
      const snap = flagStr(a, "snap");
      if (!snap) { out(`pressed ${keys.join(" ")}`, { ok: true, keys }); return 0; }
      await sleep(Number(flagStr(a, "settle") ?? 400));
      const shot = await snapShot(dev, a, 2);
      writeFileSync(snap, png(shot.w, shot.h, shot.rgba));
      out(`pressed ${keys.join(" ")}; ${snap}`, { ok: true, keys, file: snap, w: shot.w, h: shot.h });
      return 0;
    });
  },
});

register("doctor", {
  summary: "read-only check of this machine's tools (what is missing, how to get it) and of the goggles",
  usage: "tg doctor [--adb] [--bundle=zip|--pr=<n>]",
  run: reading(async (a, out) => {
    const checks: { name: string; ok: boolean; detail: string }[] = [];
    const add = (name: string, ok: boolean, detail: string) => checks.push({ name, ok, detail });
    const has = (c: string, arg = "--version") => spawnSync(c, [arg], { encoding: "utf8" }).status === 0;
    add("node >= 24", Number(process.versions.node.split(".")[0]) >= 24, `${process.versions.node}${Number(process.versions.node.split(".")[0]) >= 24 ? "" : " — https://nodejs.org"}`);
    const depsOk = INSTALLED || existsSync(join(ROOT, "node_modules/fflate"));
    add("dependencies", depsOk, depsOk ? "installed" : "pnpm install");
    add("adb", adbAvailable(), adbAvailable() ? "found" : "Android platform-tools: https://developer.android.com/tools/releases/platform-tools");
    add("ndk", !!findNdk(), findNdk() ?? ndkMissing());
    add("gh", has("gh"), has("gh") ? "found" : "only for --pr, tg web without an NDK in a checkout: https://cli.github.com");
    // the host tests: all of them natively on Linux with a C compiler, else in a container
    const native = nativeComplete(), rt = native ? null : containerRuntime();
    add("tests", native || !!rt, native ? "Linux with a C compiler: tg dev test runs every test here"
      : rt ? `${rt}: tg dev test runs them in host/dev/Dockerfile's container`
      : `only for tg dev test: ${noRuntimeReason()} (until then, what needs Linux and a C compiler is skipped)`);
    if (process.platform === "win32") {
      const iface = DUML_PORTS[0].iface;
      const duml = windowsDrivers(device.usb.vid, device.usb.pid).find((d) => d.iface === iface);
      if (duml) add("usb driver", /^winusb$/i.test(duml.service), /^winusb$/i.test(duml.service)
        ? `DUML interface ${iface}: WinUSB`
        : `DUML interface ${iface}: ${duml.service || "none"}; tg adb and the browser need WinUSB (Zadig, see docs/dev.md)`);
    }
    // a USB link interface first, else ADB with the host's server
    const conn = await linked(a, { forceAdb: a.flags.has("pr") || a.flags.has("bundle") })
      .catch((e: Error) => { add("goggles", false, e.message); return null; });
    if (conn) {
      const { g, firmware: fwOf } = conn;
      try {
        add("goggles", true, g.via === "usb" ? "USB link" : "ADB control link");
        const t = await g.link.status().then((r) => fromLink(r.tgdStatus!), (e: Error) => { add("control protocol", false, e.message); return null; });
        const s = t && (t.installed || t.index_error) ? t : t ? null : undefined;
        const fw = fwOf(t);
        add("firmware", fw.status === "supported", `${fw.version ?? "unknown"} (${fw.platform}, ${fw.status}${fw.latest ? `; latest ${fw.latest}` : ""})`);
        add("selinux", true, installsEnforcing(fw) ? "enforcing (these goggles install and run the mods that way)" : "permissive");
        if (t) add("/vendor read-only", t.vendor_ro === true, t.vendor_ro === null ? "?" : t.vendor_ro ? "ro" : "rw");
        await g.link.diskUsage().then((mounts) => {
          const df = ["/vendor", "/data"].map((p) => mounts.find((m) => m.path === p)).filter((m) => !!m)
            .map((m) => `${m.device} ${m.totalKb} ${m.usedKb} ${m.availKb} ${m.totalKb ? Math.ceil(m.usedKb * 100 / m.totalKb) : 0}% ${m.path}`);
          add("free space", true, df.join(" "));
        }, (e: Error) => add("free space", false, e.message));
        if (s !== undefined) {
          add("tinkerglass", true, s ? `${s.version}${s.ram ? " (RAM try)" : ""} ${isHealthy(s) ? "healthy" : s.session.running ? "starting" : "not running"}` : "not installed");
          if (s) add("directories", !s.tree, s.tree ?? "all present, modes and labels as in the contract");
        }
        if (t) add("stock UI service", t.stock_ui === "running" || t.session.running, `init.svc.dji_glasses=${t.stock_ui || "?"}${t.session.running ? " (session running)" : ""}`);
      } finally {
        await g.link.close().catch(() => {});
      }
    }
    out(checks.map((c) => `${c.ok ? "ok  " : "WARN"} ${c.name.padEnd(18)} ${c.detail}`).join("\n"), { ok: checks.every((c) => c.ok), checks });
    return 0;
  }),
});

register("network", {
  summary: "show or change the Network mod's hotspot or join settings; passwords show only with --show-psk. the More → tinkerglass → Mods → Network switch turns the link on and off; More → tinkerglass → Mods → Screen Cast streams over it while it is up (tg screencast --discover)",
  usage: NETWORK_USAGE,
  run: reading(async (a, out) => {
    const show = shows(a, "show-psk");
    const r = await config(a, out, "network", toConfig(networkChanges(a.flags, a.pos)));
    const n = installedNetwork(r.config);
    out(networkText(n, show), { ok: true, network: networkJson(n, show), reload: r.reload });
    return 0;
  }),
});

register("screencast", {
  summary: "watch the goggles' H.264 liveview (drone video + OSD) or the drone's own picture (raw NV12) here (Screen Cast mod, over USB or the network)",
  usage: "tg screencast [--serial=S | --host=HOST[:PORT] | --discover [--discovery-port=PORT]] [--source=liveview|drone] [--scale=1|2|4] [--fps=1..30] [--out=FILE | --stdout | --tcp[=PORT]]\n       tg screencast --serve [--serial=S]   start the goggles' bridge on the Network link (needs it up; no USB fallback), then watch with --discover\n       tg screencast --stop [--serial=S]    stop the running bridge",
  run: (a, out) => stdoutErrors(a, async () => {
    if (a.flags.has("serve") || a.flags.has("stop")) {
      const serve = shows(a, "serve"), stop = shows(a, "stop");
      if (serve === stop) throw new Error(serve ? "use --serve or --stop, not both" : "--serve and --stop take no value");
      const which = serve ? "serve" : "stop";
      for (const k of a.flags.keys()) if (!["serve", "stop", "adb", "serial", "json"].includes(k)) throw new Error(`--${which} takes only --adb/--serial (got --${k})`);
      if (a.pos.length) throw new Error(`unexpected screencast argument: ${a.pos[0]}`);
      return withGoggles(a, async ({ dev }) => {
        if (which === "serve") {
          const line = await serveNetwork(dev, progress(a, out));
          out(line, { ok: true, serving: true });
        } else {
          const was = await stopServing(dev);
          out(was ? "stopped the Screen Cast bridge" : "no Screen Cast bridge was running", { ok: true, stopped: was });
        }
        return 0;
      });
    }
    // a flag that takes a value must have one: `--fps` alone is an error, not the default
    for (const k of ["source", "scale", "fps", "out", "serial"])
      if (a.flags.has(k) && typeof a.flags.get(k) !== "string") throw new Error(`--${k} needs a value (--${k}=…)`);
    const num = (k: string, ok: (n: number) => boolean, what: string) => {
      const v = flagStr(a, k);
      if (v === undefined) return undefined;
      const n = Number(v);
      if (!Number.isInteger(n) || !ok(n)) throw new Error(`--${k} must be ${what}`);
      return n;
    };
    const scale = num("scale", (n) => device.limits.screencap_scales.includes(n), device.limits.screencap_scales.join(", ")) as 1 | 2 | 4 | undefined;
    const fps = num("fps", (n) => n >= 1 && n <= device.limits.screencast_fps_max, `1..${device.limits.screencast_fps_max}`);
    // the liveview unless a drone option (size, rate) asks for the drone's picture
    const source = flagStr(a, "source") ?? (scale !== undefined || fps !== undefined ? "drone" : "liveview");
    if (source !== "liveview" && source !== "drone") throw new Error("--source must be liveview or drone");
    if (source === "liveview" && (scale !== undefined || fps !== undefined))
      throw new Error("--source=liveview is H.264 at the size and rate the goggles encode it: no --scale or --fps");
    const format = source === "drone" ? "nv12" : "h264";
    const host = flagStr(a, "host");
    const discover = a.flags.has("discover");
    if (a.flags.has("host") && !host) throw new Error("--host needs HOST or HOST:PORT");
    if (host && discover) throw new Error("use --host or --discover, not both");
    const discoveryPort = num("discovery-port", (n) => n >= 1 && n <= 65535, "a port (1..65535)");
    if (a.flags.has("discovery-port") && (discoveryPort === undefined || !discover)) throw new Error("--discovery-port=PORT goes with --discover");
    const networked = !!host || discover;
    if (networked && serial(a)) throw new Error("--serial selects a USB device; use it without --host or --discover");
    if (a.pos.length) throw new Error(`unexpected screencast argument: ${a.pos[0]}`);
    if (networked && format === "nv12" && scale !== undefined && scale !== 4) throw new Error("NV12 over the network needs --scale=4");
    const castScale = networked && format === "nv12" ? 4 : scale;
    const tcp = a.flags.get("tcp");
    const port = typeof tcp === "string" ? num("tcp", (n) => n >= 1 && n <= 65535, "a port (1..65535)") : undefined;
    const file = flagStr(a, "out");
    const sink = tcp !== undefined ? "tcp" : file ? "file" : a.flags.has("stdout") ? "stdout" : "ffplay";
    // with --stdout the frames own stdout: say everything else on stderr
    const log = sink === "stdout" ? (s: string) => void process.stderr.write(`${s}\n`) : progress(a, out);
    const why = await screencast({ want: { format, scale: castScale, fps }, sink, file, port, serial: serial(a), host, discover, discoveryPort, log });
    if (sink === "stdout") log(`screen cast ended: ${why}`);
    else out(`screen cast ended: ${why}`, { ok: true, ended: why });
    return 0;
  }),
});

/** With --stdout the frames own stdout: errors (bad flags, no goggles, a broken sink) go to stderr. */
async function stdoutErrors(a: Args, run: () => Promise<number>): Promise<number> {
  if (!a.flags.has("stdout") || a.flags.has("tcp") || flagStr(a, "out")) return run();
  try { return await run(); }
  catch (e) { process.stderr.write(`error: ${e instanceof Error ? e.message : String(e)}\n`); return 1; }
}

register("adb", {
  summary: "enable root ADB over USB (DUML); --scan: also try unknown cmd_ids (risky)",
  usage: "tg adb [--serial=S] [--scan] [--yes]",
  run: async (a, out) => {
    const ser = serial(a) ?? process.env.ANDROID_SERIAL;
    let usbMod: UsbModule;
    try {
      usbMod = (await import("usb")) as unknown as UsbModule;
    } catch {
      throw new Error("the 'usb' package is not installed (pnpm install; it needs libusb on Linux)");
    }
    const { enableAdb } = await import("../../core/src/usb.ts");
    const usb = new usbMod.WebUSB({ allowAllDevices: true });
    const d = pickGoggles(await usb.getDevices(), ser);
    if (!d) throw new Error(unopenedReason(usbMod));
    const r = await enableAdb(usb, {
      log: progress(a, out),
      pick: async () => d,
      allowScan: a.flags.has("scan"),
      confirmFirmware: async (fw) => {
        if (fw.status === "supported") return true;
        out(`firmware ${fw.version ?? "unknown"} is not supported${fw.latest ? ` (latest supported: ${fw.latest})` : ` on ${fw.platform}`}`);
        return a.flags.has("yes");
      },
    });
    // wait until the goggles are back in ADB mode
    let up = false, last: Error | null = null;
    for (let i = 0; i < 20 && !up; i++) {
      try { await connectDevice(ser, r.alreadyEnabled ? undefined : r.firmware.platform); up = true; } catch (e) { last = e as Error; await sleep(1000); }
    }
    if (!up) throw new Error(`ADB did not come up${last ? `: ${last.message}` : " (adb devices)"}`);
    out(r.alreadyEnabled ? "ADB already enabled" : `ADB enabled; firmware ${r.firmware.version}`, { ok: true, ...r });
    return 0;
  },
});

interface UsbModule {
  WebUSB: new (o: { allowAllDevices: boolean }) => USB;
  getDeviceList(): { deviceDescriptor: { idVendor: number; idProduct: number }; open(): void; close(): void }[];
}

/**
 * The WebUSB layer of the `usb` package skips devices it cannot open. Tell a
 * missing device apart from one it could not open (Windows: wrong driver).
 */
function unopenedReason(usbMod: UsbModule): string {
  const raw = usbMod.getDeviceList().find((x) => x.deviceDescriptor.idVendor === device.usb.vid);
  if (!raw) return "no DJI device on USB (check the cable and that the goggles are switched on)";
  let err = "unknown error";
  try { raw.open(); raw.close(); } catch (e) { err = (e as Error).message; }
  const iface = DUML_PORTS[0].iface;
  return explainUnopenable(device.usb.vid, raw.deviceDescriptor.idProduct, iface, err);
}

/** Install a pull request's CI bundle (push/install --pr=<n>; needs gh). */
async function withPrBundle(a: Args, out: Out, pr: string, run: () => Promise<number>): Promise<number> {
  if (!/^\d+$/.test(pr)) throw new Error("--pr needs a pull request number");
  const repo = ghRepo(a);
  const sha = execFileSync("gh", ["pr", "view", pr, ...repo, "--json", "headRefOid", "-q", ".headRefOid"]).toString().trim();
  out(`PR #${pr} (${sha.slice(0, 8)}): downloading its CI bundle…`);
  // goggles on the USB link only: the Goggles 3, which have one
  const platform = await connectDevice(serial(a)).then((d) => d.firmware.platform, () => targetPlatform());
  const zip = ciBundle(sha, repo, platform);
  try {
    a.flags.delete("pr");
    a.flags.set("bundle", zip);
    return await run();
  } finally {
    rmSync(dirname(zip), { recursive: true, force: true });
  }
}
