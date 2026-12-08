#!/usr/bin/env python3
"""Lay out compact instruction records for the stock DS NitroFS cache."""

import argparse
import hashlib
import re
from pathlib import Path


PAGE_BYTES = 4096
MAX_HOT_BYTES = 96 * 1024
NAME = r"sr_compact_sequence_[0-9a-f]{24}"
RECORD = re.compile(rf"^const uint8 ({NAME})\[(\d+)\] = \{{([^}}]+)\}};\n", re.M)
DECLARATION = re.compile(rf"^extern const uint8 {NAME}\[\d+\];\n", re.M)
POOL = re.compile(r"^const uint8 sr_compact_run_data\[(\d+)\] = \{([^}]+)\};\n", re.M)
POOL_DECLARATION = re.compile(r"^extern const uint8 sr_compact_run_data\[\d+\];\n", re.M)
ALIAS = re.compile(rf"^#define ({NAME}) \(sr_compact_run_data \+ (\d+)u\) /\* (\d+) bytes, pc \$([0-9A-F]{{6}}) \*/\n", re.M)
CALL = re.compile(rf"sr_compact_run(_block)?\(cpu, ({NAME})(?:, (0x[0-9A-Fa-f]+u|[A-Za-z_]\w*))?\)")


def read_hot_file(path):
    if path is None:
        return set()
    keys = {line.strip() for line in path.read_text().splitlines() if line.strip()}
    if any(not re.fullmatch(r"[0-9a-f]{24}", key) for key in keys):
        raise ValueError(f"{path}: invalid compact record hash")
    return {f"sr_compact_sequence_{key}" for key in keys}


def record_bytes(literal):
    return bytes(int(value, 16) for value in re.findall(r"0x([0-9a-f]{2})", literal))


def read_records(support, header):
    records = {}
    pool = POOL.search(support)
    if pool:
        data = record_bytes(pool[2])
        if len(data) != int(pool[1]):
            raise ValueError("invalid compact record pool size")
        for name, offset, size, pc in ALIAS.findall(header):
            start, length = int(offset), int(size)
            record = data[start:start + length]
            if len(record) != length or not record or record[-1] != 0 or name in records:
                raise ValueError(f"invalid pooled record {name}")
            records[name] = (record, int(pc, 16))
    else:
        for name, size, literal in RECORD.findall(support):
            record = record_bytes(literal)
            if len(record) != int(size) or not record or record[-1] != 0 or name in records:
                raise ValueError(f"invalid packed record {name}")
            pc = int.from_bytes(record[1:4], "little") if record[0] == 1 else 0xFFFFFF
            records[name] = (record, pc)
    return records


def pad_to_page(blob):
    blob.extend(bytes(-len(blob) % PAGE_BYTES))


def pack(source, assets, hot, manifest=None):
    support = source / "compact_v2.c"
    header = source / "compact_v2.h"
    sources = {path: path.read_text() for path in source.glob("*.c")}
    header_text = header.read_text()
    records = read_records(sources[support], header_text)
    if not records:
        raise ValueError(f"{support}: no packed records, enable a compact hot-PC profile first")

    blob = bytearray()
    descriptors = {}
    offsets = {}
    # The cached descriptor can name only a record contained in a single page.
    # Keep oversized records on the original direct execution path.
    resident = {name: code for name, (code, _) in records.items() if len(code) >= PAGE_BYTES}
    pageable = records.keys() - resident.keys()
    used_hot = hot & pageable
    for warm, names in ((True, used_hot), (False, pageable - used_hot)):
        for name in sorted(names, key=lambda key: (records[key][1], key)):
            record, _ = records[name]
            if record not in offsets:
                if len(blob) % PAGE_BYTES + len(record) > PAGE_BYTES:
                    pad_to_page(blob)
                offsets[record] = len(blob)
                blob.extend(record)
            descriptors[name] = (len(record) << 20) | offsets[record]
        pad_to_page(blob)
        if warm:
            hot_bytes = len(blob)
    if hot_bytes > MAX_HOT_BYTES or len(blob) > 1 << 20:
        raise ValueError(f"packed IR exceeds layout limits ({hot_bytes} hot bytes, {len(blob)} total bytes)")

    asset = f"ir-{hashlib.sha256(blob).hexdigest()[:12]}.bin"
    def replace_call(match):
        block, name, pc = match.groups()
        if name in resident:
            return match[0]
        descriptor = f"0x{descriptors[name]:08x}u"
        if block and pc:
            return f"sr_compact_run_cached_block(cpu, {descriptor}, {pc})"
        return f"sr_compact_run_cached(cpu, {descriptor})"

    sources[support] = POOL.sub("", RECORD.sub("", sources[support]))
    for name, data in sorted(resident.items()):
        values = ", ".join(f"0x{byte:02x}" for byte in data)
        sources[support] += f"\nconst uint8 {name}[{len(data)}] = {{{values}}};\n"
    for path, content in sources.items():
        sources[path] = CALL.sub(replace_call, content)
        if set(re.findall(NAME, sources[path])) - resident.keys() or "sr_compact_run_data" in sources[path]:
            raise ValueError(f"{path}: an unsupported reference to a packed record remains")
    declaration = "void sr_compact_run(CpuState *cpu, const uint8 *code);"
    contents = POOL_DECLARATION.sub("", ALIAS.sub("", DECLARATION.sub("", header_text)))
    if contents.count(declaration) != 1 or re.search(NAME, contents):
        raise ValueError(f"{header}: unexpected compact runtime declarations")
    resident_declarations = "".join(
        f"extern const uint8 {name}[{len(data)}];\n" for name, data in sorted(resident.items())
    )
    metadata = (
        f'{resident_declarations}{declaration}\nvoid sr_compact_run_cached(CpuState *cpu, uint32 descriptor);\n'
        '#define sr_compact_run_cached_block(cpu, descriptor, pc) do { \\\n'
        '    cpu_trace_block((cpu), (pc)); \\\n'
        '    sr_compact_run_cached((cpu), (descriptor)); \\\n'
        '} while (0)\n'
        f'#define SNESDS_PACKED_IR_FILE "nitro:/{asset}"\n'
        f'#define SNESDS_PACKED_IR_BYTES {len(blob)}u\n'
        f'#define SNESDS_PACKED_IR_HOT_BYTES {hot_bytes}u'
    )
    assets.mkdir(parents=True, exist_ok=True)
    (assets / asset).write_bytes(blob)
    if manifest:
        manifest.write_text("".join(f"{word & 0xfffff}\t{word >> 20}\t{name}\n" for name, word in descriptors.items()))
    for path, content in sources.items():
        if path.read_text() != content:
            path.write_text(content)
    header.write_text(contents.replace(declaration, metadata))
    print(f"{len(pageable)} paged records, {len(used_hot)} preloaded, {hot_bytes} preloaded bytes, "
          f"{len(blob)} NitroFS bytes, {len(resident)} oversized records kept resident "
          f"({sum(map(len, resident.values()))} bytes)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="fresh compact generated C directory")
    parser.add_argument("assets", type=Path, help="NitroFS staging directory")
    parser.add_argument("--hot-records", type=Path)
    parser.add_argument("--manifest", type=Path)
    args = parser.parse_args()
    pack(args.source, args.assets, read_hot_file(args.hot_records), args.manifest)
