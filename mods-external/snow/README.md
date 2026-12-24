# Snow (`snow` v2.0.1)

Lightweight, pure-C fixed-point (`Q8.8`) **Snow, Xmas, Rain & Confetti** weather/effects overlay for **DJI Goggles 3** (`tinkerglass` schema-3 mod, `zv902` / `01.00.1600`).

Particles drift across the goggles UI at a rock-solid **30 fps** with multi-layer parallax, optional **IMU head tracking**, sinusoidal wind gusts, micro-bounces & ledge splashes, and zero-flicker snowdrifts. In `Snow` / `Xmas` themes, snow accumulates into smooth rounded drifts on windows, cards, menus, and text rows, **gently melts/settles over time**, **slides along with menu items when you scroll**, and **shears off into tumbling avalanche clumps** when you close a window, flick rapidly up-down in a menu, shake your head, or press **Shake / Clear snow**.

## Live Screenshots (DJI Goggles 3)

| Xmas Theme (40 s Static, Zero-Flicker Drifts + Sprites) | Rain Theme (Wind-Slanted Drops + Ledge Splashes) |
|---|---|
| ![Xmas Theme 40s Static](docs/goggles_v120_xmas.png) | ![Rain Theme](docs/goggles_v120_rain.png) |

| Confetti Theme (Tumbling Burst + Multi-Color Restore) | Stock DJI Settings Menu (Drifts + Focus Tracking) |
|---|---|
| ![Confetti Theme](docs/goggles_v120_confetti.png) | ![Stock DJI Settings Menu](docs/goggles_v110_dji_menu.png) |

## Features

- **30 fps Fixed-Point Parallax Physics (`snow_sim.c`):** Pure integer C11 (`Q8.8` coordinates, 65-entry sine LUT, compact active-shelf Y-band pruning, zero `libm`, zero dynamic heap allocations) with 3 depth layers, gentle sway, and sinusoidal wind gusts.
- **4 Live Themes (`Theme: Snow / Xmas / Rain / Confetti`):**
  - **`Snow`:** Classic multi-size parallax snowflakes with snowdrifts and landing snow-dust sparks.
  - **`Xmas` (`snow_sprites.h`):** Festive 7×7 (14×14 px) pixel-art red-gold baubles, golden stars, candy canes, and green Christmas trees with gentle sprite micro-bounce on ledge hits.
  - **`Rain`:** Fast wind-slanted rain streaks (responding to wind and IMU head tracking) that burst into crisp 2-droplet water splashes on UI ledges — with zero white snowdrifts.
  - **`Confetti`:** 6-color strictly premultiplied tumbling rectangles with wide flutter, gentle ledge bounce, and celebratory scatter burst on head shake or rapid menu scroll.
- **Natural Drift Melting & Smooth Accumulation:** Independent height profiles on up to 64 active shelves with 5-column soft mounding, natural angle-of-repose relaxation (~26° max slope), rounded edge tapering, and gradual organic settling/melting (~1 px per ~14 s on static shelves) so drifts stay alive without burying the UI.
- **Micro-Bounce & Landing Sparks/Splashes:** Short subtle bounce and 1–2 pixel sparks/splashes on shelf impact (snow dust + sprite bounce in `Snow`/`Xmas`, water splashes in `Rain`, gentle bounce in `Confetti`).
- **Menu Drift Tracking & Rapid-Scroll Shake (tinkerglass + Stock DJI Menus):**
  - Moving focus or slowly scrolling a menu preserves snowdrifts and smoothly shifts them with the matching shelf/row instead of wiping them on every click.
  - Rapid up-down joystick flicking (or fast multi-row scrolling) triggers a playful avalanche/burst with a 1.5 s cooldown so single slow presses stay calm.
  - Closing or moving a window immediately converts its snow cap into gravity-accelerated clumps that can re-land on lower cards or fall off-screen.
- **Optional IMU Head Tracking (`snow_imu.c`, `core.hub` `TG_HUB_TOPIC_IMU`):**
  - Pure-arithmetic relative quaternion (`dq = conj(q_prev) * q_curr`, zero gimbal lock, zero ±180° wrap seam, zero `libm`).
  - **Yaw turn** sweeps particles sideways with strong 3D depth parallax and smooth exponential decay; **roll tilt** gently shifts gravity diagonally; **pitch tilt** modulates fall speed (`0.50×..1.75×`).
  - **Head shake** (brisk left↔right reversal, 1.6 s cooldown) triggers an avalanche across all shelves (or a confetti burst in `Confetti` mode).
  - Unsubscribes immediately when turned off, when GUI is hidden, or while hidden in flight, and degrades silently with backoff if `core.hub` / IMU is unavailable.
