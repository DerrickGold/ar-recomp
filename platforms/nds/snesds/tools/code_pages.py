#!/usr/bin/env python3
"""Build fixed-address Thumb pages for exact generated SNES entries."""
import argparse
import json
import re
import struct
import subprocess
from pathlib import Path

from arm_elf import read_elf

BODY = re.compile(r"^RecompReturn ([A-Za-z_]\w*)\(CpuState \*cpu\) \{\n.*?^\}", re.M | re.S)
TOKEN = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\b[A-Za-z_]\w*\b', re.S)
MAGIC = 0x45504741  # AGPE
PAGE_ENTRY = "ArdsCodeBody_"
FALLBACK_OFFSET_FLAG = 1 << 31
RESIDENT_VECTORS = {"ResetHandler_M1X1", "NmiHandler_M1X1", "IrqHandler_M1X1"}
PAGE_HEADER_BYTES = 12
ENTRY_CONTEXT = re.compile(r'^  uint32 _entry_context = sr_function_enter\(cpu, [^\n;]+\);\n', re.M)
NATIVE_GUARD = re.compile(
    r"^  if \(\w+\((?P<arguments>cpu(?:, _compiled_entry)?)\)\) {\n"
    r"    RecompReturn _r = \w+\((?P=arguments)\);\n"
    r"    RecompStackPop\(\);\n"
    r"    return cpu_finish_hle_return\(cpu, _r, _entry_s, _hrv\);\n  }\n",
    re.M,
)
ENTRY_LOCALS = re.compile(
    r"  (?:uint16 _entry_s = \(uint16\)_entry_context;|"
    r"uint8 _hrv = \(uint8\)\(_entry_context >> 16\);|"
    r"\(void\)_(?:entry_s|hrv|pending_skip);(?:  /\*[^\n]*\*/)?|"
    r"RecompReturn _pending_skip = RECOMP_RETURN_NORMAL;|"
    r"const RecompCompiledEntry _compiled_entry = {0x[0-9A-Fa-f]+u, [01], [01]};|"
    r"extern (?:RecompReturn|bool) \w+\(CpuState \*cpu(?:, RecompCompiledEntry source)?\);)\n"
)


def read_files(directory):
    return {path.name: path.read_text() for path in sorted(directory.glob("bank*_v2.c"))}


def index_bodies(files):
    bodies = {}
    for filename, text in files.items():
        for match in BODY.finditer(text):
            name = match[1]
            if name in bodies:
                raise ValueError(f"duplicate generated definition {name}")
            bodies[name] = (filename, match)
    return bodies


def read_partition(path):
    pages = json.loads(path.read_text())
    if not isinstance(pages, list) or not pages:
        raise ValueError("partition must contain at least one page")
    entries = set()
    for index, page in enumerate(pages):
        if not isinstance(page, list) or not page:
            raise ValueError(f"page {index} must contain at least one entry")
        for name in page:
            if not isinstance(name, str) or name in entries:
                raise ValueError(f"invalid or duplicate partition entry {name} on page {index}")
            entries.add(name)
    return pages, entries


def plan(args):
    """Pack linked generated bodies by source order with room for linker growth."""
    if not PAGE_HEADER_BYTES < args.target_bytes <= args.capacity:
        raise ValueError("page target must be larger than the header and at most slot capacity")
    bodies = index_bodies(read_files(args.full))
    if not bodies:
        raise ValueError(f"no generated entries found in {args.full}")
    symbols, _ = read_elf(args.reference_elf, with_relocs=False)
    sizes = {symbol.name: symbol.size for symbol in symbols
             if symbol.kind == 2 and symbol.name in bodies and symbol.size}
    missing = bodies.keys() - sizes.keys()
    if missing:
        raise ValueError(f"{len(missing)} generated entries are missing from the reference ELF, "
                         f"including {min(missing)}")
    resident = RESIDENT_VECTORS | set(args.keep)
    unknown = resident - bodies.keys()
    if unknown:
        raise ValueError(f"unknown resident entries: {', '.join(sorted(unknown))}")

    pages, seeded = read_partition(args.seed) if args.seed else ([], set())

    def entry_bytes(name):
        return 4 + ((sizes[name] + 3) & ~3)

    for group in pages:
        for name in group:
            if name not in sizes or name in resident:
                raise ValueError(f"invalid seeded entry {name}")
        if PAGE_HEADER_BYTES + sum(map(entry_bytes, group)) > args.capacity:
            raise ValueError(f"seed page exceeds the slot estimate: {group[0]}")

    group = []
    used = PAGE_HEADER_BYTES
    previous_file = None
    for name, (filename, _) in bodies.items():
        if name in resident or name in seeded:
            continue
        cost = entry_bytes(name)
        if PAGE_HEADER_BYTES + cost > args.target_bytes:
            raise ValueError(f"{name} exceeds the page target estimate")
        if group and (used + cost > args.target_bytes or filename != previous_file):
            pages.append(group)
            group = []
            used = PAGE_HEADER_BYTES
        group.append(name)
        used += cost
        previous_file = filename
    if group:
        pages.append(group)
    if not pages:
        raise ValueError("no generated entries selected for paging")
    args.output.write_text(json.dumps(pages, indent=2) + "\n")
    paged = len(bodies) - len(resident)
    print(f"{len(pages)} pages, {paged} pageable entries, {len(resident)} resident entries")


