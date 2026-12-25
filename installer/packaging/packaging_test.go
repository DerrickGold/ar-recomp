package packaging_test

import (
	"archive/zip"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

// Exercise the real post-package gate on tiny ROM-free archives. This cannot
// replace release-file inspection, but keeps the new dependency/leak checks
// effective even when ordinary CI does not package an entire compiler SDK.
func TestLocalizationPackageGate(t *testing.T) {
	cmake, err := exec.LookPath("cmake")
	if err != nil {
		t.Skip("CMake required for the distribution gate")
	}
	template, err := os.ReadFile("check_package.cmake.in")
	if err != nil {
		t.Fatal(err)
	}
	files := []string{
		"recomplauncher.json",
		"utils/build-inputs.sha256",
		"utils/docs/README.md", "utils/docs/manual.md", "utils/docs/builder-workshop.md",
		"utils/docs/android.md", "utils/docs/actraiser-1/README.md", "utils/docs/actraiser-1/action-environments.md",
		"utils/docs/desktop-packaging.md", "utils/docs/actraiser-1/regional-settings.md", "utils/docs/actraiser-1/regional-media.md",
		"utils/docs/actraiser-1/regional-differences.md", "utils/docs/actraiser-1/randomizer.md",
		"utils/docs/text-template-core.md", "utils/docs/diorama-depth-shapes.md",
		"utils/docs/performance-overlay.md", "utils/docs/GAME-LICENSE.txt",
		"utils/snesrecomp-go/runtime/docs/README.md", "utils/snesrecomp-go/runtime/docs/API_REFERENCE.md",
		"utils/snesrecomp-go/runtime/docs/GAME_ENHANCEMENT_INTEGRATION.md", "utils/snesrecomp-go/runtime/docs/INPUT_AND_BOOT.md",
		"utils/docs/language-packs.md", "utils/docs/language-pack-format.md", "utils/docs/instrument-packs.md",
		"utils/docs/language-authoring-reference.json", "utils/docs/language-archive.schema.json",
		"utils/examples/language-pack/pack.ini", "utils/examples/language-pack/text/example.artext",
		"utils/examples/example.fr-ca.arlang",
		"utils/game-assets/fonts/noto/NotoSans-SemiCondensedExtraBold.ttf",
		"utils/game-assets/fonts/noto/NotoSansJP-Bold.otf", "utils/game-assets/fonts/noto/NotoSansJP-OFL.txt",
		"utils/game-assets/fonts/noto/NotoSansArabic-Bold.ttf", "utils/game-assets/fonts/noto/NotoSansHebrew-Bold.ttf",
		"utils/LICENSE", "utils/LICENSE_SCOPE.md", "utils/ATTRIBUTION.md", "utils/THIRD_PARTY_NOTICES.md", "utils/ACTRAISER-THIRD-PARTY-NOTICES.md",
		"utils/third_party/sheenbidi/LICENSE", "utils/licenses/SheenBidi/LICENSE",
		"utils/third_party/smaa/LICENSE.txt", "utils/third_party/smaa/AreaTex.h", "utils/third_party/smaa/SearchTex.h",
		"utils/licenses/SDL3/LICENSE.txt", "utils/licenses/sdl-sdk.lock.json",
		"utils/third_party/sheenbidi/Source/SheenBidi.c", "utils/third_party/sheenbidi/Headers/SheenBidi/SheenBidi.h", "utils/src/platform/sdl/bidi_text_sdl.c",
		"utils/game-assets/fonts/noto/OFL.txt", "utils/snesrecomp-go/runtime/LICENSE", "utils/snesrecomp-go/runtime/NOTICE.md", "utils/snesrecomp-go/runtime/PROVENANCE.md", "utils/snesrecomp-go/runtime/licenses/Snaggletooth-LICENSE.txt",
		"utils/runtime.a", "utils/runtime_module.a", "utils/tools/sdl3/lib/SDL3.dll", "utils/tools/sdl3/lib/SDL3_ttf.dll", "utils/tools/sdl3/lib/SDL3_ttf.lib", "utils/tools/sdl3/include/SDL3_ttf/SDL_ttf.h", "utils/tools/sdl3/licenses/SDL3_ttf/LICENSE.txt",
		"utils/licenses/SDL3_ttf/LICENSE.txt", "utils/licenses/SDL3_ttf/FreeType-FTL.txt", "utils/licenses/SDL3_ttf/HarfBuzz-COPYING.txt", "utils/licenses/SDL3_ttf/PlutoSVG-LICENSE.txt", "utils/licenses/SDL3_ttf/PlutoVG-LICENSE.txt",
		"utils/tools/actraiser-builder", "utils/tools/snesbuild",
		"utils/tools/sdl3/include/SDL3/SDL.h", "utils/tools/sdl3/lib/libSDL3.so", "utils/tools/sdl3/lib/libSDL3.so.0",
		"utils/tools/sdl3/lib/libSDL3_ttf.so", "utils/tools/sdl3/lib/libSDL3_ttf.so.0",
		"utils/tools/appimagetool", "utils/tools/appimage-runtime",
		"utils/licenses/AppImage/appimagetool-LICENSE.txt", "utils/licenses/AppImage/runtime-LICENSE.txt",
	}
	configured := strings.NewReplacer(
		"@SNESBUILD_LEAK_PATTERNS@", "/invented/build/machine",
		"@SNESBUILD_ALLOWED_TOPLEVEL@", "utils;recomplauncher.json",
		"@SNESBUILD_SCAN_EXEMPT_DIRS@", "utils/tools",
		"@SNESBUILD_RUNTIME_ARCHIVE_RELATIVE@", "utils/runtime.a",
		"@SNESBUILD_RUNTIME_SOURCE_PATHS@", "utils/snesrecomp-go/runtime/src",
		"@SNESBUILD_REQUIRED_SDL_RUNTIME@", "utils/tools/sdl3/lib/SDL3.dll",
		"@SNESBUILD_REQUIRED_TTF_RUNTIME@", "utils/tools/sdl3/lib/SDL3_ttf.dll",
		"@SNESBUILD_REQUIRED_TTF_LINK@", "utils/tools/sdl3/lib/SDL3_ttf.lib",
		"@_exe_suffix@", "",
	).Replace(string(template))
	for _, tc := range []struct {
		name, omit, add, goos string
		corruptIdentity       bool
	}{
		{name: "valid"},
		{name: "valid Linux", goos: "linux"},
		{name: "missing Linux launcher profile", goos: "linux", omit: "recomplauncher.json"},
		{name: "missing private runtime", omit: "utils/runtime_module.a"},
		{name: "missing build identity", omit: "utils/build-inputs.sha256"},
		{name: "invalid build identity", corruptIdentity: true},
		{name: "missing SDL lock", omit: "utils/licenses/sdl-sdk.lock.json"},
		{name: "missing SDL notice", omit: "utils/licenses/SDL3/LICENSE.txt"},
		{name: "missing Linux SDL headers", goos: "linux", omit: "utils/tools/sdl3/include/SDL3/SDL.h"},
		{name: "missing Linux SDL link library", goos: "linux", omit: "utils/tools/sdl3/lib/libSDL3.so"},
		{name: "missing Linux SDL runtime", goos: "linux", omit: "utils/tools/sdl3/lib/libSDL3.so.0"},
		{name: "missing Linux ttf runtime", goos: "linux", omit: "utils/tools/sdl3/lib/libSDL3_ttf.so.0"},
		{name: "missing AppImage tool", goos: "linux", omit: "utils/tools/appimagetool"},
		{name: "missing AppImage runtime", goos: "linux", omit: "utils/tools/appimage-runtime"},
		{name: "missing AppImage notice", goos: "linux", omit: "utils/licenses/AppImage/runtime-LICENSE.txt"},
		{name: "missing bidi source", omit: "utils/third_party/sheenbidi/Source/SheenBidi.c"},
		{name: "missing bidi header", omit: "utils/third_party/sheenbidi/Headers/SheenBidi/SheenBidi.h"},
		{name: "missing bidi notice", omit: "utils/licenses/SheenBidi/LICENSE"},
		{name: "missing Japanese UI font", omit: "utils/game-assets/fonts/noto/NotoSansJP-Bold.otf"},
		{name: "missing Arabic UI font", omit: "utils/game-assets/fonts/noto/NotoSansArabic-Bold.ttf"},
		{name: "missing Hebrew UI font", omit: "utils/game-assets/fonts/noto/NotoSansHebrew-Bold.ttf"},
		{name: "missing shared font notice", omit: "utils/game-assets/fonts/noto/OFL.txt"},
		{name: "missing Japanese UI notice", omit: "utils/game-assets/fonts/noto/NotoSansJP-OFL.txt"},
		{name: "missing runtime", omit: "utils/tools/sdl3/lib/SDL3_ttf.dll"},
		{name: "missing link", omit: "utils/tools/sdl3/lib/SDL3_ttf.lib"},
		{name: "missing header", omit: "utils/tools/sdl3/include/SDL3_ttf/SDL_ttf.h"},
		{name: "missing persistent notice", omit: "utils/licenses/SDL3_ttf/HarfBuzz-COPYING.txt"},
		{name: "uppercase ROM", add: "utils/local.SFC"},
		{name: "AR2 ROM", add: "utils/ar2.sfc"},
		{name: "experimental NDS adapter", add: "utils/platforms/nds/actraiser/game.c"},
		{name: "experimental NDS submodule", add: "utils/platforms/nds/snesds/runtime.c"},
		{name: "standalone NDS sources", add: "utils/snesrecomp-nds/runtime.c"},
		{name: "AR2 world pack", add: "utils/private.argame"},
		{name: "uppercase AR2 world pack", add: "utils/private.ARGAME"},
		{name: "AR2 Master pack", add: "utils/private.armaster"},
		{name: "regional graphics pack", add: "utils/private.armedia"},
		{name: "save checkpoint", add: "utils/private.archeckpoint"},
		{name: "renamed imported content", add: "utils/game-assets/imports/private.dat"},
		{name: "uppercase imported directory", add: "utils/GAME-ASSETS/IMPORTS/private.dat"},
		{name: "generated ROM code", add: "utils/src/gen/bank00.c"},
		{name: "alternate generated ROM code", add: "utils/src/generated/bank00.c"},
		{name: "source metadata", add: "utils/game-assets/languages/sources/metadata.json"},
		{name: "extracted scenery", add: "utils/game-assets/workshop/us-scene-v1.json"},
		{name: "private backup", add: "utils/work.arproject"},
		{name: "private notes", add: "utils/development/tasks.md"},
		{name: "renderer architecture", add: "utils/docs/rendering-engine.md"},
		{name: "release notes", add: "utils/docs/release-notes.md"},
		{name: "online regional evidence", add: "utils/docs/actraiser-1/regional-differences-technical.md"},
		{name: "online symbol map", add: "utils/docs/actraiser-1/research-symbol-map.md"},
		{name: "old flat game reference", add: "utils/docs/ram-map.md"},
		{name: "AR2 prototype research", add: "utils/docs/actraiser-2-prototype.md"},
		{name: "nested AR2 research", add: "utils/docs/actraiser-2/actraiser-2-seams.md"},
		{name: "nested AR1 research", add: "utils/docs/actraiser-1/actraiser-1-seams.md"},
		{name: "benchmark evidence", add: "utils/docs/evidence/probe/README.md"},
		{name: "runtime architecture", add: "utils/snesrecomp-go/runtime/docs/RUNTIME.md"},
		{name: "missing authoring reference", omit: "utils/docs/language-authoring-reference.json"},
		{name: "missing example archive", omit: "utils/examples/example.fr-ca.arlang"},
		{name: "unexpected example script", add: "utils/examples/language-pack/text/retail.artext"},
		{name: "unexpected example archive", add: "utils/examples/retail.arlang"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			dir := t.TempDir()
			archive := filepath.Join(dir, "fixture.zip")
			f, err := os.Create(archive)
			if err != nil {
				t.Fatal(err)
			}
			w := zip.NewWriter(f)
			for _, name := range append(append([]string(nil), files...), tc.add) {
				if name == "" || name == tc.omit {
					continue
				}
				entry, err := w.Create("fixture/" + name)
				if err != nil {
					t.Fatal(err)
				}
				content := "invented fixture"
				if name == "utils/build-inputs.sha256" && !tc.corruptIdentity {
					content = strings.Repeat("a", 64) + "\n"
				}
				if _, err := entry.Write([]byte(content)); err != nil {
					t.Fatal(err)
				}
			}
			if err := w.Close(); err != nil {
				t.Fatal(err)
			}
			if err := f.Close(); err != nil {
				t.Fatal(err)
			}
			script := filepath.Join(dir, "gate.cmake")
			platformConfigured := strings.ReplaceAll(configured, "@SNESBUILD_GOOS@", tc.goos)
			if err := os.WriteFile(script, []byte("cmake_minimum_required(VERSION 3.25)\n"+platformConfigured), 0644); err != nil {
				t.Fatal(err)
			}
			output, err := exec.Command(cmake, "-DCPACK_PACKAGE_FILES="+archive, "-P", script).CombinedOutput()
			if tc.omit == "" && tc.add == "" && !tc.corruptIdentity {
				if err != nil {
					t.Fatalf("valid rejected: %s", output)
				}
			} else if err == nil {
				t.Fatal("invalid package accepted")
			} else if tc.omit == "utils/build-inputs.sha256" || tc.corruptIdentity {
				if !strings.Contains(string(output), "builder identity check") {
					t.Fatalf("wrong identity rejection: %s", output)
				}
			} else if tc.omit == "recomplauncher.json" {
				if !strings.Contains(string(output), "RecompLauncher check:") {
					t.Fatalf("wrong launcher profile rejection: %s", output)
				}
			} else if tc.omit == "utils/runtime_module.a" {
				if !strings.Contains(string(output), "runner SDK check: missing isolated module archive") {
					t.Fatalf("wrong private runtime rejection: %s", output)
				}
			} else if !strings.Contains(string(output), "bundled SDL check") && !strings.Contains(string(output), "SDL3_ttf package check") && !strings.Contains(string(output), "localization distribution check") && !strings.Contains(string(output), "documentation distribution check") && !strings.Contains(string(output), "interface font check") && !strings.Contains(string(output), "license check") && !strings.Contains(string(output), "AppImage package check") {
				t.Fatalf("wrong rejection: %s", output)
			}
		})
	}
}
