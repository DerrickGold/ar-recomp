#!/usr/bin/env python3
"""Render full-size BG1 maps from the shared action-room export.

Input is tools/action_editor/action_bg_export.c's JSON (the same immutable
ActionRoomScene decoder used by the game). Requires Pillow. Output stays local:
it contains ROM-derived artwork. No game files or state are modified.

    python3 tools/investigate_room_maps.py room-assets.json output-directory

This is a static terrain/artwork view, not a gameplay/collision simulation:
BG2, sprites, color math, HDMA and camera effects are intentionally omitted.
Animation uses phase zero; all exported coordinates are native pixels.
"""

import argparse
import base64
import hashlib
import json
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


REGIONS = {
    1: "Fillmore", 2: "Bloodpool", 3: "Kasandora", 4: "Aitos",
    5: "Marahna", 6: "Northwall", 7: "Death Heim",
}


def render_bg1(data, room, blobs):
    """Mirror native_frame.js decodeLayer/nativeCharacterPixel at phase zero."""
    layer = room["bg"][0]
    chars = blobs[room["chars"]]
    extra = blobs[room["extraChars"]] if room["extraChars"] >= 0 else b""
    palette = blobs[room["palette"]]
    metatiles = blobs[layer["metatiles"]]
    tilemap = blobs[layer["map"]]
    width, height = layer["pagesWide"] * 256, layer["pagesHigh"] * 256
    attrs = data["bg1Attributes"] << 8
    if room.get("video") and room["video"][4] & 1:
        attrs |= 0x2000
    words = [
        (int.from_bytes(metatiles[i:i + 2], "big") & data["tileWordMask"]) | attrs
        for i in range(0, len(metatiles), 2)
    ]
    colors = []
    for i in range(0, len(palette), 2):
        color = int.from_bytes(palette[i:i + 2], "little")
        colors.append(tuple(((color >> s & 31) << 3) | (color >> s & 31) >> 2
                            for s in (0, 5, 10)) + (255,))
    cache = {}

    def character(word):
        if word in cache:
            return cache[word]
        tile = word & 0x3ff
        source = chars
        if tile * 32 + 32 > len(source):
            if not extra or not 0x200 <= tile < 0x300:
                raise ValueError(f"Missing character {tile:03x}")
            source, tile = extra, tile - 0x200
        pixels = []
        for y in range(8):
            for x in range(8):
                sx = 7 - x if word & 0x4000 else x
                sy = 7 - y if word & 0x8000 else y
                offset, bit = tile * 32 + sy * 2, 7 - sx
                value = sum(((source[offset + delta] >> bit) & 1) << plane
                            for plane, delta in enumerate((0, 1, 16, 17)))
                pixels.append(colors[((word >> 10) & 7) * 16 + value]
                              if value else (0, 0, 0, 0))
        result = Image.new("RGBA", (8, 8))
        result.putdata(pixels)
        cache[word] = result
        return result

    result = Image.new("RGBA", (width, height))
    for cy in range(height // 16):
        for cx in range(width // 16):
            page = (cy >> 4) * layer["pagesWide"] + (cx >> 4)
            tile_id = tilemap[page * 256 + (cy & 15) * 16 + (cx & 15)]
            for q in range(4):
                result.paste(character(words[tile_id * 4 + q]),
                             (cx * 16 + (q & 1) * 8, cy * 16 + (q >> 1) * 8))
    return result


def contact_sheet(records, output, title, columns=5, cell=(400, 246)):
    width = columns * cell[0] + 32
    rows = (len(records) + columns - 1) // columns
    sheet = Image.new("RGB", (width, rows * cell[1] + 96), "#101824")
    draw = ImageDraw.Draw(sheet)
    font = ImageFont.load_default(size=17)
    small = ImageFont.load_default(size=13)
    draw.text((18, 14), title, fill="#eef4ff", font=font)
    draw.text((18, 42), "Original US BG1 terrain | room-local coordinates | each thumbnail independently fitted",
              fill="#a9b9d0", font=small)
    for index, record in enumerate(records):
        x, y = 16 + (index % columns) * cell[0], 78 + (index // columns) * cell[1]
        label = f"{record['id']} {record['region']}"
        if record["section"]:
            label += f" ({record['section']})"
        draw.text((x + 6, y), label, fill="#edf5ff", font=small)
        draw.text((x + 6, y + 18), f"{record['width']} x {record['height']} px",
                  fill="#a0b4cc", font=small)
        preview = Image.open(output / record["path"])
        preview.thumbnail((cell[0] - 16, cell[1] - 54), Image.Resampling.NEAREST)
        sheet.paste(preview, (x + 6, y + 40), preview)
        draw.rectangle((x, y - 4, x + cell[0] - 8, y + cell[1] - 10), outline="#334256")
    return sheet


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("assets", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    data = json.loads(args.assets.read_text())
    if data.get("schema") != "actraiser-action-bg-v5":
        parser.error("expected shared action exporter schema actraiser-action-bg-v5")
    blobs = [base64.b64decode(blob) for blob in data["blobs"]]
    maps = args.output / "maps"
    maps.mkdir(parents=True, exist_ok=True)
    records = []
    for room in data["rooms"]:
        group, number = room["group"], room["map"]
        suffix = f"-{room['section']}" if room["section"] else ""
        stem = f"{group:02x}{number:02x}{suffix}"
        image = render_bg1(data, room, blobs)
        image.save(maps / f"{stem}.png")
        layer = room["bg"][0]
        records.append({
            "id": f"{group:02X}:{number:02X}", "group": group, "map": number,
            "region": REGIONS[group], "section": room["section"],
            "width": image.width, "height": image.height,
            "path": f"maps/{stem}.png",
            "map_sha256": hashlib.sha256(blobs[layer["map"]]).hexdigest(),
            "metatiles_sha256": hashlib.sha256(blobs[layer["metatiles"]]).hexdigest(),
            "pixels_sha256": hashlib.sha256(image.tobytes()).hexdigest(),
        })
    metadata = {
        "source": str(args.assets), "terrain": "US", "native_pixel_scale": 1,
        "notes": "BG1 only, transparent color zero, static animation phase zero; no actors or BG2.",
        "rooms": records,
    }
    (args.output / "rooms.json").write_text(json.dumps(metadata, indent=2) + "\n")
    contact_sheet(records, args.output, "ActRaiser room terrain overview").save(
        args.output / "contact-sheet.png")
    for group, name in REGIONS.items():
        subset = [r for r in records if r["group"] == group]
        contact_sheet(subset, args.output, f"{name} - extracted room terrain",
                      columns=1, cell=(1800, 400)).save(args.output / f"contact-{group:02x}.png")
    print(f"Rendered {len(records)} scenery selections at native resolution to {maps}")


if __name__ == "__main__":
    main()
