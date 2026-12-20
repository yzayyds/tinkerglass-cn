// The manifest, the C core's pure parts, and the program against a fake duss_shell.
import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync } from "node:child_process";
import { once } from "node:events";
import { chmodSync, existsSync, mkdirSync, readFileSync, statSync, utimesSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { leftovers, tmpDir } from "../../../host/leftovers.ts";
import { validateManifest } from "../../../host/core/src/mod/manifest.ts";
import manifest from "../mod.json" with { type: "json" };
import contract from "../contract.json" with { type: "json" };
import device from "../../../contract/device.json" with { type: "json" };

const { before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const SDK = resolve(HERE, "../../../device/sdk");
const TMP = tmpDir("clock-");
const CORE = join(TMP, "core-test");
const BIN = join(TMP, "clock");

before(() => {
  const flags = ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-DTG_CLOCK_HOST_TEST", "-I", SDK, "-I", resolve(HERE, "../gen")];
  execFileSync("cc", [...flags, "-o", CORE, join(HERE, "clock_test.c")]);
  execFileSync("cc", [...flags, "-o", BIN, resolve(HERE, "../src/clock.c")]);
});

test("the manifest and the panel agree", () => {
  assert.equal(validateManifest(manifest, "mods/clock/mod.json").id, "clock");
  assert.equal(contract.clock.id, manifest.id);
  assert.equal(manifest.menu[1].kind, "hidden");
  assert.match(readFileSync(join(HERE, "../web/Panel.svelte"), "utf8"), /const ENTRY = 1;/);
  assert.equal(manifest.config.ntp_server.default, contract.ntp.server_default);
  assert.equal(manifest.home?.status, contract.clock.home_file);
  assert.equal(contract.panel.result_path, `${device.paths.run}/${manifest.id}/${contract.clock.result_file}`);
});

test("core: payload bytes, duss_shell answers and NTP replies", () => {
  assert.equal(execFileSync(CORE, { timeout: 15000 }).toString(), `payload=ea070c100d262798fe
payload_positive=ea070c110108274a01
bad_year=-1 bad_offset=-1 before_1970=-1
whole_hours=300,-180,60
shown=2026-12-16 13:38:39 GMT-6
duss=ok
duss=sys_event_set_date returned result 1
duss=the date service call did not complete
duss=the date service gave no readable answer
ntp=ok,1797449920
ntp_2040=ok,2208988801
ntp_mode=not an NTP server reply
ntp_stratum=the NTP server is not synchronised (stratum 0)
ntp_echo=the NTP reply does not match the request
ntp_empty=the NTP reply has no time
ntp_silent=no NTP reply from 127.0.0.1: Connection timed out
`);
});

const DUSS_SHELL = `#!/bin/sh
echo "$*" >> "$TG_TEST_LOG"
if [ "$1" = config ]; then
  rm -f "$TG_CLOCK_DUSS_CONFIG"
  echo "0x0 0x0 0xe03 test diag" > "$TG_CLOCK_DUSS_CONFIG"
  touch "$TG_CLOCK_DUSS_TMP/dji_mb_ctrl_test.flock"
  exit 0
fi
case "$TG_TEST_MODE" in
  noanswer) echo "connector execute fail, ret=duss host no response"; exit 160;;
  result1) code=01;;
  slow) sleep 3; code=00;;
  hang) sleep 30; code=00;;
  *) code=00;;
esac
printf 'resp_msg: peer_host 0x1c01, resp_len 1, resp_data:\\n%s \\nfailed count: 0/1 v3_flag:0 \\n' "$code"
`;

/** A fresh folder with the fake duss_shell; run() starts the program in it and returns its report. */
function fixture(name: string, env: NodeJS.ProcessEnv = {}) {
  const root = join(TMP, name);
  mkdirSync(join(root, "run"), { recursive: true });
  mkdirSync(join(root, "tmp"), { recursive: true });
  writeFileSync(join(root, "duss_shell"), DUSS_SHELL, { mode: 0o755 });
  const files = { runDir: join(root, "run"), tmp: join(root, "tmp"), conf: join(root, "duss.conf"), log: join(root, "argv.log") };
  writeFileSync(files.log, "");
  const base: NodeJS.ProcessEnv = {
    PATH: process.env.PATH, TG_TEST_RUN: process.env.TG_TEST_RUN, TZ: "UTC", TG_RUN_DIR: files.runDir, TG_CONFIG_FILE: join(root, "clock.conf"),
    TG_CLOCK_DUSS_SHELL: join(root, "duss_shell"), TG_CLOCK_DUSS_CONFIG: files.conf, TG_CLOCK_DUSS_TMP: files.tmp,
    TG_TEST_LOG: files.log, ...env,
  };
  return {
    ...files,
    root,
    env: base,
    calls: () => readFileSync(files.log, "utf8").trim().split("\n").filter(Boolean),
    read: (name: string) => readFileSync(join(files.runDir, name), "utf8"),
    run(args: string[], extra: NodeJS.ProcessEnv = {}, status = 0) {
      const r = spawnSync(BIN, args, { env: { ...base, ...extra }, encoding: "utf8", timeout: 15000 });
      assert.equal(r.status, status, r.stderr);
      return Object.fromEntries(r.stdout.trim().split("\n").filter(Boolean).map((l) => [l.slice(0, l.indexOf("=")), l.slice(l.indexOf("=") + 1)]));
    },
  };
}

const now = () => Math.floor(Date.now() / 1000);

test("program: set sends the whole-hour payload through a temporary config and cleans up", () => {
  const f = fixture("set");
  const old = join(f.tmp, "dji_mb_ctrl_old.flock");
  writeFileSync(old, "");
  utimesSync(old, 1000, 1000);

  const report = f.run(["set", `--epoch=${now()}`, "--offset=-330", "--id=a1"]);
  assert.deepEqual([report.id, report.ok, report.offset_minutes, report.error], ["a1", "1", "-300", ""]);
  const [config, send] = f.calls();
  assert.equal(config, "config 0 0 0x0e03 test diag");
  assert.match(send, /^0x0 msg_send host_id=0x1c01 cmd_set=0x0 cmd_id=0x4a data=0x[0-9a-f]{14}d4fe$/);
  assert.equal(existsSync(f.conf), false, "the temporary duss_shell config is removed");
  assert.equal(existsSync(join(f.tmp, "dji_mb_ctrl_test.flock")), false, "the flock file of this run is removed");
  assert.equal(existsSync(old), true, "an older flock file is left alone");
  assert.match(f.read("home"), /^tone=green\nvalue=Clock set\ndetail=\d{4}-\d\d-\d\d \d\d:\d\d:\d\d GMT-5\nshort=Synced\n$/);
  assert.match(f.read("ready"), /^\d+\n$/);
  assert.match(f.read("result"), /^id=a1\nok=1\n/);
});

test("program: a flock file dated after the run is kept when it was there before", () => {
  // DJI's own flock files carry the time from before a set, which may be ahead of the corrected clock.
  const f = fixture("ahead");
  const dji = join(f.tmp, "dji_mb_ctrl_dji.flock");
  writeFileSync(dji, "");
  utimesSync(dji, now() + 3600, now() + 3600);
  f.run(["set", `--epoch=${now()}`, "--offset=0"]);
  assert.equal(existsSync(dji), true);
  assert.equal(existsSync(join(f.tmp, "dji_mb_ctrl_test.flock")), false);
});

test("program: a refused set is reported and the existing duss_shell config comes back", () => {
  const f = fixture("restore", { TG_TEST_MODE: "result1" });
  writeFileSync(f.conf, "original duss config\n");
  chmodSync(f.conf, 0o600);

  const report = f.run(["set", `--epoch=${now()}`, "--offset=0"], {}, 1);
  assert.equal(report.ok, "0");
  assert.match(report.error, /result 1/);
  assert.match(f.read("home"), /^tone=red\nvalue=Failed\ndetail=.*result 1.*\nshort=Error\n$/);
  assert.equal(readFileSync(f.conf, "utf8"), "original duss config\n");
  assert.equal(statSync(f.conf).mode & 0o777, 0o600);

  f.run(["set", `--epoch=${now()}`, "--offset=0"], { TG_TEST_MODE: "ok" });
  assert.equal(readFileSync(f.conf, "utf8"), "original duss config\n", "restored after a set that worked too");
  assert.equal(statSync(f.conf).mode & 0o777, 0o600);
});

test("program: a set that took longer than the tolerance still reads back as right", () => {
  const f = fixture("slow", { TG_TEST_MODE: "slow" });
  assert.equal(f.run(["set", `--epoch=${now()}`, "--offset=0"]).ok, "1");
});

test("program: a clock that did not take the time fails", () => {
  const f = fixture("readback");
  const report = f.run(["set", `--epoch=${now() - 100}`, "--offset=0"], {}, 1);
  assert.match(report.error, /^the goggles accepted the time, but their clock shows \d{4}-\d\d-\d\d /);
  assert.equal(existsSync(f.conf), false);
  assert.equal(existsSync(join(f.tmp, "dji_mb_ctrl_test.flock")), false);
});

test("program: SIGTERM while duss_shell runs restores the config and stops duss_shell", async () => {
  const f = fixture("term", { TG_TEST_MODE: "hang" });
  writeFileSync(f.conf, "original duss config\n");
  const child = spawn(BIN, ["set", `--epoch=${now()}`, "--offset=0"], { env: f.env, stdio: ["ignore", "pipe", "pipe"] });
  let out = "";
  child.stdout.on("data", (d) => (out += d));
  const exited = once(child, "exit");
  for (let i = 0; i < 100 && !f.calls().some((c) => c.includes("msg_send")); i++) await delay(20);
  child.kill("SIGTERM");
  const [code] = await exited;
  assert.equal(code, 1);
  assert.match(out, /error=stopped by signal 15 before .*duss_shell finished/);
  assert.equal(readFileSync(f.conf, "utf8"), "original duss config\n");
  assert.equal(existsSync(join(f.tmp, "dji_mb_ctrl_test.flock")), false);
  assert.deepEqual(leftovers(f.root), []);
});

test("program: a date service that does not answer, a missing duss_shell, an empty NTP server", () => {
  const f = fixture("errors", { TG_TEST_MODE: "noanswer" });
  const noAnswer = f.run(["set", `--epoch=${now()}`, "--offset=0"], {}, 1);
  assert.equal(noAnswer.error, "the goggles' date service did not answer; the clock was not set");
  assert.equal(existsSync(f.conf), false);
  assert.equal(existsSync(join(f.tmp, "dji_mb_ctrl_test.flock")), false);

  const missing = f.run(["set", `--epoch=${now()}`, "--offset=0"], { TG_CLOCK_DUSS_SHELL: join(f.tmp, "no-such-shell") }, 1);
  assert.match(missing.error, /cannot configure duss_shell.*No such file or directory/);

  const callsBefore = f.calls().length;
  writeFileSync(join(f.tmp, "ntp.conf"), "ntp_server=\n");
  const ntp = f.run(["ntp"], { TG_CONFIG_FILE: join(f.tmp, "ntp.conf") }, 1);
  assert.match(ntp.error, /NTP server setting is empty/);
  assert.equal(f.calls().length, callsBefore, "an NTP failure never reaches duss_shell");
});
