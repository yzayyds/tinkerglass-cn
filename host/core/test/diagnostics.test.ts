import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { randomBytes } from "node:crypto";
import { createReadStream, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, statSync, symlinkSync, writeFileSync } from "node:fs";
import { join, relative } from "node:path";
import { test } from "node:test";
import { strFromU8, unzipSync } from "fflate";
import { tmpDir } from "../../leftovers.ts";
import { collectDiagnostics, type DiagnosticsSummary } from "../src/diagnostics.ts";
import { FakeGoggles } from "./fake.ts";

function snapshotTree(dir: string, base = dir): Record<string, string> {
  const out: Record<string, string> = {};
  for (const name of readdirSync(dir).sort()) {
    const full = join(dir, name);
    const rel = relative(base, full);
    const st = statSync(full);
    if (st.isDirectory()) Object.assign(out, snapshotTree(full, base));
    else out[rel] = `${st.size}:${st.mtimeMs}`;
  }
  return out;
}

class DiagnosticsFake extends FakeGoggles {
  override async sh(cmd: string) {
    if (cmd.includes("@@GETPROP")) {
      const fakeGetprop = [
        "[ro.product.device]: [e3t_zv902]",
        "[ro.dji.build.version]: [10.00.67.17]",
        "[ro.serialno]: [TEST_SERIAL_123]",
        "[ro.boot.serialno]: [TEST_BOOT_SERIAL]",
        "[ro.boot.wifimac]: [AA:BB:CC:DD:EE:FF]",
        "[init.svc.dji_glasses]: [running]",
      ].join("\n");
      const escaped = `'${fakeGetprop.replace(/'/g, `'\\''`)}'`;
      return super.sh(
        cmd
          .replace("getprop ro.product.device 2>/dev/null || true", "echo e3t_zv902")
          .replace("getprop ro.dji.build.version 2>/dev/null || true", "echo 10.00.67.17")
          .replace("getprop 2>/dev/null || true", `printf '%s\\n' ${escaped}`),
      );
    }
    const r = spawnSync("sh", ["-c", this.map(cmd.replace("$(pidof dji_glasses)", "4242"))], {
      env: this.shellEnv(),
      encoding: "utf8",
      timeout: 30000,
      maxBuffer: 16 << 20,
    });
    return { out: (r.stdout ?? "") + (r.stderr ?? ""), code: r.status ?? -1 };
  }

  override async pullStream(path: string, onChunk: (chunk: Uint8Array) => void | Promise<void>) {
    for await (const chunk of createReadStream(this.root + path, { highWaterMark: 128 * 1024 })) {
      const b = chunk as Buffer;
      await onChunk(new Uint8Array(b.buffer, b.byteOffset, b.byteLength));
    }
  }
}

function populateRoot(root: string): { bigLogBytes: number } {
  mkdirSync(join(root, "vendor/tinkerglass/v0.5.0-abcd1234/manifests"), { recursive: true });
  mkdirSync(join(root, "vendor/lib64"), { recursive: true });
  mkdirSync(join(root, "vendor/etc/init"), { recursive: true });
  mkdirSync(join(root, "data/tinkerglass/log"), { recursive: true });
  mkdirSync(join(root, "data/tinkerglass/state"), { recursive: true });
  mkdirSync(join(root, "data/tinkerglass/config"), { recursive: true });
  mkdirSync(join(root, "data/tinkerglass/run/pcdisplay"), { recursive: true });
  mkdirSync(join(root, "data/helmi/log"), { recursive: true });
  mkdirSync(join(root, "data/helmi/current"), { recursive: true });
  mkdirSync(join(root, "data/tombstones"), { recursive: true });
  mkdirSync(join(root, "blackbox/info"), { recursive: true });
  mkdirSync(join(root, "blackbox/system/crash_log"), { recursive: true });
  mkdirSync(join(root, "blackbox/system/pstore"), { recursive: true });
  mkdirSync(join(root, "blackbox/system/coredump"), { recursive: true });
  mkdirSync(join(root, "blackbox/camera/log"), { recursive: true });
  mkdirSync(join(root, "blackbox/flight0166/sdrs"), { recursive: true });
  mkdirSync(join(root, "blackbox/flight0167/sdrs"), { recursive: true });
  mkdirSync(join(root, "blackbox/flight_record"), { recursive: true });
  mkdirSync(join(root, "cache/upgrade_test"), { recursive: true });

  mkdirSync(join(root, "sys/fs/selinux"), { recursive: true });
  writeFileSync(join(root, "sys/fs/selinux/enforce"), "0");   // as the kernel gives it: no newline

  writeFileSync(join(root, "vendor/default.prop"), "ro.vndk.version=28\n");
  writeFileSync(join(root, "vendor/build.prop"), "ro.vendor.build.id=test\n");
  writeFileSync(join(root, "vendor/lib64/gps.default.so"), "stock");
  writeFileSync(join(root, "vendor/etc/init/persist_adb.rc"), "service persist_adb\n");
  writeFileSync(join(root, "vendor/tinkerglass/boot.rc"), "service tinkerglass_boot\n");
  writeFileSync(join(root, "vendor/tinkerglass/v0.5.0-abcd1234/index"), "version 0.5.0\n");
  writeFileSync(join(root, "vendor/tinkerglass/v0.5.0-abcd1234/manifests/demo.json"), '{"id":"demo"}\n');
  symlinkSync("v0.5.0-abcd1234", join(root, "vendor/tinkerglass/current"));

  writeFileSync(join(root, "data/tinkerglass/log/tinkerglass.log"), "2026-12-21 I tgd[1] ok\n");
  writeFileSync(join(root, "data/tinkerglass/state/armed"), "");
  writeFileSync(join(root, "data/tinkerglass/state/attempts"), "0\n");
  writeFileSync(join(root, "data/tinkerglass/state/last_boot"), "ok\n");
  writeFileSync(join(root, "data/tinkerglass/config/network.conf"), "psk=super-secret-password\n");
  writeFileSync(join(root, "data/tinkerglass/run/pcdisplay/bridge.log"), "bridge started\n");
  writeFileSync(join(root, "data/helmi/log/helmid.log"), "helmid started\n");
  writeFileSync(join(root, "data/tombstones/tombstone_00"), "tombstone data\n");

  writeFileSync(join(root, "blackbox/info/boot_list.json"), '{"boot_list":[]}\n');
  writeFileSync(join(root, "blackbox/system/lk_log_0.log"), "lk boot ok\n");
  writeFileSync(join(root, "blackbox/system/kmsg.log"), "kernel ok\n");
  writeFileSync(join(root, "blackbox/system/pstore/console-ramoops-0"), "ramoops data\n");
  writeFileSync(join(root, "blackbox/system/crash_log/crash1.txt"), "crash detail\n");
  writeFileSync(join(root, "blackbox/system/coredump/core.tar.gz"), "fake-gzip-bytes");
  writeFileSync(join(root, "blackbox/camera/log/cam.log.1"), "cam ok\n");
  writeFileSync(join(root, "blackbox/flight_latest"), "167");
  writeFileSync(join(root, "blackbox/flight0166/sdrs/SDRUART-0166-01.log"), "old flight uart\n");
  writeFileSync(join(root, "blackbox/flight0167/sdrs/SDRUART-0167-01.log"), "sdruart ok\n");
  writeFileSync(join(root, "blackbox/flight0167/sdrs/S2Whole-0167-01.log"), "s2whole radio dump\n");
  writeFileSync(join(root, "blackbox/flight_record/DJIFlightRecord_test.txt"), "flight record\n");

  mkdirSync(join(root, "blackbox/flight0099/diag"), { recursive: true });
  writeFileSync(join(root, "blackbox/flight0099/diag/old.log"), "two flights back\n");
  mkdirSync(join(root, "blackbox/flight0166/diag"), { recursive: true });
  writeFileSync(join(root, "blackbox/flight0166/diag/diag.log"), "before the restart\n");
  mkdirSync(join(root, "proc/4242"), { recursive: true });
  writeFileSync(join(root, "proc/4242/maps"), "7f00-7f01 r-xp 0 0 0 /vendor/tinkerglass/current/lib/loader.so\n");
  mkdirSync(join(root, "config/usb_gadget/g1"), { recursive: true });
  writeFileSync(join(root, "config/usb_gadget/g1/UDC"), "f9100000.usb\n");
  mkdirSync(join(root, "cache/recovery"), { recursive: true });
  writeFileSync(join(root, "cache/recovery/last_log"), "update ok\n");
  writeFileSync(join(root, "cache/upgrade_info"), "info\n");

  // > 4 MiB system.log to confirm streaming mode preserves it completely without truncation
  const bigContent = ("X".repeat(1023) + "\n").repeat(4300) + "TAIL_MARKER\n";
  writeFileSync(join(root, "blackbox/system/system.log"), bigContent);

  writeFileSync(
    join(root, "cache/upgrade_test/UP_INFO_BLK_UP_TEST_SAVED_CMD"),
    "/system/bin/setprop ctl.loadrc /vendor/tinkerglass/boot.rc; /system/bin/setprop dji.x 1; : upgrade_test",
  );
  return { bigLogBytes: bigContent.length };
}

test("collectDiagnostics default mode streams full /blackbox/system without truncation", async () => {
  const base = tmpDir("diagnostics-");
  try {
    const root = mkdtempSync(join(base, "g-"));
    const { bigLogBytes } = populateRoot(root);
    const fake = new DiagnosticsFake(root);
    const before = snapshotTree(root);
    const res = await collectDiagnostics(fake, { client: "test 0.5.0", platform: "linux", host: ["started"] });

    assert.deepEqual(snapshotTree(root), before, "diagnostics must not create or modify any file on the goggles");
    assert.match(res.filename, /^tinkerglass-diagnostics-\d{8}-\d{6}\.zip$/);
    assert.ok(res.zip !== null);
    assert.equal(res.archiveBytes, res.zip.length);

    const entries = unzipSync(res.zip);
    assert.ok(entries["summary.json"]);
    assert.ok(entries["system/props.txt"]);
    assert.ok(entries["system/vendor-default.prop"]);
    assert.ok(entries["system/vendor-build.prop"]);
    assert.ok(entries["listings/vendor.txt"]);
    assert.ok(entries["listings/data-tinkerglass.txt"]);
    assert.ok(entries["listings/data.txt"]);
    assert.ok(entries["listings/blackbox.txt"]);
    assert.ok(entries["listings/cache.txt"]);
    assert.ok(entries["tinkerglass/log/tinkerglass.log"]);
    assert.ok(entries["tinkerglass/config/network.conf"]);
    assert.ok(entries["tinkerglass/run/pcdisplay/bridge.log"]);
    assert.ok(entries["tinkerglass/current/manifests/demo.json"]);
    assert.ok(entries["other-mods/vendor-etc-init/persist_adb.rc"]);
    assert.ok(entries["other-mods/helmi/log/helmid.log"]);
    assert.ok(entries["android/tombstones/tombstone_00"]);
    assert.ok(entries["blackbox/info/boot_list.json"]);
    assert.ok(entries["blackbox/system/lk_log_0.log"]);
    assert.ok(entries["blackbox/system/kmsg.log"]);
    assert.ok(entries["blackbox/system/pstore/console-ramoops-0"]);
    assert.ok(entries["blackbox/system/crash_log/crash1.txt"]);
    assert.ok(entries["blackbox/system/coredump/core.tar.gz"]);
    assert.ok(entries["blackbox/system/system.log"]);
    assert.ok(entries["blackbox/camera/log/cam.log.1"]);
    assert.ok(entries["blackbox/flight-latest/sdrs/SDRUART-0167-01.log"]);

    // Full unfiltered getprop preserved
    const propsText = strFromU8(entries["system/props.txt"]);
    assert.match(propsText, /ro\.product\.device/);
    assert.match(propsText, /TEST_SERIAL_123/);

    // Full >4 MiB system.log with zero truncation
    assert.equal(entries["blackbox/system/system.log"].length, bigLogBytes);
    assert.match(strFromU8(entries["blackbox/system/system.log"]), /TAIL_MARKER\n$/);
    const sysEntry = res.summary.collected.find((c) => c.archivePath === "blackbox/system/system.log");
    assert.equal(sysEntry?.truncated, false);

    // Default mode still skips heavy flight dumps and flight_record
    assert.ok(!Object.keys(entries).some((k) => k.includes("S2Whole")));
    assert.ok(!Object.keys(entries).some((k) => k.includes("DJIFlightRecord")));
    assert.ok(!Object.keys(entries).some((k) => k.endsWith("old.log")), "only the latest and the previous flight");

    // The flight before a restart, the installed files' checksums, DJI's app and the USB state
    assert.equal(strFromU8(entries["blackbox/flight-previous/diag/diag.log"]), "before the restart\n");
    assert.ok(entries["blackbox/flight-previous/sdrs/SDRUART-0166-01.log"]);
    assert.match(strFromU8(entries["tinkerglass/sha256.txt"]), /^[0-9a-f]{64} .*v0\.5\.0-abcd1234\/index$/m);
    assert.match(strFromU8(entries["system/dji_glasses-maps.txt"]), /loader\.so/);
    assert.match(strFromU8(entries["system/usb.txt"]), /\/config\/usb_gadget\/g1\/UDC: f9100000\.usb/);
    assert.equal(strFromU8(entries["system/cache-recovery/last_log"]), "update ok\n");
    assert.ok(entries["system/cache-upgrade_info"]);

    const summary = JSON.parse(strFromU8(entries["summary.json"])) as DiagnosticsSummary;
    assert.equal(summary.diagnostics, 1);
    assert.equal(summary.fullBlackbox, false);
    assert.equal(summary.device.selinux, "Permissive");
    assert.equal(summary.device.platform, "zv902");
    assert.equal(summary.device.firmware, "01.00.1600");
    assert.equal(summary.tinkerglass.installed, true);
    assert.equal(summary.tinkerglass.layout, "versioned");
    assert.equal(summary.tinkerglass.version, "0.5.0");
    assert.equal(summary.tinkerglass.armed, true);
    assert.equal(summary.tinkerglass.bootTrigger, "tinkerglass");
    assert.ok(summary.otherMods.blocking.some((f) => f.mod === "helmi-mod" && f.path === "/data/helmi/current"));

    assert.equal(readFileSync(join(root, "data/tinkerglass/config/network.conf"), "utf8"), "psk=super-secret-password\n");
  } finally {
    rmSync(base, { recursive: true, force: true });
  }
});

test("collectDiagnostics fullBlackbox streams entire /blackbox into sink without buffering zip", async () => {
  const base = tmpDir("diagnostics-full-");
  try {
    const root = mkdtempSync(join(base, "g-"));
    populateRoot(root);

    const chunks: Uint8Array[] = [];
    let closed = false;
    const fake = new DiagnosticsFake(root);
    const res = await collectDiagnostics(fake, {
      client: "test 0.5.0",
      fullBlackbox: true,
      sink: {
        write: (c) => { chunks.push(c); },
        close: () => { closed = true; },
      },
    });

    assert.equal(res.zip, null);
    assert.equal(closed, true);
    const totalLen = chunks.reduce((n, c) => n + c.length, 0);
    assert.equal(res.archiveBytes, totalLen);
    assert.ok(totalLen > 0);

    const merged = new Uint8Array(totalLen);
    let off = 0;
    for (const c of chunks) { merged.set(c, off); off += c.length; }
    const entries = unzipSync(merged);
    assert.ok(entries["summary.json"]);
    assert.ok(entries["blackbox/flight0167/sdrs/S2Whole-0167-01.log"]);
    assert.ok(entries["blackbox/flight_record/DJIFlightRecord_test.txt"]);
    assert.ok(entries["blackbox/flight0166/sdrs/SDRUART-0166-01.log"]);
    const summary = JSON.parse(strFromU8(entries["summary.json"])) as DiagnosticsSummary;
    assert.equal(summary.fullBlackbox, true);
  } finally {
    rmSync(base, { recursive: true, force: true });
  }
});

test("collectDiagnostics enforces maxCompressedBytes strictly and probes boot flags independently", async () => {
  const base = tmpDir("diagnostics-budget-");
  try {
    const root = mkdtempSync(join(base, "g-"));
    mkdirSync(join(root, "blackbox/system"), { recursive: true });
    mkdirSync(join(root, "data/tinkerglass/state"), { recursive: true });
    writeFileSync(join(root, "data/tinkerglass/state/armed"), "");
    writeFileSync(join(root, "blackbox/system/huge.gz"), new Uint8Array(64 * 1024).fill(0xab));

    const fake = new DiagnosticsFake(root);
    // Hard cap exceeded by archive output itself throws cleanly
    await assert.rejects(
      () => collectDiagnostics(fake, { client: "test 0.5.0", maxCompressedBytes: 128 }),
      /exceeded 128 byte compressed limit/,
    );

    // Budget large enough for metadata/summary, too small for huge.gz -> skips cleanly and keeps armed=true
    const res = await collectDiagnostics(fake, { client: "test 0.5.0", maxCompressedBytes: 32 * 1024 });
    assert.ok(res.zip !== null);
    assert.ok(res.archiveBytes <= 32 * 1024);
    assert.equal(res.summary.tinkerglass.armed, true);
    assert.ok(
      res.summary.skipped.some((s) => s.path === "/blackbox/system/huge.gz" && s.reason === "archive size budget reached"),
    );
  } finally {
    rmSync(base, { recursive: true, force: true });
  }
});

test("collectDiagnostics batches stat commands below the control-link limit", async () => {
  const base = tmpDir("diagnostics-batch-");
  try {
    const root = mkdtempSync(join(base, "g-"));
    mkdirSync(join(root, "data/tinkerglass/log"), { recursive: true });
    for (let i = 0; i < 110; i++) {
      writeFileSync(join(root, `data/tinkerglass/log/log-${String(i).padStart(3, "0")}.txt`), `line ${i}\n`);
    }

    const statCmds: string[] = [];
    class BatchSpyFake extends DiagnosticsFake {
      override async sh(cmd: string) {
        if (cmd.startsWith("stat -c '%Y %n'")) statCmds.push(cmd);
        return super.sh(cmd);
      }
    }

    const fake = new BatchSpyFake(root);
    const res = await collectDiagnostics(fake, { client: "test 0.5.0" });
    assert.ok(statCmds.length >= 2, `expected multiple stat batches, got ${statCmds.length}`);
    for (const cmd of statCmds) {
      assert.ok(new TextEncoder().encode(cmd).length < 8191, "stat batch exceeded control-link limit");
    }
    assert.equal(
      res.summary.collected.filter((c) => c.archivePath.startsWith("tinkerglass/log/log-")).length,
      110,
    );
  } finally {
    rmSync(base, { recursive: true, force: true });
  }
});

test("a log that fills the size budget is cut short, and the archive stays complete", async () => {
  const base = tmpDir("diagnostics-cut-");
  try {
    const root = mkdtempSync(join(base, "g-"));
    mkdirSync(join(root, "blackbox/system"), { recursive: true });
    writeFileSync(join(root, "blackbox/system/a.log"), randomBytes(4 * 1024 * 1024));   // does not compress
    writeFileSync(join(root, "blackbox/system/b.log"), "after\n");

    const max = 2 * 1024 * 1024;
    const res = await collectDiagnostics(new DiagnosticsFake(root), { client: "test 0.5.0", maxCompressedBytes: max });
    assert.ok(res.zip && res.archiveBytes <= max);
    const entries = unzipSync(res.zip);
    const cut = res.summary.collected.find((c) => c.archivePath === "blackbox/system/a.log");
    assert.equal(cut?.truncated, true);
    assert.equal(cut.totalBytes, 4 * 1024 * 1024);
    assert.equal(entries["blackbox/system/a.log"].length, cut.bytes);
    assert.ok(entries["summary.json"]);
    assert.ok(res.summary.skipped.some((s) => s.path === "/blackbox/system/b.log" && s.reason === "archive size budget reached"));
  } finally {
    rmSync(base, { recursive: true, force: true });
  }
});

test("a read error in one file keeps the others; a failing sink ends the collection", async () => {
  const base = tmpDir("diagnostics-err-");
  try {
    const root = mkdtempSync(join(base, "g-"));
    mkdirSync(join(root, "blackbox/system"), { recursive: true });
    writeFileSync(join(root, "blackbox/system/a.log"), "first part, lost rest\n");
    writeFileSync(join(root, "blackbox/system/b.log"), "whole\n");
    writeFileSync(join(root, "blackbox/system/c.log"), "never read\n");
    class FlakyFake extends DiagnosticsFake {
      override async pullStream(path: string, onChunk: (chunk: Uint8Array) => void | Promise<void>) {
        if (path.endsWith("/c.log")) throw new Error("no first chunk");
        await super.pullStream(path, onChunk);
        if (path.endsWith("/a.log")) throw new Error("I/O error");
      }
      override async pull(): Promise<Uint8Array> { throw new Error("read whole into memory"); }
    }
    const res = await collectDiagnostics(new FlakyFake(root), { client: "test 0.5.0" });
    const entries = unzipSync(res.zip!);
    assert.match(strFromU8(entries["blackbox/system/a.log"]), /^first part/);
    assert.equal(strFromU8(entries["blackbox/system/b.log"]), "whole\n");
    assert.equal(res.summary.collected.find((c) => c.archivePath === "blackbox/system/a.log")?.truncated, true);
    assert.ok(res.summary.skipped.some((s) => s.path === "/blackbox/system/a.log" && /I\/O error/.test(s.reason)));

    assert.ok(res.summary.skipped.some((s) => s.path === "/blackbox/system/c.log" && s.reason === "no first chunk"));

    let writes = 0;
    await assert.rejects(
      () => collectDiagnostics(new DiagnosticsFake(root), {
        client: "test 0.5.0",
        sink: { write: async () => { if (++writes > 3) throw new Error("disk full"); } },
      }),
      /disk full/,
    );
  } finally {
    rmSync(base, { recursive: true, force: true });
  }
});

test("a path too long for one stat command does not fail the scan", async () => {
  const base = tmpDir("diagnostics-long-");
  try {
    const root = mkdtempSync(join(base, "g-"));
    const long = Array.from({ length: 5 }, () => "'".repeat(220)).join("/");
    mkdirSync(join(root, "data/tinkerglass/log"), { recursive: true });
    writeFileSync(join(root, "data/tinkerglass/log/ok.log"), "ok\n");
    class LongFake extends DiagnosticsFake {
      override async sh(cmd: string) {
        if (Buffer.byteLength(cmd) > 8191) throw new Error("over the control link's limit");
        const r = await super.sh(cmd);
        return cmd.includes("find") && cmd.includes("data/tinkerglass/log") ? { ...r, out: `${r.out}/data/tinkerglass/log/${long}\n` } : r;
      }
    }
    const res = await collectDiagnostics(new LongFake(root), { client: "test 0.5.0" });
    assert.ok(res.summary.collected.some((c) => c.archivePath === "tinkerglass/log/ok.log"));
  } finally {
    rmSync(base, { recursive: true, force: true });
  }
});

test("many long file names leave room for the ZIP's directory", async () => {
  const base = tmpDir("diagnostics-names-");
  try {
    const root = mkdtempSync(join(base, "g-"));
    const dir = join(root, "blackbox/system");
    mkdirSync(dir, { recursive: true });
    for (let i = 0; i < 300; i++) writeFileSync(join(dir, `${String(i).padStart(3, "0")}-${"n".repeat(190)}`), "x");
    writeFileSync(join(dir, "z.log"), randomBytes(512 * 1024));   // fills what is left of the budget
    class SmallChunks extends DiagnosticsFake {
      override async pullStream(path: string, onChunk: (chunk: Uint8Array) => void | Promise<void>) {
        await super.pullStream(path, async (c) => {
          for (let o = 0; o < c.length; o += 8192) await onChunk(c.subarray(o, o + 8192));
        });
      }
    }
    const max = 256 * 1024;
    const res = await collectDiagnostics(new SmallChunks(root), { client: "test 0.5.0", maxCompressedBytes: max });
    assert.ok(res.zip && res.archiveBytes <= max);
    assert.ok(unzipSync(res.zip)["summary.json"]);
    assert.equal(res.summary.collected.find((c) => c.archivePath === "blackbox/system/z.log")?.truncated, true);
  } finally {
    rmSync(base, { recursive: true, force: true });
  }
});

test("a full blackbox collects memory dumps after the logs", async () => {
  const base = tmpDir("diagnostics-full-order-");
  try {
    const root = mkdtempSync(join(base, "g-"));
    mkdirSync(join(root, "blackbox/system/coredump"), { recursive: true });
    writeFileSync(join(root, "blackbox/system/coredump/core.bin"), randomBytes(4 * 1024 * 1024));
    writeFileSync(join(root, "blackbox/system/system.log"), "kept\n");
    const res = await collectDiagnostics(new DiagnosticsFake(root), {
      client: "test 0.5.0", fullBlackbox: true, maxCompressedBytes: 2 * 1024 * 1024,
    });
    assert.equal(strFromU8(unzipSync(res.zip!)["blackbox/system/system.log"]), "kept\n");
    assert.equal(res.summary.collected.find((c) => c.archivePath === "blackbox/system/coredump/core.bin")?.truncated, true);
  } finally {
    rmSync(base, { recursive: true, force: true });
  }
});
