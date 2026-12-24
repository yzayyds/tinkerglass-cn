# Changelog

What each tinkerglass release changes, and what it adds to the mod SDK and the core modules, so a
mod can require them in its manifest's `sdk` and `requires` ([docs/mods.md](docs/mods.md)).
Newest first.

## Unreleased

### Console

- Home's cards and rows can be selected: OK flips the mod's first switch or, without one,
  starts its first visible menu entry. Mods declare nothing new; one without an entry stays read-only.

### SDK 1.9.0

- The RC Motion 3 drives every app built on `tg_ui`: Back, joystick, wheel and trigger. Its input
  is read once the controller's `wheel_keys` device exists and grabbed while such an app is open,
  so DJI's UI does not get it (under SELinux enforcing the grab is refused and `core.display`
  filters it from DJI's UI instead, untested). An app that reads the controller itself turns
  this off with `tg_ui_motion(ui, 0)`.
- `tg_ui_pointer` and `tg_ui_hit` in [tg_ui.h](device/lib/ui/tg_ui.h): the pointer as
  `TG_UI_POINT` and `TG_UI_CLICK` with the `tg_ui_pane` target under it.

### core.settings 1.9.0

- Point at a category or row with the RC Motion 3 and click it with the trigger. A click on a
  slider's bar sets that value; a click beside the console closes it.

### core.display 1.2.0

- The RC Motion 3's joystick pushed left on the home screen opens the console, like the goggles'.
- Behind a popup or a hidden GUI, the RC Motion 3's buttons and trigger are kept from DJI's UI.

### Tooling

- `tg dev check`: static N3 (and G3) compatibility checker for mods — manifest platform/SDK
  ranges, N3 source rules (hard-coded paths, SELinux/kernel-memory access, `/vendor` writes,
  data-tree exec, USB mode, G3 symbols) and built ELF artifacts (architecture, dependencies,
  preload exports, embedded SDK), with `--json`, `--strict`, `--list-rules` and a reusable
  `COMPAT_RULES` API ([docs/mods.md](docs/mods.md)).
- `tg dev push <mod...>` builds only the mods it names and what they require, so its size warning is
  about what it installs.
- `tg dev snap` saves the display's own output in the 1080p mode, so it shows exactly what the panel
  shows; in the 720p camera mode it still blends the layers itself, and says so.

### Goggles N3

- Goggles N3 (`zv300`, supported firmware `01.00.0900`) core support on the enforcing flat backend: executables
  and boot files are pushed flat to `/vendor/tg_*` (`su` remounts, `dji_services` writes), data lives
  in `/data/tinkerglass/current`, and boot start uses the stock saved-command trigger in
  `/cache/upgrade_test` to load `/vendor/tg_boot.rc`; init starts `/system/bin/dji_glasses` with
  `/vendor/tg_bootstrap.so` preloaded, which becomes `tgd boot`: the same supervisor, boot gates and BACK
  bypass as on the Goggles 3. DJI's libraries stay untouched. Install, uninstall, status, session start/stop and the CLI and web runner paths use this
  backend; the Goggles 3 path is unchanged.
- Root ADB on Goggles N3 through the `dji_blackbox` DUML command. `tg` and the app write the
  `/data/dji/tg-adb.sh` it runs when there is none (whole or not at all) and report a command that did
  not run or did not switch USB. A `boot-adb.sh` of another tool is neither run nor changed.
- The app and `tg` read the installed mods, their panels and settings from the flat layout, so an
  update keeps them and the plan shows what it removes. "Try until restart" is not offered there.
- Status, settings, files and logs of the Goggles N3 go through the same control protocol as the Goggles 3's:
  `tg` and the app run their own server there over ADB, with SELinux left enforcing.
- `tg adb --serial=usb:<bus>-<port>` names one of two goggles with the same serial; a drone or a
  controller on USB no longer gets in the way.
- Start at power-on on the Goggles N3 is a switch, off after an install, with the limit of failed starts
  the Goggles 3 has: two in a row pause it and the stock menu stays. Turning it on plants the same
  `/cache/upgrade_test` trigger the Goggles 3 uses; turning it off or pausing removes it, and a saved
  command of DJI's is never overwritten or removed. No stock library is patched. "Off" no longer also
  blocks starting the mods by hand.
