#!/usr/bin/env python3
"""Generate the game-derived files from your own copy of Call of Duty: Roads to Victory (USA, ULUS10218).

usage: python3 tools/lift/lift.py --ghidra GHIDRA_DIR [EXTRACTED_DIR]

EXTRACTED_DIR holds PSP_GAME/ from your disc and defaults to ../extracted. GHIDRA_DIR is a Ghidra installation
with the ghidra-allegrex extension; the GHIDRA_INSTALL_DIR variable works too. This writes data/image_08810000.bin
and gen/. Both contain the game's code: they are git-ignored and must never be published.
"""
import argparse
from bisect import bisect_left
import hashlib
from itertools import islice
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WORK = ROOT / "build-lift"
BOOT_SHA256 = "4e27c698ad2b2354cd2800b88408833c619d163c554035e619ebd8e78a41c95a"
IMAGE_SHA256 = "88be490c273786cc3163982aa0846d48a5ccd24aae05402fb9286b57f3ae1712"
BASE = 0x08810000               # 64 KiB aligned
STUBS = 0x2b7904                # import stubs, between the two code ranges
CODE = ((0, STUBS), (0x2b80bc, 0x2ca31c))
DATA = 0x2ca558                 # everything from here on is data
LIB_STUB, LIB_STUB_SIZE = 0x2ca338, 0x21c
LIFTED_FILES = 16
R_32, R_26, R_HI16, R_LO16 = 2, 4, 5, 6
SHT_PSP_REL = 0x700000a0
# The only imported name that is not the usual hash of itself.
UNHASHED = {0x8f2df740: "sceKernelStopUnloadSelfModuleWithStatus"}


def sext(value):
    return value - 0x10000 if value & 0x8000 else value


def load_image(elf):
    """Load and relocate the PRX at BASE. Returns the memory image and its relocations as (offset, type)."""
    phoff, shoff = struct.unpack_from("<II", elf, 0x1c)
    phnum, = struct.unpack_from("<H", elf, 0x2c)
    shnum, = struct.unpack_from("<H", elf, 0x30)
    segments = [struct.unpack_from("<8I", elf, phoff + 32 * i) for i in range(phnum)]
    image = bytearray(max(vaddr + memsz for _, _, vaddr, _, _, memsz, _, _ in segments))
    for _, offset, vaddr, _, filesz, _, _, _ in segments:
        image[vaddr:vaddr + filesz] = elf[offset:offset + filesz]

    def word(at):
        return struct.unpack_from("<I", image, at)[0]

    relocations = []
    for i in range(shnum):
        _, kind, _, _, offset, size, _, _, _, _ = struct.unpack_from("<10I", elf, shoff + 40 * i)
        if kind != SHT_PSP_REL:
            continue
        entries = []
        for at, info in struct.iter_unpack("<II", elf[offset:offset + size]):
            at += segments[info >> 8 & 0xff][2]
            entries.append((at, info & 0xff, BASE + segments[info >> 16 & 0xff][2]))
        for n, (at, kind, delta) in enumerate(entries):
            old = word(at)
            if kind == R_32:
                new = old + delta
            elif kind == R_26:
                new = old & 0xfc000000 | ((old & 0x3ffffff) + (delta >> 2)) & 0x3ffffff
            elif kind == R_HI16:
                # The full address needs the low half, which a later entry still holds unrelocated.
                low = next(word(a) for a, k, _ in islice(entries, n + 1, None) if k == R_LO16)
                target = ((old & 0xffff) << 16) + sext(low & 0xffff) + delta
                new = old & 0xffff0000 | (target + 0x8000) >> 16 & 0xffff
            elif kind == R_LO16:
                new = old & 0xffff0000 | (old + delta) & 0xffff
            else:
                raise SystemExit(f"Unknown relocation type {kind} at {at:#x}")
            struct.pack_into("<I", image, at, new & 0xffffffff)
            relocations.append((at, kind))
    return bytes(image), sorted(relocations)


