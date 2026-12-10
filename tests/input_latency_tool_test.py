"""Match input presses to the exact native tick and its first host present."""

from pathlib import Path
import os
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from analyze_input_latency import Row, analyze, read_trace
from run_input_latency_probe import run_case


TRACE = """kind,time_ns,event_ns,tick,inputs,changed,interpolation,map_group,map_number
tick,1000000,0,1,0,0,0,0,0
keyboard,4000000,3000000,0,2,2,0,0,0
tick,8000000,0,2,2,0,0,0,0
sync,18000000,0,2,0,0,0,1,1
sync,30000000,0,2,0,0,0,1,1
keyboard,50000000,49000000,0,0,2,0,0,0
tick,55000000,0,3,0,0,0,0,0
gamepad,60000000,58000000,0,2,2,0,0,0
gamepad,64000000,63000000,0,0,2,0,0,0
tick,70000000,0,4,0,0,0,0,0
gamepad,80000000,75000000,0,2,2,0,0,0
stream,115000000,0,5,0,0,1,1,1
tick,90000000,0,5,2,0,0,0,0
gamepad,120000000,119000000,0,0,2,0,0,0
tick,125000000,0,6,0,0,0,0,0
keyboard,140000000,139000000,0,2,2,0,0,0
tick,150000000,0,7,2,0,0,0,0
tick,166000000,0,8,2,0,0,0,0
stream,175000000,0,8,0,0,0,1,1
"""


class InputLatencyTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / "input.csv"
        self.path.write_text(TRACE, encoding="utf-8")

    def test_joins_first_present_and_counts_missed_presses_and_skipped_ticks(self):
        counts, samples = analyze(read_trace(self.path), "Y")
        self.assertEqual(samples, {
            ("keyboard", "sync", False): [(1_000_000, 4_000_000, 10_000_000, 15_000_000)],
            ("gamepad", "stream", True): [(5_000_000, 10_000_000, 25_000_000, 40_000_000)],
        })
        self.assertEqual(counts["keyboard", "no_present"], 1)
        self.assertEqual(counts["gamepad", "no_tick"], 1)
        self.assertEqual(counts["gamepad", "presses"], 2)

    def test_sample_requirement_is_device_specific(self):
        result = subprocess.run(
            [sys.executable, str(ROOT / "tools/analyze_input_latency.py"), str(self.path),
             "--device", "gamepad", "--min-samples", "2"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 1)
        self.assertIn("40.00 ms", result.stdout)
        self.assertNotIn("keyboard", result.stdout)
        self.assertIn("Only 1 matched presents", result.stderr)

    def test_matches_short_press_consumed_after_release(self):
        rows = [
            Row("keyboard", 2_000_000, 1_000_000, 0, 2, 2, 0, 0, 0),
            Row("keyboard", 7_000_000, 6_000_000, 0, 0, 2, 0, 0, 0),
            Row("tick", 10_000_000, 0, 1, 2, 0, 0, 0, 0),
            Row("stream", 20_000_000, 0, 1, 0, 0, 0, 1, 2),
        ]
        counts, samples = analyze(rows, "Y", "keyboard", 0x0102)
        self.assertEqual(counts["keyboard", "ticks"], 1)
        self.assertEqual(samples["keyboard", "stream", False],
                         [(1_000_000, 8_000_000, 10_000_000, 19_000_000)])

    def test_start_tick_excludes_live_input_before_the_probe(self):
        counts, samples = analyze(read_trace(self.path), "Y", "keyboard", start_tick=3)
        self.assertEqual(counts["keyboard", "presses"], 1)
        self.assertEqual(counts["keyboard", "ticks"], 1)
        self.assertEqual(counts["keyboard", "no_present"], 1)
        self.assertFalse(samples)

    def test_minimum_requires_the_requested_room_and_path(self):
        result = subprocess.run(
            [sys.executable, str(ROOT / "tools/analyze_input_latency.py"), str(self.path),
             "--room", "0101", "--require-path", "stream", "--require-interpolation", "off"],
            capture_output=True, text=True)
        self.assertEqual(result.returncode, 1)
        self.assertIn("Only 0 matched presents", result.stderr)
        _, samples = analyze(read_trace(self.path), "Y", room=0x0102)
        self.assertFalse(samples)

    def test_refuses_an_unpublished_trace(self):
        partial = self.path.with_name("input.csv.123.0.partial")
        self.path.rename(partial)
        for path in (partial, self.path):
            with self.assertRaisesRegex(ValueError, "recording or incomplete"):
                read_trace(path)

    def test_live_probe_disables_audio_in_its_settings(self):
        directory = self.path.parent / "probe"
        with patch.dict(os.environ, {"AR_ENABLE_AUDIO": "1"}), \
                patch("run_input_latency_probe.subprocess.run") as run:
            run_case(Path("ActRaiserRecomp"), Path("ar.sfc"), directory, "flat", "limit60",
                     pacing_trace=True, gpu_frames="1", gpu_backend="direct3d12", hold_ms=5, min_samples=1)
        settings = (directory / "settings.ini").read_text()
        self.assertIn("audio_enabled = Off\n", settings)
        self.assertIn("refresh_mode = Limit\nframe_limit_fps = 60\n", settings)
        self.assertIn("gpu_frames_in_flight = 1\n", settings)
        self.assertIn("gpu_backend = Direct3D 12\n", settings)
        self.assertNotIn("AR_ENABLE_AUDIO", run.call_args_list[0].kwargs["env"])
        self.assertEqual(run.call_args_list[0].kwargs["env"]["AR_INPUT_LATENCY_PROBE_HOLD_MS"], "5")
        self.assertEqual(run.call_args_list[1].args[0][-2:], ["--min-samples", "1"])
        self.assertEqual(run.call_args_list[0].kwargs["env"]["AR_FRAME_SYNC_TRACE"],
                         str(directory / "pacing.csv"))


if __name__ == "__main__":
    unittest.main()
