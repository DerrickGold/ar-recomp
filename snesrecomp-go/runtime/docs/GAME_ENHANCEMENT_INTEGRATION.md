# Game enhancement integration {#game_enhancement_integration}

This guide is for a project that already runs recompiled SNES code and now
wants game-aware widescreen rendering, separated graphics layers, enhanced
audio, or replacement assets. The runner provides hardware mechanisms. The
game project provides meaning: world coordinates, finite map bounds, HUD
ownership, track identities, and the decompiled producers that create those
resources.

The key rule is simple: enhance the producer, not the final framebuffer. A
256-pixel SNES image does not contain the tiles that should exist beyond its
edges, and a stream of DSP writes does not contain a stable human-facing track
name. Recover that information from the game code and publish it through the
runner contracts.

## Public header boundary

All supported integration headers are under `runtime/include/snesrecomp`:

| Header | Intended consumer |
| --- | --- |
| `snesrecomp/runner.h` | Frontends, tools, and enhancement code using the versioned, capability-gated runner ABI |
| `snesrecomp/game.h` | The linked game's immutable identity, lifecycle, execution, state-provider, and audio module tables |
| `snesrecomp/game_runtime.h` | Low-overhead synchronous helpers for the linked game frame loop and instrumentation |
| `snesrecomp/game_audio.h` | Callback-lifetime DSP/SPC routing and extension contexts |
| `snesrecomp/spc_upload.h` | Generic SPC upload parsing and the bounded upload transaction |
| `snesrecomp/game/cpu.h` | `CpuState` and the generated 65816 function ABI |
| `snesrecomp/game/runtime.h` | Generated-code memory, register, frame, and audio entry points |
| `snesrecomp/game/bootstrap.h` | Frontend runner lifecycle and `RtlGameModule` registration |
| `snesrecomp/game/compiled_entry.h` | `RecompCompiledEntry`, the compiled wrapper facts passed to `source` HLE hooks and SPC upload contexts |
| `snesrecomp/game/generated_support.h` | Watchdog, recompiled-call-stack, block-history, and tail-call support emitted C depends on |
| `snesrecomp/game/snes_regs.h` | Stable SNES MMIO addresses used by decompiled/HLE game code |
| `snesrecomp/game/apu_sync.h` | Generated-code APU synchronization constants and entry points |
| `snesrecomp/game/runtime_constants.h` | Fixed capacities shared by generated runtime structures |
| `snesrecomp/game/trace.h` | Generated-code trace hooks and no-trace inline forms |
| `snesrecomp/game/types.h` | Fixed-width generated-code support types |
| `snesrecomp/host/launcher.h` | Optional portable ROM loading and launch-path helpers |
| `snesrecomp/support/*.h` | Stateless file and checksum helpers |

Do not include anything from `runtime/src`, `runtime/src/snes`, or an
`*_internal.h` file. Those headers describe implementation state and can change
without notice. Legacy short-header forwarders have been removed; current
recompiler output includes the namespaced headers directly.

Frontend code normally needs `game/bootstrap.h`; generated banks and HLE glue
need `game/generated_support.h`. Keeping them separate prevents ordinary host
integration from accidentally depending on watchdog rings or the recompiled
call-stack implementation.

For a source build, `runner.cmake` exports:

- `SNESRECOMP_RUNNER_SOURCES` for one dedicated static-library target;
- `SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS` for authored game/frontend code;
- `SNESRECOMP_RUNNER_PRIVATE_INCLUDE_DIRS` for compiling that library only; and
- `snesrecomp_configure_runtime_target()` to apply the supported public/private
  include boundary and portable build options.

Compile runner sources into a static library and link the game to it. Do not
add runner sources or private includes to the game target. An installed or
vended SDK exposes the same boundary as `snesrecomp::runtime` and does not
require `runtime/src` at all.

For capability-to-function mapping, table extents, result codes, threading,
and pointer lifetime rules, use [`API_REFERENCE.md`](API_REFERENCE.md).

## Base game registration

