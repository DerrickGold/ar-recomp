#!/usr/bin/env python3
"""Extract US room starts and verify the 30 audited inter-room trigger edges.

This is an investigation tool, not a general 65816 disassembler. The manually
audited controller list is checked against actual ROM instructions with a small
interpreter. It also measures the Marahna fork's collision-empty trigger bands.

    python3 tools/investigate_room_transitions.py --rom ar.sfc \
        --output runs/room-stitch-investigation/transitions.json

Coordinates are room-local. Trigger Y is a player-object coordinate; spawn Y
is a ground line. The output deliberately leaves world translations unknown.
"""

import argparse
import hashlib
import json
from pathlib import Path
import random
import re

import act_content as ac
from act_collision import RomStage


ROOT = Path(__file__).resolve().parent.parent
US_SHA256 = "b8055844825653210d252d29a2229f9a3e7e512004e83940620173c57d8723f0"

# group, source room, destination room, native direct controller, condition,
# inclusive minimum / exclusive maximum bounds. All unsigned except signed Y.
SPECS = [
    (1, 2, 3, 0xB01A, "X >= 1840 and 672 <= Y < 736", {"x_min": 1840, "y_min": 672, "y_max_exclusive": 736}),
    (1, 3, 4, 0xB036, "signed16(Y) < 0", {"y_signed_max_exclusive": 0}),
    (2, 2, 3, 0xB923, "X >= 736", {"x_min": 736}),
    (2, 3, 4, 0xB931, "X >= 1008", {"x_min": 1008}),
    (2, 4, 5, 0xB93F, "X >= 496", {"x_min": 496}),
    (2, 5, 6, 0xB94D, "X >= 1776", {"x_min": 1776}),
    (2, 6, 7, 0xB95B, "X >= 752", {"x_min": 752}),
    (2, 7, 8, 0xB969, "X >= 880", {"x_min": 880}),
    (3, 1, 2, 0xC156, "X >= 4080", {"x_min": 4080}),
    (3, 3, 4, 0xC164, "X >= 1760", {"x_min": 1760}),
    (3, 4, 5, 0xC172, "480 <= X < 496 and Y < 128", {"x_min": 480, "x_max_exclusive": 496, "y_max_exclusive": 128}),
    (3, 5, 6, 0xC18C, "X < 32 and Y < 512", {"x_max_exclusive": 32, "y_max_exclusive": 512}),
    (4, 1, 2, 0xCDE3, "X >= 4080", {"x_min": 4080}),
    (4, 2, 3, 0xCDF1, "X >= 1776", {"x_min": 1776}),
    (4, 4, 5, 0xCDFF, "X >= 688 and Y >= 880", {"x_min": 688, "y_min": 880}),
    (4, 5, 6, 0xCE15, "X >= 496", {"x_min": 496}),
    (4, 6, 7, 0xCE23, "X < 1056 and Y >= 896", {"x_max_exclusive": 1056, "y_min": 896}),
    (5, 1, 2, 0xE6BE, "X >= 2032", {"x_min": 2032}),
    (5, 2, 3, 0xE6CC, "X >= 1520", {"x_min": 1520}),
    (5, 4, 5, 0xE6DA, "X >= 256 and Y >= 896", {"x_min": 256, "y_min": 896}),
    (5, 5, 6, 0xE6F0, "X < 384 and Y >= 320", {"x_max_exclusive": 384, "y_min": 320}),
    (5, 5, 7, 0xE6F0, "X >= 736 and Y >= 320", {"x_min": 736, "y_min": 320}),
    (5, 6, 8, 0xE70C, "X >= 1232 and Y >= 1616", {"x_min": 1232, "y_min": 1616}),
    (5, 7, 8, 0xE70C, "X >= 1232 and Y >= 1616", {"x_min": 1232, "y_min": 1616}),
    (6, 1, 2, 0xE75E, "X >= 2528", {"x_min": 2528}),
    (6, 2, 3, 0xE76C, "X >= 1776", {"x_min": 1776}),
    (6, 3, 4, 0xE77A, "X >= 1248 and Y < 128", {"x_min": 1248, "y_max_exclusive": 128}),
    (6, 5, 6, 0xE790, "X >= 744 and Y >= 640", {"x_min": 744, "y_min": 640}),
    (6, 6, 7, 0xE7A6, "signed16(Y) < 0", {"y_signed_max_exclusive": 0}),
    (6, 7, 8, 0xE7B1, "signed16(Y) < 0", {"y_signed_max_exclusive": 0}),
]


