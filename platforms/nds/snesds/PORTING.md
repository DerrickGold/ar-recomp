# Porting a statically recompiled SNES game to Nintendo DS

Use the shared recompiler, runtime, and `snesds` platform code. Keep ROM-specific
configuration, input, interrupt entry points, and optional sound-driver shortcuts
in the game adapter.

## 1. Establish the reference

- Identify the region, revision, mapper, and headerless ROM hash. Save the
  compiler revision, bank configurations, and ordered dispatch observations.
  Reuse a working native-host build and its replay inputs when available.
- Record a boot checkpoint, title or menu checkpoint, first gameplay checkpoint,
  and one transition. Save the exact SNES frame, WRAM, pixels, and sound evidence.
  Add routes that exercise known hardware features and hidden code entries.
- Pass `--compact-code` to `v2regen regen` in the NDS build script. Keep
  the same ROM, bank configuration, and dispatch inputs as the reference.
  Save the generator command and check the build log for `compact code enabled`.
  Record variant counts and diagnostics for unresolved dispatch or decode limits.
  Run the replay checkpoints against the compact output.

## 2. Start with SPC on ARM7

- Build the shared ARM7 SPC700 and audio pipeline with the first cartridge.
  For a new or unknown driver, set `SnesDsGame.spc_live_ports` to ask the
  actual ARM7 SPC to answer CPU reads. The ring sends cycle advances and port
  writes in order. It only waives the port-write dwell after the SPC ran an
  acknowledged transaction and the CPU observed its echo.
- Individual live port accesses are the default. After validating a game
  against that path, set `SNESDS_SPC_BATCHING=polls` before sourcing
  `snesds/tools/env.sh` to batch recognized port-compare waits, or set
  `SNESDS_SPC_BATCHING=packets` to also batch payloads and tokens. Rebuild
  the game core and both ARM programs together when changing modes.
  Set `SNESDS_SPC_BATCHING=off` to use individual accesses.
- Packet mode also needs a verified upload-loop callback in
  `SnesDsGame.spc_packet_wait`. The shared backend sends its bounded chunks
  to ARM7 and retains the normal port path for other traffic. The callback
  owns the game's source pointer, token convention, and CPU continuation.
  Validate those details against the original loop before registering a
  callback for another driver.
- For a known driver, validate `SnesDsGame.spc_port_write` against the real
  driver before using it as a fast ARM9 reply policy. The actual SPC700 and
  audio output still run on ARM7. A null policy with live ports disabled
  leaves SPC execution on ARM9 for reference diagnostics.
- Track startup upload progress, SPC cycle count, real port replies, and ring
  stalls. Capture DS audio during the actual boot and game checkpoints. Verify
  the title music, effects, and at least one later sound-bank or scene
  transition. Live replies require interprocessor synchronization. Measure
  their cost before deciding whether the driver needs a faster policy.

## 3. Wire the game adapter and external ROM

For a DSP-1 cartridge, append `runtime-dsp1-sources.txt` to the base
`runtime-sources.txt` when assembling the ARM9 core source list. Use the
adapter to attach the firmware or translated program after ROM load.
Both manifests list paths relative to the snesrecomp-go runtime. Ports
with ordinary cartridges build the base manifest.

- Register reset and interrupt dispatch and implement the frame yield or
  polling seam used by the recompiled mainline. Validate NMI/IRQ transitions
  and coroutines against the host reference.
- Set `external_rom` to `fat:/<game>.sfc` and `external_rom_sha256` to
  the exact headerless ROM digest. Build with `ARDS_ROM_PAGING=1`,
  `ARDS_ROM_SHADOW=0`, and `SNESRECOMP_ROM_PAGING=1` in the runtime
  compilation so cartridge reads use the filesystem page cache.
- Package the default `.nds` without a ROM file in NitroFS. Inspect the
  packaged file table and boot the same cartridge with the ROM at the root
  of the DLDI SD card or emulator SD folder. Check that missing and
  mismatched ROM files fail startup clearly.
- Start with the shared PPU translator. Use a reference image at each
  checkpoint to catch unsupported modes, windowing, color math, and
  scanline effects. Keep any fixes that apply to other games in the shared
  platform code and add a replay that exercises the behavior.
- The shared DMA fast paths are on by default. They include mode 0
  `$2139` VRAM readback to contiguous WRAM, including full-bank transfers.
  Register observers, WRAM write hooks, and unsupported transfers use the
  per-byte path. For a DMA comparison build, pass `-DARDS_DMA_FAST=0` in
  `ARDS_CFLAGS`.

