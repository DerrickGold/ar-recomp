package emitter

import (
	"fmt"
	"strings"

	"github.com/DerrickGold/snesrecomp-go/internal/codegen"
	"github.com/DerrickGold/snesrecomp-go/internal/config"
	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
	"github.com/DerrickGold/snesrecomp-go/internal/rom"
)

type BankOptions struct {
	Header              string
	Context             *codegen.Context
	Decode              decoder.Options
	ExcludeRanges       [][2]uint16
	HLESPCUpload        map[uint16]struct{}
	HLESPCUploadReturns map[uint16]config.SPCUploadReturn
	HLEFunctions        map[uint16]string
	HLEFunctionsIf      map[uint16]config.HLEFunctionIf
	HLEDispatch         map[uint16]string
	ExitMX              map[uint32]decoder.MX
	UnresolvedAllowed   bool
	ParkClosedWaits     bool
	CollectFunction     func(config.Entry, *FunctionResult)
}

func EmitBank(image rom.Image, bank byte, entries []config.Entry, options BankOptions) (string, error) {
	// Keep one context for the whole bank so declaration collection sees every
	// function's demands even when the caller supplies default options.
	if options.Context == nil {
		options.Context = codegen.NewContext()
	}
	// A bank caller can supply HLE policy directly, without a parsed Config.
	// Keep that policy at the same decode boundary used by the regen driver.
	hleEntries := make(map[uint16]struct{})
	for pc := range options.Decode.HLEEntryPCs {
		hleEntries[pc] = struct{}{}
	}
	for pc := range options.HLEFunctions {
		hleEntries[pc] = struct{}{}
	}
	for pc, hook := range options.HLEFunctionsIf {
		if !hook.StandaloneEntry {
			hleEntries[pc] = struct{}{}
			continue
		}
		if _, intercepted := options.Decode.HLEEntryPCs[pc]; intercepted {
			return "", fmt.Errorf("bank $%02X: standalone entry $%04X conflicts with Decode.HLEEntryPCs", bank, pc)
		}
		declared := false
		for _, entry := range entries {
			declared = declared || entry.Start == pc
		}
		if !declared {
			return "", fmt.Errorf("bank $%02X: standalone entry $%04X requires an existing entry", bank, pc)
		}
	}
	for pc := range options.HLESPCUpload {
		hleEntries[pc] = struct{}{}
	}
	options.Decode.HLEEntryPCs = hleEntries
	header := options.Header
	if header == "" {
		header = defaultBankHeader(bank)
	}
	parts := []string{header, "", "/* Forward declarations for in-bank entries. */"}
	byStart := make(map[uint16]string, len(entries))
	entryPCs := make(map[uint16]struct{}, len(entries))
	for _, entry := range entries {
		base := entry.Name
		if base == "" {
			base = fmt.Sprintf("bank_%02X_%04X", bank, entry.Start)
		}
		parts = append(parts, fmt.Sprintf("RecompReturn %s_M%dX%d(CpuState *cpu);", base, entry.EntryMX.M&1, entry.EntryMX.X&1))
		byStart[entry.Start] = base
		entryPCs[entry.Start] = struct{}{}
	}
	parts = append(parts, "")
	var bodies []string
	for _, entry := range entries {
		decodeOptions := options.Decode
		decodeOptions.SiblingEntryPCs = make(map[uint16]struct{}, len(entryPCs)-1)
		for pc := range entryPCs {
			if pc != entry.Start {
				decodeOptions.SiblingEntryPCs[pc] = struct{}{}
			}
		}
		var tailName string
		if entry.TailCallPC != nil {
			tailName = byStart[*entry.TailCallPC]
			if tailName == "" {
				return "", fmt.Errorf("bank $%02X: func %q at $%04X declares tail_call:$%04X but no sibling entry exists", bank, entry.Name, entry.Start, *entry.TailCallPC)
			}
		}
		_, hleSPC := options.HLESPCUpload[entry.Start]
		var exitMX *decoder.MX
		entryAddress := decoder.Address24(bank, entry.Start)
		if declared, found := options.ExitMX[entryAddress]; found {
			exitMX = &declared
		}
		result, err := EmitFunction(image, bank, entry.Start, entry.EntryMX.M, entry.EntryMX.X, FunctionOptions{
			Name:              entry.Name,
			End:               entry.End,
			EntrySOffset:      entry.EntrySOffset,
			Decode:            decodeOptions,
			Codegen:           options.Context,
			ExcludeRanges:     options.ExcludeRanges,
			TailCallPC:        entry.TailCallPC,
			TailCallTarget:    tailName,
			HLESPCUpload:      hleSPC,
			SPCUploadReturn:   options.HLESPCUploadReturns[entry.Start],
			HLEFunction:       options.HLEFunctions[entry.Start],
			HLEFunctionIf:     options.HLEFunctionsIf[entry.Start],
			HLEDispatch:       options.HLEDispatch,
			ExitMX:            exitMX,
			UnresolvedAllowed: options.UnresolvedAllowed,
			ParkClosedWaits:   options.ParkClosedWaits,
		})
		if err != nil {
			return "", fmt.Errorf("emit bank $%02X entry $%04X M%dX%d: %w", bank, entry.Start, entry.EntryMX.M&1, entry.EntryMX.X&1, err)
		}
		if options.CollectFunction != nil {
			options.CollectFunction(entry, result)
		}
		bodies = append(bodies, result.Source, "")
	}
	aliased := make(map[string]struct{})
	for _, entry := range entries {
		if entry.Name == "" {
			continue
		}
		if _, found := aliased[entry.Name]; found {
			continue
		}
		aliased[entry.Name] = struct{}{}
		bodies = append(bodies, fmt.Sprintf("void %s(CpuState *cpu) {\n  RecompReturn _r = %s_M%dX%d(cpu);\n  if (_r != RECOMP_RETURN_NORMAL) {\n    fprintf(stderr,\n      \"[recomp] non-local-return SKIP_%%d leaked past void alias %%s\\n\",\n      (int)_r, \"%s\");\n    abort();\n  }\n}", entry.Name, entry.Name, entry.EntryMX.M&1, entry.EntryMX.X&1, entry.Name))
	}
	if len(aliased) > 0 {
		bodies = append(bodies, "")
	}
	// A standalone bank knows the rest of the program only through its
	// codegen context: every variant an emitted call or tail names was
	// demanded there, under the name the call site used.
	body := strings.Join(bodies, "\n")
	symbols := NewSymbolTable()
	if err := symbols.DeclareBankEntries(bank, entries); err != nil {
		return "", err
	}
	if err := symbols.DeclareDefinitions(body); err != nil {
		return "", err
	}
	for demand := range options.Context.Demands {
		base := options.Context.Names[demand.Address&0xffffff]
		if base == "" {
			base = fmt.Sprintf("bank_%02X_%04X", byte(demand.Address>>16), uint16(demand.Address))
		}
		if err := symbols.DeclareVariant(fmt.Sprintf("%s_M%dX%d", base, demand.M&1, demand.X&1)); err != nil {
			return "", err
		}
	}
	if declarations := symbols.Declarations(body); declarations != "" {
		parts = append(parts, "/* Forward declarations for referenced entries. */", declarations)
	}
	parts = append(parts, body)
	return strings.Join(parts, "\n"), nil
}