Register one immutable `RtlGameModule` before `SnesInit`. Identity and
execution are required. Add lifecycle, state-provider, and audio tables only
when their capability bits are present. Every table and string must remain
alive until shutdown.

```c
#include "snesrecomp/game/bootstrap.h"

static const RtlGameIdentity kIdentity = {
  .struct_size = RTL_GAME_IDENTITY_V1_SIZE,
  .game_id = "my_game",
  .display_name = "My Game",
  .save_name_prefix = "save",
};

static const RtlGameExecutionApi kExecution = {
  .struct_size = RTL_GAME_EXECUTION_API_V2_SIZE,
  .run_frame = RunOneFrameOfGame,
  .draw_ppu_frame = DrawEnhancedFrame,
};

static const RtlGameModule kGame = {
  .abi_version = RTL_GAME_MODULE_ABI_VERSION,
  .struct_size = RTL_GAME_MODULE_V2_SIZE,
  .capabilities = RTL_GAME_MODULE_CAP_IDENTITY |
                  RTL_GAME_MODULE_CAP_EXECUTION,
  .identity = &kIdentity,
  .execution = &kExecution,
};

bool RegisterMyGame(void) {
  return RtlRegisterGame(&kGame) == SR_RESULT_OK;
}
```

Use the lifecycle `runner_changed` callback to bind long-lived enhancement
objects to the opaque `SrRunnerHandle`. Treat the mutable ROM pointer in the
initialization callback as callback-scoped. Never retain it.

## What must be decompiled for widescreen

Start with a correct authentic renderer. Widescreen should be a semantic layer
above it, not a replacement for SNES timing, HDMA, windows, color math, or
priority rules.

For each scene family, locate and decompile these producers:

1. **Camera producer.** Find the game variables and routines that compute the
   world-space camera, scroll registers, shake, scripted locks, and room
   transitions. Do not infer the camera only from the final PPU register: many
   games add row effects or wrap a smaller hardware value around a larger world
   coordinate.
2. **Background tile producer.** Find the routine that converts a world or room
   coordinate into a tilemap entry and the code that streams columns/rows into
   VRAM. Recover the source map dimensions, metatile expansion, palette and
   priority bits, empty/out-of-bounds policy, and any per-room indirection.
3. **Extent producer.** Identify finite room edges, wraparound maps, clamps,
   split-screen bands, and rows that deliberately move differently. These
   decisions belong to the game, not the generic PPU.
4. **Object producer.** Find where game entities become OAM entries. Preserve
   an unwrapped or camera-relative X position before the SNES truncates it to
   nine bits. Identify HUD-owned OAM ranges separately from world objects.
5. **Raster-effect producer.** Identify IRQ/HDMA tables that change scroll,
   mode, windows, mosaic, or color math within a frame. Publish row bands or
   let runner-owned scanout execute HDMA; do not assume the whole screen shares
   the register values seen at VBlank.

This is the part an integrator cannot skip. Repeating the visible 32x32 or
64x64 hardware tilemap may be acceptable for a deliberately repeating scene,
but it cannot reconstruct a finite world that the game has already scrolled
out of VRAM. Stretching edge pixels or copying the last tile produces the
smearing and false geometry this API is designed to avoid.

## Widescreen frame flow

Perform enhancement work on the emulation thread at the draw safe point:

1. Call `reset_ppu_frame_state` to clear transient captures, OBJ relocation,
   and Mode-7 override state without unbinding persistent host surfaces.
2. Build an `SrPpuFramePolicy` and apply BEGIN. This atomically establishes the
   horizontal/vertical budget, layer clamp/mirror/repeat/normal-scroll masks,
   row bands, vertical clips, capture padding, and HUD split geometry. The
   linked hot path may use `RtlGameApplyPpuFramePolicy`; other consumers use
   `SnesRunnerApi.apply_ppu_frame_policy` with the current lifetime generation.
3. Publish game-owned virtual tile providers with
   `replace_ppu_virtual_tilemaps` and finite bounds with
   `update_ppu_layer_extents`.
