package emitter

import (
	"os/exec"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/config"
	"github.com/DerrickGold/snesrecomp-go/internal/rom"
)

// Run the generated wrapper, not a direct hook call. Compiled facts must remain
// constant when live widths and debug names differ; rejection retains native RTS.
func TestSourceAwareHookNative(t *testing.T) {
	if testing.Short() {
		t.Skip("native conformance")
	}
	cmake, err := exec.LookPath("cmake")
	if err != nil {
		t.Skip("needs CMake")
	}
	image := make(rom.Image, 0x8000)
	copy(image, []byte{0xa9, 0x34, 0x12, 0x60})
	result, err := EmitFunction(image, 0, 0x8000, 0, 1, FunctionOptions{
		Name: "UnrelatedDiagnostic",
		HLEFunctionIf: config.HLEFunctionIf{
			Function: "Hook", Predicate: "Admit", SourceAware: true,
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	copy(image[0x20:], []byte{0x60})
	for m := uint8(0); m < 2; m++ {
		for x := uint8(0); x < 2; x++ {
			footer, err := EmitFunction(image, 0, 0x8020, m, x, FunctionOptions{Name: "PhysicalFooter"})
			if err != nil {
				t.Fatal(err)
			}
			result.Source += "\n" + footer.Source
		}
	}
	runNativeContract(t, cmake, map[string]string{
		"generated.c": result.Source,
		"CMakeLists.txt": `cmake_minimum_required(VERSION 3.20)
project(SourceHook LANGUAGES C CXX)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(SNESRECOMP_ENABLE_IPO OFF CACHE BOOL "" FORCE)
add_subdirectory("${SNESRECOMP_RUNTIME_ROOT}" runtime)
add_executable(source_hook fixture.c)
target_link_libraries(source_hook PRIVATE snesrecomp_runtime)
set_property(TARGET source_hook PROPERTY LINKER_LANGUAGE CXX)
`,
		"fixture.c": `#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "snesrecomp/game/cpu.h"
#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game/runtime.h"
#include "snesrecomp/game/generated_support.h"
#include "snesrecomp/game/trace.h"
#include "generated.c"

#define REQUIRE(condition) do { \
  if (!(condition)) { \
    fprintf(stderr, "contract line %d\n", __LINE__); \
    abort(); \
  } \
} while (0)

enum {
  kHookEntry = 0x8000,
  kNativeReturnEntry = 0x8020,
  kEntryStack = 0x1ffd,
  kCompletedStack = 0x1fff,
  kCallerReturn = 0x1234,
  kOriginalLoad = 0x1234,
  kHandledValue = 0x5678,
};

void RtlApuLock(void) {}
void RtlApuUnlock(void) {}

const DispatchEntry g_dispatch_table[] = {
  {kHookEntry, {NULL, UnrelatedDiagnostic_M0X1, NULL, NULL}},
  {kNativeReturnEntry,
   {PhysicalFooter_M0X0, PhysicalFooter_M0X1, PhysicalFooter_M1X0, PhysicalFooter_M1X1}},
};
const unsigned g_dispatch_table_count =
    sizeof(g_dispatch_table) / sizeof(g_dispatch_table[0]);

static bool s_enabled;
static unsigned s_predicate_calls, s_handler_calls;

static void CheckSource(RecompCompiledEntry source) {
  REQUIRE(source.entry_pc24 == kHookEntry);
  REQUIRE(source.compiled_m == 0 && source.compiled_x == 1);
}

bool Admit(CpuState *cpu, RecompCompiledEntry source) {
  CheckSource(source);
  ++s_predicate_calls;
  REQUIRE(g_recomp_stack_top == 1 && g_cpu_entry_s[0] == cpu->S);
  return s_enabled;
}

RecompReturn Hook(CpuState *cpu, RecompCompiledEntry source) {
  CheckSource(source);
  ++s_handler_calls;
  REQUIRE(cpu->m_flag == 1 && cpu->x_flag == 0);
  cpu->A = kHandledValue;
  REQUIRE(cpu_hle_tailcall_request(kNativeReturnEntry, source.entry_pc24));
  return RECOMP_RETURN_TAILCALL;
}

int main(void) {
  for (unsigned enabled = 0; enabled < 2; ++enabled) {
    CpuState cpu;
    cpu_state_init(&cpu, g_ram);
    memset(g_ram, 0, 0x100);
    cpu.emulation = 0;
    cpu.P = enabled ? CPU_P_M : CPU_P_X;
    cpu_p_to_mirrors(&cpu);
    cpu.S = kEntryStack;
    cpu.host_return_valid = 1;
    cpu_write16(&cpu, 0, kEntryStack + 1, kCallerReturn);
    s_enabled = enabled;
    s_predicate_calls = 0;
    s_handler_calls = 0;
    WatchdogFrameStart();

    REQUIRE(UnrelatedDiagnostic_M0X1(&cpu) == RECOMP_RETURN_NORMAL);
    REQUIRE(s_predicate_calls == 1 && s_handler_calls == enabled);
    REQUIRE(cpu.A == (enabled ? kHandledValue : kOriginalLoad));
    REQUIRE(cpu.S == kCompletedStack);
    REQUIRE(!g_recomp_stack_top && !g_cpu_return_scope && !g_cpu_owned_unwind_scope);
  }
  puts("compiled source identity/live widths and rejected native fallback: PASS");
  return 0;
}
`,
	}, "source_hook")
}
