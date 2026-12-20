# Clock (`dgalants_clock`)

A [tinkerglass](https://github.com/tinkerglass-org/tinkerglass) mod that sets the DJI Goggles 3
clock to your computer's time or over NTP. It goes through DJI's own date service
(`sys_event_set_date` in `dji_sys`), so the time survives a reboot; a plain `date` is lost at the
next one. The goggles have no RTC chip: `dji_sys` stores the time in the 2.4 GHz module
(`TIME_SYNC: sync time to GFSK success` in the system log) and reads it back at boot
(`recover utc from GFSK success`).

## Use

- **Web panel** (the mod's tab in the app): **Set to this computer's time** sets the time and UTC
  offset; **Sync over NTP** asks the goggles to sync. It shows the time that was set or the error.
- **On the goggles**: More > tinkerglass > Mods > Clock > **Sync over NTP**. Home and the mod's
  page show the last result.

## Setting

`ntp_server` (default `pool.ntp.org`): a hostname or IPv4 address, asked once per sync over UDP
port 123. The goggles' current network must reach it; the mod adds no routes or DNS, so on a
network without DNS use an IPv4 address.

## Limits

- Whole hours only: a zone such as UTC+5:30 sets UTC+5. The panel says so.
- Don't sync while recording or flying: the time jumps.
- After the call the mod reads the goggles' clock and fails if it is more than 2 s off.
- The call needs a `duss_shell` config routed through host `0x0e03`, the channel of DJI's 2.4 GHz
  agent (`dji_gfsk_agent`). The mod writes a temporary `/data/dji/duss_shell.conf`, puts back the
  one that was there (or removes its own), and removes the `dji_mb_ctrl_*.flock` files the call
  added to `/tmp`.
- **Not while Analog FPV is on.** Analog stops DJI's 2.4 GHz agent, so the call is refused: after
  about 7 s the mod reports that the date service did not answer and that the agent is stopped.
  Leave analog (the agent was back within a second) and set the clock again.
- NTP takes the server's transmit time as it is, without the network delay.

## What has been checked

Goggles 3, firmware `01.00.1600`, this build (0.1.1) installed with `tg mod plan` / `tg mod apply`
on platform 0.5.0-dev. "Behind" is the goggles' clock against the computer's, read
over ADB right after the call.

- Install: the session stayed healthy; Home shows a Clock row and Mods > Clock has its page.
- Set to this computer's time, through the same control-link launch and result read the panel
  uses (driven from a script, not by clicking in a browser): 0.10 to 0.18 s behind in 5 runs.
- A time one hour wrong, then `tg reboot`: still one hour wrong after the reboot (`dji_sys` logged
  `recover utc from GFSK success`), so the time reaches the 2.4 GHz module. Set right again after.
- UTC+5:30 from the computer: the goggles got UTC+5 and the result says `offset_minutes=300`.
  UTC+0 was set and shown as such.
- NTP from an SNTP server on the computer, over the goggles' USB network, both from the panel and
  from Mods > Clock > Sync over NTP on the goggles: within 0.005 s, after the clock had been
  set one hour wrong. An unknown host name fails at once with `cannot resolve ...`; an address
  with no server fails after 4 s with `no NTP reply from ...: Connection timed out`.
- Cleanup: an existing `duss_shell.conf` came back byte for byte with its mode (0600); the flock
  file of the call was removed and one that was there before was kept.
- Stopping the mods while `duss_shell msg_send` ran (3 runs, the last with this exact build): the config came back and no
  `duss_shell` was left. In one run `dji_sys` still applied the set, 0.95 s late, so the mod
  reports `stopped by signal 15 ...; the clock may have been set`.
- Analog FPV on: `init.svc.dji_gfsk_agent` went from `running` to `stopped` 4 s after entering
  analog; a set then failed after 7.4 s with the message above, and Home showed the second
  sentence. After leaving analog the agent's channel was back within 0.9 s and a set worked.

Not checked: the panel's buttons clicked in a browser (WebUSB), NTP over the internet (the
default `pool.ntp.org`), a power-off (only reboots), other firmwares.

## Develop

`src/clock.c` is the program and `web/Panel.svelte` the panel; the values both use are in
`contract.json` (`./tg dev build` generates `gen/tg_dgalants_clock_contract.h` from it; commit the result).
With a checkout of the platform (Node 24, pnpm, Android NDK r25 or later):

```sh
git clone https://github.com/tinkerglass-org/tinkerglass
git clone https://github.com/dmitrii-galantsev/tinkerglass-mod-clock tinkerglass/mods-external/dgalants_clock
cd tinkerglass && pnpm install
pnpm exec tsx --test --test-force-exit --import=./host/leftovers.ts mods-external/dgalants_clock/test/clock.test.ts
./tg dev build --experimental
./tg dev push dgalants_clock        # RAM install on the goggles, gone after a reboot
./tg dev panel --dir=mods-external/dgalants_clock
./tg dev pack --dir=mods-external/dgalants_clock --panel="$PWD/out/panels/dgalants_clock"
```

## Publish

The repository needs the topic `tinkerglass-mod`. Keep `.github/workflows/ci.yml` (pinned to a
platform commit), set `version` in `mod.json`, and push `main` with the matching tag:
`git tag v0.1.1 && git push origin main v0.1.1`. CI builds, attests and releases
`tinkerglass-mod.zip`. Releases outside `tinkerglass-org` install with Developer mode's untrusted
mods enabled, or once a maintainer runs `./tg mod attest <repository-url>`. More in the platform's
[mods guide](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/mods.md).
