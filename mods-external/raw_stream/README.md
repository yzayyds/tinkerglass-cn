# RAW stream

RAW stream is a Tinkerglass mod for DJI Goggles 3 (ZV902) running firmware **01.00.1600**, DJI build **10.00.67.17**. It uses the OpenG3 capture path to take the input to the goggles' wireless video decoder and serve it on **TCP port 9100** as **USB Annex B** or **MPEG-TS**. It detects H.264 or H.265 automatically and sends the encoded camera feed without re-encoding or adding the OSD. The camera and radio link determine the bitrate. Throughput above 60 Mbit/s is possible when the source and connection sustain it.

**Known issue in v0.1.5:** H.265 playback in Goggles Live can develop severe block artifacts and latency. Use H.264 for live viewing. H.264 was stable on a stationary scene during the RAM test.

## Install and watch

1. Download [`tinkerglass-mod.zip` from Releases](https://github.com/felizey/raw-stream-unlocker/releases/latest). In the Tinkerglass 0.5.0 web app, turn on **Developer mode → Show and install untrusted mods**. Select **Add Mod from ZIP file**, choose the archive, and review the installation plan.
2. On the goggles, open **More → tinkerglass → Mods → RAW Stream** and turn on **Broadcast**. Use the same switch to stop it. Start and stop the stream on the ground, since both operations briefly restart DJI's media service and interrupt the image. Capture requires a running Tinkerglass session with SELinux already in permissive mode. The mod leaves the SELinux setting alone.
3. For **Goggles Live**, select **Output → USB Annex B**. The mod listens on **192.168.60.2:9100** over USB RNDIS. In Goggles Live, select the native stream source. The goggles need to be showing the drone camera feed. If the mod reports **Enable USB RNDIS for Annex B**, switch the goggles to a USB profile that includes RNDIS and turn on **Broadcast** again.
4. For **OBS**, select **Output → MPEG-TS** and restart Broadcast. MPEG-TS listens on **127.0.0.1:9100 on the goggles** by default. For USB ADB access, run `adb forward tcp:9100 tcp:9100`. In OBS, add a **Media Source**, clear **Local File**, enter `tcp://127.0.0.1:9100`, and set the input format to `mpegts`. For a direct network connection, set **Listen IPv4** to the goggles' address on the intended interface and use that address in the player. Anyone who can reach the selected address and port can read the TCP stream.

The server supports up to four clients. Clients connect over receive-only TCP. The server discards incoming probe bytes. If the source or codec changes, the server closes the existing connection so the player can reconnect. USB Annex B sends decoder parameters and frames as soon as they are available. MPEG-TS waits up to one second for a recovery point. With gradual decoder refresh (GDR), the time to a clean picture depends on the next refresh and on the player's decoder. **DJI HEVC picture order fix** enables OpenG3's POC renumbering for supported base-layer pictures in DJI low-delay HEVC. Unsupported input, including B-slices, passes through unchanged.

## Build

In a local checkout of Tinkerglass 0.5.0 with Node.js 24 or newer and Android NDK r25 or newer:

```sh
./tg dev pack --dir=/path/to/raw-stream-unlocker
```

The build writes `out/tinkerglass-mod.zip`. Install it through the Tinkerglass mod manager. Tinkerglass normally loads the module into `dji_glasses`. Capture starts only after the mod launches a separate media process from its menu. The launcher supervises the tapped process and requests stock media when Broadcast stops or takeover fails. If stock media is missing on the next launch, Broadcast requests it from Android init before attempting capture. The mod leaves DJI's system files and encoder settings alone.

## Verification

Run the host tests on Linux with a C compiler, Python 3, FFmpeg with libx264 and
libx265, and the Tinkerglass SDK:

```sh
sh tests/run.sh /path/to/tinkerglass/device/sdk
```

CI runs the same suite. It checks delayed media recovery under repeated signals,
decoder-specific queue losses, and the preload's return value and error handling
with a mock `libwl_codec.so`. The TCP tests decode synthetic H.264 and H.265 in
Annex B and MPEG-TS and exercise late joins, a slow viewer and the HEVC
picture-order option. The parser tests check Annex B parameter-set handling,
HEVC rewrite fallback, MPEG-TS packet boundaries, continuity counters and
33-bit timestamp wraparound.

See [hardware verification and recovery limits](docs/safety.md).

[OpenG3](https://github.com/LeZed97/OpenG3/tree/d2660cdddc95fb0a9857e6e72572a0cba6fa1bc2) · [Tinkerglass mod template](https://github.com/tinkerglass-org/tinkerglass-mod-template) · [Tested Tinkerglass revision](https://github.com/tinkerglass-org/tinkerglass/tree/ef18f68ed663575356add4a315b43fc0c0ea1f0b)
