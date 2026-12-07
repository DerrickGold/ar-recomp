package codegen

import (
	"bytes"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"testing"
)

func TestCompactRunPoolSharesSitesAndNarrowsOperands(t *testing.T) {
	catalog := NewCompactCatalog()
	makeOp := func(address uint32) CompactRunOp {
		return CompactRunOp{key: "address", body: "cpu->A = _operand0 + _operand1;",
			args: []compactRunArg{{width: 4, value: address}, {width: 2, value: 0}}}
	}
	left, right := uint32(0x8000), uint32(0x8070)
	first := catalog.CompactRun([]CompactRunOp{makeOp(0x12345)}, &left)
	second := catalog.CompactRun([]CompactRunOp{makeOp(0x12345)}, &right)
	third := catalog.CompactRun([]CompactRunOp{makeOp(0x12345)}, nil)
	header, source := catalog.Sources(nil)
	if !strings.Contains(first, "0x008000u") || !strings.Contains(second, "0x008070u") ||
		!strings.Contains(header, "cpu_trace_block((cpu), (pc))") ||
		!strings.Contains(source, "case 1: WatchdogCheck();") ||
		!strings.Contains(source, "uint16 _operand1 = 0;") {
		t.Fatalf("packed entry, watchdog, or zero operand was lost:\n%s\n%s", header, source)
	}
	symbol := regexp.MustCompile(`sr_compact_sequence_[0-9a-f]+`)
	offset := func(call string) int {
		t.Helper()
		expression := regexp.MustCompile(fmt.Sprintf(`#define %s \(sr_compact_run_data \+ (\d+)u\)`, symbol.FindString(call)))
		match := expression.FindStringSubmatch(header)
		if len(match) != 2 {
			t.Fatalf("missing record alias for %s", call)
		}
		value, err := strconv.Atoi(match[1])
		if err != nil {
			t.Fatal(err)
		}
		return value
	}
	if offset(first) != 0 || offset(second) != 0 || offset(third) != 1 {
		t.Fatalf("expected two windows onto the same record: %s", header)
	}
	if !strings.Contains(source, "0x01,0x02,0x45,0x23,0x01,0x00,") ||
		!strings.Contains(source, "sr_compact_read_operand(code, 3);") {
		t.Fatalf("expected a three-byte address operand: %s", source)
	}
}

func TestPoolCompactRunsTreatsRecordsAsBytes(t *testing.T) {
	records := map[string]string{"a": "\x01\x82\xff\x00", "b": "\x82\xff\x00", "c": "\xff\x00", "d": "\x01\x82\xff\x00"}
	pool, offsets := poolCompactRuns(records)
	if !bytes.Equal(pool, []byte(records["a"])) || offsets[records["b"]] != 1 || offsets[records["c"]] != 2 {
		t.Fatalf("unexpected record pool %v, offsets %v", pool, offsets)
	}
}

// Execute the generated macro and decoder together so moving the PC cannot
// accidentally move a guest trace or watchdog call past an instruction effect.
func TestPackedRunNativeTraceOrder(t *testing.T) {
	cc, err := exec.LookPath("cc")
	if err != nil {
		t.Skip("C compiler unavailable")
	}
	catalog := NewCompactCatalog()
	op := CompactRunOp{key: "record", body: "record(_operand0);", args: []compactRunArg{{width: 4, value: 0x12345}}}
	first, second := uint32(0x008000), uint32(0x129AB0)
	left := catalog.CompactRun([]CompactRunOp{op}, &first)
	right := catalog.CompactRun([]CompactRunOp{op}, &second)
	bare := catalog.CompactRun([]CompactRunOp{op}, nil)
	header, support := catalog.Sources(nil)
	dir := t.TempDir()
	write := func(name, data string) {
		t.Helper()
		path := filepath.Join(dir, name)
		if err := os.MkdirAll(filepath.Dir(path), 0700); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(path, []byte(data), 0600); err != nil {
			t.Fatal(err)
		}
	}
	write("snesrecomp/game/cpu.h", `#pragma once
#include <stdint.h>
typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef struct { unsigned unused; } CpuState;
`)
	write("snesrecomp/game/trace.h", `#pragma once
#include "cpu.h"
void cpu_trace_block(CpuState *, uint32);
`)
	write("snesrecomp/game/generated_support.h", `#define NOINLINE
void WatchdogCheck(void);
void record(uint32 value);
`)
	write("compact_v2.h", header)
	write("compact_v2.c", support)
	write("main.c", fmt.Sprintf(`#include <assert.h>
#include "compact_v2.h"
static uint32 events[8];
static unsigned length;
void cpu_trace_block(CpuState *cpu, uint32 pc) { events[length++] = pc; }
void WatchdogCheck(void) { events[length++] = 7; }
void record(uint32 value) { events[length++] = value; }
int main(void) {
    CpuState state = {0};
    CpuState *cpu = &state;
    %s
    %s
    %s
    assert(length == 7);
    assert(events[0] == 0x008000 && events[1] == 7 && events[2] == 0x12345);
    assert(events[3] == 0x129AB0 && events[4] == 7 && events[5] == 0x12345);
    assert(events[6] == 0x12345);
    return 0;
}
`, left, right, bare))
	run := func(binary string, args ...string) {
		t.Helper()
		cmd := exec.CommandContext(t.Context(), binary, args...)
		cmd.Dir = dir
		if output, err := cmd.CombinedOutput(); err != nil {
			t.Fatalf("%s: %v\n%s", binary, err, output)
		}
	}
	run(cc, "-std=c11", "-I.", "compact_v2.c", "main.c", "-o", "packed-test")
	run(filepath.Join(dir, "packed-test"))
}
