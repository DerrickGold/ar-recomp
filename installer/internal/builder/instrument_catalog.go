package builder

import (
	_ "embed"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"regexp"
	"strings"
)

// instruments.json is the single list of the samples the original sound
// driver plays: a stable name for packs to target, the content identity the
// runtime recognises the sample by, and the pitch and level it has natively.
// It holds no ROM data.
//
// An identity is FNV-1a 64 over the sample's BRR bytes through its end block
// and its 16-bit loop offset; see development/specs/ar-recomp-instrument-packs.md.
//
//go:embed assets/instruments.json
var instrumentCatalogJSON []byte

type instrumentSample struct {
	Name  string   `json:"name"`
	Label string   `json:"label"`
	IDs   []string `json:"ids"`
	// Bank is "common" for the samples every song shares with sound effects
	// and "song" for samples loaded per song.
	Bank string `json:"bank"`
	// Kind is "instrument", "percussion" or "effect". Packs cannot target
	// effects.
	Kind string `json:"kind"`
	// RootKey is the key (69 = 440 Hz) the sample sounds at when the driver
	// plays it at recorded speed.
	RootKey   float64 `json:"root_key"`
	Frames    int     `json:"frames"`
	LoopStart *int    `json:"loop_start,omitempty"`
	// RMS is the level of the sample's loudest 1024-frame stretch, on a
	// full scale of 1.
	RMS float64 `json:"rms"`
}

const (
	maxModInstruments     = 64
	maxInstrumentWAVBytes = 4 << 20
)

var (
	instrumentNamePattern = regexp.MustCompile(`^[a-z0-9][a-z0-9-]{0,31}$`)
	instrumentIDPattern   = regexp.MustCompile(`^[0-9a-f]{16}$`)
	instrumentCatalog     = loadInstrumentCatalog()
)

func loadInstrumentCatalog() map[string]instrumentSample {
	var samples []instrumentSample
	if err := json.Unmarshal(instrumentCatalogJSON, &samples); err != nil {
		panic(fmt.Errorf("embedded instrument catalog: %w", err))
	}
	catalog := make(map[string]instrumentSample, len(samples))
	for _, sample := range samples {
		valid := instrumentNamePattern.MatchString(sample.Name) && len(sample.IDs) > 0 && len(sample.IDs) <= 4 &&
			(sample.Bank == "common" || sample.Bank == "song") &&
			(sample.Kind == "instrument" || sample.Kind == "percussion" || sample.Kind == "effect")
		for _, id := range sample.IDs {
			valid = valid && instrumentIDPattern.MatchString(id)
		}
		if _, duplicate := catalog[sample.Name]; duplicate || !valid {
			panic(fmt.Errorf("instrument catalog entry %q is invalid", sample.Name))
		}
		catalog[sample.Name] = sample
	}
	return catalog
}

// modInstrument replaces one catalogued sample with a WAV from the archive.
type modInstrument struct {
	Sample string `json:"sample"`
	File   string `json:"file"`
	// RootKey is the key the file sounds at when played at its own rate.
	// Omitted, the file is played at the speed relation of the original.
	RootKey   *float64 `json:"root_key,omitempty"`
	LoopStart *uint32  `json:"loop_start,omitempty"`
	LoopEnd   *uint32  `json:"loop_end,omitempty"`
	Gain      *int     `json:"gain,omitempty"`
	// Scope is "music" (default), "sfx" or "all".
	Scope string `json:"scope,omitempty"`
	// Interpolation is "cubic" (default) or "gaussian".
	Interpolation string `json:"interpolation,omitempty"`
}

