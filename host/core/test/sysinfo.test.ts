import assert from "node:assert/strict";
import { test } from "node:test";
import { storageEstimate, storagePurpose, formatKb, parseDf, parseDu, parseMeminfo, parseSystemInfo, sdCard } from "../src/sysinfo.ts";

const MEMINFO = `MemTotal:        3912664 kB
MemFree:          212480 kB
MemAvailable:    1530124 kB
Buffers:           48320 kB
Cached:          1210000 kB
SwapTotal:             0 kB
SwapFree:              0 kB
`;

// toybox df: 1K-blocks; a long device name sits on its own line
const DF = `Filesystem                 1K-blocks      Used Available Use% Mounted on
tmpfs                        1956332       864   1955468   1% /dev
/dev/block/mmcblk0p16         1015560    511004    504556  51% /vendor
/dev/block/dm-3              2038096    1990000     48096  98% /system
/dev/block/mmcblk0p22        4062048    980124   3081924  25% /data
/dev/block/mmcblk0p22        4062048    980124   3081924  25% /mnt/runtime/default/emulated
/dev/block/by-name/blackbox
                             3998000   1200000   2798000  31% /blackbox
/dev/block/mmcblk0p20         120000      3000    117000   3% /cache
/dev/block/loop3                 1024      1024         0 100% /apex/x
/dev/fuse                    4062048    980124   3081924  25% /storage/emulated
`;

test("meminfo: total and available, with a fallback for kernels without MemAvailable", () => {
  assert.deepEqual(parseMeminfo(MEMINFO), { totalKb: 3912664, availableKb: 1530124, swapTotalKb: 0, swapFreeKb: 0 });
  assert.equal(parseMeminfo("MemTotal: 1000 kB\nMemFree: 100 kB\nBuffers: 10 kB\nCached: 200 kB\n")!.availableKb, 310);
  assert.equal(parseMeminfo("garbage"), null);
});

test("df: rows, a device name on its own line, other block sizes", () => {
  const d = parseDf(DF);
  assert.equal(d.length, 9);
  assert.deepEqual(d.find((x) => x.mount === "/blackbox"), { device: "/dev/block/by-name/blackbox", mount: "/blackbox", totalKb: 3998000, usedKb: 1200000, freeKb: 2798000 });
  assert.equal(parseDf("Filesystem 512-blocks Used Available Use% Mounted on\n/dev/block/x 2000 1000 1000 50% /data\n")[0].totalKb, 1000);
  assert.deepEqual(parseDf("df: /proc/x: Permission denied\n"), []);
});

test("only real storage, bind mounts once, known partitions first", () => {
  const i = parseSystemInfo(`${MEMINFO}@@df\n${DF}`);
  assert.equal(i.memory!.totalKb, 3912664);
  assert.deepEqual(i.disks.map((d) => d.mount), ["/data", "/cache", "/vendor", "/system", "/blackbox", "/storage/emulated"]);
});

test("no df output: memory only; nothing parses: empty", () => {
  assert.deepEqual(parseSystemInfo(`${MEMINFO}@@df\n`).disks, []);
  assert.deepEqual(parseSystemInfo(""), { memory: null, disks: [] });
});

test("the SD card: vold's mount, or none", () => {
  const withSd = `${DF}/dev/block/mmcblk0p24     143104     77056     66048  54% /mnt/media_rw/emulated
/dev/block/vold/sdcard0   15564032      8192  15555840   1% /mnt/media_rw/sdcard0
`;
  const i = parseSystemInfo(`${MEMINFO}@@df\n${withSd}`);
  assert.deepEqual(sdCard(i.disks), { device: "/dev/block/vold/sdcard0", mount: "/mnt/media_rw/sdcard0", totalKb: 15564032, usedKb: 8192, freeKb: 15555840 });
  assert.equal(sdCard(parseSystemInfo(`${MEMINFO}@@df\n${DF}`).disks), null, "no card: the internal media is not one");
});

test("sizes read short", () => {
  assert.equal(formatKb(0), "0 KB");
  assert.equal(formatKb(512), "512 KB");
  assert.equal(formatKb(9.4 * 1024), "9.4 MB");
  assert.equal(formatKb(14.8 * 1024 * 1024), "15 GB");
  assert.equal(formatKb(340 * 1024), "340 MB");
  assert.equal(formatKb(3912664), "3.7 GB");
  assert.equal(formatKb(120 * 1024 * 1024), "120 GB");
});

test("estimates use available blocks on the exact mount and round partial KB up", () => {
  const vendor = { device: "v", mount: "/vendor", totalKb: 100, usedKb: 1, freeKb: 2 };
  const unrelated = { ...vendor, mount: "/data/media", freeKb: 500 };
  assert.deepEqual(storageEstimate({ vendor: 2049, data: 1 }, [vendor, unrelated]), [
    { mount: "/vendor", sizeKb: 3, freeKb: 2 },
    { mount: "/data", sizeKb: 1, freeKb: undefined },
  ]);
  assert.deepEqual(storageEstimate({ vendor: 2048, data: 0 }, [vendor]), [{ mount: "/vendor", sizeKb: 2, freeKb: 2 }]);
});

test("du: the flat files of a partition add up, messages are skipped", () => {
  assert.deepEqual(parseDu("120\t/vendor/tg_a.so\n8\t/vendor/tg_boot.rc\ndu: /x: No such file\n300\t/data/tinkerglass\n"), { "/vendor": 128, "/data": 300 });
  assert.deepEqual(parseDu(""), {});
});

test("partition descriptions omit unknown mounts", () => {
  assert.match(storagePurpose("/data"), /^Settings/);
  assert.match(storagePurpose("/vendor"), /mods/);
  assert.equal(storagePurpose("/other"), "");
});

test("N3 estimates stay separate across partitions", () => {
  const disk = { device: "v", mount: "/vendor", totalKb: 100, usedKb: 90, freeKb: 10 };
  const rows = storageEstimate({ vendor: 1025, data: 2049 }, [disk,
    { ...disk, mount: "/data", device: "d", usedKb: 99, freeKb: 1 }]);
  assert.deepEqual(rows, [{ mount: "/vendor", sizeKb: 2, freeKb: 10 }, { mount: "/data", sizeKb: 3, freeKb: 1 }]);
});