def native_first_body(name, body, page, ordinal):
    """Keep the emitted activation and admitted return in the resident entry."""
    entry = ENTRY_CONTEXT.search(body)
    guard = NATIVE_GUARD.search(body)
    header_end = body.index("\n") + 1
    if not entry or not guard or entry.start() != header_end or entry.end() >= guard.start():
        raise ValueError(f"{name} has no supported native-first entry and guard")
    locals_before_guard = body[entry.end():guard.start()]
    if ENTRY_LOCALS.sub("", locals_before_guard):
        raise ValueError(f"{name} has unrecognized entry state before its native guard")
    # The cold continuation already has an activation. Rebuild just its locals
    # from the carried entry context without pushing a second activation.
    fallback = (f"RecompReturn {PAGE_ENTRY}{name}(CpuState *cpu, uint32 _entry_context) {{\n"
                + locals_before_guard + body[guard.end():])
    stub = (body[:guard.end()] +
            f"  return ArdsCodeInvokeFallback(cpu, {page}u, {ordinal}u, _entry_context);\n}}")
    return stub, fallback


def scene_copies(path, canonical):
    definitions = json.loads(path.read_text()) if path else []
    keys = set()
    if sum(bool(scene.get("other_action")) for scene in definitions) > 1:
        raise ValueError("only one scene can cover other action maps")
    for scene in definitions:
        scene_keys = scene["keys"]
        entries = scene["entries"]
        if (not scene_keys and not scene.get("other_action")) or any(
                not isinstance(key, int) or not 0 <= key < (1 << 16) or key in keys
                for key in scene_keys):
            raise ValueError("missing, invalid or repeated scene key")
        if len(set(scene_keys)) != len(scene_keys):
            raise ValueError("duplicate scene key")
        keys.update(scene_keys)
        if not entries or len(set(entries)) != len(entries) or set(entries) - canonical:
            raise ValueError(f"scene {scene_keys} must contain unique canonical entries")
    return definitions


def write_scene_routes(header, scenes, plan):
    if len(plan) >= 256 or any(len(group) > 256 for group in plan):
        raise ValueError("scene routing supports up to 255 canonical pages and 256 entries per page")
    locations = {name: (page << 8) | ordinal for page, group in enumerate(plan)
                 for ordinal, name in enumerate(group)}
    lines = ["/* Generated from the overlay manifest. */"]
    for index, scene in enumerate(scenes):
        scene["entries"] = sorted(scene["entries"], key=locations.__getitem__)
        lines.append(f"static const uint16_t kSceneRoutes{index}[] = {{")
        lines.extend(f"    0x{locations[name]:04x}u," for name in scene["entries"])
        lines.append("};")
    lines.append("static const ArdsScene kScenes[] = {")
    for index, scene in enumerate(scenes):
        lines.append(f"    {{{index + len(plan)}u, kSceneRoutes{index}, {len(scene['entries'])}u}},")
    lines.extend(["};", "static const ArdsScene *SceneForKey(unsigned key)", "{", "    switch (key) {"])
    for index, scene in enumerate(scenes):
        if scene["keys"]:
            lines.extend(f"    case 0x{key:04x}:" for key in scene["keys"])
            lines.append(f"        return &kScenes[{index}];")
    defaults = [index for index, scene in enumerate(scenes) if scene.get("other_action")]
    lines.append("    default:")
    if defaults:
        lines.append(f"        if ((key >> 8) >= 1 && (key >> 8) <= 8) return &kScenes[{defaults[0]}];")
    lines.extend(["        return NULL;", "    }", "}"])
    header.write_text("\n".join(lines) + "\n")


