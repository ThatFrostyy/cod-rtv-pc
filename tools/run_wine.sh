#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
# Respect an explicit prefix. Use the local port toolchain when installed.
if [ -z "${WINEPREFIX:-}" ] && [ -d ../../re-tools/wineprefix ]; then
  export WINEPREFIX="$(cd ../../re-tools/wineprefix && pwd)"
fi
export WINEDEBUG="${WINEDEBUG:--all}"
exec wine build-win/rtv.exe data/image_08810000.bin ../extracted
