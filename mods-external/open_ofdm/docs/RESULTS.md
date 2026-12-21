# Results

Bench and flight results for the current release. One pair of Goggles 3, HDZero `720p60`. Treat them as a guide, not a spec.

## Latency

### Compared with HDZero Goggle 2

![Latency of OpenOFDM compared with HDZero Goggle 2](../media/results/latency-vs-hdzero.png)

Both goggles were filmed in the same 240 fps clip, so each flash gives one difference. With **DSP, 4 antennas** on R5 (5806 MHz), OpenOFDM shows the picture **+2.6 ms** later with lossy DVR (72 flashes) and **+4.7 ms** later with lossless DVR (74 flashes), median.

Absolute values were roughly 25.8 / 26.3 ms for OpenOFDM and 21.7 / 23.0 ms for HDZero. They come from a hand-held flashlight and include the camera's frame wait, so only the difference is meaningful. Whether lossless recording really costs about 2 ms cannot be separated with this setup.

### LED flash (tests by Spacebug)

![Latency with an LED flash, setup D](../media/results/latency-led-flash.png)

An 8×8 LED panel switching from dark to full white (ESP32-S3, uneven times), filmed by a Pixel 8 Pro at 240 fps, both goggles in the same clip, HDZero on R1, older build `0.1.0-setupd`. HDZero: **12.0 ms** (± 1.8), Goggles 3 with DSP, 4 antennas: **13.0 ms** (± 1.9; an earlier session gave 11.0 ms ± 1.1). Flash by flash, Goggles 3 was **+2.6 ms** (± 0.5) behind over 23 pairs.

Absolute values differ from the bench above because the light source and setup differ. The per-flash difference agrees.

## Picture quality in flight

From flight log analysis, channel R5. Share of 2-second windows that were clean:

| Mode | Clean | Bad |
|---|---|---|
| DSP, 4 antennas + Hide | 88 % | 8 % |
| Hide rows | 88 % | 11 % |
| E3T + Hide | 0 % (unflyable) | – |

Earlier builds on R1 reached 52–65 % clean.

## Recording

Lossless recording dropped **0 frames** in all test flights.

## Measure it yourself

- Put both goggles in front of the phone and film them in the **same** 240 fps clip. Compare per flash, not separate averages.
- An LED (or a monitor) switching from dark to full white is cleaner than a flashlight. Spacebug's bench is in [#1](https://github.com/fpvdangy/dji-goggles-3-dangy-ofdm/pull/1) and on the `dev` branch (`tools/g2g_bench`).
- Lock exposure and focus on the phone before recording.
- Use many flashes (50+) and report the **median** difference.
- Note the channel, resolution, engine, DVR mode and build.

Share your results in Discord: https://discord.gg/6zQ3ApQqKN
