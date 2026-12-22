# Call of Duty: Roads to Victory PC port

A PC port of the 2007 PSP game. The original code is translated to C and compiled for Windows, so this isn't an
emulator. It runs at 60 fps with mouse and keyboard or a gamepad, and can render at up to 4x the PSP resolution.

You need your own copy of the game, USA version (ULUS10218). There are no game files in this repo.

## What works

All 14 missions load and run, with sound, music, cutscenes and saves. Every checkpoint has been run with a test script,
but nobody has played the whole campaign through yet, so expect some bugs. Multiplayer is experimental: two players
over LAN, and so far only tested on a single PC.

## Building

You build on 64-bit Linux, even though the result is a Windows program. WSL on Windows should work too, but hasn't been
tried yet.

Dump your UMD to an ISO, then run this in the repo folder:

```sh
sh setup.sh /path/to/game.iso
```

The script tells you if a program is missing and how to install it. It downloads everything else (about 800 MB),
extracts the ISO to `../extracted`, translates the game code and builds it. That takes a few minutes plus the download,
and you should have about 6 GB of free space.

The finished game is in `dist/RTV`, and there's a ZIP next to it if you want to move it to another PC. Start `rtv.exe`,
or `wine rtv.exe` on Linux. After updating the repo, run `sh setup.sh` again. Your saves are kept.

Please don't upload your build anywhere. The exe has the game's code in it, even without the other files.

## Controls

| Action | Key |
|---|---|
| Move | WASD |
| Look | Mouse |
| Fire / aim | Left / right mouse button |
| Reload | R |
| Use, pick up or switch weapon | E, 1, 2, 3 or mouse wheel |
| Grenade | G |
| Change stance | C or Ctrl |
| Objectives | Tab |
| Pause | Esc |
| Menus | Arrows, Enter, Backspace |

Click the game to grab the mouse and press F1 to let go of it. F3 opens the settings for window size, fullscreen,
render resolution and hotkeys. Mouse speed, inverted aim and aim assist are in the game's own options menu.

XInput gamepads work too: sticks to move and look, triggers to aim and fire.

## Saves

Saves are in the `savedata` folder next to the exe. The game always uses the first slot, so starting a new campaign can
overwrite your old one. Copy the folder somewhere first if you want to keep it.

## Multiplayer

Both players need the same version of the port, each built from their own copy of the game.

1. Connect both PCs to the same network and pick Multiplayer in the main menu.
2. One player picks Create Game, the other picks Join Game and waits a few seconds for the host to show up.
3. When both players are in the lobby, the host presses Enter.

If the host doesn't show up, allow the game through the firewall on both PCs and stay off guest Wi-Fi. On a VPN, set
`RTV_PEER` to the other PC's IP address, and `RTV_PLAYER` to `1` on the host and `2` on the other PC, before you start
the game.

## Problems

If the game crashes, open an issue with `rtv.log` and `rtv.previous.log` from the game folder and say what you were
doing. If the graphics look broken, try setting `RTV_SOFTWARE=1`. It's a lot slower but doesn't use the GPU.

## Working on the code

The PSP side (graphics, sound, input, files) is in `runtime` and the code translator is in `tools/lift`. To check that
your changes didn't break a mission, run the setup once, then make a Linux build and run the test script. The Linux build
has no window and is only for testing.

```sh
sh tools/build_media.sh linux
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux
python3 tools/sweep_missions.py      # add -c to test every checkpoint
```

Never commit `gen`, `data/image_08810000.bin` or anything else that comes from the game.

## License

The port's code is under the [MIT license](LICENSE). FFmpeg and the Liberation Sans font have their own licenses, which
are in `tools/windows`. This is a fan project and has nothing to do with Activision or Treyarch.
