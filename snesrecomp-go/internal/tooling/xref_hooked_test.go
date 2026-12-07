package tooling

import (
	"bytes"
	"fmt"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
)

// xrefRow is the part of a reference the caller-list tests compare.
type xrefRow struct {
	pc, owner uint32
	m, x      uint8
	hooked    bool
}

func xrefRows(report XrefReport) []xrefRow {
	var rows []xrefRow
	for _, reference := range report.References {
		for _, owner := range reference.FunctionEntries {
			rows = append(rows, xrefRow{
				pc: reference.PC, owner: owner, m: reference.LiveMX.M, x: reference.LiveMX.X,
				hooked: reference.InHookedBody,
			})
		}
	}
	return rows
}

// The fixture models the shapes the 2026-10-14 censuses found missing:
//   - $8005 is an authored PHA/RTS dispatch (the bank-03 $F5DF town-event
//     shape) whose only target, $8200, is an hle_func_if handler. Without
//     the authored dispatch nothing roots $8200, so its JSL $9000 was
//     invisible (the $03:F621/$F6FF -> $01:9314 rows).
//   - $8300 is an hle_func_if routine called only from that hooked body (the
//     $01:A052 shape: reached by JSL from $03:F79D inside a hooked handler).
//     Its JSR $9100 was invisible too (the $01:A055 -> $00:8519 row).
//   - $8400 is an ordinary routine whose JSR $9100 was always reported.
//   - $8500 has authored entry_mx:0,0 and 0,1 roots while its only decoded
//     caller enters at M0X0: the M0X1 row comes from the cfg root alone (the
//     $02:C206 -> ... -> $02:C582 -> $01:ACD9 M0X1 shape).
func xrefHookedFixture(t *testing.T) (string, string) {
	t.Helper()
	root := t.TempDir()
	image := make([]byte, 0x8000)
	put := func(pc uint16, code ...byte) { copy(image[pc-0x8000:], code) }
	put(0x8000,
		0xC2, 0x30, // REP #$30
		0xAD, 0x00, 0x81, // LDA $8100 (handler-1)
		0x48,       // PHA            <- authored dispatch site
		0xE2, 0x20, // SEP #$20
		0x60, // RTS (enters the handler)
		0x60, // $8009: RTS, the handlers' return continuation
	)
	put(0x8100, 0xFF, 0x81) // handler-1 = $81FF -> handler $8200
	put(0x8200,
		0x22, 0x00, 0x90, 0x00, // JSL $00:9000
		0x22, 0x00, 0x83, 0x00, // JSL $00:8300
		0x60, // RTS
	)
	put(0x8300, 0x20, 0x00, 0x91, 0x6B)       // JSR $9100; RTL
	put(0x8400, 0x20, 0x00, 0x91, 0x60)       // JSR $9100; RTS
	put(0x8500, 0x22, 0x00, 0x92, 0x00, 0x6B) // JSL $00:9200; RTL
	put(0x8600, 0xC2, 0x30, 0x22, 0x00, 0x85, 0x00, 0x6B)
	put(0x9000, 0x6B)
	put(0x9100, 0x60)
	put(0x9200, 0x6B)
	romPath := filepath.Join(root, "fixture.sfc")
	if err := os.WriteFile(romPath, image, 0o644); err != nil {
		t.Fatal(err)
	}
	cfgDir := filepath.Join(root, "recomp")
	writeTestFile(t, filepath.Join(cfgDir, "bank00.cfg"), `bank = 00
func Events 8000 entry_mx:1,1
indirect_dispatch 8005 1 idx:A tables:8100 ret:8009 sep:20
hle_func_if 8200 Hook_Handler Hook_HandlerEntry
hle_func_if 8300 Hook_Leaf Hook_LeafEntry
func Plain 8400 entry_mx:1,1
func Wide 8500 entry_mx:0,0 entry_mx:0,1
func WideCaller 8600 entry_mx:1,1
`)
	return romPath, cfgDir
}

