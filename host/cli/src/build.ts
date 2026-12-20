// tg dev build — compile the runtime, core modules and mods with the Android NDK
// and write the bundle (out/tinkerglass-<version>.zip). Every ELF is checked for
// allowed dependencies; the total code size is checked against the budget.
import { execFileSync } from "node:child_process";
import { copyFileSync, existsSync, globSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { homedir } from "node:os";
import { basename, dirname, join, relative, resolve } from "node:path";
import { BUNDLE_SCHEMA, readBundle, sha256Hex, writeBundle, type BundleMeta, type BundleMod, type FileEntry, type Label } from "../../core/src/bundle.ts";
import { composeLocalMods, type LocalModRelease } from "../../core/src/mod/compose.ts";
import { dirName, isAlpha, isCore, modRoot, preloadPath, requiredIds, validateManifest, type BuildUnit, type Manifest } from "../../core/src/mod/manifest.ts";
import { MOD_RELEASE_ASSET, readModRelease, writeModRelease, type ModReleaseMeta, type PanelFile } from "../../core/src/mod/release.ts";
import device from "../../../contract/device.json" with { type: "json" };
import { gen, genMod, MOD_CONTRACT } from "./gen.ts";
import { checkModProtos, protoStatus } from "./genproto.ts";
import { allSettledOrThrow, exec, ObjCache, toolchainId } from "./objcache.ts";

const API = 28;
const ALLOWED_NEEDED = new Set(["libc.so", "libdl.so", "libm.so", "liblog.so"]);
// code and assets on /vendor per version; tgd keeps the previous one too. fw 01.00.1600 has about
// 84 MB free there, the bundled OSD font atlases are about 0.7 MB of this. The Chinese fork also
// ships tg_ui's CJK glyph atlases (about 1.9 MB for the first plugin batch). Keep a guard: a full
// English build used 3 MiB, the complete Chinese first batch is about 4 MB of code and assets.
const BUDGET_BYTES = 6 * 1024 * 1024;

export interface BuildResult {
  version: string;
  zip: string;
  bytes: number;
  files: FileEntry[];
  mods: string[];
  warnings: string[];
}

/** boot.rc repeats the contract's USB mode values (an rc file cannot include); fail the build on drift. */
export function checkBootRc(rc: string): void {
  const u = device.usb;
  const want = [
    ...[...Object.values(u.functions), ...Object.values(u.placeholders)].flatMap((f) => [`functions/ffs.${f} `, `mount functionfs ${f} /dev/usb-ffs/${f} `]),
    `on property:sys.usb.config=${u.config_mode}\n`, `setprop dji.tinkerglass.usb_layout ${u.config_mode}\n`, `setprop dji.tinkerglass.pong ${u.config_mode}\n`, `configuration "${u.config_mode}"`, `bcdDevice ${u.mode_bcd}`, `${device.paths.current}/${device.files.usbd}`,
  ];
  const missing = want.filter((w) => !rc.includes(w));
  if (missing.length) throw new Error(`device/runtime/boot/boot.rc does not match contract usb.*: missing ${missing.map((m) => JSON.stringify(m.trim())).join(", ")}`);
}

/** What to do without an NDK, for tg dev build and tg doctor. */
export function ndkMissing(): string {
  const where = process.platform === "win32" ? String.raw`%LOCALAPPDATA%\Android\Sdk\ndk\<version>` : process.platform === "darwin" ? "~/Library/Android/sdk/ndk/<version>" : "~/Android/Sdk/ndk/<version>";
  return "the Android NDK (r25 or newer) is not installed; it is only needed to compile the code that runs on the goggles. " +
    "Install it with Android Studio (SDK Manager → NDK) or sdkmanager 'ndk;27.1.12297006', or download it from " +
    "https://developer.android.com/ndk/downloads and unpack it to " + where + " (or set ANDROID_NDK_HOME). " +
    "Without it: tg web and tg dev push --pr=<n> use the bundle CI built (needs gh).";
}

export function findNdk(): string | null {
  const cands = [process.env.ANDROID_NDK_HOME, process.env.ANDROID_NDK_LATEST_HOME, process.env.ANDROID_NDK_ROOT];
  for (const c of cands) if (c && existsSync(c)) return c;
  const bases = [join(homedir(), "Android/Sdk/ndk"), join(homedir(), "Library/Android/sdk/ndk")];
  if (process.env.LOCALAPPDATA) bases.push(join(process.env.LOCALAPPDATA, "Android/Sdk/ndk"));   // Windows
  for (const base of bases) {
    if (!existsSync(base)) continue;
    const vs = readdirSync(base).filter((v) => /^\d+\./.test(v)).sort((a, b) =>
      a.localeCompare(b, undefined, { numeric: true }));
    for (let i = vs.length - 1; i >= 0; i--) if (Number.parseInt(vs[i], 10) >= 25) return join(base, vs[i]);
  }
  return null;
}

/** The NDK's clang with an explicit target (what its aarch64-linux-android<API>-clang wrapper does;
 * the wrapper is a .cmd on Windows, which Node won't run without a shell). */
function toolchain(ndk: string) {
  const host = { darwin: "darwin-x86_64", win32: "windows-x86_64" }[process.platform as string] ?? "linux-x86_64";
  const bin = join(ndk, "toolchains/llvm/prebuilt", host, "bin");
  const exe = process.platform === "win32" ? ".exe" : "";
  return { cc: join(bin, `clang${exe}`), target: `--target=aarch64-linux-android${API}`,
    strip: join(bin, `llvm-strip${exe}`), readelf: join(bin, `llvm-readelf${exe}`),
    lld: join(bin, `ld.lld${exe}`), objcopy: join(bin, `llvm-objcopy${exe}`) };
}

/** Run a build tool synchronously; its output goes into the error only when it fails. */
export function run(cmd: string, args: string[]): void {
  try {
    execFileSync(cmd, args, { stdio: ["ignore", "pipe", "pipe"] });
  } catch (e) {
    const err = e as { stderr?: Buffer; stdout?: Buffer };
    throw new Error(`${basename(cmd)} failed:\n${err.stderr?.toString() ?? ""}${err.stdout?.toString() ?? ""}`);
  }
}

function expand(base: string, globs: string[]): string[] {
  const out: string[] = [];
  for (const g of globs) {
    const hits = globSync(g, { cwd: base }).map((p) => join(base, p)).sort();
    if (!hits.length) throw new Error(`no files match ${g} in ${relative(process.cwd(), base)}`);
    out.push(...hits);
  }
  return out;
}

export function readModImages(dir: string, manifest: Manifest): Map<string, Uint8Array> {
  const images = new Map<string, Uint8Array>();
  let total = 0;
  for (const path of manifest.images ?? []) {
    const file = join(dir, path);
    const size = statSync(file).size;
    if ((total += size) > device.limits.ram_bytes) throw new Error(`${manifest.id}: images exceed release limits`);
    images.set(path, new Uint8Array(readFileSync(file)));
  }
  return images;
}

function gitRev(root: string): string | undefined {
  try {
    return execFileSync("git", ["-C", root, "rev-parse", "--short", "HEAD"]).toString().trim();
  } catch {
    return undefined;
  }
}

export function discoverMods(root: string): { dir: string; manifest: Manifest }[] {
  const dirs = globSync("device/core/*/mod.json", { cwd: root }).sort();
  return dirs.map((p) => {
    const file = join(root, p);
    const manifest = validateManifest(JSON.parse(readFileSync(file, "utf8")), p);
    if (!isCore(manifest.id)) throw new Error(`${p}: device/core only permits core modules`);
    return { dir: dirname(file), manifest };
  });
}

/** The mods a bundle carries: alpha ones only when asked for (--experimental, or
 * --only naming the mod), and --only leaves out every optional mod it does not name. What a
 * carried mod requires comes with it, or the bundle could not be installed. */
export function modsForBuild<T extends { manifest: Manifest }>(
  mods: T[],
  opts: { only?: string[]; experimental?: boolean; localIds?: string[] } = {},
): T[] {
  const byId = new Map(mods.map((m) => [m.manifest.id, m.manifest]));
  const carried = new Set( mods.filter(({ manifest }) =>
    (isCore(manifest.id) || !isAlpha(manifest) || !!opts.experimental ||
      !!opts.only?.includes(manifest.id) || !!opts.localIds?.includes(manifest.id)) &&
    (!opts.only || isCore(manifest.id) || opts.only.includes(manifest.id))).map((m) => m.manifest.id));
  const add = (id: string) => {
    const m = byId.get(id);
    for (const r of m ? requiredIds(m) : []) if (!carried.has(r)) { carried.add(r); add(r); }
  };
  for (const id of [...carried]) add(id);
  return mods.filter((m) => carried.has(m.manifest.id));
}

function modDirsAt(paths: string[], allowEmpty = false): string[] {
  return paths.flatMap((path) => {
    const dir = resolve(path);
    if (existsSync(join(dir, "mod.json"))) return [dir];
    const children = readdirSync(dir, { withFileTypes: true })
      .filter((entry) => entry.isDirectory() || entry.isSymbolicLink())
      .map((entry) => join(dir, entry.name))
      .filter((child) => existsSync(join(child, "mod.json"))).sort();
    if (!children.length && !allowEmpty)
      throw new Error(`${dir}: no mod.json found in this directory or its immediate subdirectories`);
    return children;
  });
}

export function localBuildModDirs(root: string): string[] {
  const dir = join(root, "mods-external");
  if (!existsSync(dir)) return [];
  return modDirsAt([dir], true);
}

export function trackedBuildModDirs(root: string): string[] {
  const dir = join(root, "mods");
  if (!existsSync(dir)) return [];
  return modDirsAt([dir], true);
}

export function selectBuildMods(
  root: string, opts: { only?: string[]; experimental?: boolean; externalMod?: string; coreOnly?: boolean },
): { dir: string; manifest: Manifest }[] {
  if (opts.coreOnly && (opts.only || opts.externalMod))
    throw new Error("--core-only cannot be combined with --only or an explicit mod");
  const discovered = discoverMods(root);
  const readMods = (dirs: string[], kind: string) => {
    const ids = new Set<string>();
    return dirs.map((dir) => {
      const manifest = validateManifest(JSON.parse(readFileSync(join(dir, "mod.json"), "utf8")), dir);
      if (manifest.schema !== 3) throw new Error(`${dir}: ${kind} mods require manifest schema 3`);
      if (ids.has(manifest.id)) throw new Error(`duplicate ${kind} mod id ${manifest.id}`);
      ids.add(manifest.id);
      return { dir, manifest };
    });
  };
  if (opts.coreOnly) return discovered;
  const tracked = opts.externalMod ? [] : readMods(trackedBuildModDirs(root), "tracked");
  const local = readMods(opts.externalMod ? modDirsAt([opts.externalMod]) : localBuildModDirs(root), "local");
  const overrides = new Set(local.map(({ manifest }) => manifest.id));
  const mods = [...tracked.filter(({ manifest }) => !overrides.has(manifest.id)), ...local];
  return modsForBuild([...discovered, ...mods], { ...opts, localIds: local.map(({ manifest }) => manifest.id) });
}

/** The version a build gets: package.json's plus a suffix, so no build shares a version with a
 * release or another build. TG_VERSION_SUFFIX: unset → `dev-<commit>` (plain without git),
 * `none` → no suffix (release and site workflows), else that suffix (CI: `pr-<n>-<commit>`). */
export function buildVersion(root: string): string {
  const base = (JSON.parse(readFileSync(join(root, "package.json"), "utf8")) as { version: string }).version;
  const env = process.env.TG_VERSION_SUFFIX?.trim();
  if (env === "none") return base;
  const rev = env ? undefined : gitRev(root);
  const suffix = env || (rev && `dev-${rev}`);
  if (!suffix) return base;
  if (!/^[a-z0-9][a-z0-9.-]{0,39}$/.test(suffix)) throw new Error(`TG_VERSION_SUFFIX ${JSON.stringify(suffix)}: only a-z, 0-9, "." and "-", at most 40`);
  return `${base}-${suffix}`;
}

export async function build(
  root: string,
  opts: { out?: string; only?: string[]; experimental?: boolean; noCache?: boolean; externalMod?: string; coreOnly?: boolean; includeLocalReleases?: boolean; log?: (s: string) => void } = {},
): Promise<BuildResult> {
  const log = opts.log ?? (() => {});
  const mods = selectBuildMods(root, opts);
  // Generated contract header and platform protobuf code must be current.
  for (const g of gen(root, false)) if (g.changed) log(`updated ${g.path}`);
  const proto = protoStatus(root);
  if (!proto.current) throw new Error(`${proto.problem}: run ./tg dev proto`);
  for (const mod of mods) checkModProtos(mod.dir, mod.manifest.build?.protos);
  for (const mod of mods) for (const g of genMod(mod.dir, mod.manifest.id, false)) if (g.changed) log(`updated ${g.path}`);
  const ndk = findNdk();
  if (!ndk) throw new Error(ndkMissing());
  const tc = toolchain(ndk);
  const version = buildVersion(root);
  const out = opts.out ?? join(root, "out");
  mkdirSync(out, { recursive: true });
  const buildDir = mkdtempSync(join(out, ".tinkerglass-build-"));
  try {
  const stage = join(buildDir, "files");
  const objs = join(buildDir, "tmp");
  mkdirSync(stage, { recursive: true });
  mkdirSync(objs, { recursive: true });

  const sdk = join(root, "device/sdk");
  const common = join(root, "device/runtime/common");
  const COMMON = ["-O2", "-g0", "-Wall", "-Wextra", "-Wno-unused-parameter", "-std=gnu11", "-ffunction-sections",
    "-fdata-sections", "-fstack-protector-strong", "-D_FORTIFY_SOURCE=2", `-DTG_BUILD_VERSION="${version}"`, "-DTG_I18N_ZH=1", "-I", sdk, "-I", common];
  const LD = ["-Wl,--gc-sections", "-Wl,-z,max-page-size=4096", "-Wl,--build-id=none", "-Wl,-z,relro,-z,now"];
  const warnings: string[] = [];
  const files = new Map<string, { local: string; mode: "0755" | "0644"; label: Label }>();

  // --no-cache (release builds): objects in the build's own temp dir, nothing from earlier builds
  const cache = opts.noCache
    ? new ObjCache(join(objs, "obj"), { cc: tc.cc, reuse: false })
    : new ObjCache(join(out, "cache/obj"), { cc: tc.cc, salt: toolchainId(tc.cc, [join(ndk, "source.properties")]), fixed: ndk });
  const jobs: Promise<string>[] = [];
  const lines: (string | Promise<string>)[] = [];
  const say = (s: string) => lines.push(s);
  const compile = (kind: "exe" | "lib", relOut: string, srcs: string[], unit: Partial<BuildUnit> = {}) => {
    const dst = join(stage, relOut);
    mkdirSync(dirname(dst), { recursive: true });
    const flags = [tc.target, ...COMMON, ...(unit.cflags ?? []), ...(kind === "lib" ? ["-fPIC", "-fvisibility=hidden"] : ["-fPIE"])];
    const extra = kind === "lib" ? ["-shared", "-fPIC", "-fvisibility=hidden", `-Wl,-soname,${basename(relOut)}`] : ["-fPIE", "-pie"];
    files.set(relOut, { local: dst, mode: kind === "exe" ? "0755" : "0644", label: kind === "exe" ? "exec" : "lib" });
    jobs.push((async () => {
      const objects = await allSettledOrThrow(srcs.map((s) => cache.object(s, flags)));
      await cache.run(async () => {
        await exec(tc.cc, [tc.target, ...COMMON, ...(unit.cflags ?? []), ...extra, ...LD, "-Qunused-arguments", "-o", dst, "-x", "none", ...objects, ...(unit.libs ?? []).map((l) => `-l${l}`)]);
        await exec(tc.strip, [kind === "lib" ? "--strip-unneeded" : "--strip-all", dst]);
      });
      const dyn = execFileSync(tc.readelf, ["-d", dst]).toString();
      for (const m of dyn.matchAll(/\(NEEDED\)\s+Shared library: \[([^\]]+)\]/g))
        if (!ALLOWED_NEEDED.has(m[1])) throw new Error(`${relOut} needs ${m[1]}, which is not allowed`);
      if (/TEXTREL/.test(dyn)) throw new Error(`${relOut} has text relocations`);
      return `  ${relOut} (${statSync(dst).size} bytes)`;
    })());
    jobs[jobs.length - 1].catch(() => {});   // reported after allSettled below
    lines.push(jobs[jobs.length - 1]);
  };

  // runtime
  say("runtime");
  compile("exe", device.files.tgd, [...expand(join(root, "device/runtime/tgd"), ["*.c"]), join(common, "tgc.c")], { libs: ["dl"] });
  compile("lib", device.files.loader, [join(root, "device/runtime/loader/loader.c"), join(common, "tgc.c")], { libs: ["dl"] });
  compile("exe", device.files.usbd, [join(root, "device/runtime/usbd/usbd.c"), join(common, "tgc.c")]);
  const rcRel = device.files.boot_rc;
  checkBootRc(readFileSync(join(root, "device/runtime/boot/boot.rc"), "utf8"));
  copyFileSync(join(root, "device/runtime/boot/boot.rc"), join(stage, rcRel));
  files.set(rcRel, { local: join(stage, rcRel), mode: "0644", label: "file" });
  // UI toolkit fonts (device/lib/ui, pre-rendered atlases), next to the runtime, with their licence
  for (const f of readdirSync(join(root, "device/lib/ui/font")).filter((n) => n.endsWith(".tgf") || n === "OFL.txt").sort()) {
    const rel = `${device.files.ui_fonts}/${f}`;
    mkdirSync(dirname(join(stage, rel)), { recursive: true });
    copyFileSync(join(root, "device/lib/ui/font", f), join(stage, rel));
    files.set(rel, { local: join(stage, rel), mode: "0644", label: "file" });
  }
  const runtimeFiles = [...files.keys()];
  const contractInclude = (dir: string) => existsSync(join(dir, MOD_CONTRACT)) ? ["-I", join(dir, "gen")] : [];
  /* SDK libraries a program or library can "use" */
  const withLibs = (unit: BuildUnit, srcs: string[], dir: string): [string[], Partial<BuildUnit>] => {
    const cflags = [...(unit.cflags ?? []), ...(unit.include ?? []).flatMap((d) => ["-I", join(dir, d)])];
    const libs = [...(unit.libs ?? [])];
    const all = [...srcs];
    if (unit.use?.includes("ui")) {
      const ui = join(root, "device/lib/ui");
      all.push(join(ui, "ui.c"), join(ui, "draw.c"), join(common, "tgc.c"));
      cflags.push("-I", ui);
      libs.push("dl", "m");
    }
    if (unit.use?.includes("nanopb")) {         // protobuf runtime (device/lib/nanopb, zlib licence)
      const pb = join(root, "device/lib/nanopb");
      all.push(join(pb, "pb_common.c"), join(pb, "pb_encode.c"), join(pb, "pb_decode.c"));
      cflags.push("-I", pb);
    }
    if (unit.use?.includes("usbvideo")) {       // the USB video interface (PC Display, Screen Cast)
      const uv = join(root, "device/lib/usbvideo");
      all.push(join(uv, "usbvideo.c"));
      cflags.push("-I", uv);
    }
    cflags.push(...contractInclude(dir));     // last: a header in gen/ cannot shadow a library's
    return [all, { ...unit, cflags, libs }];
  };

  // core modules and mods
  const modFiles = new Map<string, string[]>();
  for (const { dir, manifest: m } of mods) {
    say(m.id);
    const before = new Set(files.keys());
    const rootRel = modRoot(m.id);
    if (m.build?.preload) {
      const [sources, unit] = withLibs(m.build.preload, expand(dir, m.build.preload.src), dir);
      compile("lib", preloadPath(m.id), sources, { ...unit, libs: ["dl", ...(unit.libs ?? [])] });
    }

    for (const [name, unit] of Object.entries(m.build?.bins ?? {}))
      compile("exe", `${rootRel}/bin/${name}`, ...withLibs(unit, expand(dir, unit.src), dir));
    for (const [name, img] of Object.entries(m.build?.images ?? {})) {
      const rel = `${rootRel}/assets/${name}`, obj = join(objs, `${name}.o`), elf = join(objs, `${name}.elf`);
      mkdirSync(dirname(join(stage, rel)), { recursive: true });
      run(tc.cc, ["--target=armv7em-none-eabi", "-mcpu=cortex-m7", "-mthumb", "-mfloat-abi=soft", "-O2", "-ffreestanding", "-fno-builtin",
        "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-c", "-o", obj, join(dir, img.src)]);
      run(tc.lld, ["-T", join(dir, img.ld), "-o", elf, obj]);       // undefined symbols are errors
      run(tc.objcopy, ["-O", "binary", elf, join(stage, rel)]);
      const size = statSync(join(stage, rel)).size;
      if (size > img.max) throw new Error(`${rel}: ${size} bytes, ${img.max} at most`);
      files.set(rel, { local: join(stage, rel), mode: "0644", label: "file" });
      say(`  ${rel} (${size} bytes)`);
    }
    for (const a of m.assets ? expand(dir, m.assets) : []) {
      const rel = `${rootRel}/assets/${basename(a)}`;
      if (files.has(rel)) throw new Error(`duplicate asset ${rel}`);
      mkdirSync(dirname(join(stage, rel)), { recursive: true });
      copyFileSync(a, join(stage, rel));
      files.set(rel, { local: join(stage, rel), mode: "0644", label: "file" });
    }
    modFiles.set(m.id, [...files.keys()].filter((k) => !before.has(k)));
    if (isCore(m.id) && dirName(m.id) !== basename(dir)) warnings.push(`${m.id} lives in ${basename(dir)}`);
  }

  // every compile finishes before the first failure is reported, so the error is the same each run
  const settled = await Promise.allSettled(jobs);
  const failed = settled.find((r) => r.status === "rejected");
  if (failed) throw failed.reason;
  for (const l of lines) log(await l);
  if (!opts.noCache) cache.prune();
  log(`compiled ${cache.stats.misses} object(s), ${cache.stats.hits} from cache`);

  // entries + bundle
  let data = new Map<string, Uint8Array>();
  const entry = async (p: string): Promise<FileEntry> => {
    const f = files.get(p)!;
    const bytes = new Uint8Array(readFileSync(f.local));
    data.set(p, bytes);
    return { path: p, sha256: await sha256Hex(bytes), size: bytes.length, mode: f.mode, label: f.label };
  };
  let meta: BundleMeta = {
    schema: BUNDLE_SCHEMA,
    name: "tinkerglass",
    version,
    sdk: device.sdk,
    git: gitRev(root),
    built: new Date().toISOString(),
    runtime: { files: await Promise.all(runtimeFiles.map(entry)) },
    mods: [],
  };
  for (const { manifest } of mods) {
    const bm: BundleMod = { manifest, files: await Promise.all((modFiles.get(manifest.id) ?? []).map(entry)) };
    meta.mods.push(bm);
  }
  const total = [...data.values()].reduce((s, b) => s + b.length, 0);
  if (total > BUDGET_BYTES) warnings.push(`code size ${total} bytes exceeds the ${BUDGET_BYTES} byte budget`);
  if (opts.includeLocalReleases !== false) {
    const localMods = mods.filter(({ manifest }) => !isCore(manifest.id));
    if (localMods.length) {
      const releases: LocalModRelease[] = [];
      const nativePaths = new Set<string>();
      for (const { dir, manifest } of localMods) {
        const built = meta.mods.find((m) => m.manifest.id === manifest.id)!;
        const panel = new Map<string, Uint8Array>();
        let panelMeta: ModReleaseMeta["panel"];
        if (manifest.web?.panel) {
          log(`  building ${manifest.id} panel`);
          const { buildPanelHtml } = await import("./panel-build.ts");
          const html = new TextEncoder().encode(await buildPanelHtml(root, dir));
          panel.set("index.html", html);
          panelMeta = { entry: "index.html", files: [{ path: "index.html", size: html.length, sha256: await sha256Hex(html) }] };
        }
        const releaseMeta: ModReleaseMeta = { schema: 1, sdk: device.sdk, manifest, files: built.files,
          ...(panelMeta ? { panel: panelMeta } : {}) };
        const native = new Map(built.files.map((file) => [file.path, data.get(file.path)!]));
        const archive = writeModRelease(releaseMeta, native, panel, readModImages(dir, manifest));
        const release = await readModRelease(archive);
        const canonical = writeModRelease(release.meta, release.files, release.panel, release.images);
        releases.push({ sha256: await sha256Hex(canonical), mod: release });
        for (const file of built.files) nativePaths.add(file.path);
      }
      const base = { source: "local" as const, meta: { ...meta, mods: meta.mods.filter((m) => isCore(m.manifest.id)) },
        files: new Map([...data].filter(([path]) => !nativePaths.has(path))) };
      const composed = await composeLocalMods(base, releases);
      meta = composed.meta;
      data = composed.files;
    }
  }
  const zip = writeBundle(meta, data);
  const zipPath = join(out, `tinkerglass-${version}.zip`);
  writeFileSync(zipPath, zip);
  writeFileSync(join(out, "bundle.json"), JSON.stringify(meta, null, 2) + "\n");
  return {
    version,
    zip: relative(root, zipPath),
    bytes: total,
    files: [...meta.runtime.files, ...meta.mods.flatMap((m) => m.files)],
    mods: meta.mods.map((m) => m.manifest.id),
    warnings,
  };
  } finally { rmSync(buildDir, { recursive: true, force: true }); }
}

