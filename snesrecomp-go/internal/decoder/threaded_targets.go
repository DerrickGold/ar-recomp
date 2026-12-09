package decoder

import (
	"sort"

	"github.com/DerrickGold/snesrecomp-go/internal/cpu65816"
	"github.com/DerrickGold/snesrecomp-go/internal/rom"
)

// Threaded-code targets.
//
// Some games keep code addresses where control-flow discovery cannot see them:
//
//   - A helper calls "the routine whose address is in X": it stores X in a RAM
//     slot, points X at the slot and executes JSR ($0000,X). Callers pass the
//     routine as a constant, LDX #routine / JSL helper.
//   - A direct-threaded interpreter runs scripts of 16-bit handler addresses.
//     Each handler ends by advancing the script pointer in X and executing
//     JMP ($0000,X). Scripts start where a caller passes their address in X to a
//     helper that executes JSR ($0000,X) on it directly.
//
// Both leave handler addresses in data or in immediates, so the bodies have no
// incoming edge. The functions here turn that evidence into cold AOT roots.
// They are open inventories, never bounds on the live pointer: runtime dispatch
// still selects by the actual target and reports a miss for anything unlisted.

// threadedPointerRead is JSR/JMP (abs,X) with a zero operand: the pointer is read
// at PB:X, so X alone names it.
func threadedPointerRead(i *cpu65816.Instruction) bool {
	return i != nil && (i.Opcode == 0xfc || i.Opcode == 0x7c) && i.Operand == 0
}

func writesIndexRegister(i *cpu65816.Instruction, reg string) bool {
	switch i.Mnemonic {
	case "MVN", "MVP":
		return true
	case "LDX", "TAX", "TYX", "TSX", "INX", "DEX", "PLX":
		return reg == "X"
	case "LDY", "TAY", "TXY", "INY", "DEY", "PLY":
		return reg == "Y"
	}
	return false
}

// A transfer the backward and forward walks do not look through.
func transfersControl(i *cpu65816.Instruction) bool {
	switch i.Mnemonic {
	case "JSR", "JSL", "JMP", "JML", "RTS", "RTL", "RTI", "BRK", "COP", "BRA", "BRL",
		"BCC", "BCS", "BEQ", "BNE", "BMI", "BPL", "BVC", "BVS", "STP", "WAI":
		return true
	}
	return false
}

type registerHelperKind uint8

const (
	// The register holds the routine to call.
	helperPassesTarget registerHelperKind = iota + 1
	// The register holds a script: a list of handler addresses.
	helperPassesScript
)

type registerHelper struct {
	kind registerHelperKind
	reg  string
	// The bank the pointer is read in and the target executes in.
	bank byte
	m, x uint8
}

// classifyRegisterHelper recognises a function whose entry value of X or Y
// reaches a threaded pointer read within a short straight-line prefix.
func classifyRegisterHelper(g *Graph) (registerHelper, bool) {
	live := map[string]bool{"X": true, "Y": true}
	slots := map[uint16]string{}
	var xConstant *uint16
	key := g.Entry
	for step := 0; step < 12; step++ {
		d := g.Instructions[key]
		if d == nil || d.Instruction == nil {
			break
		}
		i := d.Instruction
		if threadedPointerRead(i) {
			helper := registerHelper{bank: byte(i.Address >> 16), m: d.Key.M, x: d.Key.X}
			if xConstant != nil {
				if reg, stored := slots[*xConstant]; stored {
					helper.kind, helper.reg = helperPassesTarget, reg
					return helper, true
				}
				return registerHelper{}, false
			}
			if live["X"] {
				helper.kind, helper.reg = helperPassesScript, "X"
				return helper, true
			}
			return registerHelper{}, false
		}
		if transfersControl(i) || len(d.Successors) != 1 {
			break
		}
		switch {
		case (i.Mnemonic == "STX" || i.Mnemonic == "STY") && i.Mode == cpu65816.ABS && i.Operand < 0x2000:
			if reg := i.Mnemonic[2:]; live[reg] && d.Key.X == 0 {
				slots[uint16(i.Operand)] = reg
			}
		case i.Mnemonic == "LDX" && i.Mode == cpu65816.IMM && d.Key.X == 0:
			value := uint16(i.Operand)
			xConstant, live["X"] = &value, false
		default:
			for _, reg := range []string{"X", "Y"} {
				if writesIndexRegister(i, reg) {
					live[reg] = false
					if reg == "X" {
						xConstant = nil
					}
				}
			}
			if i.Mnemonic == "STA" || i.Mnemonic == "STZ" || i.Mnemonic == "STX" || i.Mnemonic == "STY" {
				if i.Mode == cpu65816.ABS {
					delete(slots, uint16(i.Operand))
				}
			}
		}
		key = d.Successors[0]
	}
	return registerHelper{}, false
}

