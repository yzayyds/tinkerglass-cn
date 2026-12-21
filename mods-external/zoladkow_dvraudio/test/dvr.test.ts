// The sound beside the DVR: DJI's events through the hook to the recorder, against a pretended receiver.
// Run as mic.test.ts.
import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import { once } from "node:events";
import { existsSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { setTimeout as sleep } from "node:timers/promises";
import { tmpDir } from "../../../host/leftovers.ts";
import { linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;
const REPO = process.cwd(), MOD = resolve(REPO, "mods-external/dvraudio");
const TMP = tmpDir("dvraudio-dvr-"), BIN = join(TMP, "rec"), DRIVER = join(TMP, "driver");
const contract = JSON.parse(readFileSync(join(MOD, "contract.json"), "utf8"));
const now = () => Number(process.hrtime.bigint()) / 1e9;   // CLOCK_MONOTONIC, as the programs

before(() => {
  const ui = join(REPO, "device/lib/ui"), common = join(REPO, "device/runtime/common");
  const inc = [join(MOD, "gen"), join(REPO, "device/sdk"), common, ui].flatMap((d) => ["-I", d]);
  const cc = (...a: string[]) => execFileSync("cc", ["-O1", "-Wall", "-Wextra", "-std=gnu11", "-DTG_HOST", ...inc, ...a], { stdio: "inherit" });
  cc("-Wl,--wrap=ioctl,--wrap=read,--wrap=close", "-o", BIN, join(MOD, "rec/main.c"), join(MOD, "rec/record.c"), join(MOD, "test/fake_pcm.c"),
    join(ui, "ui.c"), join(ui, "draw.c"), join(common, "tgc.c"), "-lm", "-lpthread");
  cc("-shared", "-fPIC", "-Wl,-z,now", "-o", join(TMP, "libapp_util.so"), join(MOD, "test/fake_dji.c"));
  cc("-rdynamic", "-o", DRIVER, join(MOD, "test/hook_driver.c"), join(MOD, "ui/hook.c"), "-L", TMP, "-lapp_util", `-Wl,-rpath,${TMP}`, "-ldl", "-lpthread");
});
after(() => rmSync(TMP, { recursive: true, force: true }));

interface Opts {
  zero: number;          // when the DVR's own time is 0, s after its start
  length: number;        // from start to stop
  clicks?: number[];     // s after the DVR's zero
  away?: [number, number];
  xrun?: [number, number];  // the sound stops (EPIPE) between these, as when USB transfers fail
  video?: number;        // the length the video's header tells; several: DJI split the recording
  videos?: number[];
  retimed?: number;      // and after the analog mod has corrected it
  ppm?: number;          // the receiver's clock this much fast
  speedMs?: number;      // the shortest recording whose video tells its speed (contract: sync.speed_min_ms)
  clockMs?: number;      // the least unbroken sound to measure it from
  analog?: boolean;      // the analog mod shows a picture
  card?: boolean; sd?: boolean; on?: boolean; taken?: boolean; background?: boolean; times?: boolean;
  root?: string;         // a goggles' file tree of an earlier recording
  kill?: number;         // s after the start: the recorder is killed, as by a power cut
  early?: boolean;       // DJI opens the video file before it says it records
  linger?: number;       // ms to keep the goggles' UI running after the recording, for the Home row to catch up
}
let runs = 0;
const FOLDER = "mnt/media_rw/sdcard0/DCIM/100MEDIA";

async function dvr(o: Opts) {
  const root = o.root ?? join(TMP, `r${runs++}`), data = join(root, "out"), folder = join(root, FOLDER);
  mkdirSync(join(root, "data/tinkerglass/log"), { recursive: true });
  mkdirSync(data, { recursive: true });
  if (o.sd !== false) {
    mkdirSync(folder, { recursive: true });
    for (const n of ["DJI_0007.MOV", "DJI_0012.MOV", "DJI_0012.JPG", "notes.txt"]) writeFileSync(join(folder, n), "");
    if (o.taken) writeFileSync(join(folder, "DJI_0013.WAV"), "mine");
  }
  if (o.card !== false) {
    mkdirSync(join(root, "proc/asound/card1"), { recursive: true });
    mkdirSync(join(root, "dev/snd"), { recursive: true });
    writeFileSync(join(root, "proc/asound/card1/usbid"), "2ca3:4011\n");
    writeFileSync(join(root, "dev/snd/pcmC1D0c"), "");
  }
  const status = join(root, "analog.status");
  writeFileSync(status, o.analog ? "state=viewing\nlink=1\n" : "state=digital\nlink=0\n");
  const start = now() + 0.5, zero = start + o.zero;
  const p = spawn(DRIVER, [], { stdio: ["pipe", "pipe", "pipe"], env: { ...process.env, TG_ROOT: root, DATA: data, DVRAUDIO_BIN: BIN, WITH_DVR: o.on === false ? "0" : "1",
    DVRAUDIO_ANALOG_STATUS: status, FAKE_PCM: "click", FAKE_CLICKS: (o.clicks ?? []).map((c) => zero + c).join(",") || "0",
    ...(o.ppm ? { FAKE_PPM: String(o.ppm) } : {}), ...(o.clockMs ? { DVRAUDIO_CLOCK_MIN_MS: String(o.clockMs) } : {}),
    DVRAUDIO_SPEED_MIN_MS: String(o.speedMs ?? 1000),
    ...(o.away ? { FAKE_AWAY: o.away.map((a) => zero + a).join(",") } : {}),
    ...(o.xrun ? { FAKE_XRUN: o.xrun.map((a) => zero + a).join(",") } : {}) } });
  let out = "", err = "";
  p.stdout.on("data", (d) => (out += d));
  p.stderr.on("data", (d) => (err += d));
  const at = async (t: number, line: string) => { await sleep(Math.max(0, (t - now()) * 1000)); p.stdin.write(line + "\n"); };
  const id = o.background ? 1 : 0;
  if (o.early) writeFileSync(join(folder, "DJI_0013.MOV"), "");
  await at(start, `S ${id} 2`);
  await at(start + 0.02, `S ${id} 3`);
  let killed = false;
  if (o.times !== false) for (let t = Math.max(zero + 0.5, start + 0.1); t < start + o.length; t += 0.5) {
    await sleep(Math.max(0, (t - now()) * 1000));
    if (o.kill && !killed && now() > start + o.kill) {
      const part = readdirSync(data).find((f) => /^dvr-\d+\.part$/.test(f))!;
      process.kill(Number(/\d+/.exec(part)![0]), "SIGKILL");
      killed = true;
    }
    const late = t > zero + 1 && t < zero + 1.6 ? 0.15 : 0;              // one message late, as seen on the goggles
    p.stdin.write(`T ${id} ${Math.round((now() - zero - late) * 1000)}\n`);
  }
  await at(start + o.length, `S ${id} 4`);
  const vids = o.videos ?? (o.video ? [o.video] : o.sd === false ? [] : [0]);
  vids.forEach((v, i) => writeFileSync(join(folder, `DJI_00${13 + i}.MOV`), v ? mov(v) : ""));
  await at(start + o.length + 0.3, `S ${id} 1`);
  if (o.retimed) { await sleep(600); writeFileSync(join(folder, "DJI_0013.MOV"), mov(o.retimed)); }
  await sleep(700);
  if (o.on !== false && !o.background && !o.kill) for (let i = 0; i < 60 && !existsSync(join(data, "last-dvr.txt")); i++) await sleep(100);
  await sleep(200 + (o.linger ?? 0));
  const exit = once(p, "exit");
  p.stdin.end();
  await exit;
  const last = existsSync(join(data, "last-dvr.txt")) ? readFileSync(join(data, "last-dvr.txt"), "utf8") : "";
  const sd = o.sd === false ? [] : readdirSync(folder).filter((f) => !/^DJI_00\d\d\.(MOV|JPG)$|^notes/.test(f));
  const kept = readdirSync(data).filter((f) => f !== "last-dvr.txt" && f !== "status");
  const file = sd.length && !o.taken ? join(folder, sd[0]) : kept.length ? join(data, kept[0]) : null;
  const b = file && !file.endsWith(".part") ? readFileSync(file) : null;
  const home = existsSync(join(data, "status")) ? readFileSync(join(data, "status"), "utf8") : "";
  return { status: home, wav: b ? parse(b) : null, rate: b ? b.readUInt32LE(24) : 0, sd, kept, last, out, err, root };
}

/** A video as DJI lays it out, without its pictures: what its header tells is its length. */
function mov(seconds: number): Buffer {
  const atom = (type: string, body: Buffer) => { const h = Buffer.alloc(8); h.writeUInt32BE(8 + body.length); h.write(type, 4, "latin1"); return Buffer.concat([h, body]); };
  const mvhd = Buffer.alloc(100);
  mvhd.writeUInt32BE(60000, 12);
  mvhd.writeUInt32BE(Math.round(seconds * 60000), 16);
  return Buffer.concat([atom("ftyp", Buffer.alloc(12)), atom("wide", Buffer.alloc(0)), atom("mdat", Buffer.alloc(5000)), atom("moov", atom("mvhd", mvhd))]);
}

/** The chunks of a WAV file; its samples as players see them. */
function parse(b: Buffer) {
  assert.equal(b.toString("latin1", 0, 4) + b.toString("latin1", 8, 12), "RIFFWAVE");
  assert.equal(b.readUInt32LE(4), b.length - 8);
  for (let p = 12; p < b.length; p += 8 + b.readUInt32LE(p + 4))
    if (b.toString("latin1", p, p + 4) === "data") {
      assert.equal(p + 8 + b.readUInt32LE(p + 4), b.length);
      return new Int16Array(b.buffer.slice(b.byteOffset + p + 8, b.byteOffset + b.length));
    }
  assert.fail("no data chunk");
}

/** Where the clicks begin, in s of a player that plays `rate` samples a second. */
function clicks(wav: Int16Array, rate = 48000): number[] {
  const r: number[] = [];
  for (let i = 0, quiet = 1e9; i < wav.length; i++) {
    if (Math.abs(wav[i]) < 1000) { quiet++; continue; }
    if (quiet > 480) r.push(i / rate);
    quiet = 0;
  }
  return r;
}

/** `want`: s after the DVR's zero; pictures are `late` ms later than their sound, and the sound is moved to them. */
function near(got: number[], want: number[], ms = 25, late = contract.sync.late_ms_o4) {
  want = want.map((w) => w + late / 1000);
  assert.equal(got.length, want.length, `${got} for ${want}`);
  got.forEach((g, i) => assert.ok(Math.abs(g - want[i]) * 1000 < ms, `${got} for ${want}`));
}

const about = (got: number, want: number, hz: number, why = "") => assert.ok(Math.abs(got - want) <= hz, `${got} Hz, not about ${want}: ${why}`);

for (const zero of [1.87, 0.04])
  test(`a video that begins ${zero} s after the start: the sound begins with it, next to it on the card`, async () => {
    const r = await dvr({ zero, length: zero + 4, clicks: [0.2, 1, 3] });
    assert.deepEqual([r.sd, r.kept], [["DJI_0013.WAV"], []], r.last + r.err);
    near(clicks(r.wav!), [0.2, 1, 3]);
    assert.ok(Math.abs(r.wav!.length / 48000 - 4.095) < 0.1, `${r.wav!.length / 48000} s`);
    assert.match(r.last, /loudest 6 dB below maximum, 0 gaps\nO4: in sync, .*\nSaved on the SD card as DJI_0013\.WAV/);
    assert.match(r.out, /busy=1 left=1/);                       // awake while it records, and only then
    const [, states, times] = /states=(\d+) times=(\d+)/.exec(r.out)!;
    assert.ok(states === "4" && Number(times) > 5, r.out);      // DJI's own functions are still called
  });

// 4 s from the video's beginning to the stop; DJI's file is video_extra_ms longer than that
const EXTRA = contract.sync.video_extra_ms_o4 / 1000;
for (const [what, video, rate, says] of [
  ["as long as the recording", 4 + EXTRA, 48000, "at the video's speed \\([+-]0\\.[0-3]\\d %\\)"],
  ["2 % short, so it plays 2 % fast", 4 / 1.02 + EXTRA, 48960, "at the video's speed \\(\\+[12]\\.\\d\\d %\\)"],
  ["of another length", 9, 48000, "speed not checked"]] as const)
  test(`a video ${what}: about ${rate} Hz`, async () => {
    const r = await dvr({ zero: 0.5, length: 4.5, clicks: [1], video });
    about(r.rate, rate, what === "of another length" ? 0 : 150, r.last + r.err);
    near(clicks(r.wav!, r.rate), [1]);
    assert.match(r.last, new RegExp(says));
  });

test("a video whose times the analog mod corrects after the stop: its last length counts", async () => {
  const r = await dvr({ zero: 0.5, length: 4.5, clicks: [1], video: 4 / 1.02 + EXTRA, retimed: 4 + EXTRA });
  about(r.rate, 48000, 150, r.last + r.err);
});

test("a recording too short to tell its speed keeps the microphone's", async () => {
  const r = await dvr({ zero: 0.5, length: 4.5, clicks: [1], video: 4 / 1.02 + EXTRA, speedMs: 30000 });
  assert.equal(r.rate, 48000, r.last + r.err);
  assert.match(r.last, /too short to check the speed/);
});

test("analog: its videos' own extra length", async () => {
  const r = await dvr({ zero: 0.5, length: 4.5, clicks: [1], video: 4 + contract.sync.video_extra_ms_analog / 1000, analog: true });
  about(r.rate, 48000, 150, r.last + r.err);
});

test("a video file DJI opened before it said it records is still this recording's", async () => {
  const r = await dvr({ zero: 0.5, length: 4.5, clicks: [1], video: 4 + EXTRA, early: true });
  assert.deepEqual(r.sd, ["DJI_0013.WAV"], r.last);
  assert.match(r.last, /Saved on the SD card as DJI_0013\.WAV/);
});

test("a recording DJI split into two files: one WAV named after the first, at the speed of both", async () => {
  const r = await dvr({ zero: 0.5, length: 4.5, clicks: [1, 3], videos: [2.5, 1.5 + EXTRA] });
  assert.deepEqual([r.sd, r.kept], [["DJI_0013.WAV"], []], r.last + r.err);
  about(r.rate, 48000, 150, r.last);
  assert.match(r.last, /for all its files/);
});

test("a microphone whose clock runs fast: measured, and the sound slowed to the goggles' time", async () => {
  const r = await dvr({ zero: 0.5, length: 6.5, clicks: [1, 5], ppm: 800, clockMs: 3000, video: 6 + EXTRA });
  about(r.rate, 48038, 15, r.last + r.err);
  near(clicks(r.wav!, r.rate), [1, 5]);
});

test("a measurement over less sound than asked for is not used", async () => {
  const r = await dvr({ zero: 0.5, length: 4.5, clicks: [1], ppm: 800, clockMs: 60000, video: 9 });
  assert.equal(r.rate, 48000, r.last + r.err);
});

test("analog: its pictures' own lateness", async () => {
  const r = await dvr({ zero: 0.5, length: 3, clicks: [1], analog: true });
  near(clicks(r.wav!, r.rate), [1], 25, contract.sync.late_ms_analog);
  assert.match(r.last, /^analog: in sync/m);
  assert.match(r.err, /the DVR starts: analog/);
});

// cut off before the beginning is fixed (dvr.freeze_times): the file begins pad_ms before the DVR's start
test("a recorder cut off, as by a power cut: its file plays, and the next recording keeps it", async () => {
  const r = await dvr({ zero: 0.3, length: 7.5, clicks: [1], kill: 6.5 });
  const part = r.kept.find((f) => f.endsWith(".part"));
  assert.ok(part, r.kept.join());
  const next = await dvr({ zero: 0.3, length: 2, clicks: [1], root: r.root });
  const mine = join(r.root, "mnt/media_rw/sdcard0", contract.mic.sd_dir);
  const kept = readdirSync(mine);
  assert.equal(kept.length, 1, kept.join());
  assert.match(kept[0], /^dvr-recovered-\d{8}-\d{6}\.WAV$/);
  const wav = parse(readFileSync(join(mine, kept[0])));
  assert.ok(wav.length / 48000 > 5, `${wav.length / 48000} s`);
  near(clicks(wav), [contract.dvr.pad_ms / 1000 + 0.3 + 1], 25, 0);
  assert.ok(!readdirSync(join(r.root, "out")).some((f) => f.endsWith(".part")), next.kept.join());
});

test("sound that stops for a moment: one gap, logged, the rest in its place", async () => {
  const r = await dvr({ zero: 0.5, length: 5.5, clicks: [0.5, 2, 4], xrun: [1.5, 2.5] });
  near(clicks(r.wav!), [0.5, 4]);
  assert.match(r.last, /1 gaps/);
  const log = join(r.root, "data/tinkerglass/log");
  assert.match(readdirSync(log).map((f) => readFileSync(join(log, f), "utf8")).join(""), /a gap at \d+\.\d s: the microphone's sound stopped/);
});

test("a microphone that goes away and comes back: silence between, the rest in its place", async () => {
  const r = await dvr({ zero: 0.5, length: 5.5, clicks: [0.5, 2, 4], away: [1.5, 2.5] });
  near(clicks(r.wav!), [0.5, 4]);
  assert.match(r.last, /1 gaps/);
});

test("no card: the file stays on the goggles", async () => {
  const r = await dvr({ zero: 0.3, length: 2.5, clicks: [1], sd: false });
  near(clicks(r.wav!), [1]);
  assert.match(r.kept.join(), /^dvr-\d{8}-\d{6}\.WAV$/);
});

test("a file of that name on the card is not replaced", async () => {
  const r = await dvr({ zero: 0.3, length: 2.5, clicks: [1], taken: true });
  near(clicks(r.wav!), [1]);
  assert.match(r.kept.join(), /^dvr-.*-DJI_0013\.WAV$/);
  assert.match(r.last, /SD card: File exists/);
});

test("the DVR told no time: kept, and said to be not aligned", async () => {
  const r = await dvr({ zero: 0.3, length: 2, times: false });
  assert.ok(r.wav);
  assert.match(r.last, /Not aligned/);
});

test("no microphone: no file, and it says why", async () => {
  const r = await dvr({ zero: 0.3, length: 2, card: false });
  assert.deepEqual([r.sd, r.kept], [[], []]);
  assert.match(r.last, /Nothing recorded\nNo microphone/);
});

test("switched off, or DJI's background clips: nothing is recorded", async () => {
  for (const o of [{ on: false }, { background: true }]) {
    const r = await dvr({ zero: 0.3, length: 1.5, ...o });
    assert.deepEqual([r.sd, r.kept, r.last], [[], [], ""]);
    assert.match(r.out, /busy=0/);
  }
});

test("the microphone test's request keeps the goggles awake, and only while it is fresh", async () => {
  const root = join(TMP, "awake"), data = join(root, "out");
  mkdirSync(data, { recursive: true });
  writeFileSync(join(data, "awake"), "1\n");
  const p = spawn(DRIVER, [], { stdio: ["pipe", "pipe", "ignore"], env: { ...process.env, TG_ROOT: root, DATA: data, DVRAUDIO_BIN: BIN, WITH_DVR: "1" } });
  let out = "";
  p.stdout.on("data", (d) => (out += d));
  await sleep(6500);                                         // fresh for 3 s, then stale
  p.stdin.end();
  await once(p, "exit");
  assert.match(out, /busy=[1-9]\d* left=1/);
});

test("the Home row tells how the last recording went", async () => {
  const saved = await dvr({ zero: 0.5, length: 4.5, clicks: [1], video: 4 + EXTRA, linger: 1500 });
  assert.match(saved.status, /^pid=\d+\nstart=\d+\ntone=green\nvalue=Saved DJI_0013\.WAV\ndetail=4\.\d s, O4: in sync\n$/, saved.status);
  const none = await dvr({ zero: 0.3, length: 2, card: false, linger: 1500 });
  assert.match(none.status, /tone=red\nvalue=No microphone\n/, none.status);
  const off = await dvr({ zero: 0.3, length: 1.5, on: false, linger: 1500 });
  assert.match(off.status, /tone=grey\nvalue=Off\n/, off.status);
});

test("the goggles' UI ends while recording: what there is is saved", async () => {
  const root = join(TMP, "ui"), data = join(root, "out");
  for (const d of ["proc/asound/card1", "dev/snd", "data/tinkerglass/log", "out"]) mkdirSync(join(root, d), { recursive: true });
  writeFileSync(join(root, "proc/asound/card1/usbid"), "2ca3:4011\n");
  writeFileSync(join(root, "dev/snd/pcmC1D0c"), "");
  const p = spawn(DRIVER, [], { stdio: ["pipe", "ignore", "ignore"], env: { ...process.env, TG_ROOT: root, DATA: data, DVRAUDIO_BIN: BIN, WITH_DVR: "1", FAKE_PCM: "tone",
    DVRAUDIO_ANALOG_STATUS: join(root, "none") } });
  await sleep(400);
  p.stdin.write("S 0 2\nS 0 3\n");
  for (let i = 1; i <= 3; i++) { await sleep(500); p.stdin.write(`T 0 ${i * 500}\n`); }
  p.kill("SIGKILL");
  await once(p, "exit");
  await sleep(700);
  const files = readdirSync(data).filter((f) => f.endsWith(".WAV"));
  assert.equal(files.length, 1);
  assert.ok(parse(readFileSync(join(data, files[0]))).length > 48000);
  assert.match(readFileSync(join(data, "last-dvr.txt"), "utf8"), /the goggles' UI ended/);
});
