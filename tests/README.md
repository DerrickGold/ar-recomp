# Tests

Run the ordinary local gate with `make check`. `make check-release` adds the
optimized suite. `make release-checked` runs that gate before packaging;
`make release` and `make release-<platform>` only build the packages.
The full C/Python suite is available through CTest in a testing build.
No GitHub CI is required.

## Testing a recompiler update

Run `git submodule update --init --recursive` after pulling the project.
`make check-go` runs the pinned toolchain's Go tests, including the
synthetic ROM fixtures. For an [update to the pin](../CONTRIBUTING.md#recompiler-and-runner),
run `python3 tests/xref_callers_test.py --rom ar.sfc` from the project
root to check calls and register widths against the USA ROM. CTest
registers `actraiser_xref_callers` when it finds Go and the local ROM at
configure time. Set `-DACTRAISER_TEST_ROM=/path/to/your-usa-rom.sfc` to
use a different location.

On Unix, `actraiser_nds_replay` checks the DS replay runner arguments and
ROM placement with synthetic files. See the [DS replay guide](../platforms/nds/README.md#interpreter-validation)
for the full 4 MiB comparison with local game assets.

## Finding and running a test

Most tests use the production module's name followed by `_test.c`. Start with the
feature visible in the game, then narrow to its behavior or presentation layer:

| Area | Test names / directory |
| --- | --- |
| Original game rules and CPU hooks | `actraiser_*_test.c` |
| Regional choices and save-session behavior | `regional_*_test.c`, `regional_session/` |
| Simulation menus | `sim_menu_*_test.c`, `present_sim_menu_test.c` |
| Dialogue and localized text | `dialogue_*`, `localized_text_*`, `text_*`, `language_*` |
| Simulation rendering | `sim3d_*`, `sim_background_*`, `present_sim3d_*`, `diorama_*` |
| Application, input and saves | `app_*`, `host_*`, `save_*` |
| Developer tools and generated-data contracts | Python `*_test.py`, `fixtures/` |

Use CTest's names to discover and run a focused slice after building:

```sh
ctest --test-dir build-check -N -R sim_menu
ctest --test-dir build-check --output-on-failure -R sim_menu
ctest --test-dir build-check --output-on-failure -L session
```

The regional-session executable has five independently runnable suites. Its
entry point in `regional_session_test.c` only selects a suite; the checks live
together under `regional_session/`:

| Suite | Responsibility |
| --- | --- |
| `activation.c` | Revision checks, pending choices and gameplay activation boundaries |
| `persistence.c` | Native/INI saves, interrupted writes and recovery |
| `codec.c` | Frozen bytes, schema compatibility and corrupt payload rejection |
| `profiles.c` | Profile expansion, descriptions and atomic application |
| `randomizer.c` | Deterministic, independent and compatible regional choices |

`fixture.c` owns only stateless helpers shared by these suites. Each suite owns
its failure count and can run in a separate process. Running
`build-check/actraiser_regional_session_test` without arguments runs all five;
pass a suite name (for example `codec`) to run just that group. CTest registers
each group as `actraiser_regional_session_<suite>`.

For SIM presentation checkpoints, run `python3 tools/sim3d_demo.py --list` to
discover scenarios and use `--dry-run` to inspect a launch. Real checkpoints
require your own ROM; visual comparisons also require a GPU. Each run writes
its artifacts to an isolated directory. `--config` selects an explicit config;
otherwise the harness uses the tracked shipping template.

## Assertions and fixtures

Include `support/test_assert.h` when using `assert()`. It keeps assertions and
their setup calls active in optimized builds without changing production's
`NDEBUG` policy. The `actraiser_test_assertions` probe explicitly compiles with
`NDEBUG` and fails if an assertion's expression is skipped.

For checks that should report several failures before returning, use
`support/test_check.h` with a suite-owned counter. Keep specialized diagnostics
where a test needs pixel coordinates, CPU registers or similar context.

Share setup and stable input fixtures within a feature first. Keep expected
values, corruption cases and golden payloads independent of the implementation
being checked; deriving them from the production serializer would hide bugs.
Compare decoded struct fields, not whole object representations: padding bytes
are not saved data and can differ between Debug and Release builds.
`support/regional_test_values.h` shares these independent value checks for save
sessions, recipes, histories and actor/room snapshots. Raw-buffer comparisons
and failed-operation checks that require no bytes to change retain `memcmp`.
Authored test C follows the same layout rules as production and has no style
baseline exceptions.

To check optimized production code as well as the ordinary Debug gate:

```sh
make check-c-release CHECK_JOBS=3
make check-c-asan CHECK_JOBS=3
```

The matching CMake configure/build/test presets are `tests-debug`,
`tests-release` and `tests-asan`. Each uses its own build directory. The ASan +
UBSan preset instruments the harness and its implementation dependencies; it
requires GCC or Clang and stays separate from the release gate. To focus a
configured sanitizer build, use `ctest --preset tests-asan -R save_slots`.

The navigation capture regression checks locked-town terrain, cathedral
suppression (models and ground tiles), and switching to live maps after unlock.
To also build the initial mountain geometry from a local US ROM, run
`build-check/actraiser_sim_world_navigation_materials_test ar.sfc`.
This optional check uses empty WRAM and does not read or modify a save.

## Generated action damage regression (local ROM)

After building the `play` preset with the US ROM, run:

```sh
python3 tests/action_damage_generated_test.py --output build-check/action-damage-audit
```

This optional integration test relinks the production game objects with a test
entry point. It exercises the generated enemy-hit resolver, original sword and
beam compositions, beam creation/movement/retirement, and the native object-loop
hit timer. It checks same-pass sword/beam exclusion, repeated passes, immunity,
deflection, lethal hits, score, and later hits by a surviving projectile. No ROM,
save, generated source or game executable is changed. Keep the game build current;
this is separate from the ROM-free CTest tier. See the
[native sword and beam rules](../docs/actraiser-1/ram-map.md#sword-and-beam-damage).
Controlled fixtures do not establish complete-campaign coverage.

## Generated Death Heim regression (local ROM)

With a current Unix Makefiles game build and the US ROM, run:

```sh
python3 tests/death_heim_generated_test.py --matrix
python3 tests/death_heim_generated_test.py --roster act1 --retry-id 12 \
  --output build-check/death-heim-final-retry
python3 tests/death_heim_generated_test.py --build-dir build-death-heim \
  --roster extended --pip-video --settings settings.ini \
  --output build-check/death-heim-pip
```

Use `--build-dir` to select another game build and `--captures` to retain
framebuffer images. The harness relinks only the diagnostic observer, copies
the tracked boot fixtures into its output directory, and runs the production
game, generated routines, arena loaders and death animations. It checks the
six roster/shuffle combinations, native arena assets and camera positions,
the inherited background-animation cache and live terrain phases against ROM,
visible boss activation without movement, animated arrival/departure beams,
uninterrupted Death Heim music, hub returns, both final-boss forms and optional
timeout/retry preservation.
Encounter IDs are `(city - 1) * 2 + act - 1`, with `12` for the final boss.

`--pip-video` requires GPU/display access and runs actual compositor draws in a
hidden window, with PiP inset enabled. It verifies PiP stays active and frames
are presented; hidden mode does not exercise a separate comparison window.
`--settings` copies the supplied file into the isolated run without editing the
source. All runs reject missing-width, unresolved-dispatch/stub, stack and render
failure diagnostics, even if gameplay appears to complete.

Invulnerability and controlled lethal damage after 600 frames of live combat make this an
orchestration regression, not a combat-balance playthrough. The observer
configures the recipe after boot; campaign persistence has separate session
tests. The full ending tour is outside this harness's assertions; GPU
presentation is exercised only with `--pip-video`. It does not change the game
executable, ROM or player saves.

## Shared implementation dependencies

`cmake/TestSupport.cmake` owns shared ROM-free implementation libraries for
performance metrics, rendering, text, scene math, ROM decoding, campaign/save
support and town models. Test executables list their harness and feature-specific
sources, then link these owners. Adding or moving a shared implementation belongs
in its library declaration rather than in every executable's source list.

The archives preserve focused stubs: only needed object files enter a test.
Before sharing another source, check both its code and included headers for
per-target definitions. Shader/reference, font and world-navigation variants
remain on their original targets. The world-navigation source pool deliberately
compiles its cache-testing and globe-testing variants separately; their common
render/math/town dependencies are shared. Threaded and serial voxel tests compile
their harness separately and link the same flag-independent town model.

The initial consolidation checked 111 source/flag combinations by comparing
preprocessed output with and without the tests' `AR_` definitions. It also keeps
CPU/HLE fatal support and the real save store in explicitly named libraries.
Do not obtain one executable's `SOURCES` to assemble another executable.

The menu harness supplies `host_clock_stub.c` instead of the platform clock.
All input timing, expiry and screenshot rendering therefore use the same
controlled time; production continues to use the real host clock.

## Focused town foliage shadows

`actraiser_present_world_nav_gpu_test --voxel-shadows EXISTING_OUTPUT_DIRECTORY`
runs the ROM-free Metal/SDL shadow regression without the world-navigation
weather/cache suite. It tests both mask entry points, canopy outlines, opposite
light directions, stable silhouettes across detail levels, a 1,024-tree batch
flush, and six rock variants with no shadow pixels. It also captures isolated
tree, forest and rock previews through the production depth renderer.

The model tests check the canopy proxy against projected vertices at every
detail level and verify that rocks omit contact decals. These isolated checks
do not replace live town and world-navigation review.

## Windows compiler launch regression

From `installer/`, run the real bundled compiler at long paths containing
spaces and Unicode on native Windows x64 and ARM64:

```powershell
$env:AR_TEST_ZIG = 'C:\path\to\bundled\zig.exe'
go test ./internal/compilerlaunch -run TestRealZigLongPaths -v
```

The test compiles, archives, links and runs a small program with short and deep
workspaces. It is skipped without `AR_TEST_ZIG`; running it on another OS does
not validate Windows path behavior.
