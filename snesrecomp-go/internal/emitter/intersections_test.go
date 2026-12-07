package emitter

import (
	"fmt"
	"os/exec"
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/cfg"
	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
)

func intersectionFixture(name string, start uint32, middle, differentiate bool) *FunctionResult {
	key := func(pc uint32) decoder.DecodeKey { return decoder.DecodeKey{PC: pc, M: 1, X: 1} }
	root, first, second, exitA, exitB := key(start), key(0x8100), key(0x8110), key(0x8120), key(0x8130)
	rootTargets := []decoder.DecodeKey{first}
	if middle {
		rootTargets = append(rootTargets, second)
	}
	graph := &cfg.Graph{Entry: root, Blocks: map[decoder.DecodeKey]*cfg.Block{
		root:   {Entry: root, Successors: rootTargets},
		first:  {Entry: first, Successors: []decoder.DecodeKey{second, exitA}},
		second: {Entry: second, Successors: []decoder.DecodeKey{exitB}},
		exitA:  {Entry: exitA},
		exitB:  {Entry: exitB},
	}}
	entry := ""
	if middle {
		entry = "    if (cpu->A & 1u) goto L_8110_M1X1;\n"
	}
	value := 1
	if differentiate {
		value = 3
	}
	source := fmt.Sprintf(`RecompReturn %s(CpuState *cpu) {
  uint16 _entry_s = cpu->S;
  uint8 _hrv = cpu->host_return_valid;
  RecompStackPush("%s");
  L_%04X_M1X1:
%s    goto L_8100_M1X1;
  L_8100_M1X1:
    cpu_write8(cpu, 0, 0x40, 0x01u);
    cpu_write8(cpu, 0, 0x41, 0x02u);
    cpu_write8(cpu, 0, 0x42, 0x03u);
    cpu_write8(cpu, 0, 0x43, 0x04u);
    cpu_write8(cpu, 0, 0x44, 0x05u);
    cpu_write8(cpu, 0, 0x45, 0x06u);
    cpu_write8(cpu, 0, 0x46, 0x07u);
    cpu_write8(cpu, 0, 0x47, 0x08u);
    cpu_write8(cpu, 0, 0x55, 0x25u);
    cpu_write8(cpu, 0, 0x56, 0x26u);
    cpu_write8(cpu, 0, 0x57, 0x27u);
    cpu_write8(cpu, 0, 0x58, 0x28u);
    cpu_write8(cpu, 0, 0x59, 0x29u);
    if (cpu->X == 0) goto L_8120_M1X1;
    goto L_8110_M1X1;
  L_8110_M1X1:
    cpu_write8(cpu, 0, 0x48, 0x08u);
    cpu_write8(cpu, 0, 0x49, 0x09u);
    cpu_write8(cpu, 0, 0x4a, 0x0au);
    cpu_write8(cpu, 0, 0x4b, 0x0bu);
    cpu_write8(cpu, 0, 0x4c, 0x0cu);
    cpu_write8(cpu, 0, 0x4d, 0x0du);
    cpu_write8(cpu, 0, 0x4e, 0x0eu);
    cpu_write8(cpu, 0, 0x4f, 0x0fu);
    cpu_write8(cpu, 0, 0x55, 0x25u);
    cpu_write8(cpu, 0, 0x56, 0x26u);
    cpu_write8(cpu, 0, 0x57, 0x27u);
    cpu_write8(cpu, 0, 0x58, 0x28u);
    cpu_write8(cpu, 0, 0x59, 0x29u);
    if (cpu->A == 5) { RecompStackPop(); return RECOMP_RETURN_SKIP_1; }
    goto L_8130_M1X1;
  L_8120_M1X1:
    cpu_write8(cpu, 0, 0x50, %du);
    RecompStackPop();
    return RECOMP_RETURN_NORMAL;
  L_8130_M1X1:
    cpu_write8(cpu, 0, 0x50, %du);
    RecompStackPop();
    return RECOMP_RETURN_NORMAL;
  RecompStackPop();
  return RECOMP_RETURN_NORMAL;
}
`, name, name, start, entry, value, value+1)
	return &FunctionResult{Source: source, CFG: graph}
}

