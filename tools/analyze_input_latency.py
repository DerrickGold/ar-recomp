#!/usr/bin/env python3
"""Summarize AR_INPUT_LATENCY_TRACE from SDL event to host present return."""

import argparse
from collections import Counter, defaultdict
import csv
from dataclasses import dataclass
from glob import escape
import math
from pathlib import Path
from statistics import median


BUTTONS = ("B", "Y", "Select", "Start", "Up", "Down", "Left", "Right", "A", "X", "L", "R")
DEVICES = ("keyboard", "gamepad", "touch")
PRESENT_PATHS = ("sync", "stream")


@dataclass(frozen=True)
class Row:
    kind: str
    time_ns: int
    event_ns: int
    tick: int
    inputs: int
    changed: int
    interpolation: int
    map_group: int
    map_number: int


def read_trace(path):
    if (path.suffix == ".partial" or path.with_name(path.name + ".partial").exists()
            or (not path.exists() and any(path.parent.glob(f"{escape(path.name)}.*.partial")))):
        raise ValueError("input latency trace is still recording or incomplete")
    with path.open(newline="", encoding="utf-8") as stream:
        reader = csv.DictReader(stream)
        if reader.fieldnames != list(Row.__annotations__):
            raise ValueError("expected an AR_INPUT_LATENCY_TRACE CSV")
        rows = [Row(record["kind"], *(int(record[name]) for name in reader.fieldnames[1:]))
                for record in reader]
    if any(row.kind not in (*DEVICES, *PRESENT_PATHS, "tick") for row in rows):
        raise ValueError("unrecognized input latency trace row")
    # A worker may submit a tick record after an event that occurred during it.
    return sorted(rows, key=lambda row: row.time_ns)


def analyze(rows, button, device=None, room=None, start_tick=None):
    mask = 1 << BUTTONS.index(button)
    start_ns = 0
    if start_tick is not None:
        start_ns = next((row.time_ns for row in rows if row.kind == "tick" and row.tick >= start_tick), None)
        if start_ns is None:
            raise ValueError("trace ends before the requested start tick")
    presents = {}
    for row in rows:
        if row.kind in PRESENT_PATHS:
            presents.setdefault(row.tick, row)

    pending = None
    last_tick_inputs = 0
    counts = Counter()
    samples = defaultdict(list)
    for row in rows:
        if row.kind in DEVICES and row.event_ns >= start_ns and row.changed & row.inputs & mask:
            # A latched press can reach the next tick after the physical release.
            if pending:
                counts[pending.kind, "no_tick"] += 1
                pending = None
            if device is None or device == row.kind:
                counts[row.kind, "presses"] += 1
                if not 0 < row.event_ns <= row.time_ns:
                    raise ValueError("invalid SDL timestamp for a mapped press")
                pending = row
        elif row.kind == "tick":
            if pending and (row.inputs & ~last_tick_inputs & mask):
                counts[pending.kind, "ticks"] += 1
                present = presents.get(row.tick)
                if present and present.time_ns >= row.time_ns:
                    if room is None or room == (present.map_group << 8 | present.map_number):
                        samples[pending.kind, present.kind, bool(present.interpolation)].append((
                            pending.time_ns - pending.event_ns,
                            row.time_ns - pending.time_ns,
                            present.time_ns - row.time_ns,
                            present.time_ns - pending.event_ns,
                        ))
                else:
                    counts[pending.kind, "no_present"] += 1
                pending = None
            last_tick_inputs = row.inputs
    if pending:
        counts[pending.kind, "no_tick"] += 1
    return counts, samples


def durations(values):
    ordered = sorted(values)
    p95 = ordered[math.ceil(len(ordered) * 0.95) - 1]
    return f"p50 {median(ordered) / 1e6:.2f}  p95 {p95 / 1e6:.2f}  max {ordered[-1] / 1e6:.2f} ms"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--button", choices=BUTTONS, default="Y")
    parser.add_argument("--device", choices=DEVICES)
    parser.add_argument("--room", type=lambda room: int(room, 16), help="restrict samples to a hex room key, e.g. 0101")
    parser.add_argument("--start-tick", type=int, help="ignore input events before this native tick")
    parser.add_argument("--require-path", choices=PRESENT_PATHS,
                        help="apply the minimum sample count to just this presentation path")
    parser.add_argument("--require-interpolation", choices=("on", "off"),
                        help="apply the minimum sample count to just this interpolation mode")
    parser.add_argument("--min-samples", type=int, default=1,
                        help="exit nonzero below this many matched presents (default 1)")
    args = parser.parse_args()
    if args.min_samples < 1:
        parser.error("--min-samples must be positive")
    try:
        counts, samples = analyze(read_trace(args.trace), args.button, args.device, args.room, args.start_tick)
    except (OSError, ValueError, TypeError) as error:
        parser.error(str(error))

    print(f"{args.button} button, software latency")
    for device in DEVICES:
        if counts[device, "presses"]:
            print(f"{device}: {counts[device, 'presses']} presses, {counts[device, 'ticks']} latched, "
                  f"{counts[device, 'no_tick']} without a matching tick, "
                  f"{counts[device, 'no_present']} matching ticks never presented")
    stages = ("SDL event to mapped input", "Mapped input to tick start",
              "Tick start to present return", "SDL event to present return")
    for (device, path, interpolation), timings in sorted(samples.items()):
        print(f"{device} / {path} / interpolation {'on' if interpolation else 'off'} ({len(timings)} samples)")
        for stage, values in zip(stages, zip(*timings)):
            print(f"  {stage:29s} {durations(values)}")
    matched = sum(len(timings) for (_, path, interpolation), timings in samples.items()
                  if (args.require_path is None or args.require_path == path)
                  and (args.require_interpolation is None
                       or (args.require_interpolation == "on") == interpolation))
    if matched < args.min_samples:
        parser.exit(1, f"Only {matched} matched presents, need {args.min_samples}\n")


if __name__ == "__main__":
    main()
