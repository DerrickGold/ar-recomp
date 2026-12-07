package ir

// Effects records the barriers relevant to local N/Z liveness. A bus access
// can hand control to the runtime (including MMIO), so optimizations keep
// the guest status observable there.
type Effects struct {
	WritesNZ  bool
	ReadsBus  bool
	WritesBus bool
	Barrier   bool
}

func OperationEffects(op Op) Effects {
	switch effect := op.(type) {
	case SetNZ:
		return Effects{WritesNZ: true}
	case ConstI, ReadParameter, Nop:
		return Effects{}
	case ReadReg:
		return Effects{Barrier: !ordinaryRegister(effect.Reg)}
	case WriteReg:
		return Effects{Barrier: !ordinaryRegister(effect.Reg)}
	case Read, Pull, PullReg:
		return Effects{ReadsBus: true}
	case Push, PushReg:
		return Effects{WritesBus: true}
	case Write:
		switch effect.Seg.Kind {
		case Direct, AbsoluteBank, Long, Stack:
			return Effects{WritesBus: true}
		default:
			return Effects{ReadsBus: true, WritesBus: true}
		}
	case IncMem, BitSetMem, BitClearMem, PushEffectiveAddress, BlockMove:
		return Effects{ReadsBus: true, WritesBus: true}
	default:
		// Until an effect has a precise description it can observe N/Z.
		return Effects{Barrier: true}
	}
}

func ordinaryRegister(reg Reg) bool {
	switch reg {
	case A, B, X, Y, S, D, DB, PB:
		return true
	}
	return false
}

// RemoveOverwrittenNZ works within one straight-line block. It keeps its
// input operations available to callers and keeps N/Z live at block exit.
func RemoveOverwrittenNZ(instructions [][]Op) {
	live := true
	for i := len(instructions) - 1; i >= 0; i-- {
		ops := instructions[i]
		for j := len(ops) - 1; j >= 0; j-- {
			effect := OperationEffects(ops[j])
			if effect.WritesNZ {
				if !live {
					kept := make([]Op, 0, len(ops)-1)
					kept = append(kept, ops[:j]...)
					ops = append(kept, ops[j+1:]...)
				}
				live = false
			} else if effect.ReadsBus || effect.WritesBus || effect.Barrier {
				live = true
			}
		}
		instructions[i] = ops
	}
}
