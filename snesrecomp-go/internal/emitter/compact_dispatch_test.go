package emitter

import (
	"fmt"
	"os/exec"
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/codegen"
	"github.com/DerrickGold/snesrecomp-go/internal/cpu65816"
	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
)

func TestSharedIndexedDispatchPreservesOwnerContract(t *testing.T) {
	ctx := codegen.NewContext()
	ctx.Compact = codegen.NewCompactCatalog()
	ctx.Names[0x028000] = "First"
	ctx.Names[0x038100] = "Second"
	// M0X1 for First resolves through an existing equivalence. Second uses
	// the live flags unchanged.
	ctx.ValidVariants[0x028000] = map[[2]uint8]struct{}{
		{0, 0}: {}, {1, 0}: {}, {1, 1}: {},
	}
	ctx.ProvenEquivalent[0x028000] = map[[2]uint8]map[[2]uint8]struct{}{
		{0, 1}: {{1, 1}: {}},
	}
	call := cpu65816.Instruction{
		Address: 0x01800a, Opcode: 0xfc, Mnemonic: "JSR", Mode: cpu65816.INDIRX,
		DispatchEntries: []uint32{0x028000, 0, 0x038100}, DispatchIndexReg: "X", DispatchKind: "short",
	}
	long := call
	long.DispatchKind = "long"
	tail := call
	tail.Opcode, tail.Mnemonic = 0x7c, "JMP"
	resume := uint16(0x8110)
	pushed := tail
	pushed.DispatchReturn = &resume
	pushed.X = 1
	pushed.DispatchIndexReg = "Y"
	pushed.DispatchTableBase = []uint16{0x9000, 0x9008}
	cases := []struct {
		name  string
		site  cpu65816.Instruction
		label string
		local map[decoder.DecodeKey]struct{}
	}{
		{"Call", call, "", nil},
		{"Long", long, "", nil},
		{"Tail", tail, "", nil},
		{"Pushed", pushed, "L_8110_M0X1: ;", map[decoder.DecodeKey]struct{}{{PC: 0x018110, X: 1}: {}}},
	}
	var functions strings.Builder
	for _, kind := range cases {
		for _, shared := range []bool{false, true} {
			ctx.ShareResolvedDispatch = shared
			prefix := "Inline"
			if shared {
				prefix = "Shared"
			}
			// Through the block pass, as in a generated function: it is what
			// retires the activation before a bare return, so a result the
			// dispatch passes up must leave the same activation depth either way.
			lines := emitBlockStatements(decoder.DecodeKey{PC: kind.site.Address}, emitIndirectDispatch(ctx, &kind.site, kind.local))
			code := strings.Join(lines, "\n")
			if shared && (strings.Contains(code, "switch (_idx)") || !strings.Contains(code, "sr_compact_dispatch_indexed")) {
				t.Fatalf("%s did not use shared dispatch:\n%s", kind.name, code)
			}
			fmt.Fprintf(&functions, `
RecompReturn %s%s(CpuState *cpu) {
  uint16 _entry_s = cpu->S;
  uint8 _hrv = cpu->host_return_valid;
  RecompStackPush("fixture");
  %s
  %s
  g_ram[0x10] += 1;
  RecompStackPop();
  return RECOMP_RETURN_NORMAL;
}
`, prefix, kind.name, code, kind.label)
		}
	}
	// A second owner with the same instruction must reuse its record.
	_ = emitIndirectDispatch(ctx, &call, nil)
	header, support := ctx.Compact.Sources(nil)
	if count := strings.Count(header, "extern const SrCompactDispatchSite "); count != len(cases) {
		t.Fatalf("owners with the same instruction must share the table, got %d", count)
	}
	if got := len(ctx.Demands); got != 8 {
		t.Fatalf("expected all width demands across the two targets, got %d", got)
	}
	if testing.Short() {
		return
	}
	cmake, err := exec.LookPath("cmake")
	if err != nil {
		t.Skip("native conformance needs CMake")
	}
	runNativeContract(t, cmake, map[string]string{
		"compact_v2.h": header, "compact_v2.c": support,
		"generated.h": functions.String(),
		"CMakeLists.txt": `cmake_minimum_required(VERSION 3.20)
project(SharedDispatch LANGUAGES C CXX)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(SNESRECOMP_ENABLE_IPO OFF CACHE BOOL "" FORCE)
add_subdirectory("${SNESRECOMP_RUNTIME_ROOT}" runtime)
add_executable(shared_dispatch fixture.c compact_v2.c)
target_link_libraries(shared_dispatch PRIVATE snesrecomp_runtime)
set_property(TARGET shared_dispatch PROPERTY LINKER_LANGUAGE CXX)
`,
		"fixture.c": `#include <stdio.h>
#include <string.h>
#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game/runtime.h"
#include "snesrecomp/game/trace.h"
#include "snesrecomp/game/generated_support.h"
#include "compact_v2.h"
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}
const DispatchEntry g_dispatch_table[] = {{0,{NULL}}};
const unsigned g_dispatch_table_count = 0;
static const uint8 rom[0x10000] = {0};
static RecompReturn callback_result;
static unsigned callback_seen, callback_mode, callback_pb, inherited_s, inherited_hrv;

static RecompReturn callback(CpuState *cpu, unsigned mode) {
    uint16 entry_s;
    uint8 hrv;
    if (cpu_take_tailcall_return_context(&entry_s, &hrv)) {
        inherited_s = entry_s;
        inherited_hrv = hrv;
    }
    callback_seen++;
    callback_mode = mode;
    callback_pb = cpu->PB;
    return callback_result;
}
RecompReturn First_M0X0(CpuState *cpu) { return callback(cpu, 0); }
RecompReturn First_M1X0(CpuState *cpu) { return callback(cpu, 2); }
RecompReturn First_M1X1(CpuState *cpu) { return callback(cpu, 3); }
RecompReturn Second_M0X0(CpuState *cpu) { return callback(cpu, 4); }
RecompReturn Second_M0X1(CpuState *cpu) { return callback(cpu, 5); }
RecompReturn Second_M1X0(CpuState *cpu) { return callback(cpu, 6); }
RecompReturn Second_M1X1(CpuState *cpu) { return callback(cpu, 7); }
#include "generated.h"

static void sample(SrCompactCallee owner, unsigned width, unsigned index, int use_y, unsigned out[14]) {
    CpuState cpu;
    memset(g_ram, 0, 0x2000);
    cpu_state_init(&cpu, g_ram);
    cpu.emulation = 0;
    cpu.P = ((width & 2) ? 0x20 : 0) | ((width & 1) ? 0x10 : 0);
    cpu_p_to_mirrors(&cpu);
    cpu.S = 0x1ff9;
    cpu.PB = 0x81;
    cpu.X = use_y ? 12 : index;
    cpu.Y = use_y ? index : 12;
    cpu.host_return_valid = 1;
    while (g_recomp_stack_top) RecompStackPop();
    cpu_take_tailcall_return_context(NULL, NULL);
    callback_seen = callback_mode = callback_pb = inherited_s = inherited_hrv = 0;
    WatchdogFrameStart();
    out[0] = owner(&cpu);
    out[1] = cpu.S;
    out[2] = cpu.PB;
    out[3] = cpu.host_return_valid;
    out[4] = g_recomp_stack_top;
    out[5] = callback_seen;
    out[6] = callback_mode;
    out[7] = callback_pb;
    out[8] = inherited_s;
    out[9] = inherited_hrv;
    out[10] = g_ram[0x10];
    out[11] = g_ram[0x1ff9];
    out[12] = g_ram[0x1ff8];
    out[13] = cpu_take_tailcall_return_context(NULL, NULL);
}
int main(void) {
    g_rom = rom;
    SrCompactCallee old[] = {InlineCall, InlineLong, InlineTail, InlinePushed};
    SrCompactCallee shared[] = {SharedCall, SharedLong, SharedTail, SharedPushed};
    RecompReturn results[] = {RECOMP_RETURN_NORMAL, RECOMP_RETURN_SKIP_1, RECOMP_RETURN_SKIP_2,
        RECOMP_RETURN_TAILCALL, RECOMP_RETURN_PARKED_WAIT, RECOMP_RETURN_OWNED_UNWIND};
    for (unsigned k = 0; k < sizeof old / sizeof old[0]; ++k)
        for (unsigned width = 0; width < 4; ++width)
            for (unsigned index = 0; index < 10; ++index)
                for (unsigned r = 0; r < sizeof results / sizeof results[0]; ++r) {
                    unsigned a[14], b[14];
                    callback_result = results[r];
                    sample(old[k], width, index, k == 3, a);
                    sample(shared[k], width, index, k == 3, b);
                    if (memcmp(a, b, sizeof a)) {
                        fprintf(stderr, "dispatch difference: kind=%u width=%u index=%u return=%u\n", k,width,index,r);
                        return 1;
                    }
                }
    puts("closed indexed dispatch matches inline calls, tails, PHY returns, null and OOB slots, live widths and unwind results");
    return 0;
}
`,
	}, "shared_dispatch")
}

func TestSharedIndexedDispatchKeepsOtherTransferPaths(t *testing.T) {
	ctx := codegen.NewContext()
	ctx.Compact = codegen.NewCompactCatalog()
	ctx.ShareResolvedDispatch = true
	indexed := cpu65816.Instruction{
		Address: 0x018000, Mnemonic: "JMP", Mode: cpu65816.INDIRX,
		DispatchEntries: []uint32{0x028000}, DispatchIndexReg: "X", DispatchKind: "short",
	}
	open, terminal, absolute := indexed, indexed, indexed
	open.DispatchOpen = true
	terminal.DispatchTerminal = true
	absolute.Mode, absolute.DispatchTableBase = cpu65816.INDIR, []uint16{0x9000}
	for _, site := range []cpu65816.Instruction{open, terminal, absolute} {
		if lines := emitSharedIndexedDispatch(ctx, &site, nil, 0, 0); lines != nil {
			t.Fatalf("unexpected shared path for %+v", site)
		}
	}
	ctx.ShareResolvedDispatch = false
	if lines := emitSharedIndexedDispatch(ctx, &indexed, nil, 0, 0); lines != nil {
		t.Fatal("sharing must be opt-in")
	}
}
