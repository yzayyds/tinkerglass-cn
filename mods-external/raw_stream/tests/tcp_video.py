# SPDX-License-Identifier: AGPL-3.0-or-later
import re
import socket
import struct
import subprocess
import threading
import time
from pathlib import Path

FRAME_COUNT = 240
ENDPOINT = ("127.0.0.1", 9100)


def prepare(codec):
    options = {
        "h264": ("libx264", "-x264-params", "aud=1:repeat-headers=1"),
        "hevc": (
            "libx265", "-x265-params",
            "aud=1:repeat-headers=1:pools=2:frame-threads=1:log-level=error",
        ),
    }
    path = Path(f"{codec}.src")
    subprocess.run(
        ["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=size=320x180:rate=60",
         "-frames:v", str(FRAME_COUNT), "-pix_fmt", "yuv420p", "-c:v", *options[codec],
         "-threads", "2", "-bf", "0", "-g", "15", "-preset", "ultrafast", "-f", codec, path],
        check=True,
    )

    data = path.read_bytes()
    starts = []
    for match in re.finditer(b"\x00\x00(?:\x00)?\x01", data):
        header = data[match.end()]
        is_aud = (header & 31) == 9 if codec == "h264" else (header >> 1) == 35
        if is_aud:
            starts.append(match.start())
    assert len(starts) == FRAME_COUNT
    starts[0] = 0

    # The DJI stream can announce a higher AVC level after its initial IDR.
    # Exercise the transition in a P picture; its reference must survive.
    level_update = b""
    if codec == "h264":
        nals = list(re.finditer(b"\\x00\\x00(?:\\x00)?\\x01", data[:starts[1]]))
        for first, end in zip(nals, nals[1:]):
            if data[first.end()] & 31 == 7:
                sps = bytearray(data[first.start():end.start()])
                level = first.end() - first.start() + 3
                sps[level] = 40 if sps[level] < 40 else 42
                level_update = bytes(sps)
                break
        assert level_update

    filler = b"\x00\x00\x00\x01" + (b"\x0c" if codec == "h264" else b"\x4c\x01")
    with open(f"{codec}.au", "wb") as output:
        for i, (first, end) in enumerate(zip(starts, starts[1:] + [len(data)])):
            unit = data[first:end]
            if i == 1 and level_update:
                aud = re.match(b"\\x00\\x00(?:\\x00)?\\x01", unit)
                next_nal = re.search(b"\\x00\\x00(?:\\x00)?\\x01", unit[aud.end():])
                offset = aud.end() + next_nal.start()
                unit = unit[:offset] + level_update + unit[offset:]
            unit += filler
            packet = unit + b"\xff" * (150000 - len(unit) - 1) + b"\x80"
            assert len(packet) == 150000
            output.write(struct.pack("=I", len(packet)))
            output.write(packet)


def receive(path):
    with socket.create_connection(ENDPOINT, timeout=8) as stream, path.open("wb") as output:
        while chunk := stream.recv(262144):
            output.write(chunk)


def check_decode(path, codec, min_frames, annex_b=False):
    input_format = ["-f", codec] if annex_b else []
    result = subprocess.run(
        ["ffprobe", "-v", "error", *input_format, "-select_streams", "v:0", "-count_frames",
         "-show_entries", "stream=codec_name,nb_read_frames", "-of", "csv=p=0", path],
        check=True, capture_output=True, text=True,
    )
    assert not result.stderr, result.stderr
    decoded_codec, count = result.stdout.splitlines()[0].split(",")
    assert decoded_codec == codec and int(count) >= min_frames, (path, result.stdout)
    subprocess.run(
        ["ffmpeg", "-v", "error", "-xerror", *input_format, "-i", path, "-f", "null", "-"],
        check=True,
    )
    print(f"{path}: {count} decoded {decoded_codec} frames", flush=True)


def test_mpeg_ts(codec, repair=0):
    with subprocess.Popen(
        ["./tcp_server", f"{codec}.au", str(repair)], stdout=subprocess.PIPE, text=True
    ) as server, socket.socket() as slow:
        assert server.stdout.readline().strip() == "ready"
        slow.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
        slow.settimeout(8)
        slow.connect(ENDPOINT)
        paths = [Path(f"{codec}-{repair}-{i}.ts") for i in range(2)]
        errors = []

        def reader(path):
            try:
                receive(path)
            except OSError as error:
                errors.append(error)

        main = threading.Thread(target=reader, args=(paths[0],))
        late = threading.Thread(target=reader, args=(paths[1],))
        main.start()
        time.sleep(1.41)
        late.start()
        main.join()
        late.join()
        assert not errors, errors

        # Read until the server disconnects the slow viewer.
        slow_bytes = 0
        while chunk := slow.recv(65536):
            slow_bytes += len(chunk)
        assert slow_bytes < 3_000_000, slow_bytes
        assert server.wait(timeout=8) == 0

    check_decode(paths[0], codec, FRAME_COUNT)
    check_decode(paths[1], codec, 180)


def test_annex_b(codec):
    output = Path(f"{codec}.annexb")
    with subprocess.Popen(
        ["./tcp_server", f"{codec}.au", "0", "raw"], stdout=subprocess.PIPE, text=True
    ) as server:
        assert server.stdout.readline().strip() == "ready"
        receive(output)
        assert server.wait(timeout=8) == 0
    with output.open("rb") as stream:
        assert stream.read(4) == b"\x00\x00\x00\x01"
    check_decode(output, codec, FRAME_COUNT, annex_b=True)


for codec in ("h264", "hevc"):
    prepare(codec)
    test_mpeg_ts(codec)
    test_annex_b(codec)
test_mpeg_ts("hevc", repair=1)
