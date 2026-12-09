package decoder

import (
	"fmt"
	"sort"
	"strings"
	"sync"
	"sync/atomic"

	"github.com/DerrickGold/snesrecomp-go/internal/cpu65816"
	"github.com/DerrickGold/snesrecomp-go/internal/rom"
)

// Index provenance.
//
// JSR (k,X) and JMP (k,X) say that X points at memory holding a code address.
// Where X came from decides whether the target set can be known statically.
// The tracer walks a register backward from an instruction, through transfers,
// arithmetic, stack saves and memory reads, to an expression over constants,
// ROM reads, RAM variables and the function's entry registers.
//
// TraceIndexedIndirectSites reports that expression for every such site. The
// threaded script walk evaluates the same expressions against a concrete
// script position. Neither closes a dispatch.

// IndexSourceKind names what a pointer ultimately depends on. When an
// expression mixes several, the least knowable one wins.
type IndexSourceKind string

const (
	// The value could not be followed: a call, a merge of different sources,
	// or an instruction the trace does not model.
	IndexFromUnknown IndexSourceKind = "unknown"
	// A read through a function-entry register: an operand in a script or
	// record whose address the caller, or a dispatching interpreter, supplies.
	IndexFromEntryOperand IndexSourceKind = "entry_operand"
	// The entry value of a register itself.
	IndexFromEntryRegister IndexSourceKind = "entry_register"
	// A RAM variable (direct page or absolute below $2000).
	IndexFromRAMVariable IndexSourceKind = "ram_variable"
	// A ROM table named by a constant.
	IndexFromROMTable IndexSourceKind = "rom_table"
	IndexFromConstant IndexSourceKind = "constant"
)

var indexSourceRank = map[IndexSourceKind]int{
	IndexFromUnknown: 5, IndexFromEntryOperand: 4, IndexFromEntryRegister: 3,
	IndexFromRAMVariable: 2, IndexFromROMTable: 1, IndexFromConstant: 0,
}

type indexOp uint8

const (
	indexConst   indexOp = iota // value
	indexEntry                  // reg at function entry
	indexRAM                    // RAM variable at value
	indexMem                    // 16-bit read at a
	indexAdd                    // a + b
	indexAnd                    // a & b
	indexOther                  // a <op> b that the walker does not evaluate
	indexMerge                  // a or b, by path
	indexLoop                   // the value a loop re-enters with
	indexStride                 // a, then a plus value on each trip round a loop
	indexUnknown                // text says why
)

type indexNode struct {
	op    indexOp
	value uint16
	reg   string
	text  string
	a, b  *indexNode
	// For indexLoop: the merge point whose value the loop re-enters with.
	origin indexTraceKey
}

func indexConstant(value uint16) *indexNode { return &indexNode{op: indexConst, value: value} }
func indexUnknownNode(reason string) *indexNode {
	return &indexNode{op: indexUnknown, text: reason}
}
func indexSum(a *indexNode, delta int) *indexNode {
	return &indexNode{op: indexAdd, a: a, b: indexConstant(uint16(delta))}
}

func (n *indexNode) String() string {
	switch n.op {
	case indexConst:
		return fmt.Sprintf("$%04X", n.value)
	case indexEntry:
		return n.reg + "0"
	case indexRAM:
		return fmt.Sprintf("ram$%04X", n.value)
	case indexMem:
		return "mem16[" + n.a.String() + "]"
	case indexAdd:
		return "(" + n.a.String() + "+" + n.b.String() + ")"
	case indexAnd:
		return "(" + n.a.String() + "&" + n.b.String() + ")"
	case indexOther:
		return "(" + n.a.String() + n.text + n.b.String() + ")"
	case indexMerge:
		return "merge(" + n.a.String() + " | " + n.b.String() + ")"
	case indexLoop:
		return "@loop"
	case indexStride:
		return fmt.Sprintf("each(%s, %+d)", n.a.String(), int16(n.value))
	}
	return "?" + n.text
}

