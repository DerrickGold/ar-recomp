package emitter

import (
	"fmt"
	"strings"

	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

// compactBreakRuns folds consecutive guest BRK fall-throughs. The typed CFG
// and emitted edges must agree. Each run keeps its entry label and original exit.
func compactBreakRuns(flow ir.RoutineFlow, order []decoder.DecodeKey, lines map[decoder.DecodeKey][]string) []decoder.DecodeKey {
	const effect = "if (g_cpu_brk_hook) g_cpu_brk_hook(cpu);  /* BRK: software interrupt -> vector, RTI to PC+2 */"
	if len(flow.Blocks) != len(order) {
		return order
	}
	predecessors := make(map[string]int, len(order))
	names := make(map[string]bool, len(order))
	for _, key := range order {
		name := label(key)
		if names[name] {
			return order
		}
		names[name] = true
		for _, line := range lines[key] {
			for _, token := range intersectionGoto.FindAllString(line, -1) {
				if strings.HasPrefix(token, "goto ") {
					predecessors[strings.TrimSuffix(token[5:], ";")]++
				}
			}
		}
	}
	canFold := func(index int) bool {
		block, key, next := flow.Blocks[index], order[index], order[index+1]
		expectedNext := key
		expectedNext.PC += 2
		if expectedNext != next || key.PC>>16 != next.PC>>16 || len(block.Instructions) != 1 || len(block.Instructions[0]) != 1 ||
			len(block.Exit.Edges) != 1 || block.Exit.Edges[0].Target != index+1 {
			return false
		}
		brk, ok := block.Instructions[0][0].(ir.Break)
		body := lines[key]
		return ok && !brk.COP && len(body) == 2 && body[0] == effect &&
			body[1] == "goto "+label(next)+"; /* implicit fall-through */"
	}
	var kept []decoder.DecodeKey
	for index := 0; index < len(order); {
		end := index
		for end+1 < len(order) && canFold(end) && (end == index || (end != flow.Entry && predecessors[label(order[end])] == 1)) {
			end++
		}
		first := order[index]
		kept = append(kept, first)
		if end-index < 4 {
			index++
			continue
		}
		lines[first] = []string{
			fmt.Sprintf("for (uint32 _brk_pc = 0x%06Xu; _brk_pc < 0x%06Xu; _brk_pc += 2u) {", first.PC, order[end].PC),
			"  cpu_trace_block(cpu, _brk_pc);", "  WatchdogCheck();", "  " + effect,
			"}", "goto " + label(order[end]) + "; /* counted BRK flow */",
		}
		index = end
	}
	return kept
}
