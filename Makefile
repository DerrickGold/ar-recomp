# Root convenience targets for producing Builder releases.
#
# `make release` cross-builds every platform's self-contained bundle
# (plus SHA-256 sidecars) into ./release/:
# Portable ZIPs for macOS and Windows, Linux AppImages and browser Builder
# archives, and the signed Android Builder APK.
# Requires Go and CMake; the C
# toolchain and supported SDL3 redistributables are downloaded and bundled by
# the packaging project. Desktop releases also need native host packaging tools;
# macOS can cross-build all release targets without a VM.
# The full matrix also needs the Android SDK/NDK, JDK, and release signing key.
# See docs/desktop-packaging.md for Builder distribution prerequisites.
# DESKTOP=0 explicitly requests legacy archives instead of the default matrix.
# Linux x64 enforces glibc 2.35, and Linux ARM64 enforces glibc 2.38.
#
# The lower-level packaging-only CMake command (run from the packaging directory) is:
#   cd installer/packaging && cmake --workflow --preset release
# Individual platforms: `make release-macos-arm64`, `make release-linux-x86_64`,
# etc. Packaging does not run repository lint or tests. Use `make release-checked`
# or `make release-checked-<platform>` to run `check-release` before packaging.
# `make release-remote <host> [<host> ...]` splits targets across SSH aliases and
# optional localhost, then retrieves verified downloads into release/.
# Idle hosts take queued targets as they finish; each target is built once.
# android-arm64 always builds on this machine (localhost), where the signing
# key is, and is added as a local worker when localhost is not listed.
# No host configuration is saved in this tree.
# Checked targets share one gate per make invocation, including parallel builds.
# Check dependencies: CONTRIBUTING.md.
#
# Each platform's CMake build tree (which holds a freshly extracted ~180 MB Zig
# toolchain) is removed as soon as that bundle is staged into release/, so the
# large intermediate build data does not accumulate. The download cache
# (installer/packaging/cache) is kept so re-runs need no re-download. Pass
# KEEP_BUILD=1 to retain the per-platform build trees for debugging.
#
# Local development:
#   make dev          bootstrap a runnable optimized build from a clean or fresh
#                     tree in one step: regenerate the C (only if missing),
#                     configure, and build the `play` preset. Use this after a
#                     `make clean` or a fresh clone. Override the ROM with
#                     `make dev ROM=path.sfc`.
#   For the normal inner loop (after editing src/ or runtime C) just run
#   `cmake --build --preset play` directly. `make dev` always reapplies the
#   release preset first, so newly promoted feature defaults cannot remain
#   stale in an existing CMake cache.
#
#   make check        run the ordinary ROM-free gate: check-quality, the
#                     C/Python test suite (Debug, in build-check/), the Go tests
#                     of all three modules, and the shader header check when its
#                     tools are installed (it prints SKIPPED otherwise). The
#                     parts are also targets of their own: check-c, check-go,
#                     check-shaders. Set CHECK_JOBS=1 to run the tests serially.
#                     Without a ROM this cannot prove the game links: run
#                     `snesbuild build --hermetic` or `make check-cross` for the
#                     shipped build path.
#   make check-release   run make check, then the optimized C/Python suite.
#   make release-checked   run check-release, then package every platform.
#                     Use release-checked-<platform> for one destination.
#   make check-c-release run only the optimized C/Python suite.
#   make check-c-asan    run ROM-free tests with ASan + UBSan; failures stop the run.
#                     This separate diagnostic gate needs GCC or Clang.
#   make check-quality   require language tooling and enforce authored-code checks.
#                     Setup and conventions: CONTRIBUTING.md.
#   make check-constants  reject high-risk duplicate literals in authored code.
#   make check-render CONTROL=/path/to/baseline CANDIDATE=/path/to/game
#                     compare exact pixels and WRAM in Action, Diorama, Town
#                     and world navigation. Requires the ROM and a GPU;
#                     preserves evidence in a new temp directory.
#   make check-appimage   Linux-only, ROM-free finished AppImage acceptance.
#                     Uses the same packaging code and pinned tools shipped in
#                     the portable Builder; see docs/desktop-packaging.md.
#   make check-localization-roms  run the OPTIONAL five-ROM localization
#                     acceptance gate. `ctest` and a plain `go test` SKIP these
#                     cases when the regional ROMs are absent, so a green
#                     default run is not evidence that this gate ran. This
#                     target fails loudly instead of skipping. Override the ROM
#                     directory with `make check-localization-roms ROM_ROOT=...`.
#   make check-localization-workflow ACTRAISER_BUILDER=/path/to/actraiser-builder
#                     exercise a packaged Go extractor, editor import/export,
#                     real game font gate, same-locale installs and relocation.
#                     This does not replace clean full-game regeneration.
#   make check-cross  compile AND link the game for the platforms that cannot be
#                     tested on this machine (currently Windows x86_64), using
#                     the pinned Zig toolchain and the same SDL3 redistributable
#                     the bundle ships. Proves the build, not the run.
#
# Cleaning (these are a full reset, not part of the inner loop — `make clean`
# removes the generated C and build trees, so run `make dev` afterwards to get
# back to a buildable state):
#   make clean        remove every regenerable artifact (build trees, generated
#                     C, tool binaries, release bundles) — keeps the ROM, save
#                     files, source, and the downloaded dependency cache.
#   make clean-all    also remove the downloaded Zig/SDL cache (forces a
#                     re-download on the next `make release`).
#   make clean-release  remove only the packaged bundles + packaging build.

