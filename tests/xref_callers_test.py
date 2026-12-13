#!/usr/bin/env python3
"""Check ActRaiser USA callers and live register widths through snesbuild xref."""

import argparse
import json
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]

# These sites caught missing callers in the USA bank census. A conditional
# native hook can decline, so calls inside its original body still matter.
REQUIRED = {
    0x008519: ["01:A055 M1X0", "01:A061 M1X0", "01:9320 M1X0 hooked"],
    0x01B1C7: ["01:A123 M0X0"],
    0x019314: ["03:F661 M1X0", "03:F722 M1X0", "03:F749 M1X0"],
    0x03AF47: ["03:FC5E M0X0"],
    0x01A0F2: ["01:91DA M1X0", "01:A1EE M1X0", "01:A1FD M1X0"],
    0x03AFA6: ["03:A09D M1X0"],
    0x01ACD9: ["01:816B M1X0"],
}
# Only these two inventories are exhaustive. Count duplicate rows too.
EXACT_COUNTS = {0x01A0F2: 3, 0x03AFA6: 1}


def check_callers(references):
    callers = {target: [] for target in REQUIRED}
    for ref in references:
        pc = ref["pc"]
        if ref["mnemonic"] == "JSR":
            target = (pc & 0xFF0000) | (ref["operand"] & 0xFFFF)
        elif ref["mnemonic"] == "JSL":
            target = ref["operand"] & 0xFFFFFF
        else:
            continue
        if target in callers:
            mx = ref["live_mx"]
            row = f"{pc >> 16:02X}:{pc & 0xFFFF:04X} M{mx['m']}X{mx['x']}"
            callers[target].append(row + (" hooked" if ref["in_hooked_body"] else ""))

    errors = []
    for target, required in REQUIRED.items():
        actual = callers[target]
        for row in required:
            if row not in actual:
                # A popular routine can have dozens of unrelated callers.
                site = row.split()[0]
                seen = [entry for entry in actual if entry.split()[0] == site]
                errors.append(f"${target:06X} expected {row}, found {seen} at that site")
        if target in EXACT_COUNTS and len(actual) != EXACT_COUNTS[target]:
            errors.append(f"${target:06X} expected {EXACT_COUNTS[target]} callers, found {actual}")
    if errors:
        raise AssertionError("\n".join(errors))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rom", type=Path, default=ROOT / "ar.sfc")
    parser.add_argument("--go", default="go")
    args = parser.parse_args()
    if not args.rom.is_file():
        parser.error(f"USA ROM not found at {args.rom}")

    # Run the checked-out submodule so a stale local binary cannot mask a regression.
    output = subprocess.check_output(
        [args.go, "run", "./cmd/snesbuild", "xref", "00:8000", "--end", "03:FFFF",
         "--root", ROOT, "--rom", args.rom.resolve(), "--cfg-dir", "recomp",
         "--kind", "control", "--jobs", "8", "--format", "json"],
        cwd=ROOT / "snesrecomp-go", env={**os.environ, "GOWORK": "off"},
    )
    check_callers(json.loads(output)["references"])
    print(f"Verified {sum(map(len, REQUIRED.values()))} calls to {len(REQUIRED)} ActRaiser routines.")


if __name__ == "__main__":
    main()
