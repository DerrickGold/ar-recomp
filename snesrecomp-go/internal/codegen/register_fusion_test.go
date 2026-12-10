package codegen

import (
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

// Check the emitted C in addition to the IR rule. Iterate every argument
// value and all live M/X combinations, including a mismatched decoded width.
func TestRegisterFusionNativeEquivalence(t *testing.T) {
	cc, err := exec.LookPath("cc")
	if err != nil {
		t.Skip("native IR conformance requires a C compiler")
	}
	var source strings.Builder
	source.WriteString("#include <snesrecomp/game/cpu.h>\n")
	var cases []string
	addCase := func(instructions [][]ir.Op) {
		t.Helper()
		fused, ok := ir.FuseRegisterRun(instructions)
		if !ok {
			t.Fatal("expected valid register fusion")
		}
		testCase := len(cases)
		for index, sequence := range [][][]ir.Op{instructions, {{fused}}} {
			fmt.Fprintf(&source, "static void step_%d_%d(CpuState *cpu) {\n", testCase, index)
			for _, operations := range sequence {
				for _, op := range operations {
					lines, err := EmitOperation(&Context{}, op)
					if err != nil {
						t.Fatal(err)
					}
					source.WriteString(strings.Join(lines, "\n") + "\n")
				}
			}
			source.WriteString("}\n")
		}
		cases = append(cases, fmt.Sprintf("{step_%d_0,step_%d_1}", testCase, testCase))
	}
	for count := 2; count <= ir.MaxRegisterFusion; count++ {
		for _, reg := range []ir.Reg{ir.A, ir.X, ir.Y} {
			for minus := 0; minus <= count; minus++ {
				var steps [][]ir.Op
				for i := 0; i < count; i++ {
					delta := 1
					if i < minus {
						delta = -1
					}
					steps = append(steps, []ir.Op{ir.IncReg{Reg: reg, Delta: delta}})
				}
				addCase(steps)
			}
		}
		for _, kind := range []ir.ShiftKind{ir.ASL, ir.LSR} {
			for width := 1; width <= 2; width++ {
				for writeWidth := 0; writeWidth <= 2; writeWidth++ {
					var steps [][]ir.Op
					for i := 0; i < count; i++ {
						before, shifted := ir.Value{ID: 2*i + 1}, ir.Value{ID: 2*i + 2}
						steps = append(steps, []ir.Op{
							ir.ReadReg{Reg: ir.A, Out: before},
							ir.Shift{Kind: kind, Width: width, Src: before, Out: shifted},
							ir.WriteReg{Reg: ir.A, Width: writeWidth, Src: shifted},
						})
					}
					addCase(steps)
				}
			}
		}
	}
	fmt.Fprintf(&source, "static void (*const cases[][2])(CpuState *) = {%s};\n", strings.Join(cases, ","))
	source.WriteString(`
#include <stdio.h>
int main(void) {
    for (unsigned site = 0; site < sizeof cases / sizeof cases[0]; site++) {
        for (unsigned mode = 0; mode < 4; mode++) {
            for (unsigned value = 0; value <= 0xffffu; value++) {
                CpuState original = { .A = value, .X = value ^ 0x1234, .Y = ~value,
                     .m_flag = mode >> 1, .x_flag = mode & 1,
                     .P = value >> 5, ._flag_C = value & 1, ._flag_V = (value >> 1) & 1 };
                CpuState fused = original;
                cases[site][0](&original);
                cases[site][1](&fused);
                if (original.A != fused.A || original.X != fused.X || original.Y != fused.Y ||
                    original.P != fused.P || original._flag_C != fused._flag_C ||
                    original._flag_V != fused._flag_V || original._flag_N != fused._flag_N ||
                    original._flag_Z != fused._flag_Z || original.m_flag != fused.m_flag ||
                    original.x_flag != fused.x_flag) {
                    fprintf(stderr, "case %u mode %u value %04x\n", site, mode, value);
                    return 1;
                }
            }
        }
    }
    return 0;
}
`)
	work := t.TempDir()
	input, binary := filepath.Join(work, "test.c"), filepath.Join(work, "test")
	if err := os.WriteFile(input, []byte(source.String()), 0o600); err != nil {
		t.Fatal(err)
	}
	if output, err := exec.Command(cc, "-O2", "-std=c11", "-I", "../../runtime/include", input, "-o", binary).CombinedOutput(); err != nil {
		t.Fatalf("compile native fusion fixture: %v\n%s", err, output)
	}
	if output, err := exec.Command(binary).CombinedOutput(); err != nil {
		t.Fatalf("native fusion mismatch: %v\n%s", err, output)
	}
}
