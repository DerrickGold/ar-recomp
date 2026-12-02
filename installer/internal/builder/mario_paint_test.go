package builder

import (
	"archive/zip"
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/json"
	"mime/multipart"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/DerrickGold/ar-recomp/installer/internal/mariopaint"
)

func instrumentArchive(t *testing.T, payload modPayload, files map[string][]byte) []byte {
	t.Helper()
	var buffer bytes.Buffer
	archive := zip.NewWriter(&buffer)
	for name, data := range files {
		member, err := archive.Create(name)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := member.Write(data); err != nil {
			t.Fatal(err)
		}
	}
	if err := finishModArchive(archive, modMetadata{Name: "Test instruments", Version: "1"}, payload, nil); err != nil {
		t.Fatal(err)
	}
	return buffer.Bytes()
}

func TestInstrumentCatalogCoversTheGame(t *testing.T) {
	if len(instrumentCatalog) != 33 {
		t.Fatalf("catalog has %d samples, want 33", len(instrumentCatalog))
	}
	assignments, err := marioPaintAssignments()
	if err != nil {
		t.Fatal(err)
	}
	for _, assignment := range assignments {
		if sample, known := instrumentCatalog[assignment.Sample]; !known || sample.Kind == "effect" {
			t.Errorf("assignment targets %q, which packs cannot replace", assignment.Sample)
		}
	}
}

func TestInstrumentPackValidation(t *testing.T) {
	wav := wavBytes(make([]int16, 64), 32000)
	root, start, end := 60.0, uint32(8), uint32(64)
	valid := modPayload{Format: 1, Type: instrumentModType, ID: "test-instruments", Game: modGameID,
		Instruments: []modInstrument{{Sample: "organ", File: "samples/organ.wav", RootKey: &root, LoopStart: &start, LoopEnd: &end}}}
	data := instrumentArchive(t, valid, map[string][]byte{"samples/organ.wav": wav})
	pack, err := readModArchive(bytes.NewReader(data), int64(len(data)))
	if err != nil {
		t.Fatalf("valid pack rejected: %v", err)
	}
	if targets := pack.targets(); len(targets) != 1 || targets[0] != instrumentModTarget {
		t.Fatalf("targets = %v", targets)
	}
	if _, err := pack.copyAsset(&bytes.Buffer{}, "samples/organ.wav"); err != nil {
		t.Fatalf("valid WAV rejected: %v", err)
	}

	reject := func(name string, change func(*modPayload), files map[string][]byte) {
		t.Helper()
		payload := valid
		payload.Instruments = append([]modInstrument(nil), valid.Instruments...)
		change(&payload)
		data := instrumentArchive(t, payload, files)
		pack, err := readModArchive(bytes.NewReader(data), int64(len(data)))
		if err == nil {
			for _, path := range pack.assetPaths() {
				if _, err = pack.copyAsset(&bytes.Buffer{}, path); err != nil {
					break
				}
			}
		}
		if err == nil {
			t.Errorf("%s was accepted", name)
		}
	}
	organ := map[string][]byte{"samples/organ.wav": wav}
	reject("an unknown sample", func(p *modPayload) { p.Instruments[0].Sample = "kazoo" }, organ)
	reject("a sound effect", func(p *modPayload) { p.Instruments[0].Sample = "punch-effect" }, organ)
	reject("a duplicate sample", func(p *modPayload) { p.Instruments = append(p.Instruments, p.Instruments[0]) }, organ)
	reject("a lone loop point", func(p *modPayload) { p.Instruments[0].LoopEnd = nil }, organ)
	reject("an unknown scope", func(p *modPayload) { p.Instruments[0].Scope = "everything" }, organ)
	reject("an unreferenced file", func(*modPayload) {}, map[string][]byte{"samples/organ.wav": wav, "samples/spare.wav": wav})
	stereo := append([]byte(nil), wav...)
	stereo[22] = 2
	reject("a stereo WAV", func(*modPayload) {}, map[string][]byte{"samples/organ.wav": stereo})
	reject("instruments in a music pack", func(p *modPayload) { p.Type = musicModType }, organ)
}

