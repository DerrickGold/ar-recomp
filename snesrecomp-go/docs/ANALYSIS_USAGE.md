# Analysis and configuration export

The analyzer compares independently inferred control-flow facts with a game's
authored configuration. It can help identify missing entries or conflicting
dispatch declarations without changing the project.

## Read-only analysis

From a game project, run:

```sh
snesrecomp-go/build/snesbuild analyze --root . --rom game.sfc
# Or use the lower-level command:
snesrecomp-go/build/v2regen analyze --rom game.sfc --cfg-dir recomp --format json
```

Analysis does not modify configuration or generated C. Use `--format json` for
the full machine-readable report, `--verbose` for all text records, and
`--out-analysis PATH` to export a proven-fact database. `--strict` returns
nonzero when independent evidence proves a semantic conflict.

## Applying facts without changing call-width policy

`regen --analysis-db PATH` applies proven dispatch/entry facts and continuation
sharing, but does **not** globally select inferred direct-call M/X widths. Calls
retain their live-M/X switches and direct compiled targets; authored
`force_variant_at` overrides remain in force. An otherwise valid zero-fact
database produces the same generated source as no database.

This also applies to `v2regen regen --experimental-proven-analysis` and to both
tools' `materialize` command. Materialization records `direct_call_mx` in its
manifest, and compares full/reduced configurations under the same policy.

Migration: older releases implicitly enabled globally inferred widths with
either analysis mode (even for an empty database). To reproduce that experimental
behavior, explicitly add `--experimental-exact-direct-call-mx`. Regeneration
requires isolated output for this flag. It is **not** a per-call-site proof and
may change variant discovery and generated behavior; do not enable it solely to
reduce compile time. Older materialization manifests without `direct_call_mx`
used this inferred policy. New manifests say `live` or `experimental-inferred`.

Continuation sharing checks the complete decoded instructions, successors, and
boundary exits, not just equal PC/M/X sets. Both analysis and emission stop at
HLE entry wrappers; an owner's explicit `end:` also limits its shared region.
When those checks fail, retain the standalone body rather than bypassing a
hook or extending ownership. Importing a database is still a behavior-affecting
opt-in: validate replays and semantic edges in isolated output before adoption.
Fewer variants or more shared helpers do not by themselves establish smaller
generated source, faster compilation, or runtime equivalence.
If an older database claims continuation ownership across an HLE or explicit
end boundary, regenerate that database with `analyze --out-analysis`; do not
remove the hook or widen its authored boundary to make the import succeed.

## Pruning proven direct-call cases

Use `regen --prune-proven-call-mx` with either `v2regen` or `snesbuild` to
omit impossible M/X cases from selected direct JSR and JSL calls:

```sh
snesrecomp-go/build/v2regen regen --rom ar.sfc --cfg-dir recomp \
  --out-dir build/gen-pruned --allow-stubs --prune-proven-call-mx
```

The emitter starts with unknown widths at each basic-block entry. A call can
become a single compiled call when emitted REP/SEP instructions establish both
bits, the intervening operations preserve them, and the exact target or an
equivalent compiled body exists. A status restore, emulation-mode exchange,
bus operation, or earlier call invalidates the tracked widths. The emitted
`block-local M/X proof` comment identifies each specialization. The normal
live-state switch handles sites with insufficient evidence, and authored
`force_variant_at` overrides take precedence.

The pass keeps the existing variant discovery and runtime dispatch table.
Dropping whole bodies requires separate reachability evidence for computed
calls, returns, and host entry points. For an A/B check, regenerate the same
ROM and configs to separate directories and compare the dispatch table,
diagnostics, and game replays. Use the block-local option on its own for this
comparison. The experimental global inference flag takes precedence when both
are enabled.

## Inventorying code regions before paging

`v2regen regen --region-report FILE` writes an optional JSON report from the
lowered IR. The report has per-variant basic blocks, local loop components,
known cross-entry references, and opaque boundaries. It also reports cyclic
groups of guest entries and matching typed-IR shapes at distinct addresses.
These matches are candidates for code sharing. Outlining still requires proof
of entry, exit, and guest-PC-sensitive behavior.

