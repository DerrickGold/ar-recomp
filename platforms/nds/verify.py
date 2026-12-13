#!/usr/bin/env python3
"""Compare the stock 4 MiB interpreter replays with a local reference matrix."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
import shutil
from pathlib import Path
import struct
import subprocess

CASES = {
    "action-2000": ("action", 2000),
    "action": ("action", 2500),
    "menu-end": ("menu-end", 12665),
    "sim-end": ("sim-end", 4857),
    "aitos": ("aitos", 5000),
    "fillmore-new": ("fillmore-new", 6500),
    "sim-actions-end": ("sim-actions-end", 9181),
    "aitos4": ("aitos4", 5000),
    "northwall": ("northwall", 5000),
    "death-heim-end": ("death-heim-end", 11655),
}


def verify(args, name, symbols, arm9, arm7, rom_files):
    route, frame = CASES[name]
    output = args.output / name
    output.mkdir()
    nitro = output / "nitrofs"
    nitro.mkdir()
    for file in rom_files.iterdir():
        if args.external_rom and file.name == "rom.sfc":
            continue
        (nitro / file.name).symlink_to(file)
    storage_args = []
    if args.external_rom:
        sd = output / "sd"
        sd.mkdir()
        shutil.copyfile(args.external_rom, sd / "actraiser.sfc")
        storage_args = ["--sd-folder", sd]
    fixture = args.fixtures / route
    for file in ("save.srm", "replay.rec"):
        source = fixture / file
        if source.is_file():
            (nitro / file).symlink_to(source)
    if route != "menu-end" and not (nitro / "replay.rec").exists():
        raise ValueError(f"{route}: replay.rec is missing")
    (nitro / "checkpoint.bin").write_bytes(struct.pack("<I", frame))
    cart = output / "replay.nds"
    subprocess.run([args.ndstool, "-c", cart, "-9", arm9, "-7", arm7, "-d", nitro],
                   check=True, stdout=subprocess.DEVNULL)
    log = output / "run.log"
    with log.open("w") as stdout:
        subprocess.run([args.melonds, cart, "--ram", "0", "--no-jit",
                        "--headless", "--frames", str(frame * 3 + 2000),
                        "--checkpoint", "--audio-stats", *storage_args,
                        "--expect", f"{symbols['g_snesds_debug'] + 4:#x}={frame}",
                        "--dump", f"{symbols['g_ram']:#x}:131072:wram.bin",
                        "--dump", f"{symbols['g_snesds_code_cache']:#x}:36:cache.bin",
                        "--dump", f"{symbols['g_snesds_apu7_stalls']:#x}:4:stalls.bin",
                        "--shot", "full.png"], cwd=output, check=True,
                       stdout=stdout, stderr=subprocess.STDOUT, timeout=300)
    if "main RAM 4 MB (mask 003FFFFF), JIT off" not in log.read_text():
        raise RuntimeError(f"{name}: interpreter 4 MiB mode was not confirmed in {log}")
    baseline = args.baselines / name
    if (output / "wram.bin").read_bytes() != (baseline / "wram.bin").read_bytes():
        raise RuntimeError(f"{name}: WRAM differs")
    subprocess.run(["magick", output / "full.png", "-crop", "256x192+0+0",
                    "+repage", output / "top.png"], check=True)
    pixels = subprocess.run(["magick", "compare", "-metric", "AE",
                             output / "top.png", baseline / "top.png", "null:"],
                            text=True, capture_output=True)
    if pixels.returncode:
        raise RuntimeError(f"{name}: top screen comparison failed: {pixels.stderr}")
    cache = struct.unpack("<9I", (output / "cache.bin").read_bytes())
    stalls, = struct.unpack("<I", (output / "stalls.bin").read_bytes())
    if cache[7] or cache[8] or stalls:
        raise RuntimeError(f"{name}: pinned slots, cache errors, or SPC stalls")
    return f"{name}\t{frame}\tPASS\t{cache[4]}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path, help="NDS output directory with replay-assets")
    parser.add_argument("--fixtures", required=True, type=Path, help="local saves and recordings by route")
    parser.add_argument("--baselines", required=True, type=Path, help="reference wram.bin and top.png by checkpoint")
    parser.add_argument("--output", required=True, type=Path, help="new directory for replay results")
    parser.add_argument("--external-rom", type=Path, help="retail US ROM for the runner's DLDI SD folder")
    parser.add_argument("--melonds", required=True, type=Path, help="checkpoint-capable melonDS runner")
    wonderful = Path(os.environ.get("WONDERFUL_TOOLCHAIN", "/opt/wonderful"))
    blocks = Path(os.environ.get("BLOCKSDS", wonderful / "thirdparty/blocksds/core"))
    parser.add_argument("--ndstool", type=Path, default=blocks / "tools/ndstool/ndstool")
    parser.add_argument("--nm", type=Path, default=wonderful / "toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-nm")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--case", action="append", choices=CASES, dest="cases")
    args = parser.parse_args()
    for name in ("build", "fixtures", "baselines", "output", "melonds"):
        setattr(args, name, getattr(args, name).resolve())
    work = args.build / "replay-assets/build"
    arm9, arm7 = work / "game/game.elf", work / "arm7-stock/arm7.elf"
    if not arm9.is_file() or not arm7.is_file():
        parser.error("build with AR_NDS_REPLAY_CHECKPOINTS=ON first")
    if args.jobs < 1:
        parser.error("jobs must be positive")
    if args.external_rom:
        args.external_rom = args.external_rom.resolve()
        if not args.external_rom.is_file():
            parser.error("--external-rom must name the local retail US ROM")
    elif not (work / "game/nitrofs/rom.sfc").is_file():
        parser.error("pass --external-rom for this ROM-free build")
    args.output.mkdir(parents=True)
    raw_symbols = subprocess.check_output([args.nm, arm9], text=True)
    symbols = {}
    for row in raw_symbols.splitlines():
        fields = row.split()
        if len(fields) == 3:
            address, _, name = fields
            symbols[name] = int(address, 16)
    cases = args.cases or CASES
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        tasks = [pool.submit(verify, args, name, symbols, arm9, arm7, work / "game/nitrofs")
                 for name in cases]
        print("replay\tframe\tresult\tpage_loads", flush=True)
        for task in tasks:
            print(task.result(), flush=True)


if __name__ == "__main__":
    main()
