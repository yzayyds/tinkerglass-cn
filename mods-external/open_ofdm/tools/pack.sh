#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Builds dist/tinkerglass-mod.zip, the file of a release, from the last commit (not from the working tree).
#
#   tools/pack.sh                        gets the tinkerglass that .github/workflows/ci.yml names (git, pnpm, network)
#   tools/pack.sh --tinkerglass=<dir>    takes a checkout that is there already, at the same commit and after pnpm install
#
# Needs Node 24 or newer and the Android NDK (ANDROID_NDK_HOME). The same commit and the same NDK give the same file, byte
# for byte; another NDK gives other programs. Nothing is sent anywhere and no goggles are needed.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
pin=$(sed -n 's/.*mod-release\.yml@\([0-9a-f]\{40\}\).*/\1/p' "$root/.github/workflows/ci.yml")
[ -n "$pin" ] || { echo "pack: no tinkerglass commit in .github/workflows/ci.yml" >&2; exit 1; }
tg=
for a in "$@"; do
  case $a in
    --tinkerglass=*) tg=$(cd "${a#*=}" && pwd) ;;
    *) sed -n '3,9s/^# \{0,1\}//p' "$0" >&2; exit 2 ;;
  esac
done
if [ -z "$tg" ]; then
  tg=$root/build/tinkerglass
  [ -d "$tg/.git" ] || git clone --quiet https://github.com/tinkerglass-org/tinkerglass "$tg"
  git -C "$tg" cat-file -e "$pin^{commit}" 2>/dev/null || git -C "$tg" fetch --quiet origin     # ci.yml was moved on
  git -C "$tg" checkout --quiet "$pin"
  (cd "$tg" && pnpm install --frozen-lockfile)
fi
have=$(git -C "$tg" rev-parse HEAD)
[ "$have" = "$pin" ] || { echo "pack: $tg is at $have, not at $pin" >&2; exit 1; }
[ -z "$(git -C "$tg" status --porcelain --untracked-files=no)" ] || { echo "pack: $tg has changes" >&2; exit 1; }
[ -z "$(git -C "$root" status --porcelain --untracked-files=no)" ] || echo "pack: changes that are not committed are left out" >&2

# a copy of the commit alone: view/*.c would also take files that are in no commit
src=$root/build/src-$(git -C "$root" rev-parse --short=12 HEAD)
mkdir -p "$src" "$root/dist"
git -C "$root" archive HEAD | tar -x -C "$src"
# the platform's version goes into the programs: the same one whatever git shortens the commit to
(cd "$tg" && TG_VERSION_SUFFIX="mod-$(printf %.12s "$pin")" ./tg dev pack --dir="$src")
cp -f "$tg/out/tinkerglass-mod.zip" "$root/dist/tinkerglass-mod.zip"

cd "$root"
SRC=$src node -e '
const fs = require("fs"), z = fs.readFileSync("dist/tinkerglass-mod.zip"), m = JSON.parse(fs.readFileSync(process.env.SRC + "/mod.json", "utf8"));
console.log(`dist/tinkerglass-mod.zip: ${m.id} ${m.version}, ${z.length} bytes, release tag v${m.version}`);
console.log("sha256 " + require("crypto").createHash("sha256").update(z).digest("hex"));'
