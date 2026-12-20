# Hardware verification and media recovery

Start or stop Broadcast on the ground. Switching media processes temporarily
interrupts the goggles' video. Stopping Broadcast can also refresh the interface.

On a normal stop, the launcher terminates the tapped media process and requests
the stock service from Android init. It allows five seconds for the request and
waits for the stock PID to remain stable for 250 ms. During a Tinkerglass
session stop, its supervisor can terminate the launcher after three seconds,
while Android init can still finish an accepted start request.

If the launcher is killed before requesting stock media, its tapped child is
killed with it. The next Broadcast start requests stock media before attempting
capture when no media process is found. After forced termination, the mod relies
on this next launch or a power cycle for recovery.

## DJI Goggles 3, firmware 01.00.1600

- Release 0.1.3 was tested with Goggles Live over USB RNDIS. It decoded H.264
  Annex B at 1920×1080, 60 fps and 62.9 Mbit/s.
- H.265 was verified with synthetic streams. The DJI decoder hook was exercised
  on hardware by the H.264 test and with a mock in the host suite.
- The new recovery timeout and decoder-specific loss handling have host
  coverage. They still need verification on the goggles.

## Development RAM tests

- An earlier development RAM test sustained H.264 at 62.7 Mbit/s without capture-queue
  losses during a 14-second recording. The operator confirmed that the
  stationary image remained stable. A later H.265 test exposed additional
  parameter-set and picture-order changes.
- Offline H.265 decoding recovered after normalization of the observed
  initial VPS/SPS timing and correction of the POC sequence. The corrected
  recording decoded 689 frames at 60 fps without FFmpeg errors. This
  result does not establish live latency or safe device operation.
- Two device kernel dumps recorded a fatal exception in the DJI
  `vc_decoder` driver's `ReserveDecoder` path, preceded by a bad spinlock
  and a kernel null-pointer dereference. The latest occurred after init
  killed `dji_media_server` and the replacement opened the decoder. The
  restart sequence needs a verified decoder-release step before further
  hardware validation or promotion. A power cycle restored the installed
  firmware and removed the temporary build.
- A separate on-device IDLE/LIVEVIEW test left the stock media PID unchanged.
  `/dev/hantrodec` and the decoder threads disappeared in IDLE and reopened
  after LIVEVIEW. The candidate launcher now requests IDLE and waits for a
  stable closed decoder before stopping the media process. It resumes
  LIVEVIEW after starting media and refuses an ordinary stop if release
  fails. This takeover sequence is host-tested only; a forced supervisor
  termination can still bypass the handshake.
- The consolidated 0.1.5 RAM build started H.265 after allowing DJI's
  Binder service to become ready. A TCP recording remained connected for
  18 seconds; FFmpeg decoded all 916 complete frames at 60 fps. The
  capture queue reported zero lost access units during the check.
  This test does not establish end-to-end player latency or validate
  forced session termination.
- The subsequent Annex B transport test kept the original access-unit
  byte order, omitted duplicate parameter sets, and transmitted in bounded
  TCP writes. A 30-second RAM capture stayed connected with zero reported
  capture losses. The operator still observed artifacts and delay in the
  player. Its decoder arguments took longer than real time to decode the
  recorded stream even when supplied without network delays. The ordinary
  Broadcast stop also returned to a running stock media service in this test.
- The native H.265 diagnostic captured the bytes directly from the wireless
  decoder hook. One startup block contained a complete picture followed by
  four byte-identical copies of its non-first slices. After correcting this,
  the initial VPS/SPS timing and POC sequence, a separate hardware recording
  contained 1,333 complete pictures with consecutive POC, including two IDR
  pictures. Host decoding produced clean sampled images without errors.
  Live Goggles Live playback continued to show artifacts.
- A subsequent RAM trial moved the AUD to the beginning of each access unit
  and omitted the observed private SEI messages. The trial transmitted
  65 Mbit/s but did not resolve the artifacts and was reverted. The player
  reported missing reference POC and approximately 35–40 output fps while
  receiving the 60 fps stream. The recorded 1,333-picture stream took about
  37 seconds to decode using the player's decoder arguments, and about 10
  seconds with four frame threads. An earlier capture of the actual client
  TCP connection reconstructed 205.7 MB with no sequence gaps, and the
  267 complete pictures following an IDR had consecutive POC. The cause of
  the client's missing references has not been established. H.265 live
  compatibility and latency remain unverified.