def code_pointers(image, relocations):
    """Find the code addresses stored in data, and those built by lui/addiu or lui/ori pairs."""
    def word(at):
        return struct.unpack_from("<I", image, at)[0]

    def is_code(address):
        return address % 4 == 0 and any(low <= address - BASE < high for low, high in CODE)

    stored = {word(at) for at, kind in relocations if kind == R_32 and at >= DATA}
    built = set()
    highs = [at for at, kind in relocations if kind == R_HI16]
    for at in (at for at, kind in relocations if kind == R_LO16):
        op, base = word(at) >> 26, word(at) >> 21 & 31
        if op not in (0x09, 0x0d):
            continue
        # The matching lui is the closest one before it that sets the base register.
        for high in reversed(highs[max(0, bisect_left(highs, at) - 24):bisect_left(highs, at)]):
            if at - high > 160:
                break
            if word(high) >> 26 == 0x0f and word(high) >> 16 & 31 == base:
                low = word(at) & 0xffff
                built.add(((word(high) & 0xffff) << 16) + (sext(low) if op == 0x09 else low) & 0xffffffff)
                break
    return {a for a in stored if is_code(a)}, {a for a in built if is_code(a)}


def jump_tables(image, relocations):
    """Read the switch tables. Returns the targets of each table jump: lui, addu, lw, jr on the same register.

    A table is a run of relocated words that ends where the next table or other data starts."""
    def word(at):
        return struct.unpack_from("<I", image, at)[0]

    kinds = dict(relocations)
    tables = {}
    for jump in (at for low, high in CODE for at in range(low, high, 4)):
        register = word(jump) >> 21 & 31
        if word(jump) & 0xfc1fffff != 0x08 or register == 31:
            continue
        before = range(jump - 4, jump - 44, -4)
        load = next((a for a in before if kinds.get(a) == R_LO16 and word(a) >> 26 == 0x23
                     and word(a) >> 16 & 31 == register), None)
        high = next((a for a in before if load and a < load and kinds.get(a) == R_HI16), None)
        if high is None:
            raise SystemExit(f"No jump table for {jump + BASE:#x}")
        tables[jump + BASE] = ((word(high) & 0xffff) << 16) + sext(word(load) & 0xffff) - BASE
    starts = set(tables.values())
    switches = {}
    for jump, table in tables.items():
        end = table + 4
        while kinds.get(end) == R_32 and end not in starts:
            end += 4
        switches[jump] = [word(a) for a in range(table, end, 4)]
    return switches


def write_stubs(image, path):
    """Name the imported system functions. An import's id is the start of the SHA-1 of its name."""
    names = dict(UNHASHED)
    for source in (ROOT / "runtime").glob("hle_*.c"):
        for name in set(re.findall(r"\w+", source.read_text(encoding="utf-8"))):
            names.setdefault(int.from_bytes(hashlib.sha1(name.encode()).digest()[:4], "little"), name)
    stubs = []
    for at in range(LIB_STUB, LIB_STUB + LIB_STUB_SIZE, 20):
        name, _, _, _, count, ids, first = struct.unpack_from("<IIBBHII", image, at)
        library = image[name - BASE:image.index(0, name - BASE)].decode()
        for i in range(count):
            nid, = struct.unpack_from("<I", image, ids - BASE + 4 * i)
            if nid not in names:
                raise SystemExit(f"No name for import {library} {nid:#010x}")
            stubs.append((first + 8 * i, library, nid, names[nid]))
    stubs.sort()
    if [stub[0] for stub in stubs] != [BASE + STUBS + 8 * i for i in range(len(stubs))]:
        raise SystemExit("The import stubs are not contiguous")
    with path.open("w") as out:
        out.write('#include "rtv_rt.h"\n#include "rtv_hle.h"\nconst StubInfo g_stubs[] = {\n')
        for stub in stubs:
            out.write('  {0x%08xu, "%s", 0x%08xu, "%s"},\n' % stub)
        out.write("};\nconst unsigned g_stubs_n = %d;\n" % len(stubs))


def write_addresses(path, addresses):
    path.write_text("".join(f"{a:08x}\n" for a in sorted(addresses)))
    return path


