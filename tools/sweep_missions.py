"""Smoke-test campaign missions headlessly, several at a time.

usage: python3 tools/sweep_missions.py [-j JOBS] [-t SECONDS] [-c] [-o DIR] [MISSION[:CHECKPOINT] ...]

Every run gets its own copy of the Linux binary, save folder and patched menu resource, so logs never collide
and the extracted game is never written to. A mission is started through the normal New Campaign flow, then the
player walks, looks around and shoots. With a checkpoint number, the mission's copied script saves that checkpoint
and kills the player after a few seconds, so the game itself restarts there; -c does this for every checkpoint. The summary lists crashes and suspicious log lines; also look at the
contact sheet of each mission, since a stuck loading screen keeps presenting frames.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT.parent / "extracted"
MENU = Path("PSP_GAME/USRDIR/lua.res")
MISSIONS = """25_salerno_a 28_elmira_b 27_elmira_a b24_level 31_market_b 36_market_d 32_market_c
16_scheldt_a 18_scheldt_c 19_scheldt_d 23_blockbuster_b 01_arnhem_a 02_assault_a 04_burpgun_a""".split()
SUSPICIOUS = re.compile(r"FATAL|CRASH|DEADLOCK|UNIMPLEMENTED|Interpreting|Allocation failed|table full|GEAUDIT|"
                        r"curved surface|interp:|guest trap|script error|lua|error", re.I)


def patched(data, old, new):
    """Replace old in place. Every record in a resource must keep its size."""
    if data.count(old) != 1 or len(new) > len(old):
        raise ValueError(f"Unexpected resource layout for {old!r}")
    return data.replace(old, new.ljust(len(old)))


def script_path(mission):
    return Path(f"PSP_GAME/USRDIR/lua/levels/{mission}_lua.res")


def checkpoints(mission):
    """Number the entries of the script's checkpointTable. Their function names follow no fixed pattern."""
    code = re.sub(rb"--\[\[.*?\]\]|--[^\n]*", b"", (SOURCE / script_path(mission)).read_bytes(), flags=re.S)
    table = re.search(rb"checkpointTable\s*=\s*\{(.*?)\}", code, re.S)[1]
    return range(1, len(re.findall(rb"\w+", table)) + 1)


def start_at_checkpoint(data, checkpoint):
    """Add a restart at a checkpoint to the first onLevelStart, taking the space from the indentation after it.

    The mission's own start still runs: without the models it loads, its first events would use null pointers."""
    head = re.search(rb"^function onLevelStart\s*\(\s*levelName\s*\)", data, re.M)
    code = (b" local restart = make_task(function() yieldSeconds(6) checkpoint(%d) yieldSeconds(1) killPlayer() end)"
            b" restart:resume()") % checkpoint
    size = 0
    while size < len(data) - head.end():
        size += 1
        body = data[head.end():head.end() + size]
        short = re.sub(rb"\n[ \t]+", b"\n", body)
        if len(code) + len(short) <= size and body.endswith(b"\n"):
            return data[:head.end()] + code + b" " * (size - len(code) - len(short)) + short + data[head.end() + size:]
    raise ValueError("No room for the checkpoint")


def make_disc(disc, mission, checkpoint):
    script = script_path(mission)
    for file in SOURCE.rglob("*"):
        relative = file.relative_to(SOURCE)
        if file.is_dir():
            (disc / relative).mkdir(parents=True, exist_ok=True)
        elif relative != MENU and not (checkpoint and relative == script):
            (disc / relative).symlink_to(file)
    # The campaign list pads this first entry, which leaves room for the longest mission name.
    first = re.compile(rb'file    = "levels/25_salerno_a",(\s+current="item1",\s+)level="25"')
    data = (SOURCE / MENU).read_bytes()
    old = first.search(data)
    number = "24" if mission == "b24_level" else mission[:2]
    new = f'file="levels/{mission}",'.encode() + old[1] + f'level="{number}"'.encode()
    (disc / MENU).write_bytes(patched(data, old[0], new))
    if checkpoint:
        (disc / script).write_bytes(start_at_checkpoint((SOURCE / script).read_bytes(), checkpoint))


