package regen

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestCompactShippingProfileRequiresCompactOptIn(t *testing.T) {
	configDir := t.TempDir()
	romPath := filepath.Join(t.TempDir(), "test.sfc")
	rom := make([]byte, 0x8000)
	copy(rom, []byte{0xaf, 0x00, 0x30, 0x7e, 0x60}) // LDA $7E3000, RTS.
	for path, data := range map[string][]byte{
		romPath:                                []byte(rom),
		filepath.Join(configDir, "bank00.cfg"): []byte("bank = 00\nfunc Start 8000 entry_mx:1,1\n"),
		filepath.Join(configDir, "compact-code.json"): []byte("\"shipping\"\n"),
	} {
		if err := os.WriteFile(path, data, 0o600); err != nil {
			t.Fatal(err)
		}
	}
	for _, compact := range []bool{false, true} {
		outputDir := t.TempDir()
		report, err := Run(Options{ROMPath: romPath, ConfigDir: configDir, OutputDir: outputDir, CompactCode: compact, AllowStubs: true})
		if err != nil {
			t.Fatal(err)
		}
		if report.FinalEntries != 1 {
			t.Fatalf("compact=%t: registry has %d entries, want one", compact, report.FinalEntries)
		}
		files, err := filepath.Glob(filepath.Join(outputDir, "*.c"))
		if err != nil {
			t.Fatal(err)
		}
		var generated strings.Builder
		for _, file := range files {
			source, err := os.ReadFile(file)
			if err != nil {
				t.Fatal(err)
			}
			generated.Write(source)
		}
		for _, token := range []string{"SNESRECOMP_COMPACT_SHIPPING", "sr_read_wram8", "sr_function_enter_unnamed"} {
			if got := strings.Contains(generated.String(), token); got != compact {
				t.Errorf("compact=%t: contains %q = %t", compact, token, got)
			}
		}
	}
}
