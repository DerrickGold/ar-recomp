package emitter

import "github.com/DerrickGold/snesrecomp-go/internal/ir"

const callWidthMask = 0x30 // the 65816 P register's M and X bits

// blockCallWidths tracks only status writes emitted in the current CFG block.
// Its zero value makes no assumptions about the state at any block entry.
type blockCallWidths struct {
	known uint8
	set   uint8
}

func (w blockCallWidths) markCalls(ops []ir.Op) {
	if w.known != callWidthMask {
		return
	}
	for i, operation := range ops {
		call, ok := operation.(ir.Call)
		if ok && call.Target != nil && !call.Indirect &&
			call.EntryM == (w.set>>5)&1 && call.EntryX == (w.set>>4)&1 {
			call.ProvenMX = true
			ops[i] = call
		}
	}
}

func (w *blockCallWidths) step(ops []ir.Op) {
	for _, operation := range ops {
		switch op := operation.(type) {
		case ir.RepFlags:
			mask := op.Mask & callWidthMask
			w.known |= mask
			w.set &^= mask
		case ir.SepFlags:
			mask := op.Mask & callWidthMask
			w.known |= mask
			w.set |= mask
		case ir.ConstI, ir.ReadReg, ir.Alu, ir.Shift, ir.BitTest, ir.SetNZ,
			ir.ExchangeAccumulatorBytes, ir.Nop:
			// These operations leave the M and X mirrors alone.
		case ir.SetFlag:
			switch op.Flag {
			case ir.C, ir.V, ir.N, ir.ZF, ir.I, ir.DF:
				continue
			}
			*w = blockCallWidths{}
		case ir.WriteReg:
			switch op.Reg {
			case ir.A, ir.X, ir.Y:
				continue
			}
			*w = blockCallWidths{}
		default:
			// Status restores, calls and bus operations can depend on
			// state outside this block. New IR operations default to unknown.
			*w = blockCallWidths{}
		}
	}
}
