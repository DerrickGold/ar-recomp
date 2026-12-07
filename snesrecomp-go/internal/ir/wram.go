package ir

// ResolveLongWRAM classifies transfers whose entire access maps to WRAM.
// Keep the offset in the 128 KiB physical array, including $7E:FFFF words. For indexed accesses, prove the whole range
// using the 16-bit index bound.
// A word at $7F:FFFF crosses out of WRAM and retains normal bus semantics.
func ResolveLongWRAM(ops []Op) {
	resolve := func(seg SegRef, width int) (SegRef, bool) {
		if seg.Kind != Long || seg.Bank == nil ||
			seg.AddressParameter != nil || seg.Offset > 0xffff || (width != 1 && width != 2) {
			return seg, false
		}
		bank := *seg.Bank
		if bank != 0x7e && bank != 0x7f {
			return seg, false
		}
		offset := uint32(bank-0x7e)<<16 | seg.Offset
		last := offset + uint32(width) - 1
		if seg.Index != nil {
			if *seg.Index != X && *seg.Index != Y {
				return seg, false
			}
			last += 0xffff
		}
		if last >= 0x20000 {
			return seg, false
		}
		return SegRef{Kind: WorkRAM, Offset: offset, Index: seg.Index}, true
	}
	for i, operation := range ops {
		switch op := operation.(type) {
		case Read:
			if op.SitePC == 0 && op.SiteParameter == nil {
				if seg, ok := resolve(op.Seg, op.Width); ok {
					op.Seg = seg
					ops[i] = op
				}
			}
		case Write:
			if seg, ok := resolve(op.Seg, op.Width); ok {
				op.Seg = seg
				ops[i] = op
			}
		}
	}
}
