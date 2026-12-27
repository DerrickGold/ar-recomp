#!/usr/bin/env python3
"""Run the same desktop input latency probe on macOS and Windows."""

import argparse
import base64
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
CASES = {
    "flat": ("0", "0", False),
    "diorama-sync": ("0", "0", True),
    "diorama-stream": ("1", "0", True),
    "diorama-interpolation": ("1", "1", True),
}
REFRESH_MODES = {"vsync": "Vsync", "limit60": "Limit", "uncapped": "Uncapped", "unlimited": "Unlimited"}
GPU_BACKENDS = {"automatic": "Automatic", "direct3d12": "Direct3D 12", "vulkan": "Vulkan", "metal": "Metal"}
TIMING_OVERRIDES = (
    "AR_FRAME_STREAM_DELAY_PERMILLE",
    "AR_FRAME_VSYNC_LATE_SELECT_US",
    "AR_GPU_PRESENT_FENCE_POLL",
    "AR_INPUT_LATCH_SHORT_PRESSES",
    "AR_METAL_DISPLAY_LINK",
    "AR_VULKAN_NONBLOCKING_ACQUIRE",
)
# Native game-frame pulses for continuing the fixture and entering Fillmore
# Act 1. End the replay before the probe measures live SDL input.
FILLMORE_BOOT = (
    (0, 1, 1), (128, 2, 1), (139, 8, 1), (155, 8, 1), (171, 8, 1),
    (208, 8, 1), (278, 9, 1), (297, 6, 1), (309, 6, 1), (352, 8, 1),
    (394, 8, 32), (407, 6, 128), (417, 6, 1), (428, 5, 1), (439, 6, 1), (461, 6, 1),
)


