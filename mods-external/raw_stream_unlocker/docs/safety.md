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
