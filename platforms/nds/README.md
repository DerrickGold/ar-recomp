# Experimental Nintendo DS port

The port builds the retail US game from ActRaiserRecomp's stock core and compact
banks. It targets a retail DS with 4 MiB of main RAM. This opt-in target sits
outside the desktop release and packaging jobs.

## Build

Install the BlocksDS toolchain through Wonderful. Use the headerless retail US
dump identified in the root README, along with Go 1.27.4 or newer, CMake, Make,
and Python 3. Run these commands from the ActRaiserRecomp root.

```sh
git submodule update --init --recursive
cmake -S . -B build-nds -DAR_BUILD_EXPERIMENTAL_NDS=ON -DAR_NDS_ROM="$PWD/ar.sfc"
cmake --build build-nds --target nds-stock-us
```

The cartridge is `build-nds/nds/ActRaiserDS.nds`. Each successful build
replaces that file. The terminal reports the main build stages and prints
the failed command and its last diagnostic lines on error. See
`build-nds/nds/build.log` for the detailed output from the latest run.

The build generates the banks, links the ARM9 and ARM7 programs, and packs
the code overlays into one indexed NitroFS file, `pages.bin`. Generating the
code requires the input ROM. The default cartridge reads the matching headerless retail
US ROM from writable DLDI storage at runtime. Put `actraiser.sfc` beside
`ActRaiserDS.nds` on the flashcart or emulator SD card. The root-level
`/actraiser.sfc` remains a fallback when no ROM file is beside the cartridge.

Set `-DAR_NDS_EMBED_ROM=ON` for a local test cartridge that bundles
`nitro:/rom.sfc`. The loader checks for this fixture before opening DLDI.
CMake remembers this option. Reconfigure with `-DAR_NDS_EMBED_ROM=OFF` and
rebuild to return to an external ROM.

The stock target compiles the resident bus, call, PPU and scanline helpers
as ARM `-O2` and places the shared hot routines and per-line capture in ITCM.
The generated game and native overlays stay Thumb for size. The ARM9 keeps
the latest guest block PC for diagnostics. The audio transport uses
individual SPC port accesses by default. ARM7 silences its mixer during an
SPC underrun and preserves PCM still in use when sample uploads invalidate the
decode cache. The ActRaiser build raises the DS channel volume by up to 50%.
The bottom-screen panel refreshes every four seconds and reports average FPS
and the range of one-second FPS samples.

In action and town scenes, the native vertical camera travel maps to the
192-line DS playfield. The action HUD shares the town HUD's inset. Town
menus and the hourglass use screen-space positions while the world keeps
its camera position. The Sky Palace and temple expose the full HUD above
the headings. Mode 7 keeps its centered crop. Set `-DAR_NDS_ADAPTIVE_VIEWPORT=OFF` to compare against screenshots
captured with the original fixed crop.

