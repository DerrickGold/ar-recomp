package codegen_test

import (
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/codegen"
	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

func TestCompactMacroRequiresIndependentGuestSites(t *testing.T) {
	ctx := codegen.NewContext()
	ctx.Compact = codegen.NewCompactCatalog()
	ops := func(n uint32) []ir.Op {
		v := ir.Value{ID: 99}
		return []ir.Op{
			ir.ConstI{Value: 1, Width: 1, Out: v},
			ir.Write{Width: 1, Src: v, Seg: ir.SegRef{Kind: ir.AbsoluteBank, Offset: n}},
			ir.Write{Width: 1, Src: v, Seg: ir.SegRef{Kind: ir.AbsoluteBank, Offset: n + 1}},
		}
	}
	ctx.CurrentSite = 0x8000
	for i := 0; i < 4; i++ {
		if _, shared := ctx.CompactMacro(ops(0x2100)); shared {
			t.Fatal("selected a macro without its frequency census")
		}
	}
	if len(ctx.Compact.RepeatedMacros()) != 0 {
		t.Fatal("counted width variants of one guest site as independent")
	}
	for _, pc := range []uint32{0x8010, 0x8020} {
		ctx.CurrentSite = pc
		ctx.CompactMacro(ops(pc))
	}
	selection := ctx.Compact.RepeatedMacros()
	if len(selection) != 1 {
		t.Fatal(selection)
	}
	ctx.Compact.SetMacroSelection(selection)
	first, ok := ctx.CompactMacro(ops(0x2100))
	second, again := ctx.CompactMacro(ops(0x2110))
	_, source := ctx.Compact.Sources(nil)
	if !ok || !again || strings.Split(first, "(")[0] != strings.Split(second, "(")[0] ||
		!strings.Contains(first, "0x2100u, 0x2101u") ||
		!strings.Contains(source, "cpu_write8(cpu, cpu->DB, (uint16)(_operand1)") ||
		!strings.Contains(source, "cpu_write8(cpu, cpu->DB, (uint16)(_operand2)") {
		t.Fatalf("typed macro did not share ordered stores: %s, %s\n%s", first, second, source)
	}
}

func TestCompactMacroKeepsLongAddressBank(t *testing.T) {
	ctx := codegen.NewContext()
	ctx.Compact = codegen.NewCompactCatalog()
	bank, index := byte(0x5), ir.X
	value := ir.Value{ID: 1}
	ops := []ir.Op{
		ir.Read{Width: 2, Out: value, Seg: ir.SegRef{Kind: ir.Long, Bank: &bank, Offset: 0xfff0, Index: &index}},
		ir.Write{Width: 2, Src: value, Seg: ir.SegRef{Kind: ir.Direct, Offset: 0x72}},
	}
	for _, pc := range []uint32{0x8000, 0x8010, 0x8020} {
		ctx.CurrentSite = pc
		ctx.CompactMacro(ops)
	}
	ctx.Compact.SetMacroSelection(ctx.Compact.RepeatedMacros())
	call, shared := ctx.CompactMacro(ops)
	header, source := ctx.Compact.Sources(nil)
	if !shared || !strings.Contains(call, "0x5fff0u, 0x72u") ||
		!strings.Contains(header, "uint32 _operand0, uint16 _operand1") ||
		!strings.Contains(source, "((uint32)_operand0 + (uint32)cpu->X)") {
		t.Fatalf("the caller and helper must preserve the full indexed address: %s\n%s\n%s", call, header, source)
	}
}
