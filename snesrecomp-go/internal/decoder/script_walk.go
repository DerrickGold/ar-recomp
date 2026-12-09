package decoder

import (
	"fmt"
	"sort"

	"github.com/DerrickGold/snesrecomp-go/internal/cpu65816"
	"github.com/DerrickGold/snesrecomp-go/internal/rom"
)

// Threaded script walk.
//
// A direct-threaded interpreter enters each handler with X at the handler's own
// word in the script. What a handler does with X before its next indirect jump
// is its effect on the script position: the plain "next" reads mem16[X0+2], a
// jump reads mem16[mem16[X0+2]], a table dispatch reads through a RAM variable
// an earlier handler loaded from its operand. The index tracer recovers those
// expressions from each handler's code; this walk evaluates them at a concrete
// script position and follows the result.
//
// Every word the walk lands on as a handler is a root: it is where the
// interpreter would jump, whether the handler ends with another dispatch or a
// plain return. Operands are skipped exactly because each handler says how far
// it advances. This is still an open inventory: values the trace cannot follow
// (object fields, results of calls) end a path.

const (
	scriptWalkStepLimit    = 50000
	scriptWalkEvalLimit    = 500000
	scriptWalkValueLimit   = 64
	scriptWalkTableLimit   = 1024
	scriptWalkListLimit    = 32
	scriptWalkVisitLimit   = 4
	scriptWalkInsnLimit    = 512
	scriptWalkFieldLimit   = 1024
	scriptWalkProductLimit = 4096
	scriptWalkPassLimit    = 6
)

type scriptExit struct {
	call    bool
	offset  uint16
	pointer *indexNode
	m, x    uint8
	// Y holds the same pointer as X at the dispatch.
	y bool
}

// scriptStore is a 16-bit store. A plain store names its variable in slot. An
// indexed one (STA $04,X) carries the address it writes as an expression: the
// index register plus the operand.
type scriptStore struct {
	slot    uint16
	value   *indexNode
	address *indexNode
	// The value is computed from what the store's own variable or field
	// held: a counter or a running pointer, which has no fixed set of values.
	self bool
}

// scriptJump is a JMP (variable).
type scriptJump struct {
	slot uint16
	m, x uint8
}

type scriptHandler struct {
	exits  []scriptExit
	stores []scriptStore
	jumps  []scriptJump
}

// scriptValue is the result of evaluating an expression at a script position.
type scriptValue struct {
	values []uint16
	known  bool
	// Table bases added to an index the walk could not evaluate.
	bases []uint16
	// Ordered runs: what a loop's stepping register takes, trip by trip. A
	// consumer reads each run until the first entry that does not hold.
	runs [][]uint16
}

// walkEnv is what RAM variables hold where an expression is evaluated: the
// stores of the path or function at hand, then the ones made anywhere.
type walkEnv struct {
	vars   map[uint16][]uint16
	shared map[uint16][]uint16
}

func (e *walkEnv) lookup(slot uint16) ([]uint16, bool) {
	if e == nil {
		return nil, false
	}
	if values, bound := e.vars[slot]; bound {
		return values, true
	}
	values, bound := e.shared[slot]
	return values, bound
}

// with returns the environment with one more store of its own.
func (e *walkEnv) with(slot uint16, values []uint16) *walkEnv {
	vars := make(map[uint16][]uint16, len(e.vars)+1)
	for slot, values := range e.vars {
		vars[slot] = values
	}
	vars[slot] = values
	return &walkEnv{vars: vars, shared: e.shared}
}

type scriptWalker struct {
	image    rom.Image
	regions  []DataRegion
	handlers map[threadedProbe]*scriptHandler
	targets  map[uint32]bool
	// What the program stores in its RAM variables and, by bank and offset,
	// the ROM pointers it stores in the fields of its objects; grown is set
	// when either gains a value.
	globals map[uint16][]uint16
	fields  map[uint32][]uint16
	grown   bool
	// The variables and fields that gained a value since the list was last
	// drained, as reader keys.
	changed []uint64
	// A set of values outgrew its limit and lost some.
	capped bool
	// A sum had too many combinations to enumerate.
	wide  bool
	calls *callEffects
}

