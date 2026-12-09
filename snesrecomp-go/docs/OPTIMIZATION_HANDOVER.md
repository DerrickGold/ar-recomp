# Optimization handover

This is a handover for whoever takes the speed and size work further. It
covers the whole frame: generated code, the runtime, the scanline path and the
Nintendo DS layer. It records what was measured on branch `smk-dsp1` (through
commit `4ed574e25`), what was done, and every change that was considered and
not made, with the reason and a place to start.

The work so far stayed almost entirely in the runtime and the DS layer. The
larger gains left need changes to what the generator emits or to how the
DSP-1 is run. Those were deliberately left out: they touch compact code
sharing, or need a proof the generator does not have yet, and were too large
to verify in the same pass.

Read first: `PROJECT_INTEGRATION.md`, sections "Bus specialisation", "Call,
return and transfer paths" and "Scanline and HDMA cost", which describe what
exists now. `platforms/nds/snesds/PORTING.md` covers the DS layer's options.

## Terms

- **Activation**: one entry of a generated function. The runtime counts them
  in `g_recomp_stack_top` and records each one's entry stack pointer and
  whether its host caller is paired (`g_cpu_entry_s`, `g_cpu_entry_hrv`).
- **Return scope**: a `CpuReturnScope` on the host stack, one per direct
  call, linked through `g_cpu_return_scope`. It lets a return that skips
  frames find the host call it belongs to.
- **Transfer**: a jump from one generated function into another. C has no
  guaranteed tail call, so a transfer returns `RECOMP_RETURN_TAILCALL` to a
  driver loop, or starts one (`paired_tail.c`).
- **Indirect jump site**: a `JMP (abs)`, `JMP (abs,X)` or `JML [abs]` whose
  target the generator did not resolve. The emitter calls it a runtime
  `IndirectGoto` (`emitRuntimeIndirectJumpWithLocals` in
  `internal/emitter/function.go`).
- **Compact operation**: a shared helper holding one decoded instruction's
  work (`sr_compact_op_<hash>` in `compact_v2.c`). Compact code is mostly
  calls to these.
- **Shipping profile**: `--compact-code` with `"shipping"` in
  `compact-code.json`, and the runtime built with
  `SNESRECOMP_COMPACT_SHIPPING=1`.
- **ITCM, DTCM**: the DS's 32 KiB of fast code memory and 16 KiB of fast data
  memory. Everything else is main RAM.
- **HDMA channel visit**: one channel's turn on one scanline, whether or not
  it transfers anything.

## Where things stand

The reference workload is Super Mario Kart (512 KiB HiROM, DSP-1) as a DS
build: Thumb `-Os`, the runtime's hot files as ARM `-O2`, shipping profile,
ROM resident, in the melonDS interpreter with 32 MiB of RAM. A race runs at 43
to 45 fps. The fixed benchmark is SNES frames completed in 10,500 DS frames,
boot included:

| State | Frames | ARM9 code |
|---|---|---|
| Start of the performance work | 3,877 | 5,426 KB |
| Bus entry points, shipping profile | 4,084 | 5,053 KB |
| Call, return and transfer paths | 4,278 | 4,894 KB |
| Single-store block trace | 4,369 | 4,821 KB |
| ITCM list, HDMA and line capture | 5,114 | 4,827 KB |

One race frame, averaged over 600 frames on the desktop:

| Event | Per frame |
|---|---|
| Guest basic blocks | about 2,400 to 2,800 |
| Direct calls (`JSR` 223, `JSL` 33) | 256 |
| Function entries | 442 |
| Returns | 313, of which 312 find S where the function was entered |
| Transfers between functions | 162, nearly all from indirect jump sites |
| Registry lookups | 323, two per transfer |
| HDMA register writes | 1,644: 1,528 Mode 7 matrix, 108 window, 8 mode and layer |
| HDMA channel visits | about 900 (four channels) |
| DSP-1 port accesses | 337 |
| CPU register reads | 68, of which 48 are `$4212` |

Where ARM9 time goes now (sampling profiler, 65,536 samples):