func (n *indexNode) hasLoop() bool {
	return n != nil && (n.op == indexLoop || n.a.hasLoop() || n.b.hasLoop())
}

// loopsTo reports whether the value re-enters the merge point at origin.
func (n *indexNode) loopsTo(origin indexTraceKey) bool {
	return n != nil && (n.op == indexLoop && n.origin == origin || n.a.loopsTo(origin) || n.b.loopsTo(origin))
}

// kind classifies an expression. A merge is as knowable as its best side when
// the other is unknown: one path through a call does not hide a constant on
// another.
func (n *indexNode) kind() IndexSourceKind {
	worse := func(a, b IndexSourceKind) IndexSourceKind {
		if indexSourceRank[b] > indexSourceRank[a] {
			return b
		}
		return a
	}
	switch n.op {
	case indexConst, indexLoop:
		return IndexFromConstant
	case indexEntry:
		return IndexFromEntryRegister
	case indexRAM:
		return IndexFromRAMVariable
	case indexUnknown:
		return IndexFromUnknown
	case indexMem:
		// A read at a ROM address plus an index is a table read, whatever the
		// index is: an entry register, a RAM variable or something unfollowed.
		if n.a.op == indexAdd && (n.a.a.op == indexConst && n.a.a.value >= 0x8000 || n.a.b.op == indexConst && n.a.b.value >= 0x8000) {
			return IndexFromROMTable
		}
		// An element of a RAM array is a RAM variable.
		if offset, _, ok := fieldOffset(n.a); ok && offset >= 0x100 {
			return IndexFromRAMVariable
		}
		inner := n.a.kind()
		switch inner {
		case IndexFromConstant:
			return IndexFromROMTable
		case IndexFromEntryRegister:
			return IndexFromEntryOperand
		}
		return inner
	case indexStride:
		return n.a.kind()
	case indexMerge:
		a, b := n.a.kind(), n.b.kind()
		if a == IndexFromUnknown {
			return b
		}
		if b == IndexFromUnknown {
			return a
		}
		return worse(a, b)
	}
	return worse(n.a.kind(), n.b.kind())
}

const indexTraceStepLimit = 64

type indexTraceKey struct {
	key DecodeKey
	reg string
}

type indexTracer struct {
	g    *Graph
	pred map[DecodeKey][]DecodeKey
	// Values already traced, and the ones being traced: a loop re-enters with
	// the value it started from plus its own steps.
	memo   map[indexTraceKey]*indexNode
	active map[indexTraceKey]bool
	// Answers whether a called routine returns X or Y unchanged; without it
	// every call loses them.
	calls *callEffects
}

func newIndexTracer(g *Graph, calls *callEffects) *indexTracer {
	t := &indexTracer{g: g, calls: calls, pred: map[DecodeKey][]DecodeKey{}, memo: map[indexTraceKey]*indexNode{}, active: map[indexTraceKey]bool{}}
	for _, d := range g.Instructions {
		for _, s := range d.Successors {
			t.pred[s] = append(t.pred[s], d.Key)
		}
	}
	return t
}

// predecessors returns the instructions that lead to key. After an indirect
// call the decoder continues in every M/X state, so one instruction can be
// reached from four decodings of the same call; only the one in key's own
// state is this path.
func (t *indexTracer) predecessors(key DecodeKey) []DecodeKey {
	preds := t.pred[key]
	if len(preds) < 2 {
		return preds
	}
	var same []DecodeKey
	for _, p := range preds {
		if p.PC != preds[0].PC {
			return preds
		}
		if p.M == key.M && p.X == key.X {
			same = append(same, p)
		}
	}
	if len(same) != 0 {
		return same
	}
	return preds
}

