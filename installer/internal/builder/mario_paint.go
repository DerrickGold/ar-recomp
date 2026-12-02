package builder

import (
	"archive/zip"
	"bytes"
	_ "embed"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"math"
	"os"
	"path/filepath"
	"slices"

	"github.com/DerrickGold/ar-recomp/installer/internal/mariopaint"
)

// The Mario Paint easter egg: a player who selects a Mario Paint ROM gets an
// instrument pack that plays ActRaiser's music with the Mario Paint music
// composer's instruments. The pack is generated on the player's machine from
// their ROM and is never bundled or offered for export.
const marioPaintModID = "mario-paint-composer"

// marioPaintROMID is the ROM checklist entry that appears once the ROM has
// been recognised. It is not a supported game release and is never listed
// before then.
const marioPaintROMID = "mario-paint"

// mario-paint-instruments.json assigns a composer icon to each catalogued
// ActRaiser sample. A melodic assignment keeps the written pitch. A drum
// assignment plays the icon at the speed the composer uses for composer_key
// whenever the game plays the drum at native_key.
//
//go:embed assets/mario-paint-instruments.json
var marioPaintAssignmentsJSON []byte

type marioPaintAssignment struct {
	Sample      string   `json:"sample"`
	Icon        string   `json:"icon"`
	RootKey     *float64 `json:"root_key,omitempty"`
	Transpose   float64  `json:"transpose,omitempty"`
	NativeKey   *int     `json:"native_key,omitempty"`
	ComposerKey *int     `json:"composer_key,omitempty"`
	Gain        float64  `json:"gain,omitempty"`
}

func marioPaintAssignments() ([]marioPaintAssignment, error) {
	var assignments []marioPaintAssignment
	if err := json.Unmarshal(marioPaintAssignmentsJSON, &assignments); err != nil {
		return nil, fmt.Errorf("embedded Mario Paint assignments: %w", err)
	}
	return assignments, nil
}

// loudestWindowRMS is the level measure the instrument catalog uses: the RMS
// of the loudest 1024-frame stretch, on a full scale of 1. It tracks what is
// heard on short notes, where a plucked or struck sample never reaches its
// quiet tail.
func loudestWindowRMS(frames []int16) float64 {
	const window = 1024
	if len(frames) == 0 {
		return 0
	}
	sum, loudest := 0.0, 0.0
	for i, frame := range frames {
		sum += float64(frame) * float64(frame)
		if i >= window {
			old := float64(frames[i-window])
			sum -= old * old
		}
		if i >= window-1 || i == len(frames)-1 {
			loudest = math.Max(loudest, sum/float64(minInt(i+1, window)))
		}
	}
	return math.Sqrt(loudest) / 32768
}

// softLimit keeps a sample inside 16 bits: unchanged up to three quarters of
// full scale, then curving smoothly toward full scale.
func softLimit(value float64) float64 {
	const knee, ceiling = 0.75 * 32767, 32767.0
	magnitude := math.Abs(value)
	if magnitude <= knee {
		return value
	}
	return math.Copysign(knee+(ceiling-knee)*math.Tanh((magnitude-knee)/(ceiling-knee)), value)
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}

func wavBytes(frames []int16, rate int) []byte {
	data := make([]byte, 44+2*len(frames))
	copy(data, "RIFF")
	binary.LittleEndian.PutUint32(data[4:], uint32(36+2*len(frames)))
	copy(data[8:], "WAVEfmt ")
	binary.LittleEndian.PutUint32(data[16:], 16)
	binary.LittleEndian.PutUint16(data[20:], 1)
	binary.LittleEndian.PutUint16(data[22:], 1)
	binary.LittleEndian.PutUint32(data[24:], uint32(rate))
	binary.LittleEndian.PutUint32(data[28:], uint32(2*rate))
	binary.LittleEndian.PutUint16(data[32:], 2)
	binary.LittleEndian.PutUint16(data[34:], 16)
	copy(data[36:], "data")
	binary.LittleEndian.PutUint32(data[40:], uint32(2*len(frames)))
	for i, frame := range frames {
		binary.LittleEndian.PutUint16(data[44+2*i:], uint16(frame))
	}
	return data
}

