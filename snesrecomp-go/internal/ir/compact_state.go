package ir

// CompactState specializes operations using facts established by emitted IR in
// one block. A decoded M/X variant alone is not proof of the live status: an
// equivalent variant or a game hook can enter the same body with another mode.
type CompactState struct {
	m, x     int
	a, d, db knownValue
	values   map[Value]knownValue
}

type knownValue struct {
	value uint16
	known bool
	byte  bool // The value is in [0, 255], even when its exact bits are unknown.
}

func constantValue(value uint16) knownValue {
	return knownValue{value: value, known: true, byte: value <= 0xff}
}

// Specialize updates facts in execution order, including across operations of
// one guest instruction. Any callback-capable operation drops the facts.
func (s *CompactState) Specialize(ops []Op) {
	for i, operation := range ops {
		switch op := operation.(type) {
		case ConstI:
			value := uint16(op.Value)
			if op.Width == 1 {
				value = uint16(uint8(value))
			}
			if op.Width == 1 || op.Width == 2 {
				s.remember(op.Out, constantValue(value))
			}
		case ReadReg:
			switch op.Reg {
			case A:
				s.remember(op.Out, s.a)
			case D:
				s.remember(op.Out, s.d)
			case DB:
				s.remember(op.Out, s.db)
			case X, Y:
				s.remember(op.Out, knownValue{byte: s.x == 1})
			case B, S, PB, P, M, XF, E, N, V, ZF, C, I, DF:
				// The value is unused by this proof.
			default:
				*s = CompactState{}
			}
		case Read:
			if seg, ok := s.workRAM(op); ok {
				op.Seg = seg
				ops[i] = op
			} else if op.Seg.Kind != WorkRAM {
				*s = CompactState{}
			}
			if op.Width == 1 {
				s.remember(op.Out, knownValue{byte: true})
			}
		case WriteReg:
			value := s.values[op.Src]
			switch op.Reg {
			case A:
				op.Width = s.m
				s.a = accumulatorWrite(s.a, value, s.m)
			case X, Y:
				op.Width = s.x
				if value.byte {
					// A narrow result is already zero extended in either X mode.
					op.Width = 2
				}
			case D:
				s.d = value
			case DB:
				s.db = knownValue{}
				if value.known {
					s.db = constantValue(uint16(uint8(value.value)))
				}
			default:
				*s = CompactState{}
			}
			ops[i] = op
		case RepFlags:
			s.setWidths(op.Mask, 2)
		case SepFlags:
			s.setWidths(op.Mask, 1)
		case Transfer:
			switch op.Destination {
			case D:
				s.d = knownValue{}
				if op.Source == A {
					s.d = s.a
				}
			case A:
				s.a = knownValue{}
				if op.Source == D {
					s.a = s.d
				}
			case X, Y:
				// The transfer obeys live X and preserves all tracked facts.
			default:
				*s = CompactState{}
			}
		case BlockMove:
			// The loop can run bus hooks, but assigns DB after the final access.
			// In particular, do not assume that X/Y are still eight-bit values.
			*s = CompactState{db: constantValue(uint16(op.DestinationBank))}
		case Alu, Shift, BitTest, SetNZ, Nop:
			// These change only temporaries and ordinary status bits.
		case SetFlag:
			switch op.Flag {
			case C, V, N, ZF, I, DF:
			default:
				*s = CompactState{}
			}
		default:
			*s = CompactState{}
		}
	}
	// Lowered temporary values have no consumers in the next guest instruction.
	clear(s.values)
}

func (s *CompactState) remember(id Value, value knownValue) {
	if !value.known && !value.byte {
		return
	}
	if s.values == nil {
		s.values = make(map[Value]knownValue)
	}
	s.values[id] = value
}

func (s *CompactState) setWidths(mask byte, width int) {
	if mask&0x20 != 0 {
		s.m = width
	}
	if mask&0x10 != 0 {
		s.x = width
	}
}

func accumulatorWrite(previous, value knownValue, width int) knownValue {
	if width == 2 {
		return value
	}
	if width == 1 && previous.known && value.known {
		return constantValue(previous.value&0xff00 | value.value&0xff)
	}
	return knownValue{}
}

func (s CompactState) workRAM(op Read) (SegRef, bool) {
	seg := op.Seg
	if op.SitePC != 0 || op.SiteParameter != nil || seg.AddressParameter != nil ||
		seg.Offset > 0xffff || (op.Width != 1 && op.Width != 2) {
		return SegRef{}, false
	}
	base, limit := seg.Offset, uint32(0x2000)
	var bank uint16
	switch seg.Kind {
	case Direct:
		if !s.d.known {
			return SegRef{}, false
		}
		base = uint32(uint16(seg.Offset + uint32(s.d.value)))
	case AbsoluteBank:
		if !s.db.known {
			return SegRef{}, false
		}
		bank = s.db.value
	case Long:
		if seg.Bank == nil {
			return SegRef{}, false
		}
		bank = uint16(*seg.Bank)
	default:
		return SegRef{}, false
	}

	switch {
	case bank == 0x7e || bank == 0x7f:
		base += uint32(bank-0x7e) << 16
		limit = 0x20000
	case bank&0x40 != 0:
		return SegRef{}, false
	}

	last := base + uint32(op.Width) - 1
	if seg.Index != nil {
		if *seg.Index != X && *seg.Index != Y {
			return SegRef{}, false
		}
		if s.x == 1 {
			last += 0xff
		} else {
			last += 0xffff
		}
	}
	if last >= limit {
		return SegRef{}, false
	}
	return SegRef{Kind: WorkRAM, Offset: base, Index: seg.Index}, true
}
