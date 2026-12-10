// Package emitter connects decoding, CFG construction, IR lowering, and C
// code generation for complete recomp functions.
package emitter

import (
	"fmt"
	"strings"

	"github.com/DerrickGold/snesrecomp-go/internal/cfg"
	"github.com/DerrickGold/snesrecomp-go/internal/codegen"
	"github.com/DerrickGold/snesrecomp-go/internal/config"
	"github.com/DerrickGold/snesrecomp-go/internal/cpu65816"
	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
	"github.com/DerrickGold/snesrecomp-go/internal/ir"
	"github.com/DerrickGold/snesrecomp-go/internal/lowering"
	"github.com/DerrickGold/snesrecomp-go/internal/rom"
)

type FunctionOptions struct {
	Name                 string
	End                  *uint16
	EntrySOffset         int
	Decode               decoder.Options
	Codegen              *codegen.Context
	ExcludeRanges        [][2]uint16
	TailCallPC           *uint16
	TailCallTarget       string
	SPCUploadReturn      config.SPCUploadReturn
	HLESPCUpload         bool
	HLEFunction          string
	HLEFunctionIf        config.HLEFunctionIf
	HLEDispatch          map[uint16]string
	ExitMX               *decoder.MX
	UnresolvedAllowed    bool
	PruneProvenCallMX    bool
	StripEntryNames      bool
	DirectWRAM           bool
	RdnmiReadSites       bool
	ShipHooks            bool
	ShareReturnBlocks    bool
	OutlineFunctionEntry bool
	InventoryRegions     bool
	ShareIRRoutines      bool
	// ParkClosedWaits opts into the runner's non-returning WAI contract.
	ParkClosedWaits   bool
	RegionBody        *RegionBodyOptions
	RegionWrapper     *RegionWrapperOptions
	RegionCalls       map[decoder.ResumeEdge]RegionCall
	regionCallCounter *int
}

// RegionEntry identifies one exact internal label that a shared generated
// region may accept from an external public entry wrapper. Selector zero is
// reserved for the owning routine's ordinary entry.
type RegionEntry struct {
	PC       uint16
	M, X     uint8
	Selector uint16
}

// RegionBodyOptions asks EmitFunction to keep the decoded body in one private
// helper. The ordinary public routine wrapper enters with selector zero, while
// the listed continuation wrappers enter exact internal labels. The helper
// owns no recompiler activation: whichever public wrapper called it has
// already pushed exactly one activation, and the helper's existing return
// paths pop that activation.
type RegionBodyOptions struct {
	HelperName      string
	OwnerPC         uint16
	Entries         []RegionEntry
	ExternalLinkage bool
}

// RegionWrapperOptions replaces a standalone continuation body with a public
// entry wrapper into its proven owner's shared region.
type RegionWrapperOptions struct {
	HelperName string
	OwnerPC    uint16
	Selector   uint16
}

// RegionCall routes one exact non-local continuation edge into a shared body.
// Selector zero names that body's ordinary root; component bodies use nonzero
// selectors for additional public continuation entries.
type RegionCall struct {
	HelperName string
	Selector   uint16
}

type FunctionResult struct {
	Source                    string
	DecodeBudgetStub          bool
	Graph                     *decoder.Graph
	CFG                       *cfg.Graph
	GarbageBRK                *uint16
	GarbageEvidence           []GarbageEvidence
	Equivalences              []VariantEquivalence
	SuppressedIndirectCalls   []decoder.SuppressedIndirectCall
	ConstantZFolds            []decoder.ConstantZFold
	DispatchTargetsSuppressed []decoder.DispatchTargetSuppressed
	UnresolvedIndirects       []decoder.UnresolvedIndirect
	RegionCallsEmitted        int
	RegionInventory           *RegionInventory
	ClosedRoutineShape        compactRoutineShape
	compactFlowRegions        []compactIRRegion
	returnBlockFunction       string
	returnBlocks              []returnBlock
}

// VariantEquivalence records that every instruction shape reached by From is
// also present at the same PC in To. The regen driver accumulates these facts
// across emit passes and uses them to route pruned runtime M/X cases.
type VariantEquivalence struct {
	Address  uint32
	From, To [2]uint8
}

// GarbageEvidence says a BRK in the current variant lands strictly inside an
// instruction decoded by Sibling. Regen keeps all such evidence so it can
// solve the survivor/prune decision without using a sibling that is itself
// being discarded as speculative garbage.
type GarbageEvidence struct {
	Sibling [2]uint8
	BRKPC   uint16
}

type instructionShape struct {
	Mnemonic string
	Length   uint8
}

var allMXVariants = [][2]uint8{{0, 0}, {0, 1}, {1, 0}, {1, 1}}

func validVariantsAt(valid map[uint32]map[[2]uint8]struct{}, address uint32) map[[2]uint8]struct{} {
	address &= 0xffffff
	result := valid[address]
	if len(result) == 0 {
		bank := byte(address >> 16)
		if bank < 0x40 || (bank >= 0x80 && bank < 0xc0) {
			result = valid[address^0x800000]
		}
	}
	if len(result) != 0 {
		return result
	}
	result = make(map[[2]uint8]struct{}, len(allMXVariants))
	for _, pair := range allMXVariants {
		result[pair] = struct{}{}
	}
	return result
}

// findGarbageEvidence collects the raw sibling relationships used by the
// split-immediate check. The regen solver decides which siblings survive;
// detectGarbageVariant emits the diagnostic only after that map exists.
func findGarbageEvidence(image rom.Image, bank byte, start uint16, entryM, entryX uint8, graph *decoder.Graph, end *uint16) []GarbageEvidence {
	if graph == nil {
		return nil
	}
	var brks []uint16
	// Only a straight-line entry prefix can supply this evidence. A BRK
	// reached through a conditional/computed edge or after an unknown call
	// says nothing about the entry width of the other paths in the routine.
	seen := map[decoder.DecodeKey]bool{}
	for key := graph.Entry; !seen[key]; {
		seen[key] = true
		decoded := graph.Instructions[key]
		if decoded == nil {
			break
		}
		if decoded.Instruction.Mnemonic == "BRK" {
			brks = append(brks, uint16(decoded.Key.PC))
		}
		if len(decoded.Successors) != 1 || decoded.Instruction.Mnemonic == "JSR" || decoded.Instruction.Mnemonic == "JSL" || len(decoded.Instruction.DispatchEntries) != 0 {
			break
		}
		key = decoded.Successors[0]
	}
	if len(brks) == 0 {
		return nil
	}
	var result []GarbageEvidence
	for _, pair := range [][2]uint8{{entryM ^ 1, entryX}, {entryM, entryX ^ 1}} {
		pair[0], pair[1] = pair[0]&1, pair[1]&1
		sibling, err := decoder.DecodeFunction(image, bank, start, pair[0], pair[1], decoder.Options{End: end})
		if err != nil {
			continue
		}
		for _, key := range sibling.Order {
			other := sibling.Instructions[key]
			q := uint16(other.Key.PC)
			length := uint16(other.Instruction.Length)
			for _, pc := range brks {
				if q < pc && pc < q+length {
					result = append(result, GarbageEvidence{Sibling: pair, BRKPC: pc})
					break
				}
			}
		}
	}
	return result
}

func detectGarbageVariant(address uint32, evidence []GarbageEvidence, valid map[uint32]map[[2]uint8]struct{}) *uint16 {
	if len(valid) == 0 {
		return nil
	}
	survivors := validVariantsAt(valid, address)
	for _, item := range evidence {
		if _, found := survivors[item.Sibling]; found {
			pc := item.BRKPC
			return &pc
		}
	}
	return nil
}