// writeMarioPaintMod writes the instrument pack generated from rom.
func writeMarioPaintMod(out io.Writer, rom []byte) error {
	extracted, err := mariopaint.Extract(rom)
	if err != nil {
		return err
	}
	assignments, err := marioPaintAssignments()
	if err != nil {
		return err
	}
	icons := make(map[string]mariopaint.Instrument, len(extracted))
	for _, instrument := range extracted {
		icons[instrument.Name] = instrument
	}
	archive := zip.NewWriter(out)
	payload := modPayload{Format: 1, Type: instrumentModType, ID: marioPaintModID, Game: modGameID}
	for _, assignment := range assignments {
		sample, known := instrumentCatalog[assignment.Sample]
		icon, found := icons[assignment.Icon]
		if !known || !found {
			return fmt.Errorf("Mario Paint assignment %s -> %s is not resolvable", assignment.Sample, assignment.Icon)
		}
		root := icon.RootKey - assignment.Transpose
		switch {
		case assignment.RootKey != nil:
			root = *assignment.RootKey - assignment.Transpose
		case assignment.NativeKey != nil && assignment.ComposerKey != nil:
			root = icon.Unity + float64(*assignment.NativeKey-*assignment.ComposerKey)
		}
		root = math.Round(root*100) / 100
		if root < 0 || root > 127 {
			return fmt.Errorf("Mario Paint assignment %s has root key %.2f", assignment.Sample, root)
		}
		// Match the level of the sample being replaced. A composer sample
		// with one tall transient would otherwise be held far below that
		// level, so peaks past the knee are rounded off instead of the whole
		// sample being turned down.
		scale := 1.0
		if level := loudestWindowRMS(icon.Frames); level > 0 && sample.RMS > 0 {
			scale = sample.RMS / level
		}
		if assignment.Gain > 0 {
			scale *= assignment.Gain
		}
		frames := make([]int16, len(icon.Frames))
		for i, frame := range icon.Frames {
			frames[i] = int16(math.Round(softLimit(float64(frame) * scale)))
		}
		name := "samples/" + assignment.Sample + ".wav"
		member, err := archive.CreateHeader(&zip.FileHeader{Name: name, Method: zip.Deflate})
		if err != nil {
			return err
		}
		if _, err := member.Write(wavBytes(frames, mariopaint.SampleRate)); err != nil {
			return err
		}
		// The SNES filter keeps the instruments sounding as they do in
		// Mario Paint.
		entry := modInstrument{Sample: assignment.Sample, File: name, RootKey: &root, Interpolation: "gaussian"}
		if icon.LoopStart >= 0 {
			start, end := uint32(icon.LoopStart), uint32(len(icon.Frames))
			entry.LoopStart, entry.LoopEnd = &start, &end
		}
		payload.Instruments = append(payload.Instruments, entry)
	}
	return finishModArchive(archive, modMetadata{
		Name:        "Mario Paint Composer",
		Version:     "1",
		Author:      "Generated from your Mario Paint ROM",
		Description: "Plays the game's music with the instruments of the Mario Paint music composer. Generated on this computer; it cannot be shared.",
	}, payload, nil)
}

// marioPaintROM reports whether data is the supported Mario Paint ROM.
func marioPaintROM(data []byte) bool {
	_, err := mariopaint.Normalize(data)
	return err == nil
}

// installMarioPaintMod generates the pack and installs it unless a pack with
// its ID is already present.
func installMarioPaintMod(root string, dirs []string, rom []byte) error {
	var archive bytes.Buffer
	if err := writeMarioPaintMod(&archive, rom); err != nil {
		return err
	}
	store, unlock, err := openModStore(root, dirs)
	if err != nil {
		return err
	}
	defer unlock()
	defer store.saveIndex()
	catalog, err := store.scan()
	if err != nil {
		return err
	}
	if slices.ContainsFunc(catalog.Packs, func(pack installedMod) bool { return pack.ID == marioPaintModID }) {
		return nil
	}
	return store.install(&archive, &catalog, instrumentModType, nil)
}

func (app *application) gameAssetsExist() bool {
	root := app.options.ProjectRoot
	if root == "" {
		return false
	}
	info, err := os.Stat(filepath.Join(root, "game-assets"))
	return err == nil && info.IsDir()
}

// holdMarioPaint keeps a recognised ROM for installPendingMarioPaint. Build
// and startup paths use it because they run before the game folder is ready.
func (app *application) holdMarioPaint(rom []byte) {
	app.mu.Lock()
	app.marioPaintPending = bytes.Clone(rom)
	app.mu.Unlock()
}

// acceptMarioPaint handles a Mario Paint ROM chosen through any ROM selector.
// The selector it came through is left free. It returns "installed", or
// "pending" when there is no game folder yet to install the pack into.
func (app *application) acceptMarioPaint(rom []byte) (string, error) {
	if !app.gameAssetsExist() {
		app.holdMarioPaint(rom)
		return "pending", nil
	}
	app.gameImportMu.Lock()
	defer app.gameImportMu.Unlock()
	if err := installMarioPaintMod(app.options.ProjectRoot, app.options.ModDirectories, rom); err != nil {
		return "", err
	}
	return "installed", nil
}

// installPendingMarioPaint installs a held ROM's pack once the game folder
// exists. The caller holds gameImportMu.
func (app *application) installPendingMarioPaint() error {
	app.mu.Lock()
	rom := app.marioPaintPending
	app.mu.Unlock()
	if rom == nil || !app.gameAssetsExist() {
		return nil
	}
	if err := installMarioPaintMod(app.options.ProjectRoot, app.options.ModDirectories, rom); err != nil {
		return err
	}
	app.mu.Lock()
	app.marioPaintPending = nil
	app.mu.Unlock()
	return nil
}

// marioPaintStatus is "installed" when the generated pack is in the game's
// mods folder, "pending" while a recognised ROM waits for a game folder, and
// empty when the ROM has never been seen.
func (app *application) marioPaintStatus() string {
	if app.gameAssetsExist() {
		if app.gameImportMu.TryLock() {
			_ = app.installPendingMarioPaint()
			app.gameImportMu.Unlock()
		}
		matches, _ := filepath.Glob(filepath.Join(app.options.ProjectRoot, "game-assets", "mods", marioPaintModID+"-*.o2r"))
		if len(matches) != 0 {
			return "installed"
		}
	}
	app.mu.Lock()
	defer app.mu.Unlock()
	if app.marioPaintPending != nil {
		return "pending"
	}
	return ""
}
