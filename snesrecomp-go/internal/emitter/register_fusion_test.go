package emitter

import (
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/codegen"
	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

func TestCompactRegisterFusionCallsTheSelectedHelper(t *testing.T) {
	data := []byte{0xe8, 0xe8, 0xe8, 0x60}
	for _, packed := range []bool{false, true} {
		context := codegen.NewContext()
		context.NativeHotPaths = true
		if packed {
			context.Compact = codegen.NewProfiledCompactCatalog(map[uint32]struct{}{0x008100: {}})
		} else {
			context.Compact = codegen.NewCompactCatalog()
		}
		for _, context.CurrentSite = range []uint32{0x8000, 0x8100, 0x8200} {
			context.CompactMacro([]ir.Op{ir.IncReg{Reg: ir.X, Delta: 3}})
		}
		context.Compact.SetMacroSelection(context.Compact.RepeatedMacros())
		source := emitTestFunction(t, data, FunctionOptions{Name: "Fused", Codegen: context})
		if packed {
			if !strings.Contains(source, "sr_compact_run_block(") || strings.Contains(source, "sr_compact_macro_") {
				t.Fatal("packed code did not retain its original run")
			}
		} else if strings.Count(source, "sr_compact_macro_") != 1 || strings.Contains(source, "sr_compact_op_") {
			t.Fatal("native code did not replace three INX operations with one helper")
		}
	}
}