// ComposeBank assembles independently emitted function bodies in cfg order.
// It is deliberately separate from EmitBank so the regen driver can schedule
// functions—not banks—across workers without changing generated byte order.
func ComposeBank(bank byte, entries []config.Entry, results []*FunctionResult, header string) (string, error) {
	if len(entries) != len(results) {
		return "", fmt.Errorf("bank $%02X: %d entries but %d function results", bank, len(entries), len(results))
	}
	if header == "" {
		header = defaultBankHeader(bank)
	}
	parts := []string{header, "", "/* Forward declarations for in-bank entries. */"}
	for _, entry := range entries {
		base := entry.Name
		if base == "" {
			base = fmt.Sprintf("bank_%02X_%04X", bank, entry.Start)
		}
		parts = append(parts, fmt.Sprintf("RecompReturn %s_M%dX%d(CpuState *cpu);", base, entry.EntryMX.M&1, entry.EntryMX.X&1))
	}
	parts = append(parts, "")
	for index, result := range results {
		if result == nil {
			return "", fmt.Errorf("bank $%02X entry %d has no emit result", bank, index)
		}
		parts = append(parts, result.Source, "")
	}
	aliased := make(map[string]struct{})
	for _, entry := range entries {
		if entry.Name == "" {
			continue
		}
		if _, found := aliased[entry.Name]; found {
			continue
		}
		aliased[entry.Name] = struct{}{}
		parts = append(parts, fmt.Sprintf("void %s(CpuState *cpu) {\n  RecompReturn _r = %s_M%dX%d(cpu);\n  if (_r != RECOMP_RETURN_NORMAL) {\n    fprintf(stderr,\n      \"[recomp] non-local-return SKIP_%%d leaked past void alias %%s\\n\",\n      (int)_r, \"%s\");\n    abort();\n  }\n}", entry.Name, entry.Name, entry.EntryMX.M&1, entry.EntryMX.X&1, entry.Name))
	}
	if len(aliased) > 0 {
		parts = append(parts, "")
	}
	return strings.Join(parts, "\n"), nil
}

