package regen

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// A routine passed as a constant to a call-through-X helper, handler addresses
// kept in threaded-interpreter scripts, routines in tables a load names by a
// constant, and routines only the traced dispatch walk reaches (a script's
// return-ended handler, a list a caller names, a record or pointer a variable
// holds, a script position an object field holds) have no incoming code edge.
func TestThreadedTargetDiscovery(t *testing.T) {
	handler := []byte{0xe8, 0xe8, 0x7c, 0, 0} // INX / INX / JMP ($0000,X)
	for _, tt := range []struct {
		name, extra string
		enabled     bool
		want        map[string]bool
	}{
		{"default unchanged", "", false, map[string]bool{
			"8400": false, "8700": false, "8730": false, "8760": false, "8790": false, "87D0": false,
			"87E0": false, "8810": false, "8830": false, "8850": false, "8860": false}},
		{"constants, scripts and script-shaped runs", "", true, map[string]bool{
			"8400": true,                             // LDX #$8400 / JSL call-through helper
			"8700": true, "8710": true, "8720": true, // script named by LDX #$8600
			"8730": true, "8740": true, "8750": true, // unreferenced run of three
			"8760": false, "8770": false, // a run of two is not a script
			"8780": false,                            // unanchored words naming code that only returns
			"8790": true, "87A0": true, "87B0": true, // lists behind LDY $8500,X
			"87C0": true, "87D0": true, // walked: operand skipped, return-ended handler found
			"87E0": true, "87F0": true, "8800": true, // list named by a caller's LDX #$8540
			"8810": true, "8820": true, // records behind a variable set from a table
			"8830": true,                 // routine pointer stored in a variable
			"8850": true, "8860": true}}, // script position kept in an object field
		{"authored data boundary", "data_region 00 8600 86ff\n", true, map[string]bool{
			"8400": true, "8700": false, "8730": false, "8790": true}},
	} {
		t.Run(tt.name, func(t *testing.T) {
			root := t.TempDir()
			cfg, romPath := filepath.Join(root, "cfg"), filepath.Join(root, "fixture.sfc")
			if err := os.Mkdir(cfg, 0700); err != nil {
				t.Fatal(err)
			}
			image := make([]byte, 0x8000)
			copy(image, []byte{
				0xa2, 0x00, 0x84, 0x22, 0x00, 0x81, 0x00, // LDX #$8400 / JSL $008100
				0xa2, 0x00, 0x86, 0x22, 0x20, 0x81, 0x00, // LDX #$8600 / JSL $008120
				0xbc, 0x00, 0x85, 0xbe, 0x00, 0x00, // LDY $8500,X / LDX $0000,Y
				0xfc, 0x00, 0x00, // JSR ($0000,X)
				0xbd, 0x60, 0x85, 0x8d, 0xfe, 0x1e, 0x20, 0x60, 0x81, // LDA $8560,X / STA $1EFE / JSR $8160
				0xa9, 0x30, 0x88, 0x8d, 0xf6, 0x1e, 0x20, 0x80, 0x81, // LDA #$8830 / STA $1EF6 / JSR $8180
				0xa0, 0x00, 0x89, 0xa2, 0x00, 0x1c, 0x22, 0xa0, 0x81, 0x00, // LDY #$8900 / LDX #$1C00 / JSL $0081A0
				0x20, 0xb0, 0x81, // JSR $81B0
				0xa2, 0x40, 0x85, 0x20, 0x40, 0x81, 0x60}) // LDX #$8540 / JSR $8140 / RTS
			// $8100: STX $1F28 / LDX #$1F28 / JSR ($0000,X) / RTL
			copy(image[0x100:], []byte{0x8e, 0x28, 0x1f, 0xa2, 0x28, 0x1f, 0xfc, 0, 0, 0x6b})
			// $8120: JSR ($0000,X) / RTL: X is the script.
			copy(image[0x120:], []byte{0xfc, 0, 0, 0x6b})
			// $8140: PHX / JSR ($0000,X) / PLX / INX / INX / BRA: calls each routine
			// of the list its caller names, until one drops the return address.
			copy(image[0x140:], []byte{0xda, 0xfc, 0, 0, 0xfa, 0xe8, 0xe8, 0x80, 0xf7})
			copy(image[0x540:], []byte{0xe0, 0x87, 0xf0, 0x87, 0x00, 0x88, 0x00, 0x00})
			image[0x7e0], image[0x7f0] = 0x60, 0x60
			copy(image[0x800:], []byte{0x68, 0x68, 0x60}) // PLA / PLA / RTS
			// $8160: LDX $1EFE / JSR ($0002,X) / RTS: a routine of the record a
			// variable names, set elsewhere from a table of records.
			copy(image[0x160:], []byte{0xae, 0xfe, 0x1e, 0xfc, 2, 0, 0x60})
			copy(image[0x560:], []byte{0x70, 0x85, 0x80, 0x85, 0x00, 0x00})
			copy(image[0x570:], []byte{0x01, 0x00, 0x10, 0x88})
			copy(image[0x580:], []byte{0x01, 0x00, 0x20, 0x88})
			// $8180: JMP ($1EF6): a routine pointer kept in a variable.
			copy(image[0x180:], []byte{0x6c, 0xf6, 0x1e})
			image[0x810], image[0x820], image[0x830] = 0x60, 0x60, 0x60
			// An object keeps its script in a field. $81A0 sets up the object
			// its caller names: STY $00,X / RTL.
			copy(image[0x1a0:], []byte{0x94, 0x00, 0x6b})
			// $81B0 runs the current object's script: LDX $B4 / LDA $00,X /
			// STA $02 / LDA ($02) / STA $04,X / LDY $04,X / TYX / JSR ($0000,X) / RTS.
			copy(image[0x1b0:], []byte{0xa6, 0xb4, 0xb5, 0x00, 0x85, 0x02, 0xb2, 0x02, 0x95, 0x04, 0xb4, 0x04, 0xbb, 0xfc, 0, 0, 0x60})
			copy(image[0x900:], []byte{0x10, 0x89})                                     // the object's table: one script
			copy(image[0x910:], []byte{0x40, 0x88, 0x34, 0x12, 0x50, 0x88, 0x60, 0x88}) // handler, operand, handler, handler
			// $8840 leaves the next position in the field: LDX $B4 / TYA / CLC /
			// ADC #$0004 / STA $04,X / RTS.
			copy(image[0x840:], []byte{0xa6, 0xb4, 0x98, 0x18, 0x69, 0x04, 0x00, 0x95, 0x04, 0x60})
			// $8850 goes on at once, past a call that saves Y: JSR $8870 / INY /
			// INY / TYX / JMP ($0000,X).
			copy(image[0x850:], []byte{0x20, 0x70, 0x88, 0xc8, 0xc8, 0xbb, 0x7c, 0, 0})
			image[0x860] = 0x60
			copy(image[0x870:], []byte{0x5a, 0xa0, 0x00, 0x00, 0x7a, 0x60}) // PHY / LDY #$0000 / PLY / RTS
			image[0x400] = 0x60
			copy(image[0x600:], []byte{0x00, 0x87, 0x10, 0x87, 0x20, 0x87})             // script from a constant
			copy(image[0x680:], []byte{0x30, 0x87, 0x40, 0x87, 0x34, 0x12, 0x50, 0x87}) // run of three, one operand
			copy(image[0x6c0:], []byte{0x60, 0x87, 0x70, 0x87})                         // run of two
			copy(image[0x6e0:], []byte{0x80, 0x87, 0x80, 0x87, 0x80, 0x87})             // three words, no handler
			for _, at := range []int{0x700, 0x710, 0x720, 0x730, 0x740, 0x750, 0x760, 0x770} {
				copy(image[at:], handler)
			}
			image[0x780] = 0x60
			// A table named by an indexed load, of lists of routines that return.
			copy(image[0x500:], []byte{0x20, 0x85, 0x30, 0x85, 0x00, 0x00})
			copy(image[0x520:], []byte{0x90, 0x87, 0xa0, 0x87, 0x00, 0x00})
			copy(image[0x530:], []byte{0xa0, 0x87, 0xb0, 0x87, 0x00, 0x00})
			image[0x790], image[0x7a0], image[0x7b0] = 0x60, 0x60, 0x60
			// A script only an exact walk finishes: its first handler takes a
			// two-byte operand, and its last one returns instead of dispatching.
			copy(image[0x640:], []byte{0xc0, 0x87, 0x34, 0x92, 0x00, 0x87, 0x10, 0x87, 0xd0, 0x87, 0x00, 0x00})
			copy(image[0x7c0:], []byte{0xe8, 0xe8, 0xe8, 0xe8, 0x7c, 0, 0}) // INX x4 / JMP ($0000,X)
			image[0x7d0] = 0x60
			if err := os.WriteFile(romPath, image, 0600); err != nil {
				t.Fatal(err)
			}
			config := "bank = 00\nfunc Root 8000 entry_mx:0,0\n" + tt.extra
			cfgPath := filepath.Join(cfg, "bank00.cfg")
			if err := os.WriteFile(cfgPath, []byte(config), 0600); err != nil {
				t.Fatal(err)
			}
			var hash string
			for _, jobs := range []int{1, 4} {
				out := filepath.Join(root, "gen")
				r, err := Run(Options{ROMPath: romPath, ConfigDir: cfg, OutputDir: out, Jobs: jobs, AllowStubs: true, ExperimentalThreadedTargets: tt.enabled})
				if err != nil {
					t.Fatal(err)
				}
				if r.ObservedEntryRoots != 0 || (hash != "" && hash != r.SemanticSourceSHA256) {
					t.Fatal("non-static or order-dependent closure")
				}
				hash = r.SemanticSourceSHA256
				body, err := os.ReadFile(filepath.Join(out, "bank00_v2.c"))
				if err != nil {
					t.Fatal(err)
				}
				for pc, want := range tt.want {
					name := "bank_00_" + strings.ToUpper(pc) + "_M0X0"
					if strings.Contains(string(body), "RecompReturn "+name+"(CpuState *cpu) {") != want {
						t.Fatalf("cold body %s, wanted=%v", name, want)
					}
				}
			}
			if actual, err := os.ReadFile(cfgPath); err != nil || string(actual) != config {
				t.Fatal("authored configuration changed")
			}
		})
	}
}
