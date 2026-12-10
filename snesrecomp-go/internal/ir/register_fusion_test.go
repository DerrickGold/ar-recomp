package ir

import "testing"

func TestRegisterFusionRequiresTheSamePureOperation(t *testing.T) {
	a := Value{1}
	b := Value{2}
	shift := []Op{ReadReg{Reg: A, Out: a}, Shift{Kind: ASL, Src: a, Width: 2, Out: b}, WriteReg{Reg: A, Src: b}}
	rot := append([]Op(nil), shift...)
	rot[1] = Shift{Kind: ROL, Src: a, Width: 2, Out: b}
	bus := append([]Op(nil), shift...)
	bus[0] = Read{Width: 2, Out: a}
	differentWrite := append([]Op(nil), shift...)
	differentWrite[2] = WriteReg{Reg: A, Src: b, Width: 1}
	for _, tc := range []struct {
		name   string
		first  []Op
		second []Op
	}{
		{"rotate reads carry", rot, rot},
		{"bus is observable", bus, shift},
		{"write width changed", shift, differentWrite},
		{"different index register", []Op{IncReg{Reg: X, Delta: 1}}, []Op{IncReg{Reg: Y, Delta: 1}}},
	} {
		t.Run(tc.name, func(t *testing.T) {
			if result, ok := FuseRegisterRun([][]Op{tc.first, tc.second}); ok {
				t.Fatalf("unexpected fusion of %T", result)
			}
		})
	}
}
