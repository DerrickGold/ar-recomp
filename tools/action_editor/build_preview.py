#!/usr/bin/env python3
"""Build the offline shared-C baseline module with a validated Emscripten SDK."""
import argparse
import os
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[2]
EMSCRIPTEN_VERSIONS = ("5.0.7", "6.0.12", "6.0.13", "7.0.1")
EXPORTS = ["ActionPreview_" + name for name in
           ("Version", "Input", "Capacity", "Hash", "Reset", "Load", "Render")]


def compiler_environment(compiler):
    env = dict(os.environ)
    env.setdefault("EM_CACHE", str(ROOT / "build/action-editor/emscripten-cache"))
    version = subprocess.check_output([compiler, "--version"], env=env, text=True)
    banner = version.splitlines()[0] if version else "(no version output)"
    # Homebrew's release compiler reports a -git suffix. Keep the numeric
    # version explicit: newer SDKs need native/WASM parity checks before use.
    match = re.search(r"^emcc .*? (\d+\.\d+\.\d+)(?:-git)?(?:\s|$)", banner)
    if not match or match[1] not in EMSCRIPTEN_VERSIONS:
        supported = " or ".join(EMSCRIPTEN_VERSIONS)
        raise RuntimeError(f"Shared preview requires Emscripten {supported}; found {banner}. "
                           "Set EMCC to a supported emcc executable.")
    return env


def build(output, compiler="emcc"):
    output = output.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    env = compiler_environment(compiler)
    command = [compiler, "-O2", "-std=c11", "-Wall", "-Wextra", "-Werror",
               "-I", str(ROOT / "src"), "-I", str(ROOT / "recomp"),
               "-I", str(ROOT / "snesrecomp-go/runtime/include"),
               str(ROOT / "tools/action_editor/action_preview.c"),
               str(ROOT / "src/action/action_scene_snapshot.c"),
               str(ROOT / "src/action/action_room_scene.c"),
               "--no-entry", "-sSTANDALONE_WASM=1", "-sFILESYSTEM=0",
               "-sSTACK_SIZE=1048576", "-sINITIAL_MEMORY=16777216",
               "-sALLOW_MEMORY_GROWTH=0", "-sMALLOC=none",
               *["-Wl,--export=" + name for name in EXPORTS], "-o", str(output)]
    subprocess.run(command, cwd=ROOT, env=env, check=True)
    print(f"[action-editor] shared C baseline {output} ({output.stat().st_size} bytes)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, nargs="?")
    parser.add_argument("--compiler", default=os.environ.get("EMCC", "emcc"))
    parser.add_argument("--check-compiler", action="store_true",
                        help="Validate the selected compiler before exporting room data")
    args = parser.parse_args()
    if not args.check_compiler and args.output is None:
        parser.error("output is required unless --check-compiler is used")
    try:
        if args.check_compiler:
            compiler_environment(args.compiler)
        else:
            build(args.output, args.compiler)
    except (RuntimeError, OSError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"[action-editor] {error}\n")
