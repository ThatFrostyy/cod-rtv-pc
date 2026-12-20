"""Replay the Elmira door checkpoint in an isolated Linux or Wine run.

Run from the port with python tools/run_glider.py [2|4] for Wine or omit the
scale for native headless. Inspect frames 30-40 for the door and yard.
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
USR = Path("PSP_GAME/USRDIR")


def checkpoint_disc(disc):
    # Specialize only the test copy. Preserve every indexed Lua record size.
    source = ROOT.parent / "extracted"
    menu = USR / "lua.res"
    mission = USR / "lua/levels/27_elmira_a_lua.res"
    for file in source.rglob("*"):
        relative = file.relative_to(source)
        if file.is_dir():
            (disc / relative).mkdir(parents=True, exist_ok=True)
        elif relative not in (menu, mission):
            (disc / relative).symlink_to(file)
    data = (source / menu).read_bytes()
    data = data.replace(b'"levels/25_salerno_a"', b'"levels/27_elmira_a" ')
    (disc / menu).write_bytes(data.replace(b'level="25"', b'level="27"'))
    data = (source / mission).read_bytes()
    start = data.index(b'function onEnter_wf_intro()')
    end = data.index(b'usSoldier1 = makeNPC', start)
    intro = (b"function onEnter_wf_intro()\n disableWayfield('wf_intro') "
             b"yieldSeconds(1) checkpoint(2) yieldSeconds(1) killPlayer() do return end\n")
    if len(intro) > end - start:
        raise ValueError("Unexpected Elmira resource layout")
    (disc / mission).write_bytes(data[:start] + intro.ljust(end-start) + data[end:])


def main():
    if sys.argv[1:] not in ([], ["2"], ["4"]):
        raise SystemExit(__doc__)
    out = Path(tempfile.mkdtemp(prefix="rtv-glider-"))
    print("Test output", out, flush=True)
    (out / "save").mkdir()
    checkpoint_disc(out / "disc")
    env = os.environ.copy()
    accept = [300,450,600,750,900,1050,1300,1500,1650,1900,2100,2350,2600,2900]
    buttons = [f"{frame}:4000:6" for frame in accept]
    buttons.extend(["3000:10000:140", "3420:10000:310", "3710:200:280"])
    env.update(RTV_NOAUDIO="1", RTV_MEMSTATS="1", RTV_SAVE_DIR=str(out / "save"), RTV_DUMP_FRAMES=str(out),
               RTV_DUMP_EVERY="100", RTV_FPS="1", RTV_PRESS=",".join(buttons),
               RTV_MOUSE="3380:-16:0:27")
    if sys.argv[1:]:
        prefix = ROOT.parent.parent / "re-tools/wineprefix"
        if prefix.is_dir():
            env.setdefault("WINEPREFIX", str(prefix))
        env.setdefault("WINEDEBUG", "-all")
        (out / "rtv.ini").write_text(f"[Display]\r\nMode=0\r\nRenderScale={sys.argv[1]}\r\n")
        command = ["wine", shutil.copy(ROOT / "build-win/rtv.exe", out)]
    else:
        command = [shutil.copy(ROOT / "build-linux/rtv", out)]
    command.extend(["data/image_08810000.bin", str(out / "disc")])
    with subprocess.Popen(command, cwd=ROOT, env=env) as game:
        try:
            status = game.wait(timeout=120)
            raise SystemExit(f"Game exited early with status {status}")
        except subprocess.TimeoutExpired:
            game.terminate()
            if not (out / "frame_00040.ppm").exists():
                raise SystemExit("Replay did not reach 4000 frames")


if __name__ == "__main__":
    main()