4. If exact fallback policy depends on which providers were accepted, apply
   the same budget again with `SR_PPU_FRAME_POLICY_FINALIZE`. FINALIZE preserves
   the providers and extents installed after BEGIN.
5. Publish camera-relative object metadata with `update_ppu_obj_metadata` and,
   when comparison rendering needs it, authentic per-row camera values with
   `update_ppu_authentic_camera`.
6. Bind persistent host-owned output buffers with `bind_ppu_output_surface`,
   then claim separated BG/OBJ captures or a Mode-7 override.
7. Run composition inside `visit_ppu_frame_transaction`. Its snapshots,
   VRAM/CGRAM/OAM borrows, and writable surfaces are coherent and valid only
   for the callback. Use bounded services such as OBJ resolve/raster and
   compare/exchange rather than casting a component handle.
8. Call `run_ppu_scanout`. The runner owns scanline progression, `$420C` state,
   HDMA effects, margin hold behavior, and vertical IRQ scheduling. Leave
   `hdma_suppress_mask` zero for authentic behavior. Enhancement code may set
   bits to suppress hardware-armed channels, but cannot arm a channel or mutate
   the register state. The game callback owns only the recompiled CPU's IRQ
   handler.

Horizontal margin modes answer different questions. `CENTERED` reserves the
configured wide allocation while keeping native-width rasterization centred;
the characteristic result is a wide canvas with a 256-pixel image in its
middle. `AVAILABLE` exposes the requested side pixels to ordinary rasterization.
Vertical margins have no reservation mode: nonzero top/bottom fields are exact
rows that scanout renders with live PPU state. They do not require a virtual
provider for resident VRAM content, but remain subject to forced blank,
brightness, layer enables, and finite extents.

For margin diagnostics, initialize the entire bound capacity to a distinctive
non-black sentinel before the target frame. First prove every expected output
row changed; then compare exact content while moving the camera so stale rows
cannot pass as correct. Gate any logging on an explicit steady-state predicate
or target frame range, never on the first N occurrences after boot.

Every request must check the required capability bit, API extent, return value,
and generation. A borrowed pointer is not a cache. Persistent game-side source
maps and provider `user_data` remain game-owned and must outlive the frame in
which they are published.

### HD Mode-7 canvas replacements

Use `claim_ppu_mode7_override` for artwork attached to the affine BG1 canvas,
not a screen-space rectangle. The game identifies a half-open rectangle in the
1024x1024 canvas and supplies straight-alpha `0xAARRGGBB` pixels. Keep them
immutable and alive through scanout. Bind `SR_PPU_OUTPUT_MODE7` first, with a
1x..4x output scale and enough pitch/height for the configured margins; both
the buffer and its capacity remain host-owned. Reclaim the image each frame
after `reset_ppu_frame_state`. Set `wrap` only when repeated canvas instances
should also use the replacement.

Runner-owned scanout samples the replacement using each scanline's live
matrix, scroll and flips, so HDMA animation is preserved. Windows, mosaic,
OBJ/EXTBG priority, color math, brightness and blanking still apply. The
native main and authentic surfaces remain unchanged. Query the Mode-7
surface's actual pitch, origin, scale and height with `query_ppu_surfaces`;
do not assume the allocation and visible extents are identical.

The exported surface contains **fully composited opaque pixels** inside the
replacement footprint, including cleanup of the native image's coarse edges.
Source transparency reveals the scene beneath BG1, not the old BG1 artwork.
Other output pixels are transparent. Composite this surface over the main
image once; do not apply brightness or color math a second time. A later
scanout clears stale rows after the claim is removed. A capture that removes
BG1 from the main scene takes precedence over this replacement.

`query_ppu_state` samples the live registers at the instant of the call. A
between-frame query commonly observes the VBlank configuration (including
forced blank or DMA-oriented layer enables); it does not describe the register
timeline that produced the preceding image. Use runner-owned scanout and
frame-transaction state for composition. Diagnose raster effects with
scanline/HDMA/IRQ evidence rather than interpreting one snapshot as a whole
frame.

