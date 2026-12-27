package builder

import (
	"bytes"
	"encoding/json"
	"image"
	"image/png"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/DerrickGold/ar-recomp/installer/internal/workshopart"
)

func TestControllerArtworkWithoutROM(t *testing.T) {
	app := localizationTestApp(t)
	css := sceneryGet(app, "builder/button-glyphs.css")
	if css.Code != 200 || !strings.Contains(css.Body.String(), "url(button-glyphs.png)") {
		t.Fatal("missing controller glyph stylesheet")
	}
	atlas := sceneryGet(app, "builder/button-glyphs.png")
	if atlas.Code != 200 || atlas.Header().Get("Content-Type") != "image/png" {
		t.Fatal("missing controller artwork")
	}
	img, err := png.Decode(atlas.Body)
	if err != nil {
		t.Fatal(err)
	}
	columns := strings.Count(css.Body.String(), "background-position-x:")
	rows := strings.Count(css.Body.String(), "background-position-y:")
	if columns < 29 || rows < 4 || img.Bounds().Dx() < columns || img.Bounds().Dx()*rows != img.Bounds().Dy()*columns {
		t.Fatalf("unexpected controller atlas %v for %d symbols and %d families", img.Bounds(), columns, rows)
	}
	cell := img.Bounds().Dx() / columns
	for y := 0; y < img.Bounds().Dy(); y += cell {
		for x := 0; x < img.Bounds().Dx(); x += cell {
			_, _, _, edge := img.At(x, y).RGBA()
			_, _, _, center := img.At(x+cell/2, y+cell/2).RGBA()
			if edge != 0 || center == 0 {
				t.Fatalf("missing or opaque button tile at %d, %d", x, y)
			}
		}
	}
}

func TestLauncherSceneryWithoutROM(t *testing.T) {
	app := localizationTestApp(t)
	sky := sceneryGet(app, "builder/open-sky.webp")
	if sky.Code != 200 || sky.Header().Get("Content-Type") != "image/webp" || !bytes.HasPrefix(sky.Body.Bytes(), []byte("RIFF")) {
		t.Fatal("missing open sky")
	}
	worker := sceneryGet(app, "builder/scene-worker.js")
	if worker.Code != 200 || !strings.Contains(worker.Header().Get("Content-Security-Policy"), "'wasm-unsafe-eval'") {
		t.Fatal("worker must allow the shared WASM renderer")
	}
	for _, path := range []string{"scene-room", "scene-frame.png?view=clearing&v=" + sceneRevision} {
		if got := sceneryGet(app, path); got.Code != 404 {
			t.Fatalf("%s: %d without room data", path, got.Code)
		}
	}
}

// A frame is optional. Cache failures leave the current browser's in-memory
// copy usable. Only the expected dimensions and the current renderer may write.
func TestLauncherFrameCache(t *testing.T) {
	app := localizationTestApp(t)
	if err := os.MkdirAll(app.options.ProjectRoot, 0755); err != nil {
		t.Fatal(err)
	}
	app.scenery.assets = &workshopart.Assets{Room: [][]byte{{1}}}
	route := "scene-frame.png?view=clearing&v=" + sceneRevision
	forest := "scene-frame.png?view=forest&v=" + sceneRevision
	post := func(path string, data []byte) int {
		req := httptest.NewRequest("POST", "/secret/"+path, bytes.NewReader(data))
		req.Header.Set("Content-Type", "image/png")
		w := httptest.NewRecorder()
		app.ServeHTTP(w, req)
		return w.Code
	}
	for _, bad := range []string{"scene-frame.png?view=clearing&v=old", "scene-frame.png?view=unknown&v=" + sceneRevision} {
		if post(bad, nil) != 404 {
			t.Error("unexpected cache slot", bad)
		}
	}
	var b bytes.Buffer
	if err := png.Encode(&b, image.NewRGBA(image.Rect(0, 0, 16, 16))); err != nil {
		t.Fatal(err)
	}
	if post(route, b.Bytes()) != 400 {
		t.Fatal("wrong size accepted")
	}
	b.Reset()
	if err := png.Encode(&b, image.NewRGBA(image.Rect(0, 0, 1280, 840))); err != nil {
		t.Fatal(err)
	}
	if post(route, b.Bytes()) != 204 {
		t.Fatal("PNG rejected")
	}
	if got := sceneryGet(app, route); got.Code != 200 || !bytes.Equal(got.Body.Bytes(), b.Bytes()) {
		t.Fatal("cache did not preserve exact PNG bytes")
	}
	if got := sceneryGet(app, forest); got.Code != 204 {
		t.Fatal("clearing reused for entrance")
	}
	path := filepath.Join(app.options.ProjectRoot, "game-assets", "workshop", "fillmore-clearing.cache")
	for _, bad := range [][]byte{append([]byte("old"), b.Bytes()...), append([]byte(sceneRevision), b.Bytes()[:40]...)} {
		if err := os.WriteFile(path, bad, 0600); err != nil {
			t.Fatal(err)
		}
		if got := sceneryGet(app, route); got.Code != 204 {
			t.Fatal("stale or truncated cache served")
		}
	}
}

func checkRoomPacket(t *testing.T, app *application) {
	t.Helper()
	w := sceneryGet(app, "scene-room")
	var layers [][]byte
	if err := json.Unmarshal(w.Body.Bytes(), &layers); err != nil || len(layers) != 8 {
		t.Fatal("missing room", err)
	}
	for i, n := range []int{16384, 256, 28, 2048, 4608, 2048, 12288, 256} {
		if len(layers[i]) != n {
			t.Fatalf("unexpected room block %d size %d", i, len(layers[i]))
		}
	}
}
