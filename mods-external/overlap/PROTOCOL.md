# OverLap laps protocol (OLP1)

How the OverLap iPhone app tells the `overlap` goggle mod what to show. UDP, port **47810**, on the
link the tinkerglass Network mod brings up (the goggles' hotspot `192.168.4.1`, or a network they joined).
Lap times are a few dozen bytes: nothing is streamed, the goggles draw the widget themselves and run the
lap clock between two messages.

Every datagram is ASCII text, at most 512 bytes: a first line `OLP1 <kind>`, then `key=value` lines (`\n`
separated, no spaces around `=`). Unknown kinds and keys are ignored, so either side can add some later.
A missing key takes its default (0, empty, or "not shown").

## Phone → goggles

### `OLP1 hello`
Discovery. The phone sends it to `192.168.4.1` (hotspot), to its Wi-Fi gateway and, for a joined network,
to every address of its /24 (unicast, no broadcast: iOS needs a special entitlement for that). Keys: `app`
(`overlap`), `version` (the app's).

### `OLP1 state`
The race screen's state. Sent on every change and again every second (the heartbeat).

| Key | |
|---|---|
| `sid` | the phone's session, a random u32 picked when the race screen opens. A new `sid` resets `seq` |
| `seq` | u32, +1 per state of a session; the goggles drop a state whose `seq` is not newer |
| `phase` | `idle` (not on the race screen: hide), `placing`, `ready`, `countdown`, `armed`, `racing`, `paused`, `result` (the race was saved: its result card until the next start) |
| `countdown` | the number shown during `countdown` |
| `laps` | laps counted so far |
| `target` | the race format's lap count, 0 for a free race |
| `lap_ms` | time into the current lap when the message left, ms (`racing`); the racing card no longer shows a running clock |
| `last_ms`, `best_ms` | last lap and best lap, ms, 0 = none |
| `delta_ms` | signed: last lap minus the best lap before it, 0 with `has_delta=0` |
| `has_delta` | 1 when `delta_ms` means something (from the second lap) |
| `gap_ms` | signed: the last lap (or, with `series_n`, the last `series_n` laps' total) minus what the phone compares with: the lap before it, the race's best before it, or the pilot's PB on the track (Settings › Goggles › Compare with). Absent when there is nothing to compare. The racing card shows it in a block, green when faster, red when slower |
| `holeshot_ms` | `racing` before the first lap: seconds from Go to the first crossing. The card shows it as `HOLESHOT` |
| `newbest` | 1: the last lap is a new best (the card turns mint) |
| `series_n`, `series_last_ms`, `series_best_ms` | the track's "N laps in a row" goal, when N > 1. Once N laps are flown the racing card shows `series_last_ms` (the last N laps' total) instead of the last lap |
| `land` | 1: the race's Land call was made |
| `pack` | the pack label (`#9`), at most 15 bytes |
| `lap_times` | `result`: every lap in ms, oldest first, comma separated; the last 30 at most |
| `goal_n` | `result`: the track's goal, N laps in a row (absent or 1: the best lap). The card's big number is then the best N-lap total (`BEST N IN A ROW`, its laps in mint), the best lap becomes a stat, and `pb_delta_ms`/`new_pb` are for that total |
| `new_pb` | `result`: 1 when the race beat the pilot's PB on the track (the NEW PB chip) |
| `pb_delta_ms` | `result`: signed, the race's best lap minus the PB before it; absent on a first race there |

The result card (640x336 pane, placed on the layout's anchor) shows `RACE DONE · n LAPS`, the track's goal big (the best lap, or
with `goal_n` the best N laps in a row), the PB line, TOTAL, AVG, SLOWEST (BEST LAP when the goal is N in a row) and SPREAD
(the laps' standard deviation), and a bar per lap for the last 12 (taller is slower, the best lap, or the laps of the best run,
in mint, times under them up to 8 bars), all worked out by the goggles from `lap_times`. The phone sends it as soon as a
lap-count or timed race ends, and again after the save, until the next start. The goggles show it for 10 s from
its first message, or until a new race starts (`countdown`, `armed`, `racing`), whatever comes meanwhile (`ready`, `bye`),
then hide it while the same session keeps sending it.

### `OLP1 look`
The card's layout (Settings › Goggles in the app; one layout for every track). Sent when the link comes up, on every
change, and again every 5 s until an `ack` carries its `ver`. The goggles keep it on disk (`layout.olp` in the mod's
data folder, this very text), so it holds before the phone connects.

| Key | |
|---|---|
| `ver` | u32, +1 per change on the phone; the goggles echo it as `look` in their acks |
| `anchor` | `top_left`, `top_center`, `top_right`, `middle_left`, `middle_right`, `bottom_left`, `bottom_center`, `bottom_right` (no centre: the card would cover the pilot's view) |
| `size` | `standard` (640x176 pane) or `compact` (400x80, one line) |
| `show` | which lines: a comma list of `last`, `delta`, `pack`, `land` (empty: none). NO LINK always shows |
| `opacity` | the card's background, 40 to 100 % (a new best's mint card stays at least 92 %) |

Placement: inside a 24 px safe margin, `x = 24 + col × (1920 − 48 − w) / 2` (col 0..2), likewise `y` with 1080 and the
row, even. The goggles' own Card position setting (anchor only) wins when it was
changed after the phone's last layout.

### `OLP1 bye`
The race screen closed: hide now.

## Goggles → phone

### `OLP1 here`
The answer to `hello`, sent to its source address and port. Keys: `mod` (`overlap`), `version` (the
mod's), `proto` (`1`).

### `OLP1 ack`
The answer to each `state` and `look`: `seq` (the state's, 0 for a look), `shown` (1 while the pane is on screen, 0
when GFX1 could not be taken, e.g. PC Display holds it) and `look` (the `ver` of the layout in use, 0 for none from a
phone). The phone counts the link up while acks come back.

## Timing

- The phone resends the latest state every second; the goggles extrapolate the lap clock with their own
  monotonic clock from `lap_ms`, so a lost datagram costs nothing.
- No state for 3 s while `racing`: the clock freezes and the card says `NO LINK`. 15 s: the pane goes away.
- The racing card shows for 4 s after each crossing (and after the race starts or the Land call), then the goggles
  show the bare video until the next one; NO LINK stays up. Setup, countdown, the end and the result cards stay.
- The result card stays until the next race starts or `bye` (10 min without a state at most, so a sleeping phone does not hide it); the other cards go after 15 s without a state.
- `idle` or `bye`: the pane goes away (GFX1 released and DJI's AR service restored).
