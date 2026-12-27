package builder

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"slices"
	"sync"

	"github.com/DerrickGold/ar-recomp/installer/internal/interfacecatalog"
)

type interfacePreferences struct {
	Language      string `json:"language"`
	CloseOnLaunch bool   `json:"closeOnLaunch,omitempty"`
	SetupSkipped  bool   `json:"setupSkipped,omitempty"`
}

// Interface catalogs are trusted executable resources, never imported game
// pack data. Cache their validation/encoding once, independently of sessions.
var interfaceMessages = sync.OnceValues(func() (json.RawMessage, error) {
	return interfacecatalog.Messages("builder.", "common.", "interface.")
})

func (app *application) interfacePreferencesPath() string {
	return filepath.Join(app.options.ProjectRoot, "game-assets", "workshop-settings.json")
}

func (app *application) serveInterfaceFont(w http.ResponseWriter, r *http.Request) {
	// Fixed, shipped host asset only. This is not a general filesystem or
	// imported-pack font endpoint. System fonts still work if it is absent.
	path := filepath.Join(app.options.ProjectRoot, "game-assets", "fonts", "noto", "NotoSansJP-Bold.otf")
	f, err := os.Open(path)
	if err != nil {
		http.NotFound(w, r)
		return
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil || !info.Mode().IsRegular() {
		http.NotFound(w, r)
		return
	}
	w.Header().Set("Content-Type", "font/otf")
	w.Header().Set("X-Content-Type-Options", "nosniff")
	w.Header().Set("Cache-Control", "private, max-age=3600")
	http.ServeContent(w, r, "japanese.otf", info.ModTime(), f)
}

func decodeInterfacePreferences(reader io.Reader) (interfacePreferences, error) {
	var value interfacePreferences
	d := json.NewDecoder(reader)
	d.DisallowUnknownFields()
	if err := d.Decode(&value); err != nil {
		return value, err
	}
	var extra any
	if err := d.Decode(&extra); err != io.EOF {
		return value, errors.New("unexpected preference data")
	}
	if !slices.Contains(interfacecatalog.Locales(), value.Language) {
		return value, errors.New("unsupported interface language")
	}
	return value, nil
}

func (app *application) readInterfacePreferences() (interfacePreferences, error) {
	app.interfaceMu.Lock()
	defer app.interfaceMu.Unlock()
	return app.readInterfacePreferencesLocked()
}

func (app *application) readInterfacePreferencesLocked() (interfacePreferences, error) {
	fallback := interfacePreferences{Language: "en"}
	f, err := os.Open(app.interfacePreferencesPath())
	if os.IsNotExist(err) {
		return fallback, nil
	}
	if err != nil {
		return fallback, err
	}
	defer f.Close()
	data, err := io.ReadAll(io.LimitReader(f, 1025))
	if err != nil {
		return fallback, err
	}
	if len(data) > 1024 {
		return fallback, errors.New("interface preferences too large")
	}
	prefs, err := decodeInterfacePreferences(bytes.NewReader(data))
	if err != nil {
		return fallback, err
	}
	return prefs, nil
}

// This is a non-executable application/json element. json.Marshal escapes HTML
// delimiters, so even future text containing </script> cannot exit the element.
func (app *application) interfaceBootstrap() (string, error) {
	messages, err := interfaceMessages()
	if err != nil {
		return "", err
	}
	prefs, preferenceErr := app.readInterfacePreferences()
	value := struct {
		Locale          string          `json:"locale"`
		Locales         []string        `json:"locales"`
		Messages        json.RawMessage `json:"messages"`
		PreferenceError bool            `json:"preferenceError"`
		CloseOnLaunch   bool            `json:"closeOnLaunch"`
		SetupSkipped    bool            `json:"setupSkipped"`
	}{prefs.Language, interfacecatalog.Locales(), messages, preferenceErr != nil, prefs.CloseOnLaunch, prefs.SetupSkipped}
	encoded, err := json.Marshal(value)
	return string(encoded), err
}

func (app *application) serveInterfacePreferences(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("X-Content-Type-Options", "nosniff")
	if r.Method != http.MethodPost {
		http.NotFound(w, r)
		return
	}
	defer r.Body.Close()
	var patch struct {
		Language      *string `json:"language"`
		CloseOnLaunch *bool   `json:"closeOnLaunch"`
		SetupSkipped  *bool   `json:"setupSkipped"`
	}
	decoder := json.NewDecoder(http.MaxBytesReader(w, r.Body, 1024))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&patch); err != nil ||
		(patch.Language == nil && patch.CloseOnLaunch == nil && patch.SetupSkipped == nil) ||
		(patch.Language != nil && !slices.Contains(interfacecatalog.Locales(), *patch.Language)) {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid Builder preferences.", "errorCode": "builder.interface.invalid"})
		return
	}
	var extra any
	if err := decoder.Decode(&extra); err != io.EOF {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid Builder preferences.", "errorCode": "builder.interface.invalid"})
		return
	}
	// Merge individual changes under the same lock so a language change and
	// a launch preference change cannot overwrite one another.
	prefs, err := app.saveInterfacePreferences(patch.Language, patch.CloseOnLaunch, patch.SetupSkipped)
	if err != nil {
		writeJSON(w, http.StatusInternalServerError, map[string]string{"error": "Could not save Builder preferences.", "errorCode": "builder.interface.save_failed", "detail": fmt.Sprint(err)})
		return
	}
	writeJSON(w, http.StatusOK, prefs)
}

func (app *application) saveInterfacePreferences(language *string, closeOnLaunch, setupSkipped *bool) (interfacePreferences, error) {
	app.interfaceMu.Lock()
	defer app.interfaceMu.Unlock()
	prefs, _ := app.readInterfacePreferencesLocked()
	if language != nil {
		prefs.Language = *language
	}
	if closeOnLaunch != nil {
		prefs.CloseOnLaunch = *closeOnLaunch
	}
	if setupSkipped != nil {
		prefs.SetupSkipped = *setupSkipped
	}
	encoded, err := json.Marshal(prefs)
	if err == nil {
		path := app.interfacePreferencesPath()
		// Do not let the Windows replacement fallback rename a directory or
		// symlink out of the way. This path belongs only to this preference file.
		if info, statErr := os.Lstat(path); statErr == nil && !info.Mode().IsRegular() {
			err = errors.New("interface preference target is not a regular file")
		} else if statErr != nil && !os.IsNotExist(statErr) {
			err = statErr
		} else {
			err = writeAtomicFile(path, append(encoded, '\n'))
		}
	}
	return prefs, err
}