OAM uses two deliberately different storage views: `SR_MEMORY_OAM` is 256
host-native words from `borrow_u16_memory`, while `SR_MEMORY_HIGH_OAM` is 32
bytes from `borrow_memory`. Always check `SrResult`; the wrong API/region pair
returns `SR_RESULT_UNSUPPORTED` and a cleared output descriptor. Prefer
`visit_ppu_frame_transaction` when both tables are needed—the transaction
already supplies coherent `oam` and `high_oam` views together. Sprite X bit 8
and size come from high OAM, so inspecting the low table alone is incomplete.

## Diagnosing frame progress

Do not infer the game's hardware phase from the start of a host frame. SNES
execution is cyclic, and a host adapter may cut that cycle before the body or
before NMI while preserving the same hardware relationship. The linked-game
timing calls expose latch transitions; they do not select the cut. Recover the
game's synchronization rule before choosing the adapter order.

For deterministic speed or frame-slip bugs, count unqualified actual NMI ENTER
events with an `SR_EVENT_MASK_INTERRUPT` observer—not the runner-qualified
TRANSITION—and count the game's main-loop/frame-gate release at the recovered
producer. Report both cumulative counts and their ratio over an explicit
steady-state frame range. A stable ratio such as exactly one release per two
NMIs is evidence of a game-state gate, whereas elapsed host time alone cannot
distinguish that from performance. The runner can count emitted NMI events, but
the meaning and address of a frame-gate variable remain game-owned; do not put
those addresses in shared runtime code.

Capture HOST_TICK, GAME_SLICE, SCANOUT, and interrupt events over an explicit
steady-state range. TRANSITION means the runner changed the NMI latch; it is not
proof that the handler ran. CALLBACK brackets the scanout IRQ callback at its
exact line; unqualified interrupt events should bracket the game's actual
handler. Join that dynamic sequence to decoded `xref` results for the recovered
frame gate, IRQ selector, and HDMA-table producers. Decide which body generation
the scanout must consume, then validate the chosen schedule with deterministic
state and presentation hashes. The runner deliberately does not guess this
from block counts, `forceNmi`, or the presence of a raster IRQ.

When inspecting recent generated blocks directly, call
`sr_block_history_available()` before `sr_block_history()`. The latter returns
the number copied into the caller's bounded buffer; the former reports how many
entries the 1024-entry ring currently retains, making truncation explicit.

## Implementing a virtual tile provider

`SrPpuVirtualTilemapBinding.lookup` is the correctness path. Given signed world
tile coordinates, return `SR_PPU_VIRTUAL_TILE_FOUND` with the exact SNES
tilemap word that the original producer would have placed in VRAM,
`SR_PPU_VIRTUAL_TILE_TRANSPARENT` for an intentional finite-world gap, or
`SR_PPU_VIRTUAL_TILE_FALLBACK_AUTHENTIC` to sample the resident VRAM tilemap
for that displayed point. Existing boolean callbacks retain their old meaning:
false is transparent and true supplies a tile. Keep metatile decoding and
room-specific semantics in the game project.

Once correct, implement `lookup_span`. Scanout commonly asks for adjacent
tiles, so returning a contiguous or fixed-stride run avoids a callback for each
pixel/tile. `band_lookup` is an optional fast path for priority/depth grouping;
it must agree with the scalar result. Never make the scalar callback a slow
framebuffer search—it should index already-decoded game data. A nonzero span
with null entries is transparent. At a boundary requiring authentic fallback,
return zero so scalar lookup decides that coordinate.

Publish finite extents from known world data independently of provider hit
counts. BEGIN leaves unpublished extents available; clamping an extent until a
provider has already served a tile creates a caller-side bootstrap cycle. Leave
the extent available, or publish an intentionally broad diagnostic bound, while
calibrating a new provider.