// Reader keys: a variable is its address, a field its bank and offset.
func variableKey(slot uint16) uint64           { return uint64(slot) }
func fieldKey(bank byte, offset uint16) uint64 { return 1<<32 | uint64(bank)<<16 | uint64(offset) }

func newScriptWalker(image rom.Image, regions []DataRegion, cache *DiscoveryCache) *scriptWalker {
	calls := newCallEffects(image, regions)
	calls.cache = cache.calls
	return &scriptWalker{image: image, regions: regions, handlers: cache.handlers, targets: map[uint32]bool{},
		globals: map[uint16][]uint16{}, fields: map[uint32][]uint16{}, calls: calls}
}

func (w *scriptWalker) word(bank byte, address uint32) (uint16, bool) {
	if address >= 0xffff || address < 0x8000 || !w.image.IsROM(bank, uint16(address)) {
		return 0, false
	}
	bytes, err := w.image.Slice(bank, uint16(address), 2)
	if err != nil || len(bytes) < 2 {
		return 0, false
	}
	return uint16(bytes[0]) | uint16(bytes[1])<<8, true
}

func (w *scriptWalker) code(bank byte, address uint16) bool {
	return address >= 0x8000 && w.image.IsROM(bank, address) && !inDataRegion(w.regions, bank, address)
}

// handler decodes and summarises the routine at pc, or returns nil when the
// bytes there are not a routine.
func (w *scriptWalker) handler(bank byte, address uint16, m, x uint8) *scriptHandler {
	if !w.code(bank, address) {
		return nil
	}
	pc := threadedProbe{Address24(bank, address), m, x}
	if h, known := w.handlers[pc]; known {
		return h
	}
	w.handlers[pc] = nil
	g, err := DecodeFunction(w.image, bank, address, m, x, Options{MaxInstructions: scriptWalkInsnLimit, DataRegions: w.regions})
	if err != nil || len(g.Instructions) == 0 {
		return nil
	}
	h := summariseDispatches(g, newIndexTracer(g, w.calls), true)
	w.handlers[pc] = h
	return h
}

// summariseDispatches collects what the walk needs of a decoded routine: its
// indexed indirect calls and jumps, its jumps through a variable, and its
// 16-bit stores. A strict summary is nil for bytes that hold BRK, COP, WDM or
// STP, which code reached through a pointer does not.
func summariseDispatches(g *Graph, tracer *indexTracer, strict bool) *scriptHandler {
	h := &scriptHandler{}
	for _, key := range g.Order {
		d := g.Instructions[key]
		if d == nil || d.Instruction == nil {
			continue
		}
		i := d.Instruction
		switch i.Mnemonic {
		case "BRK", "COP", "WDM", "STP":
			if strict {
				return nil
			}
		}
		if indexedIndirect(i) {
			if key.X == 0 {
				pointer := tracer.before(key, "X", indexTraceStepLimit)
				h.exits = append(h.exits, scriptExit{
					call: i.Opcode == 0xfc, offset: uint16(i.Operand), pointer: pointer, m: key.M, x: key.X,
					// TYX / JMP ($0000,X): the routine is entered with both.
					y: tracer.before(key, "Y", indexTraceStepLimit) == pointer,
				})
			}
			continue
		}
		if i.Opcode == 0x6c && i.Operand < 0x2000 {
			h.jumps = append(h.jumps, scriptJump{uint16(i.Operand), key.M, key.X})
			continue
		}
		bank := byte(key.PC >> 16)
		depends := func(value *indexNode, on uint64) bool {
			keys := map[uint64]bool{}
			reads(value, bank, map[*indexNode]bool{}, keys)
			return keys[on]
		}
		if reg, wide := storeRegister(d); reg != "" {
			if wide {
				value := tracer.before(key, reg, indexTraceStepLimit)
				h.stores = append(h.stores, scriptStore{slot: uint16(i.Operand), value: value, self: depends(value, variableKey(uint16(i.Operand)))})
			}
			continue
		}
		if reg, index := indexedStoreRegisters(d); reg != "" {
			store := scriptStore{
				value:   tracer.before(key, reg, indexTraceStepLimit),
				address: &indexNode{op: indexAdd, a: tracer.before(key, index, indexTraceStepLimit), b: indexConstant(uint16(i.Operand))},
			}
			if offset, _, ok := fieldOffset(store.address); ok {
				store.self = depends(store.value, fieldKey(bank, offset))
			}
			h.stores = append(h.stores, store)
		}
	}
	return h
}

