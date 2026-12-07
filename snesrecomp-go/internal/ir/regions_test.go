package ir

import "testing"

func TestFindLoopsDistinguishesShapeAndMultipleEntries(t *testing.T) {
	makeFlow := func(pc uint32) RoutineFlow {
		return RoutineFlow{Entry: 0, Blocks: []FlowBlock{
			{PC: pc, M: 1, X: 1, Exit: FlowExit{Edges: []FlowEdge{{Kind: FlowNext, Target: 1}}}},
			{PC: pc + 2, M: 1, X: 1, Instructions: [][]Op{{CondBranch{Flag: ZF, TakeIf: 1}}},
				Exit: FlowExit{Edges: []FlowEdge{{Kind: FlowNext, Target: -1}, {Kind: FlowTaken, Target: 2}}}},
			{PC: pc + 4, M: 1, X: 1, Instructions: [][]Op{{Goto{}}},
				Exit: FlowExit{Edges: []FlowEdge{{Kind: FlowJump, Target: 1}}}},
		}}
	}
	left, right := makeFlow(0x008000), makeFlow(0x018000)
	l, r := FindLoops(left), FindLoops(right)
	if len(l) != 1 || len(r) != 1 || len(l[0].Entries) != 1 || l[0].Entries[0] != 1 ||
		l[0].Exits != 1 || l[0].Fingerprint == "" || l[0].Fingerprint != r[0].Fingerprint {
		t.Fatalf("expected matching single-entry loops, got %+v and %+v", l, r)
	}

	right.Blocks[1].Instructions[0][0] = CondBranch{Flag: ZF, TakeIf: 0}
	if changed := FindLoops(right)[0].Fingerprint; changed == "" || changed == l[0].Fingerprint {
		t.Fatal("changing a branch condition must change the fingerprint")
	}

	right.Blocks[0].Exit.Edges = append(right.Blocks[0].Exit.Edges, FlowEdge{Kind: FlowTaken, Target: 2})
	r = FindLoops(right)
	if len(r) != 1 || len(r[0].Entries) != 2 || r[0].Fingerprint != "" {
		t.Fatalf("multi-entry cycle was fingerprinted: %+v", r)
	}
}

func TestClosedRoutineFingerprintPreservesReturnContract(t *testing.T) {
	flow := func(pc uint32, long bool) RoutineFlow {
		operation := Return{SourcePC: &pc, Long: long}
		return RoutineFlow{Blocks: []FlowBlock{{
			PC: pc, M: 1, X: 1, Instructions: [][]Op{{operation}},
			Exit: FlowExit{Frame: CallerFrame, Return: &operation},
		}}}
	}
	first := ClosedRoutineFingerprint(flow(0x008000, false))
	second := ClosedRoutineFingerprint(flow(0x008010, false))
	long := ClosedRoutineFingerprint(flow(0x008010, true))
	if first == "" || first != second || first == long {
		t.Fatal("routine shapes must abstract location and preserve the kind of return")
	}
	opaque := flow(0x008020, false)
	opaque.Blocks[0].Exit.Opaque = true
	if ClosedRoutineFingerprint(opaque) != "" {
		t.Fatal("opaque return must not have a closed routine fingerprint")
	}
}

func TestClosedRoutineTemplateFingerprintKeepsOperandWidths(t *testing.T) {
	flow := func(value uint32, width int) RoutineFlow {
		returnOp := Return{}
		return RoutineFlow{Blocks: []FlowBlock{{
			M: 1, X: 1,
			Instructions: [][]Op{{ConstI{Value: value, Width: width, Out: Value{ID: 1}}}, {returnOp}},
			Exit:         FlowExit{Frame: CallerFrame, Return: &returnOp},
		}}}
	}
	a, b := flow(0x11, 1), flow(0x22, 1)
	if ClosedRoutineFingerprint(a) == ClosedRoutineFingerprint(b) {
		t.Fatal("exact fingerprints must retain literal values")
	}
	bound := ClosedRoutineTemplateFingerprint(a)
	if bound == "" || bound != ClosedRoutineTemplateFingerprint(b) {
		t.Fatal("template fingerprints must expose matching routines with different literal operands")
	}
	if bound == ClosedRoutineTemplateFingerprint(flow(0x11, 2)) {
		t.Fatal("template fingerprints must retain operand types")
	}
}
