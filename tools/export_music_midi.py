#!/usr/bin/env python3
"""Export the local US ActRaiser soundtrack to original and remaster MIDI.

Requires Go, Python with mido, and the official VGMTrans shell build.
Example:
  python3 tools/export_music_midi.py --vgmtrans /path/to/vgmtrans-shell \
      --output game-assets/audio/midi-export --labels /path/to/labels.json

Labels JSON maps song IDs to mappings accepted by prepare_remaster_midi.py.
The output directory must not already exist. ROM-derived outputs belong in
the ignored game-assets directory, not in the source repository.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from export_music_spc import ROOT, export, music_tracks, normalized_rom
from prepare_remaster_midi import prepare


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def convert(converter, source, work):
    """Use fixed relative shell arguments, including when user paths have quotes."""
    work.mkdir()
    shutil.copyfile(source, work / "input.spc")
    env = os.environ.copy()
    env["PAGER"] = "cat"
    result = subprocess.run(
        [str(converter), "input.spc"], input="collection export 0 output\nquit\n",
        cwd=work, env=env, text=True, capture_output=True, timeout=120,
    )
    log = result.stdout + result.stderr
    midis = list((work / "output").glob("*.mid"))
    banks = list((work / "output").glob("*.sf2"))
    if result.returncode or len(midis) != 1 or len(banks) != 1:
        raise RuntimeError(f"VGMTrans failed for {source.name}:\n{log[-6000:]}")
    bank = banks[0].read_bytes()
    if bank[:4] != b"RIFF" or bank[8:12] != b"sfbk":
        raise ValueError(f"Invalid SoundFont for {source.name}")
    if int.from_bytes(bank[4:8], "little") + 8 != len(bank):
        raise ValueError(f"Truncated SoundFont for {source.name}")
    return midis[0], banks[0], log


def run(args):
    output = args.output.resolve()
    converter = args.vgmtrans.resolve()
    if output.exists():
        raise ValueError("output already exists; choose a new directory")
    if not converter.is_file() or not os.access(converter, os.X_OK):
        raise ValueError("--vgmtrans must point to an executable vgmtrans-shell")
    labels = json.loads(args.labels.read_text()) if args.labels else {}
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".midi-export-", dir=output.parent) as temp:
        stage = Path(temp) / "export"
        stage.mkdir()
        spc_dir = stage / "source-spc"
        export(args.rom, spc_dir, music_tracks(normalized_rom(args.rom)), 100)
        manifest = json.loads((spc_dir / "manifest.json").read_text())
        for name in ("original-midi", "remaster-midi", "soundfonts", "track-info"):
            (stage / name).mkdir()
        manifest["converter"] = {
            "project": "https://github.com/vgmtrans/vgmtrans",
            "revision": args.converter_revision,
            "executable_sha256": digest(converter),
            "command": "collection export 0 output",
        }
        if args.labels:
            (stage / "instrument-labels.json").write_text(json.dumps(labels, indent=2) + "\n")
        for index, track in enumerate(manifest["tracks"]):
            stem = f"{track.get('table_index', index) + 1:02d} - {track['name']}"
            stem = re.sub(r'[^\w .()-]', "_", stem)
            raw, bank, log = convert(converter, spc_dir / track["spc_file"],
                                     Path(temp) / f"convert-{index}")
            original = stage / "original-midi" / (stem + ".mid")
            soundfont = stage / "soundfonts" / (stem + ".sf2")
            remaster = stage / "remaster-midi" / (stem + ".mid")
            shutil.copyfile(raw, original)
            shutil.copyfile(bank, soundfont)
            report = prepare(original, remaster, labels.get(track["id"]))
            report["source"] = str(original.relative_to(stage))
            report["song"] = track["name"]
            info = stage / "track-info" / (stem + ".json")
            info.write_text(json.dumps(report, indent=2) + "\n")
            (stage / "track-info" / (stem + ".log")).write_text(log)
            track["files"] = {str(path.relative_to(stage)): digest(path)
                              for path in (original, remaster, soundfont, info)}
            track["parts"] = len(report["parts"])
            track["notes"] = report["note_count"]
            print(f"{stem}: {track['parts']} parts, {track['notes']} notes", flush=True)
        (stage / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        (stage / "README.txt").write_text(
            "ACTRAISER (USA) - MIDI REMASTER WORKSPACE\n\n"
            "Start with remaster-midi/. Each file separates the original voices by "
            "instrument, retains notes/timing/controllers, and removes bank/program "
            "changes. Assign each track to its own virtual instrument in Studio One. "
            "Tracks can share a MIDI channel number: keep their instrument destinations "
            "separate. The original instrument numbers are not General MIDI patches.\n\n"
            "Import into Studio One: drag a MIDI file onto the main toolbar to open "
            "it as a new Song. If importing into an existing Song, also drag the MIDI "
            "from the Files browser onto the Tempo Track to import its tempo map. "
            "Save the result as a Studio One Song before editing.\n"
            "Reference: https://support.presonus.com/hc/en-us/articles/360004944692-Studio-One-MIDI-FAQ\n\n"
            "original-midi/ contains untouched VGMTrans conversions. Use the matching "
            "soundfonts/*.sf2 in an SF2-capable instrument for reference sounds. "
            "SNES effects/envelopes and the converted SF2 playback are approximate. "
            "New instruments may interpret volume, modulation, reverb and pitch-bend "
            "controls differently. Percussion pitches are source mappings, not GM drum "
            "notes; remap them to your chosen drum instrument.\n\n"
            "Track names include original voice/channel and bank/program identifiers. "
            "Any supplied timbre labels are identifications of the sampled sound, "
            "not instrument names stored in the ROM. track-info/ lists part mappings. "
            "source-spc/ contains source snapshots; MIDI extraction starts from the "
            "beginning of the sequence, not the snapshot's playback position. "
            "The 21 musical song-table entries are included; entry 21 (one-based) "
            "is silence and is omitted. Generic song titles retain the project's "
            "zero-based table identifiers.\n"
        )
        stage.rename(output)
    print(f"Exported {len(manifest['tracks'])} songs to {output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--rom", type=Path, default=ROOT / "ar.sfc")
    parser.add_argument("--vgmtrans", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--labels", type=Path)
    parser.add_argument("--converter-revision", default="unspecified")
    args = parser.parse_args()
    try:
        run(args)
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        parser.exit(1, f"error: {error}\n")


if __name__ == "__main__":
    main()
