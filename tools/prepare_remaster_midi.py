#!/usr/bin/env python3
"""Split a game MIDI into separate instrument parts for DAW remastering.

Requires mido (python3 -m pip install mido). The original file is never changed.
Each output part retains its source channel: route each track to a separate
instrument instance in the DAW, rather than one shared multitimbral instrument.

Usage:
  python3 tools/prepare_remaster_midi.py source.mid remaster.mid --mapping parts.json
"""

from __future__ import annotations

import argparse
from collections import Counter, defaultdict, deque
import json
from pathlib import Path

try:
    import mido
except ImportError as exc:
    raise SystemExit("This tool requires mido: python3 -m pip install mido") from exc


GLOBAL_META = {
    "set_tempo", "time_signature", "key_signature", "marker", "cue_marker",
    "smpte_offset", "copyright", "sequence_number",
}


def absolute_events(track):
    tick = 0
    for order, message in enumerate(track):
        if not isinstance(message.time, int) or message.time < 0:
            raise ValueError("MIDI deltas must be nonnegative integer ticks")
        tick += message.time
        yield tick, order, message


def make_track(events, end_tick, name):
    result = mido.MidiTrack([mido.MetaMessage("track_name", name=name, time=0)])
    previous = 0
    for tick, order, message in sorted(events, key=lambda event: event[:2]):
        result.append(message.copy(time=tick - previous))
        previous = tick
    result.append(mido.MetaMessage("end_of_track", time=max(end_tick, previous) - previous))
    return result


def note_inventory(midi):
    """Absolute note events, independent of output track placement."""
    result = Counter()
    for track in midi.tracks:
        for tick, _, message in absolute_events(track):
            if message.type in ("note_on", "note_off"):
                result[(tick, message.type, message.channel, message.note, message.velocity)] += 1
    return result


def prepare_midi(source, labels=None):
    """Return a split mido.MidiFile and mapping; labels use MSB:LSB:program[:note]."""
    labels = labels or {}
    if not isinstance(labels, dict) or any(not isinstance(value, str) for value in labels.values()):
        raise ValueError("Instrument labels must be a JSON object mapping keys to strings")
    if source.type not in (0, 1) or source.ticks_per_beat <= 0:
        raise ValueError("Only synchronous Type 0/1 MIDI with beat-based timing is supported")

    output = mido.MidiFile(type=1, ticks_per_beat=source.ticks_per_beat)
    global_events = []
    parts = []
    channel_tracks = {}
    warnings = []
    final_tick = 0

    for track_index, track in enumerate(source.tracks):
        timed = list(absolute_events(track))
        track_end = timed[-1][0] if timed else 0
        final_tick = max(final_tick, track_end)
        source_name = next((msg.name for msg in track if msg.type == "track_name"),
                           f"Source track {track_index}")
        bank_msb = defaultdict(int)
        bank_lsb = defaultdict(int)
        program = defaultdict(int)
        notes = defaultdict(list)
        active = defaultdict(deque)
        controls = defaultdict(list)
        local_meta = []
        note_counts = Counter()

        for tick, order, message in timed:
            event = (tick, order, message)
            if message.type in ("track_name", "end_of_track"):
                continue
            if message.type == "midi_port" and message.port != 0:
                raise ValueError("Multiple MIDI ports are unsupported; split ports before converting")
            if message.is_meta:
                if message.type in GLOBAL_META:
                    global_events.append((tick, (track_index, order), message))
                else:
                    local_meta.append(event)
                continue
            if message.type == "sysex":
                global_events.append((tick, (track_index, order), message))
                if "System-exclusive messages retained in the conductor track." not in warnings:
                    warnings.append("System-exclusive messages retained in the conductor track.")
                continue
            if not hasattr(message, "channel"):
                raise ValueError(f"Unsupported MIDI system event: {message.type}")

            channel = message.channel
            previous_track = channel_tracks.setdefault(channel, track_index)
            if previous_track != track_index:
                raise ValueError(f"Channel {channel + 1} appears in multiple source tracks; "
                                 "merge its channel events before converting")

            if message.type == "control_change" and message.control in (0, 32):
                (bank_msb if message.control == 0 else bank_lsb)[channel] = message.value
                continue
            if message.type == "program_change":
                program[channel] = message.program
                continue

            bank_key = f"{bank_msb[channel]}:{bank_lsb[channel]}:{program[channel]}"
            note_label_key = f"{bank_key}:{getattr(message, 'note', '')}"
            separate_note = message.note if hasattr(message, "note") and note_label_key in labels else -1
            part_key = (channel, bank_msb[channel], bank_lsb[channel], program[channel], separate_note)
            note_key = (channel, getattr(message, "note", None))
            if message.type == "note_on" and message.velocity:
                if active[note_key] and active[note_key][0] != part_key:
                    raise ValueError(f"Ambiguous overlapping note {message.note} on channel "
                                     f"{channel + 1} across programs at tick {tick}")
                active[note_key].append(part_key)
                notes[part_key].append(event)
                note_counts[part_key] += 1
            elif message.type == "note_off" or message.type == "note_on":
                if not active[note_key]:
                    raise ValueError(f"Unmatched note-off {message.note} on channel "
                                     f"{channel + 1} at tick {tick}")
                owner = active[note_key].popleft()
                notes[owner].append(event)
            else:
                # The complete channel timeline is deliberately copied to each
                # part, including controls before its first note or after its
                # last note. This preserves sustain, long release tails, RPN
                # sequences, and bends when an instrument changes mid-note.
                controls[channel].append(event)

        if any(active.values()):
            raise ValueError(f"Source track {track_index} contains unterminated notes")

        for part_key, note_events in sorted(notes.items()):
            channel, msb, lsb, patch, note = part_key
            label_key = f"{msb}:{lsb}:{patch}" + (f":{note}" if note >= 0 else "")
            label = labels.get(label_key, "Unidentified instrument")
            name = f"{label} | Ch {channel + 1:02d} Bank {msb}:{lsb} P{patch:03d}"
            if note >= 0:
                name += f" Key{note}"
            events = local_meta + controls[channel] + note_events
            output.tracks.append(make_track(events, track_end, name))
            parts.append({
                "output_track": len(output.tracks),
                "name": name,
                "source_track": track_index,
                "source_name": source_name,
                "midi_channel": channel + 1,
                "bank_msb": msb,
                "bank_lsb": lsb,
                "program_zero_based": patch,
                "program_one_based": patch + 1,
                "instrument_label": label,
                "percussion_note": note if note >= 0 else None,
                "note_count": note_counts[part_key],
            })
        if not notes:
            # Preserve annotations from an otherwise conductor-only track.
            global_events.extend((tick, (track_index, order), msg)
                                 for tick, order, msg in local_meta)
            if controls:
                warnings.append(f"Omitted controls on unused source track {track_index} "
                                f"(channels {', '.join(str(channel + 1) for channel in controls)}); "
                                "it contains no notes.")

    if not parts:
        raise ValueError("No notes found")
    output.tracks.insert(0, make_track(global_events, final_tick, "Tempo and markers"))
    if note_inventory(source) != note_inventory(output):
        raise AssertionError("Internal error: splitting changed the note event inventory")
    return output, {
        "format": 1,
        "ticks_per_beat": source.ticks_per_beat,
        "total_ticks": final_tick,
        "note_count": sum(part["note_count"] for part in parts),
        "routing": "Assign each output track to a separate instrument instance; original MIDI "
                   "channels are retained and can repeat across tracks.",
        "controllers": "Every part contains its complete source-channel controller, pitch-bend, "
                       "and pressure timeline. Bank/program changes are removed. Original "
                       "modulation controllers may need remapping for replacement instruments.",
        "warnings": warnings,
        "parts": parts,
    }