// literalIndexBefore returns the 16-bit immediate loaded into reg on the unique
// straight-line path ending at key.
func literalIndexBefore(g *Graph, pred map[DecodeKey][]DecodeKey, key DecodeKey, reg string) (uint16, bool) {
	for step := 0; step < 10; step++ {
		if len(pred[key]) != 1 {
			return 0, false
		}
		key = pred[key][0]
		d := g.Instructions[key]
		if d == nil || d.Instruction == nil {
			return 0, false
		}
		i := d.Instruction
		if i.Mnemonic == "LD"+reg && i.Mode == cpu65816.IMM && d.Key.X == 0 {
			return uint16(i.Operand), true
		}
		if transfersControl(i) || writesIndexRegister(i, reg) {
			return 0, false
		}
	}
	return 0, false
}

type threadedEvidence struct {
	targets map[uint32]bool
	// Script start addresses, with the M/X the interpreter dispatches in.
	scripts map[uint32]map[[2]uint8]bool
	// M/X at every threaded pointer read, per bank.
	dispatchMX map[byte]map[[2]uint8]bool
}

func collectThreadedEvidence(image rom.Image, graphs []*Graph) threadedEvidence {
	evidence := threadedEvidence{
		targets:    map[uint32]bool{},
		scripts:    map[uint32]map[[2]uint8]bool{},
		dispatchMX: map[byte]map[[2]uint8]bool{},
	}
	// Helpers are matched by physical ROM offset so bank mirrors agree.
	helpers := map[int]registerHelper{}
	for _, g := range graphs {
		if helper, ok := classifyRegisterHelper(g); ok {
			if offset, err := image.Offset(byte(g.Entry.PC>>16), uint16(g.Entry.PC)); err == nil {
				helpers[offset] = helper
			}
		}
	}
	addScript := func(bank byte, address uint16, m, x uint8) {
		if address < 0x8000 || !image.IsROM(bank, address) {
			return
		}
		pc := Address24(bank, address)
		if evidence.scripts[pc] == nil {
			evidence.scripts[pc] = map[[2]uint8]bool{}
		}
		evidence.scripts[pc][[2]uint8{m, x}] = true
	}
	for _, g := range graphs {
		pred := map[DecodeKey][]DecodeKey{}
		for _, d := range g.Instructions {
			for _, s := range d.Successors {
				pred[s] = append(pred[s], d.Key)
			}
		}
		for _, d := range g.Instructions {
			i := d.Instruction
			if i == nil {
				continue
			}
			bank := byte(i.Address >> 16)
			if threadedPointerRead(i) {
				if evidence.dispatchMX[bank] == nil {
					evidence.dispatchMX[bank] = map[[2]uint8]bool{}
				}
				evidence.dispatchMX[bank][[2]uint8{d.Key.M, d.Key.X}] = true
				// A script named inline: LDX #script / JMP ($0000,X).
				if value, ok := literalIndexBefore(g, pred, d.Key, "X"); ok {
					addScript(bank, value, d.Key.M, d.Key.X)
				}
				continue
			}
			var targetBank byte
			var target uint16
			switch i.Opcode {
			case 0x22: // JSL
				targetBank, target = byte(i.Operand>>16), uint16(i.Operand)
			case 0x20: // JSR
				targetBank, target = bank, uint16(i.Operand)
			default:
				continue
			}
			offset, err := image.Offset(targetBank, target)
			if err != nil {
				continue
			}
			helper, ok := helpers[offset]
			if !ok {
				continue
			}
			value, ok := literalIndexBefore(g, pred, d.Key, helper.reg)
			if !ok {
				continue
			}
			switch helper.kind {
			case helperPassesTarget:
				if value >= 0x8000 && image.IsROM(helper.bank, value) {
					evidence.targets[Address24(helper.bank, value)] = true
				}
			case helperPassesScript:
				addScript(helper.bank, value, helper.m, helper.x)
			}
		}
	}
	return evidence
}

