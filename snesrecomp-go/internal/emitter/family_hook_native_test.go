package emitter

import (
	"context"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strings"
	"testing"
	"time"

	"github.com/DerrickGold/snesrecomp-go/internal/config"
	"github.com/DerrickGold/snesrecomp-go/internal/rom"
)

// A native family's shim must leave exactly the state today's admitted path
// leaves. One fixture is compiled three ways: the plain (non-family) emission,
// the family emission with its macro unset, and with it set. The plain and
// macro-unset builds must print identical transcripts for an admitting and a
// declining predicate; the macro-set build must run each hook once for every
// wrapper whatever the predicate says, never call the predicate, and finish
// every call in the admitted path's state. The outer entry's hook runs the
// inner entry's hook inside its own activation (a bounded draw around a step).
// The tail entry's hook queues a paired tail to a plain routine and returns
// RECOMP_RETURN_TAILCALL, so only cpu_finish_hle_return's driver completes it.
func TestNativeFamilyShimMatchesAdmittedPath(t *testing.T) {
	if testing.Short() {
		t.Skip("native conformance")
	}
	cmake, err := exec.LookPath("cmake")
	if err != nil {
		t.Skip("needs CMake")
	}
	image := make(rom.Image, 0x8000)
	copy(image, []byte{0x20, 0x10, 0x80, 0x60})  // Outer: JSR Inner; RTS
	copy(image[0x10:], []byte{0xa5, 0x00, 0x60}) // Inner: LDA $00; RTS
	copy(image[0x20:], []byte{0xa5, 0x02, 0x60}) // Tail: LDA $02; RTS
	copy(image[0x30:], []byte{0xa5, 0x04, 0x60}) // TailTarget (no hook): LDA $04; RTS
	emit := func(family string) string {
		var source strings.Builder
		// Inner first: the outer body's JSR names the inner wrappers.
		for _, entry := range []struct {
			pc              uint16
			hook, predicate string
		}{{0x8010, "HookInner", "AdmitInner"}, {0x8000, "HookOuter", "AdmitOuter"},
			{0x8020, "HookTail", "AdmitTail"}, {0x8030, "", ""}} {
			for m := uint8(0); m < 2; m++ {
				for x := uint8(0); x < 2; x++ {
					options := FunctionOptions{}
					if entry.hook != "" {
						options.HLEFunctionIf = config.HLEFunctionIf{
							Function: entry.hook, Predicate: entry.predicate, SourceAware: true, Family: family,
						}
					}
					result, err := EmitFunction(image, 0, entry.pc, m, x, options)
					if err != nil {
						t.Fatal(err)
					}
					source.WriteString(result.Source + "\n")
				}
			}
		}
		return source.String()
	}
	plain, family := emit(""), emit("pilot")
	if strings.Contains(plain, "#if") || strings.Count(family, "#if SNESRECOMP_NATIVE_FAMILY_PILOT\n") != 12 {
		t.Fatal("fixture emissions do not have the expected family split")
	}
	outputs := buildAndRunNativeTargets(t, cmake, map[string]string{
		"generated_plain.c":  plain,
		"generated_family.c": family,
		"CMakeLists.txt": `cmake_minimum_required(VERSION 3.20)
project(FamilyHook LANGUAGES C CXX)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(SNESRECOMP_ENABLE_IPO OFF CACHE BOOL "" FORCE)
add_subdirectory("${SNESRECOMP_RUNTIME_ROOT}" runtime)
foreach(variant plain family_off family_on)
  add_executable(family_${variant} fixture.c)
  target_link_libraries(family_${variant} PRIVATE snesrecomp_runtime)
  set_property(TARGET family_${variant} PROPERTY LINKER_LANGUAGE CXX)
endforeach()
target_compile_definitions(family_plain PRIVATE GENERATED_SOURCE="generated_plain.c")
target_compile_definitions(family_family_off PRIVATE GENERATED_SOURCE="generated_family.c"
  SNESRECOMP_NATIVE_FAMILY_PILOT=0)
target_compile_definitions(family_family_on PRIVATE GENERATED_SOURCE="generated_family.c"
  SNESRECOMP_NATIVE_FAMILY_PILOT=1)
`,
		"fixture.c": familyHookFixture,
	}, []string{"family_plain", "family_family_off", "family_family_on"})

	plainLines, offLines, onLines := outputs["family_plain"], outputs["family_family_off"], outputs["family_family_on"]
	if len(plainLines) != 24 || strings.Join(plainLines, "\n") != strings.Join(offLines, "\n") {
		t.Fatalf("macro-unset family build differs from the plain emission:\nplain:\n%s\nfamily=0:\n%s",
			strings.Join(plainLines, "\n"), strings.Join(offLines, "\n"))
	}
	// Each shim line, with the predicate's answer and call count removed,
	// must equal the plain build's admitted line for the same wrapper.
	admitted := make(map[string]string)
	for _, line := range plainLines {
		if strings.HasPrefix(line, "admit=1 ") {
			key, state := splitTranscript(t, line)
			admitted[key] = state
		}
	}
	if len(onLines) != 24 {
		t.Fatalf("family=1 transcript has %d lines:\n%s", len(onLines), strings.Join(onLines, "\n"))
	}
	for _, line := range onLines {
		key, state := splitTranscript(t, line)
		if want, found := admitted[key]; !found || state != want {
			t.Fatalf("shim state %q for %s, admitted path %q", state, key, want)
		}
	}
}