Use repeated `--region-root GROUP=BB:AAAA` to walk from known entry points and
inventory the overlap between groups. For a conditional view of an external
table dispatch, repeat `--region-dispatch GROUP=SITE,TARGET` with the targets
assumed for that group. Assume an entire table when no condition is supplied.
The report records unused assumptions, missing entry points, and opaque calls
or exits. Root and target inputs are guest ROM addresses. A port can use a
mode or scene table to choose these inputs.

The group graph uses guest entry addresses and admits the linked variants at
each reached address. The local CFG retains M/X. The report can overestimate
paths through decoded branches and can miss targets of open runtime transfers.
An IR loop's entries are relative to its containing routine. Compare the
result with replay coverage and linker sizes before choosing overlay contents.

```sh
v2regen regen --rom game.sfc --cfg-dir recomp --out-dir build/gen \
  --region-report build/regions.json
```

The report requires whole-ROM regeneration and is independent of
`--compact-code`. It makes no changes to generated C or the runtime.

## Reducing repeated generated code

Use `--compact-code` with either `v2regen regen` or `snesbuild regen` to
generate smaller native binaries. The default build keeps its existing code
generation. Build the compact output with the matching snesrecomp-go runtime.

```sh
snesrecomp-go/build/v2regen regen --rom ar.sfc --cfg-dir recomp \
  --out-dir build/gen-small --allow-stubs --compact-code
```

Compact mode considers every decoded opcode and factors the larger,
straight-line instruction expansions into shared native helpers. It binds
addresses and immediates as typed operands, keeps decimal arithmetic in
shared helpers, and uses shared width-dispatch tables for eligible direct
calls. It shares equivalent function bodies and terminal blocks, and stores
the differing operands of matching blocks in compact read-only records.
Sibling M/X entries can share a function when the compiled layout agrees.
The entry mode selects only the instruction runs that differ. Each public
entry keeps its identity, and status changes inside the function still use
the existing CPU state and control flow.

Compact mode also builds a typed routine graph before C emission. The graph
records branch destinations, call continuations and return-frame ownership.
Matching closed regions can share one native body even when an owner enters
through several labels. Each entry supplies its stack and return context.
Computed transfers and owner-specific contracts still use the native paths
that handle those cases.

The emitter can use one native call for a frequent three-instruction
template. Typed operand slots carry immediates and directly computed
addresses, while bus operations keep their original order. The local IR
pass also removes N/Z updates overwritten before a bus access or another
observable effect within the same guest block.

For a smaller build, put `compact-hot-pcs.txt` in the configuration directory.
List one six-digit hexadecimal guest block PC per line, with optional `#`
comments. Collect the PCs from the block history during representative
gameplay replays, then regenerate with the same `--compact-code` flag. The
listed blocks retain native execution. The emitter can store eligible
straight-line runs from other blocks as shared read-only instruction and
operand records, including simple instructions that would otherwise be inlined.
A shared executor applies those records in order and checks the watchdog at
block entry. The call site supplies the guest PC to tracing, so records can
share bytes across addresses. The generator sizes each operand slot by the
values it carries and pools exact records and suffixes. Native code owns
branches, calls and returns. Instructions
with multiple unsequenced indirect bus reads retain their original emission.

Packing adds runtime dispatch work in blocks that the profile missed.
Measure frame times with representative replays, including scenes outside
the profile coverage. Without the optional profile, compact mode uses its
native sharing passes. Authored call-width overrides retain precedence, and
the runtime entry registry still exposes its usual variants.

The flag enables shared return blocks, outlined entries and paired-tail
transfers, block-local call-width pruning, and the sharing passes described
below. A follow-up sharing pass checks the rewritten banks and helpers for
new matches. Compact helpers are shared across banks, so this flag requires
full regeneration. Include the generated `compact_v2.c` in the build along
with the generated bank units. Regenerating the full project with the flag
disabled removes the compact support files.

Measure both linked code size and target runtime speed. Sharing trades some
inlined code for helper calls and read-only operands.