func TestWholeROMIntersectionPreservesAlternateEntriesAndExits(t *testing.T) {
	a := intersectionFixture("OwnerA_M1X1", 0x8000, true, false)
	b := intersectionFixture("OwnerB_M1X1", 0x8020, false, true)
	units := map[string]string{"a.c": a.Source, "b.c": b.Source}
	header, body, stats := ShareIntersections(units, []*FunctionResult{b, a})
	if stats.Regions != 1 || stats.Owners != 2 || stats.Blocks != 2 {
		t.Fatalf("expected two owners to share a two-block region: %+v", stats)
	}
	for _, edge := range []string{"case 1u: goto L_shared_1;", "return 0x10000u;", "return 0x10001u;"} {
		if !strings.Contains(body, edge) {
			t.Fatalf("shared body lost %q:\n%s", edge, body)
		}
	}
	for _, unit := range []string{units["a.c"], units["b.c"]} {
		if !strings.Contains(unit, "L_8110_M1X1:") || !strings.Contains(unit, "goto L_8120_M1X1;") ||
			!strings.Contains(unit, "goto L_8130_M1X1;") {
			t.Fatalf("exit or alternate entry was removed:\n%s", unit)
		}
	}
	if testing.Short() {
		return
	}
	cmake, err := exec.LookPath("cmake")
	if err != nil {
		t.Skip("native conformance needs CMake")
	}
	originalA := strings.ReplaceAll(a.Source, "OwnerA_M1X1", "InlineA_M1X1")
	originalB := strings.ReplaceAll(b.Source, "OwnerB_M1X1", "InlineB_M1X1")
	runNativeContract(t, cmake, map[string]string{
		"generated.h": header + body + units["a.c"] + units["b.c"] + originalA + originalB,
		"CMakeLists.txt": `cmake_minimum_required(VERSION 3.20)
project(Intersections LANGUAGES C CXX)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(SNESRECOMP_ENABLE_IPO OFF CACHE BOOL "" FORCE)
add_subdirectory("${SNESRECOMP_RUNTIME_ROOT}" runtime)
add_executable(intersections fixture.c)
target_link_libraries(intersections PRIVATE snesrecomp_runtime)
set_property(TARGET intersections PROPERTY LINKER_LANGUAGE CXX)
`,
		"fixture.c": `#include <stdio.h>
#include <string.h>
#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game/runtime.h"
#include "snesrecomp/game/trace.h"
#include "snesrecomp/game/generated_support.h"
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}
const DispatchEntry g_dispatch_table[] = {{0, {NULL}}};
const unsigned g_dispatch_table_count = 0;
#include "generated.h"
typedef RecompReturn (*Entry)(CpuState *);
static void sample(Entry entry, unsigned a, unsigned x, uint8 outcome[20]) {
    CpuState cpu;
    cpu_state_init(&cpu, g_ram);
    cpu.S = 0x1f00;
    cpu.A = a;
    cpu.X = x;
    memset(&g_ram[0x40], 0, 17);
    outcome[0] = (uint8)entry(&cpu);
    outcome[1] = (uint8)g_recomp_stack_top;
    outcome[2] = (uint8)(cpu.S >> 8);
    memcpy(&outcome[3], &g_ram[0x40], 17);
}
int main(void) {
    Entry original[] = {InlineA_M1X1, InlineB_M1X1};
    Entry shared[] = {OwnerA_M1X1, OwnerB_M1X1};
    for (unsigned owner = 0; owner < 2; ++owner)
        for (unsigned a = 0; a < 6; ++a)
            for (unsigned x = 0; x < 2; ++x) {
                uint8 left[20], right[20];
                sample(original[owner], a, x, left);
                sample(shared[owner], a, x, right);
                if (memcmp(left, right, sizeof left)) {
                    fprintf(stderr, "entry/exit mismatch owner=%u A=%u X=%u\n", owner, a, x);
                    return 1;
                }
            }
    puts("intersecting region matches both owners, middle entry, two local exits and native unwind");
    return 0;
}
`,
	}, "intersections")
}

func TestIntersectionFindsAnInstructionInteriorToAnotherOwner(t *testing.T) {
	first := decoder.DecodeKey{PC: 0x8010, M: 1, X: 1}
	middle := decoder.DecodeKey{PC: 0x8012, M: 1, X: 1}
	owners := map[string]*cfg.Graph{
		"first": {Blocks: map[decoder.DecodeKey]*cfg.Block{
			first: {Instructions: []*decoder.DecodedInstruction{{Key: first}, {Key: middle}}},
		}},
		"middle": {Blocks: map[decoder.DecodeKey]*cfg.Block{
			middle: {Instructions: []*decoder.DecodedInstruction{{Key: middle}}},
		}},
	}
	landings := interiorLandings(owners)
	if len(landings) != 1 || landings[0].PC != middle.PC ||
		landings[0].BlockStarts != 1 || landings[0].InsideBlocks != 1 {
		t.Fatalf("expected one exact interior state, got %+v", landings)
	}
}

func TestIntersectionLeavesAnUnmodeledTransferInItsOwner(t *testing.T) {
	a := intersectionFixture("OwnerA_M1X1", 0x8000, true, false)
	b := intersectionFixture("OwnerB_M1X1", 0x8020, false, true)
	head := decoder.DecodeKey{PC: 0x8100, M: 1, X: 1}
	b.CFG.Blocks[head].Successors = b.CFG.Blocks[head].Successors[:1]
	units := map[string]string{"a.c": a.Source, "b.c": b.Source}
	ShareIntersections(units, []*FunctionResult{a, b})
	for _, unit := range units {
		if !strings.Contains(unit, "L_8100_M1X1:\n    cpu_write8") {
			t.Fatalf("shared a block whose native branch lacks a matching decoded edge:\n%s", unit)
		}
	}
}