def run_controller(rom, handler, x, y):
    """Execute the original 16-bit controller bytes; return requested scene."""
    pc = handler - 0x8000
    accumulator = y_register = 0
    carry = negative = False
    destination = None
    for _ in range(50):
        opcode = rom[pc]
        pc += 1
        if opcode == 0x60:  # RTS
            return destination
        if opcode == 0xA5:  # LDA direct page
            accumulator = {0x80: x, 0x82: y}[rom[pc]]
            pc += 1
            negative = bool(accumulator & 0x8000)
        elif opcode in (0xC9, 0xE9, 0xA9, 0xA0):
            immediate = int.from_bytes(rom[pc:pc + 2], "little")
            pc += 2
            if opcode == 0xC9:  # CMP immediate
                value = (accumulator - immediate) & 0xFFFF
                carry = accumulator >= immediate
                negative = bool(value & 0x8000)
            elif opcode == 0xE9:  # SBC immediate, binary mode
                value = accumulator - immediate - (0 if carry else 1)
                carry = value >= 0
                accumulator = value & 0xFFFF
                negative = bool(accumulator & 0x8000)
            elif opcode == 0xA9:  # LDA immediate
                accumulator = immediate
                negative = bool(accumulator & 0x8000)
            else:  # LDY immediate
                y_register = immediate
                negative = bool(y_register & 0x8000)
        elif opcode in (0xB0, 0x90, 0x30):  # BCS, BCC, BMI
            displacement = rom[pc]
            pc += 1
            if ((opcode == 0xB0 and carry) or
                    (opcode == 0x90 and not carry) or
                    (opcode == 0x30 and negative)):
                pc += displacement if displacement < 128 else displacement - 256
        elif opcode in (0x85, 0x84):  # STA/STY direct page
            if rom[pc] != 0x1A:
                raise ValueError(f"Unexpected controller store at ${pc + 0x8000:04X}")
            pc += 1
            destination = accumulator if opcode == 0x85 else y_register
        elif opcode == 0xC8:  # INY
            y_register = (y_register + 1) & 0xFFFF
            negative = bool(y_register & 0x8000)
        elif opcode == 0x38:  # SEC
            carry = True
        else:
            raise ValueError(f"Unexpected opcode ${opcode:02X} at ${pc + 0x7FFF:04X}")
    raise ValueError(f"Controller ${handler:04X} did not return")


def matches(bounds, x, y):
    for key, limit in bounds.items():
        value = x if key.startswith("x") else y
        if key == "y_signed_max_exclusive":
            value = y - 65536 if y >= 32768 else y
        if key.endswith("_min"):
            if value < limit:
                return False
        elif value >= limit:
            return False
    return True


def verify_condition(rom, specification, rng):
    group, source, destination, handler, _, bounds = specification
    xs, ys = {0, 65535}, {0, 65535, 32767, 32768}
    for key, limit in bounds.items():
        (xs if key.startswith("x") else ys).update((limit - 1, limit, limit + 1))
    samples = [(x & 65535, y & 65535) for x in xs for y in ys]
    samples += [(rng.randrange(65536), rng.randrange(65536)) for _ in range(100)]
    for x, y in samples:
        actual = run_controller(rom, handler, x, y) == group * 256 + destination
        expected = matches(bounds, x, y)
        if actual != expected:
            raise ValueError(f"Trigger mismatch {group}:{source}->{destination} at {x},{y}")
    return len(samples)