### Compact shipping profile

Put a JSON string containing `"shipping"` in `compact-code.json` in the
configuration directory to select the shipping profile with `--compact-code`.
The same configuration can still generate a regular build with the flag off.
The profile removes entry and call-site diagnostics
and specializes transfers whose complete 8-bit or 16-bit address range
resolves to WRAM. It retains guest return addresses, dispatch entries and
hard missing-width guards.

The runtime follows the profile where it can. Plain return sites pass no
function name, and with `SNESRECOMP_MINIMAL_ACTIVATION_STACK` the activation
stack records its depth alone, so each function exit is one decrement.

Compile both the generated code and the runtime with
`SNESRECOMP_COMPACT_SHIPPING=1` and tracing disabled. The generated
`compact_v2.h` advertises this requirement with
`SNESRECOMP_COMPACT_SHIPPING_OUTPUT`. Use the profile for ports that do not
read names from the recompiler call stack and do not subscribe to WRAM write
events. The shipping runtime rejects memory subscriptions that could observe
WRAM. Projects that rely on these capabilities can use compact mode without
the profile file.

### Sharing across routines and banks

When a region appears in more than one routine, compact mode joins
identical guest states and decoded successors across the ROM and checks the
emitted blocks for exact equality. The original entry labels keep their
activation, and exits can resume at the owning routine's local labels.
This requires matching existing block boundaries. The `--region-report`
field `interior_landings` ranks additional candidates where the same guest
state starts a block in one owner and sits inside a block in another.
Its incoming-site counts describe decoded edges.

Compact mode stores closed, nonterminal indexed dispatches as tables of the
existing live-M/X routes. Exact four-slot vectors can borrow the corresponding
slots from the runtime registry. A shared helper runs the original guest stack setup, index calculation,
bounds check, and target call. The calling function owns its continuation and
handles parked and owned-unwind returns. Open transfers, absolute pointer
dispatches, and fixed-width terminal dispatches retain their existing lowering.
The pass keeps the usual M/X entry demands and safety guards.

Compact mode also shares closed routines across guest entry addresses.
The generator plans matches from
typed IR and verifies that the emitted bodies agree after relocating trace
and return PCs. A second match can carry varying typed operands in a compact
record. Every public entry keeps its original guest PC, M/X, and dispatch
identity. Routines with opaque exits, calls, or native replacements retain
their ordinary lowering. `--region-report` emits analysis independently of sharing.

Use `--ship-hooks` with compact generation to omit optional RTS dispatch
diagnostics. The live-width check and normal return fallback remain active.

The earlier `--share-intersections`, `--share-resolved-dispatch`,
`--share-ir-routines`, and `--outline-tail-transfers` switches remain accepted
with `--compact-code`. Counted BRK runs retain the trace PC, watchdog check,
and hook call at each guest instruction.

Matching conditional branches can share their private fall-through work
across routines. The helper preserves each guest trace PC and watchdog check.
The caller keeps both exit labels. The pass skips branches with too little
guest work to justify a helper call, and it keeps each M/X entry available
to runtime dispatch.

Use `--rdnmi-read-sites` to pass the guest instruction PC to the RDNMI callback
for fixed-address reads that reach $4210. It works with compact and ordinary
generation. Other reads still use normal bus mapping. A game adapter that
uses this metadata must pass guest PCs for its equivalent native reads and
check the callback struct size before reading the V3 field.