def split(args):
    plan, selected = read_partition(args.partition)
    native_first = set(args.native_first.read_text().split()) if args.native_first else set()
    if native_first - selected:
        raise ValueError(f"native-first entry is missing from the partition: {min(native_first - selected)}")
    full = read_files(args.full)
    resident = read_files(args.resident)
    full_bodies = index_bodies(full)
    resident_bodies = index_bodies(resident)
    for name in selected:
        if name not in full_bodies or name not in resident_bodies:
            raise ValueError(f"no generated body or resident declaration for {name}")
        if "ArdsCensusMiss" in full_bodies[name][1][0]:
            raise ValueError(f"cold source for {name} contains a census guard")

    for filename, text in resident.items():
        if any(resident_bodies[name][0] == filename for name in selected):
            if not (args.output / filename).exists():
                raise ValueError(f"output is missing the resident source {filename}")
            if (args.output / filename).read_text() != text:
                raise ValueError(f"output resident source differs for {filename}")

    scenes = scene_copies(args.scenes, selected)
    if bool(scenes) != bool(args.scene_routes):
        raise ValueError("specify a scene manifest and an output route header together")
    if scenes:
        write_scene_routes(args.scene_routes, scenes, plan)
    pages = []
    replacements = {}
    all_pages = plan + [scene["entries"] for scene in scenes]
    for page, names in enumerate(all_pages):
        is_scene_copy = page >= len(plan)
        # Calls to native-first entries, including from this page, must still
        # use the public entry that owns their activation and native guard.
        renames = {name: PAGE_ENTRY + name for name in names if name not in native_first}
        prototypes = "".join(f"RecompReturn {name}(CpuState *cpu);\n" for name in renames.values())
        pieces = {}
        fallbacks = []
        for ordinal, name in enumerate(names):
            filename, match = full_bodies[name]
            resident_file, old = resident_bodies[name]
            if name in native_first:
                if old[0] != match[0]:
                    raise ValueError(f"resident and cold native guards differ for {name}")
                stub, body = native_first_body(name, match[0], page, ordinal)
                fallbacks.append(PAGE_ENTRY + name)
            else:
                body = match[0]
                stub = (f"RecompReturn {name}(CpuState *cpu) {{\n"
                        f"  return ArdsCodeInvoke(cpu, {page}u, {ordinal}u);\n}}")
            # Keep callback and dispatch table addresses at the public stub.
            def redirect(item):
                if scenes and not re.match(r"\s*\(", body[item.end():]):
                    return item[0]
                return renames.get(item[0], item[0])

            body = TOKEN.sub(redirect, body)
            pieces.setdefault(filename, []).append(body)
            if not is_scene_copy:
                replacements.setdefault(resident_file, []).append((old.start(), old.end(), stub))
        objects = []
        for i, (filename, bodies) in enumerate(pieces.items()):
            prefix = full[filename][:BODY.search(full[filename]).start()]
            stem = f"ards_code_page_{page}_{i}"
            (args.output / (stem + ".c")).write_text(prefix + prototypes + "\n\n".join(bodies) + "\n")
            objects.append(stem + ".o")
        definition = {"entries": [PAGE_ENTRY + name for name in names], "objects": objects}
        if fallbacks:
            definition["fallbacks"] = fallbacks
        pages.append(definition)
    for filename, edits in replacements.items():
        text = resident[filename]
        for start, end, stub in sorted(edits, reverse=True):
            text = text[:start] + stub + text[end:]
        declaration = "extern RecompReturn ArdsCodeInvoke(CpuState *, unsigned, unsigned);\n"
        if native_first:
            declaration += "extern RecompReturn ArdsCodeInvokeFallback(CpuState *, unsigned, unsigned, uint32);\n"
        marker = '#include "snesrecomp/game/generated_support.h"\n'
        if marker not in text:
            raise ValueError(f"generated support include missing from {filename}")
        (args.output / filename).write_text(text.replace(marker, marker + declaration, 1))
    args.manifest.write_text(json.dumps(pages, indent=2) + "\n")


