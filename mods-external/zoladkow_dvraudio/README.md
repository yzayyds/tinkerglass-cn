# DVR Audio (`zoladkow_dvraudio`)

Sound for the DVR of DJI goggles, from a USB microphone: the DJI Mic's receiver, or a microphone on a USB audio
adapter. DJI's recorder writes video only; this mod saves the sound as a WAV file next to each video, beginning where the video begins and playing at its speed.
The video itself is not changed.

- **With the DVR** (setting `with_dvr`, on): while the DVR records and a microphone is plugged into the goggles, its sound
  is recorded and the goggles are kept awake. It is saved next to the video as `DJI_nnnn.WAV`, or kept on the goggles
  (`/data/tinkerglass/data/zoladkow_dvraudio/`) when the card can't take it.
- **DVR Audio** (the menu entry): tests the microphone (10 seconds, with its level), and tells how the last recording
  with the DVR went. The test is saved in `DVRAUDIO/` on the card, and keeps the goggles awake while it records.
- **Home** (tinkerglass's console): a row with the state: recording, saving, or how the last recording went (green: saved
  on the card; amber: kept on the goggles, with gaps, or not aligned; red: no microphone, nothing saved).

The goggles have one USB port: with a PC connected there is no microphone.

| The panel | A microphone test |
|---|---|
| ![The DVR Audio panel: microphone found, the card, the last recording](screenshots/panel.png) | ![A microphone test with its level](screenshots/test.png) |

(Drawn on a PC by the mod's own code, as the goggles can't take a screenshot with a microphone in their only port.)

## Putting sound and video together

On a PC, without re-encoding the video (`<length>`: the video's, from `ffprobe DJI_0105.MOV`):

    ffmpeg -i DJI_0105.MOV -i DJI_0105.WAV -map 0:v -map 1:a -c:v copy -af apad -c:a aac -ar 48000 -t <length> \
        -map_metadata 0 DJI_0105-sound.mov

`-ar 48000` matters: the WAV's own sample rate is what keeps it in step with the video (below), and is rarely exactly
48000. `apad` and `-t` make the sound exactly as long as the video.

## How it stays in sync

- **Start.** DJI says "recording" up to 1.9 s before the video's first picture, so the beginning is taken from the
  DVR's own time, which DJI tells every half second. A picture reaches the video later than its sound: 95 ms with an O4
  air unit, 65 ms with the analog mod (`contract.json`, `sync`). Which of the two it is, the analog mod's status says.
- **Speed.** The WAV's sample rate is set so it lasts exactly as long as the video. Two things differ from 48 kHz:
  - the video: DJI writes 29.97 fps O4 recordings as 30 fps, which then play 0.1 % fast. The video's length against
    the time it took tells by how much; this also covers recordings that change frame rate partway (O4's low-power
    state, while disarmed, sends 30 fps; armed, 60, and true 60) and those the analog mod retimes after the stop. A
    video ends a little after the stop: 40 ms for O4, 90 ms for analog. Under 30 seconds the length can't tell the
    speed well enough, and the sound keeps the microphone's.
  - the microphone's clock (the adapter's or receiver's), 100 ppm fast against the goggles' on the one tested:
    measured from the sound itself over at least 2 minutes without a gap.
- A recording DJI splits into several files gets one WAV, named after the first.
- A moment without sound (the microphone's USB stream stopping) is a gap of silence in its place; the microphone is
  opened again after half a second.
- The WAV's header is kept up to date while recording: after a power cut the file plays, and the next recording saves
  it as `DVRAUDIO/dvr-recovered-<date>.WAV` on the card. One cut off in its first 10 seconds begins 2 s before the video.

## State

Alpha. Tested on one Goggles N3 (fw `01.00.0900`) with a DJI Mic receiver (2ca3:4011) and an exFAT card, 2026-12-20
and 21, over some 30 DVR recordings from 3 s to 8 min and as many microphone tests.

| | |
|---|---|
| O4 | 60 fps, 4 min, 12 claps: within a frame at both ends, no drift. 30 fps, 8 min: 30 ms by the end before the microphone's clock was measured, which now makes up for it |
| Analog | the end within a frame of the sound (4 min, 4 claps), but the start varies between recordings, from 35 ms early to 110 ms late: the analog mod's capture, not this mod's timing, it seems (below) |
| Microphone | +101 ppm measured in every long recording; gaps logged and filled with silence; the goggles kept awake through recordings and tests |
| Not tested | an O4 flight; recordings over 8 minutes; split recordings; a power cut; a full card; FAT32 cards; other microphones and adapters (a headphone adapter: next); the Goggles 3 |

**Analog.** With claps at both ends, three analog recordings put the picture 35 ms early, 17 ms late and 113 ms late
at the start, and all three drifted the same way after, by 40 to 110 ms in 4 to 5 minutes; O4 recordings start within
15 ms of each other. The analog mod's log also shows DJI's capture taking every field in one recording and every second
field in the next, as left by the last O4 link. This mod lines up the start and matches the video's length, so what is
left is the analog capture's own timing: recorded with claps it is a way to measure it.

## Goggles models

The only difference between models, where the recorder program is installed, is in [`platform.h`](platform.h);
values are in [`contract.json`](contract.json), the same for every model. It builds for the Goggles 3, but `mod.json`
lists only the Goggles N3 (`zv300`) until it has been tried on a Goggles 3, where it's unknown whether the USB port
takes a microphone.

## Other recorders

The sound recorder (`rec/record.c`) knows nothing of DJI. A source tells it when a video starts and stops and,
optionally, the video's own time, in the messages of [`rec/event.h`](rec/event.h); DJI's DVR is one source
([`ui/hook.c`](ui/hook.c)). Another mod's recorder could be another: start this mod's program as `rec dvr` and send
the same messages on its stdin. Not done yet, and to do first: a message that names the video file, for recorders
that don't write to DCIM, and one shared microphone for two recordings at once. Until a second source uses it this is not
a stable interface.

## Building

It needs tinkerglass with Goggles N3 support (SDK 1.6): its `main` from 2026-12-20 on, until a release has it. With
this repository in `mods-external/dvraudio` of a tinkerglass checkout:

    ./tg dev pack --dir=mods-external/dvraudio --platform=zv300

Tests (32): from a tinkerglass checkout with this mod in `mods-external/dvraudio` (as a link: with
`NODE_PRESERVE_SYMLINKS=1 NODE_PRESERVE_SYMLINKS_MAIN=1`),
`tsx --test --test-concurrency=1 mods-external/dvraudio/test/*.test.ts`.

This mod was called `mictest` up to 0.2.3; it conflicts with it, so remove that one first.
