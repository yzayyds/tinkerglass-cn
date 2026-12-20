#!/bin/sh
# Host tests for the pure parts (protocol, card text, drawing). Previews land in test/out/.
set -eu
cd "$(dirname "$0")/.."
mkdir -p test/out build
want=$(python3 -c 'import json; print(json.load(open("mod.json"))["version"])')
grep -q "#define VERSION \"$want\"" src/main.c || { echo "src/main.c's VERSION is not mod.json's $want"; exit 1; }
cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
  -o build/test_host test/test_host.c src/olp.c src/look.c src/canvas.c src/widget.c src/layout.c
./build/test_host

# The daemon itself, on the PC: no GFX1 (a stub of bionic's property header), its UDP loop driven like the phone.
SDK="${TG_SDK:-}"
if [ -z "$SDK" ] || [ ! -f "$SDK/tg_status.h" ]; then
  echo "skip loop test: set TG_SDK to a tinkerglass checkout's device/sdk"
  exit 0
fi
cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -Itest/host-include -I"$SDK" -o build/overlap_host \
  src/main.c src/pane.c src/olp.c src/look.c src/canvas.c src/widget.c src/layout.c
python3 test/loop_test.py
