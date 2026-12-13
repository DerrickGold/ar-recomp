#!/usr/bin/env python3
"""Compare the stock 4 MiB interpreter replays with a local reference matrix."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
import shutil
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory

from build import is_us_rom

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


def run_checkpoint(args, name, symbols, arm9, arm7, rom_files, output, work):
    route, frame = CASES[name]
    nitro = work / "nitrofs"
    nitro.mkdir()
    for file in rom_files.iterdir():
        if file.name not in ("rom.sfc", "save.srm", "replay.rec", "checkpoint.bin"):
            (nitro / file.name).symlink_to(file)
    storage_args = []
    if args.external_rom:
        # Only runners with SD import support can exercise the actual DLDI path.
        sd = work / "sd"
        sd.mkdir()
        shutil.copyfile(args.external_rom, sd / "actraiser.sfc")
        storage_args = ["--sd-folder", sd]
    else:
        (nitro / "rom.sfc").symlink_to(args.fixture_rom or rom_files / "rom.sfc")
    fixture = args.fixtures / route
    for file in ("save.srm", "replay.rec"):
        source = fixture / file
        if source.is_file():
            (nitro / file).symlink_to(source)
    # The DS platform stops the guest at this frame. The runner only needs to
    # advance enough DS frames, then check the guest counter and dump memory.
    (nitro / "checkpoint.bin").write_bytes(struct.pack("<I", frame))
    cart = work / "replay.nds"
    subprocess.run([args.ndstool, "-c", cart, "-9", arm9, "-7", arm7, "-d", nitro],
                   check=True, stdout=subprocess.DEVNULL)
    log = output / "run.log"
    debug = symbols["g_snesds_debug"]
    checks = ["--expect", f"{debug:#x}=0xa4da0001",
              "--expect", f"{debug + 4:#x}={frame}",
              "--expect", f"{debug + 16:#x}=0"]
    if "g_snesds_vblank_overruns" in symbols:
        checks.extend(["--expect", f"{symbols['g_snesds_vblank_overruns']:#x}=0"])
    # Long routes can exceed five minutes at real time. Keep the fixed
    # emulated frame budget and give the host one minute of startup margin.
    ds_frames = frame * 3 + 2000
    with log.open("w") as stdout:
        result = subprocess.run(
            [args.melonds, cart, "--ram", "0", "--no-jit",
             "--headless", "--frames", str(ds_frames), *storage_args, *checks,
             "--dump", f"{symbols['g_ram']:#x}:131072:wram.bin",
             "--dump", f"{symbols['g_snesds_code_cache']:#x}:36:cache.bin",
             "--dump", f"{symbols['g_snesds_apu7_stalls']:#x}:4:stalls.bin",
             "--shot", "full.png"], cwd=output,
            stdout=stdout, stderr=subprocess.STDOUT, timeout=max(300, ds_frames / 60 + 60))
    report = log.read_text(errors="replace")
    if result.returncode:
        if args.external_rom and "unknown option --sd-folder" in report:
            raise RuntimeError("This runner cannot import a DLDI card. For a NitroFS replay, "
                               "use --fixture-rom instead of --external-rom.")
        raise RuntimeError(f"{name}: melonDS failed (exit {result.returncode}), see {log}")
    if "main RAM 4 MB (mask 003FFFFF), JIT off" not in report:
        raise RuntimeError(f"{name}: interpreter 4 MiB mode was not confirmed in {log}")


def verify(args, name, symbols, arm9, arm7, rom_files):
    output = args.output / name
    output.mkdir()
    # Never leave a ROM-bearing test cartridge or SD copy in the results.
    with TemporaryDirectory(dir=output) as scratch:
        run_checkpoint(args, name, symbols, arm9, arm7, rom_files, output, Path(scratch))
    return compare_checkpoint(name, output, args.baselines / name)


def compare_checkpoint(name, output, baseline):
    frame = CASES[name][1]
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
    rom = parser.add_mutually_exclusive_group()
    rom.add_argument("--fixture-rom", type=Path, help="put a retail US ROM in each temporary replay cartridge")
    rom.add_argument("--external-rom", type=Path, help="test DLDI with a runner supporting --sd-folder")
    parser.add_argument("--melonds", required=True, type=Path, help="headless melonDS runner with --expect and --dump")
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
    if args.fixture_rom:
        args.fixture_rom = args.fixture_rom.resolve()
    source = args.external_rom or args.fixture_rom or work / "game/nitrofs/rom.sfc"
    if not source.is_file() and not (args.external_rom or args.fixture_rom):
        parser.error("pass --fixture-rom for a temporary NitroFS replay or --external-rom for DLDI")
    if not is_us_rom(source):
        parser.error("the replay requires the headerless retail US ROM identified in README.md")
    cases = list(dict.fromkeys(args.cases or CASES))
    for name in cases:
        route, _ = CASES[name]
        if route != "menu-end" and not (args.fixtures / route / "replay.rec").is_file():
            parser.error(f"{route}: replay.rec is missing from {args.fixtures / route}")
        for file in ("wram.bin", "top.png"):
            reference = args.baselines / name / file
            if not reference.is_file():
                parser.error(f"missing reference file {reference}")
    if args.output.exists():
        parser.error("--output must name a new directory")
    args.output.mkdir(parents=True)
    raw_symbols = subprocess.check_output([args.nm, arm9], text=True)
    symbols = {}
    for row in raw_symbols.splitlines():
        fields = row.split()
        if len(fields) == 3:
            address, _, name = fields
            symbols[name] = int(address, 16)
    print("Testing DLDI" if args.external_rom else "Testing temporary NitroFS cartridges", flush=True)
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        tasks = [pool.submit(verify, args, name, symbols, arm9, arm7, work / "game/nitrofs")
                 for name in cases]
        print("replay\tframe\tresult\tpage_loads", flush=True)
        try:
            for task in tasks:
                print(task.result(), flush=True)
        except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
            for task in tasks:
                task.cancel()
            parser.exit(1, f"Replay failed. {error}\n")


if __name__ == "__main__":
    main()
