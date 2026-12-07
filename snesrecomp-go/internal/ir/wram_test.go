package ir

import "testing"

func TestResolveLongWRAMAtPhysicalBoundary(t *testing.T) {
	bank7E, bank7F := byte(0x7e), byte(0x7f)
	index := X
	ops := []Op{
		Read{Width: 2, Seg: SegRef{Kind: Long, Bank: &bank7E, Offset: 0xffff}},
		Write{Width: 2, Seg: SegRef{Kind: Long, Bank: &bank7F, Offset: 0xffff}},
		Read{Width: 1, Seg: SegRef{Kind: Long, Bank: &bank7F, Offset: 0xffff}},
		Read{Width: 2, Seg: SegRef{Kind: Long, Bank: &bank7E, Offset: 0xffff, Index: &index}},
		Read{Width: 2, Seg: SegRef{Kind: Long, Bank: &bank7F, Offset: 1, Index: &index}},
	}
	ResolveLongWRAM(ops)
	if got := ops[0].(Read).Seg; got.Kind != WorkRAM || got.Offset != 0xffff {
		t.Errorf("word spanning two WRAM banks: %+v", got)
	}
	if got := ops[1].(Write).Seg; got.Kind != Long {
		t.Errorf("word spanning WRAM and another bus region: %+v", got)
	}
	if got := ops[2].(Read).Seg; got.Kind != WorkRAM || got.Offset != 0x1ffff {
		t.Errorf("last WRAM byte: %+v", got)
	}
	if got := ops[3].(Read).Seg; got.Kind != WorkRAM || got.Index != &index {
		t.Errorf("entire indexed range is in WRAM: %+v", got)
	}
	if got := ops[4].(Read).Seg; got.Kind != Long {
		t.Errorf("indexed access has an unproved address: %+v", got)
	}
}
