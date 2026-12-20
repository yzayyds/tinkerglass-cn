# Clock (`clock`)

A [tinkerglass](https://github.com/tinkerglass-org/tinkerglass) mod that sets the DJI Goggles 3
clock to your computer's time or over NTP. It goes through DJI's own date service
(`sys_event_set_date` in `dji_sys`), so the time survives a reboot; a plain `date` is lost at the
next one. The goggles have no RTC chip: `dji_sys` hands the time to the 2.4 GHz module, which
keeps counting while they are off.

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
- The call needs a `duss_shell` config routed through host `0x0e03`. The mod writes a temporary
  `/data/dji/duss_shell.conf`, puts back the one that was there (or removes its own),
  and removes the `dji_mb_ctrl_*.flock` files the call left in `/tmp`.

## What has been checked

On Goggles 3, firmware `01.00.1600`, the same `duss_shell` call, run over ADB, set a clock
that was 89 days behind, `dji_sys` logged `TIME_SYNC: sync time to GFSK success`, no temporary
config or flock file was left, and the time was right after a reboot (a plain `date` before it
was lost). An earlier build of the mod synced over NTP on Wi-Fi joined by the Network mod, from a
LAN server and a public one.

Not yet checked on hardware: this build, the web panel, a reboot with the mod installed, UTC+0,
other firmwares.

## Develop

`src/clock.c` is the program and `web/Panel.svelte` the panel; the values both use are in
`contract.json` (`./tg dev build` generates `gen/tg_clock_contract.h` from it; commit the result).
With a checkout of the platform (Node 24, pnpm, Android NDK r25 or later):

```sh
git clone https://github.com/tinkerglass-org/tinkerglass
git clone https://github.com/dmitrii-galantsev/tinkerglass-mod-clock tinkerglass/mods-external/clock
cd tinkerglass && pnpm install
pnpm exec tsx --test --test-force-exit --import=./host/leftovers.ts mods-external/clock/test/clock.test.ts
./tg dev build --experimental
./tg dev push clock                 # RAM install on the goggles, gone after a reboot
./tg dev panel --dir=mods-external/clock
./tg dev pack --dir=mods-external/clock --panel="$PWD/out/panels/clock"
```

## Publish

The repository needs the topic `tinkerglass-mod`. Keep `.github/workflows/ci.yml` (pinned to a
platform commit), set `version` in `mod.json`, and push `main` with the matching tag:
`git tag v0.1.0 && git push origin main v0.1.0`. CI builds, attests and releases
`tinkerglass-mod.zip`. Releases outside `tinkerglass-org` install with Developer mode's untrusted
mods enabled, or once a maintainer runs `./tg mod attest <repository-url>`. More in the platform's
[mods guide](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/mods.md).