- **Live `Hide in flight` Toggle (Default: `Off`):**
  - Because `tinkerglass` core does not expose a dedicated aircraft `ARMED` flag, `Hide in flight` uses the most reliable zero-dependency, aircraft-agnostic signal inside `dji_glasses`: visibility/opacity of `DuBackgroundBackgroundLayer` (`!bg_visible && !menu_open`).
  - When live FPV video is active (DJI O4/O3 digital link **or** Analog FPV) and no menu is open, the idle background layer hides — `snow` immediately calls `snow_patch_restore()` to leave the flight feed 100% clean and pauses its `core.hub` IMU subscription. Returning to idle/home or opening any menu automatically resumes the overlay.
- **100% Input Passthrough & Zero Flash Writes:** Never registers Embedded Wizard widgets, never steals focus, never touches `evdev` or `overlay.lock`, and keeps all state and `\0tg.snow.ctl` IPC strictly in RAM.

## Architecture

### Zero-Flicker Two-Layer Direct `gfx0` Scanout Patching (`snow_patch.c`)
Measured on DJI Goggles 3 (`fw 01.00.1600`):
- The VOP display controller exposes no hardware plane scaling (`duss_hal_display_plane_scale_set` returns `-1001`), and `gfx0` (plane 5, `order 2`) is already the topmost hardware plane.
- Full-screen Embedded Wizard invalidation forces EW to software-recomposite DJI's 1920×1080 UI into uncached ION `dmabuf` (~115–130 ms/frame, ~85% `ew_gui_thread` CPU).

