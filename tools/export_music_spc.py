#!/usr/bin/env python3
"""Export local ActRaiser (USA) music snapshots for sequence-aware converters.

Requires Python 3 and Go. This uses the project's existing audio-only SPC700
emulator in a temporary directory, without modifying the game or its Go package.
The snapshots contain the original sequences and samples; tools such as
VGMTrans can convert these to MIDI from the beginning of each sequence.

Example:
  python3 tools/export_music_spc.py --rom ar.sfc --output /tmp/actraiser-spc

The complete 22-entry ROM song table is read, excluding its silent entry 20.
Catalog names/IDs are retained, including title-theme for table entry 7.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
CATALOG = ROOT / "installer/internal/builder/assets/music.json"
ROM_SIZE = 1 << 20
ROM_CRC32 = 0xEAC3358D
SONG_TABLE_OFFSET = 0x147E5
SONG_TABLE_COUNT = 22
SILENT_SONG_INDEX = 20


CAPTURE_MAIN = r'''
package main

import (
    "encoding/binary"
    "encoding/json"
    "fmt"
    "os"
    "path/filepath"
    "strconv"
    "strings"
)

type captureTrack struct {
    ID string `json:"id"`
    Name string `json:"name"`
    Source string `json:"src"`
    Song byte `json:"preview_song"`
}

// Standard SPC v0.30 + text ID666. MMIO must be copied from live emulator
// fields: those registers are deliberately not ordinary RAM in this core.
func snapshot(a *apu, track captureTrack) ([]byte, error) {
    if a.control & 0x80 != 0 {
        return nil, fmt.Errorf("SPC IPL overlay remains enabled")
    }
    b := make([]byte, 0x10200)
    copy(b, "SNES-SPC700 Sound File Data v0.30")
    b[0x21], b[0x22], b[0x23], b[0x24] = 0x1a, 0x1a, 0x1a, 30
    binary.LittleEndian.PutUint16(b[0x25:], a.cpu.pc)
    b[0x27], b[0x28], b[0x29] = a.cpu.a, a.cpu.x, a.cpu.y
    b[0x2a], b[0x2b] = a.cpu.psw, a.cpu.sp
    copy(b[0x2e:0x4e], track.Name)
    copy(b[0x4e:0x6e], "ActRaiser (USA)")
    copy(b[0x6e:0x7e], "ActRaiserRecomp")
    copy(b[0x7e:0x9e], "Local ROM sequence export")
    copy(b[0xa9:0xac], "180")
    copy(b[0xac:0xb1], "10000")
    copy(b[0xb1:0xd1], "Yuzo Koshiro")
    copy(b[0x100:0x10100], a.ram[:])
    ram := b[0x100:0x10100]
    ram[0xf1], ram[0xf2] = a.control, a.dspAddr
    ram[0xf3] = a.dsp.read(a.dspAddr)
    copy(ram[0xf4:0xf8], a.inPorts[:])
    for i := range a.timers {
        ram[0xfa+i] = a.timers[i].target
        ram[0xfd+i] = a.timers[i].counter & 0x0f
    }
    copy(b[0x10100:0x10180], a.dsp.registers[:])
    // The boot overlay is disabled; no IPL ROM bytes are needed to resume.
    // SPC does not serialize internal DSP envelope or timer phase, so these
    // captures are intended for sequence extraction, not sample-exact resume.
    return b, nil
}

func run() error {
    rom, _, err := loadActRaiserROM(os.Args[1])
    if err != nil { return err }
    body, err := os.ReadFile(os.Args[2])
    if err != nil { return err }
    var tracks []captureTrack
    if err = json.Unmarshal(body, &tracks); err != nil { return err }
    captureMS, err := strconv.Atoi(os.Args[4])
    if err != nil { return err }
    base, nextBRR, err := prepareBaseAPU(rom)
    if err != nil { return err }
    for _, track := range tracks {
        source, parseErr := strconv.ParseUint(strings.ReplaceAll(track.Source, ":", ""), 16, 32)
        if parseErr != nil { return parseErr }
        a := base.clone()
        if _, err = applyImage(a, rom, uint32(source), true, nextBRR); err != nil {
            return fmt.Errorf("%s: %w", track.ID, err)
        }
        a.inPorts[0] = track.Song
        // Starting a bank clears the unused echo RAM before the first music
        // section is installed. That can take longer than 100ms, depending on
        // the bank size. Wait for the actual sequencer, not just command $04.
        started := false
        var discard []int16
        firstCycle := a.cpu.cycles
        for a.cpu.cycles - firstCycle < uint64(SampleRate * 32 * 2) {
            if err = a.step(&discard); err != nil { return err }
            discard = discard[:0]
            section := uint16(a.ram[0x40]) | uint16(a.ram[0x41]) << 8
            if section >= 0x1200 && section < 0x2400 &&
                (a.cpu.pc == bootIdle0 || a.cpu.pc == bootIdle1) {
                started = true
                break
            }
        }
        if !started { return fmt.Errorf("%s: music sequencer did not start", track.ID) }
        if err = a.runCycles(SampleRate * 32 * captureMS / 1000); err != nil { return err }
        if a.ram[0x04] != track.Song {
            return fmt.Errorf("%s: song command not active (command=%02x, out=%02x, PC=%04x); increase --capture-ms", track.ID, a.ram[0x04], a.outPorts[0], a.cpu.pc)
        }
        b, err := snapshot(a, track)
        if err != nil { return err }
        output := filepath.Join(os.Args[3], track.ID + ".spc")
        if err = os.WriteFile(output, b, 0600); err != nil { return err }
        fmt.Printf("%s\t%s\t%s\n", track.ID, track.Source, track.Name)
    }
    return nil
}

func main() {
    if err := run(); err != nil {
        fmt.Fprintln(os.Stderr, err)
        os.Exit(1)
    }
}
'''


def normalized_rom(path: Path) -> bytes:
    data = path.read_bytes()
    if len(data) == ROM_SIZE + 512:
        data = data[512:]
    if len(data) != ROM_SIZE or zlib.crc32(data) != ROM_CRC32:
        raise ValueError("expected the US ActRaiser ROM (CRC32 EAC3358D), optionally with a copier header")
    return data


def music_tracks(rom: bytes) -> list[dict]:
    catalog = json.loads(CATALOG.read_text())
    by_source = {entry["src"]: entry for entry in catalog}
    result = []
    seen_sources = set()
    for index in range(SONG_TABLE_COUNT):
        source = int.from_bytes(rom[SONG_TABLE_OFFSET + index * 3:
                                    SONG_TABLE_OFFSET + index * 3 + 3], "little")
        if index == SILENT_SONG_INDEX:
            if source != 0x06AB8F:
                raise ValueError("unexpected source for the silent song-table entry")
            continue
        address = f"{source >> 16:02X}:{source & 0xffff:04X}"
        entry = by_source.get(address, {})
        result.append({
            "id": entry.get("id", f"song-{index:02d}"),
            "name": entry.get("name", f"Track {index:02d}"),
            "src": address,
            "preview_song": entry.get("preview_song", 1),
            "table_index": index,
        })
        seen_sources.add(address)
    # Retain any future catalog entries found only in inline scene scripts.
    for entry in catalog:
        if entry["src"] not in seen_sources:
            result.append({key: entry[key] for key in ("id", "name", "src", "preview_song")})
            seen_sources.add(entry["src"])
    return result


def export(rom_path: Path, output: Path, tracks: list[dict], capture_ms: int) -> None:
    go = shutil.which("go")
    if not go:
        raise RuntimeError("Go is required to run the project's SPC700 emulator")
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="actraiser-spc-") as temporary:
        work = Path(temporary)
        sources = []
        for path in sorted((ROOT / "installer/internal/audio").glob("*.go")):
            if path.name.endswith("_test.go"):
                continue
            source = path.read_text()
            if "package audio" not in source:
                raise ValueError(f"unexpected Go package in {path}")
            destination = work / path.name
            destination.write_text(source.replace("package audio", "package main", 1))
            sources.append(str(destination))
        (work / "main.go").write_text(CAPTURE_MAIN)
        (work / "tracks.json").write_text(json.dumps(tracks))
        env = os.environ.copy()
        env["GOCACHE"] = str(work / "go-cache")
        env["GOTOOLCHAIN"] = "local"
        subprocess.run([go, "run", *sources, str(work / "main.go"),
                        str(rom_path.resolve()), str(work / "tracks.json"),
                        str(output.resolve()), str(capture_ms)],
                       cwd=work, env=env, check=True)
    for track in tracks:
        path = output / (track["id"] + ".spc")
        data = path.read_bytes()
        if len(data) != 0x10200 or data[:35] != b"SNES-SPC700 Sound File Data v0.30\x1a\x1a":
            raise ValueError(f"invalid SPC header/size: {path}")
        if not any(data[0x100 + 0x1200:0x100 + 0x2400]):
            raise ValueError(f"empty music sequence region: {path}")
        section = int.from_bytes(data[0x140:0x142], "little")
        if not 0x1200 <= section < 0x2400:
            raise ValueError(f"uninitialized music section pointer: {path}")
        track["spc_file"] = path.name
        track["spc_sha256"] = hashlib.sha256(data).hexdigest()
    manifest = {
        "game": "ActRaiser (USA)",
        "rom_sha256": hashlib.sha256(normalized_rom(rom_path)).hexdigest(),
        "capture_ms": capture_ms,
        "capture_timing": "milliseconds after native music sequencer initialization",
        "silent_table_entries_omitted": [SILENT_SONG_INDEX],
        "tracks": tracks,
    }
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--rom", type=Path, default=ROOT / "ar.sfc")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--track", action="append", default=[], help="catalog ID; repeat to select several tracks")
    parser.add_argument("--capture-ms", type=int, default=100,
                        help="advance after native sequencer starts (default: 100; extraction still starts at song beginning)")
    args = parser.parse_args()
    try:
        if not 1 <= args.capture_ms <= 1000:
            raise ValueError("--capture-ms must be between 1 and 1000")
        tracks = music_tracks(normalized_rom(args.rom))
        if args.track:
            unknown = set(args.track) - {track["id"] for track in tracks}
            if unknown:
                raise ValueError("unknown track IDs: " + ", ".join(sorted(unknown)))
            tracks = [track for track in tracks if track["id"] in args.track]
        export(args.rom, args.output, tracks, args.capture_ms)
        print(f"Exported {len(tracks)} SPC files to {args.output.resolve()}")
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"error: {error}\n")


if __name__ == "__main__":
    main()