`snesrecomp/runner/ppu_diagnostics.h` provides an optional caller-side census
for scalar providers. Reset it on the explicit target frame, record each lookup
result, and require `sr_ppu_virtual_tile_census_finish` to return
`SR_RESULT_OK`; `SR_RESULT_UNAVAILABLE` means the diagnostic did not run. The
reported minima and maxima are observed request coordinates, not a semantic
camera or authored world bound.

Useful validation for every provider:

- scalar and span answers agree at negative, zero, boundary, and wrapped
  coordinates;
- authentic-width output is unchanged when the provider is enabled;
- left and right margins agree with a camera moved to the same world positions;
- finite rooms stop cleanly while intentional wraparound maps repeat;
- per-row scroll/HDMA scenes are tested above and below every band transition;
  and
- portable builds are benchmarked separately from architecture-specific SIMD.

## Sprites, HUD, and separated layers

OAM alone is insufficient for wide world placement after the game has wrapped
an X coordinate. Publish exact or camera-relative positions while decompiling
the entity-to-OAM producer. Use runner constants for SNES wrap behavior and
keep HUD ranges explicitly screen-relative.

Separated capture is ownership based. A successful overlay claim owns that
source for the frame; a conflicting claim returns `SR_RESULT_BUSY`. Use
compare/exchange when temporarily replacing another known capture policy, and
restore only the value you actually observed. Flags describing color math,
subscreen participation, and removal from the authentic image are part of the
claim—do not repair transparency later by guessing from RGB values.

For 3D or HD composition, bind caller-owned surfaces once and write directly
inside the frame transaction. Avoid copying full framebuffers between game and
runner. Derived OBJ parts and rasters use caller-provided buffers so the runner
can remain allocation-free on the hot path.

## Custom composition and high-refresh presentation

A custom renderer does not replace the runner's hardware ownership. Execute the
game, PPU scanout, HDMA, raster IRQs, and audio progression exactly once per
emulated tick. After that transaction completes, a frontend may present the
same immutable result any number of times at the host display cadence. A
presentation-only iteration must not call the game, `run_ppu_scanout`, an IRQ
callback, or an audio-advancement operation again.

The public ABI supports custom composition as a set of mechanisms rather than
as one custom-renderer callback:

| Need | Runner mechanism | Integration-owned decision |
| --- | --- | --- |
| Wider resident backgrounds | Frame policy, fill/motion bands, and layer extents | Which world is finite, repeating, clamped, or mirrored |
| Background data beyond resident VRAM | Virtual tilemap providers | Game map decoding, camera identity, and unloaded-world policy |
| Independently composited BG/HUD/OBJ planes | Overlay captures and caller-owned surfaces | Plane grouping, depth, projection, and presentation layout |
| Sprites outside the native viewport | OBJ metadata plus resolve/raster services | Stable entity identity and unwrapped world position |
| A replacement affine scene | Mode-7 BG1 canvas override | Replacement pixels, canvas bounds, and game-specific activation gates |
| Native fallback and comparison | Authentic surface and optional presentation digest | Acceptance ranges and intentional differences |
| One coherent preparation point | PPU frame transaction | Any durable copy or host-renderer resource built from the callback borrows |

There are two useful interpolation strategies, and neither requires the runner
to own presentation cadence:

1. **Image-plane interpolation.** Retain previous/current copies of selected
   caller-owned BG, OBJ, or residual surfaces; estimate or publish motion; and
   synthesize an intermediate host texture. This is the more generic strategy.
   The runner has already performed SNES priority, window, mosaic, color-math,
   and HDMA work. Reject a discontinuous pair per plane and present the exact
   current plane when motion is unavailable.
2. **Semantic rerasterization.** Retain the game data needed to reconstruct a
   scene, match entities to stable game-owned producers, interpolate verified
   coordinates or transforms, and rasterize again for presentation. Room
   formats, entity identities, animation continuity, effect geometry, and
   interpolation eligibility remain in the game project. Use current artwork
   for a moved entity and snap births, deaths, ambiguous matches, large jumps,
   or incompatible modes rather than cross-fading unrelated pixel art.

