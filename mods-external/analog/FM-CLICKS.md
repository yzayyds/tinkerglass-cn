# Clicks and the FM threshold

What was measured for the settings `click_filter`, `channel_filter` and `steady_black` (2026-12-11). Offline only:
none of it has been seen on the goggles yet.

## How

Recordings of the radio stream as the goggles receive it, replayed through this mod's own code on a PC (combining,
offset, the decoder's front end, the whole decoder):

- 20 MHz, all four antennas: two clips at the edge of range (about -87 dB, the drone one floor below) and a strong one;
- 10 MHz, the best antenna alone: three strong clips, made weak by noise added within the 10 MHz channel.

The scenes are still, so the same line one frame (525 lines) later differs only by noise: that difference, in IRE, in
the sync tips, the back porch and the active line, and the share of active samples off by more than 40 IRE (sparks).
A gain in dB is how much more noise a setting takes before its picture is as bad as that of the old defaults': noise was added to
the weak recordings until the two matched.

## Results

20 MHz, all four antennas, against the old defaults (`Single samples`, filters off):

| Setting | weak clip 1 | weak clip 2 |
|---|---|---|
| `click_filter=Off` | +1.9 to 2.1 dB | +1.8 to 1.9 dB |
| `click_filter=Phase impulses` | +2.4 to 2.5 dB | +2.2 to 2.5 dB |
| and `channel_filter` | +3.1 dB | +2.9 to 3.1 dB |

- `Single samples` is worse than no filter on a weak link: there 6 % of the samples are hit, mostly one sample of phase
  thrown off and back, which shows as two steps of opposite sign; replacing one of them by the neighbours' mean leaves a
  pair of half the size and the other sign. A higher threshold is less bad, never better than off.
- `channel_filter`: of its ~1 dB about 0.3 dB is what the plain loss above 4 MHz gives (the same response after the
  discriminator instead); in the picture it is flat to 3.6 MHz and 0.82 at 4.2 MHz. The OSD of the strong clip looked the
  same with and without it.
- 10 MHz, best antenna: `Phase impulses` against `Single samples` about 0.6 dB less noise in the active line and half the
  sparks, but the sync tips get about 17 % noisier (0.8 dB worse there): the sync tip lies near the 10 MHz channel's
  edge, where `Single samples` helps. Whether the sync holds as long at the edge of range is open.
- `steady_black`: the decoder sets each line's black level from its own back porch, and one click there moves the whole
  line by about 10 IRE; the limit against it waits for 1000 clean lines, which a link that starts weak does not have.
  Smoothed from the start, the lines' offsets fell from 21 to 12 (of 255) on weak clip 1 and from 28 to 21 on clip 2. The
  rest of the stripes is not explained yet.

Tried and left out: a PLL (no gain at a loop bandwidth that keeps 3.6 MHz, blur and lost lock below it), summing
y[n] conj(y[n-1]) before the angle (worse than the same filter after it), weighting by the combined amplitude,
taking whole turns out of low-amplitude stretches (up to 0.3 dB), moving a step that is more than half a turn from its
neighbours by a whole turn (hurt at 20 MHz, did not help the 10 MHz sync tips).

## Cost

Cortex-A55 cycles a sample (llvm-mca on the loops), against 14.9 for today's four-antenna combine: `Phase impulses` 1.6
instead of 2.5 for `Single samples`; `channel_filter` +4.2. All three together about +3.3, roughly 1 % of the four
cores at 15.36 MS/s. To be measured on the goggles.