The build uses two [pinned submodules](../../CONTRIBUTING.md#recompiler-and-runner).
`snesrecomp-go/` provides the generator and portable runtime.
[snesrecomp-nds](https://github.com/DerrickGold/snesrecomp-nds) lives at
`platforms/nds/snesds/` and supplies the DS platform. The Python build driver
compiles its [Go CLI](https://github.com/DerrickGold/snesrecomp-nds/blob/main/TOOLS.md)
once per build for overlay preparation, linking, packaging and separation checks.

For local platform development, set `-DAR_NDS_SNESDS_ROOT=/path/to/snesrecomp-nds`
at configure time or set `SNESDS_ROOT` in the build environment. Leave both
unset to use the pin. If Git reports a nonempty directory on the first
update, inspect it for local work and move any leftover files from the old
bundled copy to a safe location before retrying.

## Saves

Both cartridge variants use writable DLDI storage by default. The port
uses the path passed by the launcher to read and write `ActRaiserDS.srm`
beside `ActRaiserDS.nds`. Renaming the cartridge changes the save's basename.
The launcher and save system accept paths up to 1,023 bytes including the
drive and extension, subject to the filesystem's own limits.
If the adjacent save and backup are missing, the port copies any existing
`/actraiser/save.srm` on the flashcart to the new location. Loaders that do
not pass a usable cartridge path continue to use `/actraiser/save.srm`.

Configure with `-DAR_NDS_FAT_SAVES=ON` to update a CMake cache that still
uses the old default, or use `-DAR_NDS_FAT_SAVES=OFF` to disable disk saves
for a diagnostic build.

## Package layout

- `actraiser/` is the game adapter. It handles the game descriptor, boot,
  replay input, presentation, SPC policy, overlay entry dispatch, and optional
  SRAM persistence.
- `stock/pages.json` groups cold ActRaiser functions for the stock cache.
- `snesds/runtime-sources.txt` selects the portable runtime translation units
  used by the DS port. `../../cmake/StockUsCoreSources.txt` selects the
  reusable game core.
- `snesds/` supplies video, audio, ROM paging, overlay loading, the page
  linker, and cartridge packaging. Other games can point `SNESDS_ROOT`
  at this directory.

Other ports can use `actraiser/game.c` and `build.py` as worked examples of the
descriptor and build. The [shared porting checklist](https://github.com/DerrickGold/snesrecomp-nds/blob/main/PORTING.md) covers
new game bring-up and retail-memory validation.

## Interpreter validation

Configure with `-DAR_NDS_REPLAY_CHECKPOINTS=ON` to retain the replay assets and
enable exact checkpoint stops. Run the replay matrix with a checkpoint-capable
melonDS runner and ImageMagick.

```sh
python3 platforms/nds/verify.py \
  --build build-nds/nds --melonds /path/to/melonds-runner \
  --fixtures /path/to/recordings --baselines /path/to/reference \
  --output build-nds/interpreter-replays
```

Fixtures are directories named for the route, with `replay.rec` and an
optional `save.srm`. The two action checkpoints share the `action` fixture.
The `menu-end` checkpoint is a passive boot and needs no recording.
The reference directory stores `wram.bin` and `top.png` per checkpoint.
For the default ROM-free cartridge, pass `--external-rom /path/to/actraiser.sfc`
and use a runner with `--sd-folder` support. For an embedded-ROM build the
checker uses its NitroFS fixture. The checker fixes the emulator to 4 MiB
and interpreter mode, requires an exact frame, compares WRAM and top-screen
pixels, and reports page-load counts.

## Hardware timing trace

Build a separate cartridge using the same local US ROM.

```sh
python3 platforms/nds/build.py --rom ar.sfc --embed-rom --hardware-trace \
  --output build-nds/hardware-trace
```

Run `ActRaiserDS-HardwareTrace.nds` from writable flashcart storage. Let the
title animation finish and wait for **HW trace saved** on the bottom screen.
The build saves a title trace automatically at guest frame 800. Press
**L + R + Select** immediately after a glitch or slowdown to append another
capture. Each capture includes the preceding 256 game frames and 512 VBlank
events. Copy `snesds-hw-trace.csv` from beside the cartridge or, if the
launcher did not pass the path, from the root of the card. The cartridge
bundles the SNES ROM and code overlays. Trace export uses the flashcart's
writable filesystem.

Frame columns separate game execution, guest scanout, DS video preparation,
and end-of-frame work. The idle column is VBlank wait time within scanout.
Overlay and ROM timings are included in those phases. The ARM7 underrun
counter records entries into DSP starvation. Timing columns use the DS bus
timer at 523,656 Hz. Compare equivalent gameplay sections on hardware and in
the emulator using those ticks rather than the host's wall clock.

Video flags are a bitmask. Bit 0 means a frame was pending, bit 1 means it
was committed, bit 2 means an active-scanout commit was deferred, bit 3
means Mode 7 was displayed, and bit 4 means its affine values use HBlank
DMA. An IRQ or re-arm scanline below 192 is inside the visible area. The DMA
masks show whether each channel was armed when sampled. They cannot tell
whether an individual scanline transfer reached the display registers.

A controlled boot failure can export the completed boot stages with the same
button chord. If the system freezes before it can write the card, photograph
the bottom screen or exception screen. The log has an end marker for each
complete capture.