- The Goggles N3 starts no mods at power-on after a firmware change until the next install, names the mod
  a crash points at (`tg status`, the app), and no longer writes the stock menu's output to flash without
  end. `tg logs --since=session` works there.
- `tg reboot`, `tg shutdown` and the Settings app's reboot and switch-off work on the Goggles N3.
- Restarting the mods and settings that need a restart take effect on the Goggles N3: a running session
  reloads its UI.
- Background runs on the Goggles N3.
- The Goggles N3's menu no longer crashes within seconds of some starts, which left the stock menu without mods:
  the workaround for a fault in DJI's flight tutorial now covers the N3 too.
- The tinkerglass icon in the Goggles N3's main menu is no longer cut off at the sides.
- An install on the Goggles N3 that is cut short leaves the stock menu instead of a mix of two versions, and
  a version that does not start is replaced by the previous one. Updates remove the files of earlier
  versions and dropped mods. Uninstalling removes everything of ours and no longer still
  shows as installed; `--purge` also removes settings and data.
- Reconnect in the app also works after the goggles were switched off and on: it switches ADB on again.
- Connecting to a Goggles N3 that just started takes one click: the app waits for a late switch to ADB and
  tries again when the first connection breaks.
- The site, CI and releases carry a build for each goggles model, the app loads the one for the connected
  goggles, and a build for another model is refused before anything is written. `tg install` builds for
  the goggles that are connected.
- `tg dev pack` and the mod release workflow build one archive for each goggles model a mod supports, and each
  archive names its model only, so a mod built for the Goggles 3 is never offered on the N3. `tg mod` and the app
  take the one for the connected goggles.
- Connecting a DJI device that is not recognized as Goggles 3 or Goggles N3 no longer silently sends it the
  Goggles 3 command for enabling ADB: the app asks first, and `tg adb` refuses without
  `--accept-unknown-device`. Recognized goggles connect as before.
- Closing the browser's device list without choosing shows a hint instead of an error, and a chosen device
  that does not answer as goggles do is no longer assumed to be the goggles.
- Per-platform firmware matrix and contract values; `tg dev build --platform=<id>` selects the target
  platform, and mod image units may set `cflags` and `ldflags`.

### Added

- Mod proxy: `discordWebhookUrl` (or `TG_PROXY_DISCORD_WEBHOOK_URL`) posts new mods, new versions and mods that became trusted to a Discord channel ([docs/mod-proxy.md](docs/mod-proxy.md)).
- CLI: `tg mod review` checks a mod release against the marketplace's rules (topic, release, archives, size, contents, build provenance) for mod reviews.
- Trust: an `owner/repo` entry in `trusted_maintainers` lets that repository's `mod-attest.yml` workflow on `main` vouch for mods (`tg mod attest` in GitHub Actions); `tinkerglass-org/tinkerglass-mods` is listed for its `/attest` comment.
- Web app: a one-time risk dialog (warranty, no guarantees, what can break, removing other mods first) before ADB is first enabled over DUML; previews link to tinkerglass.org.
- Web app: manual light, dark, and system theme switcher in the header, synced across tabs and sandboxed mod panels.
- `tg` is published to npm: `npm i -g tinkerglass` (or `npx tinkerglass`) needs only Node.js. Each version
  carries its own device bundle and web app, so `tg install` installs and `tg web` serves them without
  downloading anything, and `npm i -g tinkerglass@latest` updates it. `release.yml` publishes it with
  trusted publishing and provenance.
- `tg dev build` refuses a preloaded mod library that does not export `tg_mod_init` or `TG_MOD`'s
  symbols; the loader would skip it on the goggles.
- Web app: the browser asks for confirmation before the tab is closed or left while an operation runs on the goggles.

### Changed

- The support report lists each log of the goggles as one string per line, and the app's own log has the
  time of every line. The report format is now 2.
