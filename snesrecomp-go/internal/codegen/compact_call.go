package codegen

import (
	"fmt"
	"sort"
	"strings"

	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

type compactRoute struct {
	address uint32
	slots   [4]string
	missing [4]string
}

func (context *Context) compactCall(op ir.Call, address uint32, baseName string) []string {
	route := compactRoute{address: address}
	survivors := context.variantsAt(address)
	for i, pair := range allVariants {
		target, ok := context.variantDispatchTarget(address, survivors, pair)
		if ok {
			route.slots[i] = fmt.Sprintf("%s_M%dX%d", baseName, target[0], target[1])
		} else {
			route.missing[i] = fmt.Sprintf("%s_M%dX%d", baseName, pair[0], pair[1])
		}
	}
	name := compactSymbol("route", fmt.Sprint(route))
	context.Compact.mu.Lock()
	context.Compact.routes[name] = route
	context.Compact.mu.Unlock()
	packed := *op.SourcePC&0xffffff | uint32(op.EntryM&1)<<24 | uint32(op.EntryX&1)<<25
	caller := fmt.Sprintf("%q", context.CurrentName)
	if context.StripEntryNames {
		caller = "NULL"
		// Only the low guest PC word contributes to the hardware return
		// address. The bank and expected M/X are used by the diagnostic.
		packed = *op.SourcePC & 0xffff
	}
	if op.Long {
		packed |= 1 << 26
	}
	return []string{
		fmt.Sprintf("{ static const SrCompactCallSite _site = {&%s, 0x%08xu};", name, packed),
		fmt.Sprintf("  int _k = sr_compact_call(cpu, _entry_s, %s, &_site);", caller),
		"  if (_k >= 0) { RecompStackPop(); return (RecompReturn)_k; }",
		"}",
	}
}

func (catalog *CompactCatalog) writeCompactRoutes(h, c *strings.Builder, used map[string]bool) {
	routes := make(map[string]compactRoute)
	for name, route := range catalog.routes {
		if used == nil || used[name] {
			routes[name] = route
		}
	}
	if len(routes) == 0 {
		return
	}
	h.WriteString(`
typedef RecompReturn (*SrCompactCallee)(CpuState *cpu);
typedef struct SrCompactRoute {
    uint32 address;
    SrCompactCallee slots[4];
    const char *const *missing;
} SrCompactRoute;
typedef struct SrCompactCallSite {
    const SrCompactRoute *route;
    uint32 pc_flags;
} SrCompactCallSite;
int sr_compact_call(CpuState *cpu, uint16 entry_s, const char *caller, const SrCompactCallSite *site);
`)
	c.WriteString(`
NOINLINE int sr_compact_call(CpuState *cpu, uint16 entry_s, const char *caller, const SrCompactCallSite *site) {
    const SrCompactRoute *route = site->route;
    uint32 pc = site->pc_flags & 0xffffffu;
    unsigned m = (site->pc_flags >> 24) & 1u;
    unsigned x = (site->pc_flags >> 25) & 1u;
    int long_call = (site->pc_flags & 0x04000000u) != 0u;
    CpuReturnScope scope;
    uint8 saved_pb = 0;
    uint16 call_s = long_call
        ? sr_call_enter_long(cpu, &scope, &saved_pb, (uint8)(route->address >> 16), (uint16)(pc + 3u),
                             (uint16)(pc + 4u), entry_s, m, x, caller, pc)
        : sr_call_enter(cpu, &scope, (uint16)(pc + 2u), (uint16)(pc + 3u), entry_s, m, x, caller, pc);
    unsigned mx = ((cpu->m_flag & 1u) << 1) | (cpu->x_flag & 1u);
    SrCompactCallee callee = route->slots[mx];
    RecompReturn result = callee ? callee(cpu)
        : sr_missing_mx_variant_warn(cpu, route->address, mx >> 1, mx & 1u, route->missing[mx]);
    return long_call ? sr_call_leave_long(cpu, &scope, result, call_s, saved_pb)
                     : sr_call_leave(cpu, &scope, result, call_s);
}

`)
	names, callees := make([]string, 0, len(routes)), map[string]bool{}
	for name, route := range routes {
		names = append(names, name)
		for _, callee := range route.slots {
			if callee != "" {
				callees[callee] = true
			}
		}
	}
	sort.Strings(names)
	calleeNames := make([]string, 0, len(callees))
	for name := range callees {
		calleeNames = append(calleeNames, name)
	}
	sort.Strings(calleeNames)
	for _, name := range calleeNames {
		fmt.Fprintf(c, "RecompReturn %s(CpuState *cpu);\n", name)
	}
	for _, name := range names {
		route := routes[name]
		fmt.Fprintf(h, "extern const SrCompactRoute %s;\n", name)
		missingName := "NULL"
		var slots, missing [4]string
		for i, target := range route.slots {
			slots[i], missing[i] = "NULL", "NULL"
			if target != "" {
				slots[i] = target
			} else {
				missingName = name + "_missing"
				missing[i] = fmt.Sprintf("%q", route.missing[i])
			}
		}
		if missingName != "NULL" {
			fmt.Fprintf(c, "static const char *const %s[4] = {%s};\n", missingName, strings.Join(missing[:], ", "))
		}
		fmt.Fprintf(c, "const SrCompactRoute %s = {0x%06xu, {%s}, %s};\n",
			name, route.address, strings.Join(slots[:], ", "), missingName)
	}
}
