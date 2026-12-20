// Host test suite for bfconfig (Betaflight Configurator mod).
// Runs natively on Linux with cc (and under ASan/UBSan when TG_ASAN=1).
import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync, type ChildProcess } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { createInterface } from "node:readline";
import { fileURLToPath } from "node:url";
import { validateManifest } from "../../../host/core/src/mod/manifest.ts";
import { killAll, tmpDir } from "../../../host/leftovers.ts";
import { ccSanitized, linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;

const MOD = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const REPO = resolve(MOD, "../..");
const FONTS = join(REPO, "device/lib/ui/font");
const TMP = tmpDir("bfconfig-");

const DRIVER_BIN = join(TMP, "bfconfig_test_driver");
const APP_BIN = join(TMP, "bfconfig");
const MOCK_PTY_BIN = join(TMP, "mock_fc_pty");

function compileMulti(bin: string, srcs: string[], extraFlags: string[] = []): void {
  const asan = process.env.TG_ASAN === "1" ? ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] : [];
  execFileSync("cc", [
    ...asan,
    "-DTG_HOST",
    "-O1",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-Wno-unused-parameter",
    "-Wno-format-truncation",
    "-std=gnu11",
    "-I", join(REPO, "device/sdk"),
    "-I", join(REPO, "device/runtime/common"),
    "-I", join(REPO, "device/lib/ui"),
    "-I", MOD,
    ...extraFlags,
    "-o", bin,
    ...srcs,
    "-lm",
    "-lpthread",
  ], { stdio: "inherit" });
}

before(() => {
  const uiSrcs = [
    join(REPO, "device/lib/ui/ui.c"),
    join(REPO, "device/lib/ui/draw.c"),
    join(REPO, "device/runtime/common/tgc.c"),
  ];
  compileMulti(DRIVER_BIN, [
    join(MOD, "test/bfconfig_test_driver.c"),
    join(MOD, "test/mock_fc.c"),
    join(MOD, "msp.c"),
    join(MOD, "ui.c"),
    ...uiSrcs,
  ]);
  compileMulti(APP_BIN, [
    join(MOD, "main.c"),
    join(MOD, "msp.c"),
    join(MOD, "ui.c"),
    ...uiSrcs,
  ]);
  compileMulti(MOCK_PTY_BIN, [
    join(MOD, "test/mock_fc_pty.c"),
    join(MOD, "test/mock_fc.c"),
    join(MOD, "msp.c"),
  ]);
  // Smoke-check ccSanitized helper import stays referenced cleanly.
  assert.equal(typeof ccSanitized, "function");
});

after(() => rmSync(TMP, { recursive: true, force: true }));

interface MockProc {
  proc: ChildProcess;
  ptyPath: string;
  send: (cmd: string) => Promise<string>;
  stop: () => Promise<string>;
}

async function startMockPty(args: string[] = []): Promise<MockProc> {
  const proc = spawn(MOCK_PTY_BIN, args, { stdio: ["pipe", "pipe", "inherit"] });
  const rl = createInterface({ input: proc.stdout! });
  const lines: string[] = [];
  let waitLine: ((line: string) => void) | null = null;

  rl.on("line", (line) => {
    if (waitLine) {
      const fn = waitLine;
      waitLine = null;
      fn(line);
    } else {
      lines.push(line);
    }
  });

  const nextLine = (): Promise<string> => new Promise((resolveLine, rejectLine) => {
    if (lines.length > 0) {
      resolveLine(lines.shift()!);
      return;
    }
    const timer = setTimeout(() => rejectLine(new Error("mock_fc_pty line timeout")), 5000);
    waitLine = (line) => { clearTimeout(timer); resolveLine(line); };
  });

  const first = await nextLine();
  assert.match(first, /^PTY=\/dev\/pts\/\d+$/, `unexpected mock_fc_pty greeting: ${first}`);
  const ptyPath = first.slice(4);

  return {
    proc,
    ptyPath,
    send: async (cmd: string) => {
      proc.stdin!.write(`${cmd}\n`);
      return nextLine();
    },
    stop: async () => {
      let stats = "";
      try {
        proc.stdin!.write("quit\n");
        stats = await nextLine();
      } catch {
        // Process may already be exiting.
      } finally {
        rl.close();
        await killAll([proc]);
      }
      return stats;
    },
  };
}

function makeTestRoot(): string {
  const root = mkdtempSync(join(TMP, "root-"));
  for (const d of ["config", "run/display", "log"]) {
    mkdirSync(join(root, "data/tinkerglass", d), { recursive: true });
  }
  return root;
}