// before returns the value of reg ("A", "X" or "Y") on entry to the instruction
// at key. Loop back-edges are dropped: what a loop adds is read separately
// with stride.
func (t *indexTracer) before(key DecodeKey, reg string, budget int) *indexNode {
	preds := t.predecessors(key)
	if key == t.g.Entry || len(preds) == 0 {
		return &indexNode{op: indexEntry, reg: reg}
	}
	if budget <= 0 {
		return indexUnknownNode("depth")
	}
	memoKey := indexTraceKey{key, reg}
	if value, done := t.memo[memoKey]; done {
		return value
	}
	if t.active[memoKey] {
		return &indexNode{op: indexLoop, origin: memoKey}
	}
	t.active[memoKey] = true
	defer delete(t.active, memoKey)
	var result *indexNode
	// What a loop returning here adds to reg per trip; steady is false when two
	// loops disagree or one changes reg some other way.
	step, steady := 0, true
	for _, p := range preds {
		value := t.after(p, reg, budget-1)
		// Only the merge point a loop returns to replaces the loop's own value.
		// Instructions inside the loop pass it on with their steps added.
		if value.loopsTo(memoKey) {
			delta, ok := loopDelta(value)
			if !ok || (step != 0 && delta != step) {
				steady = false
			}
			step = delta
			continue
		}
		switch {
		case result == nil:
			result = value
		case result.String() != value.String():
			result = &indexNode{op: indexMerge, a: result, b: value}
		}
	}
	if result == nil {
		return indexUnknownNode("loop")
	}
	if step != 0 {
		if !steady {
			return indexUnknownNode("loop")
		}
		result = &indexNode{op: indexStride, a: result, value: uint16(int16(step))}
	}
	if !result.hasLoop() {
		t.memo[memoKey] = result // a value still inside an outer loop is partial
	}
	return result
}

func loopDelta(n *indexNode) (int, bool) {
	switch n.op {
	case indexLoop:
		return 0, true
	case indexAdd:
		if n.b.op == indexConst {
			if inner, ok := loopDelta(n.a); ok {
				return inner + int(int16(n.b.value)), true
			}
		}
	}
	return 0, false
}

// after returns the value of reg once the instruction at key has run.
func (t *indexTracer) after(key DecodeKey, reg string, budget int) *indexNode {
	d := t.g.Instructions[key]
	if d == nil || d.Instruction == nil {
		return indexUnknownNode("undecoded")
	}
	i := d.Instruction
	wide := d.Key.X == 0
	if reg == "A" {
		wide = d.Key.M == 0
	}
	same := func() *indexNode { return t.before(key, reg, budget) }
	other := func(r string) *indexNode { return t.before(key, r, budget) }

	switch i.Mnemonic {
	case "JSR", "JSL":
		if t.calls != nil && reg != "A" {
			var target uint32
			switch i.Opcode {
			case 0x20:
				target = Address24(byte(i.Address>>16), uint16(i.Operand))
			case 0x22:
				target = uint32(i.Operand) & 0xffffff
			default:
				return indexUnknownNode("call")
			}
			if t.calls.preserves(target, key.M, key.X, reg) {
				return same()
			}
		}
		return indexUnknownNode("call")
	case "TAX", "TAY":
		if reg == i.Mnemonic[2:] {
			return other("A")
		}
	case "TXA", "TYA":
		if reg == "A" {
			return other(i.Mnemonic[1:2])
		}
	case "TXY":
		if reg == "Y" {
			return other("X")
		}
	case "TYX":
		if reg == "X" {
			return other("Y")
		}
	case "INX", "DEX", "INY", "DEY":
		if reg == i.Mnemonic[2:] {
			if i.Mnemonic[0] == 'D' {
				return indexSum(same(), -1)
			}
			return indexSum(same(), 1)
		}
	case "INC", "DEC":
		if reg == "A" && i.Mode == cpu65816.ACC {
			if i.Mnemonic[0] == 'D' {
				return indexSum(same(), -1)
			}
			return indexSum(same(), 1)
		}
	case "ASL":
		if reg == "A" && i.Mode == cpu65816.ACC {
			value := same()
			return &indexNode{op: indexAdd, a: value, b: value}
		}
	case "LSR", "ROL", "ROR":
		if reg == "A" && i.Mode == cpu65816.ACC {
			return indexUnknownNode(i.Mnemonic)
		}
	case "ADC":
		// Carry is taken as clear: pointer arithmetic is written CLC / ADC.
		if reg == "A" {
			return &indexNode{op: indexAdd, a: same(), b: t.operand(d, key, budget, wide)}
		}
	case "AND":
		if reg == "A" {
			return &indexNode{op: indexAnd, a: same(), b: t.operand(d, key, budget, wide)}
		}
	case "ORA", "EOR", "SBC":
		if reg == "A" {
			symbol := map[string]string{"ORA": "|", "EOR": "^", "SBC": "-"}[i.Mnemonic]
			return &indexNode{op: indexOther, text: symbol, a: same(), b: t.operand(d, key, budget, wide)}
		}
	case "LDA", "LDX", "LDY":
		if reg == i.Mnemonic[2:] {
			return t.operand(d, key, budget, wide)
		}
	case "PLA", "PLX", "PLY":
		if reg == i.Mnemonic[2:] {
			return t.pushed(key, budget)
		}
	case "XBA", "TDC", "TSC":
		if reg == "A" {
			return indexUnknownNode(i.Mnemonic)
		}
	case "TSX":
		if reg == "X" {
			return indexUnknownNode("TSX")
		}
	case "MVN", "MVP":
		return indexUnknownNode(i.Mnemonic)
	}
	return same()
}

