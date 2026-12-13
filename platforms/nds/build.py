#!/usr/bin/env python3
"""Build the experimental ActRaiser stock US cartridge with snesrecomp-nds."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from threading import Lock

PLATFORM = Path(__file__).resolve().parent
ROOT = PLATFORM.parents[1]
US_ROM_SHA256 = "b8055844825653210d252d29a2229f9a3e7e512004e83940620173c57d8723f0"
SLOT_BYTES = 26624
SLOT_COUNT = 6
CODE_ORIGIN = 0x023B8000


def is_us_rom(path):
    return (path.is_file() and path.stat().st_size == 0x100000 and
            hashlib.sha256(path.read_bytes()).hexdigest() == US_ROM_SHA256)


def find_snesds(explicit_path):
    package = (explicit_path or PLATFORM / "snesds").resolve()
    if not (ROOT / "snesrecomp-go/cmd/v2regen").is_dir():
        raise ValueError("missing snesrecomp-go. Run git submodule update --init --recursive")
    if not all((package / path).is_file() for path in (
            "go.mod", "cmd/snesds/main.go", "include/snesds_shared.h", "tools/env.sh")):
        if explicit_path:
            raise ValueError(f"{package} is not a compatible snesrecomp-nds checkout")
        raise ValueError("missing snesrecomp-nds. Run git submodule update --init --recursive")
    return package


def build(args, work, snesds, log):
    log_lock = Lock()

    def step(message):
        print(message, flush=True)
        log.write(f"\n{message}\n".encode())
        log.flush()

    def run(*command, cwd=work, capture_stdout=False, diagnostics=()):
        # Buffer each command separately so parallel linkers keep their own
        # diagnostics, including the excerpt for a failed command.
        with tempfile.TemporaryFile(dir=work) as output:
            result = subprocess.run(
                command, cwd=cwd, env=env,
                stdout=subprocess.PIPE if capture_stdout else output,
                stderr=output if capture_stdout else subprocess.STDOUT,
            )
            for filename in diagnostics:
                path = cwd / filename
                if path.is_file():
                    with path.open("rb") as diagnostic:
                        output.write(f"\n--- {filename} ---\n".encode())
                        shutil.copyfileobj(diagnostic, output)

            output.seek(0)
            with log_lock:
                log.write(f"\n$ {shlex.join(map(str, command))}\n".encode())
                shutil.copyfileobj(output, log)
                log.flush()
            if result.returncode:
                output.seek(0, os.SEEK_END)
                output.seek(max(0, output.tell() - 4096))
                raise subprocess.CalledProcessError(result.returncode, command, output.read())
            return result.stdout

    for name, source in {
        "snesds": snesds,
        "runtime": ROOT / "snesrecomp-go/runtime",
        "src": ROOT / "src",
        "recomp": ROOT / "recomp",
        "third_party": ROOT / "third_party",
        "port": PLATFORM / "actraiser",
    }.items():
        (work / name).symlink_to(source, target_is_directory=True)
    env = dict(os.environ, GOWORK="off", SNESDS_ROOT="snesds", SNESDS_RUNTIME="runtime",
               SNESDS_ROM_PAGING="1", SNESDS_ROM_SHADOW="0",
               SNESDS_STOCK_RAM="1")
    shell_env = run("sh", "-ec", ". snesds/tools/env.sh; env -0", capture_stdout=True)
    env = dict(row.decode().split("=", 1) for row in shell_env.split(b"\0") if row)
    env["SNESDS_RUNTIME_DEFS"] += " -DSNESRECOMP_BLOCK_TRACE_MODE=SNESRECOMP_BLOCK_TRACE_LATEST"
    checkpoint_flags = " -DSNESDS_REPLAY_CHECKPOINT=1" if args.checkpoints else ""
    trace_flags = " -DSNESDS_HW_TRACE=1" if args.hardware_trace else ""
    port_flags = " -DARDS_FAT_SAVES=1" if args.fat_saves else ""
    scanout_flags = "" if env.get("SNESDS_NO_ITCM") else " -DSNESDS_SCANOUT_ITCM=1"
    if args.fixed_viewport:
        port_flags += " -DARDS_FIXED_VIEWPORT=1"
    env.update(
        SNESDS_PORT_DIR="port",
        SNESDS_PORT_INC="-Iport -Isrc -Igen -Ithird_party/stb",
        SNESDS_PORT_DEFS="-DAR_STOCK_US=1" + port_flags,
        SNESDS_CORE_LIB="build/resident/libarcore.a",
        SNESDS_ITCM_LIST="snesds/itcm_runtime.txt,snesds/itcm_compact.txt",
        SNESDS_BANNER_TITLE="ActRaiser DS;Experimental stock US port",
        SNESDS_CFLAGS=("-DSNESDS_STOCK_NATIVE_CODE_CACHE=1 "
                       f"-DSNESDS_STOCK_NATIVE_CODE_SLOTS={SLOT_COUNT} "
                       "-DSNESDS_MODE7_RASTER_COPIES=4"
                       + checkpoint_flags + scanout_flags + trace_flags),
        SNESDS_ARM7_CFLAGS=env.get("SNESDS_ARM7_CFLAGS", "") + " -DSNESDS_DSP_VOLUME_Q8=384",
        SNESDS_LDFLAGS=f"-Wl,@page-imports.rsp -Wl,--defsym=g_snesds_code_slots={CODE_ORIGIN:#x}",
    )

    step("Building the pinned Go tools")
    env["SNESDS_TOOL"] = str(work / "nds-tool")
    run("go", "build", "-o", env["SNESDS_TOOL"], "./cmd/snesds", cwd=snesds)
    run("go", "build", "-o", work / "v2regen", "./cmd/v2regen", cwd=ROOT / "snesrecomp-go")
    step("Generating compact SNES banks")
    run("./v2regen", "regen", "--rom", args.rom, "--cfg-dir", "recomp",
        "--out-dir", "full", "--funcs-out", "full/funcs.h",
        "--compact-code", "--rdnmi-read-sites", "--allow-stubs", "--jobs", str(args.jobs))
    step("Partitioning native code overlays")
    shutil.copytree(work / "full", work / "gen")
    page_tool = [env["SNESDS_TOOL"], "code-pages"]
    run(*page_tool, "split", "--full", "full", "--resident", "full",
        "--output", "gen", "--partition", PLATFORM / "stock/pages.json", "--manifest", "pages.json")

    runtime = (snesds / "runtime-sources.txt").read_text().splitlines()
    game = (ROOT / "cmake/StockUsCoreSources.txt").read_text().splitlines()
    generated = [str(path.relative_to(work)) for path in sorted((work / "gen").glob("*.c"))
                 if not path.name.startswith("snesds_code_page_")]
    (work / "sources.txt").write_text("\n".join(
        [f"runtime/{path}" for path in runtime] + game + generated) + "\n")
    pages = json.loads((work / "pages.json").read_text())
    objects = [f"build/cold/gen/{name}" for page in pages for name in page["objects"]]
    make = ["make", "-f", PLATFORM / "core.mk", f"-j{args.jobs}"]
    step("Compiling and linking the ARM9 program")
    run(*make, "OUT=build/cold", *objects)
    symbols = run("arm-none-eabi-nm", "-u", *objects, capture_stdout=True).decode()
    imports = {name for name in re.findall(r"^\s+U (\w+)$", symbols, re.M)
               if not name.startswith("SnesDs_CodeBody_")}
    (work / "page-imports.rsp").write_text("".join(
        f"--undefined={name}\n" for name in sorted(imports)))
    run(*make, f"OPT=-Os -flto={args.jobs}", "build/resident/libarcore.a")
    run("sh", "snesds/tools/build_arm9.sh", diagnostics=("build/game/link.log",))

    step(f"Linking {len(pages)} code overlays for {SLOT_COUNT} cache slots")
    link = [*page_tool, "link", "--manifest", "pages.json",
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

    step("Building the ARM7 audio program")
    run("sh", "snesds/tools/build_arm7.sh")
    step("Packaging and checking the cartridge")
    env["SNESDS_CODE_PAGES_DIR"] = str(work / "code-images")
    run("sh", "snesds/tools/make_nds.sh", args.rom if args.embed_rom else "",
        diagnostics=("build/game/ndstool.log",))
    if args.hardware_trace:
        symbols = run("arm-none-eabi-nm", "-S", "build/game/game.elf", capture_stdout=True).decode()
        (work / "trace-symbols.txt").write_text("".join(
            line + "\n" for line in symbols.splitlines()
            if "g_snesds_trace_" in line or line.endswith(" g_snesds_debug")))
    run(env["SNESDS_TOOL"], "check-separation", "snesds", "build/game/snesds",
        "build/game/port:build/resident", "build/resident/runtime", "[Aa]ct[Rr]aiser")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rom", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--snesds", type=Path, default=os.environ.get("SNESDS_ROOT"))
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--embed-rom", action="store_true", help="bundle the ROM for local fixtures")
    parser.add_argument("--hardware-trace", action="store_true", help="record hardware timing and export it to DLDI")
    parser.add_argument("--checkpoints", action="store_true", help="enable interpreter replay checkpoints")
    parser.add_argument("--fixed-viewport", action="store_true", help="use the original centered crop")
    parser.add_argument("--fat-saves", action=argparse.BooleanOptionalAction, default=True,
                        help="persist SRAM over DLDI (enabled by default)")
    args = parser.parse_args()
    args.rom = args.rom.resolve()
    if not args.rom.is_file() or args.jobs < 1:
        parser.error("provide an existing stock US ROM and a positive job count")
    if not is_us_rom(args.rom):
        parser.error("the NDS target requires the headerless retail US ROM identified in README.md")
    try:
        snesds = find_snesds(args.snesds)
    except ValueError as error:
        parser.error(str(error))
    args.output.mkdir(parents=True, exist_ok=True)
    args.output = args.output.resolve()
    log_path = args.output / "build.log"
    cartridge = args.output / ("ActRaiserDS-HardwareTrace.nds" if args.hardware_trace else "ActRaiserDS.nds")
    with tempfile.TemporaryDirectory(prefix="nds-", dir=args.output) as temp:
        work = Path(temp)
        temporary_log = work / "build.log"
        try:
            with temporary_log.open("wb") as log:
                build(args, work, snesds, log)
            (work / "build/game/snesds.nds").replace(cartridge)
            if args.hardware_trace:
                (work / "trace-symbols.txt").replace(args.output / "trace-symbols.txt")
            if args.checkpoints:
                # Keep the ELF and NitroFS files for the replay runner. The packager
                # already put the page images into build/game/nitrofs/pages.bin.
                artifacts = args.output / "replay-assets"
                if artifacts.exists():
                    shutil.rmtree(artifacts)
                (artifacts / "build").mkdir(parents=True, exist_ok=True)
                for name in ("game", "arm7-stock"):
                    (work / "build" / name).rename(artifacts / "build" / name)
        except (subprocess.CalledProcessError, OSError) as error:
            if isinstance(error, subprocess.CalledProcessError):
                command = shlex.join(map(str, error.cmd))
                if len(command) > 100:
                    command = command[:97] + "..."
                print(f"NDS build failed running {command} (exit {error.returncode})", file=sys.stderr)
                if error.output:
                    tail = error.output.decode(errors="replace").splitlines()[-20:]
                    print("\n".join(tail), file=sys.stderr)
            else:
                message = f"NDS build failed ({error})"
                print(message, file=sys.stderr)
                if temporary_log.is_file():
                    with temporary_log.open("ab") as log:
                        log.write(f"\n{message}\n".encode())
            if temporary_log.is_file():
                print(f"Full build log at {log_path}", file=sys.stderr)
            return 1
        finally:
            if temporary_log.is_file():
                temporary_log.replace(log_path)

    print(f"Built {cartridge}")
    print(f"Full build log at {log_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
