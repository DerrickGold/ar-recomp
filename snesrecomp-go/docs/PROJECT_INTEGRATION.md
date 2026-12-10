# Project integration

This guide describes the contract between the shared `snesrecomp-go` module
and a per-game project. The toolchain is game-agnostic; ROM knowledge, authored
configuration, frontend code, and game-specific runtime policy stay in the
game repository.

For the graphics-producer, widescreen, separated-layer, and enhanced-audio
workflow, continue with
[`GAME_ENHANCEMENT_INTEGRATION.md`](../runtime/docs/GAME_ENHANCEMENT_INTEGRATION.md).

## Recommended layout

```text
MyGameRecomp/
├── CMakeLists.txt
├── game.sfc                    # user supplied; never committed
├── recomp/
│   ├── bank00.cfg              # one file per configured LoROM bank
│   ├── bank01.cfg
│   └── funcs.h                 # generated; never committed
├── src/
│   ├── gen/                    # generated C; never committed
│   ├── main.c                  # host frontend and ROM verification
│   ├── config.h                # optional project/frontend configuration
│   ├── config.c
│   ├── game_cpu_infra.c        # RtlGameModule registration
│   └── game_rtl.c              # frame loop, interrupts, HLE hooks
└── snesrecomp-go/              # this module
```

The module may instead be a sibling checkout or submodule. Do not rely on a
particular relative path: set `SNESRECOMP_GO_ROOT` in CMake and pass explicit
CLI paths so either arrangement works.

## Generation pipeline

For end users and cross-platform automation, `snesbuild` owns the ordered
pipeline and all sidecars:

```sh
snesbuild regen --root . --rom game.sfc
snesbuild build --root .
# or: snesbuild all --root . --rom game.sfc
```

This path uses no shell utilities. A downloaded `snesbuild` binary also needs
no Go installation. The individual `v2regen` commands below remain useful for
CI composition and recompiler development.

Build one binary and reuse it for every stage:

```sh
mkdir -p build
(cd snesrecomp-go && go build -o ../build/v2regen ./cmd/v2regen)

build/v2regen regen \
  --rom game.sfc \
  --cfg-dir recomp \
  --out-dir src/gen \
  --funcs-out recomp/funcs.h \
  --jobs 8

build/v2regen stub-census --gen-dir src/gen
```

## Optional native modules

An authored manifest with `module = true` builds a desktop shared library
instead of an executable. Pass it to `snesbuild build --hermetic --manifest
path/to/module.ini`, with separate `--generated-dir`, `--funcs-header` and
`--build-dir` paths. Source and include entries remain relative to the project
root. A module is reported as the `game-binary` artifact, using the target's
`.dll`, `.dylib` or `.so` extension and no `lib` prefix.

Modules use PIC and hidden symbols. The game must explicitly export its host
ABI and implement `sr_native_module_abort` for the module's generated/runtime
abort boundary. Linux also binds internal references locally. Keep runtime
objects and generated symbols private: sharing the executable's mutable
runtime state would mix the two games.

Private builds force-include `snesrecomp/support/native_module.h` to declare
the abort hook with C linkage before C++ standard headers import it. The hook
does not return; a C++ implementation must also be `noexcept`.

Binary SDK distributions must also include the runtime archive produced by
`snesbuild runtime archive --private-module`; its filename has `_module`
before the archive extension. A module never links the ordinary executable
runtime archive. Development builds can fall back to runtime sources, but a
source-free SDK needs this separate private archive and the public headers.

The experimental `regen` flags `--experimental-proven-analysis`,
`--experimental-stored-targets` and `--experimental-internal-tails` are
available for isolated module generation. They require a generated output
directory separate from the canonical `src/gen`; established game generation
does not opt into them automatically.

## Machine process contract

External project installers must request `--event-format jsonl` on `regen`,
`build`, `toolchain`, and `install`. In that mode stdout contains exactly one
JSON object per line; human and child-process output is carried inside escaped
`diagnostic` events. Exit status remains authoritative.

Every object has `"schema":"snesbuild-event"` and `"version":1`. Version 1
defines `phase`, `progress`, `artifact`, and `diagnostic` event types. Progress
events include a phase plus completed/total units. Artifact events include a
kind and absolute path; hermetic builds report `game-binary`, and install
reports the installed `game-binary`, `launcher`, and any `shared-library`
artifacts.

```sh
snesbuild regen --root . --rom game.sfc --event-format jsonl
snesbuild toolchain fetch --root . --event-format jsonl
snesbuild build --root . --hermetic --event-format jsonl
snesbuild install --root . --binary /absolute/build/MyGame \
  --rom /absolute/game.sfc --destination /absolute/playable \
  --event-format jsonl
```

Consumers must reject an unknown schema or version and must not infer artifact
paths or progress from diagnostics. Cancellation should terminate the
`snesbuild` process tree so compiler children do not survive their orchestrator.

`regen` writes bank translation units, `dispatch_v2.c`, and
`unresolved_stubs_v2.c`. It converges cross-bank discovery and variant routing
before replacing output, preserves deterministic source order across workers,
and removes stale bank parts when the translation-unit split changes.

