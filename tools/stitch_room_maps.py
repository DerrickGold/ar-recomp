#!/usr/bin/env python3
"""Make annotated spatial experiments from investigate_room_maps.py outputs.

Requires Pillow. These are explicit layout hypotheses, not native world offsets.
No terrain pixels, game state, or production files are changed.
    python3 tools/stitch_room_maps.py runs/room-stitch-investigation
"""

import argparse
import html
import json
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


BG = "#101824"
WHITE = "#eef4ff"
MUTED = "#a9b9d0"
CYAN = "#60dfdb"
ORANGE = "#ffb76b"
RED = "#ff758b"


def font(size):
    return ImageFont.load_default(size=size)


def text(draw, xy, value, color=WHITE, size=18):
    draw.text(xy, value, fill=color, font=font(size))


def arrow(draw, start, end, color, width=3):
    draw.line((start, end), fill=color, width=width)
    x, y = end
    draw.polygon([(x, y), (x - 6, y - 10), (x + 6, y - 10)], fill=color)


def marahna(output):
    source = Image.open(output / "maps/0505.png").convert("RGBA")
    destination = Image.open(output / "maps/0506.png").convert("RGBA")
    other = Image.open(output / "maps/0507.png").convert("RGBA")
    assert destination.tobytes() == other.tobytes(), "Expected shared geometry"
    # Source is above the shared destination for inspection. The Y gap is a
    # diagram convention: spawn Y is a ground line, trigger Y is object center.
    # Only the horizontal alignment below is a constraint being tested.
    sheet = Image.new("RGB", (1360, 1760), BG)
    draw = ImageDraw.Draw(sheet)
    text(draw, (32, 24), "Marahna Act 2: one shared map, incompatible direct alignments", size=25)
    text(draw, (32, 62), "05:05 branches to 05:06 OR 05:07. Those destination IDs have identical terrain.", MUTED)
    text(draw, (32, 88), "Common scale: 1 image pixel = 2 native pixels. Vertical spacing is illustrative; X is measured.", MUTED, 16)
    scale = 0.5
    dx, dy = 70, 510
    # Align the left source exit center x=368 to destination spawn x=720.
    sx, sy = dx + 176, 160
    for image, x, y in [(source, sx, sy), (destination, dx, dy)]:
        resized = image.resize((image.width // 2, image.height // 2), Image.Resampling.NEAREST)
        sheet.paste(resized, (x, y), resized)
        draw.rectangle((x, y, x + resized.width, y + resized.height), outline="#60748a", width=2)
    text(draw, (sx, sy - 28), "05:05 / 768 x 512", size=19)
    text(draw, (dx, dy - 32), "05:06 and 05:07 / shared 2304 x 1792 terrain", size=19)
    a = (sx + round(368 * scale), sy + round(320 * scale))
    b = (sx + round(752 * scale), sy + round(320 * scale))
    c = (dx + round(720 * scale), dy + round(224 * scale))
    d = (dx + round(1584 * scale), dy + round(224 * scale))
    for point, color in [(a, CYAN), (b, ORANGE), (c, CYAN), (d, ORANGE)]:
        x, y = point
        draw.ellipse((x - 6, y - 6, x + 6, y + 6), fill=color)
    arrow(draw, a, c, CYAN)
    arrow(draw, b, (b[0], d[1]), ORANGE)
    draw.line(((b[0], d[1]), d), fill=RED, width=4)
    text(draw, (b[0] + 20, d[1] - 30), "480 px mismatch", RED, 19)
    text(draw, (a[0] - 85, a[1] - 34), "exit X ~368", CYAN, 16)
    text(draw, (b[0] + 12, b[1] - 34), "exit X ~752", ORANGE, 16)
    text(draw, (c[0] - 140, c[1] + 15), "start X=720", CYAN, 16)
    text(draw, (d[0] + 12, d[1] + 15), "start X=1584", ORANGE, 16)
    text(draw, (32, 1444), "The constraint", size=24)
    lines = [
        "Passable source trigger bands: X=[352,384) and X=[736,768), at Y=320..352.",
        "Destination start positions are 864 px apart; source exit centers are 384 px apart.",
        "Required destination X offsets: [-368,-336) for the left route; [-848,-816) for the right.",
        "Those intervals do not overlap. Moving the shared map cannot satisfy both original arrivals.",
        "This is a direct seam test, not proof that new connecting corridors are impossible.",
        "Keep the branch topology, then widen/rebuild the junction or deliberately change the arrivals.",
        "BG1 artwork only. Sprites, moving platforms, BG2, and display effects are omitted.",
    ]
    for index, line in enumerate(lines):
        text(draw, (32, 1484 + index * 30), line, MUTED, 18)
    sheet.save(output / "marahna-fork.png")

    # Also actually overlap the two full maps at each horizontal hypothesis.
    # Blend the common area to expose conflicting terrain rather than hide it.
    comparison = Image.new("RGB", (1500, 990), BG)
    cd = ImageDraw.Draw(comparison)
    text(cd, (24, 20), "Marahna: two attempted rigid placements", size=25)
    text(cd, (24, 59), "50% overlay exposes terrain conflicts. Y offset +96 is illustrative, not a verified physical seam.", MUTED, 17)
    for index, offset in enumerate((-352, -832)):
        minx = min(0, offset)
        maxx = max(source.width, offset + destination.width)
        size = (maxx - minx, 96 + destination.height)
        lower = Image.new("RGBA", size)
        lower.alpha_composite(destination, (offset - minx, 96))
        # Dim the destination only where the source rectangle overlaps.
        under = lower.crop((-minx, 0, -minx + source.width, source.height))
        mixed = Image.blend(under, source, 0.5)
        lower.paste(mixed, (-minx, 0))
        lower.thumbnail((710, 670), Image.Resampling.NEAREST)
        x, y = 20 + index * 750, 150
        comparison.paste(lower, (x, y), lower)
        text(cd, (x, 104), f"Align {'left' if index == 0 else 'right'} route: destination offset X={offset}", size=20)
        text(cd, (x, 130), "Other route is displaced 480 native pixels.", RED, 16)
    text(cd, (24, 850), "Both placements overlap solid scenery; neither is a playable combined level as drawn.", WHITE, 21)
    text(cd, (24, 888), "The shared destination is shown once per alternative, never as two sequential rooms.", MUTED, 18)
    comparison.save(output / "marahna-overlay-attempts.png")


def northwall(output):
    lower = Image.open(output / "maps/0606.png").convert("RGBA")
    upper = Image.open(output / "maps/0607.png").convert("RGBA")
    native = Image.new("RGBA", (1024, upper.height + lower.height))
    native.alpha_composite(upper, (0, 0))
    native.alpha_composite(lower, (0, upper.height))
    native.save(output / "northwall-trunk-native.png")
    sheet = Image.new("RGB", (1400, 1950), BG)
    draw = ImageDraw.Draw(sheet)
    text(draw, (30, 22), "Northwall Act 2: a plausible continuous trunk", size=27)
    text(draw, (30, 64), "Boundary-stack hypothesis: 06:07 above 06:06; both keep X=0. No terrain edits.", MUTED, 18)
    preview = native.resize((512, native.height // 2), Image.Resampling.NEAREST)
    sheet.paste(preview, (36, 120), preview)
    seam_y = 120 + upper.height // 2
    draw.line((24, seam_y, 570, seam_y), fill=ORANGE, width=3)
    text(draw, (570, seam_y - 24), "room boundary", ORANGE, 18)
    text(draw, (570, 145), "06:07  /  1024 x 1536", size=23)
    text(draw, (570, seam_y + 40), "06:06  /  1024 x 2048", size=23)
    text(draw, (570, 225), "The central trunk aligns at the same X.", size=20)
    text(draw, (570, 263), "Native exit: player Y crosses above zero.", MUTED, 18)
    text(draw, (570, 294), "Next-room start: (512, 1424), ground line.", MUTED, 18)
    text(draw, (570, 345), "The native start is 112 px above its map bottom.", MUTED, 18)
    text(draw, (570, 376), "A seamless crossing must preserve motion instead", MUTED, 18)
    text(draw, (570, 407), "of copying that ordinary respawn position.", MUTED, 18)
    text(draw, (570, 475), "This supports a prototype; it does not prove", WHITE, 20)
    text(draw, (570, 506), "collision, camera, and actors work across the join.", WHITE, 20)
    text(draw, (570, 568), "Outer branches and the palette change still", MUTED, 18)
    text(draw, (570, 599), "need visual treatment around the seam.", MUTED, 18)
    text(draw, (570, 1100), "Proposed map origins (native pixels):", size=20)
    text(draw, (570, 1140), "06:07 = (0, 0)", CYAN, 20)
    text(draw, (570, 1175), "06:06 = (0, 1536)", CYAN, 20)
    text(draw, (570, 1245), "BG1 only; 50% display scale.", MUTED, 18)
    sheet.save(output / "northwall-trunk.png")


def report(output):
    rooms = json.loads((output / "rooms.json").read_text())["rooms"]
    transitions = json.loads((output / "transitions.json").read_text())
    cards = []
    for room in rooms:
        label = f"{room['id']} {room['region']} {room['section']}"
        path = html.escape(room["path"], quote=True)
        cards.append(f'<a class="room" href="{path}"><img loading="lazy" src="{path}" '
                     f'alt="{html.escape(label)}"><b>{html.escape(label)}</b><br>'
                     f'{room["width"]} × {room["height"]}</a>')
    rows = []
    for edge in transitions["transitions"]:
        rows.append('<tr><td>' + html.escape(edge["source"] + ' → ' + edge["destination"])
                    + '</td><td>' + html.escape(edge["trigger_condition"])
                    + '</td><td>' + html.escape(str(edge["destination_spawn_ground"])) + '</td></tr>')
    body = '''<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ActRaiser: can the rooms join?</title><style>
*{box-sizing:border-box}body{margin:0;background:#101824;color:#eef4ff;font:17px/1.6 system-ui,sans-serif}
main{max-width:1160px;margin:auto;padding:36px 24px 80px}h1{font-size:36px;line-height:1.2}
h2{margin-top:42px;font-size:25px}p{max-width:950px}a{color:#70dfdf}small,.muted{color:#acbcd1}
.figures{display:grid;grid-template-columns:1fr 1fr;gap:20px}.figure{background:#182537;padding:16px;border-radius:10px}
.figure img{width:100%;height:360px;object-fit:contain;object-position:top;background:#101824}
.figure.wide{grid-column:1/-1}.figure.wide img{height:auto;max-height:450px}
.gallery{display:grid;grid-template-columns:repeat(4,1fr);gap:12px}.room{font-size:13px;background:#182537;padding:12px;text-decoration:none}
.room img{display:block;width:100%;height:150px;object-fit:contain;image-rendering:pixelated}
table{border-collapse:collapse;width:100%;font-size:14px}td,th{text-align:left;padding:8px;border-bottom:1px solid #354256}
pre{overflow:auto;padding:16px;background:#080e18;font-size:13px}details{margin:24px 0}summary{cursor:pointer;color:#70dfdf}
@media(max-width:720px){.figures{grid-template-columns:1fr}.gallery{grid-template-columns:repeat(2,1fr)}h1{font-size:28px}}
</style><main>
<small>ActRaiser room investigation · 14 November 2026 · original US terrain</small>
<h1>Some rooms join naturally. A consistent world is not guaranteed.</h1>
<p>Extracted all <b>49 action room IDs</b> (50 scenery images including Death Heim’s completion variant)
and decoded <b>30 ordinary inter-room transitions</b>. The controllers choose destination IDs and the loader
installs room-local starts; they do not supply a shared world placement. The following are measured layout
experiments, not recovered authoring coordinates or a working seamless-play implementation.</p>
<div class="figures">
<section class="figure wide"><h2>Kasandora Act 1: promising first prototype</h2>
<p>Place room 03:02 at <b>(4096, −48)</b> relative to 03:01. The exit and entrance ground lines meet,
and the tower/pedestal can read as one structure. Original terrain is unchanged. Native arrival still advances
from the trigger to a separate spawn; a seamless crossing should preserve position and motion.</p>
<a href="kasandora-stitched.png"><img src="kasandora-stitched.png" alt="Kasandora Act 1 candidate combined map"></a>
<p><a href="kasandora-seam-closeup.png">Inspect the seam close-up</a> ·
<a href="kasandora-stitched-native.png">Full-resolution combined map</a></p></section>
<section class="figure"><h2>Northwall: plausible vertical join</h2>
<p>The two trunk rooms share their central X alignment. Stacking 06:07 directly above 06:06 gives
a coherent climb, but outer branches, palette changes and the native arrival jump still need treatment.</p>
<a href="northwall-trunk.png"><img src="northwall-trunk.png" alt="Northwall stacked trunk experiment"></a>
<p><a href="northwall-trunk-native.png">Full-resolution unannotated stitch</a></p></section>
<section class="figure"><h2>Marahna: choose placement per entrance</h2>
<p>Room 05:05 forks into two starts of the <b>same map</b>, 05:06 / 05:07. Source exit centers are
384 px apart; destination starts are 864 px apart. Aligning one leaves a <b>480 px mismatch</b> at the other.
Even allowing every position within the passable trigger bands produces disjoint offset intervals.</p>
<a href="marahna-fork.png"><img src="marahna-fork.png" alt="Marahna shared-map branch mismatch"></a>
<p><a href="marahna-overlay-attempts.png">Compare both attempted overlapping placements</a></p></section>
</div>
<p>Marahna can use an entrance-specific destination placement with a short controlled movement and camera
scroll. Preload the destination, conceal the geometry handoff at the passage, and commit its gameplay state
once the player crosses. Alternatively, author connecting passages in a fixed world. The 480 px mismatch
rules out one unchanged rigid placement; it does not rule out fade-free progression.
Most other acts form chains, which always permit aligning one selected anchor at a time. Their terrain
overlap and traversal still need individual review.</p>
<h2>What this means for implementation</h2>
<p>Start with the Kasandora pair: preload both immutable room scenes and add a global drawing offset while
keeping native gameplay coordinates local. Then implement a crossing that preserves player motion and state.
The current loader replaces resident collision/map data and initializes room actors; the camera clamps to
one room and presentation caches reset on room changes. Removing fades alone cannot make this seamless.
Cross-boundary collision, actors, camera behavior, checkpoints, and BG2/parallax need deliberate handling.</p>
<h2 id="handoff">Each crossing needs a complete transition plan</h2>
<p>The intended result is continuous-looking progression with the original room behavior preserved.
Some joins can be freely walked; others can use a short auto-scroll through a doorway or passage.
These are proposed design requirements, not implemented runtime behavior.</p>
<table><tr><th>Concern</th><th>Required treatment</th></tr>
<tr><td>Music and audio cues</td><td>Continue an already-playing song without restarting it.
When music changes, preserve its gameplay cue, including boss activation; asset preloading must not play it early.
Choose an explicit switch or supported audio fade. Two-song crossfading would need separate audio support.</td></tr>
<tr><td>Backgrounds, tile graphics and palettes</td><td>Keep both rooms' decoded graphics and palettes resident
during the scroll. Render each room with its own resources; do not recolor the outgoing room with the incoming palette.
Define BG2/parallax origins, animation phase and lighting/effect changes separately from the terrain offset.</td></tr>
<tr><td>One-way progression</td><td>Keep crossings directed. Define the point where return becomes impossible,
then enforce it with the intended door, drop, barrier or camera behavior. Drawing the old room does not grant
backtracking into reset enemies or an earlier checkpoint.</td></tr>
<tr><td>Incomplete or mismatched artwork</td><td>Inspect everything exposed by the widest camera throughout
the scroll, including upper/lower edges and parallax layers. Add scenery extensions, remove duplicate borders,
or author a connector. Any added walkable surface also needs collision and traversal validation.</td></tr>
<tr><td>Gameplay handoff</td><td>Preserve player position, velocity and intended inventory state; initialize the
destination's enemies, hazards, checkpoints, boss gates and camera at a defined commit point. Preloading must
not activate them. Define what death or interrupted movement does before and after commitment.</td></tr></table>
<p>Each directed connection should record: exit trigger; destination entrance; fixed or entrance-specific
placement; walking or auto-scroll path; preload boundary; gameplay commit point; one-way barrier; music cue;
graphics/effects policy; and any scenery/collision repair patch. The transition data can reference native
behavior rather than duplicating every native script.</p>
<p>Measured examples: <b>Northwall 06:06 → 06:07</b> changes palette and BG2 despite sharing character graphics.
<b>Aitos 04:01 → 04:02</b> also changes character graphics and background behavior.
Even <b>Kasandora 03:01 → 03:02</b> changes BG2 despite retaining its character bank and palette.
All 30 decoded ordinary crossings have no reverse partner in the transition graph.</p>
<p>The music declaration changes on <b>10 of 30</b> edges, all leading to boss-room destinations;
the other 20 retain the same declaration. This does not establish the audible switch frame: native selectors
and music actors can control the cue. The same-resident-song path skips halt/upload/play and can preserve playback.</p>
AUDIT_LINKS
<p class="muted">Scope: the images show static US BG1 terrain without sprites, moving platforms, BG2 or display
effects. The metadata audit also compares BG2, graphics, palettes and music declarations; it does not measure
live animation or audible cue timing. All room art was extracted; only the illustrated joins received detailed visual study. Death Heim’s
teleport topology and regional terrain variants were not evaluated for continuous traversal.</p>
<details><summary>Evidence, coordinate caveats, and reproduction</summary>
<p><a href="transitions.json">Transition conditions, starts and source references</a> ·
<a href="rooms.json">Room dimensions and hashes</a> ·
<a href="stitch-hypotheses.json">Explicit placement hypotheses</a></p>
<p>The 48 non-hub room map arrays/dimensions agree with the independent ROM collision decoder.
The 30 native transition edges passed 3,792 boundary/random checks. Trigger Y describes the player object;
spawn Y describes its ground line, so directly subtracting them does not establish a vertical seam.</p>
<p>Marahna’s collision-empty branch bands are X=[352,384) and [736,768), sampled at Y=320–352.
The shared destination starts at X=720 or 1584. Required offsets are [-368,-336) or [-848,-816),
which cannot describe one placement. The map PNGs for 05:06 and 05:07 are pixel-identical.</p>
<p>Relevant architecture: <a href="../../src/action/action_room_scene.c">immutable room decoder</a>,
<a href="../../src/actraiser/actraiser_action_room_loader.c">resident room loader</a>,
<a href="../../src/actraiser/actraiser_stage_terrain.c">terrain rebuild</a>,
<a href="../../src/actraiser/actraiser_stage_placements.c">actor initialization</a>,
<a href="../../src/action/action_camera_bounds.c">camera bounds</a>.</p>
<p>Run from the repository root. Python image scripts require Pillow. Outputs contain locally derived ROM artwork.</p>
<pre>cc -O2 -std=c11 -I src -I recomp -I snesrecomp-go/runtime/include \\
  tools/action_editor/action_bg_export.c src/action/action_room_scene.c \\
  src/action/action_room_terrain.c src/regional/action/regional_terrain.c \\
  src/actraiser/quintet_lzss.c -o /tmp/action-room-export
/tmp/action-room-export ar.sfc runs/room-stitch-investigation/room-assets.json
python3 tools/investigate_room_maps.py runs/room-stitch-investigation/room-assets.json runs/room-stitch-investigation
python3 tools/investigate_room_transitions.py --rom ar.sfc --output runs/room-stitch-investigation/transitions.json
python3 tools/stitch_room_maps.py runs/room-stitch-investigation
python3 runs/room-stitch-investigation/kasandora-build.py</pre>
</details>
<details><summary>All 30 ordinary transition edges</summary><table>
<tr><th>Rooms</th><th>Native trigger</th><th>Destination ground-line start</th></tr>ROWS</table></details>
<h2>All extracted rooms</h2><p><a href="contact-sheet.png">Overview contact sheet</a>. Click a room for native-resolution PNG artwork.</p>
<div class="gallery">CARDS</div></main></html>'''
    audits = []
    for name, label in [("music-transitions.json", "Music declaration audit"),
                        ("graphics-transitions.json", "Graphics and palette audit")]:
        if (output / name).exists():
            audits.append(f'<a href="{name}">{label}</a>')
    audit_html = '<p>' + ' · '.join(audits) + '</p>' if audits else ''
    (output / "index.html").write_text(body.replace("ROWS", "".join(rows))
                                      .replace("CARDS", "".join(cards))
                                      .replace("AUDIT_LINKS", audit_html))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    marahna(args.output)
    northwall(args.output)
    hypotheses = {
        "coordinate_system": "native BG1 pixels; positive Y down",
        "northwall_boundary_stack": {"0607": [0, 0], "0606": [0, 1536],
            "status": "visual hypothesis; no gameplay or collision acceptance"},
        "marahna": {"shared_destination_ids": ["0506", "0507"],
            "source_gate_bands_x": [[352, 384], [736, 768]],
            "destination_spawns_x": [720, 1584],
            "required_destination_offset_intervals_x": [[-368, -336], [-848, -816]],
            "source_center_separation": 384, "destination_spawn_separation": 864,
            "center_alignment_residual": 480,
            "status": "one rigid placement incompatible; entrance-specific auto-scroll or connectors remain possible"},
    }
    (args.output / "stitch-hypotheses.json").write_text(json.dumps(hypotheses, indent=2) + "\n")
    report(args.output)
    print(f"Wrote spatial experiment figures and stitch-hypotheses.json to {args.output}")


if __name__ == "__main__":
    main()
