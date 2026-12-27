package main

import (
	"context"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"

	"github.com/DerrickGold/ar-recomp/installer/internal/builder"
	"github.com/DerrickGold/ar-recomp/installer/internal/buildworkspace"
	"github.com/DerrickGold/ar-recomp/installer/internal/desktop"
	"github.com/DerrickGold/ar-recomp/installer/internal/subprocess"
)

type guiFlags struct {
	buildWorkspace, inputID                            string
	root, outputDir, toolchainDir, optimize, snesbuild string
	appFormat, appImageTool, appImageRuntime           string
	readyFile                                          string
	importSearchDir                                    string
	jobs                                               int
	allowStubs, noOpen                                 bool
	standaloneOutput                                   bool
	android                                            androidHostFlags
}

func runGUI(args []string) error {
	flags := flag.NewFlagSet("gui", flag.ContinueOnError)
	values := guiFlags{}
	playSession := flags.Bool("play-session", false, "close the Builder when the game exits and return its status")
	bigScreen := flags.Bool("big-screen", false, "show the controller interface")
	gameWindowMode := flags.String("game-window-mode", "", "window mode for --play-session: saved, windowed, or borderless (default: follow RecompLauncher Big Picture)")
	var roms, modDirectories []string
	flags.Func("mods-dir", "scan an external mod directory (repeatable)", func(directory string) error {
		path, err := filepath.Abs(directory)
		if err == nil {
			modDirectories = append(modDirectories, path)
		}
		return err
	})
	flags.Func("rom", "preselect a ROM (repeat for additional supported ROMs)", func(path string) error {
		roms = append(roms, path)
		return nil
	})
	firstBuild := flags.Bool("build-on-first-run", false, "build automatically when the ActRaiser (USA) ROM is supplied for a new installation")
	desktopGate := flags.Bool("desktop-start-gate", false, "wait for desktop process supervision before initializing")
	flags.StringVar(&values.buildWorkspace, "build-workspace", "", "private scratch directory; enables read-only bundled source")
	flags.StringVar(&values.inputID, "input-id", "", "verified bundled payload identity")
	flags.StringVar(&values.root, "root", ".", "game project root")
	flags.StringVar(&values.outputDir, "output-dir", "", "playable output folder (default: project root)")
	flags.BoolVar(&values.standaloneOutput, "standalone-output", false, "keep all playable data in output-dir, independent of build inputs")
	flags.StringVar(&values.importSearchDir, "import-search-dir", "", "folder beside the desktop Builder to check for previous installations")
	flags.StringVar(&values.toolchainDir, "toolchain-dir", "snesrecomp-go", "snesrecomp-go module directory")
	flags.StringVar(&values.optimize, "optimize", "-O2", "hermetic optimization level")
	flags.StringVar(&values.snesbuild, "snesbuild", "", "trusted snesbuild executable (default: bundled sibling, source build, then PATH)")
	flags.StringVar(&values.appFormat, "app-format", "", "desktop output: app, appimage, appdir, or folder (default: native application)")
	flags.StringVar(&values.appImageTool, "appimagetool", "", "local appimagetool executable")
	flags.StringVar(&values.appImageRuntime, "appimage-runtime", "", "local type-2 AppImage runtime")
	flags.IntVar(&values.jobs, "jobs", runtime.NumCPU(), "parallel generation/build workers")
	flags.BoolVar(&values.allowStubs, "allow-stubs", false, "complete despite the inherited hard-stub backlog")
	flags.BoolVar(&values.noOpen, "no-open", false, "print the local URL without opening a browser")
	addAndroidHostFlags(flags, &values.android)
	flags.StringVar(&values.readyFile, "ready-file", "", "create a private JSON session descriptor for a desktop host")
	if err := flags.Parse(args); err != nil {
		return err
	}
	if err := values.android.validate(values.buildWorkspace); err != nil {
		return err
	}
	sessionWindowMode, err := playSessionWindowMode(*gameWindowMode, os.Getenv("RECOMPLAUNCHER_MODE"))
	if err != nil {
		return err
	}
	if *desktopGate {
		if err := subprocess.WaitForDesktopGate(os.Stdin); err != nil {
			return err
		}
	}

	root, err := filepath.Abs(values.root)
	if err != nil {
		return err
	}
	outputDir := values.outputDir
	if outputDir == "" {
		outputDir = root
	} else if !filepath.IsAbs(outputDir) {
		outputDir = filepath.Join(root, outputDir)
	}
	outputDir, err = filepath.Abs(outputDir)
	if err != nil {
		return err
	}

	dataRoot := root
	if values.buildWorkspace != "" {
		values.buildWorkspace, err = filepath.Abs(values.buildWorkspace)
		if err != nil {
			return err
		}
		if !values.standaloneOutput || !buildworkspace.ValidID(values.inputID) {
			return fmt.Errorf("read-only bundled builds require --standalone-output and a verified --input-id")
		}
		if err := buildworkspace.Separate(root, values.buildWorkspace, outputDir); err != nil {
			return err
		}
		if err := buildworkspace.Prepare(values.buildWorkspace); err != nil {
			return err
		}
	}
	if values.standaloneOutput {
		dataRoot = outputDir
		// A phone has no earlier desktop installation beside the app to import.
		if values.importSearchDir == "" && hostOS != "android" {
			values.importSearchDir = filepath.Dir(outputDir)
		}
		if values.buildWorkspace == "" {
			if err := builder.PrepareRuntimeAssets(root); err != nil {
				return err
			}
		}
		if err := desktop.PreparePortableData(root, dataRoot, builder.RuntimeSeedAssets()); err != nil {
			return err
		}
	}
	fmt.Fprintf(os.Stdout, "Build inputs: %s\nBuild workspace: %s\nGame output: %s\n", root, values.buildWorkspace, outputDir)
	buildChecker := &gameBuildChecker{outputDir: outputDir, inputID: bundledBuildID(root, values.inputID), version: version}
	var launchSession func(builder.Result) (<-chan error, error)
	launch := launchBuiltGame
	if hostOS == "android" {
		launch = func(result builder.Result) (<-chan error, error) {
			return nil, launchAndroidGame(result)
		}
	} else if *playSession {
		launchSession = func(result builder.Result) (<-chan error, error) {
			return startGameSession(result, sessionWindowMode)
		}
	}
	return builder.Run(context.Background(), builder.Options{
		Title:           "ActRaiser Recomp Builder",
		Version:         version,
		BigScreen:       *bigScreen,
		LaunchROMs:      roms,
		BuildOnFirstRun: *firstBuild,
		ControllerHint:  os.Getenv("RECOMPLAUNCHER_PAD"),
		ProjectRoot:     dataRoot,
		ModDirectories:  modDirectories,
		ImportSearchDir: values.importSearchDir,
		OpenBrowser:     !values.noOpen,
		Stdout:          os.Stdout,
		Ready: func(address string) error {
			if values.readyFile == "" {
				return nil
			}
			return writeGUIReadyFile(values.readyFile, address)
		},
		Build: func(ctx context.Context, romPath string, output io.Writer) (builder.Result, error) {
			return buildFromGUI(ctx, values, root, outputDir, romPath, output)
		},
		Launch:        launch,
		LaunchSession: launchSession,
		// Lets the GUI open as a launcher beside an existing build, and refuse a
		// rebuild whose inputs have been cleaned away. See install_state.go for
		// the two file sets and why they differ.
		Detect: func() builder.InstallState {
			state := detectInstallState(root, outputDir)
			if state.CanLaunch {
				state.Build = buildChecker.Check(state.Result.BinaryPath)
			}
			if values.buildWorkspace != "" {
				state.CanSlim = false
			}
			if values.standaloneOutput {
				state.Result.WorkingDir = dataRoot
			}
			return state
		},
		MeasureSlim: func() int64 {
			if values.buildWorkspace != "" {
				return 0
			}
			return measureSlimBytes(root)
		},
		Slim: func(output io.Writer) error {
			if values.buildWorkspace != "" {
				return fmt.Errorf("bundled inputs are read-only; only private build caches may be removed")
			}
			return slimInstall(root, outputDir, output)
		},
	})
}