A bank of 4 MiB or more of generated source is split into stable $800-byte PC
chunks (`bankXX_partNN_v2.c`). A chunk whose function source exceeds the unit
limit (`--max-unit-kib`, default 4096, `0` to disable) is divided further. Its
PC range is halved at fixed, aligned points until each piece fits, giving
`bankXX_partNN_PPPP_v2.c` units named by their first PC. Aligned boundaries
mean an edit rarely moves one. Division moves whole definitions and nothing
else: every member of a resumable region stays with its private body, and
bodies, aliases, dispatch registration, M/X routing and continuations are
unchanged. A single function or region larger than the limit stays whole, and
regen names it in its output. Direct
`v2regen regen` keeps header output opt-in; pass `--funcs-out` as above to emit
the matching declaration header in the same command. When omitted, it prints
the exact `sync-funcs` next step rather than leaving the later missing-header
failure unexplained. The higher-level `snesbuild regen` always synchronizes the
header.

`stub-census` covers unresolved gotos, dispatch bounds, unresolved indirect
jumps, inline invalid-target traps, and target bodies in
`unresolved_stubs_v2.c`; it collapses M/X variants to logical sites/targets.
`link-audit` answers a different question: it follows generated/source
references and reports trap-containing functions as live or orphan. Its trap
classification covers unresolved gotos, computed indirect jumps, dispatch
bounds, and unresolved target stubs. Function counts can exceed the logical
site count when multiple reachable M/X variants contain the same trap. Missing
exact-M/X guards are reported on a separate line: they are fail-closed width
safety checks, not additional unresolved-control-flow sites. A reachable guard
still requires replay coverage, and `[missing-mx-variant]` belongs in every
release replay manifest's hard-diagnostic list.

Use strict `regen` and `stub-census` in CI. During initial bring-up,
`regen --allow-stubs` writes all output while reporting unresolved control flow;
that flag is a diagnostic escape hatch, not a release mode.

Recommended additional gates are:

```sh
go -C snesrecomp-go test ./...
build/v2regen link-audit --gen-dir src/gen --src-dir src \
  --runtime-dir snesrecomp-go/runtime/src
build/v2regen rts-webs --rom game.sfc --cfg-dir recomp --suggest
```

## CMake integration

`runtime/runner.cmake` exports a source list, two include classifications, and
a target configuration helper:

- `SNESRECOMP_RUNNER_SOURCES`: shared C11 runtime sources plus the private
  C++20 S-DSP accuracy translation units.
- `SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS`: supported namespaced SDK headers.
- `SNESRECOMP_RUNNER_PRIVATE_INCLUDE_DIRS`: runner implementation headers.
- `snesrecomp_configure_runtime_target(target)`: applies the public/private
  boundary, public C11/private C++20 requirements, SIMD selection, and bitset
  configuration.

Ordinary optimized builds retain the supported runner event/audio observer
services. The project-owned runtime JSONL/watch consumer is optional:
`SNESRECOMP_ENABLE_TRACE_RECORDER=ON` compiles it and enables the
`SNESRECOMP_TRACE_FILE`, `SNESRECOMP_TRACE_WATCH_FILE`, and
`SNESRECOMP_TRACE_CHANNELS` controls. Leave it off in play and packaged builds
to remove its formatter, ring, and generated entry/call probes.
`SNESRECOMP_ENABLE_TRACE=ON` adds deep generated-CPU opcode/boundary
instrumentation, local trace rings, and a link stub, and implies the runtime
recorder. The historical TCP debug server was intentionally not carried into
the independent runner.

```cmake
cmake_minimum_required(VERSION 3.16)
project(MyGameRecomp LANGUAGES C CXX)
set(CMAKE_C_STANDARD 11)

set(SNESRECOMP_GO_ROOT "${CMAKE_SOURCE_DIR}/snesrecomp-go")
include("${SNESRECOMP_GO_ROOT}/runtime/runner.cmake")

find_package(SDL2 REQUIRED)
file(GLOB GAME_GEN_SOURCES CONFIGURE_DEPENDS
     "${CMAKE_SOURCE_DIR}/src/gen/*.c")
if(NOT GAME_GEN_SOURCES)
  message(FATAL_ERROR "Run the project regeneration script before building")
endif()

add_library(snesrecomp_runtime STATIC
  ${SNESRECOMP_RUNNER_SOURCES})
snesrecomp_configure_runtime_target(snesrecomp_runtime)
add_library(snesrecomp::runtime ALIAS snesrecomp_runtime)

add_executable(MyGame
  ${GAME_GEN_SOURCES}
  src/main.c
  src/config.c
  src/game_cpu_infra.c
  src/game_rtl.c)

target_include_directories(MyGame PRIVATE
  "${CMAKE_SOURCE_DIR}/src"
  "${CMAKE_SOURCE_DIR}/recomp"
  ${SDL2_INCLUDE_DIRS})

target_compile_definitions(MyGame PRIVATE
  SNESRECOMP_TRACE=$<BOOL:${SNESRECOMP_ENABLE_TRACE}>
  SNESRECOMP_REVERSE_DEBUG=0)
target_link_libraries(MyGame PRIVATE
  snesrecomp::runtime ${SDL2_LIBRARIES} m)
```

The runner must be its own static-library target. Game and generated
translation units compile against public headers only; they do not compile or
reference runner implementation objects. With an installed or vended SDK, use
the equivalent package target:

```cmake
find_package(snesrecomp-runtime CONFIG REQUIRED)
target_link_libraries(MyGame PRIVATE snesrecomp::runtime)
```

Projects with a non-SDL frontend can omit `keybinds.c` from their local source
list and provide equivalent host integration, but `runner.cmake` intentionally
represents the currently tested shared runtime configuration.

## Required project layer

The shared runtime supplies CPU state, LoROM memory routing, PPU/APU/DSP/SPC,
DMA, save-state primitives, tracing hooks, and generated dispatch support. It
does not supply a complete application. A game project owns:

