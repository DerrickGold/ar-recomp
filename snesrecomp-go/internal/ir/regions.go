package ir

import (
	"crypto/sha256"
	"fmt"
	"sort"

	"github.com/DerrickGold/snesrecomp-go/internal/graph"
)

// Loop describes a maximal cyclic region of a routine's typed graph. The
// entries are local to this graph. Additional callers into a guest PC may be
// present elsewhere in the ROM.
type Loop struct {
	Blocks      []int  `json:"blocks"`
	Entries     []int  `json:"entries"`
	Exits       int    `json:"exits"`
	Fingerprint string `json:"fingerprint,omitempty"`
}

func FindLoops(flow RoutineFlow) []Loop {
	successors := make([][]int, len(flow.Blocks))
	predecessors := make([][]int, len(flow.Blocks))
	for block, item := range flow.Blocks {
		for _, edge := range item.Exit.Edges {
			if edge.Target >= 0 {
				successors[block] = append(successors[block], edge.Target)
				predecessors[edge.Target] = append(predecessors[edge.Target], block)
			}
		}
	}
	var loops []Loop
	for _, component := range graph.Components(successors) {
		if len(component) == 1 {
			node := component[0]
			cyclic := false
			for _, successor := range successors[node] {
				cyclic = cyclic || successor == node
			}
			if !cyclic {
				continue
			}
		}
		inside := make(map[int]bool, len(component))
		for _, node := range component {
			inside[node] = true
		}
		sort.Ints(component)
		loop := Loop{Blocks: component}
		for _, node := range component {
			entry := node == flow.Entry
			for _, predecessor := range predecessors[node] {
				entry = entry || !inside[predecessor]
			}
			if entry {
				loop.Entries = append(loop.Entries, node)
			}
			for _, edge := range flow.Blocks[node].Exit.Edges {
				if !inside[edge.Target] {
					loop.Exits++
				}
			}
		}
		if len(loop.Entries) == 1 {
			loop.Fingerprint = regionFingerprint(flow, inside, loop.Entries[0], false, false)
		}
		loops = append(loops, loop)
	}
	sort.Slice(loops, func(i, j int) bool { return loops[i].Blocks[0] < loops[j].Blocks[0] })
	return loops
}

// ClosedRoutineFingerprint describes single-entry routine bodies whose
// transfers are fully local apart from an ordinary return to the caller.
func ClosedRoutineFingerprint(flow RoutineFlow) string {
	return closedRoutineFingerprint(flow, false)
}

// ClosedRoutineTemplateFingerprint also abstracts operands that BindTemplate
// can carry as data while retaining their widths and the graph topology.
func ClosedRoutineTemplateFingerprint(flow RoutineFlow) string {
	return closedRoutineFingerprint(flow, true)
}

func closedRoutineFingerprint(flow RoutineFlow, bindOperands bool) string {
	if len(flow.Blocks) == 0 {
		return ""
	}
	inside := make(map[int]bool, len(flow.Blocks))
	for i := range flow.Blocks {
		inside[i] = true
	}
	return regionFingerprint(flow, inside, flow.Entry, true, bindOperands)
}

// regionFingerprint compares typed instructions and control-flow shape.
// Loop exits remain with their owners. A future code transform must also
// prove the entry and exit ABI and preserve guest-PC-sensitive behavior.
func regionFingerprint(flow RoutineFlow, inside map[int]bool, entry int, closedRoutine, bindOperands bool) string {
	order := []int{entry}
	names := map[int]int{entry: 0}
	digest := sha256.New()
	returns := 0
	for i := 0; i < len(order); i++ {
		node := order[i]
		block := flow.Blocks[node]
		if block.Exit.Opaque || block.Exit.Call != nil {
			return ""
		}
		if block.Exit.Return != nil {
			if !closedRoutine || block.Exit.Frame != CallerFrame {
				return ""
			}
			returns++
		}
		if len(block.Exit.Edges) == 0 && block.Exit.Return == nil {
			return ""
		}
		fmt.Fprintf(digest, "block %d mode %d/%d\n", i, block.M, block.X)
		for _, ops := range block.Instructions {
			canonical := CanonicalValues(ops)
			if bindOperands {
				if template, ok := BindTemplate(canonical); ok {
					canonical = template.Ops
				}
			}
			for i, op := range canonical {
				if ret, returned := op.(Return); returned {
					// The fingerprint abstracts the return site. The false
					// cases (interrupts and shuttles) were rejected above.
					ret.SourcePC = nil
					canonical[i] = ret
				}
			}
			fmt.Fprintf(digest, "instruction\n%s", OperationKey(canonical))
		}
		for _, edge := range block.Exit.Edges {
			if !inside[edge.Target] {
				if closedRoutine {
					return ""
				}
				fmt.Fprintf(digest, "exit %d mode %d/%d\n", edge.Kind, edge.M, edge.X)
				continue
			}
			id, found := names[edge.Target]
			if !found {
				id = len(order)
				order = append(order, edge.Target)
				names[edge.Target] = id
			}
			fmt.Fprintf(digest, "edge %d -> %d\n", edge.Kind, id)
		}
	}
	if len(order) != len(inside) || (closedRoutine && returns == 0) {
		return ""
	}
	return fmt.Sprintf("%x", digest.Sum(nil))
}