def prepare(job, out):
    mission, _, checkpoint = job.partition(":")
    folder = out / job.replace(":", "-")
    (folder / "save").mkdir(parents=True)
    make_disc(folder / "disc", mission, int(checkpoint or 0))
    shutil.copy(ROOT / "build-linux/rtv", folder)


def run(job, args, out):
    folder = out / job.replace(":", "-")
    later = 1000 if ":" in job else 0  # Dying and reloading comes before the checkpoint's gameplay.
    # Cross accepts menus and loading prompts, but aims down in gameplay.
    press = [f"{frame}:4000:6" for frame in (300, 450, 600, 750, 900, 1050, 1300, 1500, 1650, 1900, 2100)]
    if later:
        press += [f"{frame}:4000:6" for frame in range(2250, 3250, 150)]
    press += [f"{frame + later}:{action}" for frame, action in (
        (2300, "10000:200"), (2550, "200:60"), (2650, "10000:250"), (2950, "200:80"), (3050, "30000:200"), (3300, "200:60"))]
    env = os.environ | dict(RTV_NOAUDIO="1", RTV_GE_AUDIT="1", RTV_FPS="1", RTV_SAVE_DIR=str(folder / "save"),
                            RTV_DUMP_FRAMES=str(folder), RTV_DUMP_EVERY="100", RTV_PRESS=",".join(press),
                            RTV_MOUSE=f"{2520 + later}:-12:0:25,{2920 + later}:14:0:40,{3260 + later}:-10:0:40")
    game = [str(folder / "rtv"), "data/image_08810000.bin", str(folder / "disc")]
    with open(folder / "console.log", "w") as log:
        try:
            status = subprocess.run(game, cwd=ROOT, env=env, stdout=log, stderr=log, timeout=args.time + later / 40).returncode
        except subprocess.TimeoutExpired:
            status = None
    text = (folder / "console.log").read_text(errors="replace")
    # Movies run at 30 fps, so only judge gameplay speed.
    fps = [(int(n), float(x)) for x, n in re.findall(r"FPS: ([\d.]+) \(present (\d+)", text)]
    slow = sorted(x for n, x in fps if n > 2300 + later)[:4]
    frames = sorted(folder.glob("frame_*.ppm"))
    if frames and shutil.which("montage"):
        subprocess.run(["montage", *map(str, frames[12:]), "-tile", "7x", "-geometry", "240x136+2+2",
                        str(folder / "sheet.png")], check=False)
    notes = list(dict.fromkeys(line[:170] for line in text.splitlines() if SUSPICIOUS.search(line)))
    result = "ran" if status is None else f"EXITED EARLY ({status})"
    print(f"\n{job}: {result}, {fps[-1][0] if fps else 0} frames, slowest gameplay seconds {slow}", *notes[:14], sep="\n  ", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("missions", nargs="*", default=MISSIONS)
    parser.add_argument("-j", "--jobs", type=int, default=4)
    parser.add_argument("-t", "--time", type=float, default=62)
    parser.add_argument("-c", "--checkpoints", action="store_true", help="run every checkpoint of the missions instead")
    parser.add_argument("-o", "--out", type=Path)
    args = parser.parse_args()
    out = args.out or Path(tempfile.mkdtemp(prefix="rtv-sweep-"))
    jobs = args.missions
    if args.checkpoints:
        jobs = [f"{mission}:{number}" for mission in jobs for number in checkpoints(mission)]
    print("Output", out, flush=True)
    # Finish every copy first. A child forked meanwhile would hold a binary open for writing ("text file busy").
    for job in jobs:
        prepare(job, out)
    with ThreadPoolExecutor(args.jobs) as pool:
        for result in [pool.submit(run, job, args, out) for job in jobs]:
            result.result()


if __name__ == "__main__":
    main()
