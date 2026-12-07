package emitter

import (
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

func TestTypedRegionsPreserveAlternateEntries(t *testing.T) {
	tests := []struct {
		file, name, mode, word string
		x                      uint8
	}{{"a.c", "First_M0X0", "M0X0", "0x00008000u", 0}, {"b.c", "Second_M0X1", "M0X1", "0x02008000u", 1}}
	units := make(map[string]string)
	index := make(CompactFlowIndex)
	for _, test := range tests {
		source := compactRegionFixture(test.name, test.mode, test.word, true)
		units[test.file] = source
		labels := compactRegionLabel.FindAllStringSubmatchIndex(source, -1)
		last := strings.Index(source, "\n  RecompStackPop();") + 1
		blockLines := make(map[decoder.DecodeKey][]string)
		var keys []decoder.DecodeKey
		flow := ir.RoutineFlow{}
		for i, label := range labels {
			pc := uint32(0x8000 + i*0x10)
			key := decoder.DecodeKey{PC: pc, X: test.x}
			keys = append(keys, key)
			end := last
			if i+1 < len(labels) {
				end = labels[i+1][0]
			}
			body := strings.Split(strings.TrimSuffix(source[label[1]:end], "\n"), "\n")
			if i > 0 {
				// emitBlockStatements restores history and watchdog setup.
				body = body[1:]
			}
			for j := range body {
				body[j] = strings.TrimPrefix(body[j], "    ")
			}
			if i == 0 && test.x == 1 {
				body = append([]string{"cpu->_flag_V = 1;"}, body...)
			}
			blockLines[key] = body
			flow.Blocks = append(flow.Blocks, ir.FlowBlock{PC: pc, X: test.x})
		}
		flow.Blocks[0].Exit.Edges = []ir.FlowEdge{{Target: 1}, {Target: 3}}
		flow.Blocks[1].Exit.Edges = []ir.FlowEdge{{Target: 2}, {Target: 3}}
		flow.Blocks[2].Exit.Edges = []ir.FlowEdge{{Target: 1}}
		flow.Blocks[3].Exit.Return = &ir.Return{}
		flow.Blocks[3].Exit.Frame = ir.CallerFrame
		// Construct the fixture from precisely the fragments the function
		// emitter uses. The original entry selects both 8010 and 8030.
		source = compactRegionFixture(test.name, test.mode, test.word, true)
		start := compactRegionLabel.FindStringIndex(source)[0]
		units[test.file] = source[:start] + strings.Join(emitDecodedBody(keys, blockLines), "\n") +
			"\n  RecompStackPop();\n  return RECOMP_RETURN_NORMAL;\n}\n"
		index[test.name] = verifyCompactIRRegions(planCompactIRRegions(flow, keys), flow, keys, blockLines)
	}
	header, support := ShareCompactFlowRegions(units, index)
	if !strings.Contains(header, "sr_compact_flow_") || !strings.Contains(support, "case 2: goto L_shared_2;") ||
		!strings.Contains(units["a.c"], "goto L_8030_M0X0;") || !strings.Contains(units["a.c"], "\"First_M0X0\", 2u") {
		t.Fatalf("missing the alternate entry wrapper or selector:\n%s\n%s\n%s", header, support, units["a.c"])
	}
}
