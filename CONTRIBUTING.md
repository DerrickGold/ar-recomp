# Contributing

The same ownership and quality expectations apply to the game, Builder,
Workshop, debug utilities, benchmarks, and build scripts. Start with the
[repository layout](README.md#layout-and-testing), the
[Builder entry points](installer/README.md), or the
[recompiler and runtime](https://github.com/DerrickGold/snesrecomp-go#readme) for the area you are changing.

## Recompiler and runner

The `snesrecomp-go/` Git submodule pins the recompiler, driver and runtime
used by desktop, Android, packaging and the experimental Nintendo DS port.
The DS port also pins [snesrecomp-nds](https://github.com/DerrickGold/snesrecomp-nds)
at `platforms/nds/snesds/`. Keep game-specific changes in `platforms/nds/actraiser/`.
Use `git clone --recurse-submodules` for a fresh checkout. After pulling or
switching branches, run these commands from the project root.

```sh
git submodule update --init --recursive
git submodule status -- snesrecomp-go platforms/nds/snesds
```

A leading space in the status output means the checkout matches the pin.
A `-` means the submodule still needs initialization. A `+` means the
checked-out commit differs from the pin in the Git index. Local builds can
succeed with a different revision, so check the status when comparing builds.

**Upgrading from the bundled toolchain.** If the first update reports that
`snesrecomp-go/` or `platforms/nds/snesds/` is not empty, inspect it for old build
outputs and local work. If it contains no `.git` file or directory, move the
leftover folder outside the checkout for safekeeping and rerun the commands
above. Keep any local changes until you have compared them with the pinned
sources.

To update the DS platform, check out a published commit in
`platforms/nds/snesds/`, [build the stock target](platforms/nds/README.md#build),
then stage the pin with `git add platforms/nds/snesds`. Review it with
`git diff --cached --submodule=log -- platforms/nds/snesds`.

Develop recompiler changes in the standalone snesrecomp-go repository. To update
ActRaiserRecomp, choose a tested commit available on that repository's
public remote. Set `COMMIT` to its full hash in your shell, then review the change.

```sh
git -C snesrecomp-go fetch origin &&
git -C snesrecomp-go switch --detach "$COMMIT" &&
python3 tests/xref_callers_test.py --rom ar.sfc &&
git add snesrecomp-go &&
git diff --cached --submodule=log -- snesrecomp-go
```

The caller check runs the candidate's `snesbuild xref` against your USA ROM
and the project's bank configs. It checks call sites, register widths and
calls inside hooked routines. Pass your ROM path to `--rom` if it lives
elsewhere. CTest also runs `actraiser_xref_callers` when Go and
`ACTRAISER_TEST_ROM` are available at configure time.

Run `make check` and regenerate the game before testing a generator change.
`make dev` and `make android` reuse existing banks. To refresh them explicitly, run
`go -C snesrecomp-go run ./cmd/snesbuild regen --root .. --rom ar.sfc --allow-stubs`
with your local USA ROM. Commit the pin with any required game integration changes.

## Documentation ownership

Use [the documentation index](docs/README.md) for player and authoring guides.
Keep native game references under `docs/actraiser-1/` or the corresponding
game directory, with the ROM/release and address space stated explicitly.
Shared application, Builder, rendering controls, and language-pack guides stay
at the top level. Do not mix AR2 values into AR1's memory maps or campaign rules.

Internal research belongs in the ignored `development/` tree:
`development/docs/actraiser-1/`, `development/docs/actraiser-2/`, and
`development/docs/shared/` (including `shared/rendering/`). Keep prototype
integration, probing fixtures, plans, handovers, and benchmark/validation
journals there. Preserve useful controls and authoring contracts publicly when
separating a mixed document. Public links must not depend on ignored files.

When moving a public guide, update incoming links and the documentation install
list and distribution check in `installer/packaging/`. Packages preserve the
same per-game directory layout as the repository.

## Developer checks

Install the [native build dependencies](README.md#build-from-source), Ninja,
Python 3.10+, Node.js 24+, and Go 1.27.4+ for the full repository checks. Native
desktop-shell tests also need the host libraries described in
[desktop packaging](docs/desktop-packaging.md). Set up Python tooling once:

```sh
python3 -m venv .venv
. .venv/bin/activate
python -m pip install -r tools/requirements-quality.txt
npm ci
brew install shellcheck  # Debian/Ubuntu: apt install shellcheck
make check-quality
```

`make check-quality` checks C/C++ layout, private-header boundaries, global
declarations, the shipped source manifest, repeated constants, Go formatting
and `go vet`, Python correctness with Ruff, JavaScript correctness with ESLint, and
shell correctness with ShellCheck plus syntax with the declared interpreter.
It includes authored tools and installer code. Required tools fail loudly when missing. Ruff is pinned in
[`tools/requirements-quality.txt`](tools/requirements-quality.txt); ESLint and its
browser/Node globals are pinned in `package-lock.json`.

Run `make check` before committing changes that cross subsystems. It adds the
ROM-free C/Python tests, tests for all three Go modules, and shader regeneration
checks when the shader tools are installed. Shader checks explicitly report
when they skip. To require the complete shader check, run
`DXC=/path/to/dxc python tools/build_shaders.py --check`. This requires `glslc`,
`spirv-cross` and DXC. MSL and SPIR-V must match byte-for-byte; DXIL may differ
only in the compiler build identifier and its dependent hash, with matching
instructions, bindings, signatures and validation metadata. Shipped shader
headers are never rewritten by a check. Individual targets are `check-c`,
`check-go`, and `check-shaders`; `CHECK_JOBS=3` limits CTest parallelism. CMake requires Python
when tests are enabled so the ownership and generator checks cannot disappear.

`make check-release` runs `make check`, then the full optimized C/Python suite
in `build-tests-release/`. Use the activated Python environment above, or pass
`PYTHON=/path/to/venv/bin/python` to Make.

`make release` and `make release-<platform>` build the distribution packages
without running repository lint or tests. They need only the
[packaging prerequisites](docs/desktop-packaging.md#building-builder-distributions);
Ruff, ESLint, ShellCheck, and the game test dependencies belong to the explicit
developer checks.

`make release-remote <ssh-config-name>` runs packaging on your own SSH build
host, streams progress, saves local diagnostics, and retrieves verified
downloads with automatic remote cleanup. See
[remote packaging](docs/desktop-packaging.md#packaging-across-build-hosts)
for prerequisites and options. This target also packages without running checks.

Use `make release-checked` or `make release-checked-<platform>` to run the full
`check-release` gate before packaging. A failed check stops packaging, and
multiple checked release targets share a single check run, including with
`make -j`. The direct CMake packaging workflow also only packages. No GitHub
Actions setup is required.

Use `make check-c-release` for optimized tests alone, or `make check-c-asan` for
the separate ROM-free AddressSanitizer/UndefinedBehaviorSanitizer gate. The
sanitizer preset instruments test harnesses and implementation libraries with
GCC or Clang; undefined-behavior reports fail tests. It uses `build-tests-asan/`
and does not change the normal development or play build. `CHECK_JOBS` limits
both compilation and test parallelism for these test targets.

These checks do not substitute for a game build, GPU acceptance, regional-ROM
tests, or platform packaging checks. For gameplay or
rendering changes, build the game and use `make check-render CONTROL=/path/to/old
CANDIDATE=/path/to/new` with your own ROM and a GPU. See the root Makefile for
the separate cross-platform and regional-ROM gates.

## Code conventions

- For Builder screens and controls, follow the layout, interaction, and review
  examples in the [Builder UI style guide](installer/UI-STYLE.md).
- Keep behavior, its data, and private helpers near the feature that owns them.
  Name files after what a player or developer recognizes: save slots, world
  navigation, action rooms, or a specific tool. Shared mechanisms belong below
  their callers; avoid a general utility module for unrelated feature policy.
- Declare public variables and functions in the owning header. Keep private
  headers inside their subsystem. File-private mutable C state uses `s_`;
  cross-file state uses `g_` and an owner header. Prefer explicit inputs and
  lifecycle functions when a new dependency would otherwise reach into another
  feature's state.
- C/C++ uses two spaces and the root `.clang-format`. Format the files or
  sections you edit; do not sweep unrelated tests. `tools/check_style.py` is a
  ratchet for existing debt, not an exact formatter check. New files must be
  clean, and `--update-baseline` may only reduce existing violations. Large
  cohesive static definitions are fine; extract distinct behavior, not lines.
- Go uses `gofmt` and `go vet`. Python uses four spaces and the root Ruff
  correctness rules (`E9`, `F`). JavaScript uses two spaces and must pass
  ESLint. The file-based action editor is checked in its real shared script
  scope, using its page template as the load-order manifest. Shell scripts
  should declare POSIX `sh` or Bash accurately; use the interpreter's syntax and quote paths. `.editorconfig` supplies the
  shared whitespace defaults.
- Reuse `tools/ar_lib.py` for ROM addressing, endian reads, and other existing
  debug-tool primitives. Keep tool outputs in ignored build or evidence
  directories. Generated and vendored sources are excluded from authored-code
  gates; change their generators or upstream source instead.
- Test observable behavior and meaningful failure paths. Keep ROM-free fixtures
  synthetic. For mechanical moves, preserve behavior and use existing tests
  plus pixel/state comparisons where applicable. Add shared test dependencies
  as libraries instead of repeating implementation source lists.

The historical C style baseline remains an incremental cleanup task. JavaScript
and shell correctness checks are gates, not substitutes for runtime tests.
