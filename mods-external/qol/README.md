# Quality of Life (`qol`)

Independent live toggles for common DJI Goggles 3 annoyances (fw `01.00.1600`).

## Features

All toggles are live under **More → tinkerglass → Mods → Quality of Life** (or `tg config qol <key>=0|1`):

| Setting | Default | What it does |
|---|---|---|
| `hide_cal_error` | off | Suppresses persistent camera, vision sensor, and gimbal calibration notices (common after swapping O4 cameras or repairs). Never hides compass, IMU, or RC calibration notices or active calibration progress/results. English/German captions. |
| `hide_geo_warnings` | off | Suppresses advisory caution/warning-zone and FlySafe banners. Never hides Restricted Zone, Altitude Zone, landing, or unable-to-take-off alerts. English/German captions. |
| `hide_sd_warnings` | off | Suppresses No SD Card, slow card, and storage-full banners (handy when recording only on the O4 Air Unit or bench-testing). English/German captions. |
| `hide_low_power` | off | Suppresses the O4 Air Unit pre-arming Low-Power Mode banner. English/German captions. |
| `hide_diopter_popup` | off | Suppresses phantom diopter/IPD adjustment popups that flash when dials are locked. |
| `block_tap_armed` | on | Blocks double-tap Real View while an O4 aircraft is armed (plus 5 s after disarm), while keeping double-tap working on the ground and always allowing you to close Real View. |
| `stay_awake` | off | Prevents DJI's screensaver and auto-sleep while idle (remember to power off the goggles after flying). |
| `hide_osd_goggles_bat` | off | Hides DJI's stock goggles battery indicator. |
| `hide_osd_sd` | off | Hides DJI's stock goggles and air-unit SD card icons without affecting REC indicators. |
| `hide_osd_rec` | off | Hides DJI's stock REC, capture, and pano indicators (`DuOSDRecStateGroupWithTime`, `DuOSDCaptureIndicator`, `DuOSDPanoIndicator`, `DuOSDScreenRecordIcon`) without hiding the SD card icons. |
| `hide_osd_link` | off | Hides DJI's stock signal strength, link, and bitrate indicators while leaving `DuOSDLowSignalBottomBorder` and low-signal arrows visible. |
| `hide_osd_aircraft` | off | Hides DJI's stock aircraft battery, flight mode icon (`MxBindableIndexedImage`), HSI (`DuHSIIndicatorView`), telemetry, and obstacle layer so Betaflight Canvas Mode OSD stays clean. |
| `hide_osd_guides` | off | Hides DJI's stock safety frame (`DuSafetyFrameSafetyFrameView`) and auxiliary grid lines (`DuOSDAuxiliaryLineView`) while leaving the low-signal arrows untouched. |
| `log_debug` | off | Logs each unique DJI notification (`src`, `kind`, `code`, `level`, caption) and OSD/dialog class name once to the tinkerglass log for troubleshooting or adding language-independent IDs. |

## Safety & Limits

- **Critical safety warnings are never hidden:** Highest-severity notifications (`NOTE_LEVEL >= 3`), overheating/temperature, low/critical battery, compass/IMU/RC calibration, active calibration progress/results, Restricted/Altitude Zone enforcement (`Landing`, `Unable to take off`, `Move away`), failsafe, RTH, and motor/ESC alerts are explicitly allowlisted in `rules.h` and always shown.
- **Language note:** Notification caption matching currently targets English and German strings and defaults to off. `rules.h` already supports exact `(source, kind, code)` matching (`NOTE_SOURCE` at `+0x7c`); language-independent IDs can be added as they are captured with `log_debug=1` on hardware.
- **Opacity-only OSD suppression:** Hidden OSD views and diopter overlays only have their opacity set to `0` (`bgsupp.h`), never their visibility, so DJI's focus tree stays intact and turning a toggle off restores the exact stock opacity.
- **Coexistence:** Leaves `analog`'s connection/no-signal notifications (`(6, 16)` and `(8, 12)`) untouched and chains cleanly onto `core.display`'s `double_tap` GOT hook. Note that if both `qol` and `analog` suppress the same view or hold `stay_awake` simultaneously, turning one off while the other holds it may require a tick to re-apply.
- **Graceful fallback:** Each subsystem resolves its symbols independently; if a symbol is missing on another firmware, only that toggle stays inactive without affecting `dji_glasses`.

## Build and test

From a sibling `tinkerglass` checkout:

```sh
./tg dev pack --dir=../tinkerglass-mod-qol
cc -O1 -Wall -Wextra -Werror -std=gnu11 -o /tmp/qol_rules ../tinkerglass-mod-qol/test/rules_driver.c && /tmp/qol_rules
```
