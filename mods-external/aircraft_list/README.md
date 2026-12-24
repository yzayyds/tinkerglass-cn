# Aircraft List (`aircraft_list`)

Hide aircraft you don't fly from the goggles' **Select Aircraft** list. Each aircraft has a
switch in More → tinkerglass → Mods → Aircraft List (on the Goggles N3 tinkerglass is in the main
menu), or in the app; off hides its row. A change applies the next time the list opens.

Runs on the Goggles 3 (firmware 01.00.1600) and the Goggles N3 (01.00.0900).

| Settings (two aircraft on) | Select Aircraft on the goggles |
|---|---|
| ![The Aircraft List settings in the tinkerglass console](docs/screenshots/settings.png) | ![DJI's Select Aircraft list showing only DJI O3 Air Unit and DJI O4 Air Unit Pro](docs/screenshots/aircraft-list.png) |

Only the list changes. The goggles still pair with every aircraft and still accept a switch
from the remote controller, and the row the list marks as selected stays even when its switch is
off, so the list always shows what the goggles are set to. While the `analog` mod is on, ANALOG
is the marked row, so a hidden aircraft is hidden then too, but the list never drops to no
aircraft at all: with every aircraft hidden, the selected one stays.

| Setting | Row in DJI's list | DJI's product type |
|---|---|---|
| DJI Avata 2 | DJI Avata 2 | 152 |
| DJI Avata 360 | DJI Avata 360 | 159 |
| DJI Neo | DJI Neo | 182 |
| DJI Neo 2 | DJI Neo 2 | 158 |
| DJI Avata | DJI Avata | 289 |
| DJI O3 Air Unit | DJI O3 Air Unit | 124 |
| DJI O4 Air Unit | DJI O4 Air Unit | 140 |
| DJI O4 Air Unit Pro | DJI O4 Air Unit Pro | 141 |
| DJI AIR 3 | DJI AIR 3 | 120 |
| DJI Mini 4 Pro | DJI Mini 4 Pro | 126 |

Type 289 is the one firmware 01.00.1600 registers as DJI Neo 3, but the list has no row of its
own for it and shows it with the DJI Avata name and picture; the setting is named as the row
reads.

How it works: the list is drawn from a table of product types that DJI's UI fills once at start
(`DuStatusMenu::UavSwitchDataSource`, `libew_gls.so`), and its radio group skips a row whose item
is NULL. The mod leaves the table, the row count and the radio mark alone and wraps one exported
function, the row's item (`DuStatusMenuUavSwitchItemMenuDataSource_At`): for a hidden row it
returns NULL ([view.h](view.h)). It only removes rows, so rows other mods add to the list (the
`analog` mod's ANALOG) stay. The data source's field offsets come from 01.00.1600 and are the same
in the Goggles N3's 01.00.0900. The N3 loads the UI library so that `dlsym` can't see it: the mod
finds its functions with the SDK's `tg_sym`.

What has been checked on the goggles is in [docs/safety.md](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/safety.md).