func TestBuildXrefReportsCallSitesInsideHookedBodies(t *testing.T) {
	romPath, cfgDir := xrefHookedFixture(t)
	cases := []struct {
		name   string
		target uint32
		want   []xrefRow
	}{
		{"hooked handler reached only by authored dispatch", 0x009000, []xrefRow{
			{pc: 0x008200, owner: 0x008200, m: 1, x: 0, hooked: true},
		}},
		{"hooked routine called only from a hooked body, plus an ordinary caller", 0x009100, []xrefRow{
			{pc: 0x008300, owner: 0x008300, m: 1, x: 0, hooked: true},
			{pc: 0x008400, owner: 0x008400, m: 1, x: 1, hooked: false},
		}},
		{"hooked entry itself", 0x008300, []xrefRow{
			{pc: 0x008204, owner: 0x008200, m: 1, x: 0, hooked: true},
		}},
		{"authored X1 root without an X1 caller", 0x009200, []xrefRow{
			{pc: 0x008500, owner: 0x008500, m: 0, x: 0},
			{pc: 0x008500, owner: 0x008500, m: 0, x: 1},
		}},
		{"ordinary caller unchanged", 0x008500, []xrefRow{
			{pc: 0x008602, owner: 0x008600, m: 0, x: 0},
		}},
	}
	for _, test := range cases {
		t.Run(test.name, func(t *testing.T) {
			report, err := BuildXref(XrefOptions{
				ROMPath: romPath, CFGDir: cfgDir, Jobs: 2,
				Query: XrefQuery{Address: test.target, Bits: 24}, AccessFilter: "control",
			})
			if err != nil {
				t.Fatal(err)
			}
			if got := xrefRows(report); !slices.Equal(got, test.want) {
				t.Fatalf("callers of $%06X = %+v, want %+v", test.target, got, test.want)
			}
		})
	}

	report, err := BuildXref(XrefOptions{
		ROMPath: romPath, CFGDir: cfgDir, Jobs: 1,
		Query: XrefQuery{Address: 0x009100, Bits: 24}, AccessFilter: "control",
	})
	if err != nil {
		t.Fatal(err)
	}
	if !slices.Equal(report.References[0].HookedOwners, []uint32{0x008300}) || report.References[1].HookedOwners != nil {
		t.Fatalf("hooked owners = %v / %v", report.References[0].HookedOwners, report.References[1].HookedOwners)
	}
	var text bytes.Buffer
	if err := WriteXrefReport(&text, report, "text"); err != nil {
		t.Fatal(err)
	}
	lines := strings.Split(strings.TrimSpace(text.String()), "\n")
	if len(lines) != 3 || !strings.HasSuffix(lines[1], "in_hooked_body=$00:8300") || strings.Contains(lines[2], "in_hooked_body") {
		t.Fatalf("text report does not mark exactly the hooked row:\n%s", text.String())
	}
	var encoded bytes.Buffer
	if err := WriteXrefReport(&encoded, report, "json"); err != nil {
		t.Fatal(err)
	}
	if strings.Count(encoded.String(), `"in_hooked_body": true`) != 1 || strings.Count(encoded.String(), `"in_hooked_body": false`) != 1 {
		t.Fatalf("json report does not carry in_hooked_body on every row:\n%s", encoded.String())
	}
}

// A 24-bit raw-word query outside bank $00 compared the bare 16-bit word with
// the full address and never matched.
func TestBuildXrefRawWordsMatchTheQueryBank(t *testing.T) {
	root := t.TempDir()
	image := make([]byte, 0x10000)
	image[0x0000] = 0x60                           // $00:8000 RTS
	copy(image[0x8000:], []byte{0x20, 0x34, 0x92}) // $01:8000 JSR $9234
	image[0x8003] = 0x60
	romPath := filepath.Join(root, "fixture.sfc")
	if err := os.WriteFile(romPath, image, 0o644); err != nil {
		t.Fatal(err)
	}
	cfgDir := filepath.Join(root, "recomp")
	writeTestFile(t, filepath.Join(cfgDir, "bank00.cfg"), "bank = 00\nfunc Root 8000 entry_mx:1,1\n")
	writeTestFile(t, filepath.Join(cfgDir, "bank01.cfg"), "bank = 01\nfunc Other 8000 entry_mx:1,1\n")
	report, err := BuildXref(XrefOptions{
		ROMPath: romPath, CFGDir: cfgDir, Jobs: 1,
		Query: XrefQuery{Address: 0x019234, Bits: 24}, IncludeRawWords: true,
	})
	if err != nil {
		t.Fatal(err)
	}
	if len(report.RawWords) != 1 || report.RawWords[0].PC != 0x018001 || report.RawWords[0].Target != 0x9234 {
		t.Fatalf("raw words = %+v", report.RawWords)
	}
}

