package main

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"testing"

	"github.com/DerrickGold/ar-recomp/installer/internal/builder"
)

func asAndroidHost(t *testing.T) {
	t.Helper()
	previous := hostOS
	hostOS = "android"
	t.Cleanup(func() { hostOS = previous })
}

func TestAndroidHostFlagsAreAndroidOnly(t *testing.T) {
	flags := androidHostFlags{sysroot: "/s", sdlInclude: "/i", sdlLib: "/l"}
	if hostOS != "android" {
		if err := flags.validate("/w"); err == nil {
			t.Fatal("a desktop Builder accepted Android host options")
		}
		if args := flags.buildArgs(); args != nil {
			t.Fatalf("desktop build args changed: %v", args)
		}
	}
	asAndroidHost(t)
	if err := (androidHostFlags{}).validate("/w"); err == nil {
		t.Fatal("Android host accepted missing inputs")
	}
	if err := flags.validate(""); err == nil {
		t.Fatal("Android host accepted no private build workspace")
	}
	if err := (androidHostFlags{sysroot: "s", sdlInclude: "/i", sdlLib: "/l"}).validate("/w"); err == nil {
		t.Fatal("Android host accepted a relative path")
	}
	if err := flags.validate("/w"); err != nil {
		t.Fatal(err)
	}
	want := []string{"--target", "aarch64-linux-android.29", "--android-sysroot", "/s", "--sdl-include", "/i", "--sdl-lib", "/l"}
	if got := flags.buildArgs(); !reflect.DeepEqual(got, want) {
		t.Fatalf("build args %v, want %v", got, want)
	}
}

func TestAndroidHostDetectsPublishedLibrary(t *testing.T) {
	asAndroidHost(t)
	output := t.TempDir()
	if findGameBinary(output) != "" {
		t.Fatal("empty output reported a game")
	}
	library := filepath.Join(output, "libmain.so")
	if err := os.WriteFile(library, []byte("game"), 0444); err != nil {
		t.Fatal(err)
	}
	if got := findGameBinary(output); got != library {
		t.Fatalf("found %q, want %q", got, library)
	}
	archive, err := nativeRuntimeArchivePath("/rt")
	if err != nil || archive != filepath.Join("/rt", "lib", "aarch64-linux-android.29", "libsnesrecomp_runtime.a") {
		t.Fatal(archive, err)
	}
}

func TestAndroidLaunchPrintsHostEvent(t *testing.T) {
	asAndroidHost(t)
	output := t.TempDir()
	library := filepath.Join(output, "libmain.so")
	if err := os.WriteFile(filepath.Join(output, "user-rom.sfc"), []byte("rom"), 0600); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(library, []byte("game"), 0644); err != nil {
		t.Fatal(err)
	}
	var events bytes.Buffer
	previous := androidHostOutput
	androidHostOutput = &events
	t.Cleanup(func() { androidHostOutput = previous })
	result := builder.Result{BinaryPath: library, WorkingDir: output, ModRecovery: "safe"}
	if err := launchAndroidGame(result); err == nil {
		t.Fatal("launched a writable library")
	}
	if err := os.Chmod(library, 0444); err != nil {
		t.Fatal(err)
	}
	if err := launchAndroidGame(result); err != nil {
		t.Fatal(err)
	}
	line := events.String()
	if !strings.HasPrefix(line, androidHostEventPrefix) || !strings.HasSuffix(line, "\n") {
		t.Fatalf("event line %q", line)
	}
	var event androidLaunchEvent
	if err := json.Unmarshal([]byte(strings.TrimPrefix(strings.TrimSpace(line), androidHostEventPrefix)), &event); err != nil {
		t.Fatal(err)
	}
	want := androidLaunchEvent{Event: "launch", Library: library, DataRoot: output,
		ROM: filepath.Join(output, "user-rom.sfc"), ModRecovery: "safe"}
	if event != want {
		t.Fatalf("event %+v, want %+v", event, want)
	}
}