// indexedStoreRegisters names the register a 16-bit indexed store to RAM writes
// and the 16-bit register that indexes it.
func indexedStoreRegisters(d *DecodedInstruction) (reg, index string) {
	i := d.Instruction
	if i.Operand >= 0x2000 || d.Key.X != 0 {
		return "", ""
	}
	switch i.Mode {
	case cpu65816.DPX, cpu65816.ABSX:
		index = "X"
	case cpu65816.DPY, cpu65816.ABSY:
		index = "Y"
	default:
		return "", ""
	}
	switch {
	case i.Mnemonic == "STA" && d.Key.M == 0:
		return "A", index
	case i.Mnemonic == "STX" && index == "Y":
		return "X", index
	case i.Mnemonic == "STY" && index == "X":
		return "Y", index
	}
	return "", ""
}

// fieldOffset splits an address into one base the walk cannot place plus
// constants, and returns the constants' sum: the field of an object the base
// points at, or the address of an array the base indexes. base is that term.
func fieldOffset(address *indexNode) (offset uint16, base *indexNode, ok bool) {
	constants, others := 0, 0
	var visit func(n *indexNode)
	visit = func(n *indexNode) {
		switch {
		case n == nil:
		case n.op == indexAdd:
			visit(n.a)
			visit(n.b)
		case n.op == indexConst:
			offset += n.value
			constants++
		default:
			base = n
			others++
		}
	}
	visit(address)
	return offset, base, constants != 0 && others == 1 && offset < 0x2000
}

// addValues merges values into a set, only ROM pointers when asked, and
// reports whether the set gained one.
func (w *scriptWalker) addValues(have, values []uint16, pointers bool) ([]uint16, bool) {
	merged := append([]uint16(nil), have...)
	for _, value := range values {
		if value >= 0x8000 || !pointers {
			merged = append(merged, value)
		}
	}
	sort.Slice(merged, func(a, b int) bool { return merged[a] < merged[b] })
	n := 0
	for i, v := range merged {
		if i == 0 || v != merged[n-1] {
			merged[n] = v
			n++
		}
	}
	merged = merged[:n]
	if len(merged) > scriptWalkFieldLimit {
		if len(have) >= scriptWalkFieldLimit {
			return have, false
		}
		w.capped = true
		merged = merged[:scriptWalkFieldLimit]
	}
	return merged, len(merged) != len(have)
}

// record keeps a store's value for readers elsewhere in the program: a
// variable outside the direct page, or an object field.
func (w *scriptWalker) record(store scriptStore, bank byte, value scriptValue) {
	if !value.known || store.self {
		return
	}
	if store.address == nil {
		if store.slot < 0x100 {
			return // direct-page scratch: every routine reuses it
		}
		merged, grew := w.addValues(w.globals[store.slot], value.values, false)
		if grew {
			w.globals[store.slot], w.grown = merged, true
			w.changed = append(w.changed, variableKey(store.slot))
		}
		return
	}
	if offset, _, ok := fieldOffset(store.address); ok {
		field := uint32(bank)<<16 | uint32(offset)
		merged, grew := w.addValues(w.fields[field], value.values, true)
		if grew {
			w.fields[field], w.grown = merged, true
			w.changed = append(w.changed, fieldKey(bank, offset))
		}
	}
}

// sequences returns the value as runs: its own, or each value alone.
func (v scriptValue) sequences() [][]uint16 {
	if v.runs != nil {
		return v.runs
	}
	runs := make([][]uint16, len(v.values))
	for i, value := range v.values {
		runs[i] = []uint16{value}
	}
	return runs
}

func capValues(values []uint16) []uint16 {
	sort.Slice(values, func(a, b int) bool { return values[a] < values[b] })
	n := 0
	for i, v := range values {
		if i == 0 || v != values[n-1] {
			values[n] = v
			n++
		}
	}
	values = values[:n]
	if len(values) > scriptWalkValueLimit {
		values = values[:scriptWalkValueLimit]
	}
	return values
}

