"""Run with a Python environment containing mido: python -m unittest discover
-s tests -p test_prepare_remaster_midi.py
"""

import importlib.util
from pathlib import Path
import unittest

import mido

TOOL = Path(__file__).resolve().parents[1] / "tools" / "prepare_remaster_midi.py"
spec = importlib.util.spec_from_file_location("prepare_remaster_midi", TOOL)
remaster = importlib.util.module_from_spec(spec)
spec.loader.exec_module(remaster)


class RemasterMIDITest(unittest.TestCase):
    def fixture(self):
        source = mido.MidiFile(type=1, ticks_per_beat=48)
        source.tracks.append(mido.MidiTrack([
            mido.MetaMessage("set_tempo", tempo=600000),
            mido.MetaMessage("set_tempo", tempo=500000, time=48),
            mido.MetaMessage("end_of_track", time=48),
        ]))
        source.tracks.append(mido.MidiTrack([
            mido.Message("control_change", channel=0, control=0, value=2),
            mido.Message("program_change", channel=0, program=12),
            mido.Message("control_change", channel=0, control=64, value=127),
            mido.Message("control_change", channel=0, control=101, value=0),
            mido.Message("control_change", channel=0, control=100, value=0),
            mido.Message("control_change", channel=0, control=6, value=12),
            mido.Message("note_on", channel=0, note=60, velocity=90, time=5),
            mido.Message("program_change", channel=0, program=13, time=5),
            mido.Message("note_on", channel=0, note=64, velocity=80, time=5),
            mido.Message("pitchwheel", channel=0, pitch=2000, time=5),
            mido.Message("note_off", channel=0, note=60, velocity=32, time=5),
            mido.Message("note_on", channel=0, note=64, velocity=0, time=5),
            mido.Message("control_change", channel=0, control=64, value=0, time=10),
            mido.MetaMessage("end_of_track", time=56),
        ]))
        return source

    def test_split_preserves_note_ownership_tempo_and_full_controls(self):
        source = self.fixture()
        output, mapping = remaster.prepare_midi(source)
        self.assertEqual(remaster.note_inventory(source), remaster.note_inventory(output))
        self.assertEqual(len(output.tracks), 3)
        self.assertEqual([part["program_zero_based"] for part in mapping["parts"]], [12, 13])
        for index, note in ((1, 60), (2, 64)):
            events = list(remaster.absolute_events(output.tracks[index]))
            self.assertEqual({msg.note for _, _, msg in events if msg.type in ("note_on", "note_off")}, {note})
            self.assertTrue(any(tick == 40 and msg.type == "control_change" and
                                msg.control == 64 and msg.value == 0 for tick, _, msg in events))
            self.assertTrue(any(tick == 20 and msg.type == "pitchwheel" for tick, _, msg in events))
            self.assertFalse(any(msg.type == "program_change" for _, _, msg in events))
            self.assertFalse(any(msg.type == "control_change" and msg.control in (0, 32)
                                 for _, _, msg in events))
            self.assertEqual([msg.control for _, _, msg in events if msg.type == "control_change"
                              and msg.control in (101, 100, 6)], [101, 100, 6])
        self.assertEqual([(tick, msg.tempo) for tick, _, msg in
                          remaster.absolute_events(output.tracks[0]) if msg.type == "set_tempo"],
                         [(0, 600000), (48, 500000)])

    def test_rejects_unmatched_note_off(self):
        source = self.fixture()
        source.tracks[1][10] = mido.Message("note_off", note=61, time=5)
        with self.assertRaisesRegex(ValueError, "Unmatched"):
            remaster.prepare_midi(source)

    def test_rejects_ambiguous_program_overlap(self):
        source = self.fixture()
        source.tracks[1][8] = mido.Message("note_on", note=60, velocity=80, time=5)
        with self.assertRaisesRegex(ValueError, "Ambiguous"):
            remaster.prepare_midi(source)

    def test_rejects_shared_channel_state_across_tracks(self):
        source = self.fixture()
        source.tracks.append(mido.MidiTrack([mido.Message("program_change", channel=0, program=2)]))
        with self.assertRaisesRegex(ValueError, "multiple source tracks"):
            remaster.prepare_midi(source)

    def test_instrument_labels_and_per_key_percussion_split(self):
        source = self.fixture()
        source.tracks[1][7] = mido.Message("program_change", channel=0, program=12, time=5)
        output, mapping = remaster.prepare_midi(source, {"2:0:12:60": "Kick", "2:0:12:64": "Snare"})
        self.assertEqual([part["instrument_label"] for part in mapping["parts"]], ["Kick", "Snare"])
        self.assertEqual([part["percussion_note"] for part in mapping["parts"]], [60, 64])
        self.assertEqual(remaster.note_inventory(source), remaster.note_inventory(output))
        self.assertIn("Kick", output.tracks[1][0].name)

    def test_omits_control_only_unused_voice_and_reports_it(self):
        source = self.fixture()
        source.tracks.append(mido.MidiTrack([mido.Message("control_change", channel=7, control=7, value=100)]))
        output, report = remaster.prepare_midi(source)
        self.assertEqual(len(output.tracks), 3)
        self.assertTrue(any("unused source track" in warning for warning in report["warnings"]))


if __name__ == "__main__":
    unittest.main()
