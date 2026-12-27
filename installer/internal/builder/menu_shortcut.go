package builder

import (
	"bufio"
	"io"
	"os"
	"strings"
)

// Read only the controller shortcut written by InputMap_FormatBinding. The game
// owns these settings. Esc and F1 are fixed recovery controls on desktop.
func menuPadBinding(dir string) string {
	const defaultButton = "L Stick In"
	root, err := os.OpenRoot(dir)
	if err != nil {
		return ""
	}
	defer root.Close()
	info, err := root.Lstat("settings.ini")
	if os.IsNotExist(err) {
		return defaultButton
	}
	const limit = 256 << 10
	if err != nil || !info.Mode().IsRegular() || info.Size() > limit {
		return ""
	}
	file, err := root.Open("settings.ini")
	if err != nil {
		return ""
	}
	defer file.Close()
	button, keyboardOnly := defaultButton, false
	lines := bufio.NewScanner(io.LimitReader(file, limit))
	for lines.Scan() {
		line, _, _ := strings.Cut(lines.Text(), "#")
		line, _, _ = strings.Cut(line, ";")
		key, value, ok := strings.Cut(line, "=")
		if !ok {
			continue
		}
		value = strings.TrimSpace(value)
		switch strings.TrimSpace(key) {
		case "input_device":
			keyboardOnly = strings.EqualFold(value, "Keyboard") || value == "1"
		case "bind_pad_menu":
			button = ""
			if name, ok := strings.CutPrefix(value, "Pad "); ok && len(name) <= 32 {
				button = name
			}
		}
	}
	if lines.Err() != nil || keyboardOnly {
		return ""
	}
	return button
}
