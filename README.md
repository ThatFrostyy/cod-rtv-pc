# rtv-port: Call of Duty: Roads to Victory (PSP) static-recompilation port

A work-in-progress PC port of *Call of Duty: Roads to Victory* (PSP, 2007). The game's MIPS code is statically
recompiled to C and linked against a hand-written PSP runtime (HLE kernel/graphics/audio/input). It builds a native
Linux binary (for debugging) and a Windows `.exe` that also runs under Wine.

[Pack a Windows build](#pack-a-windows-build) · [Play with a Windows friend](#play-with-a-windows-friend)

## Status
| Area | State |
|---|---|
| Single-player | All 14 missions start, and all 91 scripted checkpoints load and play for about 20 seconds in automated runs at ~60 fps. No mission has been played from start to finish by hand |
| Script errors | Handled as on the PSP: the failing script task stops and the message goes to `rtv.log` |
| Level streaming | 256 MiB guest memory pool; the earlier 32 MiB limit ran out during MG42 animation loading |
| Graphics | OpenGL 3.3 compatibility renderer (EGL/WGL) with software fallback. Fog, mipmaps, stencil and destination alpha are supported; the software path has no mipmaps. Set `RTV_SOFTWARE=1` to force software. |
| Sound effects | SAS ADPCM mixer, ALSA (Linux) / waveOut (Windows) |
| Music | ATRAC3+ streaming through FFmpeg |
| Cutscenes | PSMF demux, 480×272 H.264 video and ATRAC3+ audio |
| Mouse look | Relative movement and XInput right stick; PC build forces the alternate action scheme |
| Saves | Automatic slot selection, persistent local files |
| Multiplayer | Experimental two-player ad hoc emulation. Tested LAN broadcast with two local clients in Brecourt |

## Controls (Windows build)
Press **F3** to open **RTV Settings**. It offers 960×544 and 1280×720 window sizes, a 1920×1080 Full HD
borderless mode when supported by the display, and borderless fullscreen at the desktop resolution. The image keeps its aspect ratio
with black bars where needed. Smooth scaling is enabled by default; the filter can be switched to nearest
neighbor for sharp pixels. Full HD output alone only enlarges the PSP's 480×272 image. **Internal render
resolution** renders supported 3D scenes at 2x, 3x or 4x the native resolution before presenting them,
which improves geometry edges and fine geometric detail. PSP texture art keeps its original detail. This option
needs OpenGL acceleration; if the renderer cannot start or allocate the selected size it logs a fallback
to native resolution. Higher scales use more GPU memory and can reduce frame rate, so use Native for the
smoothest performance on slower hardware. The existing smooth/nearest filter still controls how the final
image is scaled to the window.

Use the visible `<` and `>` buttons to cycle settings; changes save automatically to `rtv.ini` beside the
executable. Click the game to capture the mouse; pressing the configured release key or switching windows
releases it. The game uses its alternate action scheme internally so face buttons are actions rather than
camera directions.

| Action | Input |
|---|---|
| Move and look | WASD and mouse, or both XInput sticks |
| Fire and aim | Left and right mouse buttons |
| Reload, interact/pick up, grenade | R, E, G |
| Cycle weapon | 1 = previous; 2 or 3 = next |
| Stance | Up arrow, C or Ctrl |
| Objectives and pause | Tab and Esc |
| Menu navigation, accept and back | Arrows, Enter and Backspace |

Menus display keyboard shortcuts. Control Schemes is disabled in both Options menus. E interacts and picks
things up; number keys switch weapons without triggering the contextual interaction. The first click captures
without firing.

Open **Game Options** in the main menu or pause menu. Use the arrows to change settings and Enter to save.
Turn/Look Speed controls relative mouse sensitivity. Turn Assist scales the game's turn rate. Invert Aim
reverses vertical movement and Iron Toggle switches right-click between hold and toggle. Auto Target and
Allow Crosshairs use the game's own targeting and HUD settings. Mouse look follows Turn/Look Speed,
Turn Assist, and Invert Aim. Disabling Auto Target also disables the game's aim correction while aiming;
mouse movement still turns the camera normally. Holding right mouse slows movement while aiming.
`RTV_SENSITIVITY` is an
optional extra mouse sensitivity multiplier (default 1).

## Crash logs

The game writes **`rtv.log`** beside `rtv.exe` (or the Linux executable). It records startup details,
renderer and internal resolution, runtime and game script errors, and crash information (including the guest
registers) when the process catches a fatal error. At the next launch, the prior log is kept as **`rtv.previous.log`**. If the game closes unexpectedly,
send both files from the game folder with a short note about what you were doing. The folder needs to be
writable for the logs to be created.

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

The same command also prepares a playable **`port/dist/RTV/`** folder.
The ZIP contains the executable and one `runtime/` directory with game
data, fonts and licenses. Saves stay in `savedata/` beside the executable and are never packed.

Extract the whole ZIP to a writable location. On 64-bit Windows open **rtv.exe**.
On Linux open a terminal in the extracted RTV folder and run **`wine rtv.exe`**.
Both modes use this executable. Keep the runtime folder beside it when moving the game.

## Play with a Windows friend

Use the same build on both PCs and connect to the same trusted local network.
Discovery uses IPv4 broadcasts. The game has no public matchmaking or authentication.

1. Open **rtv.exe** and choose **Multiplayer** on both computers.
2. On the host choose **Create Game** and set up the match. Try **Brecourt → Deathmatch**.
3. On the second PC choose **Join Game**. Wait a few seconds and select the listed host.
4. Once both players appear, the host presses **Enter** to start.

### If the lobby stays empty

- The current transport supports two players and discovers one host at a time.
  Avoid guest Wi-Fi with device isolation. Broadcasts usually stay within one subnet.
- Allow the game through the firewall on the trusted network. For Brecourt the host receives
  UDP 19001 and 20100 and the guest receives UDP 19002 and 40100. Keep access local.
- For a private VPN without broadcast support, set `RTV_PEER` to the other PC's IPv4
  and `RTV_PLAYER` to `1` on the host or `2` on the guest before launching on both PCs.
- Brecourt worked with two local Linux clients and with the Windows build under Wine hosting
  a Linux client on the same machine. Separate PCs, native Windows and VPN play remain unverified.
  One longer test exited with an out-of-memory error on the host. A repeat run passed.

### Test both sides locally

Run these from `port/` in separate terminals on one Linux PC.

```sh
RTV_PLAYER=1 RTV_NAME=Host RTV_SAVE_DIR=savedata-1 sh tools/run_wine.sh
RTV_PLAYER=2 RTV_NAME=Guest RTV_SAVE_DIR=savedata-2 sh tools/run_wine.sh
```

`sh tools/test_multiplayer.sh` starts a headless Linux pair and checks matchmaking, map loading and packets.
Use `sh tools/test_multiplayer.sh --lan` to test broadcast discovery on a trusted network.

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

Set `RTV_MEMSTATS=1` to record guest heap usage, peak usage, live block count,
free bytes and the largest free block every 300 frames in `rtv.log`. This also
logs allocations and releases of at least 1 MiB. The game reserves a large
pool at startup and manages individual assets inside it. The counters see
the pool as one allocation. They exclude host and GPU memory. Allocation
failures in the guest heap are logged even when statistics are disabled.

## Regression checks

The GPU handles supported vertex transforms, skeletal animation, lighting,
triangle draws and full depth clears. Windows shares scaled textures with the
display thread when WGL sharing is available. Native framebuffer data is still
copied back for game reads. Unsupported operations use CPU paths.

Set `RTV_GE_PROFILE=1` for host timings and draw counts every 60 frames.
Use `RTV_CPU_VERTEX=1` to compare CPU vertex processing or `RTV_GL_READBACK=1`
to disable Windows texture sharing. To capture the Windows OpenGL output,
set `RTV_DUMP_DISPLAY` to an existing directory. Capture adds overhead.

Run the Linux EGL checks for vertex processing, fog, mipmaps, stencil, channel masks and depth clears
at each scale with

```bash
gcc -O2 -Iruntime tools/ge_selftest.c runtime/mem.c runtime/platform_null.c runtime/input_script.c -pthread -ldl -lm -o /tmp/rtv-ge-test
RTV_NOAUDIO=1 /tmp/rtv-ge-test
```

To smoke-test the campaign with the Linux build, run

```bash
python3 tools/sweep_missions.py                     # the opening of every mission
python3 tools/sweep_missions.py 16_scheldt_a:3      # one mission from checkpoint 3
python3 tools/sweep_missions.py -c -j 8             # every checkpoint of every mission
```

Each run uses its own temporary copy of the binary, saves and patched menu or level script. The tool lists early exits,
suspicious log lines and the slowest seconds, and writes a `sheet.png` contact sheet per run if ImageMagick is installed. Look at the
sheets too, since a stuck screen keeps presenting frames. Too many parallel jobs lower the frame rates it reports.
It sets `RTV_GE_AUDIT=1`, which logs each unsupported graphics feature the game uses once.

Run `python3 tools/run_glider.py 4` from Linux with Wine to test Glider Crash at
1920×1088. Use `2` for 960×544 or omit the argument for native headless testing.
The script mutes the game, enables heap statistics, uses a temporary save directory and changes two temporary resources
to start Elmira and reload checkpoint 2. It prints the output folder and stops
after two minutes. Check frames 30–40 for the ally opening the door, the move
outside and combat. The frame counter alone only confirms that rendering continued.
The captures show the native framebuffer. Check `rtv.log` for the internal scale.

To check heap reuse, font cleanup and thread deletion on Linux, run

```bash
gcc -O2 -Iruntime -ffunction-sections -fdata-sections -Wl,--gc-sections tools/memory_selftest.c runtime/mem.c runtime/sched.c -lm -pthread -o /tmp/rtv-memory-test
/tmp/rtv-memory-test
```

The test deliberately requests an oversized allocation and checks that it fails.

To check audio output at guest memory boundaries, run

```bash
gcc -O2 -Iruntime tools/audio_selftest.c runtime/mem.c -pthread -o /tmp/rtv-audio-test
/tmp/rtv-audio-test
```

## Layout
`runtime/` PSP runtime (HLE, GE/GPU emulation, audio, input, MIPS/VFPU interpreter) - `tools/` scripts and the Ghidra
lifter - `CMakeLists.txt`, `mingw-toolchain.cmake`.

## Legal
Unofficial fan/preservation project, not affiliated with or endorsed by Activision or Treyarch. Do not distribute game
files or the generated `gen/` code. The port source is MIT licensed (see `LICENSE`). FFmpeg remains under its own LGPL terms.
The source archive used by the media build is retained in `.deps/ff.tar.xz`.