def run_case(game, rom, directory, case, refresh="vsync", *, pacing_trace=False,
             gpu_frames="Auto", gpu_backend="automatic", hold_ms=80, min_samples=100):
    stream, interpolation, diorama = CASES[case]
    directory.mkdir()
    config = directory / "config.ini"
    config.touch()
    (directory / "settings.ini").write_text(
        "input_device = Keyboard\nextended_aspect = 4:3\nwindow_scale = 3\n"
        f"diorama_mode = Off\nrefresh_mode = {REFRESH_MODES[refresh]}\n"
        f"frame_limit_fps = 60\ngpu_frames_in_flight = {gpu_frames}\n"
        f"gpu_backend = {GPU_BACKENDS[gpu_backend]}\n"
        "audio_enabled = Off\n", encoding="utf-8")
    save = directory / "benchmark.srm"
    fixture = ROOT / "tests/fixtures/benchmark/fillmore-natural-seed.srm.b64"
    save.write_bytes(base64.b64decode(fixture.read_bytes()))
    replay = directory / "boot.rec"
    with replay.open("wb") as output:
        for start, length, mask in FILLMORE_BOOT:
            for frame in range(start, start + length):
                output.write(struct.pack("<II", frame, mask))
        output.write(struct.pack("<II", 700, 0))
    trace = directory / "input.csv"
    env = {name: value for name, value in os.environ.items()
           if not name.startswith(("AR_", "SNESRECOMP_"))}
    # Sub-tick probes need the action stream running before the first press.
    probe_at, quit_at = ("1400", "3300") if hold_ms < 80 else ("1200", "3100")
    env.update(AR_USER_DATA_DIR=str(directory), AR_SAVE_NATIVE_PATH=str(save),
               AR_INPUT_LATENCY_TRACE=str(trace), AR_INPUT_LATENCY_PROBE_AT=probe_at,
               AR_INPUT_LATENCY_PROBE_HOLD_MS=str(hold_ms),
               AR_INPUT_REPLAY=str(replay), AR_REPLAY_LIVE_AFTER_END="1", AR_SIM_MENU_STYLE="Original",
               AR_INF_HP="1", AR_NO_KNOCKBACK="Retro", AR_QUIT_FRAMES=quit_at,
               AR_FRAME_STREAM=stream, AR_INTERP_ENABLE=interpolation,
               AR_MUSIC_REPLACEMENTS="0", AR_ENABLE_RUN_DIR="0")
    if diorama:
        env["AR_DIORAMA_AT"] = "850"
    if pacing_trace:
        trace_key = "AR_FRAME_PACING_TRACE" if stream == "1" else "AR_FRAME_SYNC_TRACE"
        env[trace_key] = str(directory / "pacing.csv")
    env.update({name: os.environ[name] for name in TIMING_OVERRIDES if name in os.environ})
    delay = os.environ.get("AR_FRAME_STREAM_NATIVE_DELAY_US")
    if case == "diorama-stream" and delay is not None:
        env["AR_FRAME_STREAM_NATIVE_DELAY_US"] = delay
        print(f"Native playout delay override = {delay} µs", flush=True)
    log = directory / "game.log"
    print(f"\n{case} ({log})", flush=True)
    with log.open("wb") as output:
        subprocess.run([str(game), str(rom), "--config", str(config)], cwd=directory,
                       env=env, stdout=output, stderr=subprocess.STDOUT, check=True, timeout=100)
    subprocess.run([sys.executable, str(ROOT / "tools/analyze_input_latency.py"),
                    str(trace), "--device", "keyboard", "--room", "0102",
                    "--start-tick", probe_at,
                    "--require-path", "stream" if stream == "1" else "sync",
                    "--require-interpolation", "on" if interpolation == "1" else "off",
                    "--min-samples", str(min_samples)], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", type=Path, help="native desktop executable")
    parser.add_argument("rom", type=Path, help="US ROM used to build the game")
    parser.add_argument("--case", action="append", choices=CASES, help="case to run, repeatable (default all)")
    parser.add_argument("--refresh", choices=REFRESH_MODES, default="vsync",
                        help="presentation mode for all cases (default vsync)")
    parser.add_argument("--pacing-trace", action="store_true", help="also record presentation stages and cadence")
    parser.add_argument("--gpu-frames-in-flight", choices=("Auto", "1", "2", "3"), default="Auto",
                        help="maximum pending GPU presents (default Auto)")
    parser.add_argument("--gpu-backend", choices=GPU_BACKENDS, default="automatic",
                        help="request a graphics API for the run")
    parser.add_argument("--hold-ms", type=int, default=80, help="duration of each synthetic press (1–80 ms)")
    parser.add_argument("--min-samples", type=int, default=100, help="minimum matched presents per case")
    parser.add_argument("--output", type=Path, help="new directory for logs and traces")
    args = parser.parse_args()
    if not 1 <= args.hold_ms <= 80 or args.min_samples < 1:
        parser.error("hold time must be 1–80 ms and minimum samples must be positive")
    game, rom = args.game.resolve(), args.rom.resolve()
    if not game.is_file() or not rom.is_file():
        parser.error("the game executable and ROM must both exist")
    if args.output:
        output = args.output.resolve()
        output.mkdir(parents=True)
    else:
        output = Path(tempfile.mkdtemp(prefix="actraiser-input-latency-"))
    print(f"Results directory {output}", flush=True)
    status = 0
    for case in dict.fromkeys(args.case or CASES):
        try:
            run_case(game, rom, output / case, case, args.refresh,
                     pacing_trace=args.pacing_trace, gpu_frames=args.gpu_frames_in_flight,
                     gpu_backend=args.gpu_backend,
                     hold_ms=args.hold_ms, min_samples=args.min_samples)
        except (OSError, subprocess.SubprocessError) as error:
            print(f"{case} failed: {error}", file=sys.stderr)
            status = 1
    return status


if __name__ == "__main__":
    try:
        sys.exit(main())
    except OSError as error:
        sys.exit(f"Input latency probe failed: {error}")