// findEquivalentVariants implements the legacy emitter's one-way coverage
// proof: every (PC, mnemonic, length) in this decode must appear identically
// in the sibling. It deliberately compares all raw siblings before pruning.
func findEquivalentVariants(image rom.Image, bank byte, start uint16, entryM, entryX uint8, graph *decoder.Graph, end *uint16) []VariantEquivalence {
	if graph == nil {
		return nil
	}
	shape := make(map[uint16]instructionShape)
	for _, key := range graph.Order {
		decoded := graph.Instructions[key]
		shape[uint16(decoded.Key.PC)] = instructionShape{decoded.Instruction.Mnemonic, decoded.Instruction.Length}
	}
	if len(shape) < 2 {
		return nil
	}
	from := [2]uint8{entryM & 1, entryX & 1}
	address := decoder.Address24(bank, start)
	var result []VariantEquivalence
	for _, pair := range allMXVariants {
		if pair == from {
			continue
		}
		sibling, err := decoder.DecodeFunction(image, bank, start, pair[0], pair[1], decoder.Options{End: end})
		if err != nil {
			continue
		}
		siblingShape := make(map[uint16]instructionShape)
		for _, key := range sibling.Order {
			decoded := sibling.Instructions[key]
			siblingShape[uint16(decoded.Key.PC)] = instructionShape{decoded.Instruction.Mnemonic, decoded.Instruction.Length}
		}
		covered := true
		for pc, current := range shape {
			if siblingShape[pc] != current {
				covered = false
				break
			}
		}
		if covered {
			result = append(result, VariantEquivalence{Address: address, From: from, To: pair})
		}
	}
	return result
}

type instructionIR struct {
	decoded *decoder.DecodedInstruction
	ops     []ir.Op
}

