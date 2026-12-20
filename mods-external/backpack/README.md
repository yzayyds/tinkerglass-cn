# ELRS Backpack (`backpack`)

The goggles and an ExpressLRS radio talk over the goggles' own Wi-Fi: nothing to plug in, nothing to change on the
radio or on other receivers.

```
radio (TX backpack) ))) ESP-NOW ))) goggles' Wi-Fi ─► backpack ─► Analog FPV: channel, recording, text
                    (((         (((                ◄─ backpack ◄─ goggles' IMU (core.hub): head tracking
```

Status: **alpha.** On goggles (firmware 01.00.1600), the channel change and the recording from a radio work, and a
race timer's OSD messages show on the picture and in the recording, and the radio changes hands with the Network mod
and with DJI's own Wi-Fi, and back. Not yet checked: long bursts of OSD lines, after a power cycle and over a long
session.

## Using it

1. Install the mod. For the channel, REC and OSD also the Analog FPV mod (0.5 or 0.6): the channel works with any of them; the recording and the text need an Analog FPV that reads `rec-toggle` and `osd` in its data folder, which the published one does not yet (tinkerglass-org/tinkerglass-mod-analog pull requests 10 and 11).
2. Give it the radio's ExpressLRS bind phrase in the tinkerglass web app (or with `tg config`): the goggles show
   text settings but have no keyboard to type one.
3. Turn off the goggles' own Wi-Fi.
4. **More > tinkerglass > Mods > ELRS Backpack**: on. Home shows whether it is listening.

| On the radio | On the goggles |
|---|---|
| VTX Administrator > **Send VTx** | The analog channel changes. With analog off it is kept for the next time |
| The DVR switch | The recording starts and stops, while analog is on. A "stop" the radio did not start is ignored: it says one as it boots |
| ExpressLRS OSD messages | The text shows over the analog picture, and in its recordings, until it is cleared or the mod is off |

Channels outside 5470 to 5969 MHz (band L1 to L4) are refused: the goggles' radio does not take them.

**Analog FPV from radio** on the mod's page: `All` (default) lets the radio do all three, `Off` none, `Custom`
shows a switch for each.

## Head tracking

The goggles send the head's movement to the radio as ExpressLRS's own head trackers do (HDZero and the like), so a
radio set up for those works as it is, with DJI digital as with analog.

| On the radio (ExpressLRS Lua > Backpack) | |
|---|---|
| **HT Enable** | a switch (AUX): on, the goggles recenter and send; off, they stop. `On`: always, recenter from the goggles |
| **HT Start Channel** | `EdgeTX`: the trainer inputs TR1 to TR3 for the mixer; or the AUX channels from there |

Scale, reverse and limit the axes in the radio's mixer. The angles go as ExpressLRS sends them: -180 to 180 degrees
over the whole channel, pan the negated yaw, all three relative to where the head looked when it was recentered.

On the goggles: **Mods > ELRS Backpack**, the **Head tracking** setting (on by default) and **Recenter** (straight
ahead is where you look now). Home says **Head tracking** while it sends.

Nothing is sent unless the radio's HT switch is on. When the goggles' motion sensor is quiet for 200 ms, the mod is
switched off or the radio is lost, the sending stops: it never repeats an old position. The radio lets go of the
channels a second after the last one. The motion sensor runs only while head tracking is sent.

As it starts listening, the mod asks the radio's backpack for what it keeps (`MSP_ELRS_REQU_VTX_PKT`): the state of
the HT switch, which the radio sends only when it changes, and the last VTx channel, which analog then takes as if
Send VTx was pressed.

Without the Analog FPV mod, head tracking works alone: the channel, REC and OSD have nobody to ask and do nothing.

## OSD messages

A sender of OSD messages (a race timer's backpack) has to reach the goggles as the radio does: ESP-NOW to the bind
phrase's UID, from that UID as its address, on channel 1, at an ordinary rate. ExpressLRS's Long Range rate is a
modulation of Espressif's that the goggles' chip does not receive.

The messages are MSP `0x00B6` with DisplayPort's subcommands: clear (`2`), write (`3`: row, column, attribute,
text) and draw (`4`), on a grid of 50 by 18, plain ASCII; the attribute is ignored. Text that no draw follows within
half a second is shown anyway. The chip has few buffers: after a first message the mod reads them every 5 ms, but a
long burst of lines sent back to back may still lose some.

## How it hears the radio

