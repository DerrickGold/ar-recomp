package emitter

import (
	"os/exec"
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/config"
	"github.com/DerrickGold/snesrecomp-go/internal/rom"
)

func TestShareReturnBlocks(t *testing.T) {
	image := make(rom.Image, 0x8000)
	// INX observes the incoming width. REP and BRA lead to the same tail.
	copy(image, []byte{0xe8, 0xc2, 0x10, 0x80, 0x00, 0xa9, 0x37, 0x85, 0x40, 0x60})
	entries := []config.Entry{
		{Name: "SharedTail", Start: 0x8000, EntryMX: config.MX{M: 1, X: 0}},
		{Name: "SharedTail", Start: 0x8000, EntryMX: config.MX{M: 1, X: 1}},
	}
	emit := func(x uint8) *FunctionResult {
		t.Helper()
		result, err := EmitFunction(image, 0, 0x8000, 1, x, FunctionOptions{
			Name: "SharedTail", ShareReturnBlocks: true, OutlineFunctionEntry: true,
		})
		if err != nil {
			t.Fatal(err)
		}
		return result
	}
	compose := func(results []*FunctionResult) string {
		t.Helper()
		source, err := ComposeBank(0, entries, results, "")
		if err != nil {
			t.Fatal(err)
		}
		return source
	}
	results := []*FunctionResult{emit(0), emit(1)}
	index := IndexReturnBlocks(results)
	shared := index.Share(compose(results))
	for _, fragment := range []string{
		"L_8000_M1X0:", "L_8000_M1X1:", "L_8005_M1X0:",
		"sr_function_enter(cpu, \"SharedTail_M1X0\", 0x01008000u, 0u);",
		"sr_function_enter(cpu, \"SharedTail_M1X1\", 0x03008000u, 0u);",
		"cpu, _entry_s, _hrv, \"SharedTail_M1X0\");",
		"cpu, _entry_s, _hrv, \"SharedTail_M1X1\");",
	} {
		if !strings.Contains(shared, fragment) {
			t.Fatalf("missing %q:\n%s", fragment, shared)
		}
	}
	if strings.Count(shared, "static NOINLINE RecompReturn sr_shared_return_") != 1 ||
		strings.Count(shared, "return sr_return_native(") != 1 {
		t.Fatal(shared)
	}
	if index.Share(results[0].Source) != results[0].Source {
		t.Fatal("a unit with one copy did not remain standalone")
	}
	image[6] = 0x38
	different := []*FunctionResult{results[0], emit(1)}
	bank := compose(different)
	if IndexReturnBlocks(different).Share(bank) != bank {
		t.Fatal("different operands were merged")
	}
}

func TestOutlinedEntryNative(t *testing.T) {
	cmake, err := exec.LookPath("cmake")
	if err != nil || testing.Short() {
		t.Skip("native conformance requires CMake")
	}
	runNativeContract(t, cmake, map[string]string{
		"CMakeLists.txt": `cmake_minimum_required(VERSION 3.20)
project(OutlinedEntry LANGUAGES C CXX)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(SNESRECOMP_ENABLE_IPO OFF CACHE BOOL "" FORCE)
add_subdirectory("${SNESRECOMP_RUNTIME_ROOT}" runtime)
add_executable(entry fixture.c)
target_link_libraries(entry PRIVATE snesrecomp_runtime)
set_property(TARGET entry PROPERTY LINKER_LANGUAGE CXX)
`,
		"fixture.c": `#include <string.h>
#include "snesrecomp/game/cpu.h"
#include "snesrecomp/game/generated_support.h"

void RtlApuLock(void) {}
void RtlApuUnlock(void) {}
const DispatchEntry g_dispatch_table[] = {{0}};
const unsigned g_dispatch_table_count = 0;
int main(void) {
    CpuState cpu = {0};
    cpu.S = 3;
    uint32 entry = sr_function_enter(&cpu, "offset", 0x03008000, 65532);
    if ((uint16)entry != 0xffff || g_cpu_entry_s[0] != 0xffff) return 1;
    RecompStackPop();
    cpu_tailcall_inherit_return_context(0x1234, 1);
    entry = sr_function_enter(&cpu, "inherit", 0x03008000, 65532);
    if (entry != 0x00011234 || cpu.host_return_valid != 1 ||
        g_cpu_entry_s[0] != 0x1234 || g_cpu_entry_hrv[0] != 1 ||
        strcmp(g_last_recomp_func, "inherit") != 0) return 2;
    RecompStackPop();
    return g_recomp_stack_top != 0;
}
`,
	}, "entry")
}
