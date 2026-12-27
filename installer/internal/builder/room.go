package builder

import (
	"bytes"
	"compress/gzip"
	"crypto/rand"
	"crypto/sha256"
	_ "embed"
	"fmt"
	"image/png"
	"io"
	"net/http"
	"os"

	"github.com/DerrickGold/ar-recomp/installer/internal/workshopart"
)

//go:embed assets/open-sky.webp
var openSky []byte

// The renderer, WebGL backend, shaders and authored settings contain no ROM
// data. The player's own room packet goes directly to the short-lived worker.
//
//go:generate python3 ../../../tools/action_editor/build_launcher.py
//go:embed assets/room-renderer.js.gz
var roomRenderer []byte

var sceneRevision = func() string {
	worker, err := frontendFiles.ReadFile("web/scene-worker.js")
	if err != nil {
		panic(err)
	}
	h := sha256.New()
	h.Write(roomRenderer)
	h.Write(worker)
	return fmt.Sprintf("%x", h.Sum(nil)[:12])
}()

func serveRoomRenderer(w http.ResponseWriter, r *http.Request) {
	// Desktop WebView resource handlers don't all negotiate HTTP compression.
	reader, err := gzip.NewReader(bytes.NewReader(roomRenderer))
	if err != nil {
		http.Error(w, "renderer unavailable", 500)
		return
	}
	defer reader.Close()
	w.Header().Set("Content-Type", "text/javascript; charset=utf-8")
	w.Header().Set("X-Content-Type-Options", "nosniff")
	w.Header().Set("Cache-Control", "no-store")
	io.Copy(w, reader)
}

const maxFrameSize = 5 << 20

func validSceneFrame(data []byte) bool {
	if len(data) > maxFrameSize {
		return false
	}
	config, err := png.DecodeConfig(bytes.NewReader(data))
	if err != nil || config.Width != 1280 || config.Height != 840 {
		return false
	}
	_, err = png.Decode(bytes.NewReader(data))
	return err == nil
}

// Only two fixed cache slots in the installation. A stale renderer, damaged
// image, or unwritable folder must never prevent play.
func (app *application) sceneFrame(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("X-Content-Type-Options", "nosniff")
	key := r.URL.Query().Get("view")
	if (key != "clearing" && key != "forest") || r.URL.Query().Get("v") != sceneRevision {
		http.NotFound(w, r)
		return
	}
	a, _ := app.loadScenery()
	if a == nil || a.Room == nil {
		http.NotFound(w, r)
		return
	}
	root, err := workshopart.OpenCacheRoot(app.options.ProjectRoot)
	if err != nil {
		w.WriteHeader(http.StatusNoContent)
		return
	}
	defer root.Close()
	name := "fillmore-" + key + ".cache"
	if r.Method == http.MethodGet {
		info, err := root.Lstat(name)
		if err == nil && info.Mode().IsRegular() && info.Size() <= maxFrameSize+int64(len(sceneRevision)) {
			if f, err := root.Open(name); err == nil {
				defer f.Close()
				data, err := io.ReadAll(io.LimitReader(f, maxFrameSize+int64(len(sceneRevision))+1))
				if err == nil && bytes.HasPrefix(data, []byte(sceneRevision)) && validSceneFrame(data[len(sceneRevision):]) {
					w.Header().Set("Content-Type", "image/png")
					w.Write(data[len(sceneRevision):])
					return
				}
			}
		}
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if r.Header.Get("Content-Type") != "image/png" {
		w.WriteHeader(http.StatusUnsupportedMediaType)
		return
	}
	data, err := io.ReadAll(http.MaxBytesReader(w, r.Body, maxFrameSize))
	if err != nil || !validSceneFrame(data) {
		w.WriteHeader(http.StatusBadRequest)
		return
	}
	temp := ".fillmore-" + rand.Text()
	f, err := root.OpenFile(temp, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
	if err == nil {
		defer root.Remove(temp)
		_, err = f.Write(append([]byte(sceneRevision), data...))
		if closeErr := f.Close(); err == nil {
			err = closeErr
		}
		if err == nil {
			err = root.Rename(temp, name)
		}
	}
	if err != nil {
		w.WriteHeader(http.StatusInternalServerError)
		return
	}
	w.WriteHeader(http.StatusNoContent)
}
