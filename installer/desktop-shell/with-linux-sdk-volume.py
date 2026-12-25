#!/usr/bin/env python3
"""Serialize SDK image use and recover mounts abandoned by interrupted builds."""

import argparse
import fcntl
import os
from pathlib import Path
import plistlib
import signal
import stat
import subprocess
import sys


def log(message):
    try:
        print(message, file=sys.stderr, flush=True)
    except BrokenPipeError:
        pass


def remove_mountpoint(point):
    path = Path(point)
    if (not path.is_symlink() and path.parent.resolve() == Path('/tmp').resolve()
            and path.name.startswith('actraiser-linux-sdk.')):
        try:
            path.rmdir()
        except FileNotFoundError:
            pass


def recover(cache):
    image = cache / 'linux-sdk.sparseimage'
    legacy = cache / 'linux-sdk.lock'
    if image.is_symlink() or legacy.is_symlink():
        raise ValueError('Refusing a symlinked Linux SDK image or legacy lock')
    if legacy.exists():
        if not legacy.is_dir() or any(legacy.iterdir()):
            raise ValueError(f'Refusing to remove unexpected legacy SDK lock contents: {legacy}')
        processes = subprocess.check_output(['ps', '-axo', 'command='], text=True)
        if any('with-linux-sdk-volume.sh' in line for line in processes.splitlines()):
            raise ValueError('An older SDK mount helper is still running; wait for it to finish')
    data = subprocess.check_output(['hdiutil', 'info', '-plist'])
    for attached in plistlib.loads(data).get('images', []):
        if Path(attached.get('image-path', '')).resolve() != image:
            continue
        entities = attached.get('system-entities', [])
        devices = [entry['dev-entry'] for entry in entities if entry.get('dev-entry')]
        if not devices:
            raise ValueError(f'Cannot identify the abandoned SDK image device: {image}')
        log(f'Recovering abandoned Linux SDK mount: {image}')
        subprocess.run(['hdiutil', 'detach', devices[0]], check=True)
        for entry in entities:
            if entry.get('mount-point'):
                remove_mountpoint(entry['mount-point'])
    if legacy.exists():
        legacy.rmdir()
        log(f'Removed stale Linux SDK lock: {legacy}')


def run_command(cache, command, fd):
    script = Path(__file__).with_name('linux-sdk-volume.sh')
    process = subprocess.Popen(['/bin/sh', str(script), str(cache), *command], pass_fds=(fd,))

    def forward(number, _frame):
        try:
            process.send_signal(number)
        except ProcessLookupError:
            pass

    previous = {number: signal.signal(number, forward)
                for number in (signal.SIGHUP, signal.SIGINT, signal.SIGTERM)}
    try:
        result = process.wait()
        return result if result >= 0 else 128 - result
    finally:
        for number, handler in previous.items():
            signal.signal(number, handler)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cleanup-only', action='store_true')
    parser.add_argument('cache', type=Path)
    parser.add_argument('command', nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if not args.cleanup_only and not args.command:
        parser.error('a packaging command is required')
    cache = args.cache.resolve()
    if args.cleanup_only and not cache.exists():
        return 0
    cache.mkdir(parents=True, exist_ok=True)
    fd = os.open(cache / 'linux-sdk.mount.lock', os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600)
    with os.fdopen(fd, 'r+') as lock:
        if not stat.S_ISREG(os.fstat(fd).st_mode):
            raise ValueError('Linux SDK mount guard must be a regular file')
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            if args.cleanup_only:
                log('Linux SDK is active on this host; leaving its mount in place')
                return 0
            log('Waiting for the active Linux SDK build on this host…')
            fcntl.flock(lock, fcntl.LOCK_EX)
        recover(cache)
        return 0 if args.cleanup_only else run_command(cache, args.command, fd)


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f'Linux SDK mount: {error}')
