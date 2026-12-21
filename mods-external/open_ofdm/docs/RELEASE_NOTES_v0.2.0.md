# OpenOFDM v0.2.0-experimental

OFDM digital FPV video on DJI Goggles 3 with the built-in radio, no external module.
**Experimental:** fly only where losing the picture is safe.

**Needs:** DJI Goggles 3, firmware 01.00.1600, tinkerglass v0.4.0.
**Install:** see [docs/INSTALL.md](https://github.com/fpvdangy/dji-goggles-3-dangy-ofdm/blob/main/docs/INSTALL.md). Download the zip below, check it with `SHA256SUMS`.

## What's new

- **DSP 4 antennas** is the default engine, with faster antenna weights.
- **Glitch cleanup: Hide** replaces single broken blocks (E3T: Soften).
- **Recording: Both** – lossless 60 fps plus the normal DJI recording.
- **Simple / Advanced** settings: the few you need first, the rest one tap away.
- **Resume last channel** after power-on; REC indicator in the HUD.

Latency: about 3 ms behind an HDZero Goggle 2 on the same flashes. Details in [docs/RESULTS.md](https://github.com/fpvdangy/dji-goggles-3-dangy-ofdm/blob/main/docs/RESULTS.md).

## Known issues

- E3T + Hide is not flyable and is blocked.
- The DJI recording stopped by itself in some tests (a warning is shown).
- At weak signal the range is shorter than with HDZero goggles.
- Absolute latency numbers depend on the bench; compare only within one setup.

Full list: [CHANGELOG.md](https://github.com/fpvdangy/dji-goggles-3-dangy-ofdm/blob/main/CHANGELOG.md).

## Help testing

Fly it, then open a **Test report** issue with the log attached: [docs/TESTING.md](https://github.com/fpvdangy/dji-goggles-3-dangy-ofdm/blob/main/docs/TESTING.md).

Credits: E3T demodulator by yi5 (0x796935), Sparrow2 DSP engine by earlynerd, built on tinkerglass. Full list in NOTICE.
