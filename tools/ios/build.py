#!/usr/bin/env python3
"""Build a private, standalone arm64 iPhone game from a source checkout."""

import argparse
import hashlib
import os
from pathlib import Path
import platform
import re
import subprocess
import tempfile
import zipfile


ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / "build/ios"
SDL = "SDL3-3.4.12"
SDL_SHA = "f07b958a9ac5020fb7a44cadb957f658b2149c3c8abb4f63145fac9303249db7"
ROM_SHA = "b8055844825653210d252d29a2229f9a3e7e512004e83940620173c57d8723f0"
TARGET = "ActRaiserRecomp"


def run(*command):
    subprocess.run(command, cwd=ROOT, check=True)


def stage_rom(path):
    data = path.read_bytes()
    if len(data) == 1048576 + 512:
        data = data[512:]
    if hashlib.sha256(data).hexdigest() != ROM_SHA:
        raise SystemExit("Expected an unmodified ActRaiser (USA) revision 0 ROM.")
    rom = WORK / "user-rom.sfc"
    if not rom.exists() or rom.read_bytes() != data:
        rom.write_bytes(data)
    return rom


def sdl_source():
    deps = WORK / "deps"
    deps.mkdir(exist_ok=True)
    source = deps / SDL
    if (source / "CMakeLists.txt").is_file():
        return source
    filename = SDL + ".tar.gz"
    with tempfile.TemporaryDirectory(dir=deps) as directory:
        stage = Path(directory)
        for cache in (ROOT / "build/android/cache", ROOT / "installer/packaging/cache"):
            archive = cache / filename
            if archive.is_file() and hashlib.sha256(archive.read_bytes()).hexdigest() == SDL_SHA:
                break
        else:
            archive = stage / filename
            run("curl", "-fLsS", "--retry", "2", "-o", archive,
                f"https://github.com/libsdl-org/SDL/releases/download/release-3.4.12/{filename}")
            if hashlib.sha256(archive.read_bytes()).hexdigest() != SDL_SHA:
                raise SystemExit("SDL source checksum failed.")
        run("tar", "-xzf", archive, "-C", stage)
        # The Simulator exposes a virtual Metal device without Apple's
        # physical GPU family identifiers. Let SDL try creating its pipelines
        # there. Keep the original hardware check on every physical phone.
        metal = stage / SDL / "src/gpu/metal/SDL_gpu_metal.m"
        code = metal.read_text()
        guard = "#elif defined(SDL_PLATFORM_VISIONOS)\n        hasHardwareSupport = true;"
        if code.count(guard) != 1:
            raise SystemExit("Unexpected SDL Metal device check. Review the Simulator patch.")
        metal.write_text(code.replace(guard, guard.replace(
            "defined(SDL_PLATFORM_VISIONOS)", "defined(SDL_PLATFORM_VISIONOS) || TARGET_OS_SIMULATOR")))
        (stage / SDL).rename(source)
    return source


