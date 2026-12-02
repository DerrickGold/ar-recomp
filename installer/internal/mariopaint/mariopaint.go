// Package mariopaint reads the music composer's instruments out of a Mario
// Paint ROM. It exists for one easter egg: an ActRaiser instrument pack that
// plays the game's music with those instruments. Nothing here is bundled;
// the samples come from the ROM the player supplies.
package mariopaint

import (
	"crypto/sha256"
	"encoding/binary"
	"fmt"
	"math"
)

// Size is the headerless ROM size.
const Size = 0x100000

// Digest identifies "Mario Paint (Japan, USA)". Every offset below was
// verified against this file only.
var Digest = [32]byte{0xe8, 0x42, 0xca, 0xc1, 0xa4, 0x30, 0x1b, 0xe1, 0x96, 0xf1, 0xe1, 0x37, 0xfb, 0xd1, 0xa1, 0x68, 0x66, 0xd5, 0xc9, 0x13, 0xf2, 0x4d, 0xbc, 0xa3, 0x13, 0xf4, 0xdd, 0x8b, 0xd7, 0x47, 0x2f, 0x45}

const (
	composerPack = 0xE0000 // upload chain: instrument table, directory, samples
	driverImage  = 0xC0000 // upload chain: driver with the composer's tables

	instrumentTable = 0x6E00
	sampleDirectory = 0x6C00
	iconInstruments = 0x254C
	noteTableOffset = 0x25A6
	noteTables      = 0x25C4
	finePitch       = 0x2687

	// The key that plays at recorded speed when an instrument's tuning
	// multiplier is 1.0. Driver note $80 is MIDI key 12.
	unityKey = 95.216
	// The composer staff's lowest note, B3.
	staffLowKey = 59
	// SampleRate is the rate every decoded sample is recorded at.
	SampleRate = 32000
)

// Icons are the composer's instruments in palette order.
var Icons = []string{"mario", "mushroom", "yoshi", "star", "flower", "game-boy", "dog", "cat", "pig", "swan", "baby", "plane", "boat", "car", "heart"}

// BoatCymbal names the extra sample the Boat uses for its upper notes.
const BoatCymbal = "boat-cymbal"

// Instrument is one decoded composer sample.
type Instrument struct {
	Name      string
	Frames    []int16
	LoopStart int // -1 for a one-shot; the loop always ends at len(Frames)
	// RootKey is the MIDI key (69 = 440 Hz) the sample sounds at when played
	// at SampleRate. Looped samples use their measured pitch. One-shot
	// samples use the key that reproduces the speed the composer plays them
	// at for each staff note.
	RootKey float64
	// Unity is the key the driver's own tuning plays at recorded speed. A
	// fixed-speed use (a drum) derives its speed from this.
	Unity float64
}

// Normalize strips a copier header and checks the ROM is the supported one.
func Normalize(rom []byte) ([]byte, error) {
	if len(rom) == Size+512 {
		rom = rom[512:]
	}
	if len(rom) != Size || sha256.Sum256(rom) != Digest {
		return nil, fmt.Errorf("not the supported Mario Paint (Japan, USA) ROM")
	}
	return rom, nil
}

// Extract decodes the fifteen composer instruments and the Boat cymbal.
func Extract(rom []byte) ([]Instrument, error) {
	rom, err := Normalize(rom)
	if err != nil {
		return nil, err
	}
	pack, err := loadChain(rom, composerPack)
	if err != nil {
		return nil, err
	}
	driver, err := loadChain(rom, driverImage)
	if err != nil {
		return nil, err
	}
	instruments := make([]Instrument, 0, len(Icons)+1)
	for icon, name := range Icons {
		number := int(driver[iconInstruments+icon])
		instrument, err := decodeInstrument(pack, number)
		if err != nil {
			return nil, fmt.Errorf("%s: %w", name, err)
		}
		instrument.Name = name
		if instrument.LoopStart >= 0 {
			instrument.RootKey = loopKey(instrument.Frames[instrument.LoopStart:])
		} else {
			low := int(driver[noteTables+int(driver[noteTableOffset+icon])]) - 0x80 + 12
			instrument.RootKey = instrument.Unity + float64(staffLowKey-low) - float64(driver[finePitch+icon])/256
		}
		instruments = append(instruments, instrument)
	}
	cymbal, err := decodeInstrument(pack, 0x10)
	if err != nil {
		return nil, fmt.Errorf("%s: %w", BoatCymbal, err)
	}
	cymbal.Name = BoatCymbal
	cymbal.RootKey = cymbal.Unity
	return append(instruments, cymbal), nil
}

