"""Read symbols and relocations from a linked ARM ELF."""
from dataclasses import dataclass
import struct


ELF_HEADER = struct.Struct("<16sHHIIIIIHHHHHH")
ELF_SECTION = struct.Struct("<10I")
ELF_SYMBOL = struct.Struct("<IIIBBH")
ARM_REL = struct.Struct("<II")
ARM_RELA = struct.Struct("<IIi")
ABS32 = 2
BRANCH_RELOCS = {10, 27, 28, 29, 30, 51, 102, 103}
ALLOC = 2
WRITE = 1
THUMB_BIT = 1

@dataclass(frozen=True)
class Symbol:
    name: str
    address: int
    size: int
    kind: int
    writable: bool


def read_elf(path, with_relocs=True):
    data = path.read_bytes()
    hdr = ELF_HEADER.unpack_from(data)
    if hdr[0][:6] != b"\x7fELF\x01\x01" or hdr[1] != 2 or hdr[2] != 40:
        raise ValueError("expected a linked 32-bit little-endian ARM ELF")
    sections = [ELF_SECTION.unpack_from(data, hdr[6] + index * hdr[11])
                for index in range(hdr[12])]

    def contents(section):
        offset, length = section[4:6]
        return data[offset:offset + length]

    tables = {}
    symbols = []
    for index, section in enumerate(sections):
        if section[1] != 2:
            continue
        strings = contents(sections[section[6]])
        table = []
        for name, value, size, info, _, region in ELF_SYMBOL.iter_unpack(contents(section)):
            text = strings[name:strings.index(0, name)].decode(errors="replace")
            kind = info & 15
            address = value & ~THUMB_BIT if kind == 2 else value
            writable = region < len(sections) and bool(sections[region][2] & WRITE)
            symbol = Symbol(text, address, size, kind, writable)
            table.append(symbol)
            if value and region < len(sections) and sections[region][2] & ALLOC:
                symbols.append(symbol)
        tables[index] = table
    if not with_relocs:
        return symbols, []

    relocations = []
    for section in sections:
        if section[1] not in (4, 9):
            continue
        source = sections[section[7]]
        if not source[2] & ALLOC:
            continue
        records = ARM_REL if section[1] == 9 else ARM_RELA
        for offset, info, *_ in records.iter_unpack(contents(section)):
            target = tables[section[6]][info >> 8]
            kind = info & 255
            address = target.address
            if kind == ABS32:
                within = offset - source[3]
                if 0 <= within <= source[5] - 4 and source[1] != 8:
                    address = struct.unpack_from("<I", data, source[4] + within)[0]
            relocations.append((offset, kind, address, target))
    if not relocations:
        raise ValueError("ELF has no relocations. Rebuild with -Wl,--emit-relocs")
    return symbols, relocations
