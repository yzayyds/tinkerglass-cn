# OverLap (tinkerglass mod)

Your lap times from the [OverLap](https://overlapfpv.com) iPhone app, over the live FPV feed on DJI Goggles 3.

![A new best lap](docs/images/lap-best.jpg)
![The race result](docs/images/race-done.jpg)

## What does what

```
camera at the gate ─┐
FPVGate timer ──────┼─▶ OverLap iPhone app ──Wi-Fi (UDP)──▶ this mod ──▶ lap card in the goggles
RotorHazard timer ──┘    (the lap timer)
```

- **The OverLap iPhone app is the lap timer.** It times the laps with the phone's camera at the gate, or takes them
  from an FPVGate or RotorHazard timer it is connected to (Settings › At the field in the app). It keeps the race,
  your bests and PBs, and works out what the card should say.
- **This mod only shows what the app sends.** It does not time anything and does not talk to FPVGate or RotorHazard.
  The app sends it a few bytes per update over Wi-Fi, and the goggles draw the card themselves on the overlay plane
  (GFX1), under DJI's own OSD.
- So you need the app (free on the App Store), with its race screen open, on the same Wi-Fi as the goggles. With an
  FPVGate or RotorHazard timer, connect the timer to the app, not to the goggles.

## Use it

1. Install it from the tinkerglass marketplace (it needs the **Network** mod), and OverLap on the iPhone.
2. On the goggles: More → Tinkerglass → Apps → **Network** on (hotspot by default, `192.168.4.1`), then
   **OverLap** on.
3. Join the iPhone to the `tinkerglass` hotspot, or join the goggles to the phone's network (Network → Mode → join).
4. In OverLap: Settings › Goggles › Show laps in the goggles. The race screen finds the goggles and the card
   follows the race: ready, countdown, the running lap, last lap, gap to your best, new best, Land.

The card's position is a setting (More → Tinkerglass → Settings → OverLap, or the web app). While no race
screen is open the mod holds nothing, so PC Display can use GFX1.

## How it works

- `src/olp.c`: the protocol, text over UDP port 47810 ([PROTOCOL.md](PROTOCOL.md)). The phone sends its race state on
  every change and once a second, and the goggles run the lap clock between messages.
- `src/look.c`: what the card says, the same wording as OverLap's other goggle widgets.
- `src/canvas.c`, `src/widget.c`: draws the card on the CPU from `.tgf` glyph atlases (`assets/`, built by
  `tools/gen_fonts.py` from Atkinson Hyperlegible, SIL OFL).
- `src/pane.c`: the GFX1 pane with per-pixel alpha (DJI's HAL, from PC Display's bridge). It stops `dji_arhome`
  for GFX1, like PC Display does.
- `src/main.c`: the daemon behind the Apps switch: socket, timeouts (`NO LINK` after 3 s while racing, hidden
  after 15 s; the result card for 10 s or until the next race), Home status and log. It stops `dji_arhome` once and
  restores it after 30 s without a card, never between two cards.

It writes only its run folder and the `dji.arhome_service` property, never `/system`, `/vendor` or a partition.

## Develop

```sh
test/run.sh                                   # protocol, card text and drawing; previews in test/out/
TG_SDK=../tinkerglass/device/sdk test/run.sh  # plus the daemon's UDP loop on the PC (no GFX1 there)
python3 tools/gen_fonts.py                    # after changing font sizes (needs Pillow)
cc -std=c11 -O2 -o build/render tools/render.c src/olp.c src/look.c src/canvas.c src/widget.c
build/render STATE top_center bg.ppm out.ppm  # what the goggles show: a state file over a 1920x1080 frame
../tinkerglass/tg dev pack --dir=$PWD         # the release archive (tinkerglass's NDK toolchain)
```

A release is a `v<version>` tag matching `version` in `mod.json` (`.github/workflows/ci.yml`, tinkerglass's reusable
workflows, which also build every push). The repository needs the `tinkerglass-mod` topic for the marketplace to list it.

## Licence

AGPL-3.0-or-later ([LICENSE](LICENSE)). `src/pane.c` and parts of `src/canvas.c` are adapted from tinkerglass
(AGPL-3.0-or-later, tinkerglass contributors). The fonts are Atkinson Hyperlegible (SIL OFL 1.1,
`tools/fonts/OFL.txt`). The OverLap app talks to this mod over a socket only.