func writeGUIReadyFile(path, address string) error {
	data, err := json.Marshal(struct {
		Schema int    `json:"schema"`
		URL    string `json:"url"`
	}{1, address})
	if err != nil {
		return err
	}
	// Only create the host's new private file; never follow or replace a
	// pre-existing path. The host owns its directory and removes it on exit.
	f, err := os.OpenFile(path, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0600)
	if err != nil {
		return err
	}
	_, writeErr := f.Write(append(data, '\n'))
	closeErr := f.Close()
	if writeErr != nil {
		return writeErr
	}
	return closeErr
}

// launchBuiltGame starts the game.
//
// PREFERRED PATH: run the binary directly, from the working directory the
// generated script would have used, with the same arguments. The script is still
// written and is still how you play without this GUI -- that is its actual
// purpose -- but the GUI no longer goes THROUGH it, for two reasons:
//
//   - `open`/`start` report success once the OS accepts the handoff, so a
//     missing, non-executable, or immediately-crashing game looked like a
//     successful launch. Running the binary means Start() fails for real.
//   - It is one fewer process hop, and it keeps working if the script is deleted.
//
// The argument list mirrors project.launcher(): the ROM path, then
// `--config config.ini` resolved against the working directory.
func launchBuiltGame(result builder.Result) (<-chan error, error) {
	command, err := builtGameCommand(result)
	if err != nil {
		return nil, err
	}
	if command == nil {
		return nil, launchViaScript(result)
	}
	// Closing the standalone Workshop must let the game keep running.
	if result.WindowReadyPath != "" {
		command.Env = append(command.Environ(), "AR_WINDOW_READY_PATH="+result.WindowReadyPath)
	}
	detachFromBuilder(command)
	return startLoggedGame(command, result.WorkingDir)
}

