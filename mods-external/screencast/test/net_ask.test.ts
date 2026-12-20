// The bridge's side of the network mod's CLI contract (bridge/net_ask.c), against the network program
// itself built for the host with its dry run (mods/network/test).
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const SDK = resolve(HERE, "../../../device/sdk");
const NET = resolve(HERE, "../../network/src");
const TMP = mkdtempSync(join(tmpdir(), "net-ask-"));
const ASK = join(TMP, "ask");
const PROGRAM = join(TMP, "network");

before(() => {
  const flags = ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-I", SDK];
  execFileSync("cc", [...flags, "-DTG_WIFI_HOST_TEST", "-I", NET, "-I", resolve(NET, "../gen"), "-o", PROGRAM, ...readdirSync(NET).filter((f) => f.endsWith(".c")).map((f) => join(NET, f))]);
  execFileSync("cc", [...flags, "-I", resolve(HERE, "../bridge"), "-Wl,--wrap=kill,--wrap=waitpid", "-o", ASK, resolve(HERE, "../bridge/net_ask.c"), join(HERE, "net_ask_driver.c")]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

let seq = 0;
function goggles(networkConf: string) {
  const root = join(TMP, `g${seq++}`);
  mkdirSync(join(root, "sys/class/net/wlan0/phy80211"), { recursive: true });
  mkdirSync(join(root, "dry"), { recursive: true });
  writeFileSync(join(root, "dry/hostapd_cli"), "state=ENABLED\n");
  mkdirSync(join(root, "run/screencast"), { recursive: true });
  mkdirSync(join(root, "config"), { recursive: true });
  writeFileSync(join(root, "config/network.conf"), networkConf);
  // the bridge's own environment, as tgd sets it for Screen Cast
  const env = {
    PATH: process.env.PATH, TG_NETWORK_BIN: PROGRAM, TG_RUN_ROOT: join(root, "run"), TG_RUN_DIR: join(root, "run/screencast"),
    TG_CONFIG_FILE: join(root, "config/screencast.conf"), TG_MOD_ID: "screencast", TG_WIFI_ROOT: root, TG_WIFI_DRY_RUN: join(root, "commands.log"),
  };
  const ask = (...what: string[]) => {
    const r = spawnSync(ASK, what, { env, timeout: 20000 });
    assert.equal(r.status, 0, r.stderr.toString());
    return r.stdout.toString().trim();
  };
  const network = (...args: string[]) => execFileSync(PROGRAM, args, { env: { ...env, TG_RUN_DIR: join(root, "run/network"), TG_CONFIG_FILE: join(root, "config/network.conf") }, encoding: "utf8" });
  return { root, ask, env, network };
}

test("no link up: the bridge does not ask for the network, whatever the mode", () => {
  for (const conf of ["mode=hotspot\n", "mode=join\nssid=home\n", "mode=off\n"]) {
    const g = goggles(conf);
    assert.equal(g.ask("current"), "none", conf);
    assert.ok(!existsSync(join(g.root, "commands.log")));
  }
});

const HOLDER = / holder=(\d+:\d+)$/;

test("the bridge borrows the switch's link and detects its replacement", () => {
  const g = goggles("mode=hotspot\nap_ssid=Goggles\n");
  g.network("up");
  try {
    const first = g.ask("current");
    assert.match(first, /^wifi hotspot wlan0 192\.168\.4\.1 holder=\d+:\d+$/);
    const holder = first.match(HOLDER)![1];
    assert.equal(g.ask("held", holder), "held=1");
    g.network("down");
    assert.equal(g.ask("current"), "none");
    g.network("up");
    assert.notEqual(g.ask("current"), first);
    assert.equal(g.ask("held", holder), "held=0");
  } finally { g.network("down"); }
});

test("a probe that cannot be started is never signalled or waited for as pid -1", () => {
  const g = goggles("mode=hotspot\n");
  assert.equal(g.ask("spawnfail"), "start=-1 reaped=1 bad_calls=0");
});

test("a status that does not answer loses the grant at its bound, and its process is reaped without waiting for it", () => {
  const g = goggles("mode=hotspot\n");
  const hang = join(g.root, "hang");
  writeFileSync(hang, "#!/bin/sh\nexec sleep 30\n", { mode: 0o700 });
  g.env.TG_NETWORK_BIN = hang;
  assert.equal(g.ask("stuck"), "held=0 took_ok=1 pid_kept=1 reaped_while_stuck=0 reaped_after=1 bad_calls=0");
});

test("a cancelled status that survives SIGKILL is given up on at the bound", () => {
  const g = goggles("mode=hotspot\n");
  const hang = join(g.root, "hang-up");
  writeFileSync(hang, "#!/bin/sh\ntrap '' TERM\nexec sleep 30\n", { mode: 0o700 });
  g.env.TG_NETWORK_BIN = hang;
  assert.equal(g.ask("upstuck"), "rc=0 took_ok=1 bad_calls=0");
});

test("a status that exits at once fails the stuck-probe test cleanly: nothing is signalled, no pid is left to clean up", () => {
  const g = goggles("mode=hotspot\n");
  const quick = join(g.root, "quick");
  writeFileSync(quick, "#!/bin/sh\nexit 0\n", { mode: 0o700 });
  g.env.TG_NETWORK_BIN = quick;
  assert.equal(g.ask("stuck"), "held=0 took_ok=0 pid_kept=0 reaped_while_stuck=1 reaped_after=1 bad_calls=0");
});

test("a starting link that goes down is never brought back; cancellation issues no command", () => {
  const g = goggles("mode=hotspot\n");
  const bin = join(g.root, "network-script"), log = join(g.root, "calls");
  writeFileSync(bin, `#!/bin/sh\nif [ -f "${log}" ]; then echo state=down; else echo state=starting; fi\necho "$*" >> "${log}"\n`, {mode: 0o700});
  g.env.TG_NETWORK_BIN = bin;
  assert.equal(g.ask("current", "cancelled"), "none");
  assert.ok(!existsSync(log));
  assert.equal(g.ask("current"), "none");
  assert.equal(readFileSync(log, "utf8"), "status\nstatus\n");
});
