package emitter

import (
	"github.com/DerrickGold/snesrecomp-go/internal/cfg"
	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

// lowerFlow records the guest transfers alongside the instruction effects.
// The native emitter still has the decoder keys for its runtime fallback and
// owner-specific contracts. Sharing sees those edges as opaque.
func lowerFlow(order []decoder.DecodeKey, graph *cfg.Graph, lowered map[decoder.DecodeKey][]instructionIR, shuttles map[decoder.DecodeKey]*returnWordShuttle) ir.RoutineFlow {
	ids := make(map[decoder.DecodeKey]int, len(order))
	for i, key := range order {
		ids[key] = i
	}
	flow := ir.RoutineFlow{Entry: ids[graph.Entry], Blocks: make([]ir.FlowBlock, len(order))}
	for i, key := range order {
		block := graph.Blocks[key]
		typed := &flow.Blocks[i]
		typed.PC, typed.M, typed.X = key.PC, key.M, key.X
		var terminal ir.EdgeKind
		for _, pair := range lowered[key] {
			typed.Instructions = append(typed.Instructions, pair.ops)
			instruction := pair.decoded.Instruction
			if len(instruction.DispatchEntries) > 0 || instruction.NativeReturnTable != nil ||
				instruction.DispatchOpen || instruction.DispatchKind != "" {
				typed.Exit.Opaque = true
			}
			for _, op := range pair.ops {
				switch operation := op.(type) {
				case ir.CondBranch:
					terminal = ir.FlowTaken
				case ir.Goto:
					terminal = ir.FlowJump
				case ir.Call:
					typed.Exit.Call = &operation
					typed.Exit.Frame = ir.CalleeFrame
					typed.Exit.Opaque = operation.Indirect || typed.Exit.Opaque
					terminal = ir.FlowResume
				case ir.Return:
					typed.Exit.Return = &operation
					typed.Exit.Frame = ir.CallerFrame
					if operation.Interrupt {
						typed.Exit.Frame = ir.InterruptFrame
					}
					typed.Exit.Opaque = typed.Exit.Opaque || operation.Interrupt
				case ir.IndirectGoto, ir.Break, ir.Stop:
					typed.Exit.Opaque = true
					terminal = ir.FlowDispatch
				}
			}
		}
		if typed.Exit.Return != nil && !typed.Exit.Opaque && shuttles[key] != nil {
			typed.Exit.Return.OwnFrameWord = true
			typed.Exit.Opaque = true
		}
		for j, successor := range block.Successors {
			kind := terminal
			switch {
			case terminal == ir.FlowTaken && j == 0:
				kind = ir.FlowNext
			case terminal == ir.FlowResume && j > 0:
				kind = ir.FlowDispatch
			}
			id, found := ids[successor]
			if !found {
				id = -1
			}
			typed.Exit.Edges = append(typed.Exit.Edges, ir.FlowEdge{Kind: kind, Target: id, PC: successor.PC, M: successor.M, X: successor.X})
		}
	}
	return flow
}
