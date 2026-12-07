package emitter

import (
	"fmt"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/codegen"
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

func TestStandaloneEntryHookNative(t *testing.T) {
	cmake, err := exec.LookPath("cmake")
	if err != nil {
		t.Fatal("standalone native contract requires CMake", err)
	}
	image, baseline := standaloneEntryFixture(t, false)
	_, guarded := standaloneEntryFixture(t, true)
	emit := func(cfg *config.Config) string {
		ctx := codegen.NewContext()
		for _, entry := range cfg.Entries {
			ctx.Names[uint32(entry.Start)] = entry.Name
			ctx.ValidVariants[uint32(entry.Start)] = map[[2]uint8]struct{}{{0, 0}: {}}
		}
		source, err := EmitBank(image, 0, cfg.Entries, BankOptions{Context: ctx, HLEFunctionsIf: cfg.HLEFunctionsIf,
			Decode: DecodeOptionsFromConfig(0, cfg)})
		if err != nil {
			t.Fatal(err)
		}
		return source
	}
	var bytes strings.Builder
	for i, b := range image {
		if b != 0 {
			fmt.Fprintf(&bytes, "[%d]=%d,", i, b)
		}
	}
	returnSource, err := filepath.Abs("../../runtime/src/core/return_boundary.c")
	if err != nil {
		t.Fatal(err)
	}
	t.Log("native fixture compiles with target NDEBUG, includes tests/support/test_assert.h, and rejects a surviving NDEBUG macro")
	runNativeContract(t, cmake, map[string]string{
		"baseline.c": emit(baseline), "guarded.c": emit(guarded),
		"CMakeLists.txt": `cmake_minimum_required(VERSION 3.20)
project(StandaloneEntry LANGUAGES C CXX)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(SNESRECOMP_ENABLE_IPO OFF CACHE BOOL "" FORCE)
add_subdirectory("${SNESRECOMP_RUNTIME_ROOT}" runtime)
add_executable(standalone_entry fixture.c)
target_include_directories(standalone_entry PRIVATE "${SNESRECOMP_RUNTIME_ROOT}/../../tests")
target_compile_definitions(standalone_entry PRIVATE NDEBUG)
target_link_libraries(standalone_entry PRIVATE snesrecomp_runtime)
set_property(TARGET standalone_entry PROPERTY LINKER_LANGUAGE CXX)
`,
		"fixture.c": `#include "support/test_assert.h"
#ifdef NDEBUG
#error test_assert.h must keep the Release fixture assertions active
#endif
#include <stdio.h>
#include <string.h>
#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game/runtime.h"
#include "snesrecomp/game/trace.h"
#include "snesrecomp/game/generated_support.h"
void RtlApuLock(void) {} void RtlApuUnlock(void) {}
extern bool g_fail;
extern unsigned sr_diagnostic_trap_warning_count(void);
enum { kParent=0x8000, kCop=0x8003, kReturn=0x8008, kChild=0x8100,
       kChildReturn=0x8102, kCaller=0x9000, kHandled=0x5678, kCapacity=48,
       kEntry=1, kBlock, kCallback, kReturnBegin, kRead, kReturnEnd, kLateWidth };
typedef struct Event {
 CpuState cpu;
 unsigned kind,pc,address,value,entry_s,hrv,depth;
 char producer[64];
} Event;
typedef struct Snapshot {
 CpuState cpu; uint8 ram[kSnesWramSize]; Event events[kCapacity];
 unsigned count,predicates,hooks,cops,children,reads;
 RecompReturn result; uint32 target,source; uint16 miss;
} Snapshot;
static Snapshot current,reference;
static bool enabled,late_width;
static uint16 supplied_s,current_s;
static uint8 supplied_hrv,current_hrv;
static unsigned root_pc;
static const uint8 fixture_rom[0x8000]={` + bytes.String() + `};
static Event *Record(CpuState *cpu,unsigned kind,unsigned pc) {
 assert(current.count<kCapacity && "ordered event capacity");
 Event *e=&current.events[current.count++];
 e->cpu=*cpu;e->kind=kind;e->pc=pc;e->depth=g_recomp_stack_top;
 if(g_last_recomp_func)snprintf(e->producer,sizeof(e->producer),"%s",g_last_recomp_func);
 return e;
}
static uint8 ObserveRead(CpuState *cpu,uint8 bank,uint16 address) {
 uint8 value=cpu_read8(cpu,bank,address);
 Event *e=Record(cpu,kRead,bank);e->address=address;e->value=value;++current.reads;
 return value;
}
/* Reuse the existing fixture mechanism: compile the real physical-return
 * authority, observing its actual reads without changing the algorithm. */
#define cpu_read8 ObserveRead
#include ` + fmt.Sprintf("%q", filepath.ToSlash(returnSource)) + `
#undef cpu_read8
static RecompReturn ObserveReturn(CpuState *cpu,uint16 entry_s,uint8 hrv,
 unsigned pc,const char *name,int exit_mx,const CpuReturnScope *origin,unsigned flags) {
 Event *e=Record(cpu,kReturnBegin,pc);e->entry_s=entry_s;e->hrv=hrv;
 RecompReturn r=sr_return_native(cpu,entry_s,hrv,pc,name,exit_mx,origin,flags);
 Record(cpu,kReturnEnd,pc)->value=r;
 if(pc==kChildReturn&&late_width) {
  cpu->m_flag=1;cpu_mirrors_to_p(cpu);Record(cpu,kLateWidth,pc);
 }
 return r;
}
static void ObserveEntry(CpuState *cpu,unsigned pc,const char *name) {
 Record(cpu,kEntry,pc);
 if(pc==kChild)++current.children;
 cpu_trace_func_entry(cpu,pc,name);
}
static void ObserveBlock(CpuState *cpu,unsigned pc) {
 Record(cpu,kBlock,pc);cpu_trace_block(cpu,pc);
}
static void Cop(CpuState *cpu) {
 Record(cpu,kCallback,kCop);++current.cops;
 assert(!strcmp(g_last_recomp_func,root_pc==kParent?"UnrelatedParent_M0X0":"UnrelatedCop_M0X0") &&
        "inline COP retains its authentic producer");
 ++g_ram[0x30];g_ram[0x31]=(uint8)cpu->A;
}
/* Rename C symbols only. Diagnostic strings/producer labels remain authentic
 * and are compared byte for byte in the raw observation stream. */
#define UnrelatedParent_M0X0 ControlParent
#define UnrelatedCop_M0X0 ControlCop
#define UnrelatedReturn_M0X0 ControlReturn
#define Child_M0X0 ControlChild
#define UnrelatedParent ControlParentAlias
#define UnrelatedCop ControlCopAlias
#define UnrelatedReturn ControlReturnAlias
#define Child ControlChildAlias
#define cpu_trace_func_entry ObserveEntry
#define cpu_trace_block ObserveBlock
#define sr_return_native ObserveReturn
#include "baseline.c"
#undef Child
#undef UnrelatedReturn
#undef UnrelatedCop
#undef UnrelatedParent
#undef Child_M0X0
#undef UnrelatedReturn_M0X0
#undef UnrelatedCop_M0X0
#undef UnrelatedParent_M0X0
#include "guarded.c"
#undef sr_return_native
#undef cpu_trace_block
#undef cpu_trace_func_entry
const DispatchEntry g_dispatch_table[]={{kChild,{Child_M0X0,NULL,NULL,NULL}}};
const unsigned g_dispatch_table_count=1;
bool Admit(CpuState *cpu,RecompCompiledEntry source) {
 ++current.predicates;
 assert(source.entry_pc24==root_pc && source.compiled_m==0 && source.compiled_x==0 &&
        "standalone immutable compiled tuple");
 assert(g_recomp_stack_top==1 && g_cpu_entry_s[0]==supplied_s &&
        g_cpu_entry_hrv[0]==supplied_hrv && cpu->S==current_s &&
        cpu->host_return_valid==current_hrv && "supplied ownership stays independent of current S/HRV");
 return enabled;
}
RecompReturn Hook(CpuState *cpu,RecompCompiledEntry source) {
 ++current.hooks;
 assert(source.entry_pc24==root_pc && source.compiled_m==0 && source.compiled_x==0);
 cpu->A=kHandled;
 assert(cpu_hle_physical_footer_request(cpu,kReturn,ControlReturn,source.entry_pc24));
 return RECOMP_RETURN_TAILCALL;
}
static void Run(RecompReturn (*body)(CpuState*),unsigned pc,unsigned on,unsigned late,
                unsigned inherited,unsigned live,unsigned mx,unsigned displaced,uint16 stack) {
 CpuState cpu;memset(&current,0,sizeof(current));memset(g_ram,0,kSnesWramSize);
 cpu_state_init(&cpu,g_ram);cpu.emulation=0;cpu.P=(mx&2?CPU_P_M:0)|(mx&1?CPU_P_X:0);
 cpu_p_to_mirrors(&cpu);cpu.S=stack;cpu.A=0xbeef;cpu.X=0x34;cpu.Y=0x78;
 cpu.host_return_valid=live;cpu.PB=0;cpu.DB=0;g_cpu_cop_hook=Cop;
 cpu_write16(&cpu,0,stack+1,kCaller-1);
 supplied_s=stack+displaced;current_s=stack;supplied_hrv=inherited;current_hrv=live;
 enabled=on;late_width=late;root_pc=pc;WatchdogFrameStart();
 current.result=cpu_dispatch_native_continuation_leaf_from(&cpu,pc,body,supplied_s,inherited,pc);
 current.cpu=cpu;memcpy(current.ram,g_ram,kSnesWramSize);
 current.target=g_tailcall_pc24;current.source=g_tailcall_src24;current.miss=g_tailcall_miss_s;
 assert(!g_recomp_stack_top&&!g_cpu_return_scope&&!g_cpu_owned_unwind_scope&&!g_fail&&
        !sr_diagnostic_trap_warning_count() && "balanced authentic return envelope");
 assert(!cpu_take_tailcall_return_context(NULL,NULL));
 assert(cpu.S==stack+2 && current.result==(inherited?RECOMP_RETURN_NORMAL:RECOMP_RETURN_TAILCALL));
}
static void EqualRaw(void) {
 assert(!memcmp(&reference.cpu,&current.cpu,sizeof(CpuState)) && "whole raw CPU parity");
 assert(!memcmp(reference.ram,current.ram,kSnesWramSize) && "whole raw WRAM parity");
 assert(reference.count==current.count && !memcmp(reference.events,current.events,current.count*sizeof(Event)) &&
        "ordered block/COP/call/return/physical-read parity");
 assert(reference.result==current.result && reference.reads==current.reads &&
        reference.children==current.children && reference.cops==current.cops);
 if(!supplied_hrv)assert(reference.target==current.target && reference.source==current.source &&
                       reference.miss==current.miss && current.target==kCaller);
}
int main(void) {
 g_rom=fixture_rom;const uint16 stacks[]={0x01ec,0x1fec};unsigned pairs=0,admissions=0;
 for(unsigned s=0;s<2;s++)for(unsigned inherited=0;inherited<2;inherited++)
 for(unsigned live=0;live<2;live++)for(unsigned displaced=0;displaced<2;displaced++) {
  if(inherited&&displaced)continue;
  for(unsigned late=0;late<2;late++)for(unsigned on=0;on<2;on++) {
   Run(ControlParent,kParent,0,late,inherited,live,0,displaced,stacks[s]);reference=current;
   Run(UnrelatedParent_M0X0,kParent,on,late,inherited,live,0,displaced,stacks[s]);EqualRaw();
   assert(!current.predicates&&!current.hooks && current.cops==1 && current.children==1 && current.reads==4);
   assert(current.ram[0x30]==1&&current.ram[0x31]==0x8f && current.cpu.m_flag==late &&
          "inline producer/callback and late-M RTS survive without another suffix variant");
   ++pairs;
  }
  for(unsigned root=0;root<2;root++)for(unsigned mx=0;mx<4;mx++) {
   unsigned pc=root?kReturn:kCop;
   Run(root?UnrelatedReturn_M0X0:UnrelatedCop_M0X0,pc,1,0,inherited,live,mx,displaced,stacks[s]);
   assert(current.predicates==1&&current.hooks==1 && "standalone admission must call hook exactly once");
   assert(current.cpu.A==kHandled&&!current.cops&&!current.children&&current.reads==2 &&
          current.cpu.host_return_valid==live && current.cpu.m_flag==!!(mx&2) && current.cpu.x_flag==!!(mx&1));
   unsigned reads=0;
   for(unsigned i=0;i<current.count;i++)if(current.events[i].kind==kRead) {
    const Event *e=&current.events[i];assert(e->pc==0&&e->address==stacks[s]+1+reads&&e->depth==1);
    assert(e->value==(reads?0x8f:0xff));++reads;
   }
   assert(reads==2 && !current.ram[0x20]&&!current.ram[0x21]&&!current.ram[0x30]&&!current.ram[0x31]);++admissions;
   if(root||!mx) {
    Run(root?ControlReturn:ControlCop,pc,0,0,inherited,live,mx,displaced,stacks[s]);reference=current;
    Run(root?UnrelatedReturn_M0X0:UnrelatedCop_M0X0,pc,0,0,inherited,live,mx,displaced,stacks[s]);EqualRaw();
    assert(current.predicates==1&&!current.hooks && "standalone refusal executes authentic fallback");++pairs;
   }
  }
 }
 printf("standalone entry: %u raw CPU/WRAM/ordered-stream pairs, %u admissions PASS\n",pairs,admissions);return 0;
}
`,
	}, "standalone_entry")
}