// splitTranscript separates "admit=N entry=E w=W predicate=P | state" into
// the wrapper key "entry=E w=W" and the state after the bar.
func splitTranscript(t *testing.T, line string) (string, string) {
	t.Helper()
	head, state, found := strings.Cut(line, " | ")
	fields := strings.Fields(head)
	if !found || len(fields) != 4 {
		t.Fatalf("malformed transcript line %q", line)
	}
	return fields[1] + " " + fields[2], state
}

// buildAndRunNativeTargets builds one CMake project and returns each target's
// stdout lines that start with "admit=", in order.
func buildAndRunNativeTargets(t *testing.T, cmake string, files map[string]string, targets []string) map[string][]string {
	t.Helper()
	dir := t.TempDir()
	runtimeRoot, err := filepath.Abs("../../runtime")
	if err != nil {
		t.Fatal(err)
	}
	for name, contents := range files {
		if err := os.WriteFile(filepath.Join(dir, name), []byte(contents), 0600); err != nil {
			t.Fatal(err)
		}
	}
	build := filepath.Join(dir, "build")
	deadline, cancel := context.WithTimeout(context.Background(), 3*time.Minute)
	defer cancel()
	commands := [][]string{
		{"-S", dir, "-B", build, "-DCMAKE_BUILD_TYPE=Release", "-DSNESRECOMP_RUNTIME_ROOT=" + filepath.ToSlash(runtimeRoot)},
		append([]string{"--build", build, "--config", "Release", "--parallel", "2", "--target"}, targets...),
	}
	for _, args := range commands {
		if out, err := exec.CommandContext(deadline, cmake, args...).CombinedOutput(); err != nil {
			t.Fatalf("native fixture build: %v\n%s", err, out)
		}
	}
	outputs := make(map[string][]string, len(targets))
	for _, target := range targets {
		binary := ""
		for _, candidate := range []string{target, target + ".exe", "Release/" + target + ".exe"} {
			path := filepath.Join(build, filepath.FromSlash(candidate))
			if _, err := os.Stat(path); err == nil {
				binary = path
				break
			}
		}
		if binary == "" {
			t.Fatalf("native fixture executable %s not found", target)
		}
		out, err := exec.CommandContext(deadline, binary).CombinedOutput()
		if err != nil {
			t.Fatalf("native fixture %s: %v\n%s", target, err, out)
		}
		t.Logf("%s:\n%s", target, out)
		var lines []string
		for _, line := range strings.Split(string(out), "\n") {
			if strings.HasPrefix(line, "admit=") {
				lines = append(lines, line)
			}
		}
		sort.Strings(lines)
		outputs[target] = lines
	}
	return outputs
}

