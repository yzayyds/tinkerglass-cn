import assert from "node:assert/strict";
import { mkdtempSync, mkdirSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import { tmpDir } from "../../leftovers.ts";
import {
  analyzeOtherModsProbe,
  assertNoOtherMods,
  detectOtherMods,
  OtherModInstalledError,
  type OtherModsProbeInput,
} from "../src/other-mods.ts";
import { FakeGoggles } from "./fake.ts";

function cleanProbe(overrides: Partial<OtherModsProbeInput> = {}): OtherModsProbeInput {
  return {
    vendorRoot: ["build.prop", "connectivity", "cpld.bit", "default.prop", "etc", "firmware", "last_frame", "lib", "lib64", "lost+found", "model", "modem_firmware", "public_key", "ta", "top.bin", "wl_strm"],
    vendorLib64: ["gps.default.so", "libgnssmgt.so", "liblcsagent.so", "liblcscp.so", "liblcsmgt.so", "liblcswbxml2.so", "libnavcore.so", "libsupl.so"],
    vendorLib: ["npidevice"],
    vendorEtcInit: [],
    vendorDefaultProp: "ro.vndk.version=28\nro.vndk.lite=true\nro.dji.build.version=10.00.67.17\n",
    propBootJson: "",
    propInitRc: "",
    knownPaths: [],
    gpsStatus: ["FILE"],
    gpsBytes: new TextEncoder().encode("ELF stock gnss library without any mod strings"),
    cacheCmd: "",
    cacheCmdUnreadable: false,
    procs: ["root 1 0 init", "system 42 1 /system/bin/dji_glasses"],
    ...overrides,
  };
}

test("clean stock Goggles 3 produces zero findings", () => {
  const r = analyzeOtherModsProbe(cleanProbe());
  assert.deepEqual(r.blocking, []);
  assert.deepEqual(r.warnings, []);
  assert.deepEqual(r.unreadable, []);
});

test("tinkerglass Goggles 3 (versioned + trigger) produces zero findings", () => {
  const r = analyzeOtherModsProbe(
    cleanProbe({
      vendorRoot: [...cleanProbe().vendorRoot, "tinkerglass"],
      cacheCmd: "/system/bin/setprop ctl.loadrc /vendor/tinkerglass/boot.rc; /system/bin/setprop dji.x 1; : upgrade_test",
      procs: ["root 1 0 init", "root 99 1 /vendor/tinkerglass/current/bin/tgd boot"],
    }),
  );
  assert.deepEqual(r.blocking, []);
  assert.deepEqual(r.warnings, []);
});

test("tinkerglass Goggles N3 (flat tg_* files + tg-adb.sh + trigger) produces zero findings", () => {
  const r = analyzeOtherModsProbe(
    cleanProbe({
      vendorRoot: [...cleanProbe().vendorRoot, "tg_tgd", "tg_loader.so", "tg_bootstrap.so", "tg_boot.rc", ".tg_tmp1"],
      cacheCmd: "/system/bin/setprop ctl.loadrc /vendor/tg_boot.rc; /system/bin/setprop dji.x 1; : upgrade_test",
    }),
  );
  assert.deepEqual(r.blocking, []);
  assert.deepEqual(r.warnings, []);
});

test("stock DJI upgrade_test saved command is not flagged", () => {
  const r = analyzeOtherModsProbe(
    cleanProbe({ cacheCmd: "upgrade_test --resume-step 2" }),
  );
  assert.deepEqual(r.blocking, []);
});

test("detects natartos directories, init script, state files, and running inject.sh", () => {
  const r = analyzeOtherModsProbe(
    cleanProbe({
      vendorEtcInit: ["persist_adb.rc"],
      knownPaths: [
        "/vendor/natartos",
        "/vendor/custom/extern_bitmap",
        "/vendor/etc/init/persist_adb.rc",
        "/data/.natartos_bootcount",
        "/data/.natartos_status",
        "/data/.natartos_disabled",
      ],
      procs: ["root 200 1 sh /vendor/natartos/inject.sh"],
    }),
  );
  assert.ok(r.blocking.some((f) => f.mod === "natartos" && f.path === "/vendor/natartos"));
  assert.ok(r.blocking.some((f) => f.mod === "natartos" && f.path === "/vendor/etc/init/persist_adb.rc"));
  assert.ok(r.blocking.some((f) => f.mod === "natartos" && f.path === "/data/.natartos_bootcount"));
  assert.ok(r.blocking.some((f) => f.mod === "natartos" && f.kind === "process"));
  // persist_adb.rc is deduplicated
  assert.equal(r.blocking.filter((f) => f.path === "/vendor/etc/init/persist_adb.rc").length, 1);
});

test("detects helmi-mod files, process, and foreign boot trigger", () => {
  const r = analyzeOtherModsProbe(
    cleanProbe({
      vendorRoot: [...cleanProbe().vendorRoot, "helmi_hook.so"],
      knownPaths: ["/data/helmi", "/data/helmi/current"],
      cacheCmd: "sh /data/helmi/boot.sh; : upgrade_test",
      procs: ["root 300 1 /data/helmi/bin/helmid"],
    }),
  );
  assert.ok(r.blocking.some((f) => f.mod === "helmi-mod" && f.path === "/data/helmi/current"));
  assert.ok(r.blocking.some((f) => f.mod === "helmi-mod" && f.path === "/vendor/helmi_hook.so"));
  assert.ok(r.blocking.some((f) => f.mod === "helmi-mod" && f.kind === "trigger"));
  assert.ok(r.blocking.some((f) => f.mod === "helmi-mod" && f.kind === "process"));
});

test("detects wtfosG3 / ThirdParty default.prop, live props, libs, and deduplicates props", () => {
  const r = analyzeOtherModsProbe(
    cleanProbe({
      vendorDefaultProp: "ro.vndk.version=28\nro.boot.json=/vendor/lib64/thirdparty-gui.json\n# ro.boot.init_rc=/ignored\n",
      propBootJson: "/vendor/lib64/thirdparty-gui.json",
      propInitRc: "/vendor/custom.rc",
      vendorLib64: [...cleanProbe().vendorLib64, "thirdparty-gui.json", "libthirdparty-gui-boot.so"],
      procs: ["root 400 1 /data/thirdparty/pluginloaderd"],
    }),
  );
  assert.equal(r.blocking.filter((f) => f.detail.includes("ro.boot.json")).length, 1, "deduplicated against default.prop");
  assert.ok(r.blocking.some((f) => f.path === "prop:ro.boot.init_rc"));
  assert.ok(r.blocking.some((f) => f.path === "/vendor/lib64/thirdparty-gui.json"));
  assert.ok(r.blocking.some((f) => f.path === "/vendor/lib64/libthirdparty-gui-boot.so"));
  assert.ok(r.blocking.some((f) => f.kind === "process" && f.mod === "wtfosG3 / ThirdParty"));
});

test("detects leftover shims in /vendor, /vendor/lib64, /vendor/etc/init, and gps.default.so", () => {
  const r = analyzeOtherModsProbe(
    cleanProbe({
      vendorRoot: [...cleanProbe().vendorRoot, "custom.so"],
      vendorEtcInit: ["custom.rc"],
      vendorLib64: [...cleanProbe().vendorLib64, "gps.default.so.bak", "libfoo_shim.so"],
      gpsStatus: ["SYMLINK"],
    }),
  );
  assert.ok(r.blocking.some((f) => f.path === "/vendor/custom.so" && f.kind === "shim"));
  assert.ok(r.blocking.some((f) => f.path === "/vendor/etc/init/custom.rc" && f.mod === "other mod"));
  assert.ok(r.blocking.some((f) => f.path === "/vendor/lib64/gps.default.so.bak" && f.kind === "shim"));
  assert.ok(r.blocking.some((f) => f.path === "/vendor/lib64/libfoo_shim.so" && f.kind === "shim"));
  assert.ok(r.blocking.some((f) => f.path === "/vendor/lib64/gps.default.so" && f.kind === "shim"));

  const markerReport = analyzeOtherModsProbe(
    cleanProbe({
      gpsStatus: ["FILE"],
      gpsBytes: new TextEncoder().encode("ELF\0LD_PRELOAD=/data/foo.so\0"),
    }),
  );
  assert.ok(markerReport.blocking.some((f) => f.path === "/vendor/lib64/gps.default.so" && f.detail.includes("LD_PRELOAD")));
});

test("boot-adb.sh and old /data/local/tmp files are warnings only", () => {
  const r = analyzeOtherModsProbe(
    cleanProbe({
      knownPaths: ["/data/dji/boot-adb.sh", "/data/local/tmp/eyepiece", "/data/local/tmp/open_log.txt"],
    }),
  );
  assert.deepEqual(r.blocking, []);
  assert.equal(r.warnings.length, 3);
});

test("what other tools' own uninstallers leave behind does not block an install", () => {
  // helmi-mod keeps its settings, natartos its pictures: blocking on them could never be cleared
  const r = analyzeOtherModsProbe(cleanProbe({ knownPaths: ["/data/helmi", "/vendor/custom/extern_bitmap"] }));
  assert.deepEqual(r.blocking, []);
  assert.deepEqual(r.warnings.map((f) => f.path).sort(), ["/data/helmi", "/vendor/custom/extern_bitmap"]);
});

test("unreadable /cache trigger is reported as unreadable without false positives", () => {
  const r = analyzeOtherModsProbe(cleanProbe({ cacheCmdUnreadable: true }));
  assert.deepEqual(r.blocking, []);
  assert.deepEqual(r.unreadable, ["/cache/upgrade_test/UP_INFO_BLK_UP_TEST_SAVED_CMD"]);
});

test("detectOtherMods and assertNoOtherMods work against a real filesystem root", async () => {
  const base = tmpDir("other-mods-");
  try {
    const root = mkdtempSync(join(base, "g-"));
    mkdirSync(join(root, "vendor/lib64"), { recursive: true });
    mkdirSync(join(root, "data"), { recursive: true });
    writeFileSync(join(root, "vendor/lib64/gps.default.so"), "stock binary");
    const fake = new FakeGoggles(root);

    await assertNoOtherMods(fake);

    fake.procs = ["root 400 1 pluginloaderd"];
    const conflict = await detectOtherMods(fake);
    assert.deepEqual(conflict.blocking.map((f) => f.path), ["proc:pluginloaderd"]);
    fake.procs = [];

    mkdirSync(join(root, "data/helmi/releases"), { recursive: true });
    await assert.rejects(
      () => assertNoOtherMods(fake),
      (e: unknown) => e instanceof OtherModInstalledError && /helmi-mod/.test(e.message) && /\/data\/helmi/.test(e.message),
    );

    rmSync(join(root, "data/helmi"), { recursive: true });
    rmSync(join(root, "vendor/lib64/gps.default.so"));
    symlinkSync("/data/evil.so", join(root, "vendor/lib64/gps.default.so"));
    const rep = await detectOtherMods(fake);
    assert.ok(rep.blocking.some((f) => f.path === "/vendor/lib64/gps.default.so" && f.kind === "shim"));
  } finally {
    rmSync(base, { recursive: true, force: true });
  }
});

test("detectOtherMods rejects failed or incomplete probes", async () => {
  const base = {
    label: "stub",
    push: async () => {},
    pull: async () => new Uint8Array(),
  };
  await assert.rejects(
    () => detectOtherMods({ ...base, sh: async () => ({ out: "@@VENDOR_ROOT\n", code: 1 }) }),
    /could not inspect goggles/,
  );
  await assert.rejects(
    () => detectOtherMods({ ...base, sh: async () => ({ out: "@@VENDOR_ROOT\nbuild.prop\n", code: 0 }) }),
    /could not inspect goggles/,
  );
});

test("detectOtherMods inspects oversized gps.default.so prefix via pullStream and flags unreadable pull", async () => {
  const okProbe = {
    out: [
      "@@VENDOR_ROOT",
      "@@VENDOR_LIB64",
      "gps.default.so",
      "@@VENDOR_LIB",
      "@@VENDOR_ETC_INIT",
      "@@VENDOR_DEFAULT_PROP",
      "@@PROP_BOOT_JSON",
      "@@PROP_INIT_RC",
      "@@KNOWN_PATHS",
      "@@GPS_STATUS",
      "FILE",
      "@@CACHE_CMD",
      "@@PROCS",
      "@@END",
    ].join("\n"),
    code: 0,
  };
  const big = new Uint8Array(300 * 1024);
  big.set(new TextEncoder().encode("ELF\0LD_PRELOAD=/data/x.so\0"), 0);
  const streamed = await detectOtherMods({
    label: "stream",
    sh: async () => okProbe,
    push: async () => {},
    pull: async () => { throw new Error("exceeds limit"); },
    pullStream: async (_path, onChunk) => {
      await onChunk(big.subarray(0, 128 * 1024));
      await onChunk(big.subarray(128 * 1024));
    },
  });
  assert.ok(streamed.blocking.some((f) => f.path === "/vendor/lib64/gps.default.so" && f.detail.includes("LD_PRELOAD")));

  const unreadable = await detectOtherMods({
    label: "no-stream",
    sh: async () => okProbe,
    push: async () => {},
    pull: async () => { throw new Error("file exceeds size limit"); },
  });
  assert.deepEqual(unreadable.blocking, []);
  assert.deepEqual(unreadable.unreadable, ["/vendor/lib64/gps.default.so"]);
});
