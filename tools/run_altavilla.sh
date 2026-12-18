#!/bin/sh
# Cross also aims down in gameplay. Stop after accepting the loading prompt.
set -eu
cd "$(dirname "$0")/.."
export RTV_PRESS="300:0x4000:6,450:0x4000:6,600:0x4000:6,750:0x4000:6,900:0x4000:6,1050:0x4000:6,1300:0x4000:6,1500:0x4000:6,1650:0x4000:6"
exec "${1:-build-linux/rtv}" data/image_08810000.bin ../extracted
