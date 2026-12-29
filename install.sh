#!/bin/sh
# Download both Theocracy CD images from archive.org and build a ready-to-play folder.
#   ./install.sh [folder]        default: ~/games/theocracy
# Nothing is installed system-wide. Re-running keeps your saves and resumes an interrupted download.
set -eu
R=$(dirname "$(realpath "$0")")
DST=${1:-$HOME/games/theocracy}
CACHE=${CACHE:-$R/.cache}
export CACHE
URL=https://archive.org/download/theocracy-disc-2

die() { echo "error: $*" >&2; exit 1; }
[ "$(uname -m)" = x86_64 ] || die "this installer supports x86-64 only (for ARM see docs/INTERNALS.md)"
for c in python3 curl gcc md5sum sha256sum; do
  command -v "$c" >/dev/null || die "'$c' not found, please install it with your package manager"
done
command -v dpkg-deb >/dev/null || command -v ar >/dev/null || die "'ar' not found, please install binutils"

fetch() {  # fetch <name> <md5> <size>
  zip=$CACHE/download/$1.zip
  [ ! -f "$zip" ] || return 0
  echo "Downloading $1 ($3)..."
  curl -fL --retry 3 -C - -o "$zip.part" "$URL/$1.zip" || die "download failed, run this script again to resume"
  echo "$2  $zip.part" | md5sum -c --status || { rm -f "$zip.part"; die "bad checksum, run this script again"; }
  mv "$zip.part" "$zip"
}
mkdir -p "$CACHE/download"
fetch THEOCRACY_DISC1 744ce799c3059442570c519385fec0c5 "155 MB"
fetch THEOCRACY_DISC2 b247d7cb6e4d04b7fc2748f7f5bc6a09 "617 MB"

TMP=$(mktemp -d "$CACHE/unpack.XXXXXX")
trap 'rm -rf "$TMP"' EXIT
trap 'exit 1' INT TERM
echo "Unpacking..."
for n in 1 2; do python3 -I -m zipfile -e "$CACHE/download/THEOCRACY_DISC$n.zip" "$TMP"; done

echo "Building the game folder..."
CD1=$TMP/THEOCRACY_DISC1.cue "$R/build.sh" "$TMP/THEOCRACY_DISC2.cue" "$DST"

command -v pacat >/dev/null || command -v pw-cat >/dev/null ||
  echo "Note: no pacat or pw-cat found, so there will be no sound. Start the game with MOVIES=0, or it hangs after the intro logo."
echo
echo "Done. Play:  $DST/theocracy"