// loadChain applies a sound-memory upload chain: records of length, address
// and data, ended by a zero length.
func loadChain(rom []byte, offset int) (*[0x10000]byte, error) {
	var memory [0x10000]byte
	for records := 0; records < 64; records++ {
		if offset+4 > len(rom) {
			break
		}
		length := int(binary.LittleEndian.Uint16(rom[offset:]))
		address := int(binary.LittleEndian.Uint16(rom[offset+2:]))
		if length == 0 {
			return &memory, nil
		}
		offset += 4
		if offset+length > len(rom) || address+length > len(memory) {
			break
		}
		copy(memory[address:], rom[offset:offset+length])
		offset += length
	}
	return nil, fmt.Errorf("malformed sound upload chain")
}

func decodeInstrument(memory *[0x10000]byte, number int) (Instrument, error) {
	entry := memory[instrumentTable+number*6:]
	directory := sampleDirectory + int(entry[0])*4
	start := int(binary.LittleEndian.Uint16(memory[directory:]))
	loop := int(binary.LittleEndian.Uint16(memory[directory+2:]))
	tune := float64(entry[4]) + float64(entry[5])/256
	if tune <= 0 {
		return Instrument{}, fmt.Errorf("instrument %#x has no tuning", number)
	}
	frames, loops, err := DecodeBRR(memory[:], start)
	if err != nil {
		return Instrument{}, err
	}
	instrument := Instrument{Frames: frames, LoopStart: -1, Unity: unityKey - 12*math.Log2(tune)}
	if loops {
		instrument.LoopStart = (loop - start) / 9 * 16
		if loop < start || instrument.LoopStart >= len(frames) {
			return Instrument{}, fmt.Errorf("instrument %#x loops outside its sample", number)
		}
	}
	return instrument, nil
}

// DecodeBRR decodes the SNES sample at start and reports whether its final
// block loops.
func DecodeBRR(memory []byte, start int) ([]int16, bool, error) {
	var frames []int16
	p1, p2 := 0, 0
	for address := start; address+9 <= len(memory); address += 9 {
		header := memory[address]
		shift, filter := int(header>>4), int(header>>2)&3
		for _, packed := range memory[address+1 : address+9] {
			for _, nibble := range [2]int{int(packed >> 4), int(packed & 15)} {
				if nibble >= 8 {
					nibble -= 16
				}
				sample := 0
				if shift <= 12 {
					sample = (nibble << shift) >> 1
				} else if nibble < 0 {
					sample = -2048
				}
				// p1 and p2 are the previous outputs halved, as on hardware.
				switch filter {
				case 1:
					sample += p1 + ((-p1) >> 4)
				case 2:
					sample += 2*p1 + ((-3 * p1) >> 5) - p2 + (p2 >> 4)
				case 3:
					sample += 2*p1 + ((-13 * p1) >> 6) - p2 + ((3 * p2) >> 4)
				}
				sample = max(-32768, min(32767, sample))
				output := int16(sample << 1)
				p2, p1 = p1, int(output)>>1
				frames = append(frames, output)
			}
		}
		if header&1 != 0 {
			return frames, header&2 != 0, nil
		}
		if len(frames) > 1<<20 {
			break
		}
	}
	return nil, false, fmt.Errorf("sample at %#x has no end block", start)
}

// loopKey returns the sounding key of a loop played at SampleRate: its lowest
// partial at or above a fifth of the strongest one.
func loopKey(loop []int16) float64 {
	n := len(loop)
	magnitudes := make([]float64, n/2+1)
	peak := 0.0
	for bin := 1; bin <= n/2; bin++ {
		var re, im float64
		for i, sample := range loop {
			angle := 2 * math.Pi * float64(bin) * float64(i) / float64(n)
			re += float64(sample) * math.Cos(angle)
			im -= float64(sample) * math.Sin(angle)
		}
		magnitudes[bin] = math.Hypot(re, im)
		peak = max(peak, magnitudes[bin])
	}
	for bin := 1; bin <= n/2; bin++ {
		if magnitudes[bin] >= 0.2*peak {
			return 69 + 12*math.Log2(SampleRate*float64(bin)/float64(n)/440)
		}
	}
	return 69
}
