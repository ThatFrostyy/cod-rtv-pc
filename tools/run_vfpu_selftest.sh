#!/bin/sh
# Rebuilds and runs the VFPU self test against Ghidra's disassembly of every distinct VFPU word in the game.
# tools/lift/lift.py writes the disassembly to gen/vfpu_oracle.txt.
set -e
cd "$(dirname "$0")/.."
gcc -O1 -w -DRTV_VFPU_SELFTEST -Iruntime -o /tmp/rtv_vfpu_selftest tools/vfpu_selftest.c runtime/vfpu.c runtime/mem.c -lm -lpthread
/tmp/rtv_vfpu_selftest gen/vfpu_oracle.txt