// RegisterPassedCallTargets returns routines passed as constants to a helper
// that calls through the register.
func RegisterPassedCallTargets(image rom.Image, graphs []*Graph) []uint32 {
	return sortedAddresses(collectThreadedEvidence(image, graphs).targets)
}

const (
	threadedScriptByteLimit = 1024
	// Operand bytes allowed between two handler words of one script.
	threadedScriptRunGap = 4
	// Handler words that make a region script-shaped.
	threadedScriptRunLength  = 3
	threadedHandlerInsnLimit = 256
)

// ThreadedScriptTargets returns the handler addresses stored in a threaded
// interpreter's scripts. A word counts as a handler when the address is ROM in
// the interpreter's bank and decodes, in the widths the interpreter dispatches
// in, to a body that reaches a threaded pointer read without BRK, COP, WDM or
// STP. Already-decoded bytes prove nothing either way: a wrong-width variant of
// an earlier root decodes through data.
//
// Scripts are found two ways: where a constant is passed to a helper that
// dispatches on it, and by shape, as a run of handler words a few operand
// bytes apart. Handlers that end a script with a plain return are not found.
func ThreadedScriptTargets(image rom.Image, graphs []*Graph, regions []DataRegion) []uint32 {
	return ScanThreadedScripts(image, graphs, regions, 1, nil).Targets
}

// threadedScriptStart is a script position with the widths its interpreter
// dispatches in.
type threadedScriptStart struct {
	pc   uint32
	m, x uint8
}

// ThreadedScripts is what the script scan found: the handler addresses, and
// for the dispatch walk where each accepted script starts.
type ThreadedScripts struct {
	Targets []uint32
	starts  []threadedScriptStart
}

type threadedProbe struct {
	pc   uint32
	m, x uint8
}

// DiscoveryCache keeps answers that depend only on the ROM and its data
// regions, so that discovery rounds after the first do not decode the same
// candidate addresses again. One cache serves one ROM with one set of regions,
// and one discovery pass at a time.
type DiscoveryCache struct {
	// Whether the bytes at an address are a threaded handler.
	probes map[threadedProbe]bool
	// Summaries of routines the dispatch walk landed on; nil is not a routine.
	handlers map[threadedProbe]*scriptHandler
	calls    *callEffectCache
}

func NewDiscoveryCache() *DiscoveryCache {
	return &DiscoveryCache{probes: map[threadedProbe]bool{}, handlers: map[threadedProbe]*scriptHandler{},
		calls: &callEffectCache{known: map[callEffectKey]bool{}}}
}

// threadedHandlerProbe decodes the bytes at an address and reports whether
// they are a threaded handler. Arbitrary data often decodes to something that
// returns, so a return is not evidence. Reaching the interpreter's own
// dispatch is: data rarely decodes its way to JMP/JSR ($0000,X).
func threadedHandlerProbe(image rom.Image, regions []DataRegion, probe threadedProbe) bool {
	g, err := DecodeFunction(image, byte(probe.pc>>16), uint16(probe.pc), probe.m, probe.x, Options{MaxInstructions: threadedHandlerInsnLimit, DataRegions: regions})
	if err != nil || len(g.Instructions) == 0 {
		return false
	}
	dispatches := false
	for _, d := range g.Instructions {
		switch d.Instruction.Mnemonic {
		case "BRK", "COP", "WDM", "STP":
			return false
		}
		if threadedPointerRead(d.Instruction) {
			dispatches = true
		}
	}
	return dispatches
}