test("mod.json satisfies schema 3 manifest validation", () => {
  const raw = JSON.parse(readFileSync(join(MOD, "mod.json"), "utf8"));
  const m = validateManifest(raw, join(MOD, "mod.json"));
  assert.equal(m.schema, 3);
  assert.equal(m.id, "bfconfig");
  assert.equal(m.name, "BF Configurator");
  assert.equal(m.version, "0.2.1");
  assert.deepEqual(m.authors, ["kalabayevaltair"]);
  assert.equal(m.links?.source, "https://github.com/kalabayevaltair/tinkerglass-mod-bfconfig");
  assert.ok(m.capabilities && m.capabilities.length >= 2);
  assert.ok(m.build?.bins?.bfconfig?.use?.includes("ui"));
  assert.ok(m.images && m.images.length >= 5);
  for (const img of m.images) {
    assert.ok(existsSync(join(MOD, img)), `missing declared screenshot: ${img}`);
  }
});

test("C unit, safety barrier, PTY read/modify/save, reconnect, and font-metric layout suite", () => {
  const root = makeTestRoot();
  const r = spawnSync(DRIVER_BIN, [], {
    env: { ...process.env, TG_ROOT: root, TG_UI_FONTS: FONTS, TG_UI_KEYS: "" },
    encoding: "utf8",
    timeout: 30000,
  });
  assert.equal(r.status, 0, `driver failed:\n${r.stdout}\n${r.stderr}`);
  assert.match(r.stdout, /ALL PASSED/);
});

test("E2E bfconfig binary drives Name/VTX/Rates/PID/Profiles/Battery/AccCal over PTY with TG_UI_DUMP", async () => {
  const mock = await startMockPty();
  const root = makeTestRoot();
  const dumpDir = mkdtempSync(join(TMP, "dump-"));
  try {
    // Key sequence:
    // 1. Status (row 0 = Pilot Name "BFQUAD"): edit -> "CFQUAD", row 1 Save Name (EEPROM)
    // 2. RIGHT -> VTX: Band R->A, Channel 5->6, Pit ON, Save EEPROM
    // 3. RIGHT -> Rates: row 0 switch Rate Profile 1->2, row 1 Roll RC 120->121,
    //    row 10 Thr Clip->Scale, row 11 Pct 80->86%, row 13 Save EEPROM
    // 4. RIGHT -> PID: row 0 switch PID Profile 1->2, row 1 Roll P 55->56, row 11 Save EEPROM
    // 5. RIGHT -> Battery: Min 3.30->3.29, Warn 3.50->3.51, Max 4.30->4.32, Cap 1300->1410, row 5 Save EEPROM
    // 6. RIGHT -> Actions: row 1 Calibrate Acc -> Confirm -> executes pending calib ->
    //    row 2 Reboot FC -> Confirm dialog -> BACK (cancel) -> BACK (exit)
    const keys = [
      "OK", "UP", "OK",                                                 // Pilot Name "BFQUAD" -> "CFQUAD"
      "DOWN", "OK",                                                     // Row 1 Save Name (EEPROM)
      "RIGHT",                                                          // VTX tab
      "OK", "RIGHT", "OK",                                              // Band R -> A
      "DOWN", "OK", "RIGHT", "OK",                                      // Channel 5 -> 6
      "DOWN", "DOWN", "OK",                                             // Pit Mode OFF -> ON
      "DOWN", "DOWN", "OK",                                             // Save VTX to EEPROM
      "RIGHT",                                                          // Rates tab
      "OK", "RIGHT", "OK",                                              // Row 0 Rate Profile 1 -> 2
      "DOWN", "OK", "RIGHT", "OK",                                      // Row 1 Roll RC Rate 120 -> 121
      "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", // Row 10 Throttle Limit
      "OK", "LEFT", "OK",                                               // Clip -> Scale
      "DOWN", "OK", "UP", "RIGHT", "OK",                                // Row 11 Limit Percent 80 -> 85 -> 86
      "DOWN", "DOWN", "OK",                                             // Row 13 Save Rates + Throttle Limit
      "RIGHT",                                                          // PID tab
      "OK", "RIGHT", "OK",                                              // Row 0 PID Profile 1 -> 2
      "DOWN", "OK", "RIGHT", "OK",                                      // Row 1 Roll P 55 -> 56
      "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "OK", // Row 11 Save PID
      "RIGHT",                                                          // Battery tab
      "OK", "LEFT", "OK",                                               // Row 0 Min Cell 3.30 -> 3.29 V
      "DOWN", "OK", "RIGHT", "OK",                                      // Row 1 Warn Cell 3.50 -> 3.51 V
      "DOWN", "OK", "RIGHT", "RIGHT", "OK",                             // Row 2 Max Cell 4.30 -> 4.32 V
      "DOWN", "OK", "UP", "RIGHT", "OK",                                // Row 3 Capacity 1300 -> 1410 mAh
      "DOWN", "DOWN", "OK",                                             // Row 5 Save Battery to EEPROM
      "RIGHT",                                                          // Actions tab
      "DOWN", "OK", "LEFT", "OK",                                       // Row 1 Calibrate Acc -> Confirm
      "DOWN", "OK",                                                     // Row 2 Reboot FC -> Confirm dialog
      "BACK", "BACK",                                                   // Cancel dialog -> Exit
    ].join(",");

    const r = spawnSync(APP_BIN, [], {
      env: {
        ...process.env,
        TG_ROOT: root,
        TG_UI_FONTS: FONTS,
        TG_UI_KEYS: keys,
        TG_UI_DUMP: join(dumpDir, "frame-%03d.ppm"),
        BFCONFIG_PORT: mock.ptyPath,
      },
      encoding: "utf8",
      timeout: 20000,
    });
    assert.equal(r.status, 0, `bfconfig failed:\n${r.stdout}\n${r.stderr}`);

    const stats = await mock.send("stats");
    assert.match(stats, /name=CFQUAD /, `unexpected Pilot Name state: ${stats}`);
    assert.match(stats, /band=1 ch=6 pwr=3 pit=1/, `unexpected VTX state: ${stats}`);
    assert.match(stats, /pid_prof=1 rate_prof=1 /, `unexpected Profile state: ${stats}`);
    assert.match(stats, /r_rc=121 /, `unexpected Rates state: ${stats}`);
    assert.match(stats, /tl_type=1 tl_pct=86 /, `unexpected Throttle Limit state: ${stats}`);
    assert.match(stats, /p_r=56 /, `unexpected PID state: ${stats}`);
    assert.match(stats, /bat_min=329 bat_warn=351 bat_max=432 bat_cap=1410 vsrc=1 isrc=3/, `unexpected Battery state: ${stats}`);
    assert.match(
      stats,
      /set_name=1 set_bat=1 set_vtx=1 set_rc=1 set_pid=1 sel_set=2 acc_cal=1 eeprom=5 reboot=0 dfu=0/,
      `unexpected counters: ${stats}`,
    );

    const frames = readdirSync(dumpDir).filter((f) => f.endsWith(".ppm")).sort();
    assert.ok(frames.length >= 15, `expected dumped PPM frames, got ${frames.length}`);
    const firstPpm = readFileSync(join(dumpDir, frames[frames.length - 1]));
    assert.equal(firstPpm.subarray(0, 13).toString("ascii"), "P6\n1920 1080\n");
  } finally {
    await mock.stop();
  }
});