1. **ROM handling.** Resolve a user-provided path, verify the expected
   checksum/region/revision, then pass the bytes to `SnesInit`. Never compile or
   package the ROM into the executable.
2. **Frontend.** Create the window/audio device, map input, present the PPU
   framebuffer, and drive `RtlRunFrame` or the project's equivalent loop.
3. **Project configuration.** Define any config types, files, and settings the
   chosen frontend needs. The shared runtime does not impose a config schema.
4. **Game registration.** Define one immutable, versioned `RtlGameModule`, call
   `RtlRegisterGame(&game_module)` before `SnesInit`, require
   `SR_RESULT_OK`, and keep the module and every referenced table alive for the
   process lifetime. Registration is rejected while a runner exists.
5. **Frame/interrupt policy.** Supply `run_frame`, optional `draw_ppu_frame`,
   reset entry, NMI/IRQ invocation, any coroutine/yield policy, and the
   recovered ordering of body slices, interrupt handlers, and scanout. A host
   tick is not a universal hardware phase; record the evidence for the chosen
   cyclic boundary in the project.
   Stack-preserving coroutines must switch to the host through
   `cpu_yield_execution(callback, context)`, including native VBlank waits
   outside optional block checkpoints. This retains compiled return scopes
   and flat-tail ownership across the next host tick. The callback returns to
   the same activation; it does not authorize reset, state replacement, or
   abandonment followed by resumption. Games using ordinary frame returns
   need no wrapper. Terminal shutdown still clears abandoned contexts.
