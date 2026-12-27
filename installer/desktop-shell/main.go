package main

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"sync"

	"github.com/DerrickGold/ar-recomp/installer/desktop-shell/internal/host"
	"github.com/DerrickGold/ar-recomp/installer/desktop-shell/internal/winbundle"
	"github.com/DerrickGold/ar-recomp/installer/internal/appicons"
	"github.com/DerrickGold/ar-recomp/installer/internal/builder"
	"github.com/wailsapp/wails/v2"
	"github.com/wailsapp/wails/v2/pkg/menu"
	"github.com/wailsapp/wails/v2/pkg/options"
	"github.com/wailsapp/wails/v2/pkg/options/assetserver"
	"github.com/wailsapp/wails/v2/pkg/options/linux"
	"github.com/wailsapp/wails/v2/pkg/options/mac"
	wruntime "github.com/wailsapp/wails/v2/pkg/runtime"
)

func main() {
	if len(os.Args) > 1 && os.Args[1] == "mods" {
		os.Exit(builder.RunMods(os.Args[2:], os.Stdout, os.Stderr))
	}
	if err := runDesktop(); err != nil && !errors.Is(err, context.Canceled) && !errors.Is(err, errAlreadyRunning) {
		var exit *exec.ExitError
		if errors.As(err, &exit) && exit.ExitCode() > 0 {
			os.Exit(exit.ExitCode())
		}
		if !errors.Is(err, errWebview2Missing) {
			showStartupError(err)
		}
		os.Exit(1)
	}
}

func openGameFolder(path string) error {
	program := "xdg-open"
	switch runtime.GOOS {
	case "darwin":
		program = "/usr/bin/open"
	case "windows":
		program = "explorer.exe"
	}
	cmd := exec.Command(program, path)
	if err := cmd.Start(); err != nil {
		return err
	}
	go cmd.Wait()
	return nil
}

func defaultBigScreen(platform string, getenv func(string) string) bool {
	if getenv("RECOMPLAUNCHER_MODE") == "bigpicture" {
		return true
	}
	if platform != "linux" {
		return false
	}
	// A nested Gamescope can set XDG_CURRENT_DESKTOP even in Desktop Mode.
	// Prefer the login session when it is available.
	if session := strings.ToLower(getenv("XDG_SESSION_DESKTOP")); session != "" {
		return session == "gamescope" || strings.HasPrefix(session, "gamescope-")
	}
	return strings.EqualFold(getenv("XDG_CURRENT_DESKTOP"), "gamescope")
}