test("E2E bfconfig binary refuses all writes, profile switches, and acc calib while mock FC is ARMED", async () => {
  const mock = await startMockPty(["--armed"]);
  const root = makeTestRoot();
  try {
    // Status -> edit Pilot Name & Save; VTX -> Save; Rates -> Profile switch & Save;
    // PID -> Profile switch & Save; Battery -> edit & Save; Actions -> Calibrate Acc & DFU
    const keys = [
      "OK", "UP", "OK", "DOWN", "OK",               // Edit Pilot Name & Save Name (blocked!)
      "RIGHT",
      "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "OK", // VTX Save to EEPROM (blocked!)
      "RIGHT",                                      // Rates tab
      "OK",                                         // Row 0 Rate Profile switch (blocked!)
      "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", // Row 10 Throttle Limit
      "OK", "RIGHT", "OK",                          // Scale -> Clip locally
      "DOWN", "DOWN", "DOWN", "OK",                 // Row 13 Save Rates (blocked!)
      "RIGHT",                                      // PID tab
      "OK",                                         // Row 0 PID Profile switch (blocked!)
      "RIGHT",                                      // Battery tab
      "OK", "LEFT", "OK",                           // Edit Min Cell locally
      "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "OK", // Row 5 Save Battery (blocked!)
      "RIGHT",                                      // Actions tab
      "DOWN", "OK",                                 // Row 1 Calibrate Acc (blocked!)
      "DOWN", "DOWN", "OK",                         // Row 3 Enter DFU (blocked!)
      "BACK",
    ].join(",");

    const r = spawnSync(APP_BIN, [], {
      env: {
        ...process.env,
        TG_ROOT: root,
        TG_UI_FONTS: FONTS,
        TG_UI_KEYS: keys,
        BFCONFIG_PORT: mock.ptyPath,
      },
      encoding: "utf8",
      timeout: 15000,
    });
    assert.equal(r.status, 0, `bfconfig armed run failed:\n${r.stdout}\n${r.stderr}`);
    const stats = await mock.send("stats");
    assert.match(stats, /writes=0 armed=1/, `armed FC received write commands: ${stats}`);
    assert.ok(existsSync(join(root, "data/tinkerglass/log")));
  } finally {
    await mock.stop();
  }
});
