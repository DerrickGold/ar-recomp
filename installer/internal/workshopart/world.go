package workshopart

import (
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"fmt"
	"image"
	"image/color"
	"image/png"

	"github.com/DerrickGold/ar-recomp/installer/internal/ar2rom"
)

// World holds only the unoccupied Mode 7 geography. The two games use
// different color encodings but share the same 128×128 grid of 8×8 tiles.
// Leave the sea transparent so the Builder can use one continuous ocean.
type World struct {
	PNG    []byte
	Digest string
}

func worldPNG(grid, tiles []byte, palette color.Palette) (*World, error) {
	land := image.NewPaletted(image.Rect(0, 0, 1024, 1024), palette)
	for i, tile := range grid {
		for y := 0; y < 8; y++ {
			src := int(tile)*64 + y*8
			dst := (i/128*8+y)*land.Stride + i%128*8
			copy(land.Pix[dst:dst+8], tiles[src:src+8])
		}
	}
	var encoded bytes.Buffer
	if err := png.Encode(&encoded, land); err != nil {
		return nil, err
	}
	return &World{encoded.Bytes(), fmt.Sprintf("%x", sha256.Sum256(encoded.Bytes()))}, nil
}

// Use the pristine map from SimWorldMap_Init. No simulation overlays,
// development tiers, building stamps or save data belong in this scene.
func extractWorld(rom []byte) (*World, error) {
	palette := make(color.Palette, 256)
	for i := range palette {
		palette[i] = snesColor(binary.LittleEndian.Uint16(rom[0xe3f93+2*i:]))
	}
	palette[0x10], palette[0x11] = color.Transparent, color.Transparent
	// Match the initial world flags in SimWorldMap_ComposeDeveloped:
	// the 8×8 patch at $0660 has not risen from the ocean yet.
	grid := bytes.Clone(rom[0x33341:0x37341])
	for row := 0; row < 8; row++ {
		clear(grid[0x660+128*row : 0x668+128*row])
	}
	return worldPNG(grid, rom[0x70000:0x74000], palette)
}

// ExtractAR2World mirrors Ar2WorldAtlas_Decode and the imported globe's
// ocean mask. Only terrain pixels leave the local import store.
func ExtractAR2World(rom []byte) (*World, error) {
	if len(rom) != ar2rom.Size {
		return nil, fmt.Errorf("invalid world pack size")
	}
	grid, err := unpack(rom, 0x041aa0, 16384)
	if err != nil {
		return nil, err
	}
	tiles, err := unpack(rom, 0x14de55, 16384)
	if err != nil {
		return nil, err
	}
	palette := make(color.Palette, 256)
	for i := range palette {
		// Direct color BBGGGRRR, without any tile-palette bits.
		palette[i] = snesColor(uint16((i&7)<<2 | (i&0x38)<<4 | (i&0xc0)<<7))
	}
	palette[0x80] = color.Transparent
	return worldPNG(grid, tiles, palette)
}