### Opt-in tiled-renderer features

These are off unless a game's build passes them in `ARDS_CFLAGS`, so a port that
does not need them compiles the renderer it had.

- `-DARDS_VIDEO_MODE0=1` shows Mode 0 bands: up to three of the mode's 2bpp
  layers on DS BG0-2, as 256-colour text layers with extended palettes. A
  racing game's horizon above a Mode 7 floor is the case it was written for.
  The layers reuse the Mode 1 tile areas, so a frame shows Mode 0 layers only
  when no line shows a Mode 1 layer, and switching between the two reconverts
  the tiles. Each layer has one DS priority (BG1/BG2 in front of BG3/BG4);
  per-tile priority is ignored. A fourth enabled layer is dropped and counted
  in `stats.layer_conflicts`.
- `-DARDS_OBJ_TABLES=2` handles a game that rewrites OAM part-way down the
  screen, as a split-screen game does for its lower view. Sprites of the first
  table show above the line where the rewrite took effect and sprites of the
  second below it, each with the OBSEL in force. When the second table's name
  base differs it gets the lower half of the DS OBJ grid, which costs 16 KiB of
  staging RAM. A sprite the boundary cuts through shows whole. The runtime
  counts OAM data writes in `g_sr_ppu_oam_gen` for this.
- With `ARDS_OBJ_TABLES=2`, `SnesDsGame.split_top` and `split_lower` replace the
  single 192-line crop with two 96-line bands while the game is rewriting OAM
  mid-screen: SNES lines `split_top..` on the upper half of the DS screen and
  `split_lower..` on the lower. Pick the bands from a reference frame so that
  each half keeps its HUD. The frame after the split screen starts or ends
  still uses the other crop.
- `-DARDS_VIDEO_M7_WINDOW=1` shows a fixed colour added to the Mode 7 floor
  inside the colour window, the technique behind a shape drawn by moving the
  window every line. The DS brightens BG3 inside WIN0/WIN1; the window edges
  ride the per-line Mode 7 table as a fifth word, since `WIN0H`/`WIN1H` follow
  BG3's affine registers. The DS scales towards white where the SNES adds, so
  the tint is close and not equal. Colour math on sprites is not reproduced.

Check each against a reference frame from the desktop build, and run another
port's replay after changing the shared renderer.

### Experimental GPU compositing

For the Mode 1 case with BG2, low-priority BG3, and OBJ on the main
screen and BG1 on the subscreen, pass `-DARDS_GPU_COMPOSITE=1` in
`ARDS_CFLAGS` for the ARM9 build. The GPU draws BG1 and the per-line
fixed-color fallback into BG0. The 2D engine adds the main BG3 or
backdrop to that plane. This experiment requires stable layer roles and
CGRAM over the visible lines and an indexed BG1 texture that fits in
VRAM D. Other frames use the standard tiled renderer.

Build a separate `-DARDS_RASTER_COMPOSITE=1` cartridge for the software
reference because both experimental paths use VRAM D. Compare 256×192
RGB555 pixels from the same captured scanout and measure emulated frame
time in interpreter mode. Keep SPC on ARM7 in both builds so the
fixture measures rendering work. `g_ards_gpu_frames` counts presented
GPU frames in the experimental build.

## 4. Fit and validate retail memory

- Measure ARM9 text, read-only data, static data, peak heap, stacks, and
  the platform's fixed cache and audio reservations. Start with compact
  generation and streamed ROM data. Consider packed instructions or native
  overlays for cold code, based on measured hot paths.
- Check every packed page against the real slot capacity after linking.
  Measure peak pinned slots, loads, and evictions during gameplay and
  transitions. Include indirectly entered and resumable code in the plan.
  `make_nds.sh` packs the linked images into the indexed `nitro:/pages.bin`,
  which the loader keeps open. Opening each image by name walks the NitroFS
  directory: with 1,728 images (288 pages for 6 slots) that lookup averaged
  6.4 ms of a 9.2 ms cold load, versus 0.2 ms for the archive index in the
  interpreter. The loader still reads loose `pXXXX-sN.bin` files when no archive
  is present.
- Stock-RAM builds keep the ARM7's 256 KiB decoded-sample cache in VRAM
  banks C and D, which the ARM9 maps to the ARM7 at startup. The 256 KiB of
  main RAM this frees is a second run of ROM cache pages below the audio
  area, and the bottom-screen console uses bank H. The composite renderers
  need bank D, so they are limited to expanded-memory builds. Confirm audio
  on real hardware: the emulator plays samples from ARM7-mapped VRAM, and a
  console has not been tested.
