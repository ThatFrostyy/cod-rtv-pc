#!/usr/bin/env python3
"""Pack a portable Windows build for your own use.

The package holds your whole game, and rtv.exe itself holds the recompiled game code and its icon. Never publish
or share either of them, for example as a GitHub release."""
import os
from pathlib import Path
import subprocess
import tempfile
from zipfile import ZipFile, ZIP_DEFLATED

ROOT = Path(__file__).resolve().parents[1]
USR = ROOT.parent / "extracted/PSP_GAME/USRDIR"
DIST = ROOT / "dist"
OUTPUT = DIST / "RTV-Windows-x64-PRIVATE.zip"


def main():
    subprocess.run(["cmake", "--build", "build-win"], cwd=ROOT, check=True)
    files = {
        "rtv.exe": ROOT / "build-win/rtv.exe",
        "runtime/image_08810000.bin": ROOT / "data/image_08810000.bin",
        "runtime/font.ttf": ROOT / "data/font.ttf",
        "runtime/licenses/LICENSE.txt": ROOT / "LICENSE",
    }
    for name in ("Liberation-Sans-LICENSE.txt",
                 "FFmpeg-LGPL-2.1.txt"):
        files["runtime/licenses/" + name] = ROOT / "tools/windows" / name
    for name in ("lua.res", "system.res", "loc/eng.res", "levels/multiplayer/mp1_brecourt.res"):
        if not (USR / name).is_file():
            raise SystemExit(f"Missing extracted game file: {USR / name}")
    for path in sorted(USR.rglob("*")):
        rel = path.relative_to(USR)
        if path.is_symlink() or any(part.startswith(".") for part in rel.parts):
            continue
        if path.is_file():
            files["runtime/PSP_GAME/USRDIR/" + rel.as_posix()] = path
    DIST.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=DIST) as tmp:
        archive = Path(tmp) / OUTPUT.name
        with ZipFile(archive, "w", ZIP_DEFLATED, compresslevel=3) as z:
            for name, path in files.items():
                dest = "RTV/" + name
                if name.endswith(".txt"):
                    z.writestr(dest, path.read_text(encoding="utf-8").replace("\n", "\r\n"))
                else:
                    z.write(path, dest)
        with ZipFile(archive) as z:
            bad = z.testzip()
            if bad:
                raise SystemExit(f"ZIP verification failed: {bad}")
            # Only update packaged files. Never remove existing player saves.
            z.extractall(DIST)
        os.replace(archive, OUTPUT)
    print(f"Verified {OUTPUT} ({OUTPUT.stat().st_size / 2**20:.1f} MiB, {len(files)} files)")
    print("Contains your copy of the game, including rtv.exe itself. Do not publish or share it.")


if __name__ == "__main__":
    main()