func TestInstrumentPackRendersBesideMusic(t *testing.T) {
	root := t.TempDir()
	wav := wavBytes(make([]int16, 64), 16000)
	key := 60.0
	payload := modPayload{Format: 1, Type: instrumentModType, ID: "test-instruments", Game: modGameID,
		Instruments: []modInstrument{
			{Sample: "organ", File: "samples/organ.wav", RootKey: &key, Interpolation: "gaussian"},
			{Sample: "pulse-synth", File: "samples/pulse.wav"},
		}}
	data := instrumentArchive(t, payload, map[string][]byte{"samples/organ.wav": wav, "samples/pulse.wav": wav})
	catalog, err := updateModCatalog(root, nil, bytes.NewReader(data), nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(catalog.Slots) != 1 || catalog.Slots[0].ID != instrumentModTarget || catalog.Slots[0].NeedsChoice ||
		catalog.Slots[0].Winner != "test-instruments" {
		t.Fatalf("slots = %+v", catalog.Slots)
	}
	overlay, err := os.ReadFile(filepath.Join(root, "game-assets", "mods-active.ini"))
	if err != nil {
		t.Fatal(err)
	}
	text := string(overlay)
	for _, want := range []string{
		"[instrument:organ]\nids = 4b9bd7a0cc9e8e70\nfile = mods-cache/",
		"native_root_key = 76.19\nbank = song\nroot_key = 60\ninterpolation = gaussian\n",
		"[instrument:pulse-synth]\nids = 50f77d47e59a1d0e\n",
		"native_root_key = 61.53\nbank = common\n",
	} {
		if !strings.Contains(text, want) {
			t.Errorf("overlay is missing %q:\n%s", want, text)
		}
	}
	for index := range payload.Instruments {
		matches, _ := filepath.Glob(filepath.Join(root, "game-assets", "mods-cache", "*-"+string(rune('0'+index))+".wav"))
		if len(matches) != 1 {
			t.Errorf("instrument %d was not extracted", index)
		}
	}
	// Disabling the pack removes its sections.
	catalog, err = updateModCatalog(root, nil, nil, &modChange{Action: "disable", Pack: "test-instruments"})
	if err != nil {
		t.Fatal(err)
	}
	overlay, _ = os.ReadFile(filepath.Join(root, "game-assets", "mods-active.ini"))
	if strings.Contains(string(overlay), "[instrument:") || len(catalog.Slots) != 0 {
		t.Errorf("a disabled instrument pack still renders")
	}
}

// TestMarioPaintPack runs only when AR_MARIOPAINT_ROM points at the ROM.
func TestMarioPaintPack(t *testing.T) {
	path := os.Getenv("AR_MARIOPAINT_ROM")
	if path == "" {
		t.Skip("AR_MARIOPAINT_ROM is not set")
	}
	rom, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	root := t.TempDir()
	if err := installMarioPaintMod(root, nil, rom); err != nil {
		t.Fatal(err)
	}
	if err := installMarioPaintMod(root, nil, rom); err != nil {
		t.Fatalf("a second install must be a no-op: %v", err)
	}
	overlay, err := os.ReadFile(filepath.Join(root, "game-assets", "mods-active.ini"))
	if err != nil {
		t.Fatal(err)
	}
	assignments, _ := marioPaintAssignments()
	if got := strings.Count(string(overlay), "[instrument:"); got != len(assignments) {
		t.Fatalf("overlay has %d instrument sections, want %d", got, len(assignments))
	}
	var state struct{ Packs []json.RawMessage }
	_ = state
	if !strings.Contains(string(overlay), "[instrument:organ]") || !strings.Contains(string(overlay), "loop_start = ") {
		t.Errorf("overlay lacks expected sections:\n%s", overlay)
	}
}

func postROMSelection(t *testing.T, app *application, slot, name string, rom []byte) map[string]any {
	t.Helper()
	var body bytes.Buffer
	writer := multipart.NewWriter(&body)
	if slot != "" {
		_ = writer.WriteField("id", slot)
	}
	part, err := writer.CreateFormFile("rom", name)
	if err != nil {
		t.Fatal(err)
	}
	_, _ = part.Write(rom)
	writer.Close()
	request := httptest.NewRequest("POST", "/tok/rom-selection", &body)
	request.Header.Set("Content-Type", writer.FormDataContentType())
	response := httptest.NewRecorder()
	app.ServeHTTP(response, request)
	if response.Code != 200 {
		t.Fatalf("selection returned %d: %s", response.Code, response.Body.String())
	}
	var result map[string]any
	if err := json.Unmarshal(response.Body.Bytes(), &result); err != nil {
		t.Fatal(err)
	}
	return result
}

func checklistRows(t *testing.T, app *application) map[string]map[string]any {
	t.Helper()
	response := httptest.NewRecorder()
	app.ServeHTTP(response, httptest.NewRequest("GET", "/tok/rom-checklist", nil))
	var data struct {
		ROMs []map[string]any `json:"roms"`
	}
	if response.Code != 200 || json.Unmarshal(response.Body.Bytes(), &data) != nil {
		t.Fatalf("checklist returned %d: %s", response.Code, response.Body.String())
	}
	rows := make(map[string]map[string]any, len(data.ROMs))
	for _, row := range data.ROMs {
		rows[row["id"].(string)] = row
	}
	return rows
}

// A Mario Paint ROM chosen under any checklist entry is recognised, adds its
// own entry, and leaves the entry it was chosen under free. Before the game
// is set up the pack waits. The ROM here is synthetic: only its identity is
// exercised.
func TestMarioPaintROMAddsItsOwnChecklistEntry(t *testing.T) {
	fake := bytes.Repeat([]byte{0x5a}, mariopaint.Size)
	original := mariopaint.Digest
	mariopaint.Digest = sha256.Sum256(fake)
	t.Cleanup(func() { mariopaint.Digest = original })

	app := newApplication(context.Background(), Options{ProjectRoot: filepath.Join(t.TempDir(), "game")}, "tok")
	if _, listed := checklistRows(t, app)[marioPaintROMID]; listed {
		t.Fatal("the bonus entry is listed before its ROM has been seen")
	}
	// A copier header is tolerated, as for game ROMs.
	result := postROMSelection(t, app, "us", "paint.smc", append(make([]byte, 512), fake...))
	if result["bonus"] != marioPaintROMID || result["bonusState"] != "pending" {
		t.Fatalf("selection result = %v", result)
	}
	if unavailable, _ := result["unavailable"].([]any); len(unavailable) != 0 {
		t.Fatalf("the ROM was reported unavailable: %v", unavailable)
	}
	rows := checklistRows(t, app)
	if rows[marioPaintROMID]["bonus"] != "pending" {
		t.Fatalf("bonus entry = %v", rows[marioPaintROMID])
	}
	if selected, _ := rows["us"]["selected"].(string); selected != "" || len(app.romChoices) != 0 {
		t.Fatalf("the entry it was chosen under was not left free: %v", rows["us"])
	}
	// Dropping it with no entry behaves the same.
	if result := postROMSelection(t, app, "", "paint.sfc", fake); result["bonusState"] != "pending" {
		t.Fatalf("drop result = %v", result)
	}
}

// TestMarioPaintROMInstallsFromTheChecklist runs only when AR_MARIOPAINT_ROM
// points at the ROM.
func TestMarioPaintROMInstallsFromTheChecklist(t *testing.T) {
	path := os.Getenv("AR_MARIOPAINT_ROM")
	if path == "" {
		t.Skip("AR_MARIOPAINT_ROM is not set")
	}
	rom, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	root := t.TempDir()
	app := newApplication(context.Background(), Options{ProjectRoot: root}, "tok")
	// Chosen before the game exists: held.
	if result := postROMSelection(t, app, "ar2-us", "paint.sfc", rom); result["bonusState"] != "pending" {
		t.Fatalf("selection before setup = %v", result)
	}
	// Once the game folder exists the held ROM's pack is installed.
	if err := os.MkdirAll(filepath.Join(root, "game-assets"), 0755); err != nil {
		t.Fatal(err)
	}
	if rows := checklistRows(t, app); rows[marioPaintROMID]["bonus"] != "installed" {
		t.Fatalf("bonus entry after setup = %v", rows[marioPaintROMID])
	}
	if result := postROMSelection(t, app, "us", "paint.sfc", rom); result["bonusState"] != "installed" || len(app.romChoices) != 0 {
		t.Fatalf("selection after setup = %v", result)
	}
	overlay, err := os.ReadFile(filepath.Join(root, "game-assets", "mods-active.ini"))
	if err != nil || !strings.Contains(string(overlay), "[instrument:organ]") {
		t.Fatalf("the pack was not installed: %v", err)
	}
	// A new session still shows the entry, from the installed pack.
	reopened := newApplication(context.Background(), Options{ProjectRoot: root}, "tok")
	if rows := checklistRows(t, reopened); rows[marioPaintROMID]["bonus"] != "installed" {
		t.Fatalf("bonus entry after reopening = %v", rows[marioPaintROMID])
	}
}