`query_ppu_state` and `SrPpuScanoutLineContext.state` are instantaneous views.
The scanline callback is opt-in diagnostic observation of its declared BEFORE
or AFTER_HDMA phase; it is not a retained, replayable description of a
completed frame. Likewise, a frame transaction provides coherent VRAM, CGRAM,
OAM, state, and surface borrows at one synchronous point, not 224 immutable
memory generations. A project that records additional game-owned snapshots for
its renderer or offline tests owns their storage and format. Do not include a
private `snes/ppu.h`, copy a concrete `Ppu`, or infer that the runner has
promised a full raster-history API. If multiple games demonstrate a missing
hardware observation, add a bounded public value or callback-lifetime borrow
instead of publishing the private layout.

Keep the previous/current presentation pair outside portable CPU, PPU, APU,
and save-state data. Invalidate it on load/reset, geometry or scene-family
change, forced blank, missing capture, turbo/catch-up discontinuity, and any
other condition under which the two images do not describe one ordinary visual
interval. Calculate the interpolation phase from the frontend's monotonic
presentation clock and the actual number of elapsed emulated ticks; do not
derive it from an assumed 60 Hz display.

Validation must include all of the following:

- `alpha == 1` endpoint output exactly matches the ordinary current
  presentation in the native centre except for explicitly declared
  replacements;
- intermediate presentation does not change WRAM, CPU, APU, IRQ, HDMA, input,
  or logical frame counters;
- unsupported planes, lines, effects, and objects visibly fall back to the
  exact current result rather than stale retained content;
- scene transitions, animation changes, pause, turbo, save/load, and dropped or
  coalesced emulation ticks invalidate unsafe pairs; and
- performance is measured separately for simulation/scanout, pair analysis,
  synthesis, upload, and completed presentation at the requested display rate.

Normal frames should leave scanline diagnostic callbacks null. Do not copy full
VRAM/CGRAM/OAM images per line, compress captures, write files, poll environment
variables, or acquire cross-thread locks on the emulation/render hot path merely
to make an optional custom-renderer diagnostic convenient.

## Enhanced audio integration

The baseline SPC700 and S-DSP path requires no game-specific audio code. Add an
`RtlGameAudioApi` only for semantics the hardware stream cannot provide by
itself.

The usual discovery workflow is:

1. Find the main CPU routine that uploads the sound driver and sample banks.
   Implement the bounded SPC upload callbacks at that already-synchronous safe
   point; use `SrSpcUploadContext` rather than accessing an APU/SPC structure.
2. Decompile the game's music/SFX command protocol: ports used, command bytes,
   track IDs, bank changes, fades, and stop/resume behavior. Record stable game
   events before they collapse into generic DSP register writes.
3. Trace the driver code that assigns the eight hardware voices. Use DSP-write
   routing callbacks to classify voices as music, SFX, or unclassified. Restore
   classifications from ARAM in the state-loaded callback.
4. If the project supports extended voices, use the bounded operation callback
   in `RtlAudioExtensionContext`. Do not retain its ARAM pointer or mutate DSP
   internals directly.
5. Keep the semantic track catalogue in the game project: stable ID, display
   name, expected upload/command signature, loop metadata, and replacement
   asset path. The runner should not contain title-specific track names.

Replacement playback should subscribe to those recovered semantic events and
apply music/SFX bus gains, original-music muting, and any unclassified-source
startup fallback through `configure_audio_mix`. Preserve a portable fallback
through the original SPC/DSP path. Diagnostics that need resolved KON evidence
should subscribe to `SR_AUDIO_TRACE_DSP_KEY_ON`; do not install a DSP callback
or read the runner's private APU clock. Preview extraction is a separate offline
tool: it may run the portable audio core and emit WAV files, but the browser/UI
does not need an SPC player and the runtime ABI does not need to expose live SPC
layout.

Extended voices are numbered as a natural continuation of the native bank:
8..15, 16..23, 24..31, and 32..39. Each group is a hardware-shaped eight-voice
bank, so pitch modulation never crosses a group boundary. Global timing/noise
state is mirrored from the visible native bank, and all enabled extended echo
sends feed the one native echo-memory pass. Route registers and KON/KOFF/EON
through the bounded operations; the implementation preserves the same
slot-level timing and serializes every bank.

