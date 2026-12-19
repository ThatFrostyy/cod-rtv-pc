#!/bin/sh
# Headless two-player Brecourt smoke test. Keep logs and snapshots for review.
set -eu
cd "$(dirname "$0")/.."
root=$(mktemp -d)
echo "Test output in $root"
pids=""
trap 'for pid in $pids; do kill "$pid" 2>/dev/null || true; done' EXIT
for i in 1 2; do
  dir=$root/$i
  mkdir "$dir"
  if [ "$i" = 1 ]; then
    keys="940:4000:6,1050:4000:6,1180:4000:6,1500:4000:6,1800:4000:6,2100:4000:6"
  else
    keys="990:40:6,1200:4000:6,1370:4000:6,1500:4000:6,1700:4000:6,1900:4000:6"
  fi
  if [ "${1:-}" = "--lan" ]; then
    unset RTV_PLAYER RTV_PEER
    # On one PC, let Create Game release the temporary discovery port first.
    if [ "$i" = 2 ]; then sleep 4; fi
  else
    export RTV_PLAYER=$i RTV_PEER=127.0.0.1
  fi
  RTV_SAVE_DIR="$dir" RTV_NOAUDIO=1 RTV_TRACE=1 \
  RTV_DUMP_FRAMES="$dir" RTV_DUMP_EVERY=50 \
  RTV_PRESS="300:4000:6,450:4000:6,600:4000:6,720:40:6,770:40:6,820:4000:6,$keys" \
    build-linux/rtv data/image_08810000.bin ../extracted >"$dir/log" 2>&1 &
  pids="$pids $!"
done
for tick in $(seq 1 120); do
  for pid in $pids; do kill -0 "$pid" 2>/dev/null || exit 1; done
  if [ -f "$root/1/frame_00048.ppm" ] && [ -f "$root/2/frame_00048.ppm" ]; then
    for i in 1 2; do
      grep -aq 'MatchingSelectTarget(.* = 00000000' "$root/$i/log"
      grep -aq 'mp1_brecourt.res]' "$root/$i/log"
      grep -aq 'PdpRecv(.* = 00000000' "$root/$i/log"
    done
    echo "Both clients matched, opened Brecourt and received packets. Check frame_00047.ppm in each directory."
    exit 0
  fi
  sleep 1
done
exit 1
