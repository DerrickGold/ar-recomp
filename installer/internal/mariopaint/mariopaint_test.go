package mariopaint

import (
	"math"
	"os"
	"testing"
)

func TestDecodeBRRFilters(t *testing.T) {
	// Block 1: shift 12, filter 0, nibbles +1 then -1. Block 2: filter 1,
	// zero nibbles, end+loop: each output is 15/16 of the one before.
	memory := make([]byte, 64)
	memory[0] = 0xC0
	memory[1] = 0x1F
	memory[9] = 0xC7
	frames, loops, err := DecodeBRR(memory, 0)
	if err != nil || !loops || len(frames) != 32 {
		t.Fatalf("decode: %v loops=%v frames=%d", err, loops, len(frames))
	}
	if frames[0] != 4096 || frames[1] != -4096 || frames[2] != 0 {
		t.Fatalf("filter 0 frames = %v", frames[:3])
	}
	memory[1], memory[8] = 0, 0x01 // last sample of block 1 is +4096
	frames, _, _ = DecodeBRR(memory, 0)
	if frames[15] != 4096 || frames[16] != 3840 || frames[17] != 3600 {
		t.Fatalf("filter 1 frames = %v", frames[15:18])
	}
	if _, _, err := DecodeBRR(make([]byte, 32), 0); err == nil {
		t.Fatal("a stream with no end block must fail")
	}
}

func TestLoopKey(t *testing.T) {
	loop := make([]int16, 64)
	for i := range loop {
		loop[i] = int16(10000 * math.Sin(2*math.Pi*2*float64(i)/64))
	}
	want := 69 + 12*math.Log2(1000.0/440)
	if got := loopKey(loop); math.Abs(got-want) > 1e-6 {
		t.Fatalf("loop key = %v, want %v", got, want)
	}
}

func TestNormalizeRejectsOtherROMs(t *testing.T) {
	if _, err := Normalize(make([]byte, Size)); err == nil {
		t.Fatal("an unknown ROM must be rejected")
	}
}

// TestExtractROM runs only when AR_MARIOPAINT_ROM points at the ROM.
func TestExtractROM(t *testing.T) {
	path := os.Getenv("AR_MARIOPAINT_ROM")
	if path == "" {
		t.Skip("AR_MARIOPAINT_ROM is not set")
	}
	rom, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	instruments, err := Extract(rom)
	if err != nil {
		t.Fatal(err)
	}
	want := map[string]struct {
		frames int
		looped bool
		root   float64
	}{
		"mario": {1104, true, 89.18}, "mushroom": {4496, false, 96.05}, "yoshi": {4768, false, 96.05},
		"star": {2096, true, 95.21}, "flower": {2384, true, 76.19}, "game-boy": {320, true, 67.35},
		"dog": {1744, false, 99.49}, "cat": {9504, false, 74.05}, "pig": {1376, false, 95.77},
		"swan": {8000, false, 72.05}, "baby": {10272, false, 81.37}, "plane": {3392, true, 64.19},
		"boat": {2176, false, 74.05}, "car": {320, true, 55.35}, "heart": {4464, true, 35.21},
	}
	if len(instruments) != len(want)+1 {
		t.Fatalf("got %d instruments", len(instruments))
	}
	for _, instrument := range instruments[:len(want)] {
		expected := want[instrument.Name]
		if len(instrument.Frames) != expected.frames || (instrument.LoopStart >= 0) != expected.looped || math.Abs(instrument.RootKey-expected.root) > 0.01 {
			t.Errorf("%s: frames=%d loop=%d root=%.2f, want %+v", instrument.Name, len(instrument.Frames), instrument.LoopStart, instrument.RootKey, expected)
		}
	}
}
