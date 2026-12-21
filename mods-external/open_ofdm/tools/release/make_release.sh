#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Builds the release bundle: tinkerglass (a tagged checkout) with this mod in mods/open_ofdm, plus SHA256SUMS.
#
#   tools/release/make_release.sh --tinkerglass=<dir> [--mod=<dir>] [--out=<dir>] [--suffix=<s>]
#                                 [--ndk=<dir>] [--path=<dir>] [--tag=v0.4.0] [--run-tests] [--allow-testmode]
#
#   --tinkerglass  a clean tinkerglass checkout at --tag, after pnpm install (mods/open_ofdm in it is replaced)
#   --mod          this repository (default: the one this script is in); its last commit is built, not the work tree
#   --out          where the zip and SHA256SUMS go (default: <mod>/dist)
#   --suffix       TG_VERSION_SUFFIX, a-z 0-9 . - (default: open-ofdm-<mod.json version>)
#   --ndk          Android NDK (default: $ANDROID_NDK_HOME)
#   --path         a directory put first in PATH, e.g. one with an adb stand-in so nothing talks to a device
#   --run-tests    also compiles and runs the host C tests (test/*_test.c) that name their build line
#   --allow-testmode  build even if the manifest still has the development menu entries
#
# Nothing is installed, pushed or uploaded, and no goggles are needed.
set -euo pipefail

say() { printf '%s\n' "$*"; }
die() { printf 'make_release: %s\n' "$*" >&2; exit 1; }
usage() { sed -n '3,17s/^# \{0,1\}//p' "$0" >&2; exit 2; }

mod=$(cd "$(dirname "$0")/../.." && pwd)
tg='' out='' suffix='' ndk=${ANDROID_NDK_HOME:-} prefix='' tag=v0.4.0 run_tests=0 allow_testmode=0
for a in "$@"; do
  case $a in
    --tinkerglass=*) tg=${a#*=} ;;
    --mod=*) mod=${a#*=} ;;
    --out=*) out=${a#*=} ;;
    --suffix=*) suffix=${a#*=} ;;
    --ndk=*) ndk=${a#*=} ;;
    --path=*) prefix=${a#*=} ;;
    --tag=*) tag=${a#*=} ;;
    --run-tests) run_tests=1 ;;
    --allow-testmode) allow_testmode=1 ;;
    -h|--help) usage ;;
    *) printf 'make_release: unknown argument %s\n' "$a" >&2; usage ;;
  esac
done
[ -n "$tg" ] || usage
[ -d "$tg" ] || die "no directory $tg"
[ -d "$mod" ] || die "no directory $mod"
tg=$(cd "$tg" && pwd)
mod=$(cd "$mod" && pwd)
out=${out:-$mod/dist}
[ -n "$ndk" ] && [ -d "$ndk" ] || die "Android NDK not found: pass --ndk=<dir> or set ANDROID_NDK_HOME"
[ -z "$prefix" ] || [ -d "$prefix" ] || die "--path: no directory $prefix"
command -v python3 >/dev/null || die "needs python3"
command -v shasum >/dev/null || command -v sha256sum >/dev/null || die "needs shasum or sha256sum"

# ---- tinkerglass: the tagged release, unchanged ----
[ -x "$tg/tg" ] || die "$tg is not a tinkerglass checkout (no ./tg)"
have_tag=$(git -C "$tg" describe --tags --exact-match HEAD 2>/dev/null || true)
[ "$have_tag" = "$tag" ] || die "$tg is at '${have_tag:-$(git -C "$tg" rev-parse --short HEAD)}', not at $tag"
[ -z "$(git -C "$tg" status --porcelain --untracked-files=no)" ] || die "$tg has changes"
[ -d "$tg/node_modules" ] || die "$tg: run pnpm install first"
if git -C "$tg" ls-files --error-unmatch mods/open_ofdm >/dev/null 2>&1; then
  die "$tg tracks mods/open_ofdm itself; not replacing it"
fi

# ---- the mod: its last commit ----
[ -f "$mod/mod.json" ] || die "$mod has no mod.json"
[ -z "$(git -C "$mod" status --porcelain --untracked-files=no)" ] || say "note: changes that are not committed are left out"
rev=$(git -C "$mod" rev-parse --short=12 HEAD)
work=$(mktemp -d "${TMPDIR:-/tmp}/open_ofdm_release.XXXXXX")
trap 'rm -rf "$work"' EXIT
src=$work/open_ofdm
mkdir -p "$src"
git -C "$mod" archive HEAD | tar -x -C "$src"
rm -rf "${src:?}/.github" "${src:?}/media"