PACKAGING := installer/packaging
PLATFORMS := macos-arm64 macos-x86_64 linux-x86_64 linux-arm64 windows-x86_64 windows-arm64 android-arm64
RELEASE_TARGETS := $(sort $(PLATFORMS) steam-deck android-arm64)
DESKTOP ?= 1
ROM ?= ar.sfc
PYTHON ?= python3
REMOTE_DIR ?= ~/.cache/actraiser-recomp/release-remote
# Preserve literal arguments when passing Make variables through a shell.
shell_quote = '$(subst ','"'"',$(1))'

# Regenerable artifacts, grouped. Never lists the ROM, saves/*.srm, recordings,
# or authored source; only the specific generated sidecars inside saves/.
CLEAN_BUILD_DIRS := build build-release build-control build-terrain build-asan build-trace build-check build-tests-release build-tests-asan $(PACKAGING)/build snesrecomp-go/build installer/build
CLEAN_GENERATED  := src/gen recomp/funcs.h saves/gen_meta.json saves/rts_webs.txt saves/rts_webs.prev.txt
CLEAN_RELEASE    := release

ifneq ($(filter release-remote,$(MAKECMDGOALS)),)
ifneq ($(firstword $(MAKECMDGOALS)),release-remote)
$(error Usage: make release-remote <host> [<host> ...] [PLATFORMS="..."])
endif
ifeq ($(words $(MAKECMDGOALS)),1)
$(error Supply at least one SSH config name or localhost: make release-remote <host> [<host> ...])
endif
# Dispatch separately so an alias named after another target cannot run it.
RELEASE_REMOTE_HOSTS := $(wordlist 2,$(words $(MAKECMDGOALS)),$(MAKECMDGOALS))
ifneq ($(filter release-remote,$(RELEASE_REMOTE_HOSTS)),)
$(error SSH config name must differ from the release-remote target)
endif
.PHONY: release-remote $(RELEASE_REMOTE_HOSTS)
release-remote:
	$(PYTHON) tools/release_remote.py $(foreach host,$(RELEASE_REMOTE_HOSTS),--host $(call shell_quote,$(host))) \
	  --platforms $(call shell_quote,$(PLATFORMS)) --desktop $(if $(filter 0,$(DESKTOP)),0,1) \
	  --remote-dir $(call shell_quote,$(REMOTE_DIR)) \
	  $(if $(RELEASE_VERSION),$(call shell_quote,--version=$(RELEASE_VERSION))) \
	  $(if $(RELEASE_COMMIT_TIME),$(call shell_quote,--commit-time=$(RELEASE_COMMIT_TIME))) \
	  $(if $(KEEP_BUILD),--keep-build) $(if $(filter 1,$(REMOTE_DRY_RUN)),--dry-run)
$(RELEASE_REMOTE_HOSTS):
	@:
else

.PHONY: dev android android-builder release $(addprefix release-,$(RELEASE_TARGETS)) release-checked $(addprefix release-checked-,$(RELEASE_TARGETS)) check check-release check-c check-c-release check-c-asan check-go check-shaders check-constants check-appimage check-cross check-localization-roms check-localization-workflow clean clean-all clean-release clean-packaging-mounts

# ROM-free presets use separate trees and never disturb the play/dev presets.
CHECK_JOBS ?= $(shell getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)
GO_MODULES := snesrecomp-go installer installer/desktop-shell

check: check-quality check-c check-go check-shaders
	@echo "make check: every check that ran passed (any SKIPPED check is named above)"

