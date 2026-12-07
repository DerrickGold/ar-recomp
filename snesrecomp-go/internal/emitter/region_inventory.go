package emitter

import (
	"slices"

	"github.com/DerrickGold/snesrecomp-go/internal/cfg"
	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

// RegionInventory retains analysis data from the lowered guest flow. The
// graph describes known guest paths and does not replace emitted dispatch.
type RegionInventory struct {
	Entry                    int              `json:"entry"`
	Blocks                   []RegionBlock    `json:"blocks"`
	Loops                    []ir.Loop        `json:"loops,omitempty"`
	References               []RegionTransfer `json:"references,omitempty"`
	ClosedRoutineFingerprint string           `json:"closed_routine_fingerprint,omitempty"`
	OpenSites                []RegionBoundary `json:"open_sites,omitempty"`
}

type RegionBlock struct {
	PC         uint32 `json:"pc"`
	M          uint8  `json:"m"`
	X          uint8  `json:"x"`
	Successors []int  `json:"successors,omitempty"`
	PStack     uint32 `json:"p_stack,omitempty"`
	PDepth     uint8  `json:"p_depth,omitempty"`
}

type RegionTransfer struct {
	From uint32 `json:"from"`
	To   uint32 `json:"to"`
	Kind string `json:"kind"`
}

type RegionBoundary struct {
	PC   uint32 `json:"pc"`
	Kind string `json:"kind"`
}

func inventoryRegions(flow ir.RoutineFlow, order []decoder.DecodeKey, decoded *cfg.Graph, nativeEntry bool) *RegionInventory {
	inventory := &RegionInventory{Entry: flow.Entry, Blocks: make([]RegionBlock, len(flow.Blocks)), Loops: ir.FindLoops(flow)}
	if !nativeEntry {
		inventory.ClosedRoutineFingerprint = ir.ClosedRoutineFingerprint(flow)
	}
	for index, block := range flow.Blocks {
		key := order[index]
		record := RegionBlock{PC: block.PC, M: block.M, X: block.X, PStack: key.PStack, PDepth: key.PDepth}
		decodedBlock := decoded.Blocks[key]
		last := decodedBlock.Last().Instruction
		for _, edge := range block.Exit.Edges {
			if edge.Target >= 0 {
				record.Successors = append(record.Successors, edge.Target)
			} else if !slices.Contains(last.DispatchEntries, edge.PC) {
				inventory.References = append(inventory.References, RegionTransfer{last.Address, edge.PC, "external_successor"})
			}
		}
		for _, item := range decodedBlock.Instructions {
			instruction := item.Instruction
			if instruction.DispatchOpen || instruction.NativeReturnTable != nil {
				inventory.OpenSites = append(inventory.OpenSites, RegionBoundary{instruction.Address, "open_dispatch"})
			}
			for _, target := range instruction.DispatchEntries {
				inventory.References = append(inventory.References, RegionTransfer{instruction.Address, target, "dispatch"})
			}
		}
		if call := block.Exit.Call; call != nil && call.Target != nil && !call.Indirect {
			inventory.References = append(inventory.References, RegionTransfer{last.Address, *call.Target, "call"})
		}
		if block.Exit.Opaque || (len(block.Exit.Edges) == 0 && block.Exit.Return == nil) {
			inventory.OpenSites = append(inventory.OpenSites, RegionBoundary{last.Address, "opaque_exit"})
		}
		inventory.Blocks[index] = record
	}
	return inventory
}