func runDesktop() error {
	payload := flag.String("payload", "", "development-only: clean manifested installer tree")
	workspace := flag.String("workspace", "", "dedicated writable workspace; default: sidecar or per-user app data")
	outputDir := flag.String("output-dir", "", "playable game folder (default: ActRaiserRecomp beside this Builder)")
	webview := flag.String("webview-runtime", "", "Windows development: Fixed Version WebView2 runtime directory instead of the system runtime")
	jobs := flag.Int("jobs", 0, "build workers (0 uses builder default; use 1 on low-memory machines)")
	verifyBundle := flag.Bool("verify-bundle", false, "fully verify bundled files instead of reusing unchanged-file checks")
	playSession := flag.Bool("play-session", false, "return to the calling launcher when the game exits")
	bigScreen := flag.Bool("big-screen", defaultBigScreen(runtime.GOOS, os.Getenv), "open the fullscreen controller interface")
	gameWindowMode := flag.String("game-window-mode", "", "window mode for --play-session: saved, windowed, or borderless (default: follow RecompLauncher Big Picture)")
	var roms, modDirectories []string
	flag.Func("mods-dir", "scan an external mod directory (repeatable)", func(directory string) error {
		path, err := filepath.Abs(directory)
		if err == nil {
			modDirectories = append(modDirectories, path)
		}
		return err
	})
	flag.Func("rom", "preselect a ROM (repeat for additional supported ROMs)", func(rom string) error {
		extension := strings.ToLower(filepath.Ext(rom))
		if extension != ".sfc" && extension != ".smc" {
			return nil
		}
		path, err := filepath.Abs(rom)
		if err == nil {
			roms = append(roms, path)
		}
		return err
	})
	firstBuild := flag.Bool("build-on-first-run", false, "build automatically when the ActRaiser (USA) ROM is supplied for a new installation")
	flag.Parse()
	developmentPayload := *payload != ""
	if *jobs < 0 {
		return fmt.Errorf("--jobs must not be negative")
	}
	if err := requireWebview2(*webview); err != nil {
		return err
	}
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	splash, err := beginStartup(*workspace, cancel)
	if err != nil {
		return err
	}
	defer splash.Close()
	verifiedPayload, err := prepareEmbedded(ctx, payload, workspace, *verifyBundle, splash.Update)
	if err != nil {
		return err
	}
	if err := ctx.Err(); err != nil {
		return err
	}
	splash.Update(winbundle.Progress{Stage: "Opening the Builder window"})
	winOptions, err := webviewOptions(*workspace, *payload, *webview)
	if err != nil {
		return err
	}
	bridge := &host.Bridge{}
	var mu sync.Mutex
	var backend *host.Backend
	var unlock func()
	var startup sync.WaitGroup
	startup.Add(1)
	appMenu := menu.NewMenu()
	if runtime.GOOS == "darwin" {
		appMenu.Append(menu.AppMenu())
	}
	appMenu.Append(menu.EditMenu())
	appOptions := &options.App{
		Title: "ActRaiser Recomp Builder", Width: 1180, Height: 740, MinWidth: 800, MinHeight: 600,
		BackgroundColour: options.NewRGB(24, 27, 36),
		AssetServer:      &assetserver.Options{Handler: bridge}, Menu: appMenu,
		// WebKit uses GLib's program name for its default on-disk profile.
		// It must not create the global build workspace before PrepareSession owns it.
		Linux:   &linux.Options{ProgramName: host.Name + "WebView", WebviewGpuPolicy: linux.WebviewGpuPolicyOnDemand, Icon: appicons.Builder.PNG(256)},
		Windows: winOptions,
		Mac: &mac.Options{DisableEscapeExitsFullscreen: true,
			Preferences: &mac.Preferences{EnableAutoplayWithoutUserAction: mac.Enabled}},
		OnDomReady: func(appctx context.Context) {
			splash.Handoff()
			if ctx.Err() != nil {
				wruntime.Quit(appctx)
			}
		},
		// No frontend Go bindings, remote content, telemetry, or updater.
		OnStartup: func(appctx context.Context) {
			bridge.SetSavePicker(func(name, title string) (string, error) {
				extension := filepath.Ext(name)
				return wruntime.SaveFileDialog(appctx, wruntime.SaveDialogOptions{
					Title: title, DefaultFilename: name, CanCreateDirectories: true,
					Filters: []wruntime.FileFilter{{DisplayName: extension, Pattern: "*" + extension}},
				})
			})
			bridge.SetFullscreenHandler(func(fullscreen bool) {
				if fullscreen {
					wruntime.WindowFullscreen(appctx)
				} else {
					wruntime.WindowUnfullscreen(appctx)
				}
			})
			go func() {
				defer startup.Done()
				if ctx.Err() != nil {
					return
				}
				bridge.Progress("Locating the Builder payload…")
				executable, err := os.Executable()
				if err != nil {
					bridge.Fail(err)
					return
				}
				artifact := executable
				var container string
				if *payload == "" {
					artifact, *payload, err = host.Discover(executable, os.Getenv("APPIMAGE"))
					if err == nil {
						container, _, err = host.Discover(executable, "")
					}
				} else {
					*payload, err = filepath.Abs(*payload)
				}
				if err != nil {
					bridge.Fail(err)
					return
				}
				work, err := host.DefaultWorkspace(artifact, *workspace)
				if err != nil {
					bridge.Fail(err)
					return
				}
				if container != "" {
					if err = host.ValidateWorkspace(work, container); err != nil {
						bridge.Fail(err)
						return
					}
				}
				var inputID string
				if verifiedPayload != nil {
					inputID, err = verifiedPayload.PrepareSession(ctx, *payload, work)
				} else if !developmentPayload {
					inputID, err = host.PrepareCachedSession(ctx, *payload, work, *verifyBundle, bridge.Progress)
				} else {
					inputID, err = host.PrepareSession(ctx, *payload, work, bridge.Progress)
				}
				if err != nil {
					bridge.Fail(err)
					return
				}
				release, err := host.Lock(work)
				if err != nil {
					bridge.Fail(err)
					return
				}
				mu.Lock()
				unlock = release
				mu.Unlock()
				selection := host.NewOutputSelection(artifact, work, *payload, container)
				selection.SetBigScreen(*bigScreen)
				selection.SetReveal(openGameFolder)
				selection.SetChooser(func() (string, error) {
					return wruntime.OpenDirectoryDialog(appctx, wruntime.OpenDialogOptions{
						Title: "Choose the exact ActRaiserRecomp game output folder", CanCreateDirectories: true})
				})
				bridge.SetOutputSelection(selection)
				output, err := selection.Initial(ctx, *outputDir)
				if err != nil {
					bridge.Fail(err)
					return
				}
				var b *host.Backend
				for {
					bridge.Progress("Starting the local Workshop… Game output: " + output)
					b, err = host.StartBundledBackend(ctx, work, *payload, inputID, output, *jobs, host.BackendOptions{
						ArtifactDirectory: filepath.Dir(artifact), PlaySession: *playSession, BigScreen: *bigScreen,
						GameWindowMode: *gameWindowMode, ROMs: roms, BuildOnFirstRun: *firstBuild, ModDirectories: modDirectories,
					})
					if err == nil {
						break
					}
					if ctx.Err() != nil || *outputDir != "" {
						bridge.Fail(err)
						return
					}
					selection.Retry(err)
					output, err = selection.Wait(ctx)
					if err != nil {
						return
					}
				}
				mu.Lock()
				backend = b
				mu.Unlock()
				if err := selection.Started(); err != nil {
					bridge.Progress("Could not finalize the saved destination: " + err.Error())
				}
				bridge.Connect(b.URL)
				go func() {
					<-b.Done
					select {
					case <-ctx.Done():
						return
					default:
						wruntime.Quit(appctx)
					}
				}()
			}()
		},
		OnBeforeClose: func(context.Context) bool {
			mu.Lock()
			b := backend
			mu.Unlock()
			return bridge.BeforeClose(b)
		},
		OnShutdown: func(context.Context) {
			// Cancel initialization, not the running backend: Stop owns its
			// graceful HTTP shutdown and must let in-flight helpers unwind.
			cancel()
			startup.Wait()
			mu.Lock()
			b, release := backend, unlock
			mu.Unlock()
			if b != nil {
				b.Stop()
			}
			if release != nil {
				release()
			}
		},
	}
	if *bigScreen {
		appOptions.WindowStartState = options.Fullscreen
	}
	enableSmokeTest(appOptions)
	rendererURL, stopRenderer, err := host.StartRenderer(appOptions.AssetServer.Handler)
	if err != nil {
		return err
	}
	defer stopRenderer()
	bridge.SetRendererURL(rendererURL)
	appOptions.AssetServer.Handler = http.HandlerFunc(bridge.Bootstrap)
	if err := ctx.Err(); err != nil {
		return err
	}
	if err := wails.Run(appOptions); err != nil {
		return err
	}
	if *playSession {
		mu.Lock()
		defer mu.Unlock()
		if backend != nil {
			return backend.Result()
		}
	}
	return nil
}
