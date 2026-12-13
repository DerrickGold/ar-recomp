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

The cartridge is `build-nds/nds/ActRaiserDS.nds`. The terminal reports the main
build stages. See `build-nds/nds/build.log` for the detailed output from the
latest run. On failure, the terminal shows the failed command and its last
diagnostic lines.

The build generates the banks, links the ARM9 and ARM7 programs, and packs
the code overlays into one indexed NitroFS file, `pages.bin`. The input ROM is needed at build time to
generate the code. The default cartridge reads the matching headerless retail
US ROM from
`fat:/actraiser.sfc` at runtime. Put `actraiser.sfc` at the root of a
DLDI-enabled flashcart's SD card, or in the emulator's DLDI SD folder.

Set `-DAR_NDS_EMBED_ROM=ON` for a local test cartridge that bundles
`nitro:/rom.sfc`. The loader checks for this fixture before opening DLDI.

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

Enable `AR_NDS_FAT_SAVES` to try native SRAM persistence with DLDI
on a flashcart or emulator that supports it.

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