[Native families](CFG_FORMAT.md#native-families)
let a project opt into omitting decoded fallback bodies when its native
replacement covers every reachable entry state. The family manifest lists
the wrappers retained for linking. Prove complete admission and test the
game with the selected family before enabling it in a release build.

## Interpreting comparisons

| Result | Meaning |
|---|---|
| `exact_match` | All modeled semantic fields agree, including a closed target set. |
| `compatible_guard` | The proven continuations fit an authored safety guard; extra guarded cases are not claimed to execute. |
| `partial_match` | Known structure agrees, but some fields remain unresolved. |
| `conflict` | Independently known fields disagree. |
| `authored_only` | The declaration has not been independently proven; it is not necessarily wrong or gameplay-reachable. |
| `automatic` | Analysis found a dispatch fact with no corresponding authored declaration. |

Candidate addresses and runtime observations are not interchangeable with
static proofs. A decoded or configured routine is not necessarily reached in
gameplay, and a matching table address alone does not prove every table entry.
Do not remove configuration solely because a report looks plausible.

## Native command-stream layouts

### Command-owned callback frames (report v31)

Immediate callback prefixes now retain a `native_frame`: command-entry Y
offset, DB provenance, carry/decimal knowledge, and saved bytes in push order.
Saved Y and saved DB are data, not implicit JSR frames. A PEA word retains its
own push site; an opaque caller stack remains below the tracked command bytes.

For an immediate target already read from an independently rooted command
operand, the analyzer can scout a bounded native callback path at M0X0.
`conditional_native_callback_path` records PCs, required branch outcomes,
matched JSR/JSL returns or an exact PEA/RTS continuation, and the final stack,
DB and cursor state (`cursor_known` qualifies the reported cursor offset).
Calls are followed with tagged native return bytes; their stack, Y, DB and
status effects are not assumed to be preserved. Shared cleanup uses the
existing saved data rather than acquiring a new routine frame.

Only `owned_native_refetch` continues a conditional stream walk: an actual
edge must reach the selector's exact fetch with no outstanding call/command
bytes, restored entry DB and a known affine Y. For example, `PLA; INC A; PHA`
can adjust a saved cursor before `PLY`. `CLC; ADC #n` additionally requires
known binary mode; plausible pointer arithmetic does not establish CLD.
Unknown branch outcomes remain separate, conditional paths. A return through
the opaque caller stack ends the query rather than inventing a continuation.

Scout decodes have **no code ownership** and never create production entries,
closed dispatch facts, configuration or HLE replacements. They assume native
memory writes do not alias the tracked stack or change ROM/mapping, and do
not prove branch feasibility, termination, live PB or root reachability.
Authored data/exclusions/body/width overrides, HLE boundaries (including
physical mirrors and known fallback interiors), conflicting decoded/scouted
instruction ownership, unknown widths/status restoration, direct stack-relative
memory, dynamic transfers and unsupported operations stop the query.

Bounds are 256 instructions/path, eight callback alternatives, eight nested
native calls, 64 tracked bytes, and 65,536 total callback instruction queries
per report. Repeated native sites stop conservatively, including repeated
calls to the same routine. The existing 32 stream-step / 16 stream-path limits
also apply. Budget exits leave work unknown; they never certify a closed set.

### Conditional data arms (report v30)

`native_data_paths` describes the non-negative arm of a recognized tagged-word
fetch. The bounded native query keeps conditional branches separate, recording
their instruction PC, taken/not-taken outcome, successor, M/X context and
native instruction path. Unknown object values and flags do not select a
canonical branch. These alternatives are not a proof of path feasibility.

A path reaching the exact decoded fetch records its adjustment relative to
fetch-entry Y. The stream walker may follow that conditional edge. `STY` or
`TYA; ...; STA` into an indexed field instead records a point-in-time
`conditional_cursor_publications` value. Saving a cursor does **not** prove
that a later invocation reads it: aliases, object lifetime, intervening native
callbacks and host/interrupt behavior remain unresolved. Such publications
never create a resumed walk by themselves.

The query examines at most 64 instructions per native path and eight native
alternatives. Stream walks retain at most 16 alternative paths per selector
and starting position, with 32 command/data steps per path. Loop detection
carries across tagged/data boundaries. A budget stop explicitly leaves the
remaining alternatives unknown; no convenient prefix is selected as complete.
Calls, status/bank/stack/cursor clobbers, missing or pruned edges, HLE/body
overrides and unsupported memory effects remain barriers.

Walk data steps use `kind: untagged_data` and include their
`conditional_native_data_path`. The ordinary text summary separates path
counts, distinct selector/start pairs, raw operand emissions, unique native
load/ROM-source pairs and distinct candidate addresses. Repeated branch
histories are not new source sites. Shared-cleanup addresses may be candidates
too; an address reference does not authorize treating a continuation as an
ordinary routine.

No production roots, configuration entries or closed dispatch facts are
created. The static database's proof requirements and generated behavior are
unchanged.

### Rooted command walks (report v29)

`command_stream_walks` joins existing `command_stream_roots` references with
native command-prefix operands. It starts exactly at each independently
identified first-fetch address; it does not scan adjacent bytes for tags or
accept census targets as stream roots. `root_references` indexes the root and
reference records in this same report, retaining their input-path provenance.
Repeated origins share one walk without being counted as new source sites.

Each step records the actual ROM command word, selected native handler and any
immediate/deferred callback operand's source address and value. Matching native
consumers supply **open candidate addresses** in their decoded PB and M/X
contexts. The live PB may be a mirror, and matching object-field offsets still
does not establish object identity or lifetime. These are conditional ROM
references, not gameplay reachability, closed target sets, or proven entries.
They are not imported by regeneration or the proven analysis database.

Commands also expose `native_refetch_paths`: at most 64 already-decoded,
single-successor instructions from the command entry back to the recognized
fetch. A `linear_native_refetch` records the complete Y adjustment for that
native path, including any decrement immediately before the next fetch. It
does not assume the command length equals its prefix's operand size. A
separately owned fetch can be reached through its actual decoded direct edge;
the query never concatenates owner prologues or decodes through missing code.

A walk continues only when all available native refetch summaries agree.
Unknown calls, conditional branches, Y/DB/status/stack changes, unsupported
memory effects, HLE/body overrides, and missing/ambiguous command bodies stop
it. Report v30 separately handles bounded data-arm alternatives as described
above. Cursor cycles and a 32-step budget terminate it deterministically.
Indexed-read/bank boundary crossings
are conservatively rejected, not truncated or assumed physically contiguous.
Native field writes remain conditional on ordinary RAM/ROM ownership and no
I/O, mapping, asynchronous, or host interference.

Verbose text uses `[COMMAND-WALK]` and `native-refetch` lines; ordinary text
reports the conditional walk count. A stopped walk may contain a useful
operand reference without proving the callback's return or subsequent cursor.
No function/configuration entry is created, and no HLE is removed.

### Deferred field callbacks (report v28)

`deferred_field_dispatches` identifies the native pattern
`LDA field,X; ...; STA scratch; ...; JMP (scratch)` at a known 16-bit
accumulator width. Each record retains the load/store/jump PCs, native path,
M/X, addressing mode, field offset, decoded program bank and the D required
for the scratch spelling to alias the bank-zero jump pointer. The target bank
remains live PB. The bounded predecessor query stops at ambiguous joins,
external entry boundaries, calls, unknown writes/clobbers and status changes.
Branch paths and potential stack/scratch aliases remain conditional.

A command prefix that loads a stream word and stores it into an indexed field
now reports `deferred_field_operand` and stops at `deferred_field_store`.
Matching field-mode/offset consumer records appear under
`conditional_consumers`. This distinguishes a deferred callback from an
immediate scratch dispatch, but does **not** establish object identity, D/DB/X
aliasing, intervening writes, stream roots, command length, callback values or
return ownership. Different address modes/offsets are not joined. Neither these
relationships nor their command prefixes become proven database facts.

Verbose output uses `[DEFERRED-FIELD]` and `deferred-field` lines. Independently,
the optional stored-target generator can inventory literal word writes to such
fields as open cold-AOT candidates; see
[experimental cold entries](EXPERIMENTAL_STORED_TARGETS.md). Data-derived stream
operands are never converted into literal roots by that inventory.

Report v20 adds `command_streams` (JSON) and `[COMMAND-STREAM]` records
(`--verbose`). This first increment recognizes a word fetch through Y whose
high byte selects a native command using `BMI`, `XBA`, a mask, a word-table
index, and `JMP (table,X)`. Addresses, masks, slots, and bank values come from
decoded instructions; no game-specific command numbers are built in.

Each command record describes at most 64 already-decoded instructions before
its first unsupported operation or control transfer. Callback-operand records
include the load and scratch-store PCs, offset relative to command-entry Y,
cursor advance, bank provenance, and indirect-jump site. Indexed cursor saves
are retained as **conditional** writes, not assumed nonaliasing stores. A PEA
word still on top of the symbolic stack is reported as a pushed word, never
automatically as a return PC or a call contract. The eventual target uses live
PB; the decoded program bank is only contextual evidence.

Sibling command bodies can be joined only when their exact M0X0 entry is
already decoded. Unknown calls, changed widths, cursor clobbers, unmodeled
writes, ambiguous branches, cycles, and ownership boundaries stop the prefix.
Shared native handlers retain each command index. Repeated caller contexts are
deduplicated without discarding different prefix interpretations.

**Layout records alone do not walk script data or add AOT roots.** A selector mask is not
a valid-table-length proof, cursor advance before a callback is not the entire
command length, and a callback may alter the saved cursor or choose shared
cleanup. Independent stream roots, ROM ownership/bank state, scratch aliases,
complete command successors, and live-M/X/return contracts remain explicit
proof obligations. No command-layout evidence enters `--out-analysis` facts or
removes authored HLE/configuration.

The query uses the normal shadow-analysis entry closure. It does not import
experimental regeneration roots or runtime observations automatically. A study
seeded at a known interpreter entry validates its layout only, not automatic
discovery or reachability of that interpreter. Existing v17–v19 proven-fact
databases remain supported; v20 adds report-only evidence, not new fact rules.

## Call inputs and ROM stream references

Report v21 adds `command_stream_roots` and `[COMMAND-ROOT-INPUT]` records. These
describe **ROM data references**, not generated function roots. The query joins
a pointer-table read to a direct `TAY`/command-fetch path, then follows literal
arguments through decoded direct calls, tail jumps, and external block edges.
Each reference preserves the literal definition/value, every caller and passed
register value, the callee's transformed table index, the pointer-word read,
and the resulting stream/first-fetch addresses. An input ID is never confused
with its scaled table index.

Call destinations may join through mapper-equivalent ROM addresses only with
matching decoded M/X. This does not substitute canonical PB for live PB. The
table-read bank and the bank at cursor use are recovered separately, including
literal stack-based DB setup; a long pointer-table read may use another bank
entirely. Pointer words and initial fetches must be ROM-mapped. This increment
rejects bank-boundary arithmetic instead of silently truncating addresses.

Limits are four caller levels, 128 input-query steps, and 128 references per
initializer. Recursion, ambiguous predecessors, unknown calls, width changes,
mutable-memory arguments, unknown banks, and exhausted budgets remain explicit
issues. This first query does not turn masks on unknown inputs, same-spelling
memory writers, or neighboring table records into literal inputs. Results are
conditional on decoded call paths; they do not prove gameplay reachability or
the complete input domain. They never enter the proven-fact database, regenerate
code, or remove authored HLE/configuration. v17–v20 databases remain supported.

Report v22 extends this query to **ROM-derived inputs**. A word loaded by
absolute, long, absolute-indexed, or long-X addressing can supply an ID or an
index to another ROM read. The index must resolve to a literal or another
concrete ROM word along a decoded input path; masking an unknown value does
not authorize enumerating neighboring records. Up to four nested reads per
local expression are supported within the existing shared input-query budget.

`rom_input_reads` preserves each load PC/M/X, addressing mode, bank evidence,
index, effective ROM address and loaded word, in dependency order. The seed
literal (if any), values passed through wrappers, and final pointer-table index
remain separate. A fixed ROM load has no invented `literal_value` or
`literal_definition_pc`. Successful ROM-derived references have status
`ROM_data_call_path_stream_reference`; literal-only references retain their
v21 status and fields. Verbose output includes `ROM-input` lines.

Banks must be locally constant at each load. Entry DB, DB after unknown calls,
and `PHK`-derived DB are not guessed: live PB can differ from a decoded owner's
bank through a mirror. Each byte uses the cartridge mapper, including HiROM
ROM data below `$8000`. WRAM/hardware/unmapped addresses, bank crossings, narrow
loads, ambiguous indices and read-depth exhaustion stop the query explicitly.
This is still conditional ROM evidence, not proof of cartridge-write behavior,
reachable streams, command grammar, or executable callbacks. No new facts are
exported to the generation database; v17–v21 fact databases remain supported.

Report v23 adds a narrow **local WRAM store-to-load query**, recorded in
`local_wram_inputs` and verbose `local-WRAM` lines. Both accessed byte addresses
must be known on the decoded path. It supports scalar and indexed DP, absolute,
and long forms, requiring proven D/DB and locally literal index expressions.
WRAM mirrors are normalized by byte address, so a long store through bank `$7E`
can match a load through bank-zero low WRAM without equating every `$offset,X`
in the game. Different indices, D values, or banks are never silently merged.

The nearest overlapping write must be a full-word STA/STX/STY or STZ. Partial
overwrites, RMW aliases, unknown writes, hardware/DMA writes, calls, stack
operations, ambiguous paths and external entry boundaries stop the query.
Known disjoint WRAM writes may be crossed and are retained as proof witnesses.
A loop backedge cannot supply the first invocation's store or address setup.
The search is limited to 64 predecessor instructions; local and ROM dependencies
share the four-read depth limit and existing 128-step input budget.

The stored word may resolve through literal/direct-caller values, ROM reads,
or another bounded local store. The address may not come from a guessed object
allocation or a Cartesian product of callers. Successful records have status
`local_WRAM_call_path_stream_reference` and retain store/load PCs and M/X,
both bus address expressions, normalized WRAM offsets, disjoint writes and
the substituted word. STZ is not mislabeled as a literal-load definition.

These are still **conditional local dependencies**, not whole-game reaching
definitions: interrupt/HLE/external-write noninterference and cross-call object
lifetimes are not proven. No such dependency becomes a dispatch fact, changes
generated C, or removes an authored HLE. v17–v22 fact databases remain supported.

Report v24 adds `conditional_input_paths` to root initializers. A bounded query
can follow distinct decoded predecessors through a merge instead of discarding
every value at that merge. Each expression retains its required predecessor
edges (PC, M/X, opcode and operand); resulting references copy those choices in
`required_input_edges`. These are conditional paths, **not proven branch
outcomes**. Paths are never combined into a canonical input or a closed domain.
Verbose output shows `conditional-input` and `requires-edge` lines.

This specialized query supports native word INC/DEC and index increments, plus
immediate ADC/SBC only with proven local carry and binary (decimal-clear) state.
Unknown carry/decimal flags and explicit decimal mode stay unresolved; neither
ROM plausibility nor an observed target selects a binary interpretation. Flag
evidence remains on the operation in the expression. External entries cannot
borrow a later loop iteration's value or flag setup. Other call-input, table,
generation, and HLE policies retain their existing rules.

Limits are eight alternative histories, 64 query expansions and 16 recursive
levels, alongside the existing input/reference budgets. Exhaustion marks the
root truncated. A report can contain both recovered conditional references and
unresolved paths; the former do not establish completeness. No conditional
path becomes a generation fact. v17–v23 fact databases remain supported.

Report v25 applies the same bounded expression query to direct call, tail and
decoded-boundary inputs of stream initializers. It carries each argument's
predecessor choices in `calls[].required_input_edges` and native C/D evidence
in `native_flags_before_transfer`, with exact call M/X. An entry-preserved flag
can resolve only through the **same argument call chain**, joined by mapper
identity and M/X, never by combining independent callers' value/flag sets.
Successful ADC/SBC substitutions retain `arithmetic_evidence`, including the
operation context, flag values and their definition PCs. Verbose output adds
`caller-requires-edge` and `arithmetic` lines.

An unknown callee, PLP/RTI or other status barrier cannot supply a flag summary.
Explicit decimal mode and unknown flags remain unresolved; a rejected caller
does not erase another caller's independently supported reference. If a literal
argument has no correlated incoming call chain, an unknown entry flag stays
unknown. External-entry backedges cannot supply first-invocation flags or
values, even when the first native instruction is arithmetic. This does not
prove branch feasibility, native/HLE equivalence, all callers, or whole-stream
ownership. The existing depth/path/input bounds still apply; path exhaustion
is reported as `caller_input_path_budget`. Generation and HLE policy are
unchanged, and v17–v24 fact databases remain supported.

Report v26 can cross a native direct call while tracing C/D when its bounded
decoded body supplies a compatible summary. `native_call_dependency` retains
the caller context, call PC/target, entry M/X, decoded continuations, the flag
before the call, and the callee summary. A summary reports C/D as `preserve`,
`clear`, `set`, or `unknown`, together with return PCs/M/X and nested direct-call
dependencies. `entry_flag_source` retains the correlated caller evidence when
an entry flag is substituted. Verbose output includes `native-status` lines.

The summary uses a finite symbolic fixed point over local CFG paths; conflicting
exits are joined, not selected. Direct acyclic call summaries compose only when
RTS/RTL and every returned M/X are covered by the decoded continuation states.
Known push/pull widths must leave a balanced stack depth at return and agree
at joins. Limits are 256 instructions per body, 4,096 worklist steps per summary
request, eight nested bodies, and 32 tracked stack bytes. Recursion, absent or
ambiguous mapper-equivalent bodies, pruned/computed control flow, external
boundaries, HLE replacements (including conditional hooks), SP assignment,
PHP/PLP, RTI, waits and unsupported effects remain explicit barriers. PHP/PLP
preservation is deliberately not inferred from mere textual balance.

These summaries are conditional on ordinary native matched returns, native
instruction ownership, and no stack/control aliasing or asynchronous/HLE
interference. They do not prove termination, branch feasibility, reachable code,
or a production return contract. A caller argument is still not propagated
through a callee merely because its C/D summary is known. No generated code,
dispatch fact, authored override or HLE definition is changed. v17–v25 fact
databases remain supported.

Report v27 composes native status summaries across direct long jumps and
decoded ownership boundaries, including shared tails and separately decoded
call continuations. These dependencies have `transfer: JML` or
`transfer: decoded_boundary`; they retain the active routine's return kind,
not a synthetic new call frame. Returned M/X is propagated to the enclosing
summary. Every local or shared exit contributes to its C/D join.

Composition requires zero live tracked stack bytes and no saved-status history
at the boundary. A cross-bank long tail cannot use an RTS frame, because RTS
does not restore PB. Unknown target bodies, HLE/alias conflicts, mismatched
returns, cycles and budgets remain barriers. No neighboring bytes are decoded
to fill a missing body. This is still conditional native status evidence only;
it does not change generated control flow or export code roots. v17–v26 fact
databases remain supported.

The next proof obligation is the complete command grammar: operand lengths,
data records, cursor changes, script branches, and callback continuation
effects. A valid stream reference alone does not authorize searching adjacent
bytes for code-looking words or treating an observed callback as a static fact.

## Materializing a reduced configuration

To export a usable reduced configuration, choose a new, isolated output
directory whose parent already exists:

```sh
snesrecomp-go/build/snesbuild materialize --root . --rom game.sfc \
  --out-dir build/static-bundle --jobs 8 --allow-stubs
```

`v2regen materialize` accepts the same options. The command writes `recomp/`,
`analysis-db.json`, and `gen/` only after the full and reduced configurations
produce byte-identical C and headers in proven-analysis mode. It preserves
HLE definitions and overrides and does not edit the source configuration.

Keep the database with the reduced configuration: generation validates its
schema, ROM identity, and static evidence. Speculative findings and runtime-only
observations are not exportable replacement facts. A single-bank report cannot
serve as a whole-ROM database.

`--allow-stubs` permits existing diagnostics; it does not bypass the equality
check or establish gameplay coverage. Test the exported project before adopting
it as your working configuration.

See [project integration](PROJECT_INTEGRATION.md) for generation/build options
and [configuration syntax](CFG_FORMAT.md) for authored directives.
