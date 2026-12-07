package emitter

import (
	"github.com/DerrickGold/snesrecomp-go/internal/codegen"
	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

// Select straight-line runs with enough bus or ALU work to amortize a native
// helper call. This covers common loads/stores and arithmetic/store sequences.
func compactMacro(context *codegen.Context, instructions []instructionIR) (string, int) {
	const length = 3
	if len(instructions) < length {
		return "", 0
	}
	var operations []ir.Op
	weight := 0
	for _, instruction := range instructions[:length] {
		if len(instruction.decoded.Instruction.DispatchEntries) != 0 {
			return "", 0
		}
		for _, operation := range instruction.ops {
			switch operation.(type) {
			case ir.Read, ir.Write:
				weight += 2
			case ir.Alu, ir.Shift:
				weight += 3
			case ir.SetNZ:
				weight++
			}
		}
		operations = append(operations, instruction.ops...)
	}
	if weight < 6 {
		return "", 0
	}
	if call, ok := context.CompactMacro(operations); ok {
		return call, length
	}
	return "", 0
}
