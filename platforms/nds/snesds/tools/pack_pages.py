#!/usr/bin/env python3
"""Pack linked native page images (pXXXX-sN.bin from code_pages.py link) into one
indexed NitroFS file that arm9/overlay.c reads with a seek instead of a name lookup.

Layout, little-endian u32: 'PGAR', slots, pages, 0, then {offset, size} for entry
page * slots + slot (size 0 = no image), then the images, each 4-byte aligned.
"""
import argparse
import re
import struct
from pathlib import Path

MAGIC = 0x52414750  # PGAR
NAME = re.compile(r"p([0-9a-f]{4})-s(\d+)\.bin")


def pack(pages_dir, output, align=4):
    images = {}
    for path in pages_dir.iterdir():
        match = NAME.fullmatch(path.name)
        if match:
            images[int(match[1], 16), int(match[2])] = path.read_bytes()
    if not images:
        raise SystemExit(f"No native pages found in {pages_dir}")
    if any(not data for data in images.values()):
        raise SystemExit(f"Empty native page image in {pages_dir}")
    pages = max(page for page, _ in images) + 1
    slots = max(slot for _, slot in images) + 1
    position = 16 + 8 * pages * slots
    index, placed = [], []
    for entry in range(pages * slots):
        data = images.get(divmod(entry, slots), b"")
        if data:
            position = -(-position // align) * align
            placed.append((position, data))
        index += [position if data else 0, len(data)]
        position += len(data)
    archive = bytearray(position)
    struct.pack_into("<4I", archive, 0, MAGIC, slots, pages, 0)
    struct.pack_into(f"<{len(index)}I", archive, 16, *index)
    for start, data in placed:
        archive[start:start + len(data)] = data
    output.write_bytes(archive)
    return len(images), pages, slots, len(archive)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("pages", type=Path, help="directory of pXXXX-sN.bin images")
    parser.add_argument("output", type=Path, help="archive to write, normally nitrofs/pages.bin")
    args = parser.parse_args()
    count, pages, slots, size = pack(args.pages, args.output)
    print(f"{args.output.name}: {count} images, {pages} pages x {slots} slots, {size} bytes")


if __name__ == "__main__":
    main()
