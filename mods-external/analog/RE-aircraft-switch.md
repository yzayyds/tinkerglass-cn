# RE notes #1 — the "model chooser" screen (workstream W1)

Live RE session 2026-12-07, Goggles 3 fw `01.00.1600` (build 38460).
Status: **resolved**. The sections up to "CONFIRMED" are the search log; how
the screen works is described at the bottom.

## UI engine facts

- The stock UI is an **Embedded Wizard** application compiled into
  `/system/lib64/libew_gls.so` (**112 MB**: ~3.4 MB `.text`, **97 MB
  `.rodata` of compressed/encrypted resources** — entropy ~8; UI label
  strings are NOT plaintext in the binary).
- EW class names survive as symbols/strings: ~20 300 `Du*` classes.
  Menu data sources follow the `DuMenuItemsDataSource*` naming; menus are
  `MxBindableAbstractMenu` objects.

## Injection technique (already proven by `menu-inject` in the parent project)

Wraps a stock menu's data source with a private vtable and adds one row:

- patch menu object slots: `Reload` (**55**), `Dismiss` (**57**),
  `Postreload` (**60**);
- data source at menu object **+`73*8`**, wrapped vtable slots:
  `Size` (**11**), `At` (**12**);
- object vtable pointers read from `libew_gls.so` **GOT slots** — offsets
  are firmware-specific (fw `0900` used `+0x6316bf0` main menu /
  `+0x6319460` "more" menu; **fw `1600` offsets must be re-derived**).

## Candidate classes for the "DJI O4 / O3" chooser (found in fw 1600 strings)

| Class | Why it matters |
|---|---|
| **`DuMenuItemsDataSourceDebugAircraftType`** (+ `_DisplayNameForIndex`, `_Size`, `__Init`, `__ReInit`, `Min`, `__Done`) | **primary lead** — a menu of aircraft types; classic Mx data source shape, directly wrappable with the technique above |
| `DuMenuItemsDataSourceHdvtModeSelector`, `DuMenuItemsDataSourceFpvModeType` | mode-of-link selectors (hdvt = the digital video link) |
| `DuDebugMenuDeviceTypeSelectorDataSource`, `DuDebugMenuDPModeSelectorDataSource` | the hidden debug menu family (device/DP type) |
| `DuMenuItemsHdvtPairStateDataSource`, `DuMenuItemsGfskPairStateDataSource`, `DuNoviceGuidanceLinkPage` | link/pairing flow (first-use screens) |

## Environment notes (fw 1600, live-verified today)

- SELinux hides stock DJI processes from the `su:s0` shell (procfs
  restriction: `ps` shows only same-domain processes; `init.svc.*`
  properties and `/proc` file data remain readable). Practical effect:
  process-level RE happens from **inside the injected UI process**
  (LD_PRELOAD), which is exactly how the mod framework already works.
- `/etc/plugins.conf` (49,580 B) is a **camera HAL plugin** config
  (dcam/frog) — NOT the model list. Red herring cleared.
- Model-name labels (e.g. "DJI O4") are not plaintext anywhere in
  `/system`; they come from the compressed EW resource block inside
  `libew_gls.so` (or from the air unit at runtime, via the link).

## CONFIRMED (2026-12-07, walked on-device): the target screen

User-visible path (goggles): **middle button → sidebar → "Status" →
"Switch" button → "Select Aircraft"**. Complete class map (fw 1600):

| Step | EW class |
|---|---|
| sidebar | `DuThemedControlsMainMenu` (known from `menu-inject`) |
| Status menu | `DuStatusMenuStatusMenu` + `DuStatusMenuStatusMenuDataSource` |
| "Switch" button | `DuStatusMenuUavSwitchButton` |
| Select Aircraft screen | `DuStatusMenuUavSwitchMenu` |
| aircraft tile list | `DuStatusMenuUavSwitchItemMenuDataSource` + `DuStatusMenuUavSwitchItemProvider`, items are `DuStatusMenuUavSwitchRadioGroupMenuItem` / `DuStatusMenuUavSwitchIndexedImageMenuItem` |
| model assets | `UavWm162UavSwitchWM162` (O3-era), `UavWa233UavSwitchWA233` (O4-era) — per-model tiles |
| selection handler | `DeviceSYSModeAircraftType__OnSetValue` (value binding family: `OnGetValue`, `Update_Value`, `ValueGetSlot`) |
| result screens | `DuStatusMenuUavSwitchSucceed` / `UavSwitchFailure` / `UavSwitchOnGoing`, pairing dialogs via `DuStatusMenuUavSwitchDataSource_ConfirmPairingF1Switching` / `HidePairingF1Dialog` |

