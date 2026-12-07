#!/bin/sh
# make_nds.sh [ROM.sfc [SAVE.srm [REPLAY.rec [POST.rec]]]]: run from the game's folder. Packs
# build/game/game.elf + the snes-ds ARM7 (build/arm7/arm7.elf, from snesds/tools/build_arm7.sh; ARDS_ARM7=default uses the BlocksDS default ARM7) into build/game/ards.nds.
# The player's ROM (optional) goes into NitroFS as nitro:/rom.sfc and a battery save (optional)
# as nitro:/save.srm, plus a desktop input recording (optional) as nitro:/replay.rec; none
# of them is ever committed.
# ndstool lays the ARM7 right after the oversized ARM9 (0x0D...) and ignores -r7/-e7, so the
# header's ARM7 entry/RAM fields are patched back to the ELF's 0x02380000 and the CRC redone.
set -e
SNESDS_ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$SNESDS_ROOT/tools/env.sh"
rm -rf build/game/nitrofs && mkdir -p build/game/nitrofs
[ -n "$1" ] && cp "$1" build/game/nitrofs/rom.sfc
[ -n "$2" ] && cp "$2" build/game/nitrofs/save.srm
[ -n "$3" ] && cp "$3" build/game/nitrofs/replay.rec
[ -n "$4" ] && cp "$4" build/game/nitrofs/post.rec  # test builds with ARDS_WARP: input after the warp
if [ -n "${ARDS_CODE_PAGES_DIR:-}" ]; then
    found_page=0
    for page in "$ARDS_CODE_PAGES_DIR"/p*-s*.bin; do
        [ -f "$page" ] || continue
        cp "$page" build/game/nitrofs/
        found_page=1
    done
    if [ "$found_page" = 0 ]; then
        echo "No native pages found in $ARDS_CODE_PAGES_DIR" >&2
        exit 1
    fi
fi
if [ "${ARDS_STOCK_RAM:-0}" = 1 ]; then
    A7=${ARDS_ARM7:-build/arm7-stock/arm7.elf}
else
    A7=${ARDS_ARM7:-build/arm7/arm7.elf}
fi
[ "$A7" = default ] && A7="$BLOCKSDS/sys/default_arm7/arm7.elf"
sh "$SNESDS_ROOT/tools/pack_cartridge.sh" build/game/ards.nds build/game/game.elf "$A7" build/game/nitrofs \
    > build/game/ndstool.log 2>&1
if [ "${ARDS_STOCK_RAM:-0}" = 1 ]; then exit 0; fi
python3 -I - build/game/ards.nds <<'PY'
import struct, sys
p = sys.argv[1]
d = bytearray(open(p, "rb").read())
struct.pack_into("<II", d, 0x34, 0x02380000, 0x02380000)  # ARM7 entry, ARM7 RAM address
crc = 0xFFFF
for b in d[:0x15E]:
    crc ^= b
    for _ in range(8):
        crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
struct.pack_into("<H", d, 0x15E, crc)
open(p, "wb").write(d)
print("ards.nds: ARM9 %#x+%#x, ARM7 -> 0x02380000" % struct.unpack_from("<II", d, 0x28)[::-1][::-1])
PY
