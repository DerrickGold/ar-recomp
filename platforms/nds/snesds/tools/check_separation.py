#!/usr/bin/env python3
"""check_separation.py: prove snes-ds stays game-neutral (PLAN.md, "snes-ds", rules 1-2).

Usage: check_separation.py SNESDS_ROOT SNESDS_OBJS GAME_OBJS RUNTIME_OBJS NAME_REGEX
  SNESDS_ROOT   the snesds/ folder (its sources are searched for NAME_REGEX)
  SNESDS_OBJS   folder of snes-ds's compiled ARM9 objects
  GAME_OBJS     folder(s) of the game's objects, ':'-separated (searched recursively)
  RUNTIME_OBJS  the part of GAME_OBJS that is the snesrecomp-go runtime (allowed)
  NAME_REGEX    the game's names (e.g. 'MyGame|mygame'), never allowed in snes-ds sources

Fails (exit 1) when a snes-ds source names the game, or a snes-ds object needs a symbol that
only the game defines. Symbols the game supplies through the descriptor are passed by
pointer, so they never show up as undefined references.
"""
import pathlib
import re
import subprocess
import sys

NM = 'arm-none-eabi-nm'


def symbols(objs):
    undefined, defined = set(), set()
    for chunk in range(0, len(objs), 200):
        out = subprocess.run([NM, '-A', *map(str, objs[chunk:chunk + 200])],
                             capture_output=True, text=True).stdout
        for line in out.splitlines():
            parts = line.split()
            if len(parts) >= 2 and parts[-2] == 'U':
                undefined.add(parts[-1])
            elif len(parts) >= 3 and parts[-2].isupper():
                defined.add(parts[-1])
    return undefined, defined


def main():
    root, ds_objs, game_dirs, runtime, names = sys.argv[1:6]
    root = pathlib.Path(root)
    bad = 0
    pattern = re.compile(names)
    for path in sorted(root.rglob('*')):
        if not path.is_file() or 'hello' in path.parts or path.suffix in ('.nds', '.o', '.elf'):
            continue
        try:
            text = path.read_text()
        except (UnicodeDecodeError, OSError):
            continue
        for n, line in enumerate(text.splitlines(), 1):
            if pattern.search(line):
                print(f'game name: {path.relative_to(root.parent)}:{n}: {line.strip()}')
                bad += 1
    ds_undef, ds_def = symbols(sorted(pathlib.Path(ds_objs).glob('*.o')))
    runtime = pathlib.Path(runtime).resolve()
    game = [o for d in game_dirs.split(':') for o in pathlib.Path(d).rglob('*.o')
            if runtime not in o.resolve().parents]
    _, game_def = symbols(game)
    for sym in sorted((ds_undef - ds_def) & game_def):
        print(f'game symbol used by snes-ds: {sym}')
        bad += 1
    print(f'snes-ds separation: {"OK" if not bad else f"{bad} problem(s)"} '
          f'({len(ds_undef)} undefined references checked against {len(game)} game objects)')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