# The release workers also use source snapshots without Git metadata.
.PHONY: check-recompiler
check-recompiler:
	@test -f snesrecomp-go/go.mod && test -f snesrecomp-go/runtime/runner.cmake || { \
	  echo "Missing snesrecomp-go. Run git submodule update --init --recursive" >&2; \
	  exit 1; \
	}

dev android android-builder check-cross check-go check-go-vet: | check-recompiler

# Keep the two full CTest runs sequential, even when packaging with make -j.
# All checked release destinations share this prerequisite once per invocation.
check-release: check
	$(MAKE) check-c-release
	@echo "make check-release: Debug and Release gates passed"

.PHONY: check-quality check-go-vet
check-quality: check-constants check-go-vet
	$(PYTHON) tools/check_tooling.py
	$(PYTHON) tools/check_style.py
	$(PYTHON) tools/check_private_headers.py
	$(PYTHON) tools/check_global_owners.py
	$(PYTHON) tools/check_source_manifest.py

check-go-vet:
	@for m in $(GO_MODULES); do \
	  echo "go vet $$m"; \
	  go -C $$m vet ./... || exit 1; \
	done

check-c:
	cmake --preset tests-debug
	cmake --build --preset tests-debug --parallel $(CHECK_JOBS)
	ctest --preset tests-debug -j $(CHECK_JOBS)

check-c-release:
	cmake --preset tests-release
	cmake --build --preset tests-release --parallel $(CHECK_JOBS)
	ctest --preset tests-release -j $(CHECK_JOBS)

check-c-asan:
	cmake --preset tests-asan
	cmake --build --preset tests-asan --parallel $(CHECK_JOBS)
	ctest --preset tests-asan -j $(CHECK_JOBS)

check-go:
	@for m in $(GO_MODULES); do \
	  echo "=== go test $$m ==="; \
	  go -C $$m test ./... || exit 1; \
	done

check-shaders:
	@python3 tools/build_shaders.py --check --skip-if-tools-missing

check-constants:
	@sh tools/check_constants.sh

.PHONY: check-render
check-render:
	@test -n "$(CONTROL)" -a -n "$(CANDIDATE)" || \
	  { echo 'Set CONTROL and CANDIDATE to the two game binaries.'; exit 1; }
	python3 tools/check_render_regression.py --control "$(CONTROL)" \
	  --candidate "$(CANDIDATE)" --rom "$(ROM)"

check-appimage:
	cmake -S $(PACKAGING)/appimage-check -B build-appimage-check
	cmake --build build-appimage-check --target check-appimage

# config.ini is gitignored -- it is the developer's live config, and the stock
# copy that ships is the packaging template. Seed it once so a fresh clone runs
# with the project's tuned base settings instead of the built-in fallbacks (a
# missing --config file is a silent no-op in ParseConfigFile). Never
# overwrites: this file is yours the moment it exists.
CONFIG_TEMPLATE := $(PACKAGING)/templates/config.ini

config.ini:
	@cp $(CONFIG_TEMPLATE) $@
	@echo "seeded $@ from $(CONFIG_TEMPLATE)"

dev: config.ini
	go -C installer run ./cmd/actraiser-builder native-source --root .. --rom "$(ROM)"
	@if [ -z "$$(ls src/gen/*.c 2>/dev/null)" ]; then \
	  echo "=== regenerating (src/gen is empty) ==="; \
	  go -C snesrecomp-go run ./cmd/snesbuild regen --root .. --rom "$(ROM)" --allow-stubs; \
	fi
	cmake --preset play
	cmake --build --preset play
	@echo "Built ./build-release/ActRaiserRecomp — run it with: ./build-release/ActRaiserRecomp $(ROM) --config config.ini"

.PHONY: ios ios-sim ios-xcode
ios: IOS_TARGET = device
ios-sim: IOS_TARGET = simulator
ios-xcode: IOS_TARGET = xcode
ios ios-sim ios-xcode:
	$(PYTHON) tools/ios/build.py $(IOS_TARGET) --rom $(call shell_quote,$(ROM)) $(if $(filter 1,$(INSTALL)),--install)

# Android preview build (docs/android.md): a debug APK for USB testing, built
# without the Builder. Needs JDK 17 and the Android SDK/NDK listed in
# tools/android/build-apk.sh. INSTALL=1 also installs and launches it over adb.
android:
	go -C installer run ./cmd/actraiser-builder native-source --root .. --rom "$(ROM)"
	@if [ -z "$$(ls src/gen/*.c 2>/dev/null)" ]; then \
	  echo "=== regenerating (src/gen is empty) ==="; \
	  go -C snesrecomp-go run ./cmd/snesbuild regen --root .. --rom "$(ROM)" --allow-stubs; \
	fi
	go -C snesrecomp-go build -o build/snesbuild ./cmd/snesbuild
	@snesrecomp-go/build/snesbuild toolchain status --root . >/dev/null 2>&1 || \
	  snesrecomp-go/build/snesbuild toolchain fetch --root .
	tools/android/build-apk.sh --rom "$(ROM)" $(if $(filter 1,$(INSTALL)),--install)

