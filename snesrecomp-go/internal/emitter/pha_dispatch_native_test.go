package emitter

import (
	"fmt"
	"os/exec"
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/codegen"
	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
	"github.com/DerrickGold/snesrecomp-go/internal/rom"
)

// A consumed PHA/RTS target is still observable stack RAM. The real native
// handler reads that word before pushing anything of its own.
func TestPHARTSDispatchRetainsConsumedWordNative(t *testing.T) {
	image := make(rom.Image, 0x8000)
	copy(image[0:], []byte{0xa9, 0xff, 0x84, 0xa0, 0x0a, 0x80, 0x5a, 0x48,
		0xe2, 0x20, 0x60, 0xc2, 0x20, 0x60})
	copy(image[0x100:], []byte{0xa9, 0xff, 0x84, 0xa0, 0x08, 0x81, 0x5a, 0x48,
		0x60, 0xc2, 0x20, 0x60})
	copy(image[0x200:], []byte{0xff, 0x84})
	// REP; TSC; DEC A; TAX; LDA $0000,X; STA $10; SEP; RTS.
	copy(image[0x500:], []byte{0xc2, 0x20, 0x3b, 0x3a, 0xaa, 0xbd, 0, 0,
		0x85, 0x10, 0xe2, 0x20, 0x60})
	ctx := codegen.NewContext()
	ctx.Names[0x8500] = "Handler"
	var source, declarations, table, bytes strings.Builder
	for _, root := range []struct {
		name             string
		pc, continuation uint16
		sep              byte
	}{{"WithSep", 0x8000, 0x800b, 0x20}, {"Plain", 0x8100, 0x8109, 0}} {
		ctx.Names[uint32(root.pc)] = root.name
		r, err := EmitFunction(image, 0, root.pc, 0, 0, FunctionOptions{
			Name: root.name, Codegen: ctx, UnresolvedAllowed: true,
			Decode: decoder.Options{IndirectDispatch: map[uint32]decoder.DispatchAuth{
				uint32(root.pc + 7): {Count: 1, IndexReg: "A", TableBases: []uint16{0x8200},
					ReturnPC: &root.continuation, SEPMask: root.sep},
			}},
		})
		if err != nil {
			t.Fatal(err)
		}
		source.WriteString(r.Source)
	}
	for m := uint8(0); m < 2; m++ {
		for x := uint8(0); x < 2; x++ {
			r, err := EmitFunction(image, 0, 0x8500, m, x, FunctionOptions{
				Name: "Handler", Codegen: ctx, UnresolvedAllowed: true})
			if err != nil {
				t.Fatal(err)
			}
			source.WriteString(r.Source)
			fmt.Fprintf(&declarations, "RecompReturn Handler_M%dX%d(CpuState*);\n", m, x)
			fmt.Fprintf(&table, "Handler_M%dX%d,", m, x)
		}
	}
	for i, b := range image {
		if b != 0 {
			fmt.Fprintf(&bytes, "[%d]=%d,", i, b)
		}
	}
	if testing.Short() {
		t.Skip("native conformance")
	}
	cmake, err := exec.LookPath("cmake")
	if err != nil {
		t.Skip("native conformance needs CMake")
	}
	runNativeContract(t, cmake, map[string]string{
		"generated.c": source.String(), "funcs.h": declarations.String(),
		"CMakeLists.txt": `cmake_minimum_required(VERSION 3.20)
project(PhaDispatch LANGUAGES C CXX)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(SNESRECOMP_ENABLE_IPO OFF CACHE BOOL "" FORCE)
add_subdirectory("${SNESRECOMP_RUNTIME_ROOT}" runtime)
add_executable(pha_dispatch fixture.c)
target_link_libraries(pha_dispatch PRIVATE snesrecomp_runtime)
set_property(TARGET pha_dispatch PROPERTY LINKER_LANGUAGE CXX)
`,
		"fixture.c": `#include <stdio.h>
#include <string.h>
#include "snesrecomp/game/cpu.h"
#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game/runtime.h"
#include "snesrecomp/game/trace.h"
#include "snesrecomp/game/generated_support.h"
#include "funcs.h"
#include "generated.c"
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}
static const uint8 fixture_rom[0x8000]={` + bytes.String() + `};
const DispatchEntry g_dispatch_table[]={{0x8500,{` + table.String() + `}}};
const unsigned g_dispatch_table_count=1;
int main(void) {
  g_rom=fixture_rom;
  const uint16 stacks[]={0x01f8,0x1ef0};
  for(unsigned stack=0;stack<2;++stack) for(unsigned sep=0;sep<2;++sep) {
    memset(g_ram,0xa5,kSnesWramSize);
    CpuState cpu;
    cpu_state_init(&cpu,g_ram);
    cpu.emulation=0;
    cpu.P=0;
    cpu_p_to_mirrors(&cpu);
    cpu.S=stacks[stack];
    cpu.PB=0;
    cpu.DB=0;
    cpu.host_return_valid=1;
    cpu_write16(&cpu,0,cpu.S+1,0x1234);
    WatchdogFrameStart();
    RecompReturn result=sep?WithSep_M0X0(&cpu):Plain_M0X0(&cpu);
    if(result!=RECOMP_RETURN_NORMAL || cpu.S!=stacks[stack]+2 || cpu.m_flag ||
        cpu_read16(&cpu,0,0x10)!=0x84ff || g_recomp_stack_top || g_cpu_return_scope) {
      fprintf(stderr,"PHA/RTS sep=%u S=%04x target=%04x result=%d\n",
          sep,cpu.S,cpu_read16(&cpu,0,0x10),result);
      return 1;
    }
  }
  puts("consumed word target remains readable before handler pushes: PASS");
  return 0;
}
`,
	}, "pha_dispatch")
}

func TestCompactPHARTSDispatchPreservesControlTransfer(t *testing.T) {
	image := make(rom.Image, 0x8000)
	copy(image, []byte{0xa9, 0xff, 0x84, 0xa0, 0x08, 0x80, 0x5a, 0x48, 0x60, 0x60})
	copy(image[0x200:], []byte{0xff, 0x84})
	image[0x500] = 0x60
	for name, catalog := range map[string]*codegen.CompactCatalog{
		"helpers": codegen.NewCompactCatalog(),
		"records": codegen.NewProfiledCompactCatalog(map[uint32]struct{}{0x9000: {}}),
	} {
		t.Run(name, func(t *testing.T) {
			ctx := codegen.NewContext()
			ctx.Compact = catalog
			continuation := uint16(0x8009)
			result, err := EmitFunction(image, 0, 0x8000, 0, 0, FunctionOptions{
				Name: "Entry", Codegen: ctx, UnresolvedAllowed: true,
				Decode: decoder.Options{IndirectDispatch: map[uint32]decoder.DispatchAuth{
					0x8007: {Count: 1, IndexReg: "A", TableBases: []uint16{0x8200},
						ReturnPC: &continuation},
				}},
			})
			if err != nil {
				t.Fatal(err)
			}
			if !strings.Contains(result.Source, "indirect dispatch terminator") ||
				!strings.Contains(result.Source, "case 0x84ff:") {
				t.Fatalf("missing configured PHA/RTS control transfer:\n%s", result.Source)
			}
		})
	}
}