def link(args):
    plan = json.loads(args.manifest.read_text())
    wide_pages = set(args.wide_page)
    if wide_pages or args.wide_origin or args.wide_capacity is not None:
        if not wide_pages or not args.wide_origin or not args.wide_capacity or args.wide_capacity < 0:
            raise ValueError("specify wide pages, their slot addresses, and a positive capacity together")
        if not wide_pages <= set(range(len(plan))):
            raise ValueError("wide page is outside the manifest")
    args.output.mkdir(parents=True, exist_ok=True)
    if not 0 <= args.shard_index < args.shard_count:
        raise ValueError("page-link shard index must be within shard count")
    for page in range(args.shard_index, len(plan), args.shard_count):
        definition = plan[page]
        entries = definition["entries"]
        fallbacks = set(definition.get("fallbacks", []))
        if fallbacks - set(entries):
            raise ValueError(f"unknown fallback entry in page {page}")
        objects = [args.objects / name for name in definition["objects"]]
        origins = args.wide_origin if page in wide_pages else args.origin
        capacity = args.wide_capacity if page in wide_pages else args.capacity
        for slot, origin in enumerate(origins):
            filename = f"p{page:04x}-s{slot}"
            ldscript = args.output / f"{filename}.ld"
            elf = args.output / f"{filename}.elf"
            image = args.output / f"{filename}.bin"
            directory = "\n".join(
                f"    LONG(({name} - {origin:#x}) | "
                f"{(1 | FALLBACK_OFFSET_FLAG) if name in fallbacks else 1:#x})" for name in entries
            )
            ldscript.write_text(f"""SECTIONS {{
  . = {origin:#x};
  .ards_header : {{
    LONG({MAGIC:#x})
    LONG({len(entries)})
    LONG({origin:#x})
{directory}
  }}
  .text : {{ *(.text*) *(.glue_7*) }}
  .rodata : {{ *(.rodata*) }}
  .data : {{ *(.data*) *(.sdata*) *(.tdata*) }}
  .bss : {{ *(.bss*) *(.sbss*) *(COMMON) *(.tbss*) }}
  ASSERT(SIZEOF(.data) == 0 && SIZEOF(.bss) == 0, "code page contains writable state")
  /DISCARD/ : {{ *(.comment) *(.note*) *(.eh_frame*) *(.ARM.exidx*) *(.ARM.extab*) }}
}}
""")
            roots = [f"--undefined={name}" for name in entries]
            subprocess.run(["arm-none-eabi-ld", "--gc-sections", "--use-blx",
                            "-T", ldscript, "-e", entries[0], f"--just-symbols={args.resident_elf}",
                            *roots, *objects, *args.support_object, "-o", elf], check=True)
            subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", "-j", ".ards_header",
                            "-j", ".text", "-j", ".rodata", elf, image], check=True)
            blob = image.read_bytes()
            if len(blob) > capacity:
                raise ValueError(f"{filename} uses {len(blob)} bytes, "
                                 f"over the {capacity}-byte slot by {len(blob) - capacity}")
            prefix = struct.unpack_from(f"<{len(entries) + 3}I", blob)
            if prefix[:3] != (MAGIC, len(entries), origin):
                raise ValueError(f"invalid header in {image}")
            for name, tagged in zip(entries, prefix[3:]):
                offset = tagged & ~FALLBACK_OFFSET_FLAG
                if ((name in fallbacks) != bool(tagged & FALLBACK_OFFSET_FLAG) or
                        not offset & 1 or (offset & ~1) < len(prefix) * 4 or offset >= len(blob)):
                    raise ValueError(f"invalid Thumb entry offset or ABI tag in {image}")
            if args.discard_intermediates:
                elf.unlink()
                ldscript.unlink()
            print(f"{filename}\t{len(entries)}\t{len(blob)}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(required=True)
    cmd = commands.add_parser("plan", help="estimate pages from an unguarded linked build")
    for argument in ["full", "reference-elf", "output"]:
        cmd.add_argument(f"--{argument}", type=Path, required=True)
    cmd.add_argument("--seed", type=Path, help="preserve these page groups")
    cmd.add_argument("--keep", action="append", default=[], metavar="ENTRY")
    cmd.add_argument("--capacity", type=int, required=True)
    cmd.add_argument("--target-bytes", type=int, required=True)
    cmd.set_defaults(handler=plan)
    cmd = commands.add_parser("split")
    for argument in ["full", "resident", "output", "partition", "manifest"]:
        cmd.add_argument(f"--{argument}", type=Path, required=True)
    cmd.add_argument("--native-first", type=Path, help="keep native guards resident for these generated entries")
    cmd.add_argument("--scenes", type=Path)
    cmd.add_argument("--scene-routes", type=Path)
    cmd.set_defaults(handler=split)
    cmd = commands.add_parser("link")
    for argument in ["manifest", "objects", "resident-elf", "output"]:
        cmd.add_argument(f"--{argument}", type=Path, required=True)
    cmd.add_argument("--origin", type=lambda value: int(value, 0), action="append", required=True)
    cmd.add_argument("--capacity", type=lambda value: int(value, 0), required=True)
    cmd.add_argument("--wide-page", type=int, action="append", default=[])
    cmd.add_argument("--wide-origin", type=lambda value: int(value, 0), action="append")
    cmd.add_argument("--wide-capacity", type=lambda value: int(value, 0))
    cmd.add_argument("--support-object", type=Path, action="append", default=[],
                     help="link shared helper sections into each page on demand")
    cmd.add_argument("--discard-intermediates", action="store_true",
                     help="retain only linked page images")
    cmd.add_argument("--shard-count", type=int, default=1)
    cmd.add_argument("--shard-index", type=int, default=0)
    cmd.set_defaults(handler=link)
    args = parser.parse_args()
    args.handler(args)


if __name__ == "__main__":
    main()
