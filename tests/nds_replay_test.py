"""Check the DS replay tool's runner contract without a ROM or emulator."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "platforms/nds"))
import verify


class NdsReplayTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.rom_files = self.root / "game"
        self.rom_files.mkdir()
        (self.rom_files / "pages.bin").write_bytes(b"overlays")
        (self.rom_files / "rom.sfc").write_bytes(b"bundled")
        self.rom = self.root / "local.sfc"
        self.rom.write_bytes(b"local")
        self.args = SimpleNamespace(output=self.root, fixtures=self.root / "fixtures",
                                    external_rom=None, fixture_rom=None,
                                    ndstool="ndstool", melonds="melonds-stock")
        route = self.args.fixtures / "action"
        route.mkdir(parents=True)
        (route / "replay.rec").write_bytes(b"inputs")
        self.symbols = dict(g_snesds_debug=0x2000100, g_ram=0x2100000,
                            g_snesds_code_cache=0x2000200, g_snesds_apu7_stalls=0x2000300,
                            g_snesds_vblank_overruns=0x2000400)

    def run_to_runner(self):
        # Reject a non-retail run after packaging to exercise failure cleanup.
        def run(command, **kwargs):
            if command[0] == "ndstool":
                nitro = command[command.index("-d") + 1]
                self.assertEqual((nitro / "pages.bin").read_bytes(), b"overlays")
                self.assertEqual((nitro / "replay.rec").read_bytes(), b"inputs")
                self.assertEqual((nitro / "checkpoint.bin").read_bytes(), struct.pack("<I", 2000))
                self.cartridge = command[command.index("-c") + 1]
                self.cartridge.touch()
                rom = nitro / "rom.sfc"
                self.packed = rom.read_bytes() if rom.exists() else None
            else:
                self.assertEqual(command[0], "melonds-stock")
                self.assertTrue(self.cartridge.is_file())
                self.assertEqual(command[command.index("--ram") + 1], "0")
                self.assertIn("--no-jit", command)
                self.assertIn("0x2000104=2000", command)
                self.assertIn("0x2000400=0", command)
                self.assertNotIn("--checkpoint", command)
                self.assertNotIn("--audio-stats", command)
                self.sd = None
                if "--sd-folder" in command:
                    folder = command[command.index("--sd-folder") + 1]
                    self.sd = (folder / "actraiser.sfc").read_bytes()
                kwargs["stdout"].write("main RAM 32 MB (mask 01FFFFFF), JIT off\n")
            return subprocess.CompletedProcess(command, 0)

        with patch.object(verify.subprocess, "run", side_effect=run), self.assertRaisesRegex(
                RuntimeError, "4 MiB mode"):
            verify.verify(self.args, "action-2000", self.symbols, "arm9", "arm7", self.rom_files)
        self.assertFalse(self.cartridge.parent.exists())
        self.assertEqual((self.rom_files / "rom.sfc").read_bytes(), b"bundled")

    def test_bundled_rom(self):
        self.run_to_runner()
        self.assertEqual((self.packed, self.sd), (b"bundled", None))

    def test_temporary_fixture(self):
        self.args.fixture_rom = self.rom
        self.run_to_runner()
        self.assertEqual((self.packed, self.sd), (b"local", None))

    def test_dldi_never_packs_a_rom(self):
        self.args.external_rom = self.rom
        self.run_to_runner()
        self.assertEqual((self.packed, self.sd), (None, b"local"))


if __name__ == "__main__":
    unittest.main()