// operand is the value an instruction reads: an immediate or memory.
func (t *indexTracer) operand(d *DecodedInstruction, key DecodeKey, budget int, wide bool) *indexNode {
	i := d.Instruction
	if !wide {
		return indexUnknownNode("8bit")
	}
	address := uint16(i.Operand)
	read := func(at *indexNode) *indexNode { return &indexNode{op: indexMem, a: at} }
	indexed := func(reg string) *indexNode {
		// Below $2000 with an index this is a field of the object the register
		// points at, or an element of a RAM array; above, a ROM table.
		return read(&indexNode{op: indexAdd, a: t.before(key, reg, budget), b: indexConstant(address)})
	}
	switch i.Mode {
	case cpu65816.IMM:
		return indexConstant(address)
	case cpu65816.DP, cpu65816.ABS:
		if address < 0x2000 {
			return &indexNode{op: indexRAM, value: address}
		}
		if address >= 0x8000 {
			return read(indexConstant(address))
		}
		return indexUnknownNode(fmt.Sprintf("io$%04X", address))
	case cpu65816.ABSX, cpu65816.DPX:
		return indexed("X")
	case cpu65816.ABSY, cpu65816.DPY:
		return indexed("Y")
	case cpu65816.INDIRY:
		// (dp),Y: a pointer held in a RAM variable, indexed.
		return read(&indexNode{op: indexAdd, a: &indexNode{op: indexRAM, value: address}, b: t.before(key, "Y", budget)})
	case cpu65816.DPINDIR:
		return read(&indexNode{op: indexRAM, value: address})
	}
	return indexUnknownNode("mode:" + i.Mode.String())
}

// pushed finds the push matching the pull at key and returns what it saved.
func (t *indexTracer) pushed(key DecodeKey, budget int) *indexNode {
	depth := 0
	at := key
	for step := 0; step < indexTraceStepLimit; step++ {
		preds := t.predecessors(at)
		if len(preds) != 1 {
			return indexUnknownNode("stack")
		}
		at = preds[0]
		d := t.g.Instructions[at]
		if d == nil || d.Instruction == nil {
			return indexUnknownNode("stack")
		}
		switch d.Instruction.Mnemonic {
		case "PLA", "PLX", "PLY", "PLB", "PLD", "PLP":
			depth++
		case "PHA", "PHX", "PHY":
			if depth == 0 {
				return t.before(at, d.Instruction.Mnemonic[2:], budget-1)
			}
			depth--
		case "PHB", "PHK", "PHD", "PHP", "PEA", "PEI", "PER":
			if depth == 0 {
				return indexUnknownNode("stack")
			}
			depth--
		case "RTS", "RTL", "RTI", "TCS", "TXS":
			return indexUnknownNode("stack")
		}
		// A call in between returns with the stack as it found it.
	}
	return indexUnknownNode("stack")
}

