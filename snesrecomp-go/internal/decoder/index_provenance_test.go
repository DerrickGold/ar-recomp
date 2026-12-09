package decoder

import (
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/rom"
)

// The trace names what the index of a JSR/JMP (k,X) depends on.
func TestTraceIndexedIndirectSites(t *testing.T) {
	image := make(rom.Image, 0x8000)
	for _, tt := range []struct {
		name       string
		code       []byte
		kind       IndexSourceKind
		expression string
	}{
		{"next handler", // PHX / PLX / INX / INX / JMP ($0000,X)
			[]byte{0xda, 0xfa, 0xe8, 0xe8, 0x7c, 0, 0},
			IndexFromEntryOperand, "mem16[(((X0+$0001)+$0001)+$0000)]"},
		{"script jump", // TXY / LDX $0002,Y / JMP ($0000,X)
			[]byte{0x9b, 0xbe, 2, 0, 0x7c, 0, 0},
			IndexFromEntryOperand, "mem16[(mem16[(X0+$0002)]+$0000)]"},
		{"method of a state record", // LDX $1EFE / JSR ($0002,X) / RTS
			[]byte{0xae, 0xfe, 0x1e, 0xfc, 2, 0, 0x60},
			IndexFromRAMVariable, "mem16[(ram$1EFE+$0002)]"},
		{"table of lists", // LDY $8A79,X / LDX $0000,Y / JSR ($0000,X) / RTS
			[]byte{0xbc, 0x79, 0x8a, 0xbe, 0, 0, 0xfc, 0, 0, 0x60},
			IndexFromROMTable, "mem16[(mem16[(mem16[(X0+$8A79)]+$0000)]+$0000)]"},
		{"list walked by a loop", // LDX #$8400 / PHX / JSR ($0000,X) / PLX / INX / INX / BRA
			[]byte{0xa2, 0x00, 0x84, 0xda, 0xfc, 0, 0, 0xfa, 0xe8, 0xe8, 0x80, 0xf7},
			IndexFromROMTable, "mem16[(each($8400, +2)+$0000)]"},
		{"kept across a call that leaves it alone", // JSR $9000 / JMP ($0000,X)
			[]byte{0x20, 0x00, 0x90, 0x7c, 0, 0},
			IndexFromEntryOperand, "mem16[(X0+$0000)]"},
		{"kept across a call that saves it", // JSR $9020 / JMP ($0000,X)
			[]byte{0x20, 0x20, 0x90, 0x7c, 0, 0},
			IndexFromEntryOperand, "mem16[(X0+$0000)]"},
		{"lost across a call that loads it", // JSR $9010 / JMP ($0000,X)
			[]byte{0x20, 0x10, 0x90, 0x7c, 0, 0},
			IndexFromUnknown, "mem16[(?call+$0000)]"},
		{"element of a RAM array", // LDX $0FD6,Y / JMP ($0000,X)
			[]byte{0xbe, 0xd6, 0x0f, 0x7c, 0, 0},
			IndexFromRAMVariable, "mem16[(mem16[(Y0+$0FD6)]+$0000)]"},
	} {
		t.Run(tt.name, func(t *testing.T) {
			for i := range image {
				image[i] = 0
			}
			copy(image, tt.code)
			image[0x1000] = 0x60                                       // $9000: RTS
			copy(image[0x1010:], []byte{0xa2, 0, 0, 0x60})             // $9010: LDX #$0000 / RTS
			copy(image[0x1020:], []byte{0xda, 0xa2, 0, 0, 0xfa, 0x60}) // $9020: PHX / LDX #$0000 / PLX / RTS
			g, err := DecodeFunction(image, 0, 0x8000, 0, 0, Options{MaxInstructions: 64})
			if err != nil {
				t.Fatal(err)
			}
			var site *IndexedIndirectSite
			for _, s := range TraceIndexedIndirectSites(image, []*Graph{g}, nil, 2) {
				if s.M == 0 && s.X == 0 {
					s := s
					site = &s
					break
				}
			}
			if site == nil {
				t.Fatal("no site traced")
			}
			if site.Kind != tt.kind || site.Expression != tt.expression {
				t.Fatalf("%s %s, want %s %s", site.Kind, site.Expression, tt.kind, tt.expression)
			}
		})
	}
}