- `tg config` checks each value against the installed version's settings schema and refuses the
  whole change for an unknown key or a value the schema does not allow; before, the goggles stored
  the default, or the nearest value in range, in its place (still so when the goggles' settings file
  cannot be read). It also takes the secret marks from the installed version, so it no longer needs
  the mod's checkout to show a setting.
- Web app: centralize update, star, and status colors in CSS tokens and share mod icons across catalog and overview.
- USB mode: two identical link interfaces (9 and 10) instead of control 0, control 1 and video
  (bcdDevice 0x0542); hosts claim the lowest free one, the web app only the first (held by another
  tab, browser or program, it stays on ADB). PC Display 0.6.0 and Screen Cast 0.5.0 stream over the control link (`tg_stream.h`), on
  the client's one connection, also over ADB, and can run at the same time.
- Web app: cache verified mod attestations with bounded concurrency, avoid polling settings for hidden mod tabs, and pre-index catalog lookups.
- Web app and `tg mod apply`: a reviewed plan is now "applied", not "installed", since it can also remove mods.
- `tg_ui_detail` and `tg_ui_dialog` break their text at `\n` (an empty line is a paragraph), and
  `tg_ui_detail` returns 1 for OK where it returned 0, so a mod can tell closing from exiting.
- The `./tg` and `tg.cmd` launchers are gone: `pnpm tg …` in a checkout, `tg` when installed. An installed `tg`
  stops with "needs a checkout" for what builds from source (`tg web --build`, `tg dev build`, …).
- Web app: marketplace mods with maturity alpha are listed only in Developer mode; one that is
  installed as alpha stays listed and keeps getting alpha updates.

### Fixed

- Web app: PC Display's "Stream to the goggles" failed in Chrome with `Invalid security origin`,
  since a sandboxed panel may not ask for screen capture. The app now captures and hands the
  panel the frames (`capture.start()` in the panel client); panels stay in the opaque-origin sandbox.
- `core.menu`: menu icons copy the stock bitmap's frame count, so an entry's icon stays visible when its
  row is selected on the Goggles N3 main sidebar.
- `tg_ui_open`, `tg_ui_open_popup` and `tg_ui_open_popup_at` load the shared palette when they open,
  so the OSD of the analog and Doom mods follows the theme, not only the console.

### SDK 1.8.0

- `tg_ui_open_popup_drawn` in [tg_ui.h](device/lib/ui/tg_ui.h): opens a popup with a first frame the
  app draws, so it comes up with its content instead of an empty card. `tg_ui_open_popup` is unchanged.
- `tg_ui_hide`: takes the popup off the screen before `tg_ui_close`, for an app that writes files when it closes.
- `tg_popup_write_areas` in [tg_popup.h](device/sdk/tg_popup.h): publishes a card whose writer knows what can differ.
- `tg_ui_pane` draws, and a popup publishes, only the parts that changed, with the same pixels. An app
  that takes `tg_ui_pixels` still gets whole panes and frames.
- A popup's frames are in RAM (`/tmp`) and no longer on the flash, where a write could stall for 0.3 s.
- Fixed in `tg_ui`, for a mod once it is built with this SDK: a popup could come up full screen after a
  second, or not at all, when core.display checked its lock file while the app was taking it. Popups also
  draw with less CPU, are gone as soon as they are closed (before the buttons are given back), and give
  all buttons back at once: a press right after closing reaches DJI's UI and the mods.

### SDK 1.7.0

- `TG_ITEM_METER` in [tg_ui.h](device/lib/ui/tg_ui.h): a read-only reading tile (icon, label, value,
  detail) with an optional usage bar (`pos` within `min..max`, filled in `dot`); two in a row stand side by side. Icons
  `TG_ICON_INFO`, `TG_ICON_CLOCK`, `TG_ICON_STORAGE`, `TG_ICON_TAG`, `TG_ICON_CPU` and
  `TG_ICON_MEMORY`, `TG_ICON_THERMOMETER`, `TG_ICON_BATTERY` and `TG_ICON_FAN`.
- `tg_ui_screen.scroll` and `tg_ui_pane_more`: read-only content that scrolls instead of selecting
  (`sel` is how many rows are above, no row is highlighted, the hint says UP DOWN scroll; the rail offers
  OK while rows are hidden), and how many rows the last pane hid below.