// ScanThreadedScripts runs the script scan. Probing a candidate handler is
// independent of every other, so the probes a bank needs are made on jobs
// goroutines before the scan reads them; cache carries them to later calls
// and may be nil.
func ScanThreadedScripts(image rom.Image, graphs []*Graph, regions []DataRegion, jobs int, cache *DiscoveryCache) *ThreadedScripts {
	evidence := collectThreadedEvidence(image, graphs)
	if len(evidence.scripts) == 0 && len(evidence.dispatchMX) == 0 {
		return &ThreadedScripts{}
	}
	if cache == nil {
		cache = NewDiscoveryCache()
	}
	var starts []threadedScriptStart
	candidate := func(bank byte, address uint16) bool {
		return address >= 0x8000 && image.IsROM(bank, address) && !inDataRegion(regions, bank, address)
	}
	// Only this goroutine touches the cache outside the fan-out below.
	handler := func(bank byte, address uint16, m, x uint8) bool {
		if !candidate(bank, address) {
			return false
		}
		key := threadedProbe{Address24(bank, address), m, x}
		result, known := cache.probes[key]
		if !known {
			result = threadedHandlerProbe(image, regions, key)
			cache.probes[key] = result
		}
		return result
	}
	word := func(bank byte, address uint16) (uint16, bool) {
		if address == 0xffff {
			return 0, false
		}
		bytes, err := image.Slice(bank, address, 2)
		if err != nil || len(bytes) < 2 {
			return 0, false
		}
		return uint16(bytes[0]) | uint16(bytes[1])<<8, true
	}

	targets := map[uint32]bool{}
	type scriptKey struct {
		pc   uint32
		m, x uint8
	}
	visited := map[scriptKey]bool{}
	var queue []scriptKey
	for pc, widths := range evidence.scripts {
		for mx := range widths {
			queue = append(queue, scriptKey{pc, mx[0], mx[1]})
		}
	}

	// Scripts whose address never appears as a constant (it sits in an object
	// record) are found by shape: a run of handler words a few operand bytes
	// apart. One word that happens to name code is common in data; a run is not.
	banks := make([]int, 0, len(evidence.dispatchMX))
	for bank := range evidence.dispatchMX {
		banks = append(banks, int(bank))
	}
	sort.Ints(banks)
	for _, b := range banks {
		bank := byte(b)
		widths := make([][2]uint8, 0, 4)
		for mx := range evidence.dispatchMX[bank] {
			widths = append(widths, mx)
		}
		sort.Slice(widths, func(a, c int) bool { return widths[a][0]<<1|widths[a][1] < widths[c][0]<<1|widths[c][1] })
		for _, mx := range widths {
			// Every word of the bank that names code is a candidate handler:
			// probe the ones not yet known, all at once.
			var missing []threadedProbe
			queued := map[uint16]bool{}
			for position := uint32(0x8000); position < 0xffff; position++ {
				value, ok := word(bank, uint16(position))
				if !ok || queued[value] || !candidate(bank, value) {
					continue
				}
				queued[value] = true
				if key := (threadedProbe{Address24(bank, value), mx[0], mx[1]}); !knownProbe(cache, key) {
					missing = append(missing, key)
				}
			}
			results := make([]bool, len(missing))
			eachIndex(len(missing), jobs, func() func(int) {
				return func(index int) { results[index] = threadedHandlerProbe(image, regions, missing[index]) }
			})
			for index, key := range missing {
				cache.probes[key] = results[index]
			}
			for position := uint32(0x8000); position < 0xffff; position++ {
				if inDataRegion(regions, bank, uint16(position)) {
					continue
				}
				run, gap := 0, 0
				for p := position; p < 0xffff && gap <= threadedScriptRunGap; {
					value, ok := word(bank, uint16(p))
					if ok && handler(bank, value, mx[0], mx[1]) {
						run, gap, p = run+1, 0, p+2
						if run >= threadedScriptRunLength {
							break
						}
						continue
					}
					if run == 0 {
						break // a run starts on a handler word
					}
					gap, p = gap+1, p+1
				}
				if run >= threadedScriptRunLength {
					queue = append(queue, scriptKey{Address24(bank, uint16(position)), mx[0], mx[1]})
				}
			}
		}
	}

	sort.SliceStable(queue, func(a, b int) bool {
		if queue[a].pc != queue[b].pc {
			return queue[a].pc < queue[b].pc
		}
		return queue[a].m<<1|queue[a].x < queue[b].m<<1|queue[b].x
	})
	for len(queue) > 0 {
		script := queue[0]
		queue = queue[1:]
		if visited[script] {
			continue
		}
		visited[script] = true
		bank, start := byte(script.pc>>16), uint16(script.pc)
		first, ok := word(bank, start)
		if !ok || !handler(bank, first, script.m, script.x) {
			continue // not a list of handler addresses
		}
		starts = append(starts, threadedScriptStart{script.pc, script.m, script.x})
		misses := 0
		for position := uint32(start); position < uint32(start)+threadedScriptByteLimit && position < 0xffff && misses <= threadedScriptRunGap; {
			address := uint16(position)
			if !image.IsROM(bank, address) || inDataRegion(regions, bank, address) {
				break
			}
			value, ok := word(bank, address)
			if !ok {
				break
			}
			if handler(bank, value, script.m, script.x) {
				targets[Address24(bank, value)] = true
				position, misses = position+2, 0
				continue
			}
			position++
			misses++
		}
	}
	return &ThreadedScripts{Targets: sortedAddresses(targets), starts: starts}
}