func EmitFunction(image rom.Image, bank byte, start uint16, entryM, entryX uint8, options FunctionOptions) (*FunctionResult, error) {
	regionCallsEmitted := 0
	options.regionCallCounter = &regionCallsEmitted
	baseName := options.Name
	if baseName == "" {
		baseName = fmt.Sprintf("bank_%02X_%04X", bank, start)
	}
	name := fmt.Sprintf("%s_M%dX%d", baseName, entryM&1, entryX&1)
	entryPC := decoder.Address24(bank, start)
	if options.HLEFunctionIf.StandaloneEntry {
		hook := options.HLEFunctionIf
		if hook.Function == "" || hook.Predicate == "" || !hook.SourceAware {
			return nil, fmt.Errorf("%s standalone entry requires Function, Predicate and SourceAware", name)
		}
		if hook.Family != "" {
			return nil, fmt.Errorf("%s standalone entry cannot have a native family", name)
		}
		_, dispatch := options.HLEDispatch[start]
		_, decodeDispatch := options.Decode.HLEDispatch[start]
		if options.HLEFunction != "" || options.HLESPCUpload || dispatch || decodeDispatch {
			return nil, fmt.Errorf("%s standalone entry conflicts with an unconditional, SPC or instruction-site HLE replacement", name)
		}
		if _, intercepted := options.Decode.HLEEntryPCs[start]; intercepted {
			return nil, fmt.Errorf("%s standalone entry conflicts with Decode.HLEEntryPCs", name)
		}
	}
	if options.RegionBody != nil && options.RegionWrapper != nil {
		return nil, fmt.Errorf("%s cannot be both a resumable-region body and wrapper", name)
	}
	if (options.RegionBody != nil || options.RegionWrapper != nil) &&
		(options.HLESPCUpload || options.HLEFunction != "") {
		return nil, fmt.Errorf("%s cannot share a resumable region with an unconditional HLE entry", name)
	}
	if err := checkNativeFamilyWrapper(name, entryPC, options); err != nil {
		return nil, err
	}
	if options.HLESPCUpload {
		if options.SPCUploadReturn != "" && options.SPCUploadReturn != config.SPCUploadReturnShort && options.SPCUploadReturn != config.SPCUploadReturnLong {
			return nil, fmt.Errorf("invalid SPC upload return convention %q", options.SPCUploadReturn)
		}
		return &FunctionResult{Source: emitSPCStub(name, baseName, entryPC, entryM, entryX, options.SPCUploadReturn)}, nil
	}
	decodeOptions := options.Decode
	decodeOptions.End = options.End
	graph, err := decoder.DecodeFunction(image, bank, start, entryM, entryX, decodeOptions)
	if err != nil {
		if options.HLEFunction != "" {
			return &FunctionResult{Source: emitHLEStub(name, options.HLEFunction, entryPC)}, nil
		}
		return nil, err
	}
	controlFlow := cfg.Build(graph)
	garbageEvidence := findGarbageEvidence(image, bank, start, entryM, entryX, graph, options.End)
	result := &FunctionResult{
		Graph: graph, CFG: controlFlow,
		GarbageEvidence:           garbageEvidence,
		Equivalences:              findEquivalentVariants(image, bank, start, entryM, entryX, graph, options.End),
		SuppressedIndirectCalls:   append([]decoder.SuppressedIndirectCall(nil), graph.SuppressedIndirectCalls...),
		ConstantZFolds:            append([]decoder.ConstantZFold(nil), graph.ConstantZFolds...),
		DispatchTargetsSuppressed: append([]decoder.DispatchTargetSuppressed(nil), graph.DispatchTargetsSuppressed...),
		UnresolvedIndirects:       append([]decoder.UnresolvedIndirect(nil), graph.UnresolvedIndirects...),
	}
	if options.Codegen != nil {
		result.GarbageBRK = detectGarbageVariant(entryPC, garbageEvidence, options.Codegen.ValidVariants)
	}
	if len(result.UnresolvedIndirects) > 0 && !options.UnresolvedAllowed {
		return result, fmt.Errorf("%s has %d unresolved indirect control-flow sites", name, len(result.UnresolvedIndirects))
	}

	order := depthFirstOrder(controlFlow)
	local := make(map[decoder.DecodeKey]struct{}, len(order))
	for _, key := range order {
		local[key] = struct{}{}
	}
	nextValue := 0
	valueFactory := func() ir.Value {
		nextValue++
		return ir.Value{ID: nextValue}
	}
	lowered := make(map[decoder.DecodeKey][]instructionIR, len(order))
	shuttles := make(map[decoder.DecodeKey]*returnWordShuttle)
	compact := options.Codegen != nil && options.Codegen.Compact != nil
	for _, key := range order {
		if shuttle := findReturnWordShuttle(controlFlow.Blocks[key], options); shuttle != nil {
			shuttles[key] = shuttle
		}
		compactBlock := compact && shuttles[key] == nil
		// Packed records have their own shared dispatch cost and cache profile.
		// Keep their operation streams stable when optimizing native blocks.
		specialize := compactBlock && options.Codegen.NativeHotPaths && !options.Codegen.Compact.PackBlock(key.PC)
		var widths blockCallWidths
		var compactState ir.CompactState
		for _, instruction := range controlFlow.Blocks[key].Instructions {
			ops := lowering.Lower(instruction.Instruction, valueFactory)
			if options.DirectWRAM {
				ir.ResolveLongWRAM(ops)
			}
			if options.RdnmiReadSites {
				ir.AnnotateRdnmiReads(ops, instruction.Instruction.Address)
			}
			if specialize {
				compactState.Specialize(ops)
			}
			if options.PruneProvenCallMX {
				widths.markCalls(ops)
				widths.step(ops)
			}
			lowered[key] = append(lowered[key], instructionIR{instruction, ops})
		}
		if compactBlock {
			ops := make([][]ir.Op, 0, len(lowered[key]))
			for _, instruction := range lowered[key] {
				ops = append(ops, instruction.ops)
			}
			ir.RemoveOverwrittenNZ(ops)
			for i, operations := range ops {
				lowered[key][i].ops = operations
			}
		}
	}

	context := options.Codegen
	if context == nil {
		context = codegen.NewContext()
	}

	context.ROMMapper = image.Mapper()
	context.CurrentName = name
	context.StripEntryNames = options.StripEntryNames
	if options.ExitMX != nil && options.ExitMX.M >= 0 && options.ExitMX.X >= 0 {
		m, x := uint8(options.ExitMX.M)&1, uint8(options.ExitMX.X)&1
		context.CurrentExitM, context.CurrentExitX = &m, &x
	} else {
		context.CurrentExitM, context.CurrentExitX = nil, nil
	}
	planSharing := context.Compact != nil && options.OutlineFunctionEntry && result.GarbageBRK == nil &&
		options.RegionBody == nil && options.RegionWrapper == nil &&
		options.HLEFunction == "" && options.HLEFunctionIf.Function == ""
	inventory := options.InventoryRegions && options.HLEFunction == "" && options.RegionWrapper == nil
	var flow ir.RoutineFlow
	var flowRegions []compactIRPlan
	shareRoutine := options.ShareIRRoutines && result.GarbageBRK == nil &&
		options.RegionBody == nil && options.RegionWrapper == nil &&
		options.HLEFunction == "" && options.HLEFunctionIf.Function == "" && options.TailCallPC == nil
	if planSharing || inventory || shareRoutine {
		flow = lowerFlow(order, controlFlow, lowered, shuttles)
	}
	if inventory {
		result.RegionInventory = inventoryRegions(flow, order, controlFlow, options.HLEFunctionIf.Function != "" || options.TailCallPC != nil)
	}
	if shareRoutine {
		result.ClosedRoutineShape.exact = ir.ClosedRoutineFingerprint(flow)
		if result.ClosedRoutineShape.exact != "" {
			result.ClosedRoutineShape.template = ir.ClosedRoutineTemplateFingerprint(flow)
		}
	}
	if planSharing {
		flowRegions = planCompactIRRegions(flow, order)
	}
	blockLines := make(map[decoder.DecodeKey][]string, len(order))
	for _, key := range order {
		block := controlFlow.Blocks[key]
		wordShuttle := shuttles[key]
		var lines []string
		terminated := false
		instructions := lowered[key]
		pack := context.Compact != nil && wordShuttle == nil && context.Compact.PackBlock(key.PC)
		for instructionIndex := 0; instructionIndex < len(instructions); instructionIndex++ {
			pair := instructions[instructionIndex]
			if pack {
				var blockPC *uint32
				if instructionIndex == 0 {
					pc := key.PC & 0xffffff
					blockPC = &pc
				}
				if call, count := compactRun(context.Compact, instructions[instructionIndex:], blockPC); count > 0 {
					lines = append(lines, call)
					instructionIndex += count - 1
					continue
				}
			}
			instruction := pair.decoded.Instruction
			context.CurrentSite = instruction.Address & 0xffffff
			if context.Compact != nil && wordShuttle == nil {
				if !pack && context.NativeHotPaths {
					if call, count := compactRegisterRun(context, instructions[instructionIndex:]); count > 0 {
						lines = append(lines, call)
						instructionIndex += count - 1
						continue
					}
				}
				if macro, count := compactMacro(context, instructions[instructionIndex:]); count > 0 {
					lines = append(lines, macro)
					instructionIndex += count - 1
					continue
				}
			}
			if wordShuttle != nil {
				if instructionIndex == wordShuttle.pull {
					lines = append(lines, "{ /* witnessed native return-word shuttle */", "uint16 _return_word_s = cpu->S;")
				}
				if instructionIndex > wordShuttle.push && returnWordGuardedStore(instruction) {
					lines = append(lines, returnWordStoreGuard(instruction, pair.decoded.Key.M))
				}
			}
			if wordShuttle == nil && len(instruction.DispatchEntries) == 0 {
				if call, shared := context.CompactInstruction(pair.ops); shared {
					lines = append(lines, call)
					continue
				}
			}
			for _, operation := range pair.ops {
				switch op := operation.(type) {
				case ir.CondBranch:
					fall, taken := successor(block.Successors, 0), successor(block.Successors, 1)
					if taken != nil {
						poll := memoryPollWait(block, *taken)
						apuPoll := apuPortZeroPoll(block, *taken) + apuPortComparePoll(block, *taken)
						lines = append(lines, fmt.Sprintf("if (%s == %d%s) { %s%s }", flagExpression(op.Flag), op.TakeIf, apuPoll, poll, gotoOrTail(context, name, bank, key, *taken, local, options)))
					}
					if fall != nil {
						lines = append(lines, gotoOrTail(context, name, bank, key, *fall, local, options)+" /* fall-through */")
					}
					terminated = true
				case ir.Goto:
					if len(instruction.DispatchEntries) > 0 {
						lines = append(lines, emitJSLDispatch(context, instruction)...)
					} else if target := successor(block.Successors, 0); target != nil {
						lines = append(lines, gotoOrTail(context, name, bank, key, *target, local, options))
					} else if instruction.Mnemonic == "JMP" && instruction.Mode == cpu65816.LONG {
						targetAddress := instruction.Operand & 0xffffff
						targetName := context.Names[targetAddress]
						if targetName == "" && !validROMCodeAddress(image, targetAddress) {
							lines = append(lines, fmt.Sprintf(
								"return cpu_trace_unresolved_stub_trap(cpu, 0x%06x, \"bank_%02X_%04X\"); /* cross-bank JML target is outside the mapper's ROM domain */",
								targetAddress, byte(targetAddress>>16),
								uint16(targetAddress)))
							terminated = true
							break
						}
						if targetName == "" {
							targetName = fmt.Sprintf("bank_%02X_%04X", byte(targetAddress>>16), uint16(targetAddress))
						}
						// The JML can follow a width-restoring instruction such as PLP
						// inside this CFG block. key.M/X describe the block entry;
						// instruction.M/X are the live widths at the transfer itself.
						m, x := instruction.M&1, instruction.X&1
						context.Demands[codegen.Variant{Address: targetAddress, M: m, X: x}] = struct{}{}
						suffixName := fmt.Sprintf("%s_M%dX%d", targetName, m, x)
						lines = append(lines,
							fmt.Sprintf("cpu->PB = 0x%02X; /* JML into bank $%02X */", byte(targetAddress>>16), byte(targetAddress>>16)),
							tailCallStatement(context, suffixName+"(cpu)", fmt.Sprintf("/* tail-call cross-bank into %s at $%06X (JML unresolved successor) */", suffixName, targetAddress), nil),
						)
					} else {
						lines = append(lines, fmt.Sprintf("return cpu_trace_unresolved_goto_trap(cpu, 0x%06X, 0x%06X, \"%s\", \"unknown\");", key.PC&0xffffff, instruction.Operand&0xffffff, name))
					}
					terminated = true
				case ir.IndirectGoto:
					if len(instruction.DispatchEntries) > 0 {
						lines = append(lines, emitIndirectDispatch(context, instruction, local)...)
					} else if helper := options.HLEDispatch[uint16(instruction.Address)]; helper != "" {
						lines = append(lines, fmt.Sprintf("{ extern RecompReturn %s(CpuState *cpu); RecompReturn _r = %s(cpu); RecompStackPop(); return _r; } /* hle_dispatch $%06X — host-side dispatcher */", helper, helper, instruction.Address&0xffffff))
					} else {
						lines = append(lines, emitRuntimeIndirectJumpWithLocals(context, instruction, nil)...)
					}
					terminated = true
				case ir.Stop:
					if op.Wait && options.ParkClosedWaits && parkedWait(image, instruction) {
						lines = append(lines,
							fmt.Sprintf("g_cpu_wait_pc24 = ((uint32)cpu->PB << 16) | 0x%04xu;", uint16(instruction.Address)),
							fmt.Sprintf("g_cpu_wait_resume_pc24 = ((uint32)cpu->PB << 16) | 0x%04xu;", uint16(instruction.Address+1)),
							"RecompStackPop(); return RECOMP_RETURN_PARKED_WAIT; /* proven non-returning WAI loop */")
						terminated = true
					} else {
						emitted, emitErr := codegen.EmitOperation(context, op)
						if emitErr != nil {
							return result, emitErr
						}
						lines = append(lines, emitted...)
					}
				case ir.PushReg:
					if len(instruction.DispatchEntries) > 0 {
						lines = append(lines, emitIndirectDispatch(context, instruction, local)...)
						terminated = true
					} else {
						emitted, emitErr := codegen.EmitOperation(context, op)
						if emitErr != nil {
							return result, emitErr
						}
						lines = append(lines, emitted...)
					}
				case ir.Call:
					if instruction.NativeReturnTable != nil {
						// Execute the proven native helper, including its real JSL
						// frame and all register/flag/stack effects. A contains the
						// selected handler after it consumes the rewritten frame.
						lines = append(lines, "if (cpu->emulation || cpu->S < 10u || cpu->S > 0x1fffu) {",
							fmt.Sprintf("  return cpu_trace_unresolved_goto_trap(cpu, 0x%06Xu, 0x%06Xu, \"native return-table requires E=0 and a writable bank-zero WRAM stack\", \"stack contract\");", instruction.Address, instruction.Operand), "}")
						emitted, emitErr := codegen.EmitOperation(context, op)
						if emitErr != nil {
							return result, emitErr
						}
						lines = append(lines, emitted...)
						lines = append(lines, fmt.Sprintf("{ uint32 _handler = 0x%06xu | (uint32)cpu->A; /* native return-table: open target prefix, live M/X */", instruction.Address&0xff0000))
						lines = append(lines, runtimeTailStatement(context, "_handler", fmt.Sprintf("0x%06xu", instruction.NativeReturnTable.ReturnPC), "/* replace this caller's continuation, never enter inline table data */", false), "}")
						for _, target := range instruction.NativeReturnTable.Targets {
							demandAllVariants(context, target)
						}
						terminated = true
					} else if len(instruction.DispatchEntries) > 0 {
						if instruction.DispatchIndexReg == "X" || instruction.DispatchIndexReg == "Y" || instruction.DispatchIndexReg == "A" {
							lines = append(lines, emitIndirectDispatch(context, instruction, local)...)
						} else {
							lines = append(lines, emitJSLDispatch(context, instruction)...)
						}
						if instruction.Mnemonic != "JSR" {
							terminated = true
						}
					} else {
						emitted, emitErr := codegen.EmitOperation(context, op)
						if emitErr != nil {
							return result, emitErr
						}
						lines = append(lines, emitted...)
					}
				case ir.Break:
					if op.COP && options.Decode.CopDispatch != "" {
						helper := options.Decode.CopDispatch
						lines = append(lines, fmt.Sprintf("{ extern RecompReturn %s(CpuState *cpu, uint32 source_pc24, uint32 *resume_pc24); uint32 _resume; RecompReturn _interrupt = %s(cpu, ((uint32)cpu->PB << 16) | 0x%04xu, &_resume);", helper, helper, uint16(instruction.Address)),
							"  if (_interrupt != RECOMP_RETURN_NORMAL) { RecompStackPop(); return _interrupt; } /* retain native scheduler/unwind results */")
						lines = append(lines, runtimeTailStatement(context, "_resume", fmt.Sprintf("0x%06xu", instruction.Address&0xffffff), "/* game-owned COP continuation, live M/X and hardware frame */", false), "}")
						terminated = true
					} else {
						emitted, emitErr := codegen.EmitOperation(context, op)
						if emitErr != nil {
							return result, emitErr
						}
						lines = append(lines, emitted...)
					}
				case ir.Return:
					op.OwnFrameWord = wordShuttle != nil
					if instruction.DispatchKind == "rts_trick" {
						lines = append(lines, emitRTSDispatchGuard(instruction, local, options.ShipHooks)...)
					}
					emitted, emitErr := codegen.EmitOperation(context, op)
					if emitErr != nil {
						return result, emitErr
					}
					lines = append(lines, emitted...)
					terminated = true
				default:
					emitted, emitErr := codegen.EmitOperation(context, operation)
					if emitErr != nil {
						return result, emitErr
					}
					lines = append(lines, emitted...)
				}
			}
			if wordShuttle != nil && instructionIndex == wordShuttle.pull {
				lines = append(lines, fmt.Sprintf("CpuReturnScope *_return_origin = cpu_capture_return_word(cpu, _entry_s, _return_word_s, cpu->%s, (uint8)(2u - cpu->%s_flag));", wordShuttle.register, wordShuttle.widthFlag))
			}
		}
		if wordShuttle != nil {
			lines = append(lines, "} /* native return-word shuttle */")
		}
		if !terminated {
			switch len(block.Successors) {
			case 1:
				lines = append(lines, gotoOrTail(context, name, bank, key, block.Successors[0], local, options)+" /* implicit fall-through */")
			case 0:
				lines = append(lines, "return RECOMP_RETURN_NORMAL; /* no terminator, no successor */")
			default:
				widthContinuation := true
				for _, next := range block.Successors {
					if next.PC != block.Successors[0].PC {
						widthContinuation = false
					}
				}
				if !widthContinuation {
					// Computed-call CFGs also list their handler alternatives;
					// their first successor is the ordinary return continuation.
					lines = append(lines, gotoOrTail(context, name, bank, key, block.Successors[0], local, options)+" /* dispatch call fall-through */")
					break
				}
				// Multiple post-call decodes describe one native PC with
				// different possible widths. Never choose a canonical decode.
				lines = append(lines, "switch (((cpu->m_flag & 1) << 1) | (cpu->x_flag & 1)) { /* live post-call M/X */")
				seenModes := map[uint8]string{}
				for _, next := range block.Successors {
					mode := (next.M&1)<<1 | next.X&1
					transfer := gotoOrTail(context, name, bank, key, next, local, options)
					if previous, seen := seenModes[mode]; seen && previous == transfer {
						// Different abstract PHP histories can leave the region
						// through the very same live-width handoff. This is one
						// emitted edge, not a choice between decoded bodies.
						continue
					}
					if next.PC != block.Successors[0].PC || seenModes[mode] != "" {
						return result, fmt.Errorf("%s ambiguous fall-through successors at $%06X", name, key.PC)
					}
					seenModes[mode] = transfer
					lines = append(lines, fmt.Sprintf("case %d: %s", mode, transfer))
				}
				lines = append(lines, fmt.Sprintf("default: RecompStackPop(); return sr_missing_mx_variant_warn(cpu, 0x%06xu, cpu->m_flag, cpu->x_flag, %q);", block.Successors[0].PC, name), "}")
			}
		}
		blockLines[key] = lines
	}

	if len(flowRegions) > 0 {
		result.compactFlowRegions = verifyCompactIRRegions(flowRegions, flow, order, blockLines)
	}

	if planSharing {
		order = compactBreakRuns(flow, order, blockLines)
	}
	decodedBody := emitDecodedBody(order, blockLines)
	switch {
	case options.RegionBody != nil:
		region := options.RegionBody
		if region.HelperName == "" {
			return result, fmt.Errorf("%s resumable region has no helper name", name)
		}
		selectors := map[uint16]struct{}{0: {}}
		regionSwitch := []string{
			"  RecompReturn _pending_skip = RECOMP_RETURN_NORMAL;",
			"  (void)_pending_skip;  /* unused if no NLR site in this region */",
			"  switch (_region_entry) {",
			fmt.Sprintf("    case 0: goto %s;", label(graph.Entry)),
		}
		for _, entry := range region.Entries {
			key := decoder.DecodeKey{PC: decoder.Address24(bank, entry.PC), M: entry.M & 1, X: entry.X & 1}
			if _, found := local[key]; !found {
				return result, fmt.Errorf("%s resumable region does not contain $%02X:%04X M%dX%d", name, bank, entry.PC, entry.M&1, entry.X&1)
			}
			if entry.Selector == 0 {
				return result, fmt.Errorf("%s resumable-region continuation $%04X uses reserved selector zero", name, entry.PC)
			}
			if _, duplicate := selectors[entry.Selector]; duplicate {
				return result, fmt.Errorf("%s resumable region repeats selector %d", name, entry.Selector)
			}
			selectors[entry.Selector] = struct{}{}
			regionSwitch = append(regionSwitch, fmt.Sprintf("    case %d: goto %s;", entry.Selector, label(key)))
		}
		regionSwitch = append(regionSwitch,
			"    default:",
			fmt.Sprintf("      fprintf(stderr, \"[recomp] invalid resumable-region selector %%u in %s\\n\", (unsigned)_region_entry);", name),
			"      abort();",
			"  }",
		)
		wrapper := emitFunctionEntry(name, entryPC, entryM, entryX, options, result.GarbageBRK, false)
		wrapper = append(wrapper,
			fmt.Sprintf("  /* resumable-region owner_pc:$%04X */", region.OwnerPC),
			fmt.Sprintf("  return %s(cpu, _entry_s, _hrv, 0);", region.HelperName),
			"}",
		)
		helperPrefix := "static inline RecompReturn"
		if region.ExternalLinkage {
			helperPrefix = "RecompReturn"
		}
		helper := []string{fmt.Sprintf("%s %s(CpuState *cpu, uint16 _entry_s, uint8 _hrv, uint16 _region_entry) {", helperPrefix, region.HelperName)}
		helper = append(helper, regionSwitch...)
		helper = append(helper, decodedBody...)
		helper = append(helper, "  RecompStackPop();", "  return RECOMP_RETURN_NORMAL;", "}")
		result.Source = strings.Join(append(append(wrapper, ""), helper...), "\n") + "\n"
	case options.RegionWrapper != nil:
		region := options.RegionWrapper
		if region.HelperName == "" || region.Selector == 0 {
			return result, fmt.Errorf("%s has invalid resumable-region wrapper metadata", name)
		}
		source := emitFunctionEntry(name, entryPC, entryM, entryX, options, result.GarbageBRK, false)
		source = append(source,
			fmt.Sprintf("  /* resumable-region owner_pc:$%04X */", region.OwnerPC),
			fmt.Sprintf("  return %s(cpu, _entry_s, _hrv, %d);", region.HelperName, region.Selector),
			"}",
		)
		result.Source = strings.Join(source, "\n") + "\n"
	default:
		source := emitFunctionEntry(name, entryPC, entryM, entryX, options, result.GarbageBRK, true)
		source = append(source, decodedBody...)
		source = append(source, "  RecompStackPop();", "  return RECOMP_RETURN_NORMAL;")
		if options.HLEFunctionIf.Family != "" {
			source = append(source, familyShimClose)
		}
		source = append(source, "}")
		result.Source = strings.Join(source, "\n") + "\n"
		if options.ShareReturnBlocks && options.HLEFunction == "" && options.HLEFunctionIf.Family == "" {
			result.collectReturnBlocks(name, order, controlFlow, blockLines)
		}
	}
	if options.HLEFunction != "" {
		result.Source = emitHLEStub(name, options.HLEFunction, entryPC)
	}
	result.RegionCallsEmitted = regionCallsEmitted
	return result, nil
}

