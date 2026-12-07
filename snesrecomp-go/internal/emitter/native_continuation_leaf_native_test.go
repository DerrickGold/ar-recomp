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

// The declared child ABI completes through real sr_return_native reads while
// retaining captured paired ownership independently of its live PB/hint. This is
// a transport contract fixture, not a claim about a current game's descendants.
func TestNativeSelectedContinuationOwnershipAndLiveHint(t *testing.T) {
	image := make(rom.Image, 0x8000)
	copy(image, []byte{0x08, 0x20, 0, 0x81, 0x28, 0x60}) // PHP; JSR; PLP; RTS
	copy(image[0x200:], []byte{0x08, 0x8b, 0x20, 0, 0x81, 0xab, 0x28, 0x6b})
	ctx := codegen.NewContext()
	ctx.Names[0x8100] = "Child"
	var source, declarations, table strings.Builder
	for _, root := range []struct {
		name string
		pc   uint16
		hook string
	}{
		{"Short", 0x8000, "ShortHook"}, {"ShortFooter", 0x8004, ""},
		{"Long", 0x8200, "LongHook"}, {"LongFooter", 0x8205, ""},
	} {
		if root.hook != "" {
			fmt.Fprintf(&table, "{0x%04xu,{", root.pc)
		}
		for m := uint8(0); m < 2; m++ {
			for x := uint8(0); x < 2; x++ {
				options := FunctionOptions{Name: root.name, Codegen: ctx}
				if root.hook != "" {
					options.HLEFunctionIf = config.HLEFunctionIf{
						Function: root.hook, Predicate: "Enabled",
					}
				}
				result, err := EmitFunction(image, 0, root.pc, m, x, options)
				if err != nil {
					t.Fatal(err)
				}
				source.WriteString(result.Source)
				fmt.Fprintf(&declarations, "RecompReturn %s_M%dX%d(CpuState *);\n", root.name, m, x)
				if root.hook != "" {
					fmt.Fprintf(&table, "%s_M%dX%d,", root.name, m, x)
				}
			}
		}
		if root.hook != "" {
			table.WriteString("}},\n")
		}
	}
	if testing.Short() {
		t.Skip("native conformance")
	}
	cmake, err := exec.LookPath("cmake")
	if err != nil {
		t.Skip("native conformance needs CMake")
	}
	returnSource, err := filepath.Abs("../../runtime/src/core/return_boundary.c")
	if err != nil {
		t.Fatal(err)
	}
	runNativeContract(t, cmake, map[string]string{
		"generated.c": source.String(), "funcs.h": declarations.String(),
		"CMakeLists.txt": `cmake_minimum_required(VERSION 3.20)
project(NativeContinuation LANGUAGES C CXX)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(SNESRECOMP_ENABLE_IPO OFF CACHE BOOL "" FORCE)
add_subdirectory("${SNESRECOMP_RUNTIME_ROOT}" runtime)
add_executable(native_continuation fixture.c)
target_link_libraries(native_continuation PRIVATE snesrecomp_runtime)
set_property(TARGET native_continuation PROPERTY LINKER_LANGUAGE CXX)
`,
		"fixture.c": `#include <stdio.h>
#include <string.h>
#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game/runtime.h"
#include "snesrecomp/game/trace.h"
#include "snesrecomp/game/generated_support.h"
#include "funcs.h"
void RtlApuLock(void) {} void RtlApuUnlock(void) {}
extern bool g_fail;
extern unsigned sr_diagnostic_trap_warning_count(void);
/* Private registry backend bounds the unpaired proof at the actual outward
 * request, without driving an intentionally absent caller body. */
extern RecompReturn sr_dispatch_once_from(CpuState*,uint32,uint16,uint32);
enum { kShortRoot=0x8000, kLongRoot=0x8200, kShortFooter=0x8004,
 kLongFooter=0x8205, kChild=0x8100, kShortCall=0x8001, kLongCall=0x8202,
 kShortBytes=2, kLongBytes=3, kCallerTarget=0x9000, kCallerRoom=8,
 kBankBits=16, kMirroredCallerBank=0x80, kForeignChildBank=1, kReadCapacity=24 };
typedef struct Read { CpuState cpu; uint16 address; uint8 bank,value; int depth; } Read;
typedef struct Snapshot {
 CpuState cpu; uint8 ram[kSnesWramSize]; Read reads[kReadCapacity];
 unsigned count,children,footers,footer_entries; int depth; RecompReturn result;
 uint32 target,source; uint16 miss; bool adjusted,footer_observed;
} Snapshot;
static Snapshot current,reference;
static const uint8 fixture_rom[0x8000]={[4]=0x28,[5]=0x60,[0x205]=0xab,[0x207]=0x6b};
static bool enabled,move_frame,park,edit_footer_transport;
static uint8 final_hint,final_bank,footer_hint,footer_bank;
static unsigned root_bytes;
static uint16 root_entry;
static int failures;
static void Check(int yes,const char *why) {
 if(!yes){fprintf(stderr,"native continuation: %s\n",why);++failures;}
}
static uint8 ObserveRead(CpuState *cpu,uint8 bank,uint16 address) {
 uint8 value=cpu_read8(cpu,bank,address);
 Check(current.count<kReadCapacity,"read capacity");
 if(current.count<kReadCapacity)
  current.reads[current.count++]=(Read){*cpu,address,bank,value,g_recomp_stack_top};
 return value;
}
/* Compile the real return authority with only its read observation replaced. */
#define cpu_read8 ObserveRead
#include ` + fmt.Sprintf("%q", filepath.ToSlash(returnSource)) + `
#undef cpu_read8
static void ObserveFooter(CpuState *cpu) {
 if(current.footer_observed)return;
 current.footer_observed=true;
 if(edit_footer_transport) {
  cpu->PB=footer_bank;
  cpu->host_return_valid=footer_hint;
 }
}
static void ObserveBlock(CpuState *cpu,uint32 pc) {
 if(pc==kShortFooter||pc==kLongFooter) {
  ++current.footers;
  ObserveFooter(cpu);
 }
 cpu_trace_block(cpu,pc);
}
static void ObserveEntry(CpuState *cpu,uint32 pc,const char *name) {
 if(pc==kShortFooter||pc==kLongFooter) {
  ++current.footer_entries;
  Check(!strcmp(name,pc==kShortFooter?"ShortFooter_M1X1":"LongFooter_M0X0"),
        "exact borrowed body executes independently of live width and registry");
  Check(cpu->PB==final_bank&&cpu->host_return_valid==final_hint,
        "footer function entry observer sees live PB/hint before the prologue");
  /* The unsplit oracle applies this same edit at its original footer block.
   * Metadata consumption must not erase the entry observer's live changes. */
  ObserveFooter(cpu);
 }
 cpu_trace_func_entry(cpu,pc,name);
}
static RecompReturn ChildBody(CpuState *cpu) {
 const uint16 entry=cpu->S;
 const uint8 inherited=cpu->host_return_valid;
 RecompStackPush("declared-native-child");
 g_cpu_entry_s[g_recomp_stack_top-1]=entry;
 g_cpu_entry_hrv[g_recomp_stack_top-1]=inherited;
 ++current.children;
 Check(inherited==1,"actual JSR child enters paired");
 cpu->host_return_valid=final_hint;
 cpu->PB=final_bank;
 if(park){RecompStackPop();return RECOMP_RETURN_PARKED_WAIT;}
 if(move_frame) {
  /* The child consumes one byte of caller storage while relocating its own
   * return word, the parent's saved bytes and the parent's caller frame. */
  for(uint16 address=(uint16)(root_entry+root_bytes);address>entry;--address)
   cpu_write8(cpu,0,(uint16)(address+1),cpu_read8(cpu,0,address));
  ++cpu->S;
 }
 return sr_return_native(cpu,entry,inherited,kChild,"declared-native-child",
                         -1,NULL,0);
}
RecompReturn Child_M0X0(CpuState*c){return ChildBody(c);}
RecompReturn Child_M0X1(CpuState*c){return ChildBody(c);}
RecompReturn Child_M1X0(CpuState*c){return ChildBody(c);}
RecompReturn Child_M1X1(CpuState*c){return ChildBody(c);}
bool Enabled(CpuState*c){(void)c;return enabled;}
static RecompReturn Prefix(CpuState *cpu,bool long_return) {
 cpu_mirrors_to_p(cpu);
 cpu_write8(cpu,0,cpu->S--,cpu->P);
 if(long_return)cpu_write8(cpu,0,cpu->S--,cpu->DB);
 const uint16 site=long_return?kLongCall:kShortCall;
 CpuReturnScope scope;
 const uint16 before=sr_call_enter(cpu,&scope,site+kShortBytes,
  site+kShortBytes+1,root_entry,cpu->m_flag,cpu->x_flag,"declared-native-child",site);
 const RecompReturn result=ChildBody(cpu);
 const int escaped=sr_call_leave(cpu,&scope,result,before);
 return escaped<0?RECOMP_RETURN_NORMAL:(RecompReturn)escaped;
}
/* Fixed source body selection intentionally contradicts most live widths.
 * These footer bodies are compiled but absent from the dispatch registry. */
static RecompReturn (*SelectedFooter(uint32 footer))(CpuState*) {
 return footer==kShortFooter?ShortFooter_M1X1:LongFooter_M0X0;
}
static RecompReturn Hook(CpuState *cpu,bool long_return) {
 const RecompReturn result=Prefix(cpu,long_return);
 if(result!=RECOMP_RETURN_NORMAL)return result;
 const uint32 footer=long_return?kLongFooter:kShortFooter;
 Check(cpu_hle_native_continuation_leaf_request(cpu,footer,SelectedFooter(footer),footer),
  "selected root request accepted");
 return RECOMP_RETURN_TAILCALL;
}
RecompReturn ShortHook(CpuState*c){return Hook(c,false);}
RecompReturn LongHook(CpuState*c){return Hook(c,true);}
#define cpu_read8 ObserveRead
#define cpu_trace_block ObserveBlock
#define cpu_trace_func_entry ObserveEntry
#include "generated.c"
#undef cpu_trace_func_entry
#undef cpu_trace_block
#undef cpu_read8
const DispatchEntry g_dispatch_table[]={` + table.String() + `};
const unsigned g_dispatch_table_count=sizeof(g_dispatch_table)/sizeof(g_dispatch_table[0]);
static RecompReturn (*const roots[2][4])(CpuState*)={
 {Short_M0X0,Short_M0X1,Short_M1X0,Short_M1X1},
 {Long_M0X0,Long_M0X1,Long_M1X0,Long_M1X1}};
static void Run(unsigned on,unsigned prepared,unsigned long_return,unsigned inherited,
                unsigned live,unsigned bank,unsigned p,unsigned moved,unsigned stopped,
                uint16 stack) {
 CpuState cpu;CpuReturnScope scope;
 memset(&current,0,sizeof(current));memset(g_ram,0,sizeof(current.ram));
 cpu_state_init(&cpu,g_ram);cpu.emulation=0;cpu.P=p;cpu_p_to_mirrors(&cpu);
 cpu.S=stack;cpu.A=0xabcd;cpu.X=cpu.x_flag?0x34:0x1234;
 cpu.Y=cpu.x_flag?0x78:0x5678;cpu.DB=0x7f;cpu.PB=0;
 cpu.host_return_valid=inherited;
 root_entry=stack;root_bytes=long_return?kLongBytes:kShortBytes;
 enabled=on;final_hint=live;final_bank=bank;move_frame=moved;park=stopped;
 edit_footer_transport=(p&CPU_P_V)!=0&&!moved;
 footer_hint=edit_footer_transport?!live:live;
 footer_bank=edit_footer_transport?(bank^kMirroredCallerBank):bank;
 const uint8 caller_bank=long_return&&(p&CPU_P_C)?kMirroredCallerBank:0;
 const uint32 caller_target=((uint32)caller_bank<<kBankBits)|kCallerTarget;
 cpu_write16(&cpu,0,stack+1,kCallerTarget-1);
 if(long_return)cpu_write8(&cpu,0,stack+kLongBytes,caller_bank);
 WatchdogFrameStart();
 if(prepared) {
  RecompStackPush("prepared-owner");
  g_cpu_entry_s[0]=stack+kCallerRoom;g_cpu_entry_hrv[0]=1;
 }
 cpu_return_scope_begin(&scope,&cpu,caller_target,stack+kCallerRoom,root_bytes);
 if(on&&prepared) {
  current.result=Prefix(&cpu,long_return);
  if(current.result==RECOMP_RETURN_NORMAL) {
   const uint32 footer=long_return?kLongFooter:kShortFooter;
   current.result=cpu_dispatch_native_continuation_leaf_from(&cpu,footer,SelectedFooter(footer),
    stack,inherited,footer);
  }
 } else {
  current.result=roots[long_return][((p&CPU_P_M)?2:0)|((p&CPU_P_X)?1:0)](&cpu);
  if(on&&!prepared&&!inherited&&!stopped) {
   Check(current.result==RECOMP_RETURN_TAILCALL&&g_recomp_stack_top==0,
         "unpaired root retires before its native continuation");
   current.result=sr_dispatch_once_from(&cpu,g_tailcall_pc24,g_tailcall_miss_s,
                                       g_tailcall_src24);
  }
 }
 current.adjusted=scope.adjusted_return!=0;
 cpu_return_scope_end(&scope);
 current.cpu=cpu;memcpy(current.ram,g_ram,sizeof(current.ram));
 current.depth=g_recomp_stack_top;current.target=g_tailcall_pc24;
 current.miss=g_tailcall_miss_s;current.source=g_tailcall_src24;
 Check(current.depth==(int)prepared,"footer preserves the exact parent activation");
 Check(!g_cpu_return_scope&&!g_cpu_owned_unwind_scope&&!g_fail&&
       !sr_diagnostic_trap_warning_count(),"no return/scope/diagnostic failure");
 Check(!cpu_take_tailcall_return_context(NULL,NULL),"completed entry leaves no context");
 if(prepared)RecompStackPop();
}
int main(void) {
 g_rom=fixture_rom;
 const uint16 stacks[]={0x01ec,0x1fec};unsigned pairs=0;
 const uint8 banks[]={0,kMirroredCallerBank,kForeignChildBank};
 for(unsigned prepared=0;prepared<2;prepared++)for(unsigned long_return=0;long_return<2;
 long_return++)for(unsigned inherited=0;inherited<2;inherited++)for(unsigned live=0;live<2;
 live++)for(unsigned bank=0;bank<sizeof(banks)/sizeof(*banks);bank++)
 for(unsigned p=0;p<256;p++)for(unsigned moved=0;moved<2;moved++)
 for(unsigned stopped=0;stopped<2;stopped++)for(unsigned s=0;s<2;s++) {
  /* Adjusted frames retain their actual caller-bank target. Ordinary completed
   * children separately prove live-bank mutation under paired ownership. */
  if(moved&&(!inherited||stopped||banks[bank]))continue;
  Run(0,prepared,long_return,inherited,live,banks[bank],p,moved,stopped,stacks[s]);
  reference=current;
  Run(1,prepared,long_return,inherited,live,banks[bank],p,moved,stopped,stacks[s]);
  Check(!memcmp(&reference.cpu,&current.cpu,sizeof(CpuState)),"whole raw CPU parity");
  Check(!memcmp(reference.ram,current.ram,sizeof(current.ram)),"whole WRAM parity");
  Check(reference.result==current.result&&reference.adjusted==current.adjusted&&
        reference.count==current.count&&current.children==1,"control/read/child parity");
  for(unsigned i=0;i<current.count&&i<reference.count;i++) {
   const Read *a=&reference.reads[i],*b=&current.reads[i];
   Check(a->address==b->address&&a->bank==b->bank&&a->value==b->value&&
         !memcmp(&a->cpu,&b->cpu,sizeof(CpuState)),"ordered native raw read parity");
  }
  if(!stopped) {
   const unsigned footer_reads=1+long_return+root_bytes;
   Check(current.footers==1&&current.footer_entries==1&&current.count==kShortBytes+footer_reads,
         "actual footer and all status/bank/return reads execute once");
   Check(current.result==(inherited?RECOMP_RETURN_NORMAL:RECOMP_RETURN_TAILCALL)&&
         current.cpu.host_return_valid==footer_hint&&current.cpu.PB==footer_bank&&
         current.cpu.S==stacks[s]+root_bytes+moved,
         "ownership decides return while live PB/hint remain independent");
   for(unsigned i=current.count-footer_reads;i<current.count;i++)
    Check(current.reads[i].depth==(int)prepared+1,"native footer has no extra ancestor");
   if(!inherited)Check(current.target==reference.target&&current.miss==reference.miss&&
                      current.source==reference.source&&
                      current.target==(((uint32)(long_return?
                        ((p&CPU_P_C)?kMirroredCallerBank:0):footer_bank)<<kBankBits)|kCallerTarget),
                      "unpaired outward native target/source/stack parity");
  } else Check(current.footers==0&&current.footer_entries==0&&
               current.result==RECOMP_RETURN_PARKED_WAIT,
               "interrupted child executes no footer cleanup");
  if(failures){fprintf(stderr,"prepared=%u long=%u inherited=%u live=%u P=%02x "
    "PB=%02x moved=%u park=%u stack=%04x\n",prepared,long_return,inherited,live,p,
    banks[bank],moved,stopped,stacks[s]);return 1;}
  ++pairs;
 }
 printf("selected native continuations: %u raw CPU/WRAM/read pairs PASS\n",pairs);return 0;
}
`,
	}, "native_continuation")
}
