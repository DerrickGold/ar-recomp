package emitter

import (
	"fmt"
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

func TestCompactBreakRunsKeepsAlternateEntryAndExit(t *testing.T) {
	const effect = "if (g_cpu_brk_hook) g_cpu_brk_hook(cpu);  /* BRK: software interrupt -> vector, RTI to PC+2 */"
	var order []decoder.DecodeKey
	flow := ir.RoutineFlow{Entry: 0, Blocks: make([]ir.FlowBlock, 12)}
	lines := make(map[decoder.DecodeKey][]string)
	for i := range flow.Blocks {
		order = append(order, decoder.DecodeKey{PC: uint32(0x18000 + 2*i), M: 1, X: 1})
	}
	for i := 0; i < 10; i++ {
		flow.Blocks[i].Instructions = [][]ir.Op{{ir.Break{}}}
		flow.Blocks[i].Exit.Edges = []ir.FlowEdge{{Target: i + 1}}
		lines[order[i]] = []string{effect, fmt.Sprintf("goto %s; /* implicit fall-through */", label(order[i+1]))}
	}
	lines[order[10]] = []string{"return RECOMP_RETURN_NORMAL;"}
	lines[order[11]] = []string{"goto " + label(order[5]) + ";"}
	kept := compactBreakRuns(flow, order, lines)
	if len(kept) != 4 || kept[0] != order[0] || kept[1] != order[5] || kept[2] != order[10] || kept[3] != order[11] {
		t.Fatalf("unexpected labels: %v", kept)
	}
	body := strings.Join(emitDecodedBody(kept, lines), "\n")
	if strings.Count(body, "counted BRK flow") != 2 || strings.Count(body, "cpu_trace_block(cpu, _brk_pc)") != 2 ||
		!strings.Contains(body, "goto "+label(order[5])+"; /* counted BRK flow */") ||
		!strings.Contains(body, "goto "+label(order[10])+"; /* counted BRK flow */") {
		t.Fatalf("unexpected emitted loop: %s", body)
	}
}
