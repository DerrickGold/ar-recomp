# ActRaiser Recomp Builder

The Builder builds your local game and provides a Workshop for replacing art,
music, and text. It also includes command-line tools for language-pack
authoring, ROM extraction, and packaging. For the desktop download, start with
the [Quick Start](../README.md#quick-start).

Windows downloads and their bundled build tools are unsigned. If Windows reports
**“An Application Control policy has blocked this file”**, follow the
[Windows Application Control instructions](../docs/desktop-packaging.md#windows-application-control).
The Workshop shows the same recovery guidance when a build tool is blocked.
For Mac downloads, see [macOS Gatekeeper](../docs/desktop-packaging.md#macos-gatekeeper);
the local signatures used by packaging do not provide Developer ID trust or
Apple notarization.

## Develop from a checkout

For changes to the desktop UI, Big Screen, or first-run chooser, use the
[Builder UI style guide](UI-STYLE.md).

Build and test both modules independently from the repository root:

```sh
git submodule update --init --recursive
go -C installer test ./...
go -C snesrecomp-go test ./...
mkdir -p installer/build snesrecomp-go/build
go -C installer build -o build/actraiser-builder ./cmd/actraiser-builder
go -C snesrecomp-go build -o build/snesbuild ./cmd/snesbuild
```

Prepare ActRaiser's game-owned Native US source before calling the generic
driver directly:

```sh
installer/build/actraiser-builder native-source --root . --rom ar.sfc
snesrecomp-go/build/snesbuild regen --root . --rom ar.sfc --allow-stubs
```

Run the local Builder and Workshop with both freshly built executables:

```sh
installer/build/actraiser-builder gui --root . \
  --snesbuild snesrecomp-go/build/snesbuild --allow-stubs
```

`--snesbuild` accepts an absolute path or a path relative to `--root`. Without
it, the Builder checks for a sibling `snesbuild[.exe]`. In a recognized source
checkout only, it then checks `build/`, `snesrecomp-go/build/`, and
`snesrecomp-go/` below the project root before consulting `PATH`. A packaged
Builder never falls back to an unrelated executable on `PATH`.

## Commands

- `gui` opens the local Builder and Workshop and orchestrates the complete
  project build.
- `game-import` is a developer utility for listing and installing optional
  content sets from a local ROM. Uninstalled prototypes are not listed in the
  Workshop's normal import menu.
- `native-source` validates the US ROM and prepares the runtime's native
  language source.
- `language` validates, packages, installs, enables, disables, and removes
  `.arlang` packages; run `actraiser-builder language help` for its subcommands.
- `localization-extract` and `localization-graphics` create private regional
  authoring/evidence exports from user-supplied ROMs.
- `audio-preview` renders local ActRaiser soundtrack previews.
- `quintet-lzss` decodes game content for diagnostics.

Run `actraiser-builder help` or `actraiser-builder <command> --help` for command
options. Public language-pack workflows are documented in
[`docs/language-packs.md`](../docs/language-packs.md) and the Workshop UI in
[`docs/builder-workshop.md`](../docs/builder-workshop.md).

## Release packaging

From the repository root, `make release` builds the configured Builder downloads.
Use `make release-windows-arm64` (or another `release-<platform>` target) for one
platform. Packaging runs independently of repository lint and tests; no Python
lint modules or Node.js lint tools are needed. To validate before packaging,
use `make release-checked` or `make release-checked-<platform>` after setting up
the [developer-check dependencies](../CONTRIBUTING.md#developer-checks).
See [Building Builder distributions](../docs/desktop-packaging.md#building-builder-distributions)
for prerequisites. The equivalent direct command is:

```sh
cd installer/packaging
cmake --workflow --preset release
```

The downloads include portable macOS and Windows ZIPs plus AppImages and
browser Builder archives for Linux x64 and ARM64. The Linux x64 AppImage also
supports Steam Deck. `make release DESKTOP=0` builds only the script-based
archives.

For storage locations, launcher options, and packaging a locally compiled game,
see [Desktop packages and user data](../docs/desktop-packaging.md).