func (payload modPayload) validateInstruments() error {
	if len(payload.Tracks) != 0 || payload.Artwork != "" || payload.Manual != "" ||
		len(payload.Instruments) == 0 || len(payload.Instruments) > maxModInstruments {
		return fmt.Errorf("an instrument pack needs between 1 and %d instruments and no other assets", maxModInstruments)
	}
	seen := make(map[string]bool, len(payload.Instruments))
	for _, instrument := range payload.Instruments {
		sample, known := instrumentCatalog[instrument.Sample]
		if !known || sample.Kind == "effect" {
			return fmt.Errorf("unknown instrument %q", instrument.Sample)
		}
		if seen[instrument.Sample] {
			return fmt.Errorf("duplicate instrument %q", instrument.Sample)
		}
		seen[instrument.Sample] = true
		if !validModAsset(instrument.File, ".wav") {
			return fmt.Errorf("%s needs a WAV file in the archive", instrument.Sample)
		}
		if instrument.RootKey != nil && (*instrument.RootKey < 0 || *instrument.RootKey > 127) {
			return fmt.Errorf("%s root key must be between 0 and 127", instrument.Sample)
		}
		if (instrument.LoopStart == nil) != (instrument.LoopEnd == nil) ||
			(instrument.LoopEnd != nil && *instrument.LoopEnd <= *instrument.LoopStart) {
			return fmt.Errorf("%s needs both loop points, with the end after the start", instrument.Sample)
		}
		if instrument.Gain != nil && (*instrument.Gain < 0 || *instrument.Gain > 400) {
			return fmt.Errorf("%s gain must be between 0 and 400", instrument.Sample)
		}
		switch instrument.Scope {
		case "", "music", "sfx", "all":
		default:
			return fmt.Errorf("%s scope must be music, sfx or all", instrument.Sample)
		}
		switch instrument.Interpolation {
		case "", "cubic", "gaussian":
		default:
			return fmt.Errorf("%s interpolation must be cubic or gaussian", instrument.Sample)
		}
	}
	return nil
}

// copyModInstrument copies a WAV after checking it is what the runtime
// plays: PCM, 16-bit, mono, 8 to 96 kHz, with sample data.
func copyModInstrument(out io.Writer, source io.Reader) error {
	data, err := io.ReadAll(io.LimitReader(source, maxInstrumentWAVBytes+1))
	if err != nil {
		return err
	}
	if len(data) > maxInstrumentWAVBytes {
		return fmt.Errorf("instrument sample exceeds %d MiB", maxInstrumentWAVBytes>>20)
	}
	if err := validateInstrumentWAV(data); err != nil {
		return err
	}
	_, err = out.Write(data)
	return err
}

func validateInstrumentWAV(data []byte) error {
	if len(data) < 44 || string(data[:4]) != "RIFF" || string(data[8:12]) != "WAVE" {
		return fmt.Errorf("instrument sample is not a WAV file")
	}
	format := false
	for offset := 12; offset+8 <= len(data); {
		length := int(binary.LittleEndian.Uint32(data[offset+4:]))
		body := offset + 8
		if length < 0 || length > len(data)-body {
			break
		}
		switch string(data[offset : offset+4]) {
		case "fmt ":
			if length < 16 {
				return fmt.Errorf("instrument sample has a short format chunk")
			}
			rate := binary.LittleEndian.Uint32(data[body+4:])
			if binary.LittleEndian.Uint16(data[body:]) != 1 || binary.LittleEndian.Uint16(data[body+2:]) != 1 ||
				binary.LittleEndian.Uint16(data[body+14:]) != 16 || rate < 8000 || rate > 96000 {
				return fmt.Errorf("instrument sample must be 16-bit mono PCM at 8 to 96 kHz")
			}
			format = true
		case "data":
			if !format || length < 2 {
				return fmt.Errorf("instrument sample has no audio")
			}
			return nil
		}
		offset = body + length + length&1
	}
	return fmt.Errorf("instrument sample has no audio")
}

// writeModInstrumentSections writes one runtime section per instrument of the
// active pack, with the identities, native pitch and bank resolved from the
// catalog so the runtime needs no catalog of its own.
func writeModInstrumentSections(out *strings.Builder, pack *installedMod) {
	for index, instrument := range pack.Instruments {
		sample := instrumentCatalog[instrument.Sample]
		fmt.Fprintf(out, "\n[instrument:%s]\nids = %s\nfile = mods-cache/%s\nnative_root_key = %g\nbank = %s\n",
			instrument.Sample, strings.Join(sample.IDs, ","), pack.cacheFilename(pack.digest, index), sample.RootKey, sample.Bank)
		if instrument.RootKey != nil {
			fmt.Fprintf(out, "root_key = %g\n", *instrument.RootKey)
		}
		if instrument.LoopEnd != nil {
			fmt.Fprintf(out, "loop_start = %d\nloop_end = %d\n", *instrument.LoopStart, *instrument.LoopEnd)
		}
		if instrument.Gain != nil {
			fmt.Fprintf(out, "gain = %d\n", *instrument.Gain)
		}
		if instrument.Scope != "" {
			fmt.Fprintf(out, "scope = %s\n", instrument.Scope)
		}
		if instrument.Interpolation != "" {
			fmt.Fprintf(out, "interpolation = %s\n", instrument.Interpolation)
		}
	}
}
