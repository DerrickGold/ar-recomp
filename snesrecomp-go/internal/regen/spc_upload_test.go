package regen

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestSPCUploadReturnRegeneration(t *testing.T) {
	directory := t.TempDir()
	cfgDir := filepath.Join(directory, "cfg")
	outDir := filepath.Join(directory, "out")
	if err := os.Mkdir(cfgDir, 0700); err != nil {
		t.Fatal(err)
	}
	romPath := filepath.Join(directory, "fixture.sfc")
	if err := os.WriteFile(romPath, make([]byte, 0x18000), 0600); err != nil {
		t.Fatal(err)
	}
	var cfg strings.Builder
	cfg.WriteString("bank = 02\nhle_spc_upload 9964 long\nhle_spc_upload 9A56 short\nhle_spc_upload 9B00\nfunc LegacyUpload 9B00 entry_mx:0,0\n")
	for _, pc := range []uint16{0x9964, 0x9a56} {
		for m := 0; m < 2; m++ {
			for x := 0; x < 2; x++ {
				fmt.Fprintf(&cfg, "func bank_02_%04X %04X entry_mx:%d,%d\n", pc, pc, m, x)
			}
		}
	}
	if err := os.WriteFile(filepath.Join(cfgDir, "bank02.cfg"), []byte(cfg.String()), 0600); err != nil {
		t.Fatal(err)
	}
	if _, err := Run(Options{ROMPath: romPath, ConfigDir: cfgDir, OutputDir: outDir, Jobs: 2}); err != nil {
		t.Fatal(err)
	}
	body, err := os.ReadFile(filepath.Join(outDir, "bank02_v2.c"))
	if err != nil {
		t.Fatal(err)
	}
	source := string(body)
	for _, pc := range []uint16{0x9964, 0x9a56} {
		for m := 0; m < 2; m++ {
			for x := 0; x < 2; x++ {
				fact := fmt.Sprintf("const RecompCompiledEntry _compiled_entry = {0x02%04Xu, %d, %d};", pc, m, x)
				if strings.Count(source, fact) != 1 {
					t.Fatalf("regeneration did not preserve %s", fact)
				}
			}
		}
	}
	for _, bytes := range []int{2, 3} {
		call := fmt.Sprintf("RtlUploadSpcImageFromEntry(cpu, _compiled_entry, %du)", bytes)
		if strings.Count(source, call) != 4 {
			t.Fatalf("wrong number of explicit %d-byte returns", bytes)
		}
	}
	if !strings.Contains(source, "RtlUploadSpcImageFromDp(cpu)") {
		t.Fatal("legacy directive lost its original runtime callback")
	}
}
