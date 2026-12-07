#!/usr/bin/env python3
"""rom_census_report.py DIR [NAME...]: summarise a ROM census: the runner's --romwatch
files, one per replay (a game's census script makes them).

Each DIR/NAME.rw holds one row per DS frame of 8 little-endian words: bit p of the row is
4 KB page p of the 1 MB ROM, set when the ARM9 read any byte of it that frame. Reports:
  - pages read per replay, at 4/8/16/32 KB granularity, and their union and intersection;
  - the largest working set in any sliding window (1 s, 10 s, 60 s);
  - an LRU page cache simulated per replay and capacity: page loads after the cache first
    fills, and the most loads needed in any one frame (a hitch on real hardware).
"""
import glob
import os
import struct
import sys

WORDS = 8          # 1 MB / 4 KB pages / 32 bits
PAGES = WORDS * 32
GRAINS = (4, 8, 16, 32)          # KB
CAPACITIES = (128, 256, 384, 512, 768)  # KB
WINDOWS = (60, 600, 3600)        # frames


def load(path):
    data = open(path, 'rb').read()
    n = len(data) // (4 * WORDS)
    rows = []
    for f in range(n):
        words = struct.unpack_from('<%dI' % WORDS, data, f * 4 * WORDS)
        mask = 0
        for i, w in enumerate(words):
            mask |= w << (32 * i)
        rows.append(mask)
    return rows


def coarsen(mask, kb):
    """4 KB page mask -> mask of kb-sized pages."""
    step = kb // 4
    out = 0
    for p in range(0, PAGES, step):
        if (mask >> p) & ((1 << step) - 1):
            out |= 1 << (p // step)
    return out


def bits(mask):
    return bin(mask).count('1')


def window_max(rows, width):
    best = 0
    for start in range(0, max(1, len(rows) - width + 1), max(1, width // 4)):
        m = 0
        for r in rows[start:start + width]:
            m |= r
        best = max(best, bits(m))
    return best


def lru(rows, slots):
    """Loads after warm-up (the cache's first `slots` distinct pages are free: a level
    load can preload them) and the most loads in one frame after warm-up."""
    order = []  # most recent last
    loads = worst = 0
    warm = False
    for r in rows:
        frame_loads = 0
        p = 0
        m = r
        while m:
            if m & 1:
                if p in order:
                    order.remove(p)
                else:
                    if len(order) >= slots:
                        order.pop(0)
                        warm = True
                    if warm:
                        frame_loads += 1
                order.append(p)
            m >>= 1
            p += 1
        if len(order) >= slots:
            warm = True
        loads += frame_loads
        worst = max(worst, frame_loads)
    return loads, worst


def main():
    d = sys.argv[1]
    names = sys.argv[2:] or sorted(os.path.basename(f)[:-3] for f in glob.glob(os.path.join(d, '*.rw')))
    runs = {n: load(os.path.join(d, n + '.rw')) for n in names}
    print('ROM pages read (of 1024 KB), per replay:')
    print('%-8s %7s ' % ('replay', 'frames') + ' '.join('%9s' % ('%dK pages' % g) for g in GRAINS))
    union = {g: 0 for g in GRAINS}
    inter = {g: None for g in GRAINS}
    for n, rows in runs.items():
        total = 0
        for r in rows:
            total |= r
        cells = []
        for g in GRAINS:
            c = coarsen(total, g)
            union[g] |= c
            inter[g] = c if inter[g] is None else inter[g] & c
            cells.append('%4d KB' % (bits(c) * g))
        print('%-8s %7d ' % (n, len(rows)) + ' '.join('%9s' % x for x in cells))
    print('%-8s %7s ' % ('union', '') + ' '.join('%9s' % ('%4d KB' % (bits(union[g]) * g)) for g in GRAINS))
    print('%-8s %7s ' % ('in all', '') + ' '.join('%9s' % ('%4d KB' % (bits(inter[g] or 0) * g)) for g in GRAINS))

    print('\nLargest working set in a sliding window (8 KB pages, KB):')
    print('%-8s ' % 'replay' + ' '.join('%7s' % ('%ds' % (w // 60)) for w in WINDOWS))
    for n, rows in runs.items():
        r8 = [coarsen(r, 8) for r in rows]
        print('%-8s ' % n + ' '.join('%7d' % (window_max(r8, w) * 8) for w in WINDOWS))

    for g in (8, 32):
        print('\nLRU cache of %d KB pages: loads after warm-up / worst loads in one frame' % g)
        print('%-8s ' % 'replay' + ' '.join('%11s' % ('%d KB' % c) for c in CAPACITIES))
        for n, rows in runs.items():
            rg = [coarsen(r, g) for r in rows]
            cells = []
            for c in CAPACITIES:
                loads, worst = lru(rg, c // g)
                cells.append('%5d/%-3d' % (loads, worst))
            print('%-8s ' % n + ' '.join('%11s' % x for x in cells))


if __name__ == '__main__':
    main()