### SDK 1.6.0

- `tg_sym` and `tg_sym_next` in [tg_sym.h](device/sdk/tg_sym.h): symbol lookup that also finds
  libraries loaded with `RTLD_LOCAL` (Goggles N3's `libew_gls.so`), where `dlsym(RTLD_DEFAULT)` and
  `dlsym(RTLD_NEXT)` return NULL. It tries dlsym first (unchanged on Goggles 3), then
  `dlopen(RTLD_NOLOAD)` on each loaded object, then a raw `DT_GNU_HASH`/`DT_HASH` symbol-table
  search. Header-only; core.menu and core.display use it.
- `tg_ui_color`, `tg_ui_corner` and `tg_ui_style` in [tg_ui.h](device/lib/ui/tg_ui.h): read the
  palette role colors and shapes in effect, so an app that draws its own screens (the text, cards
  and rows of a `tg_ui_pane` page) follows the theme like the toolkit does.
- [panel.ts](device/sdk/panel.ts): `capture.start()` in the panel client: the app captures the screen
  (a sandboxed panel may not) and the panel reads the frames as a `ReadableStream<VideoFrame>`.
  `stream.ts` of PC Display uses it instead of `getDisplayMedia`.

### SDK 1.5.0

- [tg_stream.h](device/sdk/tg_stream.h): a mod offers byte streams to host clients
  (`tg_stream_listen`, `tg_stream_accept`): a client opens one on its connection to the goggles
  (`StreamOpen` with the mod's id) and the mod sees a connected socket, without a USB interface
  of its own.
- **Breaking**, deliberately in a minor version (its only users were tinkerglass' own PC Display
  and Screen Cast, updated with it). Removed: the `usbvideo` library (`tg_usbvideo.h`,
  `use: ["usbvideo"]`) and the USB video interface it opened; a mod streams with tg_stream.h
  instead. The panel API's `video` is now `stream` (`stream.open()` opens a stream to the panel's
  own mod).

### SDK 1.4.0

- `tg_style` in [tg_palette.h](device/sdk/tg_palette.h) and `tg_ui_set_style`: a theme can change the
  shapes that `tg_ui` draws, not only its colors: squarer corners, bevelled edges, a band behind
  headings, check boxes for switches, trackbars for sliders, and a separate color for dialogs and
  lists (for a translucent card). A palette file of version 2 carries the style after the palette;
  `tg_ui_load_palette` reads both versions. A style of zeros is the toolkit's own look. A file without a
  style, or its removal, takes back only a style that came from a file, not one from `tg_ui_set_style`.

### SDK 1.3.0

- `tg_ui_open_canvas` in [tg_ui.h](device/lib/ui/tg_ui.h): the fonts and a canvas without the
  screen or the buttons, e.g. for an overlay card.

### SDK 1.2.0

- `cfg_get_many` on `tg_host` reads multiple config keys from one config-file revision atomically.
- Added [tg_palette.h](device/sdk/tg_palette.h), `tg_ui_set_palette`, and `tg_ui_load_palette` with
  16 shared UI palette roles backed by `<run>/ui/palette` (managed by `tgd` and cleared on session
  start).
- Restyled warning/error log rows, Home alerts, and diagnostic detail modals onto a protected dark
  surface (`#0c1416`) with a colored left stripe and high-contrast text so diagnostics stay
  legible under any theme.

### core.link 1.2.0

- Streams: `StreamOpen` relays a byte stream between a client and a mod's stream socket
  (tg_stream.h) on a channel of the client's connection; `StreamClose`, and `StreamClosed` when the
  mod ends it or stops reading. A reader per connection takes the stream bytes, so a stream never
  waits on a request.
- The two link interfaces are identical (`ff/54/01`, "link 0" and "link 1" in the log): hosts claim
  the lowest free one; `Welcome` no longer says which interface it is.
- `GetManifest` (was `GetSchema`) answers with the mod's installed `mod.json`, whole and as is, for
  any installed mod: a client shows settings, help, secrets and conditions, and any later field, from
  it. The install writes each mod's to `manifests/<id>.json`; a `mod.json` may be at most
  12 KiB as compact JSON (`limits.mod_manifest_max`).

### tgd

- The battery is found in DJI's log also when other lines fill its last 64 KiB, and a report still
  being written is skipped.

### core.display 1.1.2

- A popup slides in faster (160 ms) and smoothly, 60 pictures per second instead of about 15, and a busy UI makes the slide longer instead of making it jump.
- The console key works again right after the console was opened with the joystick held to the left; the
  next press was ignored before.
- The console, popups and DJI's own UI no longer vanish over an app's picture (analog, PC Display with the UI
  over it) once PC Display has run: the UI's layer was asked onto the place another layer had taken meanwhile,
  and the display dropped it. The place is looked up now, and again while the picture shows.
- The console key and a new popup frame wake the worker instead of waiting for its next look (up to 20 ms).
- While a popup shows, DJI's views that its opaque pixels hide completely are not painted: the status
  icons and notices under the console cost up to 100 ms per repaint.

### core.menu 1.1.2

- A launch request is picked up at once (up to 100 ms before).

### core.settings 1.8.1

- Opens with its content instead of an empty card, and redraws with less CPU.

### core.settings 1.8.0

- A fifth category, Info, at the foot of the rail, on one screen: the version (release, development or
  pull request build; the SDK in the header), uptime, CPU load (busy share between refreshes, load
  average) and free RAM; the temperatures of the CPU (the median of the SoC monitor's channels, with
  their range), the radio and the battery (with its charge), and the fan's speed; the free space of the
  data and vendor partitions. Home's header no longer shows version, uptime and storage. Only the
  partitions are read while another category shows.
- The remembered category and rows use layout 2 (five tabs); layout 1 is still read.

### core.settings 1.6.0

- The Home header shows the build version first (`v0.5.0-dev-f4b441e  ·  Up 17m  ·  Data 10% used`).
- `tg_ui`'s header status may use the space a short title leaves free, not only half the pane width,
  so the storage text is no longer cut off.
- A rail tab with a status dot draws the dot at the tab's right edge, after the value, not before
  it; the value sits 4 px lower, nearer the label's baseline.

### core.settings 1.5.0

- Follows the style of a version 2 palette file, as it follows the palette.
- An `enum` setting can have 16 options (12 before); the list scrolls after 8. The control
  protocol's schema answer and the runtime's option storage hold the longest permitted list
  (16 options of 60 characters).
- A danger question (reboot, power-off, permanent disable) gets no title band: its title keeps
  the palette's text color.

### core.settings 1.4.0

- Syncs `<run>/ui/palette` via `tg_ui_load_palette`, coloring the console live and restoring the
  original palette when removed.

### Web app

- Repositories that share a mod ID share one mod card, with a repository dropdown above the version
  dropdown. Cards name the owner of mods outside tinkerglass-org, mark untrusted releases, warn when
  a release replaces an installed mod from another repository, and list untrusted mods last under
  their own heading.

## 0.4.0 - 2026-12-14

### Added

- Mods: Analog (analog FPV video on the goggles' own radio, with reception HUD, recording and a
  channel quick bar; beta), Network (join a Wi-Fi network or open a hotspot; beta), ScreenCast
  (the goggles' view on a PC over USB or the network; beta), Aircraft List (hide rows of Select
  Aircraft).
- Analog mod:
  - 16:9 and Native 2x (1280x960) picture shapes.
  - The radio follows the signal level itself (fast gain).
  - 4-antenna combining runs on the radio's CP core.
  - Weak-signal filters on by default and a steadier picture at the edge of range.
  - The 2.4 GHz remote module is silenced while it runs.
  - Recordings last as long as the flight.
  - The HUD shows the goggles' battery, with a choice of layout and placement.
- `tg screencast` starts and stops a network cast; `tg ui` drives the goggles' console by state
  (`go`, `set`, `expect`, `run`).
- Mod manifest schema 3 (maturity, authors, SemVer `sdk` range), standalone mod release archives and
  schemas for mod and release metadata; a mod brings its own constants (`contract.json`), protobuf
  schemas and code for another processor.
- Mod proxy: a caching proxy for GitHub mod releases with provenance attestations, JWT-protected
  admin endpoints and CLI, and an OpenAPI specification ([docs/mod-proxy.md](docs/mod-proxy.md)).
  `tg web` uses the public proxy unless given `--local-proxy`.
- Web app: install an older version in developer mode; the build's version in the footer; the
  final check in the overview.
- Alpha, beta and stable maturity; beta mods are shown by default.

- Console: a power-off action for the goggles, UP/DOWN wrap at the ends of a list, navigation
  hints as keycaps, button sounds, ON/OFF words and a Saved pill.
- `tg dev snap` shows what the panel shows, video included; `pnpm test` fails a file that leaves a
  process behind.

### Changed

- The settings app is a five-key console with a Home page and one Mods list with a page per mod.
- Boot: a boot counts as good at its first healthy UI; where SELinux stays enforcing, tg and the
  web app connect and refuse only what needs permissive; firmware 01.00.0900 and 01.00.1500 listed
  as untested.
- Install: idle versions are deleted at once, one install receipt, the data tree lives in
  `/data/tinkerglass`; a RAM try is refused when space is short; uninstall finishes a version left
  in use and removes `/data/local/tmp/tinkerglass*`.
- Sounds mod renamed from "Button sounds" and applies volume and Off to every buzzer sound.
- Mod release archives built with an older SDK of the same major are accepted.
- Core modules moved to `device/core`.
- Capitalization of mod names, the tinkerglass name and the footer harmonized; the Discord links
  point to the new invite; the development banner links the main site and notes the marketplace.
- `tg dev build` compiles in parallel and caches objects; local builds are versioned
  `<version>-dev-<commit>`.

### Fixed

- Mod releases: bounded archive inflation; imported protobuf schemas are hashed.
- Web: ADB handshake bounded and retried once; one reconnect at a time.
- `tgd`: index lines of only spaces are skipped; a boot with a failed SELinux switch stays stock;
  the data tree stays out of `/data/vendor`.
- core.display: per-pixel GUI alpha under a lease stays at 255; a badge or popup that goes or
  changes repaints its parent area.
- OSD fonts: a replaced upload is loaded again.
- Analog: "No video signal" goes when the picture's lines arrive.
- UI toolkit: rectangles are filled by rows.
- Small defects found by static analysis.

### SDK and core modules

#### SDK 1.1.0

- [tg_request.h](device/sdk/tg_request.h): launch requests, one file each.
- [tg_status.h](device/sdk/tg_status.h): a mod's status file.
- Manifest: the `home` and `page` blocks, and `kind` and `state` on a `menu` entry.
- Manifest: at most 32 settings, at most 6 of them `string` (limits `settings_fields`, `settings_strings`).
- Manifest: `page_label` on any `menu` entry that is not hidden (its row's label on the mod's page). It
  replaces `in_settings`, which was only for an app's row on the Settings page and is now ignored.
- [tg_popup.h](device/sdk/tg_popup.h): `tg_popup_write_card` publishes a card-sized image, straight
  or premultiplied (for core.display's overlay card).
- UI toolkit: console panes, icons and the mono font; a pane's `pinned` rows stay at its foot.
- Removed from the UI toolkit: `tg_ui_list`, `tg_ui_note` and `TG_ITEM_LINK` (now `TG_ITEM_SUBMENU`). A
  mod that used them builds again only after porting; mods already built keep working.

#### core.settings 1.3.0

- The console: Home with rows, cards and pills from `home`; Mods, in name order, one page per mod that starts with
  its `app`, `toggle` and `action` entries (`hidden` ones are not listed), then its status card (with
  `page`), its settings and, read-only, its `string` settings; Logs. The Apps and Settings categories are gone:
  nothing starts from the list itself.
- UP and DOWN wrap at the ends of a list; navigation hints are keycaps; the console plays button
  sounds; a goggles power-off action.

#### core.menu 1.1.0

- Launch requests through tg_request.h: several at once, none replacing another.
- The More menu lists only core entries.
- Requests from core.display's console key start the console as a tap does (`TG_LAUNCHED_BY=menu`).
- The More menu entries stay available during liveview (they no longer copy Wireless Streaming's
  enable rule).

#### core.display 1.1.0

- Status pills next to DJI's readouts, from `home.pills`, and the `status_icons` setting.
- The overlay card: a mod holds `run/display/overlay.lock` and publishes [tg_popup.h](device/sdk/tg_popup.h)
  frames in `run/display/overlay`; they show as an always-on picture that never takes a key (analog's
  reception HUD).
- The console key: LEFT on the home screen opens the console; LEFT anywhere else stays DJI's. The
  `console_key` setting turns it off.
- Popups slide in from the right edge.
- The `double_tap` setting: off, DJI's double tap no longer opens Real View (it still closes it).

#### core.link 1.1.1

- `Launch` writes its request through tg_request.h.

## 0.3.0 - 2026-12-06

- Version bump only; same content as 0.2.1. (The OSD fonts re-upload fix, the footer version and
  the development-site deploy merged after the tag and are in 0.4.0.)

## 0.2.1 - 2026-12-06

- Added the OSDFonts mod: replaces the flight OSD overlay's font atlases (typeface and symbols as
  separate settings, Betaflight and INAV character sets, applied live). Font licences ship with it.
- The goggles' own OSD text can be served from an `.ofa` atlas.
- Web app: community section on the landing page, the two-lens mark in the header and favicon.
- The plan never offers a downgrade as an update.
- Bundle budget raised to 3 MiB.
- SDK and core modules: unchanged (SDK 1.0.0).

## 0.2.0 - 2026-12-05

- Power: reboot or switch off the goggles from a host, over the control link (`tgd power`, web app
  developer card); refused when no session runs.
- `tgd`: the battery in the status; a host's stop, reboot or update is not a failed boot start.
- Control link: ts-proto generated code, requests fail promptly when the link is lost, paths with
  empty parts are refused (`//system`, `//vendor` are not writable).
- Web app: settings right after an install, this computer's log, loss of the connection noticed,
  automatic reload on update, steadier layout. `tg adb` prefers the goggles when several DJI
  devices are on the bus.
- Nix flake for the development environment; `tg dev test` detects a running podman engine.
- The site deploys to Cloudflare Workers on tinkerglass.org; the BACK bypass at boot is validated
  on hardware.
- SDK and core modules: unchanged (SDK 1.0.0). core.link serves the power request.

## 0.1.1 - 2026-11-28

- USB mode switch from an init service, part of install and start (`tg dev usb`); `tg-usbd` outlives
  sessions.
- Web app: redesigned mods overview, clearer connect errors.
- Menu icons with premultiplied alpha, transparent background; new PC Display icon; the tinkerglass
  background is the Contours picture with the logo; button sounds default to Wood at 50 %.
- The final check keeps running; only turning on start at power-on waits for it.
- Control link: the hello is bounded as a whole and its timeout says which step stalled.
- core.settings 1.2.0: the More menu entry is "tinkerglass settings"; our entries come first, DJI's
  Wireless Streaming last.

## 0.1.0 - 2026-11-28

First release: a mod platform for the DJI Goggles 3.

- Runtime: `tgd` launcher, supervisor and installer; the always-preloaded loader; `tg-usbd`.
- Tools: `./tg` CLI and the web app (WebUSB, DUML and ADB), with a control link for normal use.
- Mods: PC Display (stream a PC to the goggles over USB; GUI opacity and head tracking recentre),
  Background, Sounds, CrashTest, template.
- Boot: start at power-on (`tg boot on|off|never`), BACK bypass, final check.
- Popup frames and the GUI lease's opacity and keys in core.display.
- SDK 1.0.0 and core modules core.display 1.0.0, core.menu 1.0.0, core.hub 1.0.0.
- core.settings 1.1.0: one settings schema with one writer on the goggles, change notices from the
  loader.
- core.link 1.1.0: serves the control interfaces; settings, files, disk usage, reload and events
  over the control link.