def prepare(input_path: Path, output_path: Path, labels=None):
    """Write a new remaster MIDI and return its part mapping/report."""
    input_path, output_path = Path(input_path), Path(output_path)
    if input_path.resolve() == output_path.resolve():
        raise ValueError("Source and output paths must be different")
    if output_path.exists():
        raise ValueError(f"Output already exists: {output_path}")
    source = mido.MidiFile(input_path)
    converted, report = prepare_midi(source, labels)
    output_path.parent.mkdir(parents=True, exist_ok=True)
    converted.save(output_path)
    if note_inventory(source) != note_inventory(mido.MidiFile(output_path)):
        raise RuntimeError("Saved MIDI did not retain the original note event inventory")
    report["source"] = str(input_path.resolve())
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--mapping", type=Path, help="Part mapping JSON (default: output.parts.json)")
    parser.add_argument("--labels", type=Path, help="Instrument labels keyed by MSB:LSB:program[:note]")
    args = parser.parse_args()
    mapping_path = args.mapping or args.output.with_suffix(".parts.json")
    if len({args.source.resolve(), args.output.resolve(), mapping_path.resolve()}) != 3:
        parser.error("source, output, and mapping paths must be different")
    if args.output.exists() or mapping_path.exists():
        parser.error("output or mapping already exists; choose new paths")
    try:
        labels = json.loads(args.labels.read_text()) if args.labels else None
        mapping = prepare(args.source, args.output, labels)
    except (ValueError, EOFError, OSError) as exc:
        parser.error(str(exc))
    mapping_path.parent.mkdir(parents=True, exist_ok=True)
    mapping_path.write_text(json.dumps(mapping, indent=2) + "\n")
    print(f"Wrote {len(mapping['parts'])} instrument parts, {mapping['note_count']} notes: {args.output}")


if __name__ == "__main__":
    main()