func emitFunctionEntry(name string, entryPC uint32, entryM, entryX uint8, options FunctionOptions, garbageBRK *uint16, includePending bool) []string {
	source := []string{fmt.Sprintf("RecompReturn %s(CpuState *cpu) {", name)}
	outlined := options.OutlineFunctionEntry && garbageBRK == nil
	if outlined {
		packedPC := entryPC | uint32(entryM&1)<<24 | uint32(entryX&1)<<25
		source = append(source,
			fmt.Sprintf("  uint32 _entry_context = sr_function_enter(cpu, %q, 0x%08Xu, %du);", name, packedPC, uint16(options.EntrySOffset)),
			"  uint16 _entry_s = (uint16)_entry_context;",
			"  uint8 _hrv = (uint8)(_entry_context >> 16);",
			"  (void)_entry_s;",
			"  (void)_hrv;",
		)
	} else {
		source = append(source,
			"  extern const char *g_last_recomp_func;",
			fmt.Sprintf("  g_last_recomp_func = \"%s\";", name),
			fmt.Sprintf("  RecompStackPush(\"%s\");", name),
			fmt.Sprintf("  cpu_dbg_funcname(\"%s\");", name),
			fmt.Sprintf("  cpu_trace_func_entry(cpu, 0x%06X, \"%s\");", entryPC, name),
			fmt.Sprintf("  sr_entry_mx_check(cpu, %d, %d, \"%s\", 0x%06X);", entryM&1, entryX&1, name, entryPC),
		)
	}

	if garbageBRK != nil {
		source = append(source, fmt.Sprintf("  sr_garbage_variant_trap(cpu, %q, 0x%06X);  /* split-immediate BRK at $%04X */", name, entryPC, *garbageBRK))
	}
	if includePending {
		source = append(source,
			"  RecompReturn _pending_skip = RECOMP_RETURN_NORMAL;",
			"  (void)_pending_skip;  /* unused if no NLR site in this fn */",
		)
	}
	if !outlined {
		if options.EntrySOffset == 0 {
			source = append(source, "  uint16 _entry_s = cpu->S;")
		} else {
			sign := "+"
			if options.EntrySOffset < 0 {
				sign = "-"
			}
			source = append(source, fmt.Sprintf("  uint16 _entry_s = (uint16)(cpu->S %s %du);  /* entry_s_offset:%d — caller left stack imbalanced */", sign, abs(options.EntrySOffset), options.EntrySOffset))
		}
		source = append(source,
			"  uint8 _hrv = cpu->host_return_valid;",
			"  (void)cpu_take_tailcall_entry_context(cpu, &_entry_s, &_hrv);",
			"  (void)_entry_s;  /* used by trampoline balance check */",
			"  (void)_hrv;",
			"  if (g_recomp_stack_top >= 1) { g_cpu_entry_s[g_recomp_stack_top - 1] = _entry_s; g_cpu_entry_hrv[g_recomp_stack_top - 1] = _hrv; }",
		)
	}
	if options.HLEFunctionIf.Function != "" {
		parameters, arguments := "CpuState *cpu", "cpu"
		if options.HLEFunctionIf.SourceAware {
			source = append(source, fmt.Sprintf("  const RecompCompiledEntry _compiled_entry = {0x%06Xu, %d, %d};", entryPC, entryM&1, entryX&1))
			parameters += ", RecompCompiledEntry source"
			arguments += ", _compiled_entry"
		}
		source = append(source,
			fmt.Sprintf("  extern RecompReturn %s(%s);", options.HLEFunctionIf.Function, parameters),
			fmt.Sprintf("  extern bool %s(%s);", options.HLEFunctionIf.Predicate, parameters),
		)
		if options.HLEFunctionIf.Family != "" {
			source = append(source, familyShimOpen(options.HLEFunctionIf, arguments)...)
		}
		source = append(source,
			fmt.Sprintf("  if (%s(%s)) {", options.HLEFunctionIf.Predicate, arguments),
			fmt.Sprintf("    RecompReturn _r = %s(%s);", options.HLEFunctionIf.Function, arguments),
			"    RecompStackPop();",
			"    return cpu_finish_hle_return(cpu, _r, _entry_s, _hrv);",
			"  }",
		)
	}
	return source
}