| Area | Share | Largest functions |
|---|---|---|
| Bus | 15.6% | `cpu_read8` 2.7, `sr_bus_read16` and its two clones 5.2 |
| Compact operations | 13.8% | spread thin; the largest is 1.5 |
| Calls, returns, transfers, dispatch | 13.1% | `sr_call_site` 3.5, `sr_dispatch_once_from` 2.0, `paired_tail_plain` 1.6, entry 1.5 |
| DSP-1 | 11.7% | `Run` 9.6 |
| Scanout loop and HDMA | 11.2% | `run_ppu_scanout` 9.7 |
| Generated function bodies | 10.6% | spread over the game |
| DS line capture and prepare | 10.1% | prepare 3.5, `ScanoutLine` 2.6, `CaptureLine` 1.7, `EmitObj` 1.3 |
| Flag and register helpers | 3.0% | `cpu_write_a_m` 1.6 |
| OAM and VRAM DMA | 2.3% | `ppu_dmaOamFast` 1.1 |
| Everything else | 8.5% | coroutine yield 1.4, bottom-screen statistics about 0.6 |

The game's own work is flat. The hottest guest block runs 16 times a frame
and is 0.7% of the blocks; there is no loop to speed up, only overheads
that every block, call and access pays.

Generated code in the same build before the scanline work (bank objects
3.93 MB of text, shared compact operations 0.58 MB):

| Site kind | Sites | Bytes each, about | Total, about |
|---|---|---|---|
| Direct call (`sr_call_site`) | 7,768 | 34, with its literal and 8-byte site record | 264 KB |
| Indirect jump | 1,866 | 110 | 205 KB |
| Plain return | 4,126 | 18 | 74 KB |
| Function entry | 5,783 | 12 | 69 KB |
| General return (`sr_return_native`) | 621 | not measured | |

The byte figures come from reading the disassembly of a few sites, not from a
full count. Treat them as sizes to check.

Other games, for scale. Donkey Kong Country 3 (4 MiB): 12,197 indirect jump
sites and 35,452 direct call sites. Power Rangers (2 MiB): 178 indirect jump
sites and 6,570 call sites. The scanline and bus-default work was 7% more
frames and 114 KiB less code on DKC3. ActRaiser's DS code shrank 1.0% to 1.7%
across all of this work.

### The emulator's cost model

melonDS here simulates no ARM9 cache. A data access to main RAM costs a flat
3 cycles, to DTCM 1. Code costs about 1 cycle an instruction plus 3 at each
branch or 32-byte line start in main RAM, and 1 flat in ITCM. So memory
accesses weigh more than instructions, and locality counts for nothing. Real
hardware has a 4 KiB data cache and an 8 KiB instruction cache: hot data will
be cheaper there and code that outgrows the instruction cache dearer. Nothing
has run on hardware. Treat every percentage here as the emulator's.

## How to measure and verify

Everything below uses the SMK project at `~/Documents/Programming/SMKDS`
(local only: it holds a retail ROM and code derived from it and from the
DSP-1 firmware, and none of that may be committed or published).

Counts per frame, on the desktop:

```sh
F="-DSNESRECOMP_CALL_STATS -DSNESRECOMP_PTAIL_STATS -DSNESRECOMP_DISPATCH_STATS -DSNESRECOMP_HDMA_STATS"
cmake -S . -B build/stats -G Ninja -DSNESRECOMP_GO_ROOT=<worktree>/snesrecomp-go \
  -DSMK_SHIPPING=ON -DSMK_GEN_DIR=$PWD/build/gen-shipping \
  -DCMAKE_C_FLAGS="$F" -DCMAKE_CXX_FLAGS="$F"
ninja -C build/stats SMKHeadless
SMK_DSP1=lockstep SMK_CALL_STATS=3000-3600 SMK_INPUT_SCRIPT=$PWD/inputs/first-race.txt \
  build/stats/SMKHeadless smk.sfc dsp1.bin 3700
```

It prints each kind of call, return and transfer, the registers HDMA wrote,
dispatch cache hits and DSP-1 port accesses. `SMK_BLOCK_PROFILE=A-B` on the
bring-up build prints blocks per frame and CPU register reads.

Correctness gates, all of which the current tree passes:

1. Desktop hashes, in the bring-up build (`tools/smk regen && tools/smk
   build`) and the shipping build (`tools/smk shipping`). Scripted race, 6,000
   frames: `wram=A0325F93 pixels=7B9CB0C4`. Attract loop, 12,000 frames:
   `wram=19BC472F pixels=EE0A02A8`. Run the race with `SMK_DSP1=lockstep`;
   it must report 1,830,262 accesses, all equal.