def generated_references():
    references = {}
    pattern = re.compile(r"RecompReturn bank_00_([A-F0-9]+)_M0X0\(CpuState \*cpu\) \{")
    for path in (ROOT / "src/gen").glob("bank00*.c"):
        for line_number, line in enumerate(path.read_text().splitlines(), 1):
            match = pattern.match(line)
            if match:
                references[int(match.group(1), 16)] = {
                    "path": str(path.relative_to(ROOT)), "line": line_number,
                }
    return references


def fork_constraints(rom, rooms):
    source = RomStage(rom, 5, 5)
    lower = RomStage(rom, 5, 6)
    alternate = RomStage(rom, 5, 7)
    if (lower.map_ptr, lower.mt_ptr) != (alternate.map_ptr, alternate.mt_ptr):
        raise ValueError("Marahna alternate rooms no longer share geometry")
    bands = []
    for limits in ({"x_max_exclusive": 384, "y_min": 320},
                   {"x_min": 736, "y_min": 320}):
        # Empty tiles only: these are conservative center bounds, not proof
        # that the player's entire collision body fits at every point.
        rows = []
        for y in (320, 336, 352):
            positions = [x for x in range(source.px_w)
                         if source.attr_at(x // 16, y // 16) == 0
                         and matches(limits, x, y)]
            if not positions or positions != list(range(min(positions), max(positions) + 1)):
                raise ValueError("Expected one contiguous Marahna gate band")
            rows.append([min(positions), max(positions) + 1])
        if rows != [rows[0]] * 3:
            raise ValueError("Marahna gate band changes across sampled tile rows")
        bands.append(rows[0])
    starts = [rooms[key]["spawn_ground"][0] for key in ("05:06", "05:07")]
    offsets = [[endpoint - start for endpoint in band]
               for band, start in zip(bands, starts)]
    return {
        "rooms": ["05:06", "05:07"],
        "kind": "same_geometry_alternate_entries",
        "map_blob_file_offset": lower.map_ptr,
        "metatile_blob_file_offset": lower.mt_ptr,
        "spawn_ground": [rooms[key]["spawn_ground"] for key in ("05:06", "05:07")],
        "description": "05:05 branches to 05:06 or 05:07, alternate entries to the same map. Both lead to 05:08. Overlay the two IDs at zero relative translation.",
        "translation_constraint": {
            "comparison": "Align exact destination spawn-X to collision-empty source trigger-X bands. Full player-body checks can only narrow these conservative bands.",
            "source_collision_y_band": [320, 368],
            "source_left_gate_collision_empty_x": bands[0],
            "source_right_gate_collision_empty_x": bands[1],
            "interval_convention": "inclusive lower, exclusive upper",
            "destination_spawn_x": starts,
            "required_shared_map_x_offset_left": offsets[0],
            "required_shared_map_x_offset_right": offsets[1],
            "intervals_intersect": max(offsets[0][0], offsets[1][0]) < min(offsets[0][1], offsets[1][1]),
            "conclusion": "One rigid map translation cannot retain both authored branch spawns at unchanged source trigger positions. New doorway anchors, connector terrain, or changed player positioning remain possible.",
        },
    }


def investigate(rom, rom_name):
    digest = hashlib.sha256(rom).hexdigest()
    if digest != US_SHA256:
        raise ValueError("This investigation uses audited US-ROM addresses; provide the original headerless US ar.sfc")
    rooms = {}
    bank = ac.Bank(rom, 10)
    for key, offset in ac.level_index(bank):
        group, room = key & 255, key >> 8
        if not 1 <= group <= 7:
            continue
        stage = RomStage(rom, group, room)
        address = 0xB100 + offset
        rooms[f"{group:02x}:{room:02x}"] = {
            "group": group, "room": room,
            "width": stage.px_w, "height": stage.px_h,
            "spawn_ground": [bank.u8(address) * 16, bank.u8(address + 1) * 16],
            "spawn_param": bank.u8(address + 2),
            "layout_rom_address": f"0A:{address:04X}",
            "map_blob_file_offset": stage.map_ptr,
            "metatile_blob_file_offset": stage.mt_ptr,
        }
    references = generated_references()
    rows, cases = [], 0
    rng = random.Random(0)
    for specification in SPECS:
        group, source, destination, handler, condition, bounds = specification
        cases += verify_condition(rom, specification, rng)
        source_key, destination_key = f"{group:02x}:{source:02x}", f"{group:02x}:{destination:02x}"
        rows.append({
            "source": source_key, "destination": destination_key,
            "native_handler": f"00:{handler:04X}",
            "trigger_condition": condition, "trigger_bounds": bounds,
            "trigger_coordinate_space": "US WRAM $80/$82 cached camera-subject coordinates; unsigned 16-bit unless signed16 specified",
            "destination_spawn_ground": rooms[destination_key]["spawn_ground"],
            "destination_spawn_param": rooms[destination_key]["spawn_param"],
            "source_dimensions": [rooms[source_key]["width"], rooms[source_key]["height"]],
            "destination_dimensions": [rooms[destination_key]["width"], rooms[destination_key]["height"]],
            "source_generated_code": references.get(handler),
            "proposed_world_translation": None,
            "note": "Trigger is a region, not an exact portal anchor. Spawn Y is ground line; trigger Y is object coordinate. Account for object down extent and chosen seam before comparing.",
        })
    return {
        "rom": rom_name, "rom_sha256": digest,
        "method": "Manually audited bank-00 controllers and source-room placements; starts decoded from $0A:B100 layout headers; geometry from ROM asset scripts. Conditions independently checked by executing native controller bytes with a small instruction interpreter.",
        "verification": {"boundary_and_random_cases": cases, "transition_edges": len(rows), "all_cases_match": True, "random_seed": 0, "random_cases_per_edge": 100},
        "scope": "Ordinary inter-room transitions inside the 12 kingdom acts. Act-completion scene changes and Death Heim teleport routing excluded from transitions.",
        "coordinate_caveat": "Controllers request map IDs, not global offsets. Destination loading initializes room-local player coordinates. Visual seam anchors remain unknown.",
        "act_rooms": {"Fillmore": [[1], [2, 3, 4]], "Bloodpool": [[1], [2, 3, 4, 5, 6, 7, 8]], "Kasandora": [[1, 2], [3, 4, 5, 6]], "Aitos": [[1, 2, 3], [4, 5, 6, 7]], "Marahna": [[1, 2, 3], [4, 5, 6, 7, 8]], "Northwall": [[1, 2, 3, 4], [5, 6, 7, 8]]},
        "rooms": rooms, "transitions": rows,
        "special_cases": [fork_constraints(rom, rooms)],
        "evidence": [
            {"path": "tools/act_content.py", "line": 190, "description": "Player-start layout decoding"},
            {"path": "tools/act_collision.py", "line": 179, "description": "ROM room geometry and inheritance"},
            {"path": "docs/actraiser-1/ram-map.md", "line": 14, "description": "Current/requested room IDs"},
            {"path": "docs/actraiser-1/regional-differences-technical.md", "line": 5105, "description": "Independent Aitos controller checks"},
        ],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rom", type=Path, default=ROOT / "ar.sfc")
    parser.add_argument("--output", type=Path, default=ROOT / "runs/room-stitch-investigation/transitions.json")
    args = parser.parse_args()
    result = investigate(args.rom.read_bytes(), str(args.rom))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + "\n")
    print(f"Wrote {args.output}: {len(result['transitions'])} edges, "
          f"{len(result['rooms'])} starts, "
          f"{result['verification']['boundary_and_random_cases']} matching controller cases.")


if __name__ == "__main__":
    main()