// familyShimOpen is the native-family split that EmitFunction inserts between
// the hook declarations and the guard of a family wrapper. With the family's
// macro set the wrapper calls its hook unconditionally and returns through the
// admitted path's own epilogue; otherwise the guard and decoded body follow
// unchanged up to the matching familyShimClose before the closing brace.
func familyShimOpen(hook config.HLEFunctionIf, arguments string) []string {
	return []string{
		"#if " + config.NativeFamilyMacro(hook.Family),
		fmt.Sprintf("  RecompReturn _r = %s(%s);", hook.Function, arguments),
		"  RecompStackPop();",
		"  return cpu_finish_hle_return(cpu, _r, _entry_s, _hrv);",
		"#else",
	}
}

const familyShimClose = "#endif"

// checkNativeFamilyWrapper refuses a family entry whose decoded body would not
// be emitted entirely inside its own wrapper: the macro compiles out only the
// wrapper's #else branch, so code in a shared region helper (owned or entered)
// or a replaced stub would survive or vanish without the split.
func checkNativeFamilyWrapper(name string, entryPC uint32, options FunctionOptions) error {
	family := options.HLEFunctionIf.Family
	if family == "" {
		return nil
	}
	switch {
	case !options.HLEFunctionIf.SourceAware:
		return fmt.Errorf("%s native family %q at $%06X requires a source-aware hook", name, family, entryPC)
	case options.HLEFunction != "" || options.HLESPCUpload:
		return fmt.Errorf("%s native family %q at $%06X is also an unconditional HLE entry", name, family, entryPC)
	case options.RegionBody != nil:
		return fmt.Errorf("%s native family %q at $%06X owns resumable-region body code emitted outside its wrapper", name, family, entryPC)
	case options.RegionWrapper != nil:
		return fmt.Errorf("%s native family %q at $%06X enters resumable-region body code emitted outside its wrapper (owner $%04X)", name, family, entryPC, options.RegionWrapper.OwnerPC)
	}
	return nil
}