To eliminate both UI lag and static-screen drift flicker (fixes [#1](https://github.com/kalabayevaltair/tinkerglass-mod-snow/issues/1)):
- `snow.so` never calls `CoreGroup__InvalidateArea` (**0 EW redraws** triggered by snow).
- On `ew_gui_thread` (`30 fps` via nanosecond `ppoll()` worker pacing + `core.display->ui_post()`), `snow_patch_stamp()` splits rendering into two layers:
  1. **Persistent drift layer (`drift[]` + `drift_ht[]` open-addressing hash table with Knuth Algorithm R backward-shift deletion):** Unchanged snowdrift pixels stay untouched on the live `dmabuf` between frames (zero erase-and-reblit scanout flicker even after 40+ seconds on static screens); only delta cells added, re-tinted, or melted since the last `drift_epoch` are patched in-place.
  2. **Dynamic particle layer (`dyn[]`):** Moving flakes, Xmas sprites, slanted rain drops, tumbling confetti, and landing sparks/splashes are alpha-blended with division-free SWAR math and restored in exact reverse order each tick.
- Before any EW UI redraw (`CoreRoot__DoesNeedUpdate` returning non-zero / `CoreRoot__BeginUpdate`), on buffer flip detection (64-point hash + frame counter), or whenever Snow is disabled/hidden in flight, `snow_patch_restore()` restores `dyn` then `drift` in reverse order bit-for-bit, then immediately re-stamps when EW finishes (`need == 0`) for zero-blink UI navigation.

### Hybrid Shelf Detection (`snow_mask.c` + `ew_walk_bfs`)
1. **Fast popup pixel scanner (`snow_mask_scan_bgra`):** Read-only `mmap` of `$TG_RUN_ROOT/display/popup` and `$TG_RUN_ROOT/display/overlay` on the worker thread (seqlocked `tg_popup_hdr`, single-stream 1 px/cell scan with row luma cache, ~8–11 ms, debounced at 100 ms while scrolling and instant on open/close, run strictly after `ui_post` so it never delays frame pacing).
2. **Bounded BFS EW filter + clean-FB verification (`ew_walk_bfs` + `shelf_has_visible_edge`):** Runs on `ew_gui_thread` only when `core.display->frames()` advances (0 µs when idle). Detects 18 verified DJI menu/dialog/toast/card classes (`DuThemedControlsMenu`, `DuCardCard`, dialogs, toasts, capsules) validated against the clean framebuffer, plus visible `CoreVerticalList` rows, `DuThemedControlsMenuItem` items, and focus borders clipped strictly inside verified panels (0 phantom shelves in open sky).

## Measured Performance on DJI Goggles 3 (`01.00.1600`)

Measured live on hardware (`Wind=Breeze`, `Accumulation=High`, `Head tracking=On` at 100 Hz IMU, `DT_NEEDED`: `[libdl.so, libc.so]`):

| Scenario | `dji_glasses` CPU | `ew_gui_thread` CPU | Effective FPS | `ui_us` (`sim` / `patch`) | EW Redraws |
|---|---:|---:|---:|---:|---:|
| Snow OFF (baseline) | 10% | 3% | — | 0 µs | 0 |
| Legacy `1920×1080` EW `ViewsImage` | 93% | 85% | ~7–8 fps | ~500 µs + ~120 ms EW | 1 / frame |
| **`v2.0.0` `Snow` (`Normal`, Home + IMU)** | **14.6%** | **6.3%** | **30.0 fps** | **425–446 µs** (`56–68` / `359–371` µs) | **0** |
| **`v2.0.0` `Xmas` (`Blizzard` + `High`, 40 s static, DJI Menu)** | **17.3%** | **8.6%** | **29.9–30.0 fps** | **641–1023 µs** (`71–84` / `552–935` µs) | **0** |
| **`v2.0.0` `Rain` (`Blizzard`, DJI Menu + IMU)** | **16.2%** | **7.7%** | **30.0 fps** | **735–750 µs** (`65–73` / `657–673` µs) | **0** |
| **`v2.0.0` `Confetti` (`Blizzard`, DJI Menu + IMU)** | **16.0%** | **7.5%** | **30.0 fps** | **517–553 µs** (`59–62` / `444–485` µs) | **0** |

## Live Settings (`mod.json`)

All settings apply immediately without reloading the goggles UI (`More → tinkerglass → Mods → Snow`):

| Setting | Type | Default | Options / Behavior |
|---|---|---|---|
| **Shake / Clear snow** | Action (`snow_ctl shake`) | — | Dislodges all accumulated drifts into falling clumps (or bursts confetti) via RAM-only `\0tg.snow.ctl` socket |
| **Snow** | Toggle (`live`) | `On` | `On` / `Off` |
| **Density** | Choice (`live`) | `Normal` | `Light` / `Normal` / `Blizzard` |
| **Wind** | Choice (`live`) | `Breeze` | `Calm` / `Breeze` / `Gusts` |
| **Accumulation** | Choice (`live`) | `High` | `Off` / `Low` / `High` |
| **Theme** | Choice (`live`) | `Snow` | `Snow` / `Xmas` / `Rain` / `Confetti` |
| **Head tracking** | Toggle (`live`) | `Off` | Uses `core.hub` IMU for yaw parallax sway, roll gravity tilt, pitch speed modulation, and shake-to-avalanche |
| **Hide in flight** | Toggle (`live`) | `Off` | Hides overlay & restores pixels during active live FPV video (DJI O4/O3 or Analog, detected via `DuBackgroundBackgroundLayer` hidden when no menu is open) |

## Installation

### From GitHub Release (tinkerglass Web App or CLI)

Because third-party releases are signed by GitHub Actions build provenance (not a core maintainer key), enable **Developer → Allow untrusted mods** in the tinkerglass web app, or pass `--allow-untrusted` in the CLI:

```sh
# 1. Fetch and verify the release from GitHub
./tg mod fetch https://github.com/kalabayevaltair/tinkerglass-mod-snow

# 2. Try in RAM first (reverted by reboot or `./tg dev push --undo`)
./tg mod plan https://github.com/kalabayevaltair/tinkerglass-mod-snow --temporary --allow-untrusted
./tg mod apply https://github.com/kalabayevaltair/tinkerglass-mod-snow --temporary --allow-untrusted --confirm=<digest>
```

Verify the downloaded `tinkerglass-mod.zip` build provenance with GitHub CLI:

```sh
gh attestation verify tinkerglass-mod.zip \
  --repo kalabayevaltair/tinkerglass-mod-snow \
  --signer-workflow tinkerglass-org/tinkerglass/.github/workflows/mod-release.yml
```

### Local Development Checkout

Place this repository under `tinkerglass/mods-external/snow`, then run from the `tinkerglass/` root:

```sh
# Run host C + TypeScript unit tests (normal + ASan/UBSan)
node --test mods-external/snow/test/snow.test.ts
TG_ASAN=1 node --test mods-external/snow/test/snow.test.ts

# Cross-compile for DJI Goggles 3 (aarch64-linux-android28, fw 01.00.1600)
./tg dev build --only=snow

# Pack standalone schema-3 release archive (out/tinkerglass-mod.zip)
./tg dev pack --dir=mods-external/snow
```

## License

[AGPL-3.0-or-later](LICENSE)
