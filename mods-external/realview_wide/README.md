# realview_wide — a wider Real View

Stock Real View shows the centre 1420 × 799 of a 1920 × 814 sensor window: about 39° × 22°.
The front cameras are 5 MP parts (2592 × 1944); the firmware just programs a small window.
This mod has one setting, **Real View**:

| mode | what you see | field of view | size on the display |
|---|---|---|---|
| `stock` | DJI's view | ~39° × 22° | full |
| `wide` | the sensor's full-width readout, minus the strip at the left edge the ISP crops away | ~54° × 43° | full height (928 × 720 of a 1280 × 720 PiP frame, 1392 × 1080 of a 1920 × 1080 full-screen one) |

The angles are measured against the raw sensor frames (±2°). The picture is centred and has
no flickering edge. The vertical field stops at 43° because the camera pipeline accepts only 814
lines per frame: 1628 of the sensor's 1944 rows with 2× binning.

An earlier `full` mode (the whole readout, ~65° × 43°, shown smaller) is gone for now: in the
full-screen Real View the camera did not survive it. A saved `full` reads as `stock`.

Alpha. The mod loads code into two DJI processes with `ptrace`, which the goggles' policy
allows only because tinkerglass sessions run SELinux permissive.

To stop the double tap from opening Real View, use core.display's setting (Settings > Display >
*Double tap opens Real View*); it works with both modes.

## How it works

```
setting changes / UI starts      rvw.c (in dji_glasses) starts bin/realview_wide
bin/realview_wide (main.c)
  ├─ dji_camera3: restart it, inject realview_wide.so ~600 ms after it starts,
  │    camfov_arm(camera.conf)       camera.c: sensor mode + tables, before the sensor probe
  ├─ dji_media_server: inject realview_wide.so,
  │    rvw_display_arm(display.conf) display.c: crop the Real View plane in hardware
  └─ stays: re-applies when DJI restarts either process, stock again when the
     setting says so, on SIGTERM, or when the UI runs without the mod
```

- **The sensor (camera.c).** The camera service fixes the MIPI receiver geometry inside
  `sensor_hi556_probe`, about a second after it starts, so the camera is restarted and the
  library injected within that second. It rewrites the sensor mode's register list to the
  2×2-binned full-width readout (1296 × 814 of a 2592 × 1628 window) and the frame length to
  match; the 1296 real columns arrive padded into the stock 1920 × 814 frame. Every patch checks
  the bytes it replaces first; the program refuses any build other than 10.00.67.17.
- **Why a display crop (display.c).** The ISP expects 1920 pixels per line and fills the rest of
  each 1296-pixel line from its own line memory, which changes from frame to frame: a flickering
  band on the right. The display layer can crop a plane in hardware
  (`duss_hal_display_plane_crop_set`) and shows the crop pixel for pixel. Cropping to the real
  image hides the padding. The plane cannot scale (the kernel refuses).
- **Centring (display.c).** The sink places each frame by its full size
  (`duss_hal_display_plane_blending_set`), so a crop would sit at the frame's left edge. The
  sink's blending call is hooked too and its x/y moved by half of what the crop takes away.
- **Keeping the drone picture intact.** The media service can reuse the same sink and plane for
  the drone feed after a restart or after closing Real View. The UI reports whether Real View is
  open and which presentation it is showing. The crop applies only to matching front-camera
  frames once the sink's original position is known. When the plane switches back to the drone
  feed, the display hook removes its crop and restores the saved position.
- **Why at UI start, not when Real View opens.** The camera service runs from boot, not only
  while Real View is open, and probes the sensor once when it starts; a restart when Real View
  opens would leave that view black until it is reopened. The display hook records the sink's
  blending position when a Real View plane is set up, so an injection at that moment could miss
  it and leave the picture off-centre. In `stock` nothing starts; in `wide` the program then
  only waits (below).
- **Waiting, not polling (main.c, display.c).** While nothing happens the mod does no periodic
  work. The program has one thread per init state property (`init.svc.dji_camera3`,
  `init.svc.dji_media_server`, `init.svc.dji_glasses`, from `contract.json`) asleep until init
  changes it, and looks at the processes only then; a camera restart is seen as init starts it,
  ahead of its sensor probe. Timed wakes remain only while something is pending: a crop file not
  yet written (every second), a media server not yet armed (every second), a UI without the mod
  (until its 15 s grace ends). The display half in `dji_media_server` waits on `display.conf`
  and `view.state` with inotify (once a second only until the Real View sink is hooked, or where
  inotify is refused). The modded UI is tgd's child, not an init service: its own restarts are
  not seen through the property, but tgd stops the program at every session end, and a new UI
  starts a new instance. **This event-driven version was written without a device test**; the
  `init.svc.dji_media_server` name in particular is not confirmed on hardware.
- **PiP and full screen (display.c).** With a drone linked, Real View is a 1280 × 720 PiP; without
  one, DJI uses its full-screen type ("virtual liveview") with 1920 × 1080 frames from the same
  stream. The crop is given for the PiP frame and scaled to whatever frame the plane gets.

Nothing is written outside the mod's run folder. A camera restart (the setting back to `stock`)
or a power cycle undoes everything; nothing here touches a partition.

## What can go wrong

- Changing the mode restarts the camera: Real View goes black; leave and re-enter it.
- If the camera dies after the injection or the window is missed four times, the program puts
  the stock camera back; three failures within two minutes end it. A camera that ends within a
  minute of getting the mode, twice in two minutes, also ends it (stock). Its log is
  `run/realview_wide/realview_wide.log` (the camera and display halves log there too).
- If DJI restarts the camera (its power scripts do), the crop is switched off at once and the
  mode re-applied to the new process.
- If `display.conf` cannot be written, the crop is retried every second; five failures in a row
  put the stock camera back.
- If a mode change is still on its way while a newer one starts, the older request is ignored.
- On `tg stop` (SIGTERM) the program switches the crop off and asks init to restart the camera
  first; an injection in progress is cut short, so this fits in the 3 s tgd allows.

## Files

| file | what |
|---|---|
| `rvw.c` | preload in `dji_glasses`: starts the program at UI start and on a setting change |
| `camera.c` | injected into `dji_camera3`: sensor tables, register list, port records, stream configs (plus diagnostic options for research) |
| `display.c` | injected into `dji_media_server`: the Real View plane crop and its position |
| `view_state.c` | publishes the current Real View presentation from the goggles' UI |
| `main.c` | the program: modes, restarts, injection, watching |
| `inject.c` | minimal aarch64 ptrace injector: remote `dlopen` + one call |
| `contract.json` | the program's run-dir file names, the processes it watches, the tested build |

## Display regression test

On Linux, set `TINKERGLASS_DIR` to a Tinkerglass checkout, then run:

```sh
cc -Wall -Wextra -Werror -I"$TINKERGLASS_DIR/device/sdk" -I gen \
  test/display_gate.c -ldl -pthread -o /tmp/realview-display-gate
/tmp/realview-display-gate
```