2. The same hashes from a desktop shipping build with the DS's runtime
   settings: `-DSNESRECOMP_MINIMAL_ACTIVATION_STACK=1
   -DSNESRECOMP_MINIMAL_ENTRY_DIAGNOSTICS=1 -DSNESRECOMP_DISPATCH_CACHE=256
   -DSNESRECOMP_BLOCK_TRACE_MODE=2`. This is the only desktop run that
   exercises the depth-only activation stack.
3. Runtime tests: 51 of 51 (`cmake -S runtime -B <dir> -DBUILD_TESTING=ON`,
   build, `ctest`).
4. `go test ./...`. The emitter tests take about three minutes.
5. The DS picture. The desktop never runs the platform scanout hook, so a
   change to the scanline path or the DS layer needs this:
   `build/vidcheck.sh BASE_TREE FRAME...` builds the cartridge against a
   baseline git worktree and against the working tree, stops each at the given
   SNES frames (`ARDS_STOP_FRAME`), and compares WRAM and the game screen.
   Frames 2600, 3000 and 3400 are in a race; 4200 is the title. All four must
   report `wram same` and 0 differing pixels. `build/pngtop.py` does the pixel
   comparison (there is no PIL on this machine).
6. DS speed: `build/prof.sh profile-latest --resident-rom --hot-arm 1
   --fast-bus 2 --shipping --block-trace latest --generated
   build/nds/generated-shipping` prints SNES frames run in 10,500 DS frames and
   the top functions. The numbers to beat are 5,114 frames and 4,826,764 bytes
   of text. Copy `build/gen-shipping` over `build/nds/generated-shipping`
   after any generator change.
7. A second game. For DKC3 (`~/Documents/Programming/DKC3DS`), build with
   `ARDS_CFLAGS=-DARDS_STOP_FRAME=2500` against both trees with
   `--generated ~/Documents/Programming/DKC3DS/build/generated`, run 10,500
   DS frames, and compare the 128 KiB at `g_ram` and the game screen. Both
   were identical. Compare speed at 8,000 DS frames: 1,902 before the scanline
   work, 2,035 after.

To size another port against a tree without touching its checkout, run its
own scripts with `SNESDS_ROOT`, `SNESRECOMP_ROOT` and `SNESDS_RUNTIME`
pointing at the tree and its build directory in scratch space (Power Rangers:
`PRDS_STOCK_BUILD_DIR`; ActRaiser: `ARDS_STOCK_BUILD_DIR`).

## What is left, by area

Each entry says what it is, what it should save, why it was not done, and
where to start. Savings are shares of the Mario Kart race frame unless they
say otherwise.

### Suggested order

| Order | Item | Why first |
|---|---|---|
| 1 | E1, the DSP-1 command path | About 10% in one place, self-contained, with an exact oracle to test against |
| 2 | F1, ITCM lists for the other ports | A few lines per port for about 7% |
| 3 | B1 then B2, the bus | The largest area; needs counting before design |
| 4 | A1, the indirect jump site | The largest size saving for every game, and a megabyte in DKC3 |
| 5 | D1 and D2, HDMA channel visits | The larger half of the scanout loop |
| 6 | A3, plain routines | The largest call saving and the hardest proof |

## A. Calls, returns and transfers (13.1%)

### A1. Outline the indirect jump site

Every unresolved indirect jump expands inline to about 45 Thumb instructions:
read the pointer, build the target, `cpu_accept_indirect_return`, any local
fast-path comparisons, `cpu_dispatch_has_entry`, set PB, `sr_tail_transfer`,
and the trap path. Replace the common tail of that with one runtime call
taking the entry context, the target and the site PC, which does the
acceptance test, one registry lookup, and the transfer.

- Saves: most of 205 KB in SMK and about a megabyte in DKC3; one of the two
  lookups per transfer and `cpu_dispatch_has_entry` and
  `cpu_accept_indirect_return` as separate calls, about 1% of the frame.
- Not done because: it was found late. The size of the site only showed when
  the disassembly was read for this document; the session had been looking
  at time, where the site's cost is spread over three small functions. It
  changes emitted text that compact mode's sharing passes match on, and the
  local fast paths (`goto` to a block in the same function) must stay at the
  site.
