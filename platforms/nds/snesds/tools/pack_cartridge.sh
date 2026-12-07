#!/bin/sh
# Package a DS cartridge from matched binaries and a prepared NitroFS tree.
set -eu
if [ "$#" -ne 4 ]; then
    echo "usage: $0 output.nds arm9.elf arm7.elf nitrofs" >&2
    exit 2
fi
output=$1
arm9=$2
arm7=$3
nitrofs=$4
set --
if [ -n "${SNESDS_BANNER_TITLE:-}" ]; then
    set -- -b "${SNESDS_BANNER_ICON:-$BLOCKSDS/sys/icon.bmp}" "$SNESDS_BANNER_TITLE"
fi
exec "$BLOCKSDS/tools/ndstool/ndstool" -c "$output" -9 "$arm9" -7 "$arm7" -d "$nitrofs" "$@"