// IndexedIndirectSite is one JSR/JMP (k,X) with the traced source of X.
type IndexedIndirectSite struct {
	SitePC        uint32
	FunctionEntry uint32
	M, X          uint8
	Call          bool   // JSR, else JMP
	Offset        uint16 // k
	Kind          IndexSourceKind
	// The pointer the site reads, for people: mem16[...] is a 16-bit read,
	// X0/Y0/A0 are entry registers, ram$xxxx a RAM variable.
	Expression string
}

func indexedIndirect(i *cpu65816.Instruction) bool {
	return i != nil && (i.Opcode == 0xfc || i.Opcode == 0x7c)
}

// TraceIndexedIndirectSites returns every JSR/JMP (k,X) in the graphs with the
// source of X. A site decoded in several functions is reported per function:
// the entry registers differ.
func TraceIndexedIndirectSites(image rom.Image, graphs []*Graph, regions []DataRegion, jobs int) []IndexedIndirectSite {
	calls := newCallEffects(image, regions)
	perGraph := make([][]IndexedIndirectSite, len(graphs))
	eachIndex(len(graphs), jobs, func() func(int) {
		calls := calls.fork()
		return func(index int) {
			g := graphs[index]
			var tracer *indexTracer
			for _, key := range g.Order {
				d := g.Instructions[key]
				if d == nil || !indexedIndirect(d.Instruction) {
					continue
				}
				if tracer == nil {
					tracer = newIndexTracer(g, calls)
				}
				site := IndexedIndirectSite{
					SitePC: key.PC, FunctionEntry: g.Entry.PC, M: key.M, X: key.X,
					Call: d.Instruction.Opcode == 0xfc, Offset: uint16(d.Instruction.Operand),
				}
				if key.X != 0 {
					site.Kind, site.Expression = IndexFromUnknown, "?8bit"
				} else {
					pointer := &indexNode{op: indexMem, a: indexSum(tracer.before(key, "X", indexTraceStepLimit), int(site.Offset))}
					site.Kind, site.Expression = pointer.kind(), pointer.String()
				}
				perGraph[index] = append(perGraph[index], site)
			}
		}
	})
	var sites []IndexedIndirectSite
	for _, found := range perGraph {
		sites = append(sites, found...)
	}
	sort.Slice(sites, func(a, b int) bool {
		if sites[a].SitePC != sites[b].SitePC {
			return sites[a].SitePC < sites[b].SitePC
		}
		if sites[a].FunctionEntry != sites[b].FunctionEntry {
			return sites[a].FunctionEntry < sites[b].FunctionEntry
		}
		if sites[a].M<<1|sites[a].X != sites[b].M<<1|sites[b].X {
			return sites[a].M<<1|sites[a].X < sites[b].M<<1|sites[b].X
		}
		return sites[a].Expression < sites[b].Expression
	})
	return sites
}

// IndexProvenanceSummary counts distinct sites by the most knowable source any
// of their decodings has. A wrong-width variant of a function decodes the same
// site with an 8-bit index and says nothing about the real one.
func IndexProvenanceSummary(sites []IndexedIndirectSite) string {
	best := map[uint32]IndexSourceKind{}
	for _, s := range sites {
		if kind, seen := best[s.SitePC]; !seen || indexSourceRank[s.Kind] < indexSourceRank[kind] {
			best[s.SitePC] = s.Kind
		}
	}
	counts := map[IndexSourceKind]int{}
	for _, kind := range best {
		counts[kind]++
	}
	var parts []string
	for _, kind := range []IndexSourceKind{IndexFromConstant, IndexFromROMTable, IndexFromRAMVariable, IndexFromEntryRegister, IndexFromEntryOperand, IndexFromUnknown} {
		parts = append(parts, fmt.Sprintf("%d %s", counts[kind], kind))
	}
	return fmt.Sprintf("%d indexed indirect sites: %s", len(best), strings.Join(parts, ", "))
}

