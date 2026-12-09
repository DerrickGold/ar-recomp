# Experimental cold-entry discovery

`--experimental-stored-targets` adds candidate entry discovery to regeneration.
It is useful when bringing up a new game whose indirect callbacks are not yet
fully configured. It is experimental and does not guarantee a playable result.

Use a copy of the game's configuration and a separate output directory:

```sh
v2regen regen --rom game.sfc --cfg-dir copied-recomp \
  --out-dir isolated-gen --funcs-out copied-recomp/funcs.h \
  --experimental-stored-targets --allow-stubs
```

Ordinary regeneration does not enable these passes. The flag does not rewrite
the authored configuration. Keep HLE, data boundaries and body overrides until
independent evidence supports changing them.

## Interpreting candidates

The inventory can find stack continuations, stored handler pointers, setter
arguments, ROM callback tables and conditional command operands. These are open
address references, not proof that a gameplay path reaches them. A matching
field offset does not establish its data bank, record identity, writer order
or lifetime. A word on the stack can also be data rather than a return address.

Generated calls retain native memory and stack operations and select M/X from
live CPU state. Do not copy speculative candidates into a closed dispatch table
or treat them as proven analysis-database facts. The
[analysis guide](ANALYSIS_USAGE.md) explains command walks, conditional evidence
and configuration comparisons; the [configuration reference](CFG_FORMAT.md)
describes explicit dispatch declarations.

New candidates can expose large direct-call closures. With this flag and
`--allow-stubs`, an instruction-budget overflow can produce a named hard
diagnostic stub in the report. `--allow-stubs` permits generation to finish;
it does not provide an interpreter fallback or make that body executable.
Treat any executed missing-body diagnostic as a failed bring-up check.

## Threaded code

`--experimental-threaded-targets` is a separate opt-in for shapes whose
targets live in immediates, in script data or in tables:

- **A routine passed in a register.** A helper stores X or Y in a RAM slot,
  points X at the slot and executes `JSR ($0000,X)`. Each caller's
  `LDX #routine` before its call to the helper becomes a root in the helper's
  bank.
- **A direct-threaded interpreter.** Handlers end by advancing a script pointer
  in X and executing `JMP ($0000,X)`, so handler addresses are 16-bit words in
  script data. A word is taken as a handler only when its address decodes, in
  the widths the interpreter dispatches in, to a body that itself reaches a
  threaded pointer read without `BRK`, `COP`, `WDM` or `STP`. Scripts are found
  where a constant is passed to a helper that dispatches on it, and by shape:
  three handler words at most four operand bytes apart.
- **Tables a constant names.** An indexed load's table base (`LDY $8A79,X`) or
  a 16-bit immediate (`LDX #$83A7`) in a bank with indexed indirect calls is
  read as words. A word is a routine when it decodes cleanly, ends, and every
  direct call in it lands on an entry already known; a word pointing at
  another list that begins with a routine is followed, two levels deep. The
  first word that is neither ends the table.
- **Dispatches whose index can be traced.** For every `JSR (k,X)` and
  `JMP (k,X)` the generator traces X backwards through the function into an
  expression over constants, ROM reads, RAM variables and the registers on
  entry, and evaluates it where it can:
  - on a script, starting where the scan above accepted one, with X at the
    script. Each handler says how far it advances X before its own dispatch, so
    the walk skips operands exactly and reaches handlers that end with a plain
    return, and scripts or lists named by an operand
    (`LDX $0002,X` / `JMP ($0000,X)`);
  - from constants and ROM tables alone (`LDY $8A79,X` / `LDX $0000,Y` /
    `JSR ($0000,X)`). An index the trace cannot follow selects every entry of
    the table;
  - from the 16-bit constants direct callers load before calling the function
    (`LDX #list` / `JSR helper`);
  - from a RAM variable another function sets from a table or a constant
    (`LDA $855F,X` / `STA $1EFE` ... `LDX $1EFE` / `JSR ($0002,X)`), including
    `JMP (variable)`. Direct-page cells are left out, because every routine
    reuses them;
  - from a field of an object: one routine stores a ROM pointer with
    `STY $00,X`, another reads it back with `LDA $00,X` and dispatches through
    it. A field is its offset from whatever register points at the object,
    kept per bank; the same holds for an indexed RAM array (`$0FD6,X`).

  A register stepped by a loop (`PHX` / `JSR ($0000,X)` / `PLX` / `INX` / `INX`
  / `BRA`) takes each element of a list, up to the first word that is not a ROM
  address. The walk continues into every routine it lands on, entered with X at
  the pointer the dispatch read through (and Y too after `TYX`), and carries
  along the variables earlier steps stored. A handler that leaves the next
  script position in a field (`TYA` / `ADC #$0006` / `STA $04,X` / `RTS`) is
  followed through that field: whoever reads a variable or field that gained a
  value is evaluated again, until nothing changes.

  X and Y survive a direct call when the called routine returns them as it got
  them, untouched or saved and restored; otherwise a call ends the trace.

For the script scan, arbitrary data often decodes to something that returns, so
a plain return is not accepted as evidence there; return-ended handlers are
found only by the walk, where the script position already says a handler is
next. Widening the table scan (operand gaps, deeper chains, ambiguous words
taken both ways) was tried and multiplied the result five to twenty times with
mostly false roots. `data_region` boundaries stop the scans and the walk.

The walk follows values, not control flow inside a handler, and it stops where
a value does: results of calls, values computed by arithmetic other than adding
and masking, and stores through pointers are not traced, so a run-time dispatch
census still has to supply those. Variables and fields are collected from the
whole program without regard to when each store runs or which object a field
belongs to, so a dispatch through one can root a routine that is never selected
there. Only ROM pointers are kept for fields, and a routine reached through a
ROM pointer reads its operands through that register, never fields. The result
is an open inventory with the same standing as the candidates above. The
generator warns when the walk meets one of its limits.

Each function is traced on its own, and each candidate handler address is
probed on its own, so both use `--jobs` goroutines; the walk that evaluates the
traces is one worklist and runs on a single goroutine. Graphs are put in
address order first, so the result does not depend on the job count. Answers
that depend only on the ROM (is this address a handler, does this routine
return X unchanged) are kept from one discovery round to the next.

The generator prints how many sites fall in each class (`rom_table`,
`ram_variable`, `entry_operand`, `entry_register`, `constant`, `unknown`). Set
`SNESRECOMP_INDEX_PROVENANCE=path` to write one line per site with the traced
expression; `unknown` sites and those behind a `ram_variable` nobody sets from
a constant are where to look for the next missing rule.

## Checking a new port

Keep a known baseline and compare startup, interrupts, CPU state, WRAM/SRAM
and ordered dispatch events. A matching final framebuffer alone cannot establish
correct control flow. Test save/load and continuation behavior separately, and
use redistributable synthetic ROMs for isolated instruction/stack contracts.

See [project integration](PROJECT_INTEGRATION.md) for frame scheduling and the
game/runner boundary. Measure performance after generation and compilation have
finished, with warm-up and repeated comparisons under the same workload.