- Start at: `emitRuntimeIndirectJumpWithLocals`. Keep the `DispatchEntries`
  comparisons inline and outline what follows them. The lookup the runtime
  does can hand its function straight to the driver through the existing
  one-shot selector (`sr_set_native_continuation_leaf`), so the dispatcher
  does not search again. Check the semantic-trace build still reports the
  edge (`cpu_trace_resolved_dispatch`).

### A2. Resolve hot indirect jump sites at build time

The index tracer (`internal/decoder/index_provenance.go`,
`IndexedDispatchWalkTargets`) already finds the tables behind many of these
sites, but uses them only to discover target functions. The site itself still
looks its target up at run time. A site whose table is fully known can become
a switch over the index, as `indirect_dispatch` cfg lines already produce.

- Saves: most of the 162 transfers' lookup and acceptance work. It does not
  remove the transfer itself.
- Not done because: `instruction.DispatchEntries` is an open inventory, not a
  proof that the index stays in range ("fast local edges, not a closed
  selector domain", in the emitter's words). Closing it needs the tracer to
  prove the index range, or a guarded table with the runtime path as the
  fallback. `autorecoverXTable` stops at the first zero word, which cut one
  SMK table short and needed a cfg line (`recomp/bank84.cfg`, `$84:D780`);
  a guarded table must not repeat that.
- Start at: emit a guarded table for sites the tracer resolved, falling back
  to the outlined call from A1 on any miss. Do A1 first.

### A3. Plain routines: calls that need no bookkeeping

A routine that provably returns with `RTS` or `RTL` at the stack depth it was
entered with, never moves S except by matched pushes and pulls, and makes no
transfer or indirect jump, needs no return scope, activation record or
transfer context. Its call could be two stores, a decrement of S, a direct C
call and an increment. This is the largest saving on the call path and the
one most clearly avoided.

- Saves: up to the 5.8% that `sr_call_site`, entry and plain return cost now,
  in proportion to how many calls reach plain routines, and the 12 to 34
  bytes at each of their sites.
- Not done because:
  - The generator has no stack-balance proof for a routine. `callEffects` in
    the tracer answers whether a call preserves X or Y. `shadowStackDelta` in
    `internal/tooling/shadowanalysis.go` computes per-instruction stack deltas
    for a report. Neither is a per-routine verdict the emitter can use.
  - A generated function is entered several ways: by direct call, by the
    dispatcher with an unpaired host caller, and by a transfer that inherits
    its predecessor's frame. Its prologue reads which from the runtime. A
    plain variant needs its own entry, or the body split from the envelope,
    and compact mode already shares bodies across M/X variants and across
    routines.
  - A callee being plain is not enough: an interrupt or a parked wait can
    still unwind through it. `RECOMP_RETURN_PARKED_WAIT` and
    `RECOMP_RETURN_OWNED_UNWIND` must still propagate, so the call site keeps
    a result check.
  - The return address bytes must still be written to WRAM. Stale stack bytes
    are part of the WRAM hash, and a game can read them.
- Start at: count before building. Add a dynamic count of calls whose callee
  made no call, transfer or unbalanced return before returning, using the
  `SR_CALL_STAT` points. If it is a small share of 256, stop. Then write the
  proof as a decoder pass over `Graph`, emit a second entry for proven
  routines only in non-compact output, and compare hashes before touching
  compact sharing.

### A4. Shrink the direct call site

Each site is a static 8-byte record, a call, a sign test and a branch to a
pop-and-return. The pop-and-return is repeated per site unless the C compiler
merges it.

- Options: pass the route and the packed PC as two arguments in place of a
  record pointer, which drops the record and one load. Emit one
  `_propagate:` label per function and branch to it. Have `sr_call_site` pop
  the activation itself when it returns a propagating code, which removes the
  pop from every site.
- Not done because: the last option changes who owns the activation pop,
  which `emitBlockStatements` and the return helpers assume ("helper owns
  activation pop"). A leaked activation was this branch's hardest bug: the
  shared indexed dispatch leaked two records a frame until the 64-entry stack
  filled (commit `36044c003`).
- Start at: `compactCall` in `internal/codegen/compact_call.go`.

### A5. Stop emitting what the shipping profile discards

In shipping output the generator still emits a function name at every return
(`"bank_80_946E_M0X0"`, or `_owner_name`), an exit-width argument and a flags
expression. The header macro in `game/cpu.h` drops them at compile time, so
they cost nothing in the binary, but they are 6,296 strings in the generated
C and the macro is the only thing keeping them out.

Shipping output also keeps `cpu_trace_block` and `WatchdogCheck` at the head
of every block. With the watchdog off the second is empty. The first is a
store per block: 2% of the frame as a 64-entry ring. Changing it to a single
store (`SNESRECOMP_BLOCK_TRACE_MODE=SNESRECOMP_BLOCK_TRACE_LATEST`) gave 2.1%
more frames and 72 KB less code; what the single store still costs was not
measured. A shipping mode that omits it has no way to say where a fault
happened.

- Not done because: the first is cosmetic once the macro exists. The second
  removes the last diagnostic a shipping build has, which is the owner's
  call.
- Start at: `StripEntryNames` in `internal/regen/regen.go` and the return
  emission in `internal/codegen/emitter_extra.go` (near line 393).

### A6. Fixed jumps that carry their function

A jump to a fixed address goes through the registry by PC, though the
generator knows the function. `sr_tail_transfer` could take a route (the same
`SrCallRoute` a call uses) and pass the function to the driver through the
one-shot selector, skipping the lookup.

- Saves: a cached lookup per fixed transfer. In SMK's race that is a handful
  per frame, because the transfers there are indirect. A game with many fixed
  jumps between functions would see more: check its
  `SNESRECOMP_PTAIL_STATS` output first.
- Not done because: it was designed for the wrong case. The 162 transfers
  looked like fixed jumps until the counters showed `cpu_dispatch_has_entry`
  running once per transfer.
- Constraint: only routes whose slot vector is a registry row
  (`registryIndex[route.slots]` found, in `writeCompactRoutes`) are safe.
  Other routes may name functions the registry would not return.

### A7. Merge the three records

A call writes a return scope (nine fields), bumps the activation depth and
writes two arrays, and tests the transfer context. One record per call on the
host stack could hold all of it.

- Saves: perhaps a third of `sr_call_site` and entry.
- Not done because: `g_cpu_entry_s`, `g_cpu_entry_hrv`, `g_recomp_stack_top`
  and `g_cpu_return_scope` are read by hand-written game code, by the HLE
  tail path (`cpu_hle_tailcall_request`), by ancestor resolution
  (`cpu_resolve_ancestor_skip`) and by tests. It is an interface change
  across every client game.

### A8. Small things with known reasons

- **Inline context operations in the dispatcher.** `sr_dispatch_once_from`
  still calls `sr_take_native_continuation_leaf` and
  `sr_apply_native_continuation_transport`. Inlining them was tried and
  reverted: `tests/cpu_state_test.c` replaces both to test the dispatcher
  apart from the context storage. Changing that means compiling the test's
  own copy of `cpu_state.c` with the seam selected by a macro.
- **Bus entry points on by default everywhere.** `SNESRECOMP_FAST_BUS=1` is
  the default in the DS layer only. As a global default it breaks every test
  that defines its own `cpu_read8` or `cpu_write8`, or redefines them as
  macros: three runtime tests, the emitter's native tests, and about thirty
  ActRaiser game tests. Each would need its own bank-zero stubs or an explicit
  level 0. (The dispatch cache, listed here before, is now on by default: the
  runtime tests pass with it, and `g_dispatch_table` is `const` in every
  program that links one.)
- **Recursion guard.** Each dispatch scans `g_dispatch_depth` for the target.
  It is linear in dispatch depth, which is small. Left alone.
- **Hot globals in one structure.** Each global costs a literal load on ARM.
  Grouping the call path's globals would save several loads per call. Same
  interface objection as A7.
- **Function entry.** `sr_function_enter_unnamed` is 20 to 30 instructions
  and runs 442 times a frame. It could be inlined at entry, at about 30 bytes
  for each of 5,783 entries. Not worth the size on a 4 MiB target.
- **A multiplicative hash for the dispatch cache.** Tried and reverted: it
  doubled the misses. Folding the address bytes keeps neighbouring handlers
  apart, and the fix for tables in step was two entries to a set.

## B. Bus access (15.6%)

Every load and store the game makes goes through the bus. `SNESRECOMP_FAST_BUS`
routes accesses whose bank is a compile-time zero to bank-zero entry points
(level 1) and reads low RAM at the site (level 2, used only in the shared
compact operations and the runtime). What is left is the access whose bank is
`cpu->DB`, known only at run time, and the general functions behind it.

### B1. Count what the bus is asked for

Nobody has counted how accesses divide between low RAM, the rest of WRAM,
ROM, PPU and CPU registers and the DSP-1, or how many arrive with a constant
bank. Every other item here depends on that split.

- Start at: counters in `cpu_state.c` in the style of `SNESRECOMP_CALL_STATS`,
  one per region and entry point, printed by the port.

### B2. Track the data bank in the generator

An absolute operand reads `cpu->DB`. Below `$2000` that is low RAM for every
bank but `$40`-`$7D` and `$C0`-`$FF`, and most games keep DB in the low-RAM
banks nearly always. The generator tracks M and X statically and DB not at
all, so each such access passes DB at run time and the C compiler can
specialise nothing. Proving DB's class at a site (set by `PLB`, `PHK`/`PLB`,
`MVN`, and by entry) would let that site use a bank-zero entry point or
`cpu->ram` directly.

- Saves: unknown until B1. The shipping profile's own proof covers 167
  long-address sites in this game, out of tens of thousands of accesses.
- Not done because: it is a new data-flow fact through every routine, with
  the same join problems M and X had (callers that disagree, indirect
  entries), and a wrong proof corrupts memory silently.
- Start at: emit a debug assertion first. Have the generator record its DB
  claim at each site and a trace build check it, across full replays, before
  any site relies on it.

### B3. Keep the 16-bit read inline in shared code

In `compact_v2.c` GCC at `-Os` turns the inline `sr_bus_read16` into three
out-of-line pieces (`sr_bus_read16`, `.constprop.0`, `.part.0.isra.0`), 5.2%
together. Each compact operation calls one of them, so the low-RAM read level
2 was meant to inline still costs a call.

- Start at: split the function by hand in `game/cpu.h` so the low-RAM test
  and load are `always_inline` and the rest is one named out-of-line function
  that can go in ITCM. Check the size: there are a few thousand sites.

### B4. Level 2 in the hottest generated files

Level 2 is applied to the runtime and `compact_v2.c` only, because it grows
every site. A profile could pick the few bank files where it pays.

- Not done because: the profile is flat (see "Where things stand"), so the
  hot set is large. Measure before believing it helps.

### B5. Register polls

48 of the 68 CPU register reads a frame are `$4212`, the game waiting on the
beam. Each goes through `snes_readReg_at`. `--experimental-parked-waits`
already parks some of these loops. Not measured further.

## C. Shared operations and flags (13.8% and 3.0%)

Compact mode trades inline code for calls to shared operations. That is where
the instructions the game executes now live, so this share is the game's
real work plus one call per instruction.

### C1. Fewer calls per block

The generator already folds frequent three-instruction templates into one
call ("macros": 689 selected in this game). Longer templates, or templates
chosen from an execution profile instead of from static frequency, would cut
calls on the paths that run.

- Not done because: no profile-driven selection exists. `compact-hot-pcs.txt`
  feeds the packed-record split, not macro selection.
- Start at: `SMK_BLOCK_PROFILE` gives blocks per frame. Weight the macro
  selection in `internal/codegen` by it and compare size and frames.

### C2. Flag helpers

`cpu_write_a_m` is 1.6%: a 20-byte static inline that GCC emits out of line
once per object file (about 50 copies). Marking it `always_inline` is free in
speed and costs a few bytes per site; making it one shared function would
let it go in ITCM. Neither was tried.

## D. Scanline and HDMA (11.2%), DS line capture and prepare (10.1%)

Done: inline stores for the matrix and window registers, direct reads of a
transfer's bytes, HDMA folded into both line loops, the headless loop for
HDMA frames, a short path for lines nothing was written for, and a Mode 7
dirty scan that skips clean words.

### D1. Per-channel overhead

Four HDMA channels over 225 lines is about 900 channel visits a frame at
roughly 100 cycles each before any byte moves. That is more than the 1,644
bytes themselves cost. An active-channel bitmask, and channel state held in
registers across the line loop, would cut it.

- Not done because: the state is an array that the line callback's context
  is built from, and the function is already folded into both loops.
- Start at: `scanout_hdma_line` and the two channel loops in
  `runner_ppu_services.c`.

### D2. Write-twice pairs

HDMA modes 2 and 3 write two bytes to one register. For the Mode 7 matrix
that is two stores and two latch updates where one of each gives the same
state. It needs the transfer mode and the register class decided together,
outside the byte loop.

### D3. Hot data in DTCM

About 4 KiB of DTCM is free. The PPU's register block and the scanout's HDMA
state are read and written thousands of times a frame from main RAM, at three
times the cost in this emulator.

- Not done because: `Ppu` is one 539 KiB allocation. Its registers would have
  to move into a structure of their own, which touches every reader.
- Caveat: this is the item most likely to shrink on real hardware, where the
  data cache already holds hot data.

### D4. Step the affine reference point

The DS layer computes each line's affine reference point with six multiplies.
On a line where the matrix did not change, the next point is the previous one
plus B and D. No help for a perspective floor, which changes every line; it
helps games that hold the matrix for a frame.

- Start at: the Mode 7 block at the end of `ScanoutLine` in
  `platforms/nds/snesds/arm9/video_hw.c`.

### D5. The rest of the DS layer

`ArdsVideoHw_Prepare` is 3.5% and has not been profiled below the function
since its Mode 7 scan was fixed. `EmitObj` is 1.3%. `CaptureLine` is 1.7%: it
still runs on the lines where a window register or the mode changes. The DS
layer is built without line tables, so attributing samples needs `-g` on
`video_hw.c` first.

### D6. OAM uploads

`ppu_dmaOamFast` is 1.1% for two 544-byte tables a frame, about 20 cycles a
byte. It walks the write-twice latch a byte at a time, testing the low and
high table on each. A transfer that starts on a word boundary at address
zero, as these do, could be two straight copies. Not tried.

### D7. Skipping video work on alternate frames

The line IRQs must still fire, so only the capture and prepare can be
skipped, and the picture then updates at half rate. Not tried: it changes
what the player sees, which is the owner's call.

## E. The DSP-1 (11.7%)

The chip's firmware is translated to C at build time (`v2regen dsp1`) and run
exactly: at each of the game's 337 port accesses a frame the program runs to
its next wait for the host. `Run`, the translated program, is one 66 KiB
function and 9.6% of the frame, about 500 cycles an access. No timing is
emulated; this is all the chip's own arithmetic and the dispatch between its
resume points.

### E1. Run a command at a time

The game talks to the chip a byte at a time: write the command, write each
parameter, read each result, polling the status register between them. Each
access re-enters `Run` at a resume point and runs the firmware to its next
wait. One native routine per DSP-1 command, taking the parameters and
returning the results, would do the arithmetic once.

- Saves: most of the 11.7%, if the per-access overhead is what dominates.
  That is an assumption: count instructions of firmware run per access first.
- Not done because: it replaces exact firmware with written-out arithmetic,
  which is how DSP-1 emulation goes subtly wrong.
- Start at: the oracle already exists. `SMK_DSP1=lockstep` runs the
  interpreter beside the translated program and compares the whole chip state
  at every access (`dsp1_create_translated` with a check image). Put a
  command-level routine behind the same comparison, one command at a time,
  starting with whichever the race calls most. Count commands first.

### E2. Split `Run`

One 66 KiB function cannot go in ITCM and gives the compiler one enormous
switch. Emitting each resume point's code as its own function, with the hot
ones listed for ITCM, keeps the firmware exact.

- Start at: `internal/upd77c25/translate.go`. The translation test and the
  lockstep run are the gates.

### E3. Chip state in DTCM

`SrUpd77c25State` is small and touched on every access. It is part of a
heap object today. See the caveat under D3.

## F. Memory placement on the DS

### F1. ITCM lists for the other ports

`platforms/nds/snesds/itcm_runtime.txt` lists the runtime functions every
frame runs through, and `itcm_compact.txt` the entry points only compact
generated code calls. They were 7.4% more frames on Mario Kart, whose build
had ITCM switched off. ActRaiser DS is done (its branch
`runtime-optimizations`): its list is rebuilt on the shared one, and with the
runtime changes its Fillmore benchmark went from 64.7 to 70.9 uncapped fps.
Its ITCM is full, at 32,560 of 32,768 bytes. Donkey Kong Country 3 builds
with `ARDS_NO_ITCM=1` and has no list. Power Rangers has none (it is first in
that port's own to-do list).

- Start at: each port's build script; `SNESDS_ITCM_LIST` takes the shared
  lists and the port's, comma-separated.

### F2. More in ITCM

Mario Kart uses 16.7 KiB of 32. The next candidates are the hottest compact
operations and the bus helpers the compiler outlines in `compact_v2.c`, but
those have hashed or cloned names (`sr_compact_op_7063...`,
`sr_bus_read16.constprop.0`), so a list of them breaks at the next
regeneration.

- Start at: have the generator put the operations a block profile marks hot
  into a named section (`.itcm.*` on the DS, nothing elsewhere), or give them
  stable names. B3 and C2 produce two more named functions worth listing.

## G. Size and the 4 MiB fit

### G1. Power Rangers fully native

Measured on this tree: fully native Power Rangers is 3,227,708 bytes of code
and read-only data (4,073,072 on 6 December), or 3,096,068 with the runtime
also built as Thumb `-Os`. The most a stock DS can give the ARM9 is 3,563,520
bytes, with the second ROM cache run handed to code and the first cut to
96 KiB, and that must also hold about 412 KiB of static data and the heap
(381 KiB works today; the true minimum is unmeasured). It is short by about
0.33 to 0.46 MB.

- What closes it: generator work. `docs/VARIANT-PRUNING.md` in the Power
  Rangers project measured generated C falling from 92% to about 50%. A4 is
  worth about 90 KiB there (an estimate from site sizes). A1 is worth little:
  the game has 178 indirect jump sites.
- No more audio can move out of main RAM: the ARM7 can map only VRAM banks C
  and D, and both are the sample cache. Halving the audio ring to 64 KiB, as
  the packed layout does, frees 64 KiB.

### G2. Thumb runtime with an ARM hot list

ActRaiser and Power Rangers build the whole runtime as ARM `-O2`. Mario Kart
builds it Thumb `-Os` with a short list of hot files as ARM. All-Thumb saved
153 KiB on Power Rangers; the speed cost with a hot list was not measured
there.

### G3. ActRaiser's stock page plan drifts

Fixed on ActRaiser DS's branch `runtime-optimizations`. `tools/build_stock.py`
failed at `code_pages.py link`: page `p005f-s0` was about 29 KiB against a
21,504-byte slot, on `main` as well as here, because the hand-kept page plan
had drifted from the generator's output. The page is split in two and the
stock cartridge matches its three WRAM baselines. The plan is a list of
function names per page with nothing checking it against sizes until the
last step of the build, so it will drift again: a size check right after the
page objects compile would catch it minutes earlier and name every page over
its slot, not just the first.

## H. Diagnostics that cost time

- **Bottom-screen statistics.** The DS layer's console is about 0.6% of the
  frame in this build (`consolePrintChar` and the buffered output behind it).
  `-DARDS_STATS=0` removes it. Not measured with it off.
- **Block trace.** Every block stores its PC. As a 64-entry ring that was 2%
  of the frame; the single store that replaced it in this port was not
  measured on its own. A shipping mode that omits it has no way to say where
  a fault happened, which is the owner's call (see A5).

## Things that will mislead you

- **DKC3's stored generated tree is stale.** `DKC3DS/build/generated` dates
  from 7 December. A fresh regeneration ran 1,689 SNES frames in the first
  4,000 DS frames against 395, with identical WRAM at frame 2,500. The cause
  was not investigated. Compare speeds only between builds of the same
  generated tree.
- **`ARDS_CFLAGS` does not reach the core.** It applies to the DS layer's own
  files. A runtime define has to go through the port's `core.mk`.
- **The emitter tests compile runtime sources as one unit.** A header macro
  over a function needs `#undef` in the file that defines the function. An
  include-order guard does not work there.
- **A trace build takes none of the return fast path.** It must report every
  return's target. Verify fast paths in the shipping build, and both builds'
  hashes must still agree.
- **The desktop never runs the platform scanout hook** or the DS layer, and
  its shipping build does not use the minimal activation stack. Gates 2 and 5
  exist for those reasons.
- **A function the compiler splits or inlines changes its name.** An ITCM list
  entry for it then fails the link, or silently stops matching if marked
  optional. `scanout_hdma_line` measured slower as a named function than
  folded into its callers, because of what each call saved and restored.
- **A port that lists its runtime sources by hand** does not pick up a new
  runtime file. ActRaiser DS failed to link when the cartridge code named the
  DSP-1's functions; the cartridge now reaches the chip through a table
  (`Dsp1Ops`). Add new runtime units so that programs which do not use them
  do not need them.
- **Profile shares are the emulator's.** See "The emulator's cost model".