// table reads the entries of a pointer table selected by an unknown index: up
// to the first word that is not a ROM address, and never into its own targets.
// Each distinct entry is returned once: a table indexed by an animation frame
// or a state repeats the same few pointers over hundreds of slots.
func (w *scriptWalker) table(bank byte, base uint16) []uint16 {
	var entries []uint16
	seen := map[uint16]bool{}
	lowest := uint32(0x10000)
	for n := uint32(0); n < scriptWalkTableLimit && len(entries) < scriptWalkValueLimit; n++ {
		position := uint32(base) + 2*n
		if position >= lowest {
			break
		}
		value, ok := w.word(bank, position)
		if !ok || value < 0x8000 || !w.image.IsROM(bank, value) {
			break
		}
		if !seen[value] {
			seen[value] = true
			entries = append(entries, value)
		}
		if uint32(value) > uint32(base) && uint32(value) < lowest {
			lowest = uint32(value)
		}
	}
	return entries
}

// eval evaluates an expression for code in bank, given what the registers held
// on entry and what the variables hold.
func (w *scriptWalker) eval(n *indexNode, bank byte, entry map[string][]uint16, env *walkEnv) scriptValue {
	e := evaluation{w: w, bank: bank, entry: entry, env: env}
	return e.value(n)
}

// evaluation is one eval call. Expressions share subtrees (both sides of a
// merge, a value added to itself), so each node is evaluated once.
type evaluation struct {
	w     *scriptWalker
	bank  byte
	entry map[string][]uint16
	env   *walkEnv
	done  map[*indexNode]scriptValue
}

func (e *evaluation) value(n *indexNode) scriptValue {
	if n.a == nil && n.b == nil {
		return e.compute(n)
	}
	if value, done := e.done[n]; done {
		return value
	}
	value := e.compute(n)
	if e.done == nil {
		e.done = map[*indexNode]scriptValue{}
	}
	e.done[n] = value
	return value
}

func (e *evaluation) compute(n *indexNode) scriptValue {
	w, bank, entry, env := e.w, e.bank, e.entry, e.env
	switch n.op {
	case indexConst:
		return scriptValue{values: []uint16{n.value}, known: true}
	case indexEntry:
		// Bound to nothing: a pointer into ROM whose value is not at hand.
		if values := entry[n.reg]; len(values) != 0 {
			return scriptValue{values: values, known: true}
		}
	case indexRAM:
		if values, bound := env.lookup(n.value); bound {
			return scriptValue{values: values, known: true}
		}
	case indexAdd:
		a, b := e.value(n.a), e.value(n.b)
		switch {
		case a.known && b.known && (a.runs != nil) != (b.runs != nil):
			// A run moved by a constant is still a run.
			moving, by := a, b
			if b.runs != nil {
				moving, by = b, a
			}
			if len(by.values) != 1 {
				return scriptValue{}
			}
			out := scriptValue{known: true}
			for _, run := range moving.runs {
				moved := make([]uint16, len(run))
				for i, v := range run {
					moved[i] = v + by.values[0]
				}
				out.runs = append(out.runs, moved)
				out.values = append(out.values, moved[0])
			}
			return out
		case a.known && b.known:
			if len(a.values)*len(b.values) > scriptWalkProductLimit {
				w.wide = true
				return scriptValue{}
			}
			var sums []uint16
			for _, x := range a.values {
				for _, y := range b.values {
					sums = append(sums, x+y)
				}
			}
			return scriptValue{values: capValues(sums), known: true}
		case a.known || b.known:
			// A known base plus an index the walk cannot evaluate; a constant
			// added to such a base moves the base.
			known, unknown := a, b
			if b.known {
				known, unknown = b, a
			}
			if len(unknown.bases) == 0 {
				return scriptValue{bases: known.values}
			}
			var moved []uint16
			for _, base := range unknown.bases {
				for _, delta := range known.values {
					moved = append(moved, base+delta)
				}
			}
			return scriptValue{bases: capValues(moved)}
		}
	case indexStride:
		a := e.value(n.a)
		if !a.known {
			return scriptValue{}
		}
		out := scriptValue{known: true}
		for _, start := range a.values {
			run := make([]uint16, 0, scriptWalkListLimit)
			for trip := 0; trip < scriptWalkListLimit; trip++ {
				run = append(run, start+uint16(int(int16(n.value))*trip))
			}
			out.runs = append(out.runs, run)
			out.values = append(out.values, start)
		}
		return out
	case indexAnd:
		a, b := e.value(n.a), e.value(n.b)
		if a.known && b.known && len(b.values) == 1 {
			masked := make([]uint16, len(a.values))
			for i, v := range a.values {
				masked[i] = v & b.values[0]
			}
			return scriptValue{values: capValues(masked), known: true}
		}
	case indexMem:
		a := e.value(n.a)
		var read []uint16
		if a.runs != nil {
			// A list: one element per trip, up to its terminator.
			out := scriptValue{}
			for _, run := range a.runs {
				var elements []uint16
				for _, address := range run {
					value, ok := w.word(bank, uint32(address))
					if !ok || value < 0x8000 {
						break
					}
					elements = append(elements, value)
				}
				if len(elements) != 0 {
					out.runs = append(out.runs, elements)
					out.values = append(out.values, elements...)
					out.known = true
				}
			}
			return out
		}
		rom := false
		if a.known {
			for _, address := range a.values {
				rom = rom || address >= 0x8000
				if value, ok := w.word(bank, uint32(address)); ok {
					read = append(read, value)
				}
			}
		}
		for _, base := range a.bases {
			if base >= 0x8000 {
				rom = true
				read = append(read, w.table(bank, base)...)
			}
		}
		if len(read) != 0 || rom {
			return scriptValue{values: capValues(read), known: len(read) != 0}
		}
		// Not a ROM read: a field of the object the base points at, or an
		// element of a RAM array, holding what the program stored there.
		if offset, base, ok := fieldOffset(n.a); ok {
			if values, bound := entry[base.reg]; base.op == indexEntry && bound && len(values) == 0 {
				return scriptValue{} // a script operand, not a field
			}
			values := w.fields[uint32(bank)<<16|uint32(offset)]
			return scriptValue{values: values, known: len(values) != 0}
		}
		return scriptValue{}
	case indexMerge:
		a, b := e.value(n.a), e.value(n.b)
		out := scriptValue{known: a.known || b.known, bases: append(append([]uint16(nil), a.bases...), b.bases...)}
		if a.known {
			out.values = append(out.values, a.values...)
		}
		if b.known {
			out.values = append(out.values, b.values...)
		}
		out.values = capValues(out.values)
		return out
	}
	return scriptValue{}
}

