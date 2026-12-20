# Look Up (`lookup` v1.0.0)

Ultra-lightweight head-pitch & roll posture reminder overlay for **DJI Goggles 3** (`tinkerglass` schema-3 mod, `zv902` / `01.00.1600`).

Inspired by the `#mod-ideas` **Hey! Look up!** + **m00ny** concept, `lookup` monitors the goggles' 100 Hz IMU attitude (`core.hub` `TG_HUB_TOPIC_IMU`) and gently alerts you when your head drops too far forward for too long — with **0 Embedded Wizard redraws**, **0 eMMC flash writes**, and **< 1% CPU overhead** in `dji_glasses`.

## Live Screenshots (DJI Goggles 3, `1920×1080`)

| Triggered Alert (Amber Top-Edge Glow + Tilted Reticle) | `Mods → Look Up` Console (`Hide in menu = On`) | Disabled / Restored (Bit-for-Bit Clean) |
|---|---|---|
| ![Triggered Alert](docs/goggles_triggered.png) | ![Look Up Settings](docs/goggles_settings.png) | ![Restored Clean](docs/goggles_restored.png) |

## Features

- **100 Hz Head Pitch & Roll Tracking (`lookup_imu.c`, `core.hub`):**
  - Pure-arithmetic quaternion pitch & roll extraction (`lookup_quat_to_pr_deg`, zero `libm.so` dependency — `DT_NEEDED` strictly `[libdl.so, libc.so]`).
  - Protects against `-q` quaternion double-cover flips, `NaN`/`Inf`/bad-norm packets, and `> 500 ms` stream gaps.
  - Exponential backoff (`1 s → 2 s → 4 s → 8 s`) with one-shot outage logging when `core.hub` / IMU is unavailable (zero log spam).
  - Dwell delay (`1 / 2 / 3 / 5 s`) and `3°` hysteresis deadband prevent false triggers during quick glances down and prevent edge flicker.
  - **`Set neutral` calibration:** Captures current head pitch and roll (`±45°`) over a RAM-only abstract-namespace socket (`\0tg.lookup.ctl`), even while inside `Mods → Look Up`.
- **Two-Layer Direct `gfx0` Scanout Overlay (`lookup_patch.c`):**
  - **0 `CoreGroup__InvalidateArea` calls**, 100% input passthrough, works over both DJI menus/OSD and transparent live FPV video buffers.
  - **Top-edge amber glow:** Warm translucent amber bar (`[60..1860) × [0..28)`) smoothly ramped when looking down past threshold + delay; **0 `dmabuf` writes** when steady.
  - **Center-point reticle:** Minimalist neutral horizon dot + roll-tilted wings relative to subtle screen-center anchor ticks, giving immediate feedback for both downward pitch droop and sideways head roll.
  - Reverse-order bit-for-bit pixel restoration (`lookup_patch_restore`) before every EW redraw or hide.
- **Optional Soft Piezo Chime (`lookup_beep.c`, default `Off`):**
  - Detached worker listening on RAM-only abstract-namespace socket `\0tg.lookup.beep.sock`, driving DJI's `BuzzerManager::playBack` (`2200 Hz → 2730 Hz`, 6–7% duty) with 4 s trigger cooldown and 8 s repeat interval.

## Measured Performance on DJI Goggles 3 (`01.00.1600`)

Measured over 8-second `/proc` windows with `snow` off (`DT_NEEDED`: `[libdl.so, libc.so]`):

| State | `dji_glasses` CPU (1-core) | `ew_gui_thread` CPU | `core.hub` CPU | Steady `ui_us` / `patch_us` | EW Redraws |
|---|---:|---:|---:|---:|---:|
| Baseline (`lookup=0`) | 10.75% | 3.50% | 0.13% | — | 0 |
| Reticle only (`glow=0`, 100 Hz IMU) | 11.50% (**+0.75%**) | 3.50% (**+0.00%**) | 2.88% | ~18 µs / ~10 µs | 0 |
| Triggered (`glow=1`, `reticle=1`, 100 Hz IMU) | 11.63% (**+0.88%**) | 3.62% (**+0.12%**) | 2.88% | ~7–8 µs / ~1 µs | 0 |

> **Compatibility with `snow`:** Both `lookup` and `snow` draw directly into the same `gfx0` scanout framebuffer. When running both mods together, enable **`Hide in flight = On`** in `snow` (or disable `snow` on screens where you want zero pixel overlap) so they do not share the same `gfx0` buffer simultaneously.

## Live Settings (`More → tinkerglass → Mods → Look Up`)

All settings apply live without reloading the goggles UI:

| Setting | Type | Default | Options / Behavior |
|---|---|---|---|
| **Set neutral** | Action (`lookup_ctl neutral`) | — | Calibrates current head pitch & roll (`±45°`) as level via `\0tg.lookup.ctl` |
| **Enabled** | Toggle (`live`) | `On` | Enable/disable IMU monitoring and overlay |
| **Pitch threshold** | Slider (`live`) | `15 °` | `10° / 15° / 20° / 25°` downward tilt below neutral (`3°` hysteresis) |
| **Delay** | Choice (`live`) | `2 s` | `1 s / 2 s / 3 s / 5 s` continuous tilt before triggering |
| **Top-edge glow** | Toggle (`live`) | `On` | Soft amber glow along top edge when triggered |
| **Center reticle** | Toggle (`live`) | `On` | Tiny center horizon dot & roll wings showing neutral alignment |
| **Beep alert** | Toggle (`live`) | `Off` | Soft rising 2-note piezo chime on trigger (4 s cooldown, 8 s repeat) |
| **Hide in menu** | Toggle (`live`) | `On` | Automatically hides overlay inside DJI menus/dialogs/drawers and tinkerglass popups |

## Installation

### From GitHub Release (tinkerglass Web App or CLI)

Because third-party releases are signed by GitHub Actions build provenance (not a core maintainer key), enable **Developer → Allow untrusted mods** in the tinkerglass web app, or pass `--allow-untrusted` in the CLI:

```sh
# 1. Fetch and verify the release from GitHub
./tg mod fetch https://github.com/kalabayevaltair/tinkerglass-mod-lookup

# 2. Try in RAM first (reverted by reboot or `./tg dev push --undo`)
./tg mod plan https://github.com/kalabayevaltair/tinkerglass-mod-lookup --temporary --allow-untrusted
./tg mod apply https://github.com/kalabayevaltair/tinkerglass-mod-lookup --temporary --allow-untrusted --confirm=<digest>
```

Verify the downloaded `tinkerglass-mod.zip` build provenance with GitHub CLI:

```sh
gh attestation verify tinkerglass-mod.zip \
  --repo kalabayevaltair/tinkerglass-mod-lookup \
  --signer-workflow tinkerglass-org/tinkerglass/.github/workflows/mod-release.yml
```

### Local Development Checkout

Place this directory under `tinkerglass/mods-external/lookup` and run from `tinkerglass/`:

```sh
# Host unit tests (normal + ASan/UBSan + zero-libm compile check)
node --test mods-external/lookup/test/lookup.test.ts
TG_ASAN=1 node --test mods-external/lookup/test/lookup.test.ts

# TypeScript schema & CLI check
pnpm typecheck

# Cross-compile for DJI Goggles 3 (zv902, fw 01.00.1600)
./tg dev build --only=lookup

# Pack standalone schema-3 release archive (out/tinkerglass-mod.zip)
./tg dev pack --dir=mods-external/lookup
```

## License

[AGPL-3.0-or-later](LICENSE)