// defaultBankHeader opens every generated bank unit. It deliberately does not
// include the project's funcs.h: each unit declares the generated symbols it
// uses itself (declarations.go), so editing that authored-code header cannot
// invalidate generated objects.
func defaultBankHeader(bank byte) string {
	return fmt.Sprintf(`/* Auto-generated by snesrecomp v2 emit_bank. Do NOT hand-edit.
 *
 * Bank $%02X. Each function below mutates the shared CpuState
 * struct via cpu->A / cpu->X / etc. Memory access goes through the
 * cpu_read{8,16} / cpu_write{8,16} helpers in the game CPU contract.
 */

#include <stdio.h>
#include <stdlib.h>

#include "snesrecomp/game/cpu.h"
#include "snesrecomp/game/trace.h"
#include "snesrecomp/game/generated_support.h"
`, bank)
}

func DecodeOptionsFromConfig(bank byte, bankConfig *config.Config) decoder.Options {
	options := decoder.Options{
		CopDispatch:      bankConfig.CopDispatch,
		HLEDispatch:      make(map[uint16]string, len(bankConfig.HLEDispatch)),
		HLEEntryPCs:      config.HLEEntryPoints(bankConfig),
		IndirectDispatch: make(map[uint32]decoder.DispatchAuth),
		CalleeExitMX:     make(map[decoder.Variant]decoder.MX),
	}
	for pc, helper := range bankConfig.HLEDispatch {
		options.HLEDispatch[pc] = helper
	}
	for _, region := range bankConfig.DataRegions {
		options.DataRegions = append(options.DataRegions, decoder.DataRegion{Bank: region.Bank, Start: region.Start, End: region.End})
	}
	for _, dispatch := range bankConfig.IndirectDispatch {
		options.IndirectDispatch[decoder.Address24(bank, dispatch.SitePC)] = decoder.DispatchAuth{Count: dispatch.Count, IndexReg: dispatch.IndexReg, TableBases: append([]uint16(nil), dispatch.TableBases...), ReturnPC: dispatch.ReturnPC, SEPMask: dispatch.SEPMask, Transfer: string(dispatch.Transfer)}
	}
	for _, dispatch := range bankConfig.RTSDispatch {
		options.IndirectDispatch[decoder.Address24(bank, dispatch.SitePC)] = decoder.DispatchAuth{RTSTrick: true, Targets: append([]uint16(nil), dispatch.Targets...)}
	}
	for _, exit := range bankConfig.ExitMXAt {
		options.CalleeExitMX[decoder.Variant{Address: exit.Address}] = decoder.MX{M: int8(exit.Exit.M), X: int8(exit.Exit.X)}
	}
	return options
}