The Wi-Fi chip receives ESP-NOW frames (vendor action frames) and acknowledges them, but its firmware hands none to
Linux in any mode. They stay in the chip's receive buffers, so the mod:

1. loads a copy of DJI's Wi-Fi driver with its logging turned off: the log level (at DJI's it writes three kernel lines
   per command and the goggles keep the kernel log on flash), and the two `netdev_info` calls of the send path, which log
   every frame sent whatever the level, made no-ops (see below); gives the interface the bind phrase's UID as its address and holds channel 1
   as a hidden access point: its beacon has no name, it announces WPA2 and nothing on the goggles runs the handshake,
   so nobody can join it. It is there because Linux sends ESP-NOW (vendor action frames) only from an access point
   whose address is the frame's BSSID; the kernel stops it if the mod dies;
2. sends to the radio's backpack from the UID, to everyone: the backpack checks only the sender, and a frame to the
   UID would be addressed to the goggles themselves;
3. reads the receive buffers about 30 times a second with the driver's factory command that reads a register, which
   takes any address, and keeps the new ESP-NOW frames from that UID.

The buffers' places are those of firmware 01.00.1600 (`contract.json`); the mod does not start on a driver of another
size or with another log level word. While it listens the Wi-Fi driver logs nothing, its errors included. Only those places are read: a read past the chip's memory crashes its firmware until the driver is loaded
again. The command that writes registers is never used.

Turning the mod off unloads the copy and puts DJI's driver back if it was loaded; a reboot does the same. While it listens the goggles'
Wi-Fi is taken.

ESP-NOW proves nothing about its sender, here as for any ExpressLRS backpack: someone in range who knows the bind
phrase, or takes the radio's address off the air, can send the same commands.

With the Network mod the radio changes hands by itself: switching Network on, the mod gives the radio back (its own
address restored) and Network's link comes up; it listens again once Network is off. DJI's own Wi-Fi does not ask:
if it starts meanwhile, the mod stops listening and leaves the driver to it, the interface keeping the UID as its
address. Turn the mod off before turning the goggles' Wi-Fi on.

If the mod crashes, or cannot unload its copy, the Network mod refuses to start: switch the Backpack on and off
again, or restart the goggles. Restart them too before uninstalling after such a crash: uninstalling forgets the mark
and leaves the copy loaded.

## What it changes, and what was tried

The `backpack` mod changes the Wi-Fi driver only in a copy, five words: its log level (a data word), and the two `netdev_info` calls of `sprdwl_cfg80211_mgmt_tx` and `sprdwl_report_mgmt_tx_status` made no-ops (each call's instruction a `NOP`, and its relocation `R_AARCH64_NONE` so the kernel's loader does not write the call back). The copy is written only when the file has the expected size and every one of the five words its expected value, so another firmware's driver is never changed; the offsets and values are in `contract.json`. DJI's file is only read and the copy is removed once loaded. The Wi-Fi chip's memory is only read, through the driver's factory register command: only the receive buffers listed in its contract, never the command that writes. It does not start while a `hostapd` or `wpa_supplicant` runs or the `network` mod's link is coming up or up; when it stops it gives the interface its address back and unloads the copy, unless a `hostapd` or `wpa_supplicant` is using it by then; a reboot restores DJI's driver. It holds a lock while it has the radio, which the `network` mod waits for before it touches it, and marks that file while the driver is its copy: after a crash or a failed unload the `network` mod refuses until the copy is gone or the goggles restart.

Tried on the authors' goggles (firmware 01.00.1600). With the P2P device (0.1.x): the channel change, the recording, a
race timer's OSD messages, the handovers with the Network mod and with DJI's own Wi-Fi (on, then off). With the hidden
access point (0.2.0): head tracking for 11 minutes with the radio's HT switch on, no kernel line per frame sent; the mod
switched off, then DJI's own Wi-Fi back (network seen and streaming on iOS); the channel change. Not tried: the Network
mod's refusal of a radio the Backpack left changed, a power cycle, long bursts of OSD lines, and, with the access point,
the recording and the OSD messages. Host tests: `test/backpack_test.c` and, in the Network mod, `test/network.test.ts`.

## Build and test

Put this folder under `mods-external/` of a tinkerglass checkout (see the platform's `docs/dev.md`, "Local mod checkouts"), then:

```sh
./tg dev build --experimental
npx tsx --test mods-external/backpack/test/*.test.ts
./tg dev push backpack                 # RAM install; a reboot undoes it
```

The platform's `docs/safety.md` lists what every mod may touch; this mod's own rule is the first paragraph above.
