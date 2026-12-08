#!/bin/sh
# build_arm7.sh: build the snes-ds ARM7 program (snesds/arm7) into build/arm7/arm7.elf (under the cwd).
# Run from the game's folder with SNESDS_RUNTIME set (snesds/tools/env.sh).
# Extra defines via ARDS7_CFLAGS (test builds: -DARDS7_BENCH, -DARDS7_DSPLOG).
# spc7.c is ARM code (the SPC700 hot loop); the rest is Thumb. Everything links into
# ARM7 IWRAM (64 KB + the 32 KB shared WRAM), with the 64 KB of ARAM.
set -e
S=$(cd "$(dirname "$0")/.." && pwd)  # snesds/
SNESDS_ROOT=$S; . "$S/tools/env.sh" >/dev/null
: "${SNESDS_RUNTIME:?set SNESDS_RUNTIME to the snesrecomp-go runtime/ folder}"
O=build/arm7
STOCK_LINK=
if [ "${ARDS_STOCK_RAM:-0}" = 1 ]; then
    O=build/arm7-stock
    ARDS7_CFLAGS="${ARDS7_CFLAGS:-} -DARDS_STOCK_RAM=1"
    STOCK_LINK="-Wl,--defsym=ards_stock_ram=1"
fi
mkdir -p $O
SNES=$SNESDS_RUNTIME/src/snes
F="-mcpu=arm7tdmi -O2 -std=gnu11 -ffunction-sections -fdata-sections -Wall -Wno-unused-function
   -specs=$BLOCKSDS/sys/crts/ds_arm7.specs -D__NDS__ -D__BLOCKSDS__ -DARM7 $SNESDS_SPC_DEFS $ARDS7_CFLAGS
   -I$BLOCKSDS/libs/libnds/include -I$S/include -I$S/arm7 -I$SNES -I$SNESDS_RUNTIME/include"
arm-none-eabi-gcc $F -mthumb -c $S/arm7/main.c -o $O/main.o
arm-none-eabi-gcc $F -mthumb -c $S/arm7/dsp7.c -o $O/dsp7.o
arm-none-eabi-gcc $F -marm $SPC7_OPT -c $S/arm7/spc7.c -o $O/spc7.o
# The specs file links with $BLOCKSDS/sys/crts/ds_arm7.ld: point it at our copy ($S/arm7/arm7.ld).
mkdir -p $O/sdk/sys/crts
cp $S/arm7/arm7.ld $O/sdk/sys/crts/ds_arm7.ld
ln -sf $BLOCKSDS/sys/crts/ds_arm7_crt0.o $O/sdk/sys/crts/ds_arm7_crt0.o
BLOCKSDS=$PWD/$O/sdk arm-none-eabi-gcc $F -mthumb -o $O/arm7.elf $O/main.o $O/dsp7.o $O/spc7.o \
  -L$BLOCKSDS/libs/libnds/lib $STOCK_LINK -Wl,--gc-sections -Wl,-Map,$O/arm7.map -Wl,--start-group -lnds7 -lc -Wl,--end-group
arm-none-eabi-size $O/arm7.elf