// callEffects answers, for a routine called directly, whether it returns with
// an index register as it received it: untouched, or saved and restored.
//
// The answer depends only on the ROM, so every goroutine shares one cache of
// finished answers; each keeps its own record of the questions it is in the
// middle of. A routine whose answer depends on itself loses the register, in
// whatever order the questions arrive.
type callEffects struct {
	image   rom.Image
	regions []DataRegion
	cache   *callEffectCache
	asking  map[callEffectKey]bool
}

type callEffectCache struct {
	lock  sync.Mutex
	known map[callEffectKey]bool
}

type callEffectKey struct {
	pc   uint32
	m, x uint8
	reg  string
}

func newCallEffects(image rom.Image, regions []DataRegion) *callEffects {
	return &callEffects{image: image, regions: regions, cache: &callEffectCache{known: map[callEffectKey]bool{}}, asking: map[callEffectKey]bool{}}
}

// fork returns a handle for another goroutine: the same answers, its own
// questions in progress.
func (c *callEffects) fork() *callEffects {
	return &callEffects{image: c.image, regions: c.regions, cache: c.cache, asking: map[callEffectKey]bool{}}
}

func (c *callEffects) preserves(pc uint32, m, x uint8, reg string) bool {
	key := callEffectKey{pc, m, x, reg}
	c.cache.lock.Lock()
	result, done := c.cache.known[key]
	c.cache.lock.Unlock()
	if done {
		return result
	}
	if c.asking[key] {
		return false
	}
	c.asking[key] = true
	result = c.returnsUnchanged(key)
	delete(c.asking, key)
	c.cache.lock.Lock()
	c.cache.known[key] = result
	c.cache.lock.Unlock()
	return result
}

func (c *callEffects) returnsUnchanged(key callEffectKey) bool {
	g, err := DecodeFunction(c.image, byte(key.pc>>16), uint16(key.pc), key.m, key.x, Options{MaxInstructions: 512, DataRegions: c.regions})
	if err != nil || len(g.Instructions) == 0 {
		return false
	}
	var returns []DecodeKey
	for _, k := range g.Order {
		d := g.Instructions[k]
		if d == nil || d.Instruction == nil || k.X != 0 {
			return false // undecoded, or 8-bit index registers lose the high byte
		}
		switch d.Instruction.Opcode {
		case 0x6c, 0x7c, 0xdc, 0x40:
			return false // leaves through a pointer or an interrupt return
		case 0x60, 0x6b:
			returns = append(returns, k)
		}
	}
	if len(returns) == 0 {
		return false
	}
	tracer := newIndexTracer(g, c)
	for _, k := range returns {
		if !entryOnly(tracer.before(k, key.reg, indexTraceStepLimit), key.reg) {
			return false
		}
	}
	return true
}

// eachIndex calls work for every index below count, on up to jobs goroutines.
// prepare runs once in each goroutine and returns its work function, so a
// goroutine can keep state of its own. Work must store results by index.
func eachIndex(count, jobs int, prepare func() func(index int)) {
	if jobs > count {
		jobs = count
	}
	if jobs < 1 {
		jobs = 1
	}
	var next atomic.Int64
	var wait sync.WaitGroup
	for worker := 0; worker < jobs; worker++ {
		wait.Add(1)
		go func() {
			defer wait.Done()
			work := prepare()
			for {
				index := int(next.Add(1)) - 1
				if index >= count {
					return
				}
				work(index)
			}
		}()
	}
	wait.Wait()
}

// entryOnly reports whether a value is the register's own value on entry on
// every path.
func entryOnly(n *indexNode, reg string) bool {
	switch n.op {
	case indexEntry:
		return n.reg == reg
	case indexMerge:
		return entryOnly(n.a, reg) && entryOnly(n.b, reg)
	}
	return false
}