// EmitColdRegionEntry exposes an already emitted internal block. No decode,
// native call-frame push, or ordinary owner-entry code is added. Tail dispatch
// supplies the active _entry_s/_hrv context through the standard entry envelope.
// The caller must prove the selector's exact block and closure exist in the
// helper; it must not add this wrapper as a decode root or sibling boundary.
func EmitColdRegionEntry(bank byte, entry RegionEntry, helper string, ownerPC uint16) string {
	pc := decoder.Address24(bank, entry.PC)
	name := fmt.Sprintf("bank_%02X_%04X_M%dX%d", bank, entry.PC, entry.M, entry.X)
	lines := emitFunctionEntry(name, pc, entry.M, entry.X, FunctionOptions{}, nil, false)
	lines = append(lines,
		"  /* cold internal-tail entry; not an ordinary call root */",
		fmt.Sprintf("  /* resumable-region owner_pc:$%04X */", ownerPC),
		fmt.Sprintf("  return %s(cpu, _entry_s, _hrv, %d);", helper, entry.Selector),
		"}",
	)
	return strings.Join(lines, "\n") + "\n"
}

func emitDecodedBody(order []decoder.DecodeKey, blockLines map[decoder.DecodeKey][]string) []string {
	var source []string
	for _, key := range order {
		source = append(source, "  "+label(key)+":")
		source = append(source, emitBlockStatements(key, blockLines[key])...)
	}
	return source
}

func emitBlockStatements(key decoder.DecodeKey, lines []string) []string {
	var statements []string
	if len(lines) == 0 || !(strings.HasPrefix(lines[0], "sr_compact_run_block(cpu, ") || strings.HasPrefix(lines[0], "for (uint32 _brk_pc = ")) {
		statements = []string{fmt.Sprintf("    cpu_trace_block(cpu, 0x%06X);", key.PC&0xffffff), "    WatchdogCheck();"}
	}
	for _, line := range lines {
		if strings.HasPrefix(strings.TrimSpace(line), "return") {
			statements = append(statements, "    RecompStackPop();")
		}
		statements = append(statements, "    "+line)
	}
	return statements
}

// emitRuntimeIndirectJump computes the native target and either resumes its
// exact active owner or enters an existing AOT body at live M/X. A missing body
// is still a hard diagnostic, with its actual target visible to the census.
func emitRuntimeIndirectJumpWithLocals(context *codegen.Context, instruction *cpu65816.Instruction, local map[decoder.DecodeKey]struct{}) []string {
	site := instruction.Address & 0xffffff
	operand := uint16(instruction.Operand)
	lines := []string{"{ /* runtime IndirectGoto — live target, AOT registry, hard missing-body guard */"}
	switch instruction.Opcode {
	case 0x6c: // JMP (abs): pointer is in bank zero; destination remains in PB.
		lines = append(lines,
			fmt.Sprintf("  uint16 _trap_address = cpu_read16_bank_wrap(cpu, 0x00, (uint16)0x%04xu);", operand),
			"  uint32 _trap_target = ((uint32)cpu->PB << 16) | (uint32)_trap_address;",
		)
	case 0x7c: // JMP (abs,X): X indexes the pointer in PB, wrapping at 16 bits.
		lines = append(lines,
			fmt.Sprintf("  uint16 _trap_pointer = (uint16)(0x%04xu + cpu->X);", operand),
			"  uint16 _trap_address = cpu_read16_bank_wrap(cpu, cpu->PB, _trap_pointer);",
			"  uint32 _trap_target = ((uint32)cpu->PB << 16) | (uint32)_trap_address;",
		)
	case 0xdc: // JML [abs]: 24-bit pointer is read from bank zero.
		lines = append(lines,
			fmt.Sprintf("  uint16 _trap_pointer = (uint16)0x%04xu;", operand),
			"  uint16 _trap_address = cpu_read16_bank_wrap(cpu, 0x00, _trap_pointer);",
			"  uint8 _trap_bank = cpu_read8(cpu, 0x00, (uint16)(_trap_pointer + 2u));",
			"  uint32 _trap_target = ((uint32)_trap_bank << 16) | (uint32)_trap_address;",
		)
	default:
		// IndirectGoto is currently produced only for the three opcodes above.
		// Keep a loud target if that lowering contract changes.
		lines = append(lines, "  uint32 _trap_target = 0x00ffffffu;")
	}
	var localEdges []string
	// Open inventories provide fast local edges, not a closed selector domain.
	// Match the actual full target and live widths; odd indices, null words,
	// changed pointers and targets beyond the recovered prefix fall through to
	// the sparse registry. Never invent a return or push a second activation.
	seen := make(map[uint32]bool)
	for _, target := range instruction.DispatchEntries {
		if target == 0 || seen[target] {
			continue
		}
		seen[target] = true
		for m := uint8(0); m < 2; m++ {
			for x := uint8(0); x < 2; x++ {
				key := decoder.DecodeKey{PC: target, M: m, X: x}
				if _, found := local[key]; !found {
					continue
				}
				localEdges = append(localEdges, fmt.Sprintf("  if (_trap_target == 0x%06xu && cpu->m_flag == %du && cpu->x_flag == %du) {", target, m, x))
				localEdges = append(localEdges, resolvedDispatchTrace("    ", instruction, target)...)
				localEdges = append(localEdges, "    goto "+label(key)+"; /* open dispatch: exact local fast path */", "  }")
			}
		}
	}
	if context.NativeHotPaths && context.OutlineTailTransfers && len(localEdges) == 0 {
		context.TailTransferSites++
		return append(lines, fmt.Sprintf("  { return sr_indirect_tail_transfer(cpu, (uint32)_entry_s | ((uint32)_hrv << 16), _trap_target, 0x%06xu); }", site), "}")
	}
	lines = append(lines,
		"  if (_hrv && cpu_accept_indirect_return(cpu, _entry_s, _trap_target)) {",
		fmt.Sprintf("    cpu_trace_resolved_dispatch(cpu, _trap_target, 0x%06xu);", site),
		"    RecompStackPop(); return RECOMP_RETURN_NORMAL; /* resume this call, not a second activation */",
		"  }",
	)
	lines = append(lines, localEdges...)
	return append(lines,
		"  if (cpu_dispatch_has_entry(cpu, _trap_target)) {",
		"#if SNESRECOMP_SEMANTIC_DISPATCH_TRACE",
		fmt.Sprintf("    cpu_trace_resolved_dispatch(cpu, _trap_target, 0x%06xu);", site),
		"#endif",
		"    cpu->PB = (uint8)(_trap_target >> 16);",
		runtimeTailStatement(context, "_trap_target", fmt.Sprintf("0x%06xu", site), "/* sparse AOT registry, live M/X; no interpreter */", false),
		"  }",
		fmt.Sprintf("  cpu_trace_trapped_dispatch(cpu, _trap_target, 0x%06xu);", site),
		fmt.Sprintf("  return cpu_trace_unresolved_indirect_jump(cpu, 0x%06x);", site),
		"}",
	)
}

