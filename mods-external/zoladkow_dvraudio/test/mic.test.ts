// The Record mic program against a pretended receiver.
// Run: from a tinkerglass checkout with this mod in mods-external/dvraudio: tsx --test mods-external/dvraudio/test/mic.test.ts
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
const TMP = tmpDir("dvraudio-"), BIN = join(TMP, "mic");

before(() => {
  const ui = join(REPO, "device/lib/ui"), common = join(REPO, "device/runtime/common");
  execFileSync("cc", ["-O1", "-Wall", "-Wextra", "-std=gnu11", "-DTG_HOST", "-Wl,--wrap=ioctl,--wrap=read,--wrap=close",
    ...[join(MOD, "gen"), join(REPO, "device/sdk"), common, ui].flatMap((d) => ["-I", d]), "-o", BIN,
    join(MOD, "rec/main.c"), join(MOD, "rec/record.c"), join(MOD, "test/fake_pcm.c"), join(ui, "ui.c"), join(ui, "draw.c"), join(common, "tgc.c"),
    "-lm", "-lpthread"], { stdio: "inherit" });
});
after(() => rmSync(TMP, { recursive: true, force: true }));

type Take = { wav: Buffer | null; log: string };

/** Sends each key after its wait (ms); the saved WAV and the log. */
async function record(mode: string, keys: [number, string][], card = true, sd = false, env: Record<string, string> = {}): Promise<Take> {
  const root = join(TMP, `${mode}${card}${sd}`), data = join(root, "out"), log = join(root, "data/tinkerglass/log");
  const mine = join(root, "mnt/media_rw/sdcard0", JSON.parse(readFileSync(join(MOD, "contract.json"), "utf8")).mic.sd_dir);
  for (const d of [data, log, join(root, "data/tinkerglass/run/display")]) mkdirSync(d, { recursive: true });
  if (sd) mkdirSync(join(root, "mnt/media_rw/sdcard0"), { recursive: true });
  if (card) {
    mkdirSync(join(root, "proc/asound/card1"), { recursive: true });
    mkdirSync(join(root, "dev/snd"), { recursive: true });
    writeFileSync(join(root, "proc/asound/card1/usbid"), "2ca3:4011\n");
    writeFileSync(join(root, "dev/snd/pcmC1D0c"), "");
  }
  const p = spawn(BIN, [], { stdio: ["pipe", "inherit", "inherit"], env: { ...process.env, ...env, FAKE_PCM: mode, TG_ROOT: root, TG_DATA_DIR: data,
    TG_UI_KEYS: "-", TG_UI_FONTS: join(REPO, "device/lib/ui/font"), TG_UI_DUMP: process.env.DVRAUDIO_DUMP ? join(process.env.DVRAUDIO_DUMP, `${mode}${card}-%03d.ppm`) : "" } });
  const exit = once(p, "exit");
  for (const [ms, key] of keys) { await sleep(ms); p.stdin.write(`${key}\n`); }
  assert.equal((await exit)[0], 0);
  const dir = sd ? mine : data, files = existsSync(dir) ? readdirSync(dir) : [];
  return { wav: files.length ? readFileSync(join(dir, files[0])) : null, log: readdirSync(log).map((f) => readFileSync(join(log, f), "utf8")).join("") };
}

const seconds = (wav: Buffer) => (wav.length - 44) / (48000 * 6);

test("ten seconds of a tone, whole and in order", async () => {
  const { wav, log } = await record("tone", [[300, "OK"], [11_000, "BACK"]]);
  assert.ok(wav, log);
  assert.equal(wav.toString("latin1", 0, 4) + wav.toString("latin1", 8, 16), "RIFFWAVEfmt ");
  assert.deepEqual([wav.readUInt32LE(4), wav.readUInt16LE(22), wav.readUInt32LE(24), wav.readUInt16LE(34), wav.readUInt32LE(40)],
    [wav.length - 8, 2, 48000, 24, wav.length - 44]);
  assert.equal(seconds(wav), 10);
  for (let i = 0; i < 480_000; i++) assert.equal(wav.readIntLE(44 + i * 6, 3), Math.floor(i / 48) % 2 ? 0x400000 : -0x400000, `frame ${i}`);
  assert.match(log, /Sound recorded; 10\.0 s, 2 channels, 24 bits, loudest 6 dB below maximum, 0 gaps/);
});

test("silence is told apart from sound", async () => {
  assert.match((await record("silence", [[300, "OK"], [11_000, "BACK"]])).log, /Only silence/);
});

test("a microphone that goes away leaves what it sent", async () => {
  const { wav, log } = await record("gone", [[300, "OK"], [2000, "BACK"]]);
  assert.ok(wav && seconds(wav) > 0.8 && seconds(wav) < 1.1, log);
  assert.match(log, /the microphone went away/);
});

test("sound that stops for a moment is a gap, and the recording goes on", async () => {
  const t = Number(process.hrtime.bigint()) / 1e9;       // CLOCK_MONOTONIC, as the program
  const { wav, log } = await record("tone", [[300, "OK"], [12_500, "BACK"]], true, false, { FAKE_XRUN: `${t + 2},${t + 2.3}` });
  assert.ok(wav && Math.abs(seconds(wav) - 10) < 0.01, log);
  assert.match(log, /a gap at 1\.\d s: the microphone's sound stopped/);
  assert.match(log, /the microphone is back after/);
  assert.match(log, /Sound recorded; 10\.0 s, .*, 1 gaps/);
});

test("while it records, it asks for the goggles to be kept awake, and no longer after", async () => {
  const run = join(TMP, "run-awake");
  mkdirSync(run, { recursive: true });
  const seen: boolean[] = [];
  const take = record("tone", [[300, "OK"], [3000, "BACK"], [2500, "BACK"]], true, false, { TG_RUN_DIR: run });   // records 0.3 to 3.3 s
  for (const wait of [1200, 1600, 1700]) { await sleep(wait); seen.push(existsSync(join(run, "awake"))); }        // at 1.2, 2.8, 4.5 s
  await take;
  assert.deepEqual(seen, [true, true, false]);
});

test("no sound arriving ends the recording and saves nothing", async () => {
  const { wav, log } = await record("stall", [[300, "OK"], [3000, "BACK"]]);
  assert.equal(wav, null);
  assert.match(log, /no sound arrived/);
});

test("without a microphone OK records nothing", async () => {
  assert.equal((await record("tone", [[300, "OK"], [300, "BACK"]], false)).wav, null);
});

test("with an SD card the test goes to the mod's own folder on it", async () => {
  const { wav, log } = await record("tone", [[300, "OK"], [11_000, "BACK"]], true, true);
  assert.ok(wav && seconds(wav) === 10, log);
  assert.match(log, /Saved on the SD card as DVRAUDIO\/mic-\d{8}-\d{6}\.wav/);
});
