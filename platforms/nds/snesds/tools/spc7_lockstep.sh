#!/bin/sh
# spc7_lockstep.sh: build and run the host lockstep test of the ARM7 SPC700 interpreter
# (snesds/tools/spc7_lockstep.c). Run from the game's folder with SNESDS_RUNTIME set; uses
# build/spc/aram.bin for the driver run when it exists.
set -e
S=$(cd "$(dirname "$0")/.." && pwd)  # snesds/
: "${SNESDS_RUNTIME:?set SNESDS_RUNTIME to the snesrecomp-go runtime/ folder}"
mkdir -p build/spc
cc -O2 -std=gnu11 -w -I$S/tools -I$S/arm7 -I$SNESDS_RUNTIME/src/snes $S/tools/spc7_lockstep.c -o build/spc/lockstep
build/spc/lockstep $( [ -f build/spc/aram.bin ] && echo build/spc/aram.bin )