// IndexedDispatchWalkTargets returns the routines reached through indexed
// indirect calls and jumps whose index the trace can evaluate.
//
// It starts from two kinds of place. Threaded scripts start where the script
// scan accepts them, with X at the script. Ordinary functions contribute every
// site whose index evaluates from constants and ROM tables alone
// (LDY $8A79,X / LDX $0000,Y / JSR ($0000,X)), or once the function's entry
// registers are bound to the 16-bit constants its direct callers load
// (LDX #table / JSR helper), or from what the program stores elsewhere: a RAM
// variable set from a table or a constant (LDA $855F,X / STA $1EFE ...
// LDX $1EFE / JSR ($0002,X)), or a field of an object (STY $00,X in one
// routine, LDA $00,X in another).
//
// Variables and fields are collected over the whole program, without regard to
// which object a field belongs to or when a store runs: a field is its offset
// from whatever register points at the object, per bank. Stores feed loads
// that feed other stores, so the collection and the walk repeat until neither
// gains a value.
//
// From each dispatch the walk continues into the routine it lands on, entered
// with X still at the pointer the dispatch read through: the next script
// position for a threaded handler, the record or list cell for a routine called
// from a table. That routine's own dispatches are evaluated the same way, with
// the RAM variables earlier steps loaded from their operands. An index the
// trace cannot evaluate selects every entry of a table, and a register a loop
// steps takes each element of a list up to its terminator.
//
// limits names the limits the walk ran into, each of which leaves the
// inventory short of what the trace could reach. scripts is the script scan of
// the same graphs; cache may be nil.
func IndexedDispatchWalkTargets(image rom.Image, graphs []*Graph, regions []DataRegion, scripts *ThreadedScripts, jobs int, cache *DiscoveryCache) (targets []uint32, limits []string) {
	if cache == nil {
		cache = NewDiscoveryCache()
	}
	w := newScriptWalker(image, regions, cache)
	graphs = sortedGraphs(graphs)
	scripted, starts := scripts.Targets, scripts.starts
	stepped, evaluated := false, false
	// Routines entered with X, and with Y, at a ROM pointer: handlers the scan
	// accepted, and whatever a walk lands on.
	pointedX, pointedY := map[uint32]bool{}, map[uint32]bool{}
	for _, address := range scripted {
		pointedX[address] = true
	}

	// Every function with something to evaluate, summarised once.
	type function struct {
		bank   byte
		entry  uint32
		offset int
		h      *scriptHandler
		dirty  bool
		// Pointers already queued from each exit in this pass.
		sent map[uint32]bool
	}
	// Tracing a function needs nothing from the others, so it fans out; the
	// results are merged in graph order.
	type constant struct {
		offset int
		reg    string
		value  uint16
	}
	type traced struct {
		h         *scriptHandler
		constants []constant // what direct calls and jumps pass in X, Y and A
	}
	perGraph := make([]traced, len(graphs))
	eachIndex(len(graphs), jobs, func() func(int) {
		calls := w.calls.fork()
		return func(index int) {
			g := graphs[index]
			tracer := newIndexTracer(g, calls)
			result := traced{h: summariseDispatches(g, tracer, false)}
			for _, key := range g.Order {
				d := g.Instructions[key]
				if d == nil || d.Instruction == nil {
					continue
				}
				i := d.Instruction
				var bank byte
				var target uint16
				switch i.Opcode {
				case 0x22, 0x5c:
					bank, target = byte(i.Operand>>16), uint16(i.Operand)
				case 0x20, 0x4c:
					bank, target = byte(i.Address>>16), uint16(i.Operand)
				default:
					continue
				}
				offset, err := image.Offset(bank, target)
				if err != nil {
					continue
				}
				for _, reg := range []string{"X", "Y", "A"} {
					wide := key.X == 0
					if reg == "A" {
						wide = key.M == 0
					}
					if !wide {
						continue
					}
					if value := tracer.before(key, reg, indexTraceStepLimit); value.op == indexConst {
						result.constants = append(result.constants, constant{offset, reg, value.value})
					}
				}
			}
			perGraph[index] = result
		}
	})
	var functions []*function
	readers := map[uint64][]*function{}
	// 16-bit constants each caller has in X, Y and A at a direct call or jump.
	bindings := map[int]map[string][]uint16{}
	for index, g := range graphs {
		for _, c := range perGraph[index].constants {
			if bindings[c.offset] == nil {
				bindings[c.offset] = map[string][]uint16{}
			}
			bindings[c.offset][c.reg] = append(bindings[c.offset][c.reg], c.value)
		}
		bank := byte(g.Entry.PC >> 16)
		offset, err := image.Offset(bank, uint16(g.Entry.PC))
		h := perGraph[index].h
		if err != nil || len(h.exits)+len(h.stores)+len(h.jumps) == 0 {
			continue
		}
		f := &function{bank: bank, entry: g.Entry.PC, offset: offset, h: h}
		functions = append(functions, f)
		seen, keys := map[*indexNode]bool{}, map[uint64]bool{}
		for _, store := range h.stores {
			reads(store.value, bank, seen, keys)
		}
		for _, exit := range h.exits {
			reads(exit.pointer, bank, seen, keys)
		}
		for _, jump := range h.jumps {
			keys[variableKey(jump.slot)] = true
		}
		// Reader lists stay in graph order whatever order the keys come in.
		for key := range keys {
			readers[key] = append(readers[key], f)
		}
	}
	for _, registers := range bindings {
		for reg, values := range registers {
			registers[reg] = capValues(values)
		}
	}
	// entry returns what a function's registers hold on entry. A routine
	// entered through a ROM pointer has that register bound to nothing when no
	// caller says more: its reads through it are script operands, not fields.
	entry := func(f *function) map[string][]uint16 {
		bound := bindings[f.offset]
		_, hasX := bound["X"]
		_, hasY := bound["Y"]
		markX, markY := pointedX[f.entry] && !hasX, pointedY[f.entry] && !hasY
		if !markX && !markY {
			return bound
		}
		marked := map[string][]uint16{}
		for reg, values := range bound {
			marked[reg] = values
		}
		if markX {
			marked["X"] = nil
		}
		if markY {
			marked["Y"] = nil
		}
		return marked
	}
	// environment returns the variables as a function sees them: its own
	// stores, each holding everything the function ever puts there, over the
	// program's.
	environment := func(f *function, registers map[string][]uint16) *walkEnv {
		env := &walkEnv{vars: map[uint16][]uint16{}, shared: w.globals}
		for _, store := range f.h.stores {
			if store.address != nil {
				continue
			}
			if value := w.eval(store.value, f.bank, registers, env); value.known {
				env.vars[store.slot] = capValues(append(append([]uint16(nil), env.vars[store.slot]...), value.values...))
			}
		}
		return env
	}

	// A dispatch through mem16[pointer+offset], entered with X = pointer, and
	// with Y = pointer too when y is set.
	type position struct {
		bank    byte
		pointer uint16
		offset  uint16
		m, x    uint8
		y       bool
		env     *walkEnv
	}
	var queue []position
	// follow queues the positions a dispatch leads to.
	follow := func(bank byte, exit scriptExit, m, x uint8, registers map[string][]uint16, env *walkEnv, sent map[uint32]bool) {
		value := w.eval(exit.pointer, bank, registers, env)
		if !value.known {
			return
		}
		for _, run := range value.sequences() {
			for _, pointer := range run {
				if target, ok := w.word(bank, uint32(pointer)+uint32(exit.offset)); !ok || target < 0x8000 {
					break // the end of a list
				}
				if sent != nil {
					at := uint32(pointer)<<16 | uint32(exit.offset)
					if sent[at] {
						continue
					}
					sent[at] = true
				}
				queue = append(queue, position{bank, pointer, exit.offset, m, x, exit.y, env})
			}
		}
	}
	// jump roots the routines a JMP (variable) can reach.
	jump := func(bank byte, jumps []scriptJump, env *walkEnv) {
		for _, jump := range jumps {
			values, _ := env.lookup(jump.slot)
			for _, target := range values {
				if w.handler(bank, target, jump.m, jump.x) != nil {
					w.targets[Address24(bank, target)] = true
				}
			}
		}
	}

	settled := false
	for pass := 0; pass < scriptWalkPassLimit && !settled; pass++ {
		w.grown = false
		w.changed = w.changed[:0]
		queue = queue[:0]
		for _, s := range starts {
			queue = append(queue, position{bank: byte(s.pc >> 16), pointer: uint16(s.pc), m: s.m, x: s.x, env: &walkEnv{shared: w.globals}})
		}
		// The first pass walks the scripts alone, to learn which routines are
		// entered through a ROM pointer before any is read as taking an object.
		var dirty []*function
		if pass != 0 {
			dirty = append(dirty, functions...)
			for _, f := range functions {
				f.dirty, f.sent = true, map[uint32]bool{}
			}
		}
		visits := map[uint64]int{}
		steps, evaluations := 0, 0
		for len(queue) != 0 || len(dirty) != 0 {
			if steps >= scriptWalkStepLimit {
				stepped = true
				break
			}
			if evaluations >= scriptWalkEvalLimit {
				evaluated = true
				break
			}
			if len(queue) != 0 {
				// A walk step: land on the routine a pointer names.
				steps++
				p := queue[0]
				queue = queue[1:]
				// A position is a different question in other widths, or with
				// Y known: each gets its own visits.
				at := uint64(Address24(p.bank, p.pointer))<<16 | uint64(p.offset)
				at = at<<3 | uint64(p.m&1)<<2 | uint64(p.x&1)<<1
				if p.y {
					at |= 1
				}
				if visits[at] >= scriptWalkVisitLimit || inDataRegion(regions, p.bank, p.pointer) {
					continue
				}
				visits[at]++
				address, ok := w.word(p.bank, uint32(p.pointer)+uint32(p.offset))
				if !ok {
					continue
				}
				h := w.handler(p.bank, address, p.m, p.x)
				if h == nil {
					continue
				}
				routine := Address24(p.bank, address)
				w.targets[routine] = true
				registers := map[string][]uint16{"X": {p.pointer}}
				if !pointedX[routine] {
					pointedX[routine], w.grown = true, true
				}
				if p.y {
					registers["Y"] = []uint16{p.pointer}
					if !pointedY[routine] {
						pointedY[routine], w.grown = true, true
					}
				}
				env := p.env
				for _, store := range h.stores {
					value := w.eval(store.value, p.bank, registers, p.env)
					w.record(store, p.bank, value)
					if store.address == nil && value.known {
						env = env.with(store.slot, value.values)
					}
				}
				jump(p.bank, h.jumps, env)
				for _, exit := range h.exits {
					follow(p.bank, exit, p.m, p.x, registers, env, nil)
				}
			} else {
				// A function whose variables or fields gained a value.
				evaluations++
				f := dirty[0]
				dirty = dirty[1:]
				f.dirty = false
				registers := entry(f)
				env := environment(f, registers)
				for _, store := range f.h.stores {
					w.record(store, f.bank, w.eval(store.value, f.bank, registers, env))
				}
				jump(f.bank, f.h.jumps, env)
				for _, exit := range f.h.exits {
					follow(f.bank, exit, exit.m, exit.x, registers, env, f.sent)
				}
			}
			// Whoever reads what just changed looks again.
			if pass != 0 {
				for _, key := range w.changed {
					for _, f := range readers[key] {
						if !f.dirty {
							f.dirty = true
							dirty = append(dirty, f)
						}
					}
				}
			}
			w.changed = w.changed[:0]
		}
		nf, ng := 0, 0
		for _, v := range w.fields {
			nf += len(v)
		}
		for _, v := range w.globals {
			ng += len(v)
		}
		settled = pass != 0 && !w.grown
	}
	for _, limit := range []struct {
		met  bool
		name string
	}{
		{stepped, fmt.Sprintf("%d walk steps in a pass", scriptWalkStepLimit)},
		{evaluated, fmt.Sprintf("%d function evaluations in a pass", scriptWalkEvalLimit)},
		{w.capped, fmt.Sprintf("%d values in a variable or field", scriptWalkFieldLimit)},
		{w.wide, fmt.Sprintf("%d combinations in a sum", scriptWalkProductLimit)},
		{!settled, fmt.Sprintf("%d passes without settling", scriptWalkPassLimit)},
	} {
		if limit.met {
			limits = append(limits, limit.name)
		}
	}
	return sortedAddresses(w.targets), limits
}