## How the screen works (static analysis, fw 1600, 2026-12-07)

This replaces the first implementation spec, which assumed that the menu's own
data source is the tile list. It is not: wrapping it would have added a second
copy of the whole aircraft list.

Addresses are ELF virtual addresses in `libew_gls.so`, sha256 `3021cebd…ff61`
(same file on the goggles). The first segment is linked at `0x218000`, so
"base + offset" recipes must subtract that; the mod uses symbols instead.

1. **Menu.** `DuStatusMenuUavSwitchMenu` holds its data source at `+584`
   (`73*8`, as on fw 0900) and its item provider at `+592`. Reload, Dismiss and
   Postreload are still slots 55, 57 and 60.
2. **One item.** That data source is `DuStatusMenuUavSwitchSpecialMenuDataSource`.
   Its size is 1; the item has type `0x16`, a radio group
   (`MxBindableMenuItemRadioGroupValue`: tile data source at `+32`, index ref
   `{object, getter, setter}` at `+40`).
3. **Tiles.** `MxBindableAbstractMenu_AddItemFromData` walks the tile data
   source, `DuStatusMenuUavSwitchItemMenuDataSource`, from `Min()` to `Max()`.
   `Max` calls `Size`. Each index goes through `At`; a NULL result is skipped.
   The returned tile is only read and copied.
4. **Press.** `MxBindableBaseRadioGroupMenuItem_onActivate` compares the getter
   with its own index, does nothing if they are equal, and otherwise calls the
   setter, `DuStatusMenuUavSwitchDataSource_OnSetToSetUavType(self, index)`.
   That stores the index and opens the confirmation dialog. `onCommit` then
   calls `DeviceMiscProductType_OnSetValue(LUT[index])` (not
   `DeviceSYSModeAircraftType__OnSetValue`, as noted earlier) and only logs an
   index past the end of the table.

| Fact | Value |
|---|---|
| Tile data source vtable | `__vmt_DuStatusMenuUavSwitchItemMenuDataSource`, 16 words: 8 Init, 9 ReInit, 10 Done, **11 Size, 12 At**, 13 Min, 14 Max |
| Who uses that vtable | only the Select Aircraft radio group |
| Setter GOT entry | `0x6cc0a40` = vtable + `0x2bb80`; the only place refs to the setter are built from |
| Tile object | `MxBindableMenuItemData`, 152 bytes: `+32` picture value, `+128` title, `+136` accessibility id, `+144` type (`0x17` here) |
| Aircraft table | in `DuStatusMenuUavSwitchDataSource`: `+560` current index, `+564` pending index, `+568` 13 types, `+620` count; stock `At` panics at index 13 |
| Ref observers | matched on object and getter only, so replacing a setter does not break updates |
| Closing the menus | `DuStatusMenuUavSwitchDataSource_DismissCurrentMenu`, posted with `EwPostSignal` |
| Relocations | `BIND_NOW`: vtables and GOT are complete as soon as the library is loaded |

### The "switch aircraft?" dialog (2026-12-09)

The setter returns at once when the index is the current one (`+560`). With
the byte at `+625` set it switches directly; otherwise it stores the index at
`+564` and signals `onPopMessageBox`, which opens an `MxMessageBoxCommon`
box whose commit slot is `DuStatusMenuUavSwitchDataSource_onCommit`. The
box's `OnSetSelectedButtonIndex` stores the pressed button at `+0xe38`,
dismisses itself and posts that slot with the box as sender. `onCommit`
casts the sender to `MxMessageBoxMessageBox`, does nothing for button 0
(Cancel), and otherwise switches to the index at `+564`. Without the dialog,
analog does the same: index at `+564`, a fresh `MxMessageBoxMessageBox` with
button 1, the slot posted. The menus close as after the dialog: `onUpdateUav`
starts the timer that ends in `DismissCurrentMenu`.

| Fact | Value |
|---|---|
| `onCommit` GOT entry | `0x6cc0a68` = vtable + `0x2bba8`, the only reference to it |
| `__vmt_MxMessageBoxMessageBox` GOT entry used by the cast | `0x6caf4a8` = vtable + `0x1a5e8` |

Implemented in
[`aircraft_switch.c`](aircraft_switch.c) — see [`README.md`](README.md).
