// The firmware dump program (mods/fwdump/src), built for the host with -DTG_HOST: the SD card
// checks, the dump folder and its name, the tar of a tree, the raw copy split into parts, the kernel image, the device tree and the runtime info.
// The goggles' paths are moved into a temporary tree by environment (TG_DUMP_*).
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { randomBytes } from "node:crypto";
import {
  existsSync, linkSync, lstatSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, readlinkSync, rmSync, statSync,
  symlinkSync, writeFileSync,
} from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";
import { validateManifest } from "../../../host/core/src/mod/manifest.ts";
import contract from "../contract.json" with { type: "json" };

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const SRC = resolve(HERE, "../src");
const TMP = tmpDir("fwdump-");
const BIN = join(TMP, "fwdump");

before(() => {
  const units = readdirSync(SRC).filter((f) => f.endsWith(".c")).map((f) => join(SRC, f));
  execFileSync("cc", ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-DTG_HOST", "-I", resolve(HERE, "../../../device/sdk"),
    "-I", resolve(HERE, "../gen"), "-I", SRC, "-o", BIN, ...units]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

interface Env { root: string; src: string; sd: string; run: string; mounts: string; env: NodeJS.ProcessEnv }

let seq = 0;
/** A source tree (the root), an SD card folder (mounted unless told otherwise) and a run dir. Every
 * mount in the table counts as on a disk (TG_DUMP_ANY_DEV); `mounts` adds lines to it. */
function fake(opts: { sd?: "rw" | "ro" | "none"; mounts?: string[] } = {}): Env {
  const root = join(TMP, `r${seq++}`);
  const src = join(root, "src"), sd = join(root, "sd"), run = join(root, "run");
  for (const d of [src, sd, run]) mkdirSync(d, { recursive: true });
  const mounts = join(root, "mounts");
  const lines = [`/dev/block/dm-0 ${src} ext4 ro 0 0`, ...(opts.mounts ?? []).map((l) => l.replaceAll("$SRC", src))];
  if (opts.sd !== "none") lines.push(`/dev/block/vold/sdcard0 ${sd} exfat ${opts.sd ?? "rw"},nosuid 0 0`);
  writeFileSync(mounts, lines.join("\n") + "\n");
  const env = { ...process.env, TG_RUN_DIR: run, TG_DUMP_SD: sd, TG_DUMP_MOUNTS: mounts, TG_DUMP_ROOT: src,
    TG_DUMP_EXCLUDE: "", TG_DUMP_ANY_DEV: "1" };
  return { root, src, sd, run, mounts, env };
}

function run(e: Env, kind: string, env: NodeJS.ProcessEnv = {}) {
  const r = spawnSync(BIN, [kind], { env: { ...e.env, ...env }, encoding: "utf8" });
  return { code: r.status, stderr: r.stderr };
}

const status = (e: Env) => Object.fromEntries(readFileSync(join(e.run, "status"), "utf8").trim().split("\n")
  .map((l) => [l.slice(0, l.indexOf("=")), l.slice(l.indexOf("=") + 1)]));
const dumps = (e: Env) => readdirSync(join(e.sd, contract.dump.dir)).sort();
const today = () => execFileSync("date", ["+%F"], { encoding: "utf8" }).trim();

/** major:minor of the filesystem a path is on, as glibc splits st_dev */
function majmin(path: string): string {
  const dev = statSync(path, { bigint: true }).dev;
  const major = ((dev >> 8n) & 0xfffn) | ((dev >> 32n) & ~0xfffn);
  const minor = (dev & 0xffn) | ((dev >> 12n) & ~0xffn);
  return `${major}:${minor}`;
}

test("the manifest is valid and has the five buttons", () => {
  const m = validateManifest(JSON.parse(readFileSync(resolve(HERE, "../mod.json"), "utf8")));
  assert.deepEqual(m.menu?.map((x) => [x.label, x.args, x.kind]), [["rootFS", ["rootfs"], "action"], ["raw", ["raw"], "action"], ["kernel", ["kernel"], "action"], ["dtb", ["dtb"], "action"], ["info", ["info"], "action"]]);
});

test("a switch per filesystem in the settings, with the program's defaults (contract.json)", () => {
  const config = JSON.parse(readFileSync(resolve(HERE, "../mod.json"), "utf8")).config as Record<string, { type: string; default: boolean; label: string }>;
  const d = contract.dump;
  assert.equal(d.fs_keys.length, d.fs_mounts.length);
  assert.equal(d.fs_defaults.length, d.fs_mounts.length);
  assert.deepEqual(Object.keys(config).sort(), [...d.fs_keys, d.fs_other_key].sort());
  d.fs_keys.forEach((k, i) => {
    assert.equal(config[k].type, "bool");
    assert.equal(config[k].default, d.fs_defaults[i] === 1, k);
    assert.ok(config[k].label.startsWith(d.fs_mounts[i]), `${k} is labelled with its mount point`);
  });
  assert.equal(config[d.fs_other_key].default, d.fs_other_default === 1);
  assert.equal(config.fs_blackbox.default, false);
  assert.equal(config.fs_upgrade.default, false);
});

test("without an argument it only says how to use it", () => {
  const e = fake();
  assert.equal(run(e, "bogus").code, 2);
  assert.equal(existsSync(join(e.run, "status")), false);
});

test("no SD card: nothing is written and the status says so", () => {
  const e = fake({ sd: "none" });
  assert.equal(run(e, "rootfs").code, 1);
  assert.equal(status(e).value, "No SD card");
  assert.equal(status(e).tone, "red");
  assert.equal(status(e).pid, undefined, "the result stays after the program");
  assert.equal(existsSync(join(e.sd, contract.dump.dir)), false);
});

test("a read-only SD card is refused", () => {
  const e = fake({ sd: "ro" });
  assert.equal(run(e, "raw").code, 1);
  assert.equal(status(e).value, "SD card read-only");
  assert.equal(existsSync(join(e.sd, contract.dump.dir)), false);
});

test("rootfs: a tar of the tree in dump/<date>_rootfs, which tar extracts as it was", () => {
  // a mount on the root's filesystem (a bind mount) is stored once, by the root's walk
  const e = fake({ mounts: ["/dev/block/dm-0 $SRC/etc ext4 ro 0 0"] });
  const big = randomBytes(2_500_123);
  mkdirSync(join(e.src, "etc/deep"), { recursive: true });
  writeFileSync(join(e.src, "etc/big.bin"), big);
  writeFileSync(join(e.src, "etc/empty"), "");
  writeFileSync(join(e.src, "etc/deep/a.txt"), "a\n");
  linkSync(join(e.src, "etc/deep/a.txt"), join(e.src, "etc/hard.txt"));
  const long = "n".repeat(120);
  writeFileSync(join(e.src, "etc/deep", long), "long name\n");
  symlinkSync("deep/a.txt", join(e.src, "etc/link"));
  symlinkSync(`/${"t".repeat(150)}`, join(e.src, "etc/longlink"));
  execFileSync("mkfifo", [join(e.src, "fifo")]);
  const r = run(e, "rootfs");
  assert.equal(r.code, 0, r.stderr);

  assert.deepEqual(dumps(e), [`${today()}_rootfs`]);
  const dir = join(e.sd, contract.dump.dir, `${today()}_rootfs`);
  assert.deepEqual(readdirSync(dir).sort(), ["info.txt", "rootfs.tar"]);
  assert.match(readFileSync(join(dir, "info.txt"), "utf8"), /^kind=rootfs\n/);
  assert.equal(status(e).value, "Saved");
  assert.equal(status(e).tone, "green");
  assert.match(status(e).detail, new RegExp(`^dump/${today()}_rootfs, `));

  // the archive keeps the sources' paths: "/" is ".", "/system" is "./system", this tree is ".<src>"
  const names = execFileSync("tar", ["-tf", join(dir, "rootfs.tar")], { encoding: "utf8" }).trim().split("\n");
  assert.equal(names.filter((n) => n === `.${e.src}/etc/`).length, 1);
  const out = join(e.root, "out");
  mkdirSync(out);
  execFileSync("tar", ["-xf", join(dir, "rootfs.tar"), "-C", out]);
  const x = (p: string) => join(out, e.src, p);
  assert.deepEqual(readFileSync(x("etc/big.bin")), big);
  assert.equal(readFileSync(x("etc/empty"), "utf8"), "");
  assert.equal(readFileSync(x(`etc/deep/${long}`), "utf8"), "long name\n");
  assert.equal(readlinkSync(x("etc/link")), "deep/a.txt");
  assert.equal(readlinkSync(x("etc/longlink")), `/${"t".repeat(150)}`);
  assert.equal(statSync(x("etc/hard.txt")).ino, statSync(x("etc/deep/a.txt")).ino);
  assert.ok(lstatSync(x("fifo")).isFIFO());
});

test("rootfs: many hard links come back as links, not copies", () => {
  const e = fake();
  const n = 300;
  mkdirSync(join(e.src, "h"));
  for (let i = 0; i < n; i++) {
    writeFileSync(join(e.src, `h/a${i}`), `${i}\n`);
    linkSync(join(e.src, `h/a${i}`), join(e.src, `h/b${i}`));
  }
  assert.equal(run(e, "rootfs").code, 0);
  const out = join(e.root, "out");
  mkdirSync(out);
  execFileSync("tar", ["-xf", join(e.sd, contract.dump.dir, `${today()}_rootfs`, "rootfs.tar"), "-C", out]);
  for (let i = 0; i < n; i++) {
    const a = statSync(join(out, e.src, `h/a${i}`)), b = statSync(join(out, e.src, `h/b${i}`));
    assert.equal(a.ino, b.ino, `a${i} and b${i}`);
    assert.equal(readFileSync(join(out, e.src, `h/b${i}`), "utf8"), `${i}\n`);
  }
});

test("a link named like a leftover is removed, not followed", () => {
  const e = fake();
  const outside = join(e.root, "outside");
  mkdirSync(outside);
  writeFileSync(join(outside, "keep"), "x");
  mkdirSync(join(e.sd, contract.dump.dir));
  symlinkSync(outside, join(e.sd, contract.dump.dir, `.old${contract.dump.partial}`));
  assert.equal(run(e, "rootfs").code, 0);
  assert.deepEqual(dumps(e), [`${today()}_rootfs`]);
  assert.equal(readFileSync(join(outside, "keep"), "utf8"), "x");
});

test("every dump folder name taken: the dump fails and says why", () => {
  const e = fake();
  const dir = join(e.sd, contract.dump.dir);
  mkdirSync(join(dir, `${today()}_rootfs`), { recursive: true });
  for (let i = 2; i < 100; i++) mkdirSync(join(dir, `${today()}_rootfs-${i}`));
  assert.equal(run(e, "rootfs").code, 1);
  assert.equal(status(e).value, "Dump failed");
  assert.match(readFileSync(join(e.run, contract.dump.log), "utf8"), /no free name/);
  assert.equal(dumps(e).length, 99, "no partial folder is left");
});

test("rootfs: every filesystem in the mounts table, but neither excluded nor virtual ones", (t) => {
  if (!existsSync("/dev/shm") || statSync("/dev/shm").dev === statSync(TMP).dev) return t.skip("needs /dev/shm as a filesystem of its own");
  const data = mkdtempSync("/dev/shm/fwdump-");
  try {
    mkdirSync(join(data, "misc"));
    writeFileSync(join(data, "misc/settings.conf"), "x=1\n");
    const e = fake({ mounts: [`/dev/block/mmcblk0p20 ${data} ext4 rw 0 0`] });
    writeFileSync(join(e.src, "init"), "root\n");
    const listing = (folder: string) => execFileSync("tar", ["-tf", join(e.sd, contract.dump.dir, folder, "rootfs.tar")],
      { encoding: "utf8" }).trim().split("\n");

    assert.equal(run(e, "rootfs").code, 0);
    const all = listing(`${today()}_rootfs`);
    assert.ok(all.includes(`.${e.src}/init`), "the root");
    assert.ok(all.includes(`.${data}/misc/settings.conf`), "the other filesystem");

    assert.equal(run(e, "rootfs", { TG_DUMP_EXCLUDE: dirname(data) }).code, 0);
    const excluded = listing(`${today()}_rootfs-2`);
    assert.ok(excluded.includes(`.${e.src}/init`));
    assert.ok(!excluded.some((n) => n.startsWith(`.${data}`)), "nothing at or under an excluded path");

    const env = { ...e.env };
    delete env.TG_DUMP_ANY_DEV;   // /dev/shm is a tmpfs: no disk under it
    assert.equal(spawnSync(BIN, ["rootfs"], { env }).status, 0);
    assert.ok(!listing(`${today()}_rootfs-3`).some((n) => n.startsWith(`.${data}`)), "virtual filesystems are not read");

    // the switches on the page: the root's by its role, a filesystem not in the list by fs_other
    const conf = join(e.root, "fwdump.conf");
    writeFileSync(conf, "fs_other=0\n");
    assert.equal(run(e, "rootfs", { TG_CONFIG_FILE: conf }).code, 0);
    const noOther = listing(`${today()}_rootfs-4`);
    assert.ok(noOther.includes(`.${e.src}/init`));
    assert.ok(!noOther.some((n) => n.startsWith(`.${data}`)), "fs_other off");

    writeFileSync(conf, "fs_root=0\nfs_other=1\n");
    assert.equal(run(e, "rootfs", { TG_CONFIG_FILE: conf }).code, 0);
    const noRoot = listing(`${today()}_rootfs-5`);
    assert.ok(!noRoot.some((n) => n.startsWith(`.${e.src}`)), "fs_root off");
    assert.ok(noRoot.includes(`.${data}/misc/settings.conf`));

    writeFileSync(conf, "fs_root=0\nfs_other=0\n");
    assert.equal(run(e, "rootfs", { TG_CONFIG_FILE: conf }).code, 1);
    assert.equal(status(e).value, "Nothing to dump");
    assert.match(status(e).detail, /off/);
    assert.match(readFileSync(join(e.run, contract.dump.log), "utf8"), new RegExp(`${data} is off in the settings`));
  } finally {
    rmSync(data, { recursive: true, force: true });
  }
});

test("raw: the block device byte for byte, split into parts where the card ends a file", () => {
  const e = fake();
  const sys = join(e.root, "sys"), dev = join(e.root, "dev");
  mkdirSync(join(sys, "dev/block", majmin(e.src)), { recursive: true });
  // as the goggles name their dm-verity root: relative to /dev, not /dev/block
  writeFileSync(join(sys, "dev/block", majmin(e.src), "uevent"), "MAJOR=1\nDEVNAME=block/dm-7\nDEVTYPE=disk\n");
  mkdirSync(join(dev, "block"), { recursive: true });
  const image = randomBytes(3 * 1024 * 1024 + 123);
  writeFileSync(join(dev, "block/dm-7"), image);
  mkdirSync(join(e.sd, contract.dump.dir));
  mkdirSync(join(e.sd, contract.dump.dir, `.old_raw${contract.dump.partial}`));
  writeFileSync(join(e.sd, contract.dump.dir, `.old_raw${contract.dump.partial}`, "x.img"), "half");
  const env = { TG_DUMP_SYS: sys, TG_DUMP_DEV: dev, TG_DUMP_PART_MAX: "1000000" };

  const r = run(e, "raw", env);
  assert.equal(r.code, 0, r.stderr);
  assert.deepEqual(dumps(e), [`${today()}_raw`], "the leftover of an interrupted dump is gone");
  const dir = join(e.sd, contract.dump.dir, `${today()}_raw`);
  const parts = readdirSync(dir).filter((f) => f.endsWith(".img") || /\.img\.\d{3}$/.test(f)).sort();
  assert.equal(parts.length, 4);
  assert.ok(parts.every((p) => /\.img\.00[0-3]$/.test(p)), parts.join(" "));
  assert.deepEqual(Buffer.concat(parts.map((p) => readFileSync(join(dir, p)))), image);
  assert.match(readFileSync(join(dir, "info.txt"), "utf8"), /device=block\/dm-7 node=\S+\/dev\/block\/dm-7 /);

  // the same day again: a second folder, the first one stays
  assert.equal(run(e, "raw", { ...env, TG_DUMP_PART_MAX: "" }).code, 0);
  assert.deepEqual(dumps(e), [`${today()}_raw`, `${today()}_raw-2`]);
  const one = readdirSync(join(e.sd, contract.dump.dir, `${today()}_raw-2`)).filter((f) => f.endsWith(".img"));
  assert.equal(one.length, 1);
  assert.deepEqual(readFileSync(join(e.sd, contract.dump.dir, `${today()}_raw-2`, one[0])), image);
});

test("raw without a block device fails and leaves no partial folder", () => {
  const e = fake();
  const r = run(e, "raw", { TG_DUMP_SYS: join(e.root, "nosys"), TG_DUMP_DEV: join(e.root, "nodev") });
  assert.equal(r.code, 1);
  assert.equal(status(e).value, "Nothing to dump");
  assert.deepEqual(dumps(e), []);
});

const KERNEL_AT = 0x200000, KERNEL_SIZE = 0x20000, NOTE_AT = 0x10000;

/** A device tree (64 MiB of RAM from 0, optionally one reserved range), a /dev/mem file holding a
 * VMCOREINFO note and a kernel image at 2 MiB, and the vmcoreinfo file that points at the note. */
function fakeKernel(e: Env, opts: { reserved?: [number, number]; release?: string } = {}) {
  const dt = join(e.root, "dt"), mem = join(e.root, "mem"), info = join(e.root, "vmcoreinfo");
  const be = (...n: number[]) => { const b = Buffer.alloc(n.length * 4); n.forEach((v, i) => b.writeUInt32BE(v, i * 4)); return b; };
  mkdirSync(join(dt, "memory"), { recursive: true });
  mkdirSync(join(dt, "reserved-memory/node@1"), { recursive: true });
  for (const d of [".", "reserved-memory"]) {
    writeFileSync(join(dt, d, "#address-cells"), be(2));
    writeFileSync(join(dt, d, "#size-cells"), be(2));
  }
  writeFileSync(join(dt, "memory/reg"), be(0, 0, 0, 64 << 20));
  const [rs, rl] = opts.reserved ?? [0x3000000, 0x1000];
  writeFileSync(join(dt, "reserved-memory/node@1/reg"), be(0, rs, 0, rl));

  const voffset = 0xffffff8000000000n;
  const hex = (v: bigint) => v.toString(16);
  const release = opts.release ?? execFileSync("uname", ["-r"], { encoding: "utf8" }).trim();
  const desc = Buffer.from(`OSRELEASE=${release}\nPAGESIZE=4096\nSYMBOL(_stext)=${hex(voffset + BigInt(KERNEL_AT))}\n` +
    `SYMBOL(swapper_pg_dir)=${hex(voffset + BigInt(KERNEL_AT + KERNEL_SIZE))}\nNUMBER(kimage_voffset)=${hex(voffset)}\n`);
  const head = Buffer.alloc(24);
  head.writeUInt32LE(11, 0);
  head.writeUInt32LE(desc.length, 4);
  head.write("VMCOREINFO", 12);
  const note = Buffer.concat([head, desc, Buffer.alloc((4 - (desc.length % 4)) % 4)]);
  const image = randomBytes(KERNEL_SIZE);
  const ram = Buffer.alloc(KERNEL_AT + KERNEL_SIZE);
  note.copy(ram, NOTE_AT);
  image.copy(ram, KERNEL_AT);
  writeFileSync(mem, ram);
  writeFileSync(info, `${NOTE_AT.toString(16)} ${note.length.toString(16)}\n`);
  return { image, env: { TG_DUMP_DT: dt, TG_DUMP_MEM: mem, TG_DUMP_VMCOREINFO: info } };
}

test("kernel: the image between _stext and swapper_pg_dir, found through VMCOREINFO", () => {
  const e = fake();
  const k = fakeKernel(e);
  const r = run(e, "kernel", k.env);
  assert.equal(r.code, 0, r.stderr);
  assert.deepEqual(dumps(e), [`${today()}_kernel`]);
  const dir = join(e.sd, contract.dump.dir, `${today()}_kernel`);
  assert.deepEqual(readdirSync(dir).sort(), ["info.txt", contract.kernel.file]);
  assert.deepEqual(readFileSync(join(dir, contract.kernel.file)), k.image);
  assert.match(readFileSync(join(dir, "info.txt"), "utf8"), new RegExp(`^kind=kernel\\n[^]*image=0x200000 size=${KERNEL_SIZE}\\n`));
  assert.equal(status(e).value, "Saved");
  assert.equal(status(e).tone, "green");
});

test("kernel: a range that touches reserved memory, or another release, is refused", () => {
  const cases: [{ reserved?: [number, number]; release?: string }, RegExp][] = [
    [{ reserved: [KERNEL_AT + 0x1000, 0x1000] }, /overlaps reserved memory/],
    [{ release: "0.0.0-other" }, /release does not match/],
  ];
  for (const [opts, why] of cases) {
    const e = fake();
    const r = run(e, "kernel", fakeKernel(e, opts).env);
    assert.equal(r.code, 1);
    assert.equal(status(e).value, "Kernel not found");
    assert.equal(status(e).tone, "red");
    assert.match(readFileSync(join(e.run, contract.dump.log), "utf8"), why);
    assert.deepEqual(dumps(e), [], "nothing is left on the card");
  }
});

/** A blob as dtc writes it: magic and total size big-endian, then filler up to the size. */
function fdtBlob(size: number, magic = 0xd00dfeed): Buffer {
  const b = Buffer.concat([Buffer.alloc(8), randomBytes(size - 8)]);
  b.writeUInt32BE(magic, 0);
  b.writeUInt32BE(size, 4);
  return b;
}

test("dtb: the flattened blob of /sys/firmware/fdt, without what follows its size", () => {
  const e = fake();
  const blob = fdtBlob(5000);
  writeFileSync(join(e.root, "fdt"), Buffer.concat([blob, Buffer.alloc(100, 7)]));
  const r = run(e, "dtb", { TG_DUMP_FDT: join(e.root, "fdt") });
  assert.equal(r.code, 0, r.stderr);
  const dir = join(e.sd, contract.dump.dir, `${today()}_dtb`);
  assert.deepEqual(readdirSync(dir).sort(), [contract.dtb.file, "info.txt"].sort());
  assert.deepEqual(readFileSync(join(dir, contract.dtb.file)), blob);
  assert.equal(status(e).value, "Saved");
});

test("dtb: no usable blob (missing, or not a device tree) stores the tree as a tar", () => {
  const dt = join(TMP, `dt${seq++}`);
  mkdirSync(join(dt, "memory"), { recursive: true });
  writeFileSync(join(dt, "model"), "goggles\0");
  writeFileSync(join(dt, "memory/reg"), Buffer.from([0, 0, 0, 1]));
  const bad = join(TMP, `bad${seq++}`);
  writeFileSync(bad, fdtBlob(64, 0xdeadbeef));
  for (const fdt of [join(TMP, "no-such-fdt"), bad]) {
    const e = fake();
    const r = run(e, "dtb", { TG_DUMP_FDT: fdt, TG_DUMP_DT: dt });
    assert.equal(r.code, 0, r.stderr);
    const dir = join(e.sd, contract.dump.dir, `${today()}_dtb`);
    assert.deepEqual(readdirSync(dir).sort(), [contract.dtb.tree_file, "info.txt"].sort());
    const names = execFileSync("tar", ["-tf", join(dir, contract.dtb.tree_file)], { encoding: "utf8" }).trim().split("\n");
    assert.ok(names.includes("./model") && names.includes("./memory/reg"), names.join(" "));
    const out = join(e.root, "out");
    mkdirSync(out);
    execFileSync("tar", ["-xf", join(dir, contract.dtb.tree_file), "-C", out]);
    assert.deepEqual(readFileSync(join(out, "memory/reg")), Buffer.from([0, 0, 0, 1]));
  }
});

test("info: one text file per command, and an index of them in info.txt", () => {
  const e = fake();
  const files = contract.info.files, cmds = contract.info.cmds;
  assert.equal(files.length, cmds.length);
  assert.equal(new Set(files).size, files.length, "every command has a file of its own");
  const r = run(e, "info", { TG_DUMP_SHELL: "/bin/sh" });
  assert.equal(r.code, 0, r.stderr);
  const dir = join(e.sd, contract.dump.dir, `${today()}_info`);
  assert.deepEqual(readdirSync(dir).sort(), [...files.map((f) => `${f}.txt`), "info.txt"].sort());
  assert.match(readFileSync(join(dir, "uname.txt"), "utf8"), /^Linux /);
  assert.equal(readFileSync(join(dir, "shell.txt"), "utf8").trim(), process.env.SHELL ?? "");
  const index = readFileSync(join(dir, "info.txt"), "utf8");
  assert.match(index, /^kind=info\n/);
  assert.match(index, /^uname\.txt exit=0 cmd=uname -a$/m);
  assert.match(status(e).detail, /^dump\/.*_info, /);
});

test("info: output goes to the file, stderr included, and a command that fails is counted", () => {
  const e = fake();
  const sh = join(e.root, "sh");
  // a shell that fails every command after printing to both streams
  writeFileSync(sh, "#!/bin/sh\necho out\necho err >&2\nexit 3\n", { mode: 0o755 });
  const r = run(e, "info", { TG_DUMP_SHELL: sh });
  assert.equal(r.code, 0, r.stderr);
  const dir = join(e.sd, contract.dump.dir, `${today()}_info`);
  assert.equal(readFileSync(join(dir, "id.txt"), "utf8"), "out\nerr\n");
  assert.match(readFileSync(join(dir, "info.txt"), "utf8"), /^id\.txt exit=3 cmd=id$/m);
  assert.equal(status(e).tone, "amber");
  assert.match(status(e).detail, new RegExp(`, ${contract.info.files.length} command\\(s\\) failed$`));
});

test("one dump at a time: a second start leaves the running one's status alone", () => {
  const e = fake();
  writeFileSync(join(e.run, "status"), "tone=blue\nvalue=raw 40%\n");
  const r = spawnSync("flock", [join(e.run, contract.dump.lock), BIN, "rootfs"], { env: e.env, encoding: "utf8" });
  assert.equal(r.status, 1, r.stderr);
  assert.equal(status(e).value, "raw 40%");
});