# Android Builder (docs/android.md): a debug APK that runs the Builder and
# Workshop on the phone and builds the game there from the player's ROM. It
# carries no ROM. Needs the same JDK and Android SDK/NDK as `make android`.
# INSTALL=1 also installs and opens it over adb.
android-builder:
	tools/android/build-builder-apk.sh $(if $(filter 1,$(INSTALL)),--install)

RELEASE_OPTIONS = -DBUILDER_LEGACY_ARCHIVES=$(if $(filter 0,$(DESKTOP)),ON,OFF) -DBUILDER_KEEP_BUILD=$(if $(KEEP_BUILD),ON,OFF)
RELEASE_OPTIONS += $(if $(RELEASE_VERSION),$(call shell_quote,-DSNESBUILD_VERSION=$(RELEASE_VERSION)))
RELEASE_OPTIONS += $(if $(filter 0,$(TRIM_ZIG)),-DSNESBUILD_TRIM_ZIG=OFF)
RELEASE_OPTIONS += $(if $(RELEASE_COMMIT_TIME),$(call shell_quote,-DSNESBUILD_COMMIT_TIME=$(RELEASE_COMMIT_TIME)))

release:
	cmake "-DBUILDER_PLATFORMS=$(PLATFORMS)" $(RELEASE_OPTIONS) -P $(PACKAGING)/release.cmake

$(addprefix release-,$(RELEASE_TARGETS)): release-%:
	cmake -DBUILDER_PLATFORMS=$* $(RELEASE_OPTIONS) -P $(PACKAGING)/release.cmake

# Recursive make starts packaging only after the shared validation succeeds,
# even under make -j. Command-line options such as DESKTOP and KEEP_BUILD carry
# through to the packaging targets.
release-checked: check-release
	$(MAKE) release

$(addprefix release-checked-,$(RELEASE_TARGETS)): release-checked-%: check-release
	$(MAKE) release-$*

# Cross-target link check. `zig cc` carries libc headers and a linker for every
# target it supports, so the compile and the link are the real ones for that
# platform -- only the run is missing. That is enough to catch the whole class
# of breakage that is otherwise invisible from a Mac: #ifdef _WIN32 branches
# nothing has ever compiled, macro collisions with <windows.h>, and system
# libraries the link needs but nothing declares.
#
# Windows x86_64 is the only target listed because it is the only one with both
# an official SDL3 redistributable to link against and no other way to test it
# here. macOS is covered by building natively; Linux x86_64 is covered on the
# Steam Deck. To check any other triple by hand, stage or supply its SDL and run
#   snesbuild build --hermetic --target <triple> --sdl-include ... --sdl-lib ...
CROSS_TARGETS := x86_64-windows-gnu

check-cross:
	go -C installer run ./cmd/actraiser-builder native-source --root .. --rom "$(ROM)"
	@if [ -z "$$(ls src/gen/*.c 2>/dev/null)" ]; then \
	  echo "=== regenerating (src/gen is empty) ==="; \
	  go -C snesrecomp-go run ./cmd/snesbuild regen --root .. --rom "$(ROM)" --allow-stubs || exit 1; \
	fi
	go -C snesrecomp-go build -o build/snesbuild ./cmd/snesbuild
	@./snesrecomp-go/build/snesbuild toolchain fetch --root .
	@for t in $(CROSS_TARGETS); do \
	  echo "=== cross-checking $$t ==="; \
	  ./snesrecomp-go/build/snesbuild sdl stage --root . --target $$t \
	    --cache-dir $(PACKAGING)/cache || exit 1; \
	  ./snesrecomp-go/build/snesbuild build --hermetic --root . --target $$t || exit 1; \
	done
	@echo "Cross targets link cleanly: $(CROSS_TARGETS)"

# Optional localization acceptance that needs the five regional ROMs. These are
# never in source control, so the Go tests skip themselves without them; that
# skip is deliberately indistinguishable from a pass in `go test` output, which
# is exactly why this target exists. Run it before claiming five-ROM coverage.
ROM_ROOT ?= .
LOCALIZATION_ROMS := ar.sfc ar-eu.sfc ar-ger.sfc ar-fra.sfc ar-jp.sfc
LOCALIZATION_PROBE := build/actraiser_language_pack_runtime_test