func parkedWait(image rom.Image, instruction *cpu65816.Instruction) bool {
	pc := uint16(instruction.Address)
	if instruction.Mnemonic != "WAI" || pc > 0xfffc {
		return false
	}
	bytes, err := image.Slice(byte(instruction.Address>>16), pc+1, 3)
	if err != nil {
		return false
	}
	if bytes[0] == 0x80 {
		return uint16(int32(pc)+3+int32(int8(bytes[1]))) == pc
	}
	if bytes[0] == 0x82 {
		return uint16(int32(pc)+4+int32(int16(uint16(bytes[1])|uint16(bytes[2])<<8))) == pc
	}
	return false
}

func depthFirstOrder(graph *cfg.Graph) []decoder.DecodeKey {
	var order []decoder.DecodeKey
	visited := make(map[decoder.DecodeKey]struct{})
	var visit func(decoder.DecodeKey)
	visit = func(key decoder.DecodeKey) {
		if _, found := visited[key]; found || graph.Blocks[key] == nil {
			return
		}
		visited[key] = struct{}{}
		order = append(order, key)
		for _, successor := range graph.Blocks[key].Successors {
			visit(successor)
		}
	}
	visit(graph.Entry)
	for _, key := range graph.Order {
		visit(key)
	}
	return order
}

func label(key decoder.DecodeKey) string {
	return fmt.Sprintf("L_%04X_M%dX%d", uint16(key.PC), key.M&1, key.X&1)
}

func successor(successors []decoder.DecodeKey, index int) *decoder.DecodeKey {
	if index < 0 || index >= len(successors) {
		return nil
	}
	return &successors[index]
}

func gotoOrTail(context *codegen.Context, functionName string, bank byte, source, target decoder.DecodeKey, local map[decoder.DecodeKey]struct{}, options FunctionOptions) string {
	edge := decoder.ResumeEdge{
		Source: decoder.Variant{Address: source.PC & 0xffffff, M: source.M & 1, X: source.X & 1},
		Target: decoder.Variant{Address: target.PC & 0xffffff, M: target.M & 1, X: target.X & 1},
	}
	if _, found := local[target]; found {
		return "goto " + label(target) + ";"
	}
	if call := options.RegionCalls[edge]; call.HelperName != "" {
		if options.regionCallCounter != nil {
			*options.regionCallCounter++
		}
		return fmt.Sprintf("{ return %s(cpu, _entry_s, _hrv, %d); }  /* exact shared continuation; helper owns the active-frame pop */", call.HelperName, call.Selector)
	}
	pc := uint16(target.PC)
	for _, excluded := range options.ExcludeRanges {
		if pc >= excluded[0] && pc < excluded[1] {
			return fmt.Sprintf("return RECOMP_RETURN_NORMAL; /* %s HLE-replaced (cfg exclude_range %04X-%04X) */", label(target), excluded[0], excluded[1])
		}
	}
	targetAddress := decoder.Address24(bank, pc)
	targetName := ""
	if options.TailCallPC != nil && *options.TailCallPC == pc {
		targetName = options.TailCallTarget
	}
	if targetName == "" {
		targetName = context.Names[targetAddress]
	}
	if targetName != "" {
		context.Demands[codegen.Variant{Address: targetAddress, M: target.M & 1, X: target.X & 1}] = struct{}{}
		suffixName := fmt.Sprintf("%s_M%dX%d", targetName, target.M&1, target.X&1)
		comment := fmt.Sprintf("/* tail-call past end: into %s at $%04X */", suffixName, pc)
		if options.TailCallPC != nil && *options.TailCallPC == pc {
			comment = fmt.Sprintf("/* tail_call into sibling fn at $%04X (cfg tail_call: directive) */", pc)
		}
		return tailCallStatement(context, suffixName+"(cpu)", comment, &targetAddress)
	}
	return fmt.Sprintf("return cpu_trace_unresolved_goto_trap(cpu, 0x%06X, 0x%06X, \"%s\", \"%s\");", source.PC&0xffffff, targetAddress, functionName, label(target))
}

// tailCallStatement preserves the active routine's hardware return frame.
// Same-bank tail transfers need a trampoline: a dispatched frame
// yields to the existing driving loop, while a paired root starts a local
// driving loop that retains its return context across split bodies. Further
// tails in that same activation yield to the loop rather than nesting it.
// Cross-bank JML transfers use a direct C call because the JSL
// wrapper above the chain owns restoring PB.
func tailCallStatement(context *codegen.Context, callExpression, comment string, trampolinePC *uint32) string {
	if trampolinePC == nil {
		return fmt.Sprintf("{ cpu->host_return_valid = _hrv; cpu_tailcall_inherit_return_context(_entry_s, _hrv); RecompReturn _tc = %s; RecompStackPop(); return _tc; }  %s", callExpression, comment)
	}
	// A split body is not a bank-changing instruction. The registry may name
	// the canonical mirror, but the transfer must retain the live native PB.
	target := fmt.Sprintf("0x%04xu", uint16(*trampolinePC))
	source := fmt.Sprintf("0x%06xu", *trampolinePC&0xffffff)
	return runtimeTailStatement(context, target, source, comment, true)
}

