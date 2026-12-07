package emitter

import "github.com/DerrickGold/snesrecomp-go/internal/codegen"

// A run is confined to one CFG block. The caller retains native control flow
// and excludes blocks with return-word stack guards.
func compactRun(catalog *codegen.CompactCatalog, instructions []instructionIR, blockPC *uint32) (string, int) {
	minimum := 3
	// A block's first run can also replace its history and watchdog setup.
	if blockPC != nil {
		minimum = 1
	}
	if len(instructions) < minimum {
		return "", 0
	}
	var run []codegen.CompactRunOp
	for _, instruction := range instructions {
		if len(instruction.decoded.Instruction.DispatchEntries) != 0 {
			break
		}
		op, ok := codegen.BuildCompactRunOp(instruction.ops)
		if !ok {
			break
		}
		run = append(run, op)
	}
	if len(run) < minimum {
		return "", 0
	}
	return catalog.CompactRun(run, blockPC), len(run)
}
