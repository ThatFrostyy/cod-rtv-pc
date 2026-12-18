# rtv-port: Call of Duty: Roads to Victory (PSP) static-recompilation port

A work-in-progress PC port of *Call of Duty: Roads to Victory* (PSP, 2007). The game's MIPS code is statically
recompiled to C and linked against a hand-written PSP runtime (HLE kernel/graphics/audio/input). It builds a native
Linux binary (for debugging) and a Windows `.exe` that also runs under Wine.

[Pack a Windows build](#pack-a-windows-build) · [Play with a Windows friend](#play-with-a-windows-friend)

## Status
| Area | State |
|---|---|
| Single-player (Altavilla) | Plays; world, HUD, menus, lighting render correctly (~60 fps with the GL path) |
| Graphics | Software rasteriser + optional OpenGL (EGL/WGL) accelerator; `RTV_SOFTWARE=1` forces software |
| Sound effects | SAS ADPCM mixer, ALSA (Linux) / waveOut (Windows) |
| Music | ATRAC3+ streaming through FFmpeg |
| Cutscenes | PSMF demux, 480×272 H.264 video and ATRAC3+ audio |
| Mouse look | Relative movement and XInput right stick in the default control scheme |
| Saves | Automatic slot selection, persistent local files |
| Multiplayer | Experimental two-player ad hoc emulation. Tested on loopback in Brecourt |

## Controls (Windows build)
Click to capture the mouse. Press F1 or switch windows to release it. Use the default in-game control scheme.

| Action | Input |
|---|---|
| Move and look | WASD and mouse, or both XInput sticks |
| Fire and aim | Left and right mouse buttons |
| Reload, interact/switch, grenade | R, E, G |
| Stance | C or Ctrl |
| Objectives and pause | Tab and Esc |
| Menu navigation, accept and back | Arrows, Enter and Backspace |
| PSP triangle and square | T and Q |

Menus display keyboard shortcuts. Control Schemes is disabled in both Options menus so the PC bindings stay on
the default layout. The first click captures without firing.

Open **Game Options** in the main menu or pause menu. Use the arrows to change settings and Enter to save.
Turn/Look Speed controls relative mouse sensitivity. Turn Assist scales the game's turn rate. Invert Aim
reverses vertical movement and Iron Toggle switches right-click between hold and toggle. Auto Target and
Allow Crosshairs use the game's own targeting and HUD settings. `RTV_SENSITIVITY` is an optional extra
multiplier (default 1).

## Campaign saves

Run from the same directory each time. The game writes its profile under `savedata/` in the working directory.
Load Campaign restores the first available profile. The port automatically chooses the first offered slot
when saving, so New Campaign can replace that profile. Use separate `RTV_SAVE_DIR` folders to keep multiple
campaigns. The save format is local to the port. The Altavilla test script defaults to `savedata-test/`.

## Pack a Windows build

From the project root on Linux, run these commands once you have a working Windows build and extracted game.

```sh
cd port
python3 tools/pack_windows.py
```

The script rebuilds `build-win/rtv.exe`, packages the files and verifies the ZIP before replacing the previous
archive at **`port/dist/RTV-Windows-x64.zip`**. To configure a new build tree first, see [Build](#build).

On 64-bit Windows, right-click the ZIP, select **Extract All**, and open the **RTV** folder in a writable
location. Keep `rtv.exe`, `data` and `extracted` together. Double-click `rtv.exe` for single player or
`Multiplayer.cmd` for two players. A packaged build needs no compiler, Python, Wine or separate FFmpeg
installation on Windows. Keep `savedata` when upgrading.

## Play with a Windows friend

Use the same trusted LAN or a private VPN with direct connectivity between the two computers.
The port has no public matchmaking or authentication. Keep the game off the public internet.

1. Exchange **IPv4 addresses**. On Windows run `ipconfig` in Command Prompt. On Linux use `ip -4 addr`.
   Pick the active LAN adapter, or use the two VPN addresses when playing remotely. Each player enters
   **the other computer's address**, without a port. `127.0.0.1` only works on one computer.
2. **Linux host** — from `port/`, replace `192.168.1.42` with your friend's Windows address and run
   ```sh
   RTV_PLAYER=1 RTV_NAME=Host RTV_PEER=192.168.1.42 sh tools/run_wine.sh
   ```
   A Windows host can instead run `Multiplayer.cmd`, choose **1**, and enter the friend's address.
3. **Windows friend** — run `Multiplayer.cmd`, choose **2**, then enter the host's Linux or Windows address.
   For example, if the host is `192.168.1.20`, the friend enters `192.168.1.20`.
4. The host selects **Multiplayer → Create Game**. Start with **Brecourt → Deathmatch**.
   The friend selects **Multiplayer → Join Game** and chooses the host. Once both names appear,
   the host presses **Enter** to launch.

### If the lobby stays empty

- Check both IPs, the two different player numbers, and that each person started the multiplayer launcher
  or command. Close stale game instances before restarting. A guest Wi-Fi network may isolate devices.
- Allow the game through the firewall on the trusted network. For Brecourt the host receives **UDP 19001
  and 20100** and the friend receives **UDP 19002 and 40100**. Restrict access to the other player's IP.
- Two local Linux clients reached a Brecourt match. Separate PCs, Windows-to-Linux and VPN play are
  experimental. Original PSP clients cannot join.

### Test both sides locally

Run these from `port/` in separate terminals on one Linux PC.

```sh
RTV_PLAYER=1 RTV_NAME=Host RTV_SAVE_DIR=savedata-1 sh tools/run_wine.sh
RTV_PLAYER=2 RTV_NAME=Guest RTV_SAVE_DIR=savedata-2 sh tools/run_wine.sh
```

`sh tools/test_multiplayer.sh` starts a headless Linux pair and checks matchmaking, map loading and packets.

## Requirements
`cmake`, `ninja`, a C compiler (gcc/clang). For the `.exe`: an llvm-mingw (or mingw-w64) cross toolchain; Wine to run
it on Linux. The Windows build uses ImageMagick to package `../extracted/PSP_GAME/ICON0.PNG` as the executable and window icon. To regenerate `gen/`: Ghidra 12.x with an Allegrex (PSP) processor module and a JDK.

## Getting the game image
1. Dump your own UMD to an ISO and extract it so you have `PSP_GAME/USRDIR/...` (e.g. into `extracted/`).
2. Decrypt/extract `BOOT.BIN` to a relocatable PRX, rebase it at `0x08810000` (`tools/lift/rebase.py`) and export the
   flat image `data/image_08810000.bin` (`tools/lift/ExportImage.java`).
3. Run the lifter (`tools/lift/Lift.java`, plus `Seed/Census/Blocks`, see `tools/lift/`) in Ghidra headless to produce
   `gen/lifted_*.c`, `gen/gen_table.c`, `gen/stubs.c`, `gen/gen_funcs.h`.
Paths in `tools/lift/env.sh.example` need adjusting for your machine.

## Build

Run the media build once per target before configuring CMake. It downloads the checksum-pinned FFmpeg
7.1.3 archive, builds only the H.264 and ATRAC3+ decoders and puts their static libraries under `.deps/`.
It needs curl, sha256sum, tar with xz support and GNU make. Put llvm-mingw on PATH for the Windows build.
CMake warns and builds without movie and music decoding if the libraries are absent.

```bash
sh tools/build_media.sh linux
# Linux (debug/headless: dumps frames with RTV_DUMP_FRAMES, no window)
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux

# Windows exe (cross-compile)
sh tools/build_media.sh win
cmake -S . -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE="$PWD/mingw-toolchain.cmake" -DCMAKE_BUILD_TYPE=Release
cmake --build build-win

# Linux build with function-trace/watch tools (slow)
cmake -S . -B build-linux-ft -G Ninja -DRTV_FTRACE=ON && cmake --build build-linux-ft
```

## Run
```bash
# Windows exe on Linux via Wine
sh tools/run_wine.sh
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
files or the generated `gen/` code. The port source is MIT licensed (see `LICENSE`). FFmpeg remains under its own LGPL terms.
The source archive used by the media build is retained in `.deps/ff.tar.xz`.
