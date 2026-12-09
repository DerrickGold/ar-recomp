package codegen

import (
	"fmt"
	"sort"
	"strings"

	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

// DispatchRow describes the published slots at one guest entry point.
type DispatchRow struct {
	Address uint32
	Name    string
	Slots   [4]string
}

type compactRoute struct {
	address uint32
	slots   [4]string
	missing [4]string
}

func (context *Context) compactCallRoute(address uint32, baseName string) string {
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
	return name
}

func (context *Context) compactCall(op ir.Call, address uint32, baseName string) []string {
	name := context.compactCallRoute(address, baseName)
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

func (catalog *CompactCatalog) writeCompactRoutes(h, c *strings.Builder, used map[string]bool, registry []DispatchRow) {
	routes := make(map[string]compactRoute)
	for name, route := range catalog.routes {
		if used == nil || used[name] {
			routes[name] = route
		}
	}
	if len(routes) == 0 {
		return
	}
	registryIndex := make(map[[4]string]int, len(registry))
	for i, row := range registry {
		if _, exists := registryIndex[row.Slots]; !exists {
			registryIndex[row.Slots] = i
		}
	}
	// The runtime owns the route and site layouts and the call itself, so the
	// whole direct call is one function there. The compact names stay as the
	// generated code's spelling.
	h.WriteString(`
typedef SrCallee SrCompactCallee;
typedef SrCallRoute SrCompactRoute;
typedef SrCallSite SrCompactCallSite;
#define sr_compact_call(cpu, entry_s, caller, site) sr_call_site((cpu), (entry_s), (caller), (site))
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
		vector := "{" + strings.Join(slots[:], ", ") + "}"
		if index, found := registryIndex[route.slots]; found {
			vector = fmt.Sprintf("g_dispatch_table[%d].variant", index)
		} else {
			fmt.Fprintf(c, "static const SrCompactCallee %s_slots[4] = %s;\n", name, vector)
			vector = name + "_slots"
		}
		fmt.Fprintf(c, "const SrCompactRoute %s = {0x%06xu, %s, %s};\n", name, route.address, vector, missingName)
	}
}
