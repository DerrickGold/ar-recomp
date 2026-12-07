package regen

import (
	"bytes"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/codegen"
)

func TestCompactModeOutputAndCleanup(t *testing.T) {
	dir := t.TempDir()
	cfg := filepath.Join(dir, "cfg")
	if err := os.Mkdir(cfg, 0700); err != nil {
		t.Fatal(err)
	}
	write := func(path string, data []byte) {
		t.Helper()
		if err := os.WriteFile(path, data, 0600); err != nil {
			t.Fatal(err)
		}
	}
	rom := filepath.Join(dir, "test.sfc")
	write(filepath.Join(cfg, "bank00.cfg"), []byte("bank = 00\nfunc Entry 8000 entry_mx:1,1\n"))
	data := make([]byte, 0x8000)
	copy(data, []byte{0xa5, 0x12, 0x69, 0x14, 0x85, 0x16, 0x60})
	write(rom, data)
	options := Options{ROMPath: rom, ConfigDir: cfg, OutputDir: filepath.Join(dir, "out"), AllowStubs: true, Jobs: 1}
	run := func() {
		t.Helper()
		if _, err := Run(options); err != nil {
			t.Fatal(err)
		}
	}
	read := func(name string) []byte {
		t.Helper()
		src, err := os.ReadFile(filepath.Join(options.OutputDir, name))
		if err != nil {
			t.Fatal(err)
		}
		return src
	}
	run()
	plain := read("bank00_v2.c")
	dispatch := read("dispatch_v2.c")
	options.CompactCode = true
	run()
	compact := read("bank00_v2.c")
	if !strings.Contains(string(compact), `#include "compact_v2.h"`) ||
		!strings.Contains(string(compact), "sr_function_enter") ||
		!strings.Contains(string(compact), "sr_compact_op_") ||
		!strings.Contains(string(compact), "sr_compact_decimal_") {
		t.Fatalf("compact policy did not enable entry and opcode sharing:\n%s", compact)
	}
	if !bytes.Equal(dispatch, read("dispatch_v2.c")) {
		t.Fatal("compact mode changed the registry")
	}
	header, support := read(codegen.CompactHeader), read(codegen.CompactSource)
	options.Jobs = 4
	run()
	if !bytes.Equal(header, read(codegen.CompactHeader)) || !bytes.Equal(support, read(codegen.CompactSource)) {
		t.Fatal("compact helper emission depends on worker ordering")
	}
	// A profile is a size policy, not a reachability filter. The selected
	// entry keeps its native block and the unlisted body uses a record.
	write(filepath.Join(cfg, "bank00.cfg"), []byte("bank = 00\nfunc Entry 8000 entry_mx:1,1\nfunc ColdRoutine 8010 entry_mx:1,1\n"))
	copy(data[0x10:], []byte{0xa9, 0xa5, 0x18, 0xa2, 0x3f, 0x60})
	write(rom, data)
	run()
	dispatchWithCold := read("dispatch_v2.c")
	withoutProfile := read("bank00_v2.c")
	if bytes.Contains(withoutProfile, []byte("sr_compact_run_block")) {
		t.Fatal("compact mode without a profile enabled record dispatch")
	}
	profile := filepath.Join(cfg, "compact-hot-pcs.txt")
	write(profile, []byte("# Main-loop replay\n008000\n"))
	run()
	profiled := read("bank00_v2.c")
	if !bytes.Contains(profiled, []byte("cpu_trace_block(cpu, 0x008000)")) ||
		!bytes.Contains(profiled, []byte("sr_compact_run_block(cpu, sr_compact_sequence_")) ||
		!bytes.Contains(profiled, []byte(", 0x008010u);")) ||
		bytes.Contains(profiled, []byte("cpu_trace_block(cpu, 0x008010)")) {
		t.Fatalf("expected native hot block and packed cold block:\n%s", profiled)
	}
	packed := read(codegen.CompactSource)
	if !bytes.Contains(packed, []byte("const uint8 sr_compact_run_data[7]")) ||
		!bytes.Contains(packed, []byte("0xa5,")) ||
		!bytes.Contains(packed, []byte("0x3f,")) ||
		!bytes.Contains(packed, []byte("case 1: WatchdogCheck();")) {
		t.Fatalf("packed block lost its operands or watchdog record:\n%s", packed)
	}
	if !bytes.Equal(dispatchWithCold, read("dispatch_v2.c")) {
		t.Fatal("profiled compact mode changed the registry")
	}
	profiledHeader := read(codegen.CompactHeader)
	options.Jobs = 1
	run()
	if !bytes.Equal(profiledHeader, read(codegen.CompactHeader)) ||
		!bytes.Equal(packed, read(codegen.CompactSource)) {
		t.Fatal("packed emission depends on worker ordering")
	}
	write(profile, []byte("1000000\n"))
	if _, err := Run(options); err == nil || !strings.Contains(err.Error(), "six-digit hexadecimal guest block PC") {
		t.Fatalf("malformed profile: %v", err)
	}
	if err := os.Remove(profile); err != nil {
		t.Fatal(err)
	}
	write(filepath.Join(cfg, "bank00.cfg"), []byte("bank = 00\nfunc Entry 8000 entry_mx:1,1\n"))
	clear(data[0x10:0x16])
	write(rom, data)

	options.CompactCode = false
	options.OnlyBanks = map[byte]struct{}{0: {}}
	if _, err := Run(options); err == nil || !strings.Contains(err.Error(), "requires full regeneration") {
		t.Fatalf("partial regen over compact output: %v", err)
	}
	options.OnlyBanks = nil
	run()
	if !bytes.Equal(plain, read("bank00_v2.c")) {
		t.Fatal("opting out changed ordinary generation")
	}
	for _, name := range []string{codegen.CompactHeader, codegen.CompactSource} {
		if _, err := os.Stat(filepath.Join(options.OutputDir, name)); !os.IsNotExist(err) {
			t.Fatalf("stale helper %s: %v", name, err)
		}
	}
	options.CompactCode = true
	options.OnlyBanks = map[byte]struct{}{0: {}}
	if _, err := Run(options); err == nil || !strings.Contains(err.Error(), "requires full regeneration") {
		t.Fatalf("partial compact regen: %v", err)
	}
}
