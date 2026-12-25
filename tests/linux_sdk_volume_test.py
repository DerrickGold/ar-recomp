#!/usr/bin/env python3
"""Exercise SDK mount recovery, live-owner protection and forced cancellation."""

import fcntl
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
HELPER = ROOT / 'installer/desktop-shell/with-linux-sdk-volume.py'
HDIUTIL = '''#!{python}
import json, os, pathlib, plistlib, sys
root = pathlib.Path(os.environ['SDK_TEST_DIR'])
state = root / 'attached.json'
args = sys.argv[1:]
with (root / 'events.jsonl').open('a') as events:
    events.write(json.dumps(args) + '\\n')
if args[0] == 'info':
    data = json.loads(state.read_text()) if state.exists() else None
    if '-plist' in args:
        images = [] if data is None else [dict(**{{'image-path': data['image']}},
            **{{'system-entities': [{{'dev-entry': '/dev/disk-test', 'mount-point': data['volume']}}]}})]
        plistlib.dump({{'images': images}}, sys.stdout.buffer)
    elif data:
        print('image-path      : ' + data['image'])
elif args[0] == 'attach':
    volume = args[args.index('-mountpoint') + 1]
    state.write_text(json.dumps(dict(image=args[1], volume=volume)))
    with (root / 'mounts.txt').open('a') as mounts:
        mounts.write(volume + '\\n')
elif args[0] == 'detach':
    if os.environ.get('SDK_TEST_DETACH_FAIL'):
        sys.exit('image is busy')
    state.unlink()
else:
    sys.exit('unexpected hdiutil operation')
'''


class LinuxSDKVolumeTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='linux-sdk-lock-test-')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.cache = self.root / 'cache with spaces'
        self.cache.mkdir()
        (self.cache / 'linux-sdk.sparseimage').touch()
        hdiutil = self.root / 'hdiutil'
        hdiutil.write_text(HDIUTIL.format(python=sys.executable))
        hdiutil.chmod(0o755)
        ps = self.root / 'ps'
        ps.write_text(f'#!{sys.executable}\nimport os\n'
                      'if os.environ.get("SDK_TEST_LEGACY_OWNER"): print("sh with-linux-sdk-volume.sh")\n')
        ps.chmod(0o755)
        self.environment = dict(os.environ, SDK_TEST_DIR=str(self.root),
                                PATH=str(self.root) + os.pathsep + os.environ['PATH'])
        self.addCleanup(self.remove_mounts)

    def remove_mounts(self):
        file = self.root / 'mounts.txt'
        if file.exists():
            for line in file.read_text().splitlines():
                path = Path(line)
                if path.exists():
                    path.rmdir()

    def command(self, cleanup=False):
        args = [sys.executable, str(HELPER)]
        if cleanup:
            return [*args, '--cleanup-only', str(self.cache)]
        return [*args, str(self.cache), sys.executable, '-c', 'pass']

    def run_helper(self, cleanup=False, **environment):
        return subprocess.run(self.command(cleanup), env=dict(self.environment, **environment),
                              capture_output=True, text=True, timeout=15)

    def start_build(self):
        ready = self.root / 'ready'
        command = self.command()[:-1] + [
            'from pathlib import Path; import time; '
            f'Path({str(ready)!r}).write_text("ready"); time.sleep(60)']
        process = subprocess.Popen(command, env=self.environment, start_new_session=True,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)

        def stop():
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGKILL)
            process.communicate()
        self.addCleanup(stop)
        deadline = time.monotonic() + 10
        while not ready.exists() and process.poll() is None and time.monotonic() < deadline:
            time.sleep(0.02)
        self.assertTrue(ready.exists(), 'SDK command did not start')
        return process

    def test_stale_directory_and_guard_file_are_recovered(self):
        legacy = self.cache / 'linux-sdk.lock'
        legacy.mkdir()
        (self.cache / 'linux-sdk.mount.lock').write_text('left by a dead build')
        result = self.run_helper()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(legacy.exists())
        self.assertFalse((self.root / 'attached.json').exists())
        self.assertTrue((self.cache / 'linux-sdk.sparseimage').exists())

    def test_cleanup_leaves_a_live_build_alone(self):
        process = self.start_build()
        state = (self.root / 'attached.json').read_text()
        result = self.run_helper(cleanup=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('active on this host', result.stderr)
        self.assertEqual((self.root / 'attached.json').read_text(), state)
        self.assertIsNone(process.poll())
        os.killpg(process.pid, signal.SIGTERM)
        process.communicate(timeout=10)
        self.assertFalse((self.root / 'attached.json').exists())

    def test_forced_kill_releases_guard_and_next_run_recovers_mount(self):
        process = self.start_build()
        os.killpg(process.pid, signal.SIGKILL)
        process.communicate(timeout=10)
        self.assertTrue((self.root / 'attached.json').exists())
        with (self.cache / 'linux-sdk.mount.lock').open() as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        result = self.run_helper()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('Recovering abandoned', result.stderr)
        self.assertFalse((self.root / 'attached.json').exists())

    def test_nonempty_legacy_lock_is_preserved(self):
        legacy = self.cache / 'linux-sdk.lock'
        legacy.mkdir()
        (legacy / 'keep.txt').write_text('unowned data')
        result = self.run_helper(cleanup=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertTrue((legacy / 'keep.txt').exists())

    def test_live_legacy_helper_is_preserved(self):
        legacy = self.cache / 'linux-sdk.lock'
        legacy.mkdir()
        result = self.run_helper(cleanup=True, SDK_TEST_LEGACY_OWNER='1')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('older SDK mount helper is still running', result.stderr)
        self.assertTrue(legacy.exists())
        self.assertFalse((self.root / 'events.jsonl').exists())

    def test_busy_image_is_not_force_detached(self):
        process = self.start_build()
        os.killpg(process.pid, signal.SIGKILL)
        process.communicate(timeout=10)
        result = self.run_helper(cleanup=True, SDK_TEST_DETACH_FAIL='1')
        self.assertNotEqual(result.returncode, 0)
        self.assertTrue((self.root / 'attached.json').exists())
        events = [json.loads(line) for line in (self.root / 'events.jsonl').read_text().splitlines()]
        self.assertFalse(any('-force' in event for event in events))


if __name__ == '__main__':
    unittest.main()