func runtimeTailStatement(context *codegen.Context, target, source, comment string, useLiveBank bool) string {
	context.TailTransferSites++
	if context.OutlineTailTransfers {
		if useLiveBank {
			target = "(0x1000000u | " + target + ")"
		}
		return fmt.Sprintf("{ return sr_tail_transfer(cpu, (uint32)_entry_s | ((uint32)_hrv << 16), %s, %s); }  %s", target, source, comment)
	}
	if useLiveBank {
		target = "(((uint32)cpu->PB << 16) | " + target + ")"
	}
	return fmt.Sprintf("{ if (!_hrv) { cpu->host_return_valid = _hrv; cpu_tailcall_inherit_return_context(_entry_s, _hrv); cpu_tailcall_request(%s, _entry_s, %s); RecompStackPop(); return RECOMP_RETURN_TAILCALL; } RecompStackPop(); return cpu_dispatch_paired_tail_from(cpu, %s, _entry_s, _hrv, %s); }  %s", target, source, target, source, comment)
}

func validROMCodeAddress(image rom.Image, address uint32) bool {
	offset, err := image.Offset(byte(address>>16), uint16(address))
	return err == nil && offset >= 0 && offset < len(image)
}

func flagExpression(register ir.Reg) string {
	return map[ir.Reg]string{ir.N: "cpu->_flag_N", ir.V: "cpu->_flag_V", ir.C: "cpu->_flag_C", ir.ZF: "cpu->_flag_Z"}[register]
}

// emitRTSDispatchGuard emits the RTS-trick dispatch switch for a `rts_dispatch`
// site: read the popped target off the stack and `goto` the matching in-function
// label instead of taking a host return.
//
// WIDTH-EXACTNESS GATE (2026-07-19). The `goto` targets are labels named
// L_<pc>_M<m>X<x>, where m/x are the widths THIS INSTRUCTION was DECODED at —
// they are not a function of the runtime flags. Control, however, arrives here
// from a hardware RTS whose runtime m/x can differ from the decode. Jumping into
// a sibling-width decode is silent memory corruption, not a mispredict: the
// target block's PHA/PLA/PHY/PLY are emitted at the decoded width, so an 8-bit
// push gets popped as 16-bit (or vice versa) and the emulated stack shifts by one
// byte. Downstream, the next RTS reads its return address misaligned and
// dispatches to a plausible-but-wrong PC.
//
// So: only take the goto when the runtime widths match the labels' decode widths;
// otherwise fall through to the generic host return, which is exactly what an
// unregistered target already does. This is upstream snesrecomp's invariant
// ("a combination without an exact AOT body ... never borrows a sibling decoded at
// a different operand width", mstan 03e389e) minus their LLE interpreter tier —
// our generic return is the fallback instead, by design.
//
// Each case collects the target's decoded variants and emits per-variant
// runtime m/x guards, refusing to jump into any wrong-width sibling.
func emitRTSDispatchGuard(instruction *cpu65816.Instruction, local map[decoder.DecodeKey]struct{}, shipHooks bool) []string {
	bank := byte(instruction.Address >> 16)
	site := instruction.Address & 0xffffff
	lines := []string{
		"{ uint16 _rts_s = cpu->S;",
		"  uint16 _rts_t = (uint16)(((cpu_read8(cpu, 0x00, (uint16)(_rts_s + 2)) << 8) | cpu_read8(cpu, 0x00, (uint16)(_rts_s + 1))) + 1);",
		"  int _rts_mx = ((cpu->m_flag & 1) << 1) | (cpu->x_flag & 1); (void)_rts_mx;",
		"  switch (_rts_t) {",
	}
	for _, entry := range instruction.DispatchEntries {
		targetPC := uint32(bank)<<16 | entry&0xffff
		byMX := map[uint8]decoder.DecodeKey{}
		for m := uint8(0); m < 2; m++ {
			for x := uint8(0); x < 2; x++ {
				key := decoder.DecodeKey{PC: targetPC, M: m, X: x}
				if _, found := local[key]; found {
					byMX[(m<<1)|x] = key
				}
			}
		}
		if len(byMX) == 0 {
			lines = append(lines, fmt.Sprintf("    /* case 0x%04X: no variant decoded in this function -> default */", uint16(entry)))
			continue
		}
		lines = append(lines, fmt.Sprintf("    case 0x%04X:", uint16(entry)))
		for _, mx := range []uint8{0, 1, 2, 3} {
			key, found := byMX[mx]
			if !found {
				continue
			}
			lines = append(lines,
				fmt.Sprintf("      if (_rts_mx == %d) {", mx),
				"        #if SNESRECOMP_SEMANTIC_DISPATCH_TRACE",
				fmt.Sprintf("        cpu_trace_resolved_dispatch(cpu, 0x%06xu, 0x%06xu);", targetPC&0xffffff, dispatchTransferPC(instruction)),
				"        #endif",
				fmt.Sprintf("        cpu->S = (uint16)(_rts_s + 2); goto %s;", label(key)),
				"      }")
		}
		if !shipHooks {
			lines = append(lines, fmt.Sprintf("      if (getenv(\"AR_RTSDISP_MISS\")) sr_rts_dispatch_width(cpu, 0x%06xu, 0x%04xu);", site, uint16(entry)))
		}
		lines = append(lines, "      break;  /* wrong-width -> normal return */")
	}
	lines = append(lines, "    default:")
	if !shipHooks {
		lines = append(lines, fmt.Sprintf("      if (getenv(\"AR_RTSDISP_MISS\")) sr_rts_dispatch_miss(cpu, 0x%06xu, _rts_t);", site))
	}
	return append(lines,
		"      break;  /* unknown -> normal return */",
		"  } }",
	)
}

func emitSPCStub(name, baseName string, pc uint32, m, x uint8, convention config.SPCUploadReturn) string {
	declaration := "  extern bool RtlUploadSpcImageFromDp(CpuState *cpu);\n"
	call := "RtlUploadSpcImageFromDp(cpu)"
	if convention != "" {
		returnBytes := 2
		if convention == config.SPCUploadReturnLong {
			returnBytes = 3
		}
		declaration = fmt.Sprintf("  const RecompCompiledEntry _compiled_entry = {0x%06Xu, %d, %d};\n  extern bool RtlUploadSpcImageFromEntry(CpuState *cpu, RecompCompiledEntry source, unsigned return_bytes);\n", pc, m&1, x&1)
		call = fmt.Sprintf("RtlUploadSpcImageFromEntry(cpu, _compiled_entry, %du)", returnBytes)
	}
	return fmt.Sprintf("RecompReturn %s(CpuState *cpu) {\n  extern const char *g_last_recomp_func;\n%s  g_last_recomp_func = \"%s\";\n  RecompStackPush(\"%s\");\n  cpu_dbg_funcname(\"%s\");\n  cpu_trace_func_entry(cpu, 0x%06X, \"%s\");\n  cpu_trace_block(cpu, 0x%06X);\n  WatchdogCheck();\n  if (!%s) {\n    fprintf(stderr, \"[apu] %s HLE upload failed\\n\");\n  }\n  RecompStackPop();\n  return RECOMP_RETURN_NORMAL;\n}\n", name, declaration, name, name, name, pc, name, pc, call, baseName)
}

func emitHLEStub(name, helper string, pc uint32) string {
	return fmt.Sprintf("RecompReturn %s(CpuState *cpu) {\n  extern const char *g_last_recomp_func;\n  extern RecompReturn %s(CpuState *cpu);\n  g_last_recomp_func = \"%s\";\n  RecompStackPush(\"%s\");\n  cpu_dbg_funcname(\"%s\");\n  cpu_trace_func_entry(cpu, 0x%06X, \"%s\");\n  cpu_trace_block(cpu, 0x%06X);\n  WatchdogCheck();\n  RecompReturn _r = %s(cpu);\n  RecompStackPop();\n  return _r;\n}\n", name, helper, name, name, name, pc, name, pc, helper)
}

func abs(value int) int {
	if value < 0 {
		return -value
	}
	return value
}