// TestBuildXrefCensusCallersOnROM pins the caller lists the 2026-10-14
// censuses (inputs-diz-width-disagreements, inputs-diz-small-leaves) found
// missing, against the real ROM and cfgs. It runs only where the ROM sits at
// the project root, as in a developer worktree.
func TestBuildXrefCensusCallersOnROM(t *testing.T) {
	projectRoot := filepath.Join("..", "..", "..")
	romPath := filepath.Join(projectRoot, "ar.sfc")
	if _, err := os.Stat(romPath); err != nil {
		t.Skip("ar.sfc is not at the project root")
	}
	if testing.Short() {
		t.Skip("decodes the whole ROM")
	}
	start, end := XrefQuery{Address: 0x008000, Bits: 24}, XrefQuery{Address: 0x03ffff, Bits: 24}
	report, err := BuildXref(XrefOptions{
		ROMPath: romPath, CFGDir: filepath.Join(projectRoot, "recomp"), Jobs: 8,
		Query: start, QueryEnd: &end, AccessFilter: "control",
	})
	if err != nil {
		t.Fatal(err)
	}
	callers := make(map[uint32][]string)
	for _, reference := range report.References {
		if reference.Mnemonic != "JSR" && reference.Mnemonic != "JSL" {
			continue
		}
		target := reference.Operand & 0xffffff
		if reference.Mnemonic == "JSR" {
			target = reference.PC&0xff0000 | reference.Operand&0xffff
		}
		row := fmt.Sprintf("%02X:%04X M%dX%d", byte(reference.PC>>16), uint16(reference.PC), reference.LiveMX.M, reference.LiveMX.X)
		if reference.InHookedBody {
			row += " hooked"
		}
		callers[target] = append(callers[target], row)
	}
	cases := []struct {
		name   string
		target uint32
		want   []string // rows that must be present
	}{
		{"8519 from A052/A05E", 0x008519, []string{"01:A055 M1X0 hooked", "01:A061 M1X0 hooked"}},
		{"B1C7 from A105", 0x01b1c7, []string{"01:A123 M0X0 hooked"}},
		{"9314 from F621/F6FF", 0x019314, []string{"03:F661 M1X0 hooked", "03:F722 M1X0 hooked", "03:F749 M1X0 hooked"}},
		{"AF47 from FC4C", 0x03af47, []string{"03:FC5E M0X0 hooked"}},
		{"A0F2 all three callers", 0x01a0f2, []string{"01:91DA M1X0 hooked", "01:A1EE M1X0 hooked", "01:A1FD M1X0 hooked"}},
		{"AFA6 only caller", 0x03afa6, []string{"03:A09D M1X0 hooked"}},
		{"ACD9 ordinary caller unchanged", 0x01acd9, []string{"01:816B M1X0"}},
	}
	for _, test := range cases {
		for _, row := range test.want {
			if !slices.Contains(callers[test.target], row) {
				t.Errorf("%s: $%06X callers %v lack %q", test.name, test.target, callers[test.target], row)
			}
		}
	}
	if got := callers[0x01a0f2]; len(got) != 3 {
		t.Errorf("$01:A0F2 callers = %v, want exactly three", got)
	}
	if got := callers[0x03afa6]; len(got) != 1 {
		t.Errorf("$03:AFA6 callers = %v, want exactly one", got)
	}
}