// storeRegister names the register a 16-bit store to a RAM variable writes.
func storeRegister(d *DecodedInstruction) (string, bool) {
	i := d.Instruction
	if i == nil || i.Operand >= 0x2000 || (i.Mode != cpu65816.DP && i.Mode != cpu65816.ABS) {
		return "", false
	}
	switch i.Mnemonic {
	case "STA":
		return "A", d.Key.M == 0
	case "STX":
		return "X", d.Key.X == 0
	case "STY":
		return "Y", d.Key.X == 0
	}
	return "", false
}

// reads lists the variables and fields an expression depends on, as reader
// keys, for code in bank.
func reads(n *indexNode, bank byte, seen map[*indexNode]bool, keys map[uint64]bool) {
	if n == nil || seen[n] {
		return
	}
	seen[n] = true
	switch n.op {
	case indexRAM:
		keys[variableKey(n.value)] = true
	case indexMem:
		if offset, _, ok := fieldOffset(n.a); ok {
			keys[fieldKey(bank, offset)] = true
		}
	}
	reads(n.a, bank, seen, keys)
	reads(n.b, bank, seen, keys)
}

// sortedGraphs returns the graphs in a fixed order. Discovery hands them over
// in the order its workers finished, and the walk's limits make its result
// depend on the order it meets them in.
func sortedGraphs(graphs []*Graph) []*Graph {
	sorted := append([]*Graph(nil), graphs...)
	sort.SliceStable(sorted, func(a, b int) bool {
		x, y := sorted[a].Entry, sorted[b].Entry
		switch {
		case x.PC != y.PC:
			return x.PC < y.PC
		case x.M != y.M:
			return x.M < y.M
		case x.X != y.X:
			return x.X < y.X
		case x.PStack != y.PStack:
			return x.PStack < y.PStack
		case x.PDepth != y.PDepth:
			return x.PDepth < y.PDepth
		}
		return len(sorted[a].Order) < len(sorted[b].Order)
	})
	return sorted
}
