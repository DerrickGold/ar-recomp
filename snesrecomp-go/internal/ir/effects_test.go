package ir

import "testing"

func TestRemoveOverwrittenNZRespectsObservability(t *testing.T) {
	nz := SetNZ{Src: Value{ID: 1}, Width: 1}
	original := []Op{ConstI{Value: 4, Width: 1, Out: nz.Src}, nz}
	instructions := [][]Op{
		original,
		{WriteReg{Reg: X, Src: nz.Src}},
		{nz},
		{Write{Seg: SegRef{Kind: AbsoluteBank, Offset: 0x420b}, Src: nz.Src, Width: 1}},
		{nz},
		{ReadReg{Reg: P, Out: Value{ID: 2}}},
		{nz},
	}
	RemoveOverwrittenNZ(instructions)
	if len(original) != 2 || len(instructions[0]) != 1 {
		t.Fatalf("did not remove overwritten N/Z independently of the stored input: %v", instructions)
	}
	for _, i := range []int{2, 4, 6} {
		if len(instructions[i]) != 1 || instructions[i][0] != nz {
			t.Fatalf("lost observable status at instruction %d: %v", i, instructions)
		}
	}
}

func TestBindTemplateCanonicalOperandsAndOrderedBus(t *testing.T) {
	makeOps := func(input, a, b uint32, id int) []Op {
		v := Value{ID: id}
		return []Op{
			ConstI{Value: input, Width: 1, Out: v},
			Write{Src: v, Width: 1, Seg: SegRef{Kind: AbsoluteBank, Offset: a}},
			Write{Src: v, Width: 1, Seg: SegRef{Kind: AbsoluteBank, Offset: b}},
		}
	}
	first, ok := BindTemplate(makeOps(0x12, 0x2100, 0x2101, 9))
	second, other := BindTemplate(makeOps(0x34, 0x2115, 0x2116, 37))
	if !ok || !other || OperationKey(first.Ops) != OperationKey(second.Ops) {
		t.Fatalf("failed to share operation shape: %#v %#v", first, second)
	}
	if len(first.Bindings) != 3 || first.Bindings[1].Value != 0x2100 || first.Bindings[2].Value != 0x2101 ||
		first.Ops[1].(Write).Seg.AddressParameter.Slot != 1 ||
		first.Ops[2].(Write).Seg.AddressParameter.Slot != 2 {
		t.Fatalf("lost ordered bus inputs: %#v", first)
	}
	if _, ok := BindTemplate([]Op{Read{Seg: SegRef{Kind: DPIndirect}, Width: 1}}); ok {
		t.Fatal("bound a bus-indirect address without a defined evaluation order")
	}
	if _, ok := BindTemplate([]Op{Call{}}); ok {
		t.Fatal("placed an activation boundary in a straight-line template")
	}
}