func knownProbe(cache *DiscoveryCache, key threadedProbe) bool {
	_, known := cache.probes[key]
	return known
}

func sortedAddresses(set map[uint32]bool) []uint32 {
	result := make([]uint32, 0, len(set))
	for address := range set {
		result = append(result, address)
	}
	sort.Slice(result, func(a, b int) bool { return result[a] < result[b] })
	return result
}

const (
	anchoredStructureWordLimit  = 32
	anchoredStructureDepthLimit = 2
)

// AnchoredCodePointerTargets returns routines held in ROM tables, lists and
// records that decoded code names by a constant: an indexed load's table base
// (LDY $8A79,X) or a 16-bit immediate (LDX #$83A7, LDA #$89D1). Games with
// state records and routine lists dispatch through them with JSR (k,X), so the
// routines have no incoming code edge.
//
// From each such constant the words are read in order. A word is a routine
// when it decodes, in a width the bank's indirect calls run in, to a body with
// no BRK, COP, WDM or STP that ends, and whose direct calls all land on
// entries already known. A word that instead points at another structure
// beginning with a routine is walked the same way, two levels deep. The first
// word that is neither ends the structure. The call test is what keeps data
// out: bytes that merely decode almost always call somewhere unknown.
//
// Only banks containing an indexed indirect call or jump are considered, and
// the constant must not itself be a routine. This is an open inventory, and a
// deliberately narrow one: allowing operand words inside a structure, deeper
// chains, or words that qualify as both routine and structure each multiplied
// the result by five to twenty with mostly false roots.
func AnchoredCodePointerTargets(image rom.Image, graphs []*Graph, regions []DataRegion) []uint32 {
	entries := map[int]bool{}
	widths := map[byte]map[[2]uint8]bool{}
	for _, g := range graphs {
		if offset, err := image.Offset(byte(g.Entry.PC>>16), uint16(g.Entry.PC)); err == nil {
			entries[offset] = true
		}
		for _, d := range g.Instructions {
			if i := d.Instruction; i != nil && (i.Opcode == 0xfc || i.Opcode == 0x7c) {
				bank := byte(i.Address >> 16)
				if widths[bank] == nil {
					widths[bank] = map[[2]uint8]bool{}
				}
				widths[bank][[2]uint8{d.Key.M, d.Key.X}] = true
			}
		}
	}
	if len(widths) == 0 {
		return nil
	}

	word := func(bank byte, address uint32) (uint16, bool) {
		if address >= 0xffff {
			return 0, false
		}
		bytes, err := image.Slice(bank, uint16(address), 2)
		if err != nil || len(bytes) < 2 {
			return 0, false
		}
		return uint16(bytes[0]) | uint16(bytes[1])<<8, true
	}
	codeCache := map[uint32]bool{}
	code := func(bank byte, address uint16) bool {
		if address < 0x8000 || !image.IsROM(bank, address) || inDataRegion(regions, bank, address) {
			return false
		}
		pc := Address24(bank, address)
		if result, known := codeCache[pc]; known {
			return result
		}
		result := false
		for mx := range widths[bank] {
			g, err := DecodeFunction(image, bank, address, mx[0], mx[1], Options{MaxInstructions: threadedHandlerInsnLimit, DataRegions: regions})
			if err != nil || len(g.Instructions) == 0 {
				continue
			}
			ends, clean := false, true
			for _, d := range g.Instructions {
				i := d.Instruction
				switch i.Mnemonic {
				case "BRK", "COP", "WDM", "STP":
					clean = false
				case "RTS", "RTL", "RTI", "JMP", "JML":
					ends = true
				}
				var targetBank byte
				var target uint16
				switch i.Opcode {
				case 0x22:
					targetBank, target = byte(i.Operand>>16), uint16(i.Operand)
				case 0x20:
					targetBank, target = bank, uint16(i.Operand)
				default:
					continue
				}
				if offset, err := image.Offset(targetBank, target); err != nil || !entries[offset] {
					clean = false
				}
			}
			if ends && clean {
				result = true
				break
			}
		}
		codeCache[pc] = result
		return result
	}

	targets := map[uint32]bool{}
	visited := map[uint32]bool{}
	var walk func(bank byte, start uint16, depth int)
	walk = func(bank byte, start uint16, depth int) {
		pc := Address24(bank, start)
		if visited[pc] {
			return
		}
		visited[pc] = true
		for n := uint32(0); n < anchoredStructureWordLimit; n++ {
			position := uint32(start) + 2*n
			if position >= 0xffff || inDataRegion(regions, bank, uint16(position)) {
				return
			}
			value, ok := word(bank, position)
			if !ok {
				return
			}
			if code(bank, value) {
				targets[Address24(bank, value)] = true
				continue
			}
			if depth < anchoredStructureDepthLimit && value >= 0x8000 && image.IsROM(bank, value) {
				if head, ok := word(bank, uint32(value)); ok && code(bank, head) {
					walk(bank, value, depth+1)
					continue
				}
			}
			return
		}
	}

	type anchor struct {
		bank    byte
		address uint16
	}
	seen := map[anchor]bool{}
	var anchors []anchor
	for _, g := range graphs {
		for _, d := range g.Instructions {
			i := d.Instruction
			if i == nil || i.Operand < 0x8000 || i.Operand > 0xffff {
				continue
			}
			bank := byte(i.Address >> 16)
			if widths[bank] == nil {
				continue
			}
			named := false
			switch i.Mnemonic {
			case "LDA":
				named = i.Mode == cpu65816.ABSX || i.Mode == cpu65816.ABSY || (i.Mode == cpu65816.IMM && d.Key.M == 0)
			case "LDX", "LDY":
				named = i.Mode == cpu65816.ABSX || i.Mode == cpu65816.ABSY || (i.Mode == cpu65816.IMM && d.Key.X == 0)
			}
			if a := (anchor{bank, uint16(i.Operand)}); named && !seen[a] {
				seen[a] = true
				anchors = append(anchors, a)
			}
		}
	}
	sort.Slice(anchors, func(a, b int) bool {
		if anchors[a].bank != anchors[b].bank {
			return anchors[a].bank < anchors[b].bank
		}
		return anchors[a].address < anchors[b].address
	})
	for _, a := range anchors {
		if !image.IsROM(a.bank, a.address) || code(a.bank, a.address) {
			continue // the constant is a routine, not a structure
		}
		walk(a.bank, a.address, 0)
	}
	return sortedAddresses(targets)
}
