#!/bin/sh
# Rebuilds and runs the VFPU self test against Ghidra's disassembly of every distinct VFPU word in the game.
# Regenerate the oracle (after re-lifting) with tools/VDump.java: list the distinct words from gen/lifted_*.c
# (grep -ho "vfpu_exec(c, 0x[0-9a-f]*u)"), then run it as a Ghidra postScript: VDump.java <words.txt> <out.txt>.
set -e
cd "$(dirname "$0")/.."
gcc -O1 -w -DRTV_VFPU_SELFTEST -Iruntime -o /tmp/rtv_vfpu_selftest tools/vfpu_selftest.c runtime/vfpu.c runtime/mem.c -lm -lpthread
/tmp/rtv_vfpu_selftest tools/vfpu_ghidra_oracle.txt