/** Build a standalone mod archive from an external checkout and optional prebuilt panel. */
export async function packMod(root: string, dir: string, panelDir?: string, log?: (s: string) => void): Promise<{ zip: string; warnings: string[] }> {
  const modDir = resolve(dir);
  const manifest = validateManifest(JSON.parse(readFileSync(join(modDir, "mod.json"), "utf8")), modDir);
  if (manifest.schema !== 3) throw new Error("standalone mods require manifest schema 3");
  if (!!manifest.web?.panel !== !!panelDir) throw new Error("provide --panel=<built panel directory> exactly when the manifest declares a panel");

  const r = await build(root, { externalMod: modDir, out: join(root, "out", "mod-pack", manifest.id), includeLocalReleases: false, log });
  const bundle = await readBundle(new Uint8Array(readFileSync(join(root, r.zip))), "local");
  const built = bundle.meta.mods.find((m) => m.manifest.id === manifest.id);
  if (!built) throw new Error(`build did not produce ${manifest.id}`);
  const files = new Map(built.files.map((f) => {
    const bytes = bundle.files.get(f.path);
    if (!bytes) throw new Error(`build lacks ${f.path}`);
    return [f.path, bytes];
  }));
  const panel = new Map<string, Uint8Array>();
  const panelFiles: PanelFile[] = [];
  if (panelDir) {
    const base = resolve(panelDir);
    let panelBytes = 0;
    const collect = async (sub = ""): Promise<void> => {
      for (const entry of readdirSync(join(base, sub), { withFileTypes: true }).sort((a, b) => a.name.localeCompare(b.name))) {
        const path = sub ? `${sub}/${entry.name}` : entry.name;
        if (entry.isDirectory()) await collect(path);
        else if (entry.isFile()) {
          panelBytes += statSync(join(base, path)).size;
          if (panelBytes > device.limits.ram_bytes || panelFiles.length >= device.limits.max_files)
            throw new Error("panel exceeds release limits");
          const bytes = new Uint8Array(readFileSync(join(base, path)));
          panel.set(path, bytes);
          panelFiles.push({ path, size: bytes.length, sha256: await sha256Hex(bytes) });
        } else throw new Error(`unsupported panel entry ${path}`);
      }
    };
    await collect();
  }
  const meta: ModReleaseMeta = {
    schema: 1, sdk: device.sdk, manifest, files: built.files,
    ...(panelDir ? { panel: { entry: "index.html", files: panelFiles } } : {}),
  };
  const archive = writeModRelease(meta, files, panel, readModImages(modDir, manifest));
  await readModRelease(archive, manifest.version);
  const path = join(root, "out", MOD_RELEASE_ASSET);
  writeFileSync(path, archive);
  return { zip: relative(root, path), warnings: r.warnings };
}
