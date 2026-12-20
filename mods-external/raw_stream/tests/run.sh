#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
sdk=$(realpath "${1:?Pass the path to Tinkerglass device/sdk}")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"

compile() {
    "${CC:-cc}" -Wall -Wextra -Werror -O2 -I"$root" -I"$sdk" -I"$work" "$@"
}
compile "$root/tests/parser_test.c" "$root/annexb.c" "$root/mpegts.c" -o parser_test
./parser_test

compile "$root/tests/mock_media.c" -o stock_media
contract="$root/gen/tg_raw_stream_contract.h"
cat > mock_binder <<'EOF'
#!/bin/sh
read -r cmd
read -r mode
test "$cmd" = m || exit 1
if [ -n "${TG_TEST_RETRY_FILE:-}" ] && [ ! -e "$TG_TEST_RETRY_FILE" ]; then
    : > "$TG_TEST_RETRY_FILE"
    exit 1
fi
if [ "${TG_TEST_BAD_MODE:-0}" = 1 ]; then mode=1; fi
printf 'dji_media_server workmode changed! context [0x0] wormode %s\ncmd excute succeed\n' "$mode"
read -r cmd || true
EOF
chmod +x mock_binder
sed -e "s|/system/bin/dji_media_server|$work/stock_media|" -e "s|/system/bin/test_binder|$work/mock_binder|" "$contract" > tg_raw_stream_contract.h
compile -I"$root/tests/include" "$root/tests/restore_test.c" "$root/stream.c" "$root/annexb.c" "$root/mpegts.c" -o restore_test
./restore_test

sed "s|/system/bin/dji_media_server|$work/mock_media|" "$contract" > tg_raw_stream_contract.h
compile -fPIC -shared "$root/tests/mock_codec.c" -o libwl_codec.so
compile "$root/tests/tap_test.c" -L. -lwl_codec -Wl,-rpath,'$ORIGIN' -o mock_media
compile -fPIC -shared "$root/tap.c" -ldl -o tap.so
./mock_media

compile "$root/tests/drop_test.c" "$root/annexb.c" "$root/mpegts.c" -o drop_test
./drop_test
compile "$root/tests/tcp_server.c" "$root/stream.c" "$root/annexb.c" "$root/mpegts.c" -o tcp_server
python3 "$root/tests/tcp_video.py"