read -r id version < <(python3 -c 'import json,sys; m=json.load(open(sys.argv[1])); print(m["id"], m["version"])' "$src/mod.json")
[ "$id" = open_ofdm ] || die "mod.json id is $id, not open_ofdm"
suffix=${suffix:-open-ofdm-$version}
[[ $suffix =~ ^[a-z0-9][a-z0-9.-]{0,39}$ ]] || die "suffix '$suffix': only a-z, 0-9, '.' and '-', at most 40"

testmode=no
grep -q -e '--next-test' -e '--restart-tests' "$src/mod.json" && testmode=yes
if [ $testmode = yes ] && [ $allow_testmode = 0 ]; then
  die "mod.json still has the development entries (Next test / Restart tests); remove them or pass --allow-testmode"
fi

say "== manifest"
python3 "$src/tools/test/test_manifest_size.py" "$src/mod.json" || die "manifest test failed"

tests=skipped
if [ $run_tests = 1 ]; then
  say "== host tests"
  pass=0 fail=0 failed=
  for t in "$src"/test/*_test.c; do
    line=$(sed -nE 's#^ *(\*|//) *(cc .*)$#\2#p' "$t" | head -n 1)
    [ -n "$line" ] || continue
    line=${line//\/tmp\//$work/}
    if (cd "$src" && eval "$line") >"$work/$(basename "$t").log" 2>&1; then
      pass=$((pass + 1))
    else
      fail=$((fail + 1)); failed="$failed $(basename "$t")"
    fi
  done
  tests="$pass passed, $fail failed${failed:+ ($failed )}"
  say "$tests"
  [ $fail = 0 ] || die "host tests failed:$failed"
fi

# ---- build ----
say "== build (tinkerglass $tag, suffix $suffix)"
dst=$tg/mods/open_ofdm
if [ -e "$dst" ]; then
  [ -f "$dst/mod.json" ] && grep -q '"id": *"open_ofdm"' "$dst/mod.json" || die "$dst is there but is not open_ofdm; not removing it"
  rm -rf "$dst"
fi
cp -R "$src" "$dst"
mkdir -p "$tg/out"
touch "$work/stamp"
(
  cd "$tg"
  [ -z "$prefix" ] || PATH=$prefix:$PATH
  PATH=$PATH ANDROID_NDK_HOME=$ndk TG_VERSION_SUFFIX=$suffix ./tg dev build --experimental --no-cache
)
zip=$(find "$tg/out" -maxdepth 1 -name "tinkerglass-*-$suffix.zip" -newer "$work/stamp" | head -n 1)
[ -n "$zip" ] || die "the build wrote no tinkerglass-*-$suffix.zip to $tg/out"
grep -q 'files/mods/open_ofdm/bin/open_ofdm_view' < <(unzip -l "$zip") || die "$zip has no open_ofdm viewer"

mkdir -p "$out"
name=$(basename "$zip")
cp -f "$zip" "$out/$name"
(
  cd "$out"
  if command -v sha256sum >/dev/null; then sha256sum "$name"; else shasum -a 256 "$name"; fi > SHA256SUMS
)

ver_tag="v$version"
say ""
say "== release checklist"
say "  bundle        $out/$name ($(wc -c <"$out/$name" | tr -d ' ') bytes)"
say "  sha256        $(cut -d' ' -f1 "$out/SHA256SUMS")  (in $out/SHA256SUMS)"
say "  tinkerglass   $tag ($(git -C "$tg" rev-parse --short=12 HEAD))"
say "  mod commit    $rev, mod.json version $version, tag to create: $ver_tag"
say "  manifest      size test passed"
say "  host tests    $tests"
say "  testmode      $testmode$([ $testmode = yes ] && echo '  <- development menu entries are in this build')"
say ""
say "  still by hand:"
say "  [ ] mod.json version matches the release tag ($ver_tag)"
say "  [ ] CHANGELOG.md and docs/RELEASE_NOTES_*.md name $ver_tag"
say "  [ ] the zip installs and opens a channel on one pair of goggles"
say "  [ ] pushing tag $ver_tag starts .github/workflows/ci.yml's release job: decide first"
