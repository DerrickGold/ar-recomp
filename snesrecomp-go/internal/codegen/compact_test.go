package codegen_test

import (
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/codegen"
	"github.com/DerrickGold/snesrecomp-go/internal/cpu65816"
	"github.com/DerrickGold/snesrecomp-go/internal/ir"
	"github.com/DerrickGold/snesrecomp-go/internal/lowering"
)

func TestCompactInstructionOperands(t *testing.T) {
	ctx := codegen.NewContext()
	ctx.Compact = codegen.NewCompactCatalog()
	emit := func(op, address byte, first int) (string, bool) {
		t.Helper()
		instruction, err := cpu65816.Decode([]byte{op, address, 0x12, 0}, 0, 0x8000, 0, 1, 1)
		if err != nil {
			t.Fatal(err)
		}
		return ctx.CompactInstruction(lowering.Lower(instruction, func() ir.Value {
			first++
			return ir.Value{ID: first}
		}))
	}
	a, ok := emit(0xb5, 0x17, 1) // LDA dp,X
	b, second := emit(0xb5, 0x95, 99)
	if !ok || !second || strings.Split(a, "(")[0] != strings.Split(b, "(")[0] ||
		!strings.Contains(a, "0x0017u") || !strings.Contains(b, "0x0095u") {
		t.Fatalf("indexed load did not share one body: %q %q", a, b)
	}
	if _, ok := emit(0xb1, 0x17, 5); ok { // LDA (dp),Y
		t.Fatal("unsequenced indirect bus accesses were moved")
	}
	_, src := ctx.Compact.Sources(nil)
	for _, want := range []string{"cpu_read8(cpu, 0x00, (uint16)(cpu->D + _operand0 + cpu->X))", "cpu_write_a_m", "cpu->_flag_Z", "cpu->_flag_N"} {
		if !strings.Contains(src, want) {
			t.Errorf("missing %q in:\n%s", want, src)
		}
	}
}

func TestCompactConsidersEveryOpcodeAndWidth(t *testing.T) {
	// Exercise the mode-aware decoder and lowering for every encoding.
	// The size policy leaves small operations and control-flow sites inline.
	ctx := codegen.NewContext()
	ctx.Compact = codegen.NewCompactCatalog()
	shared := make(map[byte]bool)
	for op := 0; op < 256; op++ {
		for mode := uint8(0); mode < 4; mode++ {
			instruction, err := cpu65816.Decode([]byte{byte(op), 0x34, 0x12, 0x7e}, 0, 0x8000, 0, mode>>1, mode&1)
			if err != nil {
				t.Fatalf("opcode %02x mode %d: %v", op, mode, err)
			}
			id := 0
			ops := lowering.Lower(instruction, func() ir.Value {
				id++
				return ir.Value{ID: id}
			})
			if _, ok := ctx.CompactInstruction(ops); ok {
				shared[byte(op)] = true
			}
		}
	}
	if len(shared) < 100 {
		t.Fatalf("only %d opcode encodings selected reusable instruction helpers", len(shared))
	}
	for _, op := range []byte{0x20, 0x22, 0x40, 0x60, 0x6b, 0xcb} {
		if shared[op] {
			t.Errorf("control-flow opcode %02x was treated as a straight-line instruction", op)
		}
	}
}

func TestCompactDirectCallPreservesWidthRoute(t *testing.T) {
	ctx := codegen.NewContext()
	ctx.Compact = codegen.NewCompactCatalog()
	ctx.CurrentName, ctx.CurrentSite = "Caller", 0x018000
	addr := uint32(0x028100)
	ctx.ValidVariants[addr] = map[[2]uint8]struct{}{{0, 0}: {}, {1, 1}: {}}
	ctx.ProvenEquivalent[addr] = map[[2]uint8]map[[2]uint8]struct{}{{0, 1}: {{1, 1}: {}}}
	op := ir.Call{Target: &addr, SourcePC: &ctx.CurrentSite, Long: true, EntryM: 1, EntryX: 1}
	lines, err := codegen.EmitOperation(ctx, op)
	if err != nil || !strings.Contains(strings.Join(lines, "\n"), "sr_compact_call(cpu, _entry_s") {
		t.Fatalf("compact call: %v %v", lines, err)
	}
	_, src := ctx.Compact.Sources(nil)
	if !strings.Contains(src, "{bank_02_8100_M0X0, bank_02_8100_M1X1, NULL, bank_02_8100_M1X1}") ||
		!strings.Contains(src, `{NULL, NULL, "bank_02_8100_M1X0", NULL}`) {
		t.Fatal(src)
	}
	ctx.ForceVariantAt[ctx.CurrentSite] = [2]uint8{1, 1}
	lines, err = codegen.EmitOperation(ctx, op)
	if err != nil || !strings.Contains(strings.Join(lines, "\n"), "cfg force_variant_at") {
		t.Fatalf("authored call: %v %v", lines, err)
	}
}

func TestCompactRdnmiReadKeepsGuestSiteOperand(t *testing.T) {
	ops := []ir.Op{
		ir.Read{Seg: ir.SegRef{Kind: ir.AbsoluteBank, Offset: 0x4210}, Width: 1, Out: ir.Value{ID: 1}},
		ir.SetNZ{Src: ir.Value{ID: 1}, Width: 1},
	}
	ir.AnnotateRdnmiReads(ops, 0x019293)
	ctx := codegen.NewContext()
	ctx.Compact = codegen.NewCompactCatalog()
	call, ok := ctx.CompactInstruction(ops)
	_, source := ctx.Compact.Sources(nil)
	if !ok || !strings.Contains(call, "cpu, 0x4210u, 0x019293u") ||
		!strings.Contains(source, "cpu_read8_at(cpu, cpu->DB, (uint16)(_operand0), _operand1)") {
		t.Fatalf("bad RDNMI template %q, source %q", call, source)
	}
}
