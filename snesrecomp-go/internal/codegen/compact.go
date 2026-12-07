package codegen

import (
	"crypto/sha256"
	"fmt"
	"regexp"
	"sort"
	"strings"
	"sync"

	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

// CompactCatalog is shared by the emit workers in one regeneration pass.
// Names depend on their definitions, independently of worker ordering.
type CompactCatalog struct {
	mu             sync.Mutex
	helpers        map[string]compactDefinition
	routes         map[string]compactRoute
	dispatches     map[string]compactDispatch
	runs           map[string]compactRun
	hotBlocks      map[uint32]struct{}
	macroSites     map[string]map[uint32]struct{}
	macroSelection map[string]bool
}

type compactDefinition struct {
	declaration string
	body        string
}

type compactOperand struct {
	ctype, token, value string
}

func NewCompactCatalog() *CompactCatalog {
	return &CompactCatalog{
		helpers:    make(map[string]compactDefinition),
		routes:     make(map[string]compactRoute),
		dispatches: make(map[string]compactDispatch),
		runs:       make(map[string]compactRun),
		macroSites: make(map[string]map[uint32]struct{}),
	}
}

// NewProfiledCompactCatalog enables record-based emission for unlisted
// blocks. The profile is immutable for the duration of parallel emission.
func NewProfiledCompactCatalog(hotBlocks map[uint32]struct{}) *CompactCatalog {
	catalog := NewCompactCatalog()
	catalog.hotBlocks = hotBlocks
	return catalog
}

func (catalog *CompactCatalog) PackBlock(pc uint32) bool {
	_, hot := catalog.hotBlocks[pc&0xffffff]
	return len(catalog.hotBlocks) > 0 && !hot
}

func compactSymbol(prefix, body string) string {
	sum := sha256.Sum256([]byte(body))
	return fmt.Sprintf("sr_compact_%s_%x", prefix, sum[:12])
}

func (catalog *CompactCatalog) helper(prefix, result, params, body string) string {
	name := compactSymbol(prefix, result+"("+params+")\n"+body)
	declaration := fmt.Sprintf("%s %s(%s)", result, name, params)
	catalog.mu.Lock()
	defer catalog.mu.Unlock()
	catalog.helpers[name] = compactDefinition{declaration, body}
	return name
}

// CompactInstruction shares an entire straight-line instruction, including
// addressing, flag updates and bus operations. It renders the same lowered
// operations as inline code. Only integer operands are bound at the caller.
func (context *Context) CompactInstruction(ops []ir.Op) (string, bool) {
	if context.Compact == nil {
		return "", false
	}
	body, operands, ok := compactInstructionTemplate(ops, false)
	if !ok {
		return "", false
	}
	params, args := []string{"CpuState *cpu"}, []string{"cpu"}
	for i, operand := range operands {
		params = append(params, fmt.Sprintf("%s _operand%d", operand.ctype, i))
		args = append(args, operand.value)
	}
	helper := context.Compact.helper("op", "void", strings.Join(params, ", "), body)
	return fmt.Sprintf("%s(%s);", helper, strings.Join(args, ", ")), true
}

func compactInstructionTemplate(ops []ir.Op, packed bool) (string, []compactOperand, bool) {
	var lines []string
	var operands []compactOperand
	for _, operation := range ops {
		template, args, ok := compactOperation(operation, packed)
		if !ok {
			return "", nil, false
		}
		emitted, err := EmitOperation(&Context{}, template)
		if err != nil {
			return "", nil, false // the ordinary emitter reports the error
		}
		body := strings.Join(emitted, "\n")
		for _, arg := range args {
			if !strings.Contains(body, arg.token) {
				return "", nil, false
			}
			body = strings.ReplaceAll(body, arg.token, fmt.Sprintf("_operand%d", len(operands)))
			operands = append(operands, arg)
		}
		lines = append(lines, body)
	}
	body := strings.Join(lines, "\n")
	// Keep small operations inline unless a packed run can amortize dispatch.
	if !packed && strings.Count(body, "\n") < 2 && len(body) < 230 {
		return "", nil, false
	}
	values := make(map[string]string)
	body = compactValue.ReplaceAllStringFunc(body, func(token string) string {
		if v := values[token]; v != "" {
			return v
		}
		v := fmt.Sprintf("_value%d", len(values))
		values[token] = v
		return v
	})
	return body, operands, true
}

var compactValue = regexp.MustCompile(`\b_(?:tc[0-9]+_[0-9]+|[vt][0-9]+)\b`)

// Address markers are rendered by the existing opcode emitter, then
// substituted within that opcode's output. They are distinct from the
// emitter's own constants for masks and widths.
func compactSegment(seg ir.SegRef, packed bool) (ir.SegRef, []compactOperand) {
	const offset = 0x4a95
	const bank = 0xcb
	if seg.Kind == ir.WorkRAM {
		template := seg
		template.Offset = 0x16aa5
		return template, []compactOperand{{"uint32", "0x16aa5u", wramBase(seg)}}
	}
	// Leave indirect modes with multiple pointer reads at their original
	// emission sites until the IR explicitly sequences those reads.
	switch seg.Kind {
	case ir.Direct, ir.AbsoluteBank, ir.Long, ir.Stack:
	case ir.DPIndirect, ir.DPIndirectX:
		if !packed || (seg.Kind == ir.DPIndirect && seg.Index != nil) {
			return seg, nil
		}
	default:
		return seg, nil
	}
	template := seg
	template.Offset = offset
	if seg.Kind != ir.Long {
		return template, []compactOperand{{"uint16", "0x4a95", fmt.Sprintf("0x%04xu", uint16(seg.Offset))}}
	}
	var sourceBank byte
	if seg.Bank != nil {
		sourceBank = *seg.Bank
	}
	marker := byte(bank)
	template.Bank = &marker
	if seg.Index != nil {
		return template, []compactOperand{{"uint32", "0xcb4a95", fmt.Sprintf("0x%06xu", uint32(sourceBank)<<16|seg.Offset&0xffff)}}
	}
	return template, []compactOperand{
		{"uint8", "0xcb", fmt.Sprintf("0x%02xu", sourceBank)},
		{"uint16", "0x4a95", fmt.Sprintf("0x%04xu", uint16(seg.Offset))},
	}
}

func compactOperation(operation ir.Op, packed bool) (ir.Op, []compactOperand, bool) {
	switch op := operation.(type) {
	case ir.ConstI:
		template := op
		template.Value = 0xb9ee
		return template, []compactOperand{{ctype(op.Width), "0xb9ee", fmt.Sprintf("0x%xu", op.Value)}}, true
	case ir.Read:
		seg, args := compactSegment(op.Seg, packed)
		op.Seg = seg
		if op.SitePC != 0 {
			if packed || args == nil {
				return nil, nil, false
			}
			args = append(args, compactOperand{"uint32", "0xfedcbau", fmt.Sprintf("0x%06xu", op.SitePC)})
			op.SitePC = 0xfedcba
		}
		return op, args, args != nil
	case ir.Write:
		seg, args := compactSegment(op.Seg, packed)
		op.Seg = seg
		return op, args, args != nil
	case ir.IncMem:
		seg, args := compactSegment(op.Seg, packed)
		op.Seg = seg
		return op, args, args != nil
	case ir.BitSetMem:
		seg, args := compactSegment(op.Seg, packed)
		op.Seg = seg
		return op, args, args != nil
	case ir.BitClearMem:
		seg, args := compactSegment(op.Seg, packed)
		op.Seg = seg
		return op, args, args != nil
	case ir.PushEffectiveAddress:
		seg, args := compactSegment(op.Seg, packed)
		op.Seg = seg
		return op, args, args != nil
	case ir.RepFlags:
		return ir.RepFlags{Mask: 0xc9}, []compactOperand{{"uint8", "0xc9", fmt.Sprintf("0x%02xu", op.Mask)}}, true
	case ir.SepFlags:
		mask := byte(0xc9) | op.Mask&0x10
		return ir.SepFlags{Mask: mask}, []compactOperand{{"uint8", fmt.Sprintf("0x%02x", mask), fmt.Sprintf("0x%02xu", op.Mask)}}, true
	case ir.BlockMove:
		template := op
		template.SourceBank, template.DestinationBank = 0xc9, 0xd3
		return template, []compactOperand{
			{"uint8", "0xc9", fmt.Sprintf("0x%02xu", op.SourceBank)},
			{"uint8", "0xd3", fmt.Sprintf("0x%02xu", op.DestinationBank)},
		}, true
	case ir.Alu:
		// Share the large decimal paths while leaving binary ADC/SBC inline.
		return op, nil, packed || (op.Kind != ir.Add && op.Kind != ir.Sub)
	case ir.ReadReg, ir.WriteReg, ir.BitTest, ir.SetFlag, ir.SetNZ, ir.Shift, ir.IncReg,
		ir.Transfer, ir.Push, ir.Pull, ir.PushReg, ir.PullReg, ir.ExchangeCarryEmulation,
		ir.ExchangeAccumulatorBytes, ir.Nop:
		return op, nil, true
	default:
		// The function emitter owns branches, calls, interrupts and returns.
		return nil, nil, false
	}
}

func (context *Context) outlineDecimal(op ir.Alu, lines []string) []string {
	if context.Compact == nil || op.Out == nil || (op.Kind != ir.Add && op.Kind != ir.Sub) {
		return lines
	}
	first, last := -1, -1
	for i, line := range lines {
		switch line {
		case "if (cpu->_flag_D) {":
			first = i + 1
		case "} else {":
			last = i
		}
	}
	if first < 0 || last <= first {
		return lines
	}
	lhs, rhs, result := valueName(op.LHS), valueName(op.RHS), valueName(*op.Out)
	decimal := strings.Join(lines[first:last], "\n")
	decimal = compactValue.ReplaceAllStringFunc(decimal, func(token string) string {
		switch token {
		case lhs:
			return "lhs"
		case rhs:
			return "rhs"
		case result:
			return "result"
		default:
			return token
		}
	})
	typ := ctype(op.Width)
	body := typ + " result;\n" + decimal + "\nreturn result;"
	helper := context.Compact.helper("decimal", typ, "CpuState *cpu, uint16 lhs, uint16 rhs", body)
	replacement := fmt.Sprintf("  %s = %s(cpu, %s, %s);", result, helper, lhs, rhs)
	output := append([]string(nil), lines[:first]...)
	output = append(output, replacement)
	return append(output, lines[last:]...)
}

const CompactHeader = "compact_v2.h"
const CompactSource = "compact_v2.c"

// Sources returns the standalone support unit and its declarations.
func (catalog *CompactCatalog) Sources(used map[string]bool) (header, source string) {
	return catalog.SourcesWithRegistry(used, nil)
}

// SourcesWithRegistry can borrow exact slot vectors from the emitted registry.
func (catalog *CompactCatalog) SourcesWithRegistry(used map[string]bool, registry []DispatchRow) (header, source string) {
	var h, c strings.Builder
	h.WriteString("#ifndef SR_GENERATED_COMPACT_V2_H\n#define SR_GENERATED_COMPACT_V2_H\n#include \"snesrecomp/game/cpu.h\"\n#include \"snesrecomp/game/trace.h\"\n")
	c.WriteString("/* Auto-generated compact opcode and dispatch helpers. */\n#include <stddef.h>\n#include \"snesrecomp/game/trace.h\"\n#include \"snesrecomp/game/generated_support.h\"\n#include \"compact_v2.h\"\n")
	names := make([]string, 0, len(catalog.helpers))
	for name := range catalog.helpers {
		if used == nil || used[name] {
			names = append(names, name)
		}
	}
	sort.Strings(names)
	for _, name := range names {
		definition := catalog.helpers[name]
		fmt.Fprintf(&h, "%s;\n", definition.declaration)
		fmt.Fprintf(&c, "\nNOINLINE %s {\n%s\n}\n", definition.declaration, definition.body)
	}
	catalog.markCompactDispatchRoutes(used)
	catalog.writeCompactRoutes(&h, &c, used, registry)
	catalog.writeCompactDispatches(&h, &c, used)
	catalog.writeCompactRuns(&h, &c, used)
	h.WriteString("#endif\n")
	return h.String(), c.String()
}
