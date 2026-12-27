package builder

import (
	"os"
	"path/filepath"
	"testing"
)

func TestMenuPadBinding(t *testing.T) {
	dir := t.TempDir()
	if got := menuPadBinding(dir); got != "L Stick In" {
		t.Fatalf("first launch: %q", got)
	}
	for ini, want := range map[string]string{
		"bind_pad_start = Pad Menu\n":                           "L Stick In",
		"bind_pad_menu = Pad R Stick In ; custom\n":             "R Stick In",
		"bind_pad_menu = Pad A / south\r\n":                     "A / south",
		"bind_pad_menu = Pad L Trigger\n":                       "L Trigger",
		"bind_pad_menu = Unbound\n":                             "",
		"input_device = Keyboard\nbind_pad_menu = Pad Menu\n":   "",
		"bind_pad_menu = Pad Guide\nbind_pad_menu = Pad View\n": "View",
	} {
		if err := os.WriteFile(filepath.Join(dir, "settings.ini"), []byte(ini), 0600); err != nil {
			t.Fatal(err)
		}
		if got := menuPadBinding(dir); got != want {
			t.Errorf("%q: got %q, want %q", ini, got, want)
		}
	}
}
