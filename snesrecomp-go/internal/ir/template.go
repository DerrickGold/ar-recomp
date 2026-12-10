package ir

// Parameter is a typed operand of a straight-line instruction template.
// Width is measured in bytes, as with ConstI and the bus operations.
type Parameter struct {
	Slot, Width int
}

type ReadParameter struct {
	Parameter Parameter
	Out       Value
}

type Binding struct {
	Parameter Parameter
	Value     uint32
}

type Template struct {
	Ops      []Op
	Bindings []Binding
}

// BindTemplate factors immediates and directly computed addresses out of a
// straight-line sequence. Each slot is specialized on width. Bus-indirect
// address evaluation and control transfers retain their original lowering.
func BindTemplate(ops []Op) (Template, bool) {
	var template Template
	bindings := make(map[[2]uint32]Parameter)
	bind := func(width int, value uint32) Parameter {
		key := [2]uint32{uint32(width), value}
		if p, ok := bindings[key]; ok {
			return p
		}
		p := Parameter{Slot: len(template.Bindings), Width: width}
		bindings[key] = p
		template.Bindings = append(template.Bindings, Binding{p, value})
		return p
	}
	bindSegment := func(segment SegRef) (SegRef, bool) {
		switch segment.Kind {
		case Direct, AbsoluteBank, Stack:
			parameter := bind(2, uint32(uint16(segment.Offset)))
			segment.AddressParameter = &parameter
			segment.Offset = 0
		case WorkRAM:
			parameter := bind(4, segment.Offset)
			segment.AddressParameter = &parameter
			segment.Offset = 0
		case Long:
			var bank byte
			if segment.Bank != nil {
				bank = *segment.Bank
			}
			parameter := bind(4, uint32(bank)<<16|segment.Offset&0xffff)
			segment.AddressParameter = &parameter
			segment.Bank = nil
			segment.Offset = 0
		default:
			return segment, false
		}
		return segment, true
	}
	for _, operation := range ops {
		switch op := operation.(type) {
		case ConstI:
			operation = ReadParameter{Parameter: bind(op.Width, op.Value), Out: op.Out}
		case Read:
			segment, ok := bindSegment(op.Seg)
			if !ok {
				return Template{}, false
			}
			op.Seg = segment
			if op.SitePC != 0 {
				parameter := bind(4, op.SitePC)
				op.SitePC = 0
				op.SiteParameter = &parameter
			}
			operation = op
		case Write:
			segment, ok := bindSegment(op.Seg)
			if !ok {
				return Template{}, false
			}
			op.Seg = segment
			operation = op
		case ReadReg, WriteReg, SetFlag, SetNZ, Shift, ShiftRun, IncReg, Alu, Transfer, Nop:
		default:
			return Template{}, false
		}
		template.Ops = append(template.Ops, operation)
	}
	template.Ops = CanonicalValues(template.Ops)
	return template, true
}

// CanonicalValues renames instruction-local values in order of first use.
// It keeps operation types, dataflow and operand widths intact.
func CanonicalValues(ops []Op) []Op {
	result := make([]Op, 0, len(ops))
	values := make(map[int]Value)
	value := func(old Value) Value {
		if v, ok := values[old.ID]; ok {
			return v
		}
		v := Value{ID: len(values) + 1}
		values[old.ID] = v
		return v
	}
	for _, operation := range ops {
		switch op := operation.(type) {
		case ConstI:
			op.Out = value(op.Out)
			operation = op
		case ReadParameter:
			op.Out = value(op.Out)
			operation = op
		case Read:
			op.Out = value(op.Out)
			operation = op
		case ReadReg:
			op.Out = value(op.Out)
			operation = op
		case Write:
			op.Src = value(op.Src)
			operation = op
		case WriteReg:
			op.Src = value(op.Src)
			operation = op
		case SetNZ:
			op.Src = value(op.Src)
			operation = op
		case Alu:
			op.LHS, op.RHS = value(op.LHS), value(op.RHS)
			if op.Out != nil {
				out := value(*op.Out)
				op.Out = &out
			}
			operation = op
		case Shift:
			op.Src, op.Out = value(op.Src), value(op.Out)
			operation = op
		case BitTest:
			op.Operand = value(op.Operand)
			operation = op
		case Push:
			op.Src = value(op.Src)
			operation = op
		case Pull:
			op.Out = value(op.Out)
			operation = op
		}
		result = append(result, operation)
	}
	return result
}
