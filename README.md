# rtv-port: Call of Duty: Roads to Victory (PSP) static-recompilation port

A work-in-progress PC port of *Call of Duty: Roads to Victory* (PSP, 2007). The game's MIPS code is statically
recompiled to C and linked against a hand-written PSP runtime (HLE kernel/graphics/audio/input). It builds a native
Linux binary (for debugging) and a Windows `.exe` that also runs under Wine.

> **No game content is in this repo.** You need your own legally obtained copy of the game. The recompiled C (`gen/`),
> the code image and the extracted assets are derived from the game and are deliberately git-ignored. This repo holds
> only the runtime, build files and the recompiler tooling.

## Status
| Area | State |
|---|---|
| Single-player (Altavilla) | Plays; world, HUD, menus, lighting render correctly (~60 fps with the GL path) |
| Graphics | Software rasteriser + optional OpenGL (EGL/WGL) accelerator; `RTV_SOFTWARE=1` forces software |
| Sound effects | SAS ADPCM mixer, ALSA (Linux) / waveOut (Windows) |
| Music | Silent (ATRAC3+ not decoded yet) |
| Cutscenes | Grey (H.264 PMF not decoded yet) |
| Mouse look | **Not finished** (keys/mouse capture written, camera hook missing) |
| Saves, multiplayer | Not done |

## Controls (Windows build)
WASD move, mouse look (click window to capture, F1 releases; WIP), LMB fire, RMB aim, R reload, E interact/switch,
G grenade, C/Ctrl stance, Tab objectives, Esc pause, Enter accept, Backspace back, arrows = D-pad. XInput pads work.

## Requirements
`cmake`, `ninja`, a C compiler (gcc/clang). For the `.exe`: an llvm-mingw (or mingw-w64) cross toolchain; Wine to run
it on Linux. To regenerate `gen/`: Ghidra 12.x with an Allegrex (PSP) processor module and a JDK.

## Getting the game image
1. Dump your own UMD to an ISO and extract it so you have `PSP_GAME/USRDIR/...` (e.g. into `extracted/`).
2. Decrypt/extract `BOOT.BIN` to a relocatable PRX, rebase it at `0x08810000` (`tools/lift/rebase.py`) and export the
   flat image `data/image_08810000.bin` (`tools/lift/ExportImage.java`).
3. Run the lifter (`tools/lift/Lift.java`, plus `Seed/Census/Blocks`, see `tools/lift/`) in Ghidra headless to produce
   `gen/lifted_*.c`, `gen/gen_table.c`, `gen/stubs.c`, `gen/gen_funcs.h`.
Paths in `tools/lift/env.sh.example` need adjusting for your machine.

## Build
```bash
# Linux (debug/headless: dumps frames with RTV_DUMP_FRAMES, no window)
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux

# Windows exe (cross-compile)
cmake -S . -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE="$PWD/mingw-toolchain.cmake" -DCMAKE_BUILD_TYPE=Release
cmake --build build-win

# Linux build with function-trace/watch tools (slow)
cmake -S . -B build-linux-ft -G Ninja -DRTV_FTRACE=ON && cmake --build build-linux-ft
```

## Run
```bash
# Windows exe on Linux via Wine
WINEDEBUG=-all WINEPREFIX=$HOME/.wine-rtv wine build-win/rtv.exe data/image_08810000.bin ../extracted
# native headless build (scripted run to the first mission)
sh tools/run_altavilla.sh
```
Useful env vars: `RTV_FPS=1`, `RTV_SOFTWARE=1`, `RTV_NOAUDIO=1`, `RTV_DUMP_FRAMES=<dir>` + `RTV_DUMP_EVERY=<n>`,
`RTV_PRESS="<present>:<hexmask>:<frames>,..."` (scripted pad), `RTV_MOUSE="<present>:<dx>:<dy>:<frames>"`.

## Layout
`runtime/` PSP runtime (HLE, GE/GPU emulation, audio, input, MIPS/VFPU interpreter) - `tools/` scripts and the Ghidra
lifter - `CMakeLists.txt`, `mingw-toolchain.cmake`.

## Legal
Unofficial fan/preservation project, not affiliated with or endorsed by Activision or Treyarch. Do not distribute game
files or the generated `gen/` code. Code here is MIT licensed (see `LICENSE`).