check-localization-roms:
	@missing=""; for r in $(LOCALIZATION_ROMS); do \
	  [ -f "$(ROM_ROOT)/$$r" ] || missing="$$missing $$r"; \
	done; \
	if [ -n "$$missing" ]; then \
	  echo "missing regional ROMs in $(ROM_ROOT):$$missing"; \
	  echo "this gate cannot be reported as passed without them"; exit 1; \
	fi
	cmake --build build --target actraiser_language_pack_runtime_test actraiser_localization_art_test actraiser_localization_credits_test
	AR_LOCALIZATION_GUI_ROM_ROOT="$(abspath $(ROM_ROOT))" \
	AR_LOCALIZATION_BUILD_ROM="$(abspath $(ROM_ROOT)/ar.sfc)" \
	AR_AUTHOR_RUNTIME_PROBE="$(abspath $(LOCALIZATION_PROBE))" \
	AR_NATIVE_GRAPHICS_PROBE="$(abspath build/actraiser_localization_art_test)" \
	AR_CREDITS_RUNTIME_PROBE="$(abspath build/actraiser_localization_credits_test)" \
	  go -C installer test ./internal/builder ./internal/localization -count=1
	@echo "five-ROM localization acceptance ran with all $(words $(LOCALIZATION_ROMS)) ROMs and the C probe"

check-localization-workflow: check-localization-roms
	@test -n "$(ACTRAISER_BUILDER)" && test -x "$(ACTRAISER_BUILDER)" || \
	  { echo "set ACTRAISER_BUILDER to a freshly packaged actraiser-builder executable"; exit 1; }
	cmake --build build --target ActRaiserRecomp actraiser_input_replay_test
	AR_LOCALIZATION_GUI_ROM_ROOT="$(abspath $(ROM_ROOT))" \
	AR_LOCALIZATION_BUILD_ROM="$(abspath $(ROM_ROOT)/ar.sfc)" \
	AR_LOCALIZATION_BUILDER_PROBE="$(abspath $(ACTRAISER_BUILDER))" \
	AR_AUTHOR_RUNTIME_PROBE="$(abspath $(LOCALIZATION_PROBE))" \
	AR_AUTHOR_FONT_PROBE="$(abspath build/ActRaiserRecomp)" \
	AR_REPLAY_WRITER_PROBE="$(abspath build/actraiser_input_replay_test)" \
	  go -C installer test -race ./internal/builder \
	    -run 'TestLocalizationRelocatedBuilderGameWorkflow|TestHeadlessDebugStateRejectionExits|TestHeadlessReplayEndExitsBeforeSafetyCap' -count=1

# Once every cache image is detached, an interrupted Linux SDK build's empty
# mountpoint and lock are stale. rmdir refuses anything that is not empty.
clean-packaging-mounts:
	@/bin/sh "$(PACKAGING)/scripts/detach-macos-dmgs.sh" "$(abspath $(PACKAGING)/cache)"
	@for d in $(PACKAGING)/cache/desktop/linux-sdk-volume $(PACKAGING)/cache/desktop/linux-sdk.lock; do \
	  if [ -d "$$d" ]; then rmdir "$$d" || exit 1; echo "  rm stale $$d"; fi; \
	done

clean: clean-packaging-mounts
	@removed=""; \
	for t in $(CLEAN_BUILD_DIRS) $(CLEAN_GENERATED) $(CLEAN_RELEASE); do \
	  if [ -e "$$t" ]; then echo "  rm $$t ($$(du -sh "$$t" 2>/dev/null | cut -f1))"; rm -rf "$$t"; removed=1; fi; \
	done; \
	[ -n "$$removed" ] || echo "  nothing to clean"; \
	echo "Kept: ROM, saves/*.srm, source, and $(PACKAGING)/cache (use 'make clean-all' to drop the download cache)."; \
	echo "Run 'make dev' to regenerate + rebuild a runnable local build."

clean-all: clean
	@if [ -e "$(PACKAGING)/cache" ]; then \
	  echo "  rm $(PACKAGING)/cache ($$(du -sh $(PACKAGING)/cache 2>/dev/null | cut -f1)) — Zig/SDL will re-download next release"; \
	  rm -rf "$(PACKAGING)/cache"; \
	fi

clean-release: clean-packaging-mounts
	rm -rf release $(PACKAGING)/build

endif
