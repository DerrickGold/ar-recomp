package emitter

import (
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/codegen"
)

func TestPruneProvenCallMX(t *testing.T) {
	const proof = "block-local M/X proof"
	const live = "switch (((cpu->m_flag & 1) << 1) | (cpu->x_flag & 1))"
	for _, tc := range []struct {
		name    string
		prefix  []byte
		call    []byte
		want    string
		context func(*codegen.Context)
	}{
		{"short", []byte{0xc2, 0x20, 0xe2, 0x10, 0xa9, 0x12, 0x34}, []byte{0x20, 0x20, 0x80}, "bank_00_8020_M0X1(cpu);", nil},
		{"long", []byte{0xe2, 0x30}, []byte{0x22, 0x20, 0x80, 0x00}, "bank_00_8020_M1X1(cpu);", nil},
		{"partial", []byte{0xc2, 0x20}, []byte{0x20, 0x20, 0x80}, "", nil},
		{"status pull", []byte{0x08, 0xc2, 0x30, 0x28}, []byte{0x20, 0x20, 0x80}, "", nil},
		{"emulation exchange", []byte{0xc2, 0x30, 0xfb}, []byte{0x20, 0x20, 0x80}, "", nil},
		{"branch target", []byte{0xc2, 0x30, 0xd0, 0x01, 0xea}, []byte{0x20, 0x20, 0x80}, "", nil},
		{"earlier call", []byte{0xc2, 0x30, 0x20, 0x20, 0x80}, []byte{0x20, 0x20, 0x80}, "", nil},
		{"missing requested width", []byte{0xc2, 0x30}, []byte{0x20, 0x20, 0x80}, "", func(c *codegen.Context) {
			c.ValidVariants[0x008020] = map[[2]uint8]struct{}{{1, 1}: {}}
		}},
		{"equivalent width", []byte{0xc2, 0x30}, []byte{0x20, 0x20, 0x80}, "bank_00_8020_M1X1(cpu);", func(c *codegen.Context) {
			c.ValidVariants[0x008020] = map[[2]uint8]struct{}{{1, 1}: {}}
			c.ProvenEquivalent[0x008020] = map[[2]uint8]map[[2]uint8]struct{}{
				{0, 0}: {{1, 1}: {}},
			}
		}},
		{"authored override", []byte{0xc2, 0x30}, []byte{0x20, 0x20, 0x80}, "", func(c *codegen.Context) {
			c.ForceVariantAt[0x008002] = [2]uint8{1, 1}
		}},
	} {
		t.Run(tc.name, func(t *testing.T) {
			data := append(append(append([]byte{}, tc.prefix...), tc.call...), 0x60)
			baseline := emitTestFunction(t, data, FunctionOptions{Name: "Caller"})
			if strings.Contains(baseline, proof) || !strings.Contains(baseline, live) {
				t.Fatal("default policy did not keep the live switch")
			}
			context := codegen.NewContext()
			if tc.context != nil {
				tc.context(context)
			}
			source := emitTestFunction(t, data, FunctionOptions{Name: "Caller", Codegen: context, PruneProvenCallMX: true})
			switch {
			case tc.want != "":
				if !strings.Contains(source, tc.want+"  /* "+proof) || strings.Contains(source, live) {
					t.Fatal(source)
				}
			case tc.name == "authored override":
				if strings.Contains(source, proof) || !strings.Contains(source, "bank_00_8020_M1X1(cpu);  /* cfg force_variant_at") {
					t.Fatal(source)
				}
			case tc.name == "earlier call":
				if strings.Count(source, proof) != 1 || strings.Count(source, live) != 1 ||
					strings.Index(source, proof) > strings.Index(source, live) {
					t.Fatal(source)
				}
			default:
				if strings.Contains(source, proof) || !strings.Contains(source, live) {
					t.Fatal(source)
				}
			}
		})
	}
}
