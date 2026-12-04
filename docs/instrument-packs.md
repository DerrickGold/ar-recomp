# Make an instrument replacement pack

An instrument pack changes individual sounds in ActRaiser's original
soundtrack. The game still plays the notes and applies its own volume,
envelopes, pitch changes, and echo. A replacement follows the instrument
wherever the game uses it.

Start with one instrument. You need an audio editor that exports WAV files,
a text editor, Python 3 to package the files, and a current Builder to test
them. Instrument packs are authored as files; Workshop does not yet have a
dedicated instrument-pack editor.

## 1. Prepare a sample

Record or create a single note, then export it with these settings:

| Setting | Required value |
| --- | --- |
| File | RIFF WAV, `.wav` |
| Encoding | Signed 16-bit PCM |
| Channels | Mono |
| Sample rate | 8,000–96,000 Hz |
| File size | At most 4 MiB per WAV, including its headers |

For this example, use a piano note at **MIDI note 60**, middle C, often called
C4. Save it as `piano.wav`. The sample's pitch matters: the pack tells the game
which note the recording plays so it can tune it to the original instrument.

Trim silence before the attack. For a sustained sound, plan a loop through a
steady part of the recording. [Loop points](#loop-points) are described below.
Without a loop, a sample plays once and becomes silent at its end, even if the
game is still holding the note.

## 2. Create the pack files

Make this folder beside the packaging script you'll create in the next step:

```text
my-instruments/
  manifest.json
  pack.json
  samples/
    piano.wav
```

`manifest.json` describes the release. Replace the example name, author,
description, and license with your own details.

```json
{
  "name": "My piano",
  "version": "1.0.0",
  "author": "Your name",
  "description": "A new piano sound for the original soundtrack.",
  "license": "CC-BY-4.0"
}
```

`pack.json` connects your WAV to the original piano:

```json
{
  "format": 1,
  "type": "actraiser-instruments",
  "id": "example.my-piano",
  "game": "actraiser-recomp",
  "instruments": [
    {
      "sample": "piano",
      "file": "samples/piano.wav",
      "root_key": 60,
      "gain": 80
    }
  ]
}
```

Give `id` a unique value for your pack. It may contain lowercase letters,
digits, dots, underscores, and hyphens, must start with a letter or digit,
and may be at most 64 characters long.

`sample` is a name from the [supported targets](#supported-instruments).
The Builder uses that name to look up the original sound's identity and
tuning. `file` is the WAV's path inside the archive, using forward slashes.
`root_key` is the pitch of **your recording**, not a value to copy from the
original instrument catalog. `gain` is a percentage; 100 leaves the sample's
level unchanged.

To replace more instruments, add entries to `instruments` and put their WAVs
in `samples/`. Each target may appear once. A pack supports 1–64 entries.

## 3. Package it as `.o2r`

An `.o2r` is a ZIP archive. `manifest.json` and `pack.json` must sit at its
root, with no enclosing `my-instruments/` folder inside the ZIP.

Save this as `make-pack.py` beside `my-instruments/`:

```python
import json
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile

root = Path("my-instruments")
payload = json.loads((root / "pack.json").read_text(encoding="utf-8"))
members = ["manifest.json", "pack.json"]
members += [entry["file"] for entry in payload["instruments"]]
members += [
    name for name in ("README.md", "LICENSE.txt", "icon.png")
    if (root / name).is_file()
]

with ZipFile("my-instruments-1.0.0.o2r", "w", ZIP_DEFLATED) as archive:
    for name in sorted(set(members)):
        archive.write(root / name, name)
```

Run it from that directory:

```sh
python3 make-pack.py
```

On Windows, use `py -3 make-pack.py` if `python3` is unavailable.

The script includes the descriptors, referenced WAVs, and any of the three
optional files shown. Other supported root extras are `LICENSE` and
`LICENSE.md`; add them to the script's optional list if you use them. Leave
audio-editor projects and unreferenced files outside the archive. The Builder
rejects unexpected files.

## 4. Install and listen

1. Close the game. Drop `my-instruments-1.0.0.o2r` onto the Builder or install
   it through **Manage Mods**.
2. Enable it. Only **one instrument pack** can be active at a time; resolve
   any competing pack choice in Manage Mods.
3. Launch the game and enable **Enhanced music** under Audio.
4. Listen in a song that uses the instrument you replaced. Compare with
   Enhanced music off, then turn it back on.

Full-track music replacements take priority. For testing, disable music packs
and any legacy recording replacement for the song so you can hear the original
soundtrack using your new instrument.

The game loads the samples when it starts. After changing a WAV or descriptor,
repackage and reinstall the archive, then restart the game. Check several
passages, including quiet notes, loud chords, and long held notes.

For a revised release, update the version and output filename. Uninstall the
old copy before installing a revision with the same ID. Use a new unique ID
if you want both releases installed side by side. Keep your source WAVs and
pack folder for future edits, and include sample credits and a license when
sharing the `.o2r`.

## Supported instruments

Use these exact names in `sample`. They cover the 25 instrument and percussion
targets in the current catalog.

| Family | Names |
| --- | --- |
| Keyboards | `piano`, `organ` |
| Strings and bass | `string-ensemble`, `pizzicato-strings`, `harp`, `slap-bass` |
| Brass | `trumpet`, `trombone`, `french-horn`, `tuba` |
| Woodwinds | `flute`, `oboe`, `english-horn` |
| Synths | `pulse-synth`, `sine-synth`, `synth-4`, `square-synth`, `triangle-square-synth`, `sine-like-synth` |
| Percussion and hits | `timpani`, `xylophone`, `orchestra-hit`, `crash-cymbal`, `kick-drum`, `snare-drum` |

Effect-only targets are not accepted. The
[catalog source](https://github.com/DerrickGold/ar-recomp/blob/main/installer/internal/builder/assets/instruments.json)
also records the original samples' tuning and other reference measurements.

## Tuning and sample options

| Field | Meaning |
| --- | --- |
| `sample` | Required. One supported instrument name. |
| `file` | Required. Relative archive path to a `.wav` file. |
| `root_key` | The recording's MIDI pitch, from 0 to 127. Fractional values allow fine tuning. Set it for pitched sounds. Omitting it uses the original playback-rate relationship; the game does not detect your sample's pitch. |
| `loop_start`, `loop_end` | Optional sample-frame positions. Supply both or omit both. The end must follow the start and fit within the WAV's audio frames. |
| `gain` | Optional percentage from 0 to 400. Default 100. High values can clip. |
| `scope` | Default `music`. `sfx` selects sound-effect voices, and `all` covers both. Every choice still requires a supported instrument target. |
| `interpolation` | Default `cubic`. `gaussian` uses the alternative smoothing filter. |

### Loop points

Loop points count **audio frames**, not bytes or milliseconds. Mono audio has
one sample per frame. At 44,100 Hz, one second contains 44,100 frames.
`loop_start` is inclusive and `loop_end` is exclusive. The attack before the
loop plays once, then the loop repeats until the game's note envelope stops
the sound.

For a WAV with at least 44,100 frames, these fields loop from half a second
to one second:

```json
{
  "loop_start": 22050,
  "loop_end": 44100
}
```

Add those fields to the instrument entry in `pack.json`. Use positions from
the **exported** WAV; changing its sample rate changes the frame counts.
Loop markers stored by an audio editor inside the WAV are not read by the
pack format. Choose a smooth join to avoid a click on each repeat.

## Optional command-line validation

If you have the `actraiser-builder` helper available, inspect the archive
before sharing it:

```sh
actraiser-builder mods inspect --json my-instruments-1.0.0.o2r
actraiser-builder mods install --output-dir /path/to/your/game --json my-instruments-1.0.0.o2r
```

The first command validates descriptors, target names, archive members, and
WAV encoding without installing anything. The second installs it in the
selected game folder. Loop bounds still need to fit the actual sample at
runtime, so a successful inspection does not replace listening in the game.

From a source checkout, you can build the helper with:

```sh
go -C installer build -o build/actraiser-builder ./cmd/actraiser-builder
```

Use `./installer/build/actraiser-builder` in place of `actraiser-builder` in
the commands above. See [Builder development](../installer/README.md) for
source-build requirements.

## Troubleshooting

| Symptom | What to check |
| --- | --- |
| Pack is rejected | Ensure both JSON files are at the ZIP root, `type` is `actraiser-instruments`, and every WAV path matches an archive member. Remove hidden files and editor projects from the archive. |
| Unsupported instrument | Use an exact name from the table. Effect-only names and duplicate targets are rejected. |
| Invalid WAV | Export mono, signed 16-bit PCM at 8–96 kHz. Stereo, floating-point, compressed audio, and files over 4 MiB are unsupported. |
| Original sound is still playing | Enable the pack and Enhanced music, restart the game, and test a passage that uses its target. Disable a competing full-track recording. |
| Note stops too soon | A sample without explicit loop points plays once. Add a loop for a sustained instrument and check that both points fit the WAV. |
| Wrong pitch | Set `root_key` to your recording's actual MIDI note. Check for an octave mismatch in your audio editor's note labels. |
| Distortion or poor balance | Lower `gain` and check that the WAV itself is not clipped. The game adds its own volume envelope and effects. |
| Installed pack is silent or unchanged | Check the game log for `[instrument-manifest]` warnings, especially invalid loop bounds or unreadable WAVs. |