func playSessionWindowMode(requestedMode, launcherMode string) (string, error) {
	if requestedMode == "" && launcherMode == "bigpicture" {
		requestedMode = "borderless"
	}
	switch requestedMode {
	case "", "saved":
		return "", nil
	case "windowed":
		return "Windowed", nil
	case "borderless":
		return "Borderless", nil
	default:
		return "", fmt.Errorf("invalid --game-window-mode %q; use saved, windowed, or borderless", requestedMode)
	}
}

func startGameSession(result builder.Result, windowMode string) (<-chan error, error) {
	command, err := builtGameCommand(result)
	if err != nil {
		return nil, err
	}
	if command == nil {
		return nil, fmt.Errorf("rebuild the game to use a tracked play session")
	}
	// Keep the game's writable data at the directory the launcher backs up.
	command.Env = append(command.Environ(), "AR_USER_DATA_DIR="+result.WorkingDir,
		"AR_SESSION_WINDOW_MODE="+windowMode)
	done, _, err := startGameProcess(command, result.WorkingDir)
	return done, err
}

func builtGameCommand(result builder.Result) (*exec.Cmd, error) {
	if strings.HasSuffix(result.OutputPath, ".app") || strings.HasSuffix(result.OutputPath, ".AppImage") || strings.HasSuffix(result.OutputPath, ".AppDir") {
		path := result.OutputPath
		var arguments []string
		if strings.HasSuffix(path, ".app") {
			path = filepath.Join(path, "Contents", "MacOS", "actraiser-builder")
			arguments = []string{"app-launch"}
		} else if strings.HasSuffix(path, ".AppDir") {
			path = filepath.Join(path, "AppRun")
		}
		command := exec.Command(path, arguments...)
		command.Dir = result.WorkingDir
		command.Env = append(command.Environ(), builder.ModRecoveryEnv+"="+result.ModRecovery)
		return command, nil
	}
	if result.BinaryPath == "" {
		// Older Result (or a host that only knows the script): fall back to the
		// previous behaviour rather than refusing to launch.
		return nil, nil
	}
	info, err := os.Stat(result.BinaryPath)
	if err != nil {
		return nil, fmt.Errorf("the built game is missing: %w", err)
	}
	if !info.Mode().IsRegular() {
		return nil, fmt.Errorf("%s is not a runnable file", result.BinaryPath)
	}
	arguments := []string{}
	if rom := findInstalledROM(result.WorkingDir); rom != "" {
		arguments = append(arguments, rom)
	}
	arguments = append(arguments, "--config", "config.ini")

	command := exec.Command(result.BinaryPath, arguments...)
	command.Dir = result.WorkingDir
	command.Env = append(command.Environ(), builder.ModRecoveryEnv+"="+result.ModRecovery)
	return command, nil
}

// launchViaScript is the pre-existing indirect path, kept as a fallback.
func launchViaScript(result builder.Result) error {
	if result.OutputPath == "" {
		return fmt.Errorf("the completed build has no launcher")
	}
	var command *exec.Cmd
	switch runtime.GOOS {
	case "darwin":
		command = exec.Command("open", result.OutputPath)
	case "windows":
		command = exec.Command("cmd", "/c", "start", "", result.OutputPath)
	default:
		command = exec.Command(result.OutputPath)
	}
	command.Env = append(command.Environ(), builder.ModRecoveryEnv+"="+result.ModRecovery)
	if result.WindowReadyPath != "" {
		command.Env = append(command.Environ(), "AR_WINDOW_READY_PATH="+result.WindowReadyPath)
	}
	detachFromBuilder(command)
	if err := command.Start(); err != nil {
		return fmt.Errorf("launch game: %w", err)
	}
	return nil
}