def ghidra(headless, log, expected, *args):
    """Run headless Ghidra. It exits with 0 even when a script fails, so check for the file it should write."""
    with log.open("w") as out:
        code = subprocess.run([headless, WORK / "project", "rtv", *args, "-scriptPath", HERE],
                              stdout=out, stderr=subprocess.STDOUT).returncode
    if code or not expected.is_file() or "SCRIPT ERROR" in log.read_text(errors="replace"):
        raise SystemExit(f"Ghidra failed. See {log}. Check the ghidra-allegrex extension and the JDK version.")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("extracted", nargs="?", type=Path, default=ROOT.parent / "extracted")
    parser.add_argument("--ghidra", type=Path, default=os.environ.get("GHIDRA_INSTALL_DIR"))
    args = parser.parse_args()
    if not args.ghidra:
        parser.error("pass --ghidra or set GHIDRA_INSTALL_DIR")
    headless = args.ghidra / "support" / ("analyzeHeadless.bat" if os.name == "nt" else "analyzeHeadless")
    if not headless.is_file():
        parser.error(f"{headless} not found")
    boot = args.extracted / "PSP_GAME/SYSDIR/BOOT.BIN"
    if not boot.is_file():
        parser.error(f"{boot} not found. Extract your own disc image first")
    elf = boot.read_bytes()
    if hashlib.sha256(elf).hexdigest() != BOOT_SHA256:
        raise SystemExit(f"{boot} is not the supported USA version (ULUS10218)")

    shutil.rmtree(WORK, ignore_errors=True)
    gen = WORK / "gen"
    (WORK / "project").mkdir(parents=True)
    gen.mkdir()
    image, relocations = load_image(elf)
    if hashlib.sha256(image).hexdigest() != IMAGE_SHA256:
        raise SystemExit("The relocated image is wrong")
    image_path = WORK / "image_08810000.bin"
    image_path.write_bytes(image)
    write_stubs(image, gen / "stubs.c")
    stored, built = code_pointers(image, relocations)
    switches = jump_tables(image, relocations)
    cases = {target for targets in switches.values() for target in targets}

    print("Finding functions in BOOT.BIN...", flush=True)
    functions = WORK / "functions.txt"
    ghidra(headless, WORK / "ghidra-functions.log", functions, "-import", boot, "-postScript", "Census.java", WORK)
    entries = {int(line.split()[0], 16) + BASE for line in functions.read_text().splitlines()}

    print("Lifting the game code...", flush=True)
    seeds = write_addresses(WORK / "seeds.txt", entries)
    jumps = WORK / "switches.txt"
    jumps.write_text("".join(" ".join(f"{a:08x}" for a in (jump, *dict.fromkeys(targets))) + "\n"
                             for jump, targets in sorted(switches.items())))
    pointers = write_addresses(WORK / "pointers.txt", stored)
    # Only the main code range: Lift.java itself finds the pointer targets after the stubs.
    orphans = write_addresses(WORK / "orphans.txt", {a for a in stored - cases if a < BASE + STUBS})
    extra = write_addresses(WORK / "extra.txt", built - entries)
    oracle = gen / "vfpu_oracle.txt"
    ghidra(headless, WORK / "ghidra-lift.log", oracle, "-import", image_path, "-loader", "BinaryLoader",
           "-loader-baseAddr", hex(BASE), "-processor", "Allegrex:LE:32:default",
           "-preScript", "Seed.java", seeds, jumps, "-postScript", "Orphans.java", orphans,
           "-postScript", "Lift.java", gen, str(LIFTED_FILES), pointers, extra,
           "-postScript", "VDump.java", gen, oracle)

    (ROOT / "data").mkdir(exist_ok=True)
    os.replace(image_path, ROOT / "data/image_08810000.bin")
    shutil.rmtree(ROOT / "gen", ignore_errors=True)
    os.replace(gen, ROOT / "gen")
    print("Wrote data/image_08810000.bin and gen/. They contain the game's code: keep them private.")


if __name__ == "__main__":
    main()
