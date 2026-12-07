package codegen

import (
	"fmt"
	"strings"

	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

func parameterName(parameter ir.Parameter) string {
	return fmt.Sprintf("_operand%d", parameter.Slot)
}

func parameterType(parameter ir.Parameter) string {
	if parameter.Width == 4 {
		return "uint32"
	}
	return ctype(parameter.Width)
}

// CompactMacro shares a typed sequence in one native call. Use at most three
// arguments beyond CpuState, so the caller can keep them in ARM registers.
func (context *Context) CompactMacro(ops []ir.Op) (string, bool) {
	if context.Compact == nil {
		return "", false
	}
	template, ok := ir.BindTemplate(ops)
	if !ok || len(template.Bindings) > 3 {
		return "", false
	}
	params, args := []string{"CpuState *cpu"}, []string{"cpu"}
	for _, binding := range template.Bindings {
		params = append(params, parameterType(binding.Parameter)+" "+parameterName(binding.Parameter))
		args = append(args, fmt.Sprintf("0x%xu", binding.Value))
	}
	key := ir.OperationKey(template.Ops)
	name := compactSymbol("macro", key)
	// The identity comes from typed operations and parameter slots. The
	// canonical body is independent of which worker encounters it.
	catalog := context.Compact
	catalog.mu.Lock()
	if catalog.macroSites[name] == nil {
		catalog.macroSites[name] = make(map[uint32]struct{})
	}
	catalog.macroSites[name][context.CurrentSite&0xffffff] = struct{}{}
	_, exists := catalog.helpers[name]
	allowed := catalog.macroSelection != nil && catalog.macroSelection[name]
	catalog.mu.Unlock()
	if !allowed {
		return "", false
	}
	if !exists {
		var body []string
		for _, operation := range template.Ops {
			lines, err := EmitOperation(&Context{}, operation)
			if err != nil {
				return "", false
			}
			body = append(body, lines...)
		}
		declaration := fmt.Sprintf("void %s(%s)", name, strings.Join(params, ", "))
		catalog.mu.Lock()
		catalog.helpers[name] = compactDefinition{declaration, strings.Join(body, "\n")}
		catalog.mu.Unlock()
	}
	return fmt.Sprintf("%s(%s);", name, strings.Join(args, ", ")), true
}

// SetMacroSelection installs the set from the first emission pass, before
// parallel workers start. A nil set collects potential sites with native
// inline or per-instruction emission.
func (catalog *CompactCatalog) SetMacroSelection(selection map[string]bool) {
	catalog.macroSelection = selection
}

// RepeatedMacros selects templates used at several independent guest PCs.
// M/X variants and overlapping entry graphs can duplicate one physical site.
func (catalog *CompactCatalog) RepeatedMacros() map[string]bool {
	selected := make(map[string]bool)
	for name, sites := range catalog.macroSites {
		if len(sites) >= 3 {
			selected[name] = true
		}
	}
	return selected
}
