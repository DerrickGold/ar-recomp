package main

import (
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"sync"

	"github.com/DerrickGold/ar-recomp/installer/internal/builder"
)

// The Android Builder app runs this same GUI server on the phone and builds
// the game there. Its differences from a desktop bundle are kept here:
//
//   - snesbuild cross-targets Android even though it runs on Android, because
//     Zig's "native" target is a static Linux executable, while the game must
//     be the libmain.so that SDLActivity loads, linked against the app's own
//     SDL libraries and the NDK sysroot slice the app carries.
//   - The game is published read-only beside the player's data, never as an
//     application package (see desktop.InstallAndroidGame).
//   - The Builder cannot start an Android activity itself. Play prints one
//     host event on stdout, which the app turns into its game activity.

// hostOS is runtime.GOOS. Tests replace it to exercise the Android host on a
// desktop machine.
var hostOS = runtime.GOOS

// androidTarget matches tools/android/build-apk.sh and the runtime archive
// the app carries under snesrecomp-go/runtime/lib/.
const androidTarget = "aarch64-linux-android.29"

// androidHostEventPrefix starts every line the Android app reads as an event.
const androidHostEventPrefix = "android-host: "

type androidHostFlags struct {
	sysroot, sdlInclude, sdlLib string
}

func addAndroidHostFlags(flags *flag.FlagSet, values *androidHostFlags) {
	flags.StringVar(&values.sysroot, "android-sysroot", "", "Android host: NDK sysroot slice for the game link")
	flags.StringVar(&values.sdlInclude, "android-sdl-include", "", "Android host: SDL3 and SDL3_ttf header directory")
	flags.StringVar(&values.sdlLib, "android-sdl-lib", "", "Android host: directory holding the app's libSDL3.so and libSDL3_ttf.so")
}

// validate requires the Android host inputs on Android and refuses them
// elsewhere, so a desktop build can never silently cross-compile.
func (values androidHostFlags) validate(buildWorkspace string) error {
	given := values.sysroot != "" || values.sdlInclude != "" || values.sdlLib != ""
	if hostOS != "android" {
		if given {
			return errors.New("--android-* options are only for the Android Builder app")
		}
		return nil
	}
	if values.sysroot == "" || values.sdlInclude == "" || values.sdlLib == "" {
		return errors.New("the Android Builder needs --android-sysroot, --android-sdl-include and --android-sdl-lib")
	}
	if buildWorkspace == "" {
		return errors.New("the Android Builder needs a private --build-workspace")
	}
	for _, path := range []string{values.sysroot, values.sdlInclude, values.sdlLib} {
		if !filepath.IsAbs(path) {
			return fmt.Errorf("Android host path must be absolute: %s", path)
		}
	}
	return nil
}

// buildArgs are the snesbuild build arguments that select the Android game.
func (values androidHostFlags) buildArgs() []string {
	if hostOS != "android" {
		return nil
	}
	return []string{"--target", androidTarget,
		"--android-sysroot", values.sysroot,
		"--sdl-include", values.sdlInclude, "--sdl-lib", values.sdlLib}
}

type androidLaunchEvent struct {
	Event       string `json:"event"`
	Library     string `json:"library"`
	DataRoot    string `json:"dataRoot"`
	ROM         string `json:"rom,omitempty"`
	ModRecovery string `json:"modRecovery,omitempty"`
}

var (
	androidHostOutput      io.Writer = os.Stdout
	androidHostOutputMutex sync.Mutex
)

// launchAndroidGame asks the app to open its game activity. The app loads the
// library itself, in its own process, so an exiting game never takes the
// Builder down with it.
func launchAndroidGame(result builder.Result) error {
	info, err := os.Stat(result.BinaryPath)
	if err != nil {
		return fmt.Errorf("the built game is missing: %w", err)
	}
	if !info.Mode().IsRegular() {
		return fmt.Errorf("%s is not a game library", result.BinaryPath)
	}
	if info.Mode().Perm()&0o222 != 0 {
		return fmt.Errorf("%s is writable; rebuild the game", result.BinaryPath)
	}
	event := androidLaunchEvent{Event: "launch", Library: result.BinaryPath,
		DataRoot: result.WorkingDir, ModRecovery: result.ModRecovery}
	if rom := findInstalledROM(result.WorkingDir); rom != "" {
		event.ROM = filepath.Join(result.WorkingDir, rom)
	}
	data, err := json.Marshal(event)
	if err != nil {
		return err
	}
	androidHostOutputMutex.Lock()
	defer androidHostOutputMutex.Unlock()
	_, err = fmt.Fprintf(androidHostOutput, "%s%s\n", androidHostEventPrefix, data)
	return err
}

// androidGameLibrary is the published game in an Android output folder.
func androidGameLibrary(dir string) string {
	path := filepath.Join(dir, "libmain.so")
	if info, err := os.Stat(path); err == nil && info.Mode().IsRegular() {
		return path
	}
	return ""
}