def banks(rom, regenerate):
    # Keep regenerated sources separate from desktop builds and player saves.
    generated = WORK / "generated"
    if regenerate or not (generated / "funcs.h").exists() or not (generated / "dispatch_v2.c").exists():
        run("go", "-C", "snesrecomp-go", "run", "./cmd/snesbuild", "regen",
            "--root", ROOT, "--rom", rom, "--out-dir", generated,
            "--funcs-out", generated / "funcs.h", "--metadata-out", WORK / "gen_meta.json",
            "--rts-report", WORK / "rts_webs.txt", "--rts-previous", WORK / "rts_webs.prev.txt",
            "--allow-stubs")
    return generated


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", choices=["simulator", "device", "xcode"])
    parser.add_argument("--rom", type=Path, default=ROOT / "ar.sfc")
    parser.add_argument("--regen", action="store_true", help="regenerate isolated iOS banks")
    parser.add_argument("--install", action="store_true", help="launch on the booted simulator")
    args = parser.parse_args()
    simulator = args.target == "simulator"
    xcode = args.target == "xcode"
    if args.install and not simulator:
        parser.error("Use --install with simulator only. Use the Xcode project for a phone.")
    if platform.system() != "Darwin" or (simulator and platform.machine() != "arm64"):
        parser.error("Use macOS with Xcode. Simulator builds require Apple Silicon.")
    bundle_id = os.environ.get("IOS_BUNDLE_ID", "org.actraiserrecomp.local")
    if not re.fullmatch(r"[a-zA-Z0-9-]+(?:[.][a-zA-Z0-9-]+)+", bundle_id):
        parser.error("Invalid IOS_BUNDLE_ID")
    WORK.mkdir(parents=True, exist_ok=True)
    rom = stage_rom(args.rom)
    generated = banks(rom, args.regen)
    sdk = "iphonesimulator" if simulator else "iphoneos"
    out = WORK / sdk
    sysroot = subprocess.check_output(["xcrun", "--sdk", sdk, "--show-sdk-path"], text=True).strip()
    options = [
        "-DCMAKE_SYSTEM_NAME=iOS", "-DCMAKE_OSX_ARCHITECTURES=arm64",
        f"-DCMAKE_OSX_SYSROOT={sysroot}", "-DCMAKE_OSX_DEPLOYMENT_TARGET=16.0",
        "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_FLAGS_RELEASE=-O1 -DNDEBUG",
        "-DBUILD_TESTING=OFF", "-DAR_ENHANCED_TEXT=OFF", "-DAR2_CONTENT_PACK=",
        f"-DAR_IOS_BUNDLE_ID={bundle_id}", f"-DACTRAISER_GEN_DIR={generated}",
    ]
    run("cmake", "-S", ROOT, "-B", out, "-G", "Ninja", *options,
        f"-DAR_IOS_SDL_SOURCE={sdl_source()}")
    run("cmake", "--build", out, "--target", "SDL3-static" if xcode else TARGET,
        "--parallel", os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL", "4"))
    if xcode:
        # Avoid repeating SDL's hundreds of configure probes through xcodebuild.
        run("cmake", "-S", ROOT, "-B", WORK / "xcode", "-G", "Xcode", *options,
            "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY", "-DSNESRECOMP_ENABLE_IPO=OFF",
            f"-DSDL3_DIR={out / 'sdl3'}")
        print("Open", WORK / "xcode" / (TARGET + ".xcodeproj"), "and select your signing team.")
        return
    app = out / (TARGET + ".app")
    run("plutil", "-lint", app / "Info.plist")
    run("xcrun", "dyld_info", "-validate_only", app / TARGET)
    if simulator:
        run("codesign", "--force", "--sign", "-", app)
        run("codesign", "--verify", "--strict", app)
        print("Simulator app", app)
        if args.install:
            device = os.environ.get("IOS_SIMULATOR", "booted")
            run("xcrun", "simctl", "install", device, app)
            # Simulator can report a phantom MFi gamepad, hiding the on-screen controls.
            os.environ.setdefault("SIMCTL_CHILD_SDL_JOYSTICK_MFI", "0")
            run("xcrun", "simctl", "launch", "--terminate-running-process", device, bundle_id)
    else:
        ipa = WORK / (TARGET + "-unsigned.ipa")
        with zipfile.ZipFile(ipa, "w", zipfile.ZIP_DEFLATED) as archive:
            for name in (TARGET, "Info.plist", "user-rom.sfc", "config.ini",
                         "action-effects.ini", "diorama-layers.ini"):
                archive.write(app / name, Path("Payload") / app.name / name)
        print("Private device IPA, requires signing and provisioning", ipa)


if __name__ == "__main__":
    try:
        main()
    except (OSError, subprocess.CalledProcessError) as error:
        raise SystemExit(str(error)) from error