- A game whose SPC upload callbacks write ARAM directly should record those
  writes through the upload helpers and declare
  `RTL_GAME_AUDIO_CAP_SPC_UPLOAD_TRACKED_WRITES`. Otherwise each upload needs
  a 64 KiB before-image from the heap, and the runtime prints a warning and
  cannot forward the callbacks' changes to the ARM7 when that allocation
  fails. A callback that needs ROM bytes must read through the pager
  (`RtlReadRom`): paged builds have no resident ROM pointer.
- A game whose ROM is small enough can keep it whole in RAM: build the core
  without `SNESRECOMP_ROM_PAGING` and the ARM9 with `ARDS_ROM_PAGING=0`. Reads
  above `$8000` then index the image directly. Paged or not, the CPU bus takes
  those reads straight to the ROM offset without classifying the address first.
- Two generator and runtime options cut both time and size and are worth
  trying before any paging work: the compact shipping profile
  (`compact-code.json`, with `SNESRECOMP_COMPACT_SHIPPING=1` for the runtime, the
  generated code and the ARM9 build alike) and `SNESRECOMP_FAST_BUS`
  (snesrecomp-go `docs/PROJECT_INTEGRATION.md`, "Bus specialisation"). Check a
  shipping build's WRAM and pixels against the bring-up build on the desktop
  first: it has no trace to debug with.
- **ITCM.** `itcm_runtime.txt` lists the runtime functions every game's frame
  runs through: the scanline loop, plain returns, dispatch, the bus (about
  13 KB of the 32 KB). `itcm_compact.txt` adds the entry points only compact
  generated code calls (about 2 KB); a game generated without
  `--compact-code` lists `sr_call_enter` and `sr_call_leave` in its own list
  instead. Give the lists to the link, the port's own last, comma-separated,
  in `SNESDS_ITCM_LIST`. A `?` before a name marks a function only some
  configurations have. On one game the lists were 7% more frames in the same
  time; on another, whose list was already full, the rebuilt list and the
  runtime changes together were 9.5%. `-DARDS_SCANOUT_ITCM=1` adds the DS
  layer's per-line capture (about 0.7 KB). The linker fails when ITCM
  overflows: check the fit in `build/game/game.map`.
- `-DARDS_VIDEO_M7_TILE0=1` enables the experimental Mode 7 tile-zero
  backdrop. It uses the second affine background and an HBlank window to
  show tile zero outside a non-wrapping Mode 7 map when M7SEL requests it.
  The fill is skipped on lines where its mask overlaps the colour window
  in a way the DS windows cannot represent. Verify the port’s Mode 7
  scenes before enabling it.

- `SNESRECOMP_FAST_BUS` defaults to 1 here (bank-zero bus entry points; see
  snesrecomp-go `docs/PROJECT_INTEGRATION.md`). A port's `core.mk` raises it to
  2 for its runtime objects and shared compact code. Note that `ARDS_CFLAGS`
  reaches the DS layer's files only: a define for the runtime or the generated
  code goes through the port's `core.mk`.
- The line capture trusts `g_sr_ppu_reg_gen` and `g_sr_ppu_window_gen`: with
  neither moved, a line repeats the one before without being looked at. Port
  code that writes PPU register fields directly, mid-frame, must bump the one
  that covers the field (`platform_hooks.h`).
- `snesds_runtime_config.h` keeps a 64-entry ring of the guest blocks last
  run, which every block writes and which is only ever read out of a RAM dump.
  A port that does not use it can define
  `SNESRECOMP_BLOCK_TRACE_MODE=SNESRECOMP_BLOCK_TRACE_LATEST` for the core and
  the generated code: one store of the current block. On one game that was 2%
  more frames and 72 KiB less code.
- Run the ROM-free cartridge in melonDS interpreter mode with the retail
  memory map and verify the log reports 4 MiB and JIT off. Expanded-memory
  runs can isolate correctness problems during bring-up.
- Replay the reference routes and compare exact frame, WRAM, and top-screen
  pixels. Record sound checks, load counts, and gameplay FPS over sustained
  windows. Record transition delays separately. Check a DLDI-enabled
  flashcart on hardware before claiming hardware support.

## What is left

`snesrecomp-go/docs/OPTIMIZATION_HANDOVER.md` is the handover for speed and
size work across the runtime, the generator and this layer. Its sections D
(scanline, line capture, prepare), E (the DSP-1), F (ITCM and DTCM) and G (the
4 MiB fit) concern DS ports directly, and it gives the measurements, the
checks a change must pass, and the emulator's cost model.