6. **HLE hooks and required symbols.** Every C symbol named by `hle_func`,
   `hle_func_if`, or `hle_dispatch` in a cfg must be implemented by the game
   project with the generated `CpuState *` ABI. `snesrecomp/game/required_symbols.h`
   collects the non-cfg symbols the runner references but does not define
   (currently `RtlApuLock`/`RtlApuUnlock`); `snesbuild doctor` checks both. An
   `hle_func_if` predicate returns `bool` and must not mutate CPU or emulated
   state. Doctor uses `snesbuild.ini`'s actual source list. Ordinary definitions
   are verified; unusual macro-authored definitions are reported as unverified
   and left to the native linker instead of being rejected heuristically.
   Games whose COP handlers rewrite the interrupted PC can opt into
   [`cop_dispatch`](CFG_FORMAT.md#cop_dispatch-c_function). Its helper takes
   the CPU, source PC and a resume-PC output, executes the interrupt, and
   preserves native nonlocal return results; it is also checked by Doctor.
   This avoids decoding inline script
   arguments as instructions while retaining the original caller's stack.
7. **Game-specific hardware workarounds.** Put ROM-address policy in the game
   layer. `RtlGameExecutionApi.read_rdnmi` may override a `$4210` read (return
   `-1` for shared behavior), and `recover_dispatch_miss` may opt verified
   dispatch sites into the shared recovery mechanism. Leave both NULL unless
   needed.

A minimal registration unit looks like:

```c
#include "snesrecomp/game/bootstrap.h"
#include "game_rtl.h"

static const RtlGameIdentity kGameIdentity = {
  .struct_size = RTL_GAME_IDENTITY_V1_SIZE,
  .game_id = "my_game",
  .display_name = "My Game",
  .save_name_prefix = "save",
};

static const RtlGameExecutionApi kGameExecution = {
  .struct_size = RTL_GAME_EXECUTION_API_V2_SIZE,
  .run_frame = &RunOneFrameOfGame,
  .draw_ppu_frame = NULL,
  .read_rdnmi = NULL,
  .recover_dispatch_miss = NULL,
};

const RtlGameModule kGameModule = {
  .abi_version = RTL_GAME_MODULE_ABI_VERSION,
  .struct_size = RTL_GAME_MODULE_V2_SIZE,
  .capabilities = RTL_GAME_MODULE_CAP_IDENTITY |
                  RTL_GAME_MODULE_CAP_EXECUTION,
  .identity = &kGameIdentity,
  .execution = &kGameExecution,
};

/* Before SnesInit: */
if (RtlRegisterGame(&kGameModule) != SR_RESULT_OK)
  return false;
```

Add `RtlGameLifecycleApi`, `RtlGameStateProviderApi`, or `RtlGameAudioApi`
only when the project needs those contracts, and set the matching module
capability bit. The lifecycle initialization callback gets callback-lifetime
mutable ROM bytes for verified game patches. The runner installs state
providers and revokes them at shutdown; game code does not call private runner
binding functions. Audio sub-capabilities independently opt into SPC upload,
voice classification, and extended-audio safe points.

## Ownership matrix

The runner implements SNES hardware. It does not implement an application, and
several of the gaps are silent rather than loud. This table is the contract;
the "symptom if missing" column is the one worth reading first.

| Area | Runner provides | Game must provide | Symptom if missing |
| --- | --- | --- | --- |
| Frame loop | `RtlRunFrame`, watchdog, host-tick counter | `RtlGameExecutionApi.run_frame` and a recovered body/NMI/scanout schedule | game can boot and render but advance at the wrong stable rate or present stale HDMA/PPU state |
| Reset / main loop | generated `ResetHandler` | call it, and **service tail calls** (below) | reset unwinds silently; NMI keeps firing against a game that never started |
| NMI / IRQ | `RtlGameFrameComplete` reports `NMI_ENTERED`; `auto_vectors` registers every live native M/X variant | push an interrupt frame, dispatch the vector target using the live M/X state, restore | a fixed-width call misdecodes width-sensitive pushes/pulls; an unbalanced frame makes `RTI` corrupt `P` |
| Rendering (when video is requested) | per-line render, `$420C`-owned HDMA, margins via `run_ppu_scanout` | `draw_ppu_frame` that drives it once per frame | **nothing is ever rasterized**; frames advance over a black canvas |
| Canvas (when video is requested) | writes into a host buffer | `bind_ppu_output_surface`, `SR_PPU_OUTPUT_MAIN`, `scale` **must be 0** | PPU has nowhere to draw; black canvas |
| Canvas format | colour in the low 24 bits, **top byte left zero** | present as `XRGB8888`, not `ARGB8888` | every pixel is alpha 0 and blends away to black |
| Input | `SwapInputBits` on register reads | 12 bits per controller in `RtlRunFrame` (player 2 at bits 12-23) | every button dead or mapped to the wrong function |
| APU lock | calls `RtlApuLock`/`RtlApuUnlock` | define both (see `game/required_symbols.h`) | link error naming an unfamiliar symbol |
| Audio | SPC, DSP, mixing | `RtlGameAudioApi` only for upload/routing/extension | silence, with no diagnostic |
| Hardware polling | deterministic progress for modeled status/counter registers and APU catch-up | HLE only a documented, title-specific timing dependency the shared model cannot express | a genuinely unmodeled spin can still consume no emulated time and hang |

Reset begins in M1/X1 and can call its generated variant directly. Native NMI
and IRQ preserve the interrupted M/X flags. A project using only
`auto_vectors` must therefore enter their known vector PC through
`cpu_dispatch_pc`/`cpu_dispatch_pc_from` after pushing the interrupt frame;
the generated registry selects the live-width variant. Calling a fixed
`I_NMI_M1X1` or `I_IRQ_M1X1` symbol is valid only when the game has proved and
authored that invariant explicitly.

Hardware register state has exactly one owner. A `$420C` write arms the runner's
DMA channels and `run_ppu_scanout` consumes that state directly. The
zero-initialized `SrPpuScanoutRequest` preserves normal hardware behavior;
`hdma_suppress_mask` may disable selected channels for explicit enhancement
policy, but can never enable one or mutate the saved `$420C` state. Do not keep
a game-side HDMAEN shadow or echo a register value into the scanout request.
Use `query_dma_state` when diagnostics need to observe the current mask.

The recompiler does not provide a cycle-exact CPU clock, but generic polling is
still runner responsibility. `$4212` and SLHV/OPHCT/OPVCT share one saveloaded,
deterministic beam model. Status reads advance it in bounded master-cycle steps;
an SLHV latch advances one synthetic scanline so a loop waiting for the beam to
leave a range makes progress. This is a liveness and ordering contract, not a
promise of dot-accurate timing. If a title depends on tighter timing, put that
ROM-address policy in a narrowly scoped HLE and document the unsupported timing
assumption rather than replacing the generic register globally.

Run `snesbuild poll-census` before the first interactive build. Its explicit
`--registers` list accepts hardware addresses, APU ports, and 16-bit WRAM flags.
With the default `--interrupt-sync`, it also follows decoded direct calls and
tail transfers from the ROM's NMI/IRQ vectors, intersects their low-WRAM writes
with decoded reads, and checks those synchronization candidates for polling
loops. The report names the interrupt roots and writer PCs; it does not assume
that every interrupt-written value is a frame gate or authorize an HLE.

Once the first scene with audible output is reachable, capture an APU audit
before diagnosing game-specific audio policy:

```sh
SNESRECOMP_APU_AUDIT_PREFIX=saves/first-audio ./build/MyGame game.sfc
snesbuild apu-audit --root . --prefix saves/first-audio --strict
```

The prefix must be present before `SnesInit`; it gates the otherwise-inert ARAM
write bitmap and audio event ring. Exit normally, or call
`RtlCaptureApuAudit` at a safe emulation-thread point. Treat a silent capture
as inconclusive. Every live or observed SRCN should reach a BRR end under
16-bit ARAM wrapping, have a valid loop target, and have complete write
coverage. Review every changed-value port overwrite; same-value rewrites are
reported separately. Some protocols intentionally coalesce values, but a
marker replaced before an SPC read is exactly the failure mode produced by an
instantaneous HLE upload.
Capture near the failure if the title swaps sample banks while running.

`hle_spc_upload` normally parses the source returned by
`spc_upload_source` as `[length16, destination16, payload...]` IPL blocks.
With an explicit `short` or `long` return convention, the generated stub also
supplies immutable entry address and compiled M/X facts in the V3 upload context.
Callbacks must check `struct_size` before reading `compiled_entry`; a zero entry
address means no provenance was supplied; legacy runtime calls continue reporting
the V2 context extent. Use these facts instead of
diagnostic function names. The explicit physical return replaces only the
legacy `spc_upload_stack_pop` callback for that invocation; source parsing,
customization, commit, locking and completion callbacks retain their order.
Cartridges that implement the standard port handshake but store a raw
bootstrap payload can instead publish `RTL_GAME_AUDIO_API_V3_SIZE` and provide
`spc_upload_prepare_raw`. That callback runs inside the same APU-locked upload
transaction and replaces only the block parser; existing customization,
commit, tracing, and SPC-control stages still run. Use
`sr_spc_upload_copy_rom` to copy the verified ROM span, set `entry_point` and
other known metadata, and reproduce the native routine's CPU-visible exit
state. This avoids fake zero-length parser records without embedding a game
asset or requiring the minimal recomp boot ROM to emulate Nintendo's IPL.

## Recovering the game frame schedule

The console timeline is cyclic, so adjacent phases can be grouped into a host
tick in more than one valid way. The runner therefore defines the effects of
its timing and scanout primitives but does not impose a body/NMI/scanout order.
`RtlGameFrameBegin` positions the beam at VBlank, publishes the RDNMI token, and
enables forced pacing. `RtlGameFrameComplete` disables forced pacing and reports
whether the live NMI gate transitioned. Neither function executes the game
body or NMI handler. `run_ppu_scanout` synchronously consumes the live PPU,
DMA, HDMA, and IRQ state present at its call site.

The shared beam's visible-to-VBlank transition also reloads the PPU's internal
OAM address from `$2102/$2103` unless forced blank is active. This happens once
per transition, including the end of scanout; positioning the beam within the
same VBlank again does not restart an OAM transfer. Games may rely on this
hardware reload between sprite DMAs without rewriting OAMADD every frame.
Do not compensate in game glue by clearing OAM or forcing its address to zero.
The [SNES Development Manual, OAMADD](https://floating.muncher.se/bot/manual/book1_text.pdf#page=116)
documents the reload and its forced-blank exception.

Recover the adapter schedule instead of selecting one by convention:

1. Identify the ROM's VBlank wait, `WAI`/`$4210` polling, or WRAM frame gate.
   Use decoded `snesbuild xref` queries on the candidate gate to find every
   producer and consumer; do not rely on a raw byte search.
2. Trace an explicit steady-state frame range. Record HOST_TICK, GAME_SLICE,
   SCANOUT, NMI transition, actual NMI/IRQ handler entry and exit, and the
   raster line of each IRQ callback.
3. Determine which NMI produces the token or state consumed by each body
   slice, which body generation prepares HDMA/PPU state for scanout, and which
   body-written gates raster IRQs observe.
4. Implement that schedule in the game adapter. Emit unqualified interrupt
   events around actual handler calls; runner-qualified TRANSITION and CALLBACK
   events deliberately distinguish latch/callback observation from execution.
5. Validate cumulative body-gate releases versus NMIs, chained raster IRQs,
   canonical semantic-state and presentation digests over the same
   steady-state range. Include loading and forced-blank paths, which may use a
   different number of body resumptions without changing the adapter contract.

A wait-token coroutine may resume a body slice and then service the NMI
reported by COMPLETE. Another recovered loop may service that NMI before
running the body that prepares scanout. These examples demonstrate why the
choice is game-owned; they are not a complete enumeration and should not become
a runner schedule enum. Do not add shared warnings based on zero blocks between
NMI and scanout or on execution while `forceNmi` is set: both confuse one
adapter pattern with a hardware invariant.

Intentional headless runs may omit `draw_ppu_frame` and never call
`RtlGameDrawPpuFrame`. Once a host requests video, however, a missing callback
is reported immediately. If the callback exists but no scanout or main surface
has been observed after 120 emulated frames, those omissions are reported once.
The diagnostic state belongs to the runner instance; it is neither public ABI
nor savestate data.

Input packing deserves spelling out, because the obvious guess is wrong. The
`kJoypadL_*` / `kJoypadH_*` constants in `game/runtime.h` describe the
**hardware** `$4218`/`$4219` bytes you read back. They are not the format
`RtlRunFrame` accepts. The runner stores its argument verbatim and reverses all
16 bits on each register read, so argument bit *N* becomes joypad bit *15-N*:

```text
bit  0  B      bit  4  Up      bit  8  A
bit  1  Y      bit  5  Down    bit  9  X
bit  2  Select bit  6  Left    bit 10  L
bit  3  Start  bit  7  Right   bit 11  R
```

`RtlRunFrame`'s `bool` return is vestigial: it is unconditionally `false` and
carries no success information. Ignore it.

## Servicing tail calls

A recompiled function that ends in a jump to another entry (`JMP` to a declared
`func`, or a decode that runs past an `end:` boundary) has two emitted forms.
When the caller supplied a host return context it dispatches inline. When it did
not -- which is exactly the top-level call a frontend makes -- it records a
pending tail call and returns `RECOMP_RETURN_TAILCALL` for the host to service.

A frontend that calls `ResetHandler` and treats any return as "the game
finished" will therefore appear to boot, run frames, and dispatch NMI forever
against a game that never entered its main loop. The screen stays on whatever
the boot left behind. Service the request instead:

```c
RecompReturn result = ResetHandler_M1X1(&g_cpu);
while (result == RECOMP_RETURN_TAILCALL) {
    const uint32 target = g_tailcall_pc24;
    result = cpu_dispatch_pc_from(&g_cpu, target, g_tailcall_miss_s,
                                  g_tailcall_src24);
}
/* The main loop never returns. Reaching here is an invariant violation --
 * report it rather than parking silently. */
```

This only applies to entries the host calls directly. Generated call sites carry
a return context and resolve tail calls themselves.

## M/X variants and `force_variant_at`

Every function is emitted in up to four variants for the accumulator/index
widths at entry, and call sites dispatch on the live `m`/`x` flags. When width
propagation is wrong, the failure is not a clean crash: the same bytes decode
into a *different but coherent-looking* instruction stream, which can run real
instructions with the wrong operand sizes and fall through into an adjacent
routine entirely.

The signature to watch for is a routine that appears to hang or corrupt memory
inside code it should never have reached. Disassemble the entry at both widths:
usually exactly one decodes as sane code, and the other contains a read-modify-
write to an implausible address. Pin the verified call site with
`force_variant_at BBPPPP M X`.

Pinning fixes dispatch, not semantics. A routine that depends on hardware timing
beyond the runner's documented deterministic model may still need an
`hle_func`; a modeled generic register should not be replaced merely because an
older constant implementation made its polling loop hang.

## Frame presentation policy

Use `SrPpuFramePolicy` once per rendered frame instead of calling private PPU
setters. A normal application is a BEGIN transaction: it validates and replaces
margin geometry, layer fill/motion, row bands, vertical clipping, capture
padding, and HUD split state while clearing the previous frame's retained
virtual providers and layer extents. Publish any provider/extent resources only
after BEGIN.

`CENTERED` reserves the horizontal allocation while retaining a centred native
256-pixel raster; `AVAILABLE` makes requested side pixels rasterizable. Vertical
top/bottom fields are already exact live rows and have no reservation mode.
Policy application fails when bound main/authentic surface capacity cannot hold
the full reserved width or `224 + top + bottom` rendered rows.

If exact margins or fallback masks depend on whether those resources were
accepted, apply the same policy again with `SR_PPU_FRAME_POLICY_FINALIZE`.
FINALIZE requires the active margin budget to match and preserves providers and
extents. Both phases are synchronous, allocation-free, and retain no caller
pointer. The linked game uses `RtlGameApplyPpuFramePolicy`; external enhancement
layers use the capability-gated `SnesRunnerApi.apply_ppu_frame_policy` request
with the current lifetime generation.

Frame policy controls one hardware scanout; it does not select host refresh or
interpolation behavior. A high-refresh frontend runs the recovered game
schedule and `run_ppu_scanout` once per emulated tick, then re-presents an
immutable, integration-owned result without advancing the game, IRQs, HDMA, or
audio again. Image-plane and semantic-rerasterization strategies, including
their ownership and fallback rules, are mapped to the public ABI in
[`GAME_ENHANCEMENT_INTEGRATION.md`](../runtime/docs/GAME_ENHANCEMENT_INTEGRATION.md#custom-composition-and-high-refresh-presentation).

The generated ABI is `RecompReturn Function_MxXx(CpuState *cpu)`. Do not invent
per-function return structs or pass CPU registers as C parameters; mutate the
shared `CpuState` exactly as generated code does.

Direct JSR/JSL sites with a known source PC use the runner's `sr_call_enter*`
and `sr_call_leave*` helpers for hardware-frame and continuation ownership.
Callee selection remains a live-M/X switch with direct compiled calls (or an
explicitly forced/proven call); the generated caller retains its activation
pop. The scope stays on that caller's C stack. Parked waits, owned unwinds and
callee-cleaned stacks must not be treated as ordinary returns. Indirect and
synthetic calls retain their inline envelopes.

RTS/RTL use `sr_return_native`. Unlike call-boundary helpers, this helper owns
exactly one generated activation pop: ownership/ancestor checks inspect the
still-active frame, whereas fallback dispatch runs after it is popped. Internal
RTS-dispatch gotos still bypass this return path. RTI retains its separate
interrupt-frame lowering. Exit-M/X and exit-stack checks, return-word witnesses,
and tracing are preserved; the caller explicitly requests semantic edge tracing
so a normal runtime archive can serve a semantic-trace generated build.

Cold RTS guard miss/width messages use `sr_rts_dispatch_miss` and
`sr_rts_dispatch_width`. The small legacy `AR_RTSDISP_MISS` presence check
stays in the caller, so disabled logging incurs no helper call. Message text,
target selection and return behavior are unchanged.

Rebuild or obtain the matching runner archive when updating generated code;
older archives do not provide these helpers. Diagnostic builds must use
consistent `SNESRECOMP_TRACE` and `SNESRECOMP_TRACE_RECORDER` settings for the
runner and generated code because the outlined probes now compile in the
runner. Release builds retain the runtime-selectable M/X mismatch check.

Current generated output includes `snesrecomp/game/cpu.h`,
`snesrecomp/game/trace.h`, and `snesrecomp/game/generated_support.h`, and
nothing project-owned: every generated unit declares the generated functions it
uses with their definitions' exact signatures (void aliases, `RecompReturn`
variants, shared-region helpers). `recomp/funcs.h` remains the declaration
surface for authored code; changing it does not invalidate generated objects.
`snesrecomp/game/bootstrap.h` is the frontend lifecycle and game-registration
surface. Legacy short-header forwarders are not shipped: generated and
authored project code must use the namespaced public headers and must not
include runner implementation or `snes/*` headers. The full public operation
matrix is documented in
[`API_REFERENCE.md`](../runtime/docs/API_REFERENCE.md).

## Hermetic builds (`snesbuild build --hermetic`)

The hermetic path compiles game translation units with a pinned Zig toolchain
and links the executable itself — no CMake and no system compiler. It first
looks for `runtime/lib/<zig-target>/libsnesrecomp_runtime.a` (or the Windows
`.lib`) and uses the matching public headers under `runtime/include`. When no
archive is present in a source checkout, it builds the same library from
`runner.cmake`. It then reads these project inputs:

- `src/gen/*.c` — globbed as always.
- `snesbuild.ini` at the project root — the game half:

```ini
[project]
name = MyGame          # executable name (must match the CMake target
                       # for doctor's drift cross-check)
std = c11
sdl2 = true            # discover SDL2 headers/libs and link -lSDL2
link = -lm             # extra linker args, repeatable

define = MY_FLAG=0     # repeatable
include = src          # repeatable, relative to the project root
source = src/main.c    # repeatable, game translation units only
```

Toolchain resolution order: `$SNESBUILD_ZIG`, the project's
`build/toolchain/` cache (populated by `snesbuild toolchain fetch`, which
verifies the release archive against a checksum embedded in the binary),
then `PATH`. Objects and the executable land in `build/hermetic/`. Rebuilds are
incremental: an object is reused while its compile flags and every file its
compiler's depfile named are unchanged.

Compiles start with the largest translation unit, so the longest units overlap
the rest of the build; objects are still archived and linked in source order.
`--jobs` caps how many compiles run at once. `--memory-budget` (default
`auto`: half of physical memory, or of a smaller container limit) also holds a
compile back until its estimated peak memory fits beside the estimates of the
compiles already running; `off` disables it, and a size such as `6GiB` sets
it. The estimate grows linearly with source size and was calibrated against
the pinned Zig at `-O2 -g`. It bounds the scheduler's accounting, not the
compilers' actual memory. A unit whose estimate alone exceeds the budget
compiles by itself. The build log reports the budget, every unit that must
compile alone, the peak concurrency and estimate, and the archive-and-link
time.

## Bus specialisation

Generated code reaches memory through `cpu_read8`, `cpu_read16`, `cpu_write8`
and `cpu_write16`, which take a bank and an address and work out at run time
whether that is RAM, a register, save RAM, a coprocessor port or ROM. Much of
that is known when the C is compiled: a direct-page or stack access is always
bank zero, and most accesses land in the 8 KiB of low RAM.

`SNESRECOMP_FAST_BUS` (see `runtime_config.h`) lets the C compiler use it,
with no change to the generator's output:

- `1` routes an access whose bank is a compile-time zero to a bank-zero entry
  point. That function takes one argument fewer and tries low RAM first, so the
  call site is smaller as well as faster, and a 16-bit direct-page read is one
  call where it was two.
- `2` also reads low RAM at the call site, with no call. It grows each site, so
  apply it per file: the shared compact operations and the runtime are a few
  thousand sites that serve the whole game. With
  `SNESRECOMP_FAST_BUS_HIROM_SIZE` set to the size of a HiROM image held whole
  in memory, the upper half of a bank is read straight from the image.

Low-RAM stores are inline only in a compact shipping build, whose runtime
refuses the memory-write subscriptions an inline store would not serve.
Define the switch for the runtime and the generated code alike; levels may
differ between files, but the runtime needs at least `1` to provide the entry
points. `snesrecomp_runtime_cpu_state_fast_bus` runs the CPU bus contract
through the specialised paths.

On one 512 KiB HiROM game on a Nintendo DS (ARM9, Thumb `-Os` with the hot
runtime files as ARM `-O2`), level 1 everywhere plus level 2 in the shared
operations and the runtime ran 4.5% more frames in the same time and made the
code 32 KiB smaller. The shipping profile on top brought that to 5.3% and
373 KiB.

## Call, return and transfer paths

A guest subroutine call keeps three records besides the return address it
pushes: a return scope, an activation depth and, for a jump from one generated
function into another, a one-shot transfer context. They are what lets a
return that does not match its call (a discarded frame, a pushed target, a
jump table reached through `RTS`) find the right host frame. Nearly every
call a game makes needs none of that, and the runtime has a short path for
each ordinary case. None is a build option: a build gets them from the
runtime it links.

- **Direct calls.** Compact code calls `sr_call_site` with the callee's route
  and the site's guest PC. It is `sr_call_enter`, the callee and
  `sr_call_leave` in one function: the call that returns to its own site
  crosses one runtime boundary, not three. `sr_compact_call` in generated code
  is this function, and the route and site layouts are the runtime's
  (`SrCallRoute`, `SrCallSite`).
- **Returns.** Generated code spells every return `sr_return_native` with eight
  arguments. Where the last three are the constants of a plain `RTS` or `RTL`
  the header routes the site to `sr_return_plain`, which takes four. A return
  that finds S where its function was entered, under a paired host caller with
  no scope below the frame, steps over the frame and pops the activation;
  anything else goes on to `sr_return_native`. A trace build reports every
  return's target and so always takes the general function.
- **Transfers.** The jump from one generated function into another runs a copy
  of the paired-tail driver with its six constant arguments folded, and the
  context operations it and the dispatcher use are inline in the runtime's own
  files.
- **Dispatch.** A registry lookup that finds a body, with no dispatch
  subscriber, goes straight to running it. The dispatch cache
  (`SNESRECOMP_DISPATCH_CACHE`, off unless a port sets a size) holds two
  entries to a set: two jump tables whose handlers alternate no longer evict
  each other on every dispatch.

A compact shipping build with `SNESRECOMP_MINIMAL_ACTIVATION_STACK` keeps only
the activation depth: its generated entries are unnamed, so there is no name
to record on entry or to restore at each exit, and plain returns pass no
function name.

`-DSNESRECOMP_CALL_STATS` counts each kind of call, return and transfer in
`g_sr_call_stats` (indices are `SrCallStat` in `game/cpu.h`), to show which of
these paths a game takes before changing any of them.
`OPTIMIZATION_HANDOVER.md` lists the changes that were considered and not
made, here and in every other part of the frame, with what each should save
and where to start.

Measured on two DS ports against the runtime before these paths, each over
the same emulated time. One game, a 512 KiB HiROM title whose race frame makes
about 256 calls, 313 returns and 162 transfers: 4.8% more frames and 160 KiB
less code. A 4 MiB title built from generated code that predates
`sr_call_site`, so with the other paths alone: 1% to 2% more frames and
183 KiB less code. Its WRAM was byte-identical at the same game frame, with
that code and regenerated.

## Scanline and HDMA cost

Scanout walks the frame a line at a time: capture or render the line, run each
active HDMA channel, and fire the V-IRQ callback on its line. A game that
rewrites the Mode 7 matrix on every line makes over 1,500 HDMA register writes
a frame, so the per-byte path matters. These are part of the runtime, not
options.

- **Line registers.** The Mode 7 matrix (`$211B`-`$2120`) and the window
  positions (`$2126`-`$2129`) are plain stores. HDMA writes them through
  `ppu_writeLineRegister` (`snes/ppu.h`), inline, and calls `ppu_write` for
  everything else.
- **Transfers read memory directly.** When all the bytes of a transfer lie in
  WRAM or in a ROM image held whole, they are read through one pointer and the
  stream is advanced once. A paged ROM, or a stream that ends inside the
  transfer, takes the byte-at-a-time path, which is unchanged.
- **Headless frames skip what nobody observes.** With a platform scanout hook
  and no line callback, the beam position is set only on the IRQ line, the
  last line, and every line while any event has a subscriber. This used to
  apply only to frames with no HDMA.

For platform renderers that draw from PPU state (`platform_hooks.h`), two
counters say whether a line can differ from the one before:
`g_sr_ppu_reg_gen` counts writes to the line-state registers, and
`g_sr_ppu_window_gen` writes to the window and mosaic registers. The Mode 7
matrix is in neither: a renderer that uses it reads it on every line. Both
unchanged means the line repeats the last one in everything but the matrix.
Code that changes those PPU fields without `ppu_write` must bump the counter
itself.

The dispatch cache (`SNESRECOMP_DISPATCH_CACHE`) is now on by default at 256
entries. The registry is a constant of the program, so an entry cannot go
stale.

## DSP-1 cartridges

A HiROM cartridge whose header names a DSP-1 has the chip's two ports at
`$00-$1F/$80-$9F:$6000-$7FFF` (bit 12 selects the status register). The chip is
a NEC uPD77C25 running Nintendo's program. That program is the player's to
supply, like the ROM; neither the image nor anything derived from it belongs in
a repository or a shared build.

The desktop runtime source list includes the DSP-1 module. When assembling a
custom runtime source list, add `src/snes/dsp1_unit.cpp` and
`src/core/dsp1_rtl.c` for games that call the DSP-1 adapter API. The base
cartridge code calls an attached chip through its operations table.

A game adapter gives the cartridge its chip after the ROM is loaded, in one of
two ways:

- `RtlAttachDsp1Firmware(image, size)` interprets the 8,192-byte image at run
  time. It accepts either byte order.
- `RtlAttachDsp1Program(&g_sr_dsp1_program, NULL, 0)` runs a C translation of
  the image, made at build time beside the generated game code:

  ```sh
  v2regen dsp1 --firmware dsp1.bin --out gen/dsp1_program.c
  ```

  The cartridge then needs no firmware at run time. The translation is one C
  function with a label per reachable instruction. It keeps the chip's state,
  instruction order and handshake, and stops where the interpreter does: at a
  jump-on-RQM that goes backward or to itself while RQM is set. It leaves out
  flag bytes nothing can read before they are formed again. A snapshot taken
  one way loads the other way.

Pass `--native-commands` to specialize the three wait-to-wait phases of
DSP-1 command `$04` on the validated firmware image. The translator proves all
paths reach the expected wait with RQM set, preserve stack depth, and fit the
transfer budget before emitting direct branches and returns. Other phases and
firmware images use the generic translation. The generator prints the number
of specialized phases.

Either way every access to the data register runs the program to its next wait
for the host, so the chip always answers before the CPU's next instruction.

To check a translation, pass the image as well:
`RtlAttachDsp1Program(&g_sr_dsp1_program, image, size)`. The interpreter then
answers the cartridge and the translation runs beside it; after every access
the whole chip state and the cycle count of the two are compared.
`RtlDsp1Diverged()` reports a mismatch, which is also printed once, and
`RtlDsp1CheckedAccesses()` how many accesses were compared. Run a game's replays
this way before shipping a build that uses the translation alone.

LoROM DSP-1 boards and the other uPD77C25 programs (DSP-2, DSP-3, DSP-4) are
not mapped by the runtime.

## Per-game conventions

Carry forward the source project's neutral conventions:

- executable/window title: `Full Game Name (Recompiled)`;
- default config file: `config.ini`, with optional user/local overlays;
- shared hooks use neutral names such as `RunOneFrameOfGame`;
- game-prefixed names stay in the game project, never in shared runtime APIs;
- cfg files and comments are authored source; generated C is disposable.

## Redistribution boundary

Commit authored cfg, game glue, build scripts, and documentation. Do not commit
or publish:

- ROMs (`*.sfc`, `*.smc`) or cartridge save data;
- generated `src/gen/*.c` or generated `recomp/funcs.h`;
- generated-output baseline archives or hash manifests tied to a game ROM;
- WRAM/VRAM/SRAM dumps, traces, screenshots, audio, or extracted assets; or
- prebuilt third-party emulator cores used as a differential oracle.

The tool's generic unit tests synthesize their inputs at runtime and do not
need game data. Projects can keep private generated-output snapshots under
`build/` for local parity checks without redistributing them.
