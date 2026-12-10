package ir

// ShiftRun replaces repeated accumulator ASL or LSR operations. Width is the
// decoded ALU width. WriteWidth describes the live accumulator write contract,
// which can differ when a body is used by more than one M/X variant.
type ShiftRun struct {
	Kind              ShiftKind
	Width, WriteWidth int
	Count             int
}

const MaxRegisterFusion = 4

// FuseRegisterRun accepts complete instructions within one straight-line
// block. The operations have no observers between instructions. It preserves
// the final flags and both bytes of every architectural register.
func FuseRegisterRun(instructions [][]Op) (Op, bool) {
	if len(instructions) < 2 || len(instructions) > MaxRegisterFusion {
		return nil, false
	}
	if result, ok := fuseIncrements(instructions); ok {
		return result, true
	}
	first, ok := accumulatorShift(instructions[0])
	if !ok {
		return nil, false
	}
	for _, instruction := range instructions[1:] {
		if next, ok := accumulatorShift(instruction); !ok || next != first {
			return nil, false
		}
	}
	first.Count = len(instructions)
	return first, true
}

func fuseIncrements(instructions [][]Op) (IncReg, bool) {
	var combined IncReg
	for _, ops := range instructions {
		if len(ops) != 1 {
			return IncReg{}, false
		}
		step, ok := ops[0].(IncReg)
		if !ok || (step.Delta != 1 && step.Delta != -1) ||
			(step.Reg != A && step.Reg != X && step.Reg != Y) ||
			(combined.Reg != "" && combined.Reg != step.Reg) {
			return IncReg{}, false
		}
		combined.Reg = step.Reg
		combined.Delta += step.Delta
	}
	// Modular addition composes at either live width; the final step still
	// sets N/Z when the net delta is zero.
	return combined, true
}

func accumulatorShift(ops []Op) (ShiftRun, bool) {
	if len(ops) != 3 {
		return ShiftRun{}, false
	}
	read, readOK := ops[0].(ReadReg)
	step, stepOK := ops[1].(Shift)
	write, writeOK := ops[2].(WriteReg)
	if !readOK || !stepOK || !writeOK || read.Reg != A || write.Reg != A ||
		step.Src != read.Out || write.Src != step.Out ||
		(step.Kind != ASL && step.Kind != LSR) ||
		(step.Width != 1 && step.Width != 2) || write.Width < 0 || write.Width > 2 {
		return ShiftRun{}, false
	}
	return ShiftRun{Kind: step.Kind, Width: step.Width, WriteWidth: write.Width}, true
}
