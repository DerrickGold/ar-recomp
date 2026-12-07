#!/usr/bin/env python3
"""Build the experimental ActRaiser stock US cartridge with shared snesds."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

PLATFORM = Path(__file__).resolve().parent
ROOT = PLATFORM.parents[1]
US_ROM_SHA256 = "b8055844825653210d252d29a2229f9a3e7e512004e83940620173c57d8723f0"
SLOT_BYTES = 26624
SLOT_COUNT = 6
CODE_ORIGIN = 0x023B8000


def find_snesds(explicit_path):
    candidates = [explicit_path] if explicit_path else [
        PLATFORM / "snesds",
        ROOT.parent / "ActRaiserDS" / "snesds",
    ]
    for candidate in candidates:
        if (candidate / "tools" / "code_pages.py").is_file():
            return candidate.resolve()
    raise ValueError("set --snesds or SNESDS_ROOT to the shared snesds package with tools/code_pages.py")


def build(args, work, snesds):
    for name, source in {
        "snesds": snesds,
        "runtime": ROOT / "snesrecomp-go/runtime",
        "src": ROOT / "src",
        "recomp": ROOT / "recomp",
        "third_party": ROOT / "third_party",
        "port": PLATFORM / "actraiser",
    }.items():
        (work / name).symlink_to(source, target_is_directory=True)
    env = dict(os.environ, SNESDS_ROOT="snesds", SNESDS_RUNTIME="runtime",
               ARDS_ROM_PAGING="1", ARDS_ROM_SHADOW="0", ARDS_STOCK_US="1",
               ARDS_STOCK_RAM="1", ARDS_NO_ITCM="1")
    shell_env = subprocess.check_output(["sh", "-ec", ". snesds/tools/env.sh; env -0"],
                                        env=env, cwd=work)
    env = dict(row.decode().split("=", 1) for row in shell_env.split(b"\0") if row)
    checkpoint_flags = " -DARDS_REPLAY_CHECKPOINT=1" if args.checkpoints else ""
    fat_flags = " -DARDS_FAT_SAVES=1" if args.fat_saves else ""
    env.update(
        SNESDS_PORT_DIR="port",
        SNESDS_PORT_INC="-Iport -Isrc -Igen -Ithird_party/stb",
        SNESDS_PORT_DEFS="-DAR_STOCK_US=1",
        SNESDS_CORE_LIB="build/resident/libarcore.a",
        SNESDS_BANNER_TITLE="ActRaiser DS;Experimental stock US port",
        ARDS_CFLAGS=(f"-DARDS_STOCK_NATIVE_CODE_CACHE=1 "
                     f"-DARDS_STOCK_NATIVE_CODE_SLOTS={SLOT_COUNT}"
                     + checkpoint_flags + fat_flags),
        ARDS_LDFLAGS=f"-Wl,@page-imports.rsp -Wl,--defsym=g_ards_code_slots={CODE_ORIGIN:#x}",
    )

    def run(*command, cwd=work):
        subprocess.run(command, cwd=cwd, env=env, check=True)

    run("go", "build", "-o", work / "v2regen", "./cmd/v2regen", cwd=ROOT / "snesrecomp-go")
    run("./v2regen", "regen", "--rom", args.rom, "--cfg-dir", "recomp",
        "--out-dir", "full", "--funcs-out", "full/funcs.h",
        "--compact-code", "--rdnmi-read-sites", "--allow-stubs", "--jobs", str(args.jobs))
    shutil.copytree(work / "full", work / "gen")
    page_tool = "snesds/tools/code_pages.py"
    run("python3", page_tool, "split", "--full", "full", "--resident", "full",
        "--output", "gen", "--partition", PLATFORM / "stock/pages.json", "--manifest", "pages.json")

    runtime = (PLATFORM / "runtime-sources.txt").read_text().splitlines()
    game = (ROOT / "cmake/StockUsCoreSources.txt").read_text().splitlines()
    generated = [str(path.relative_to(work)) for path in sorted((work / "gen").glob("*.c"))
                 if not path.name.startswith("ards_code_page_")]
    (work / "sources.txt").write_text("\n".join(
        [f"runtime/{path}" for path in runtime] + game + generated) + "\n")
    pages = json.loads((work / "pages.json").read_text())
    objects = [f"build/cold/gen/{name}" for page in pages for name in page["objects"]]
    make = ["make", "-f", PLATFORM / "core.mk", f"-j{args.jobs}"]
    run(*make, "OUT=build/cold", *objects)
    symbols = subprocess.check_output(["arm-none-eabi-nm", "-u", *objects],
                                      env=env, cwd=work, text=True)
    imports = {name for name in re.findall(r"^\s+U (\w+)$", symbols, re.M)
               if not name.startswith("ArdsCodeBody_")}
    (work / "page-imports.rsp").write_text("".join(
        f"--undefined={name}\n" for name in sorted(imports)))
    run(*make, f"OPT=-Os -flto={args.jobs}", "build/resident/libarcore.a")
    try:
        run("sh", "snesds/tools/build_arm9.sh")
    except subprocess.CalledProcessError:
        log = work / "build/game/link.log"
        if log.is_file():
            print(log.read_text(), flush=True)
        raise

    link = ["python3", page_tool, "link", "--manifest", "pages.json",
            "--objects", "build/cold/gen", "--resident-elf", "build/game/game.elf",
            "--output", "code-images", "--capacity", str(SLOT_BYTES),
            "--discard-intermediates"]
    for slot in range(SLOT_COUNT):
        link.extend(("--origin", hex(CODE_ORIGIN + slot * SLOT_BYTES)))
    workers = min(args.jobs, SLOT_COUNT)
    with ThreadPoolExecutor(max_workers=workers) as pool:
        tasks = [pool.submit(run, *link, "--shard-count", str(workers), "--shard-index", str(index))
                 for index in range(workers)]
        for task in tasks:
            task.result()

    run("sh", "snesds/tools/build_arm7.sh")
    env["ARDS_CODE_PAGES_DIR"] = str(work / "code-images")
    run("sh", "snesds/tools/make_nds.sh", args.rom)
    run("python3", "snesds/tools/check_separation.py", "snesds", "build/game/snesds",
        "build/game/port:build/resident", "build/resident/runtime", "[Aa]ct[Rr]aiser")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rom", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--snesds", type=Path, default=os.environ.get("SNESDS_ROOT"))
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--checkpoints", action="store_true", help="enable interpreter replay checkpoints")
    parser.add_argument("--fat-saves", action="store_true", help="enable optional DLDI SRAM persistence")
    args = parser.parse_args()
    args.rom = args.rom.resolve()
    if not args.rom.is_file() or args.jobs < 1:
        parser.error("provide an existing stock US ROM and a positive job count")
    if (args.rom.stat().st_size != 0x100000 or
            hashlib.sha256(args.rom.read_bytes()).hexdigest() != US_ROM_SHA256):
        parser.error("the NDS target requires the headerless retail US ROM identified in README.md")
    try:
        snesds = find_snesds(args.snesds)
    except ValueError as error:
        parser.error(str(error))
    args.output.mkdir(parents=True, exist_ok=True)
    args.output = args.output.resolve()
    with tempfile.TemporaryDirectory(prefix="nds-", dir=args.output) as temp:
        work = Path(temp)
        build(args, work, snesds)
        (work / "build/game/ards.nds").replace(args.output / "ActRaiserDS.nds")
        if args.checkpoints:
            # Keep the ELF and NitroFS files for the replay runner. Page images
            # are already copied into build/game/nitrofs by the packager.
            artifacts = args.output / "replay-assets"
            if artifacts.exists():
                shutil.rmtree(artifacts)
            for name in ("game", "arm7-stock"):
                (artifacts / "build").mkdir(parents=True, exist_ok=True)
                (work / "build" / name).rename(artifacts / "build" / name)
    print(args.output / "ActRaiserDS.nds")


if __name__ == "__main__":
    main()