const familyHookFixture = `#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "snesrecomp/game/cpu.h"
#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game/runtime.h"
#include "snesrecomp/game/generated_support.h"
#include "snesrecomp/game/trace.h"
#include GENERATED_SOURCE

#ifndef SNESRECOMP_NATIVE_FAMILY_PILOT
#define SNESRECOMP_NATIVE_FAMILY_PILOT 0
#endif

#define REQUIRE(condition) do { \
  if (!(condition)) { \
    fprintf(stderr, "contract line %d\n", __LINE__); \
    abort(); \
  } \
} while (0)

enum {
  kOuterEntry = 0x8000,
  kInnerEntry = 0x8010,
  kEntryStack = 0x1ffd,
  kCompletedStack = 0x1fff,
  kCallerReturn = 0x1234,
  kInnerReturn = 0x8002,
  kTailEntry = 0x8020,
  kTailTarget = 0x8030,
  kNativeLoad = 0x2468,
  kTailLoad = 0x3579,
  kHandledValue = 0x5678,
};

void RtlApuLock(void) {}
void RtlApuUnlock(void) {}

typedef RecompReturn (*Wrapper)(CpuState *cpu);
static const Wrapper kOuter[4] = {bank_00_8000_M0X0, bank_00_8000_M0X1, bank_00_8000_M1X0,
                                  bank_00_8000_M1X1};
static const Wrapper kInner[4] = {bank_00_8010_M0X0, bank_00_8010_M0X1, bank_00_8010_M1X0,
                                  bank_00_8010_M1X1};
static const Wrapper kTail[4] = {bank_00_8020_M0X0, bank_00_8020_M0X1, bank_00_8020_M1X0,
                                 bank_00_8020_M1X1};
const DispatchEntry g_dispatch_table[] = {
  {kOuterEntry, {bank_00_8000_M0X0, bank_00_8000_M0X1, bank_00_8000_M1X0, bank_00_8000_M1X1}},
  {kInnerEntry, {bank_00_8010_M0X0, bank_00_8010_M0X1, bank_00_8010_M1X0, bank_00_8010_M1X1}},
  {kTailEntry, {bank_00_8020_M0X0, bank_00_8020_M0X1, bank_00_8020_M1X0, bank_00_8020_M1X1}},
  {kTailTarget, {bank_00_8030_M0X0, bank_00_8030_M0X1, bank_00_8030_M1X0, bank_00_8030_M1X1}},
};
const unsigned g_dispatch_table_count = sizeof(g_dispatch_table) / sizeof(g_dispatch_table[0]);

static bool s_admit;
static unsigned s_predicate_calls, s_outer_calls, s_inner_calls, s_tail_calls, s_nested_depth;

bool AdmitOuter(CpuState *cpu, RecompCompiledEntry source) {
  (void)cpu;
  REQUIRE(source.entry_pc24 == kOuterEntry);
  ++s_predicate_calls;
  return s_admit;
}

bool AdmitInner(CpuState *cpu, RecompCompiledEntry source) {
  (void)cpu;
  REQUIRE(source.entry_pc24 == kInnerEntry);
  ++s_predicate_calls;
  return s_admit;
}

bool AdmitTail(CpuState *cpu, RecompCompiledEntry source) {
  (void)cpu;
  REQUIRE(source.entry_pc24 == kTailEntry);
  ++s_predicate_calls;
  return s_admit;
}

/* Leaves its caller's return word for the queued target's RTS: only the wrapper's
 * cpu_finish_hle_return drives that target and turns TAILCALL into NORMAL. */
RecompReturn HookTail(CpuState *cpu, RecompCompiledEntry source) {
  (void)cpu;
  REQUIRE(source.entry_pc24 == kTailEntry);
  ++s_tail_calls;
  REQUIRE(cpu_hle_tailcall_request(kTailTarget, kTailEntry));
  return RECOMP_RETURN_TAILCALL;
}

/* Both hooks consume their caller's return word, as the RTS they replace does. */
RecompReturn HookInner(CpuState *cpu, RecompCompiledEntry source) {
  REQUIRE(source.entry_pc24 == kInnerEntry);
  ++s_inner_calls;
  s_nested_depth = g_recomp_stack_top;
  cpu->A = kHandledValue;
  cpu->S = (uint16)(cpu->S + 2);
  return RECOMP_RETURN_NORMAL;
}

RecompReturn HookOuter(CpuState *cpu, RecompCompiledEntry source) {
  REQUIRE(source.entry_pc24 == kOuterEntry);
  REQUIRE(g_recomp_stack_top == 1);
  ++s_outer_calls;
  cpu->S = (uint16)(cpu->S - 2);
  cpu_write16(cpu, 0, (uint16)(cpu->S + 1), kInnerReturn);
  const RecompCompiledEntry inner = {kInnerEntry, source.compiled_m, source.compiled_x};
  REQUIRE(HookInner(cpu, inner) == RECOMP_RETURN_NORMAL);
  cpu->S = (uint16)(cpu->S + 2);
  return RECOMP_RETURN_NORMAL;
}

int main(void) {
  for (unsigned admit = 0; admit < 2; ++admit) {
    for (unsigned kind = 0; kind < 3; ++kind) {
      const bool outer = kind == 1, tail = kind == 2;
      for (unsigned width = 0; width < 4; ++width) {
        const unsigned m = width >> 1, x = width & 1;
        CpuState cpu;
        cpu_state_init(&cpu, g_ram);
        memset(g_ram, 0, 0x100);
        cpu_write16(&cpu, 0, 0, kNativeLoad);
        cpu_write16(&cpu, 0, 4, kTailLoad);
        cpu.emulation = 0;
        cpu.P = (m ? CPU_P_M : 0) | (x ? CPU_P_X : 0);
        cpu_p_to_mirrors(&cpu);
        cpu.A = 0;
        cpu.S = kEntryStack;
        cpu.host_return_valid = 1;
        cpu_write16(&cpu, 0, kEntryStack + 1, kCallerReturn);
        s_admit = admit;
        s_predicate_calls = s_outer_calls = s_inner_calls = s_tail_calls = s_nested_depth = 0;
        WatchdogFrameStart();

        const RecompReturn result = (tail ? kTail : outer ? kOuter : kInner)[width](&cpu);
        REQUIRE(result == RECOMP_RETURN_NORMAL);
        REQUIRE(cpu.S == kCompletedStack && g_recomp_stack_top == 0);
        const bool hooked = SNESRECOMP_NATIVE_FAMILY_PILOT || admit;
        if (SNESRECOMP_NATIVE_FAMILY_PILOT) REQUIRE(s_predicate_calls == 0);
        REQUIRE(s_outer_calls == (hooked && outer));
        REQUIRE(s_inner_calls == (hooked && !tail));
        REQUIRE(s_tail_calls == (hooked && tail));
        const uint16 loaded = tail ? (hooked ? kTailLoad : 0) : kNativeLoad;
        if (hooked && !tail) REQUIRE(s_nested_depth == 1 && cpu.A == kHandledValue);
        else REQUIRE(cpu.A == (m ? (loaded & 0xff) : loaded));
        printf("admit=%u entry=%04x w=M%uX%u predicate=%u | A=%04x S=%04x depth=%u hrv=%u P=%02x "
               "scope=%d unwind=%d outer=%u inner=%u tail=%u nested=%u\n",
               admit, tail ? kTailEntry : outer ? kOuterEntry : kInnerEntry, m, x,
               s_predicate_calls, cpu.A, cpu.S, g_recomp_stack_top, cpu.host_return_valid, cpu.P,
               g_cpu_return_scope != NULL, g_cpu_owned_unwind_scope != NULL, s_outer_calls,
               s_inner_calls, s_tail_calls, s_nested_depth);
      }
    }
  }
  return 0;
}
`
