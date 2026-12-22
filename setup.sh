#!/bin/sh
# Build the Windows version from your own disc image: sh setup.sh game.iso
# Downloads its tools to .deps/ (about 800 MB). Run it again after an update, finished steps are skipped.
set -eu

fail() { echo "setup: $*" >&2; exit 1; }

[ $# -le 1 ] || fail "usage: sh setup.sh game.iso"
iso=
if [ $# = 1 ]; then
  [ -f "$1" ] || fail "$1 not found"
  iso=$(realpath "$1")
fi
cd "$(dirname "$0")"
[ "$(uname -s) $(uname -m)" = "Linux x86_64" ] || fail "this needs 64-bit x86 Linux (WSL on Windows)"

missing=
for tool in cmake ninja gcc make curl python3 7z unzip xz; do
  command -v "$tool" >/dev/null || missing="$missing $tool"
done
command -v magick >/dev/null || command -v convert >/dev/null || missing="$missing imagemagick"
if [ -n "$missing" ]; then
  echo "Missing programs:$missing" >&2
  echo "Install them with:" >&2
  if command -v apt >/dev/null; then
    echo "  sudo apt install cmake ninja-build gcc make curl python3 p7zip-full unzip xz-utils imagemagick" >&2
  elif command -v dnf >/dev/null; then
    echo "  sudo dnf install cmake ninja-build gcc make curl python3 p7zip p7zip-plugins unzip xz ImageMagick" >&2
  elif command -v pacman >/dev/null; then
    echo "  sudo pacman -S --needed cmake ninja gcc make curl python 7zip unzip xz imagemagick" >&2
  else
    echo "  your package manager" >&2
  fi
  exit 1
fi

tmp=
trap 'if [ -n "$tmp" ]; then rm -rf "$tmp"; fi' EXIT
trap 'exit 1' HUP INT TERM

game=../extracted
if [ ! -d "$game" ]; then
  [ -n "$iso" ] || fail "usage: sh setup.sh game.iso"
  echo "== Extracting the game"
  tmp=$(mktemp -d ../extracted.XXXXXX)
  7z x -y -o"$tmp" "$iso" PSP_GAME >/dev/null || fail "$iso could not be extracted"
  sum=$(sed -n 's/^BOOT_SHA256 = "\(.*\)"$/\1/p' tools/lift/lift.py)
  echo "$sum  $tmp/PSP_GAME/SYSDIR/BOOT.BIN" | sha256sum -c --status 2>/dev/null ||
    fail "$iso is not the USA version of the game (ULUS10218)"
  chmod 755 "$tmp"
  mv "$tmp" "$game"
  tmp=
fi

# get NAME SHA256 URL: download and unpack an archive to .deps/NAME
get() {
  [ ! -d ".deps/$1" ] || return 0
  echo "== Downloading ${1##*/}"
  archive=.deps/${3##*/}
  if ! echo "$2  $archive" | sha256sum -c --status 2>/dev/null; then
    curl -fL# --retry 3 -o "$archive" "$3"
    echo "$2  $archive" | sha256sum -c --status || fail "$archive has the wrong checksum, try again"
  fi
  tmp=$(mktemp -d .deps/unpack.XXXXXX)
  case "$archive" in
    *.zip) unzip -q "$archive" -d "$tmp" ;;
    *) tar xf "$archive" -C "$tmp" ;;
  esac
  mv "$tmp"/* ".deps/$1"      # every archive holds a single folder
  rmdir "$tmp"
  tmp=
  rm "$archive"
}
mkdir -p .deps
get jdk 760f91b22c3efc9bd1b64ff950598231be82928cc807e30691a0e7a2995a62c0 \
  https://github.com/adoptium/temurin25-binaries/releases/download/jdk-25.0.5.1%2B2/OpenJDK25U-jdk_x64_linux_hotspot_25.0.5.1_2.tar.gz
get ghidra 2c2cd776db3c1f6a097ba418922378ac3649cadd5e844a6f5f088ae628a7be67 \
  https://github.com/NationalSecurityAgency/ghidra/releases/download/Ghidra_12.2_build/ghidra_12.2_PUBLIC_20261016.zip
get ghidra/Ghidra/Extensions/ghidra-allegrex 926e3fce9e64e213c9aab0d4f1c91dfd0872609ace5419c996e6d031e587e13a \
  https://github.com/kotcrab/ghidra-allegrex/releases/download/v21.6/ghidra_12.2_PUBLIC_20261031_ghidra-allegrex.zip
get llvm-mingw 7f4e94c4c3a22644d55d161c15c3c0cb4aae2373a83af87e460bb8c0af7058be \
  https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/llvm-mingw-20261215-ucrt-ubuntu-22.04-x86_64.tar.xz
export JAVA_HOME="$PWD/.deps/jdk"
export PATH="$JAVA_HOME/bin:$PWD/.deps/llvm-mingw/bin:$PATH"

# Translate again when the translator changed.
if [ ! -f gen/gen_table.c ] || [ ! -f data/image_08810000.bin ] ||
   [ -n "$(find tools/lift -type f -newer gen/gen_table.c)" ]; then
  echo "== Translating the game code, this takes a few minutes"
  python3 tools/lift/lift.py --ghidra .deps/ghidra
fi

if [ ! -f .deps/win/rtv/lib/libavcodec.a ]; then
  echo "== Building FFmpeg"
  sh tools/build_media.sh win >.deps/ffmpeg.log 2>&1 || fail "FFmpeg failed to build, see .deps/ffmpeg.log"
fi

echo "== Building the game"
cmake -S . -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE="$PWD/mingw-toolchain.cmake" -DCMAKE_BUILD_TYPE=Release
python3 tools/pack_windows.py
echo
echo "Done. The game is in dist/RTV, start rtv.exe there."