The runtime owns APU progress once per game tick. `RtlRunFrame` advances a
17,088-slot target after the game slice, while `RtlRenderAudio` may satisfy some
or all of that target first. A headless frontend does not need to render and
discard PCM merely to keep the SPC alive. Do not add wall-clock catch-up or
call `RtlAdvanceApuTimeline` in addition to `RtlRunFrame`. `RtlRenderAudio`
locks its own bounded DSP production and mix regions, so the host callback must
not wrap the whole render/volume/device-submit path in another APU lock.

Validate audio with original-only, replacement-only, and mixed output; rapid
track changes; save/load during a note and fade; pause/turbo; all known upload
variants; and an unknown track ID that falls back safely.

## Common integration mistakes

- **Framebuffer extrapolation instead of producer recovery:** creates repeated,
  smeared, or contextually wrong margin tiles.
- **Using one frame-wide register snapshot for an HDMA scene:** breaks rows
  whose scroll/window/color state changes during scanout.
- **Ignoring a borrow result:** turns an explicit `SR_RESULT_UNSUPPORTED`
  width/region mismatch into an apparently empty OAM census.
- **Mirroring `$420C` into a scanout request:** duplicates hardware state in the
  game layer and can drift across reset/load. The runner already owns it; use a
  zero suppress mask and `query_dma_state` for diagnostics.
- **Treating `CENTERED` as available scenery:** produces a correctly wide
  allocation with a native-width image in its centre. Select `AVAILABLE` when
  the normal rasterizer should own those side pixels.
- **Measuring only non-black occupancy:** confuses untouched storage, written
  black, correct content, and stale content. Use a sentinel, exact expected
  pixels, and a camera change on the steady-state frame.
- **Retaining transaction borrows:** becomes invalid after callback return or a
  generation-changing mutation.
- **Publishing a provider before frame-policy BEGIN:** BEGIN intentionally
  clears previous-frame providers and extents.
- **Deriving finite extents from provider hits:** can prevent the first lookup
  that was supposed to prove the extent. Publish known bounds independently or
  leave them available during calibration.
- **Treating a silent provider census as success:** zero requests means the
  diagnostic did not run. Finish the census and handle `SR_RESULT_UNAVAILABLE`.
- **Wrapping sprite X before publishing metadata:** loses the world position
  needed to place an object in a margin.
- **Running scanout for every interpolated presentation:** advances HDMA, raster
  IRQs, and the modeled beam more than once per emulated tick.
- **Treating OAM slots as durable entity identities:** interpolates unrelated
  occupants after slot reuse, animation remapping, birth, or death. Semantic
  matching belongs to the game producer; uncertain matches must snap.
- **Treating one scanline callback as a completed raster history:** confuses an
  instantaneous callback phase with retained per-line memory generations.
- **Treating every DSP voice as music:** suppresses or replaces sound effects.
- **Putting game IDs or ROM addresses in the runner:** makes the core less
  reusable and prevents another game from using the same mechanism.
- **Including private runner headers:** couples the game to concrete layouts and
  bypasses lifetime, ownership, and validation rules.

## Recording input and checkpoints

Use the shared `snesrecomp/runner/replay.h` container for new recordings and
`query_semantic_digest` for runner-hardware checkpoints. The replay container
owns host-tick ordinals and effective packed controller inputs; a game may add
its own logical-frame counters to adjacent diagnostics but must not substitute
them for the generic ordinal. Request presentation capture through
`SR_PPU_SCANOUT_CAPTURE_PRESENTATION_DIGEST` only on checkpoint frames; the
digest is returned by that exact scanout in `SrPpuScanoutResult`, not by a
later cached-state query. A valid all-black canvas still produces a valid
digest—absence and black output are not the same condition. Game-owned native
extension state is outside the runner semantic schema and needs its own
canonical checkpoint contribution when it affects emulation.
