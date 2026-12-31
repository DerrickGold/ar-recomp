# ActRaiser Recomp documentation

Guides for playing the game, creating content, and understanding its code.
For downloads and installation, start with the
[project README](https://github.com/DerrickGold/ar-recomp#quick-start).
Read the notes for each version on [GitHub Releases](https://github.com/DerrickGold/ar-recomp/releases).

## Playing and updating

- [Manual](manual.md) — controls, settings, saves, and troubleshooting.
- [Builder and Workshop](builder-workshop.md) — setup, updates, mods, and content creation.
- [Desktop packages and user data](desktop-packaging.md) — portable installs,
  save locations, and packaging a local build.
- [Android setup and source builds](android.md) — installing the experimental
  APK, touch controls, and data locations.
- [iPhone source builds](ios.md) — building your own copy on a Mac, testing
  in Simulator, and signing for a connected iPhone.
- [Performance overlay](performance-overlay.md) — reading frame timings
  and reporting a slow scene.

## Creating content

- [Language packs](language-packs.md) and [pack format](language-pack-format.md)
  — translation authoring, validation, installation, and sharing.
- [Instrument packs](instrument-packs.md) — preparing samples, tuning and
  looping them, and packaging a custom soundtrack instrument set.
- [Text templates and standalone sample](text-template-core.md) — typography,
  playback controls, and a reusable host example.
- [Action scene editor](https://github.com/DerrickGold/ar-recomp/blob/main/tools/action_editor/README.md)
  and [diorama depth shapes](diorama-depth-shapes.md) — authoring enhanced rooms.

Technical references for gameplay, memory layouts, scripts, and saves are
grouped by game below.

## ActRaiser 1

The [ActRaiser 1 index](actraiser-1/README.md) contains regional settings and
comparisons, action environments, the randomizer, and native modding references.
Start with its [RAM map](https://github.com/DerrickGold/ar-recomp/blob/main/docs/actraiser-1/ram-map.md),
[ROM map](https://github.com/DerrickGold/ar-recomp/blob/main/docs/actraiser-1/rom-map.md), or [save format](https://github.com/DerrickGold/ar-recomp/blob/main/docs/actraiser-1/save-format.md)
when inspecting game data. References describe the USA release unless another
release is explicitly named; uncertain entries retain their evidence limits.

For other game ports and native extensions, see the
[recompiler guide](https://github.com/DerrickGold/snesrecomp-go#readme)
and [runner SDK](https://github.com/DerrickGold/snesrecomp-go/blob/main/runtime/docs/README.md).

## Documentation placement

Keep player/modder guides, published file formats, reusable-tool usage and
durable reverse-engineering findings here. Give each game's native references
their own directory and state the release and address space. Never reuse one
game's RAM addresses, script meanings, or campaign rules as another's reference.

Implementation plans, prototype integration notes, probing recipes, handovers,
benchmark runs and validation journals belong in the ignored `development/`
tree. Its `docs/actraiser-1/` and `docs/actraiser-2/` directories hold separate
game research; `docs/shared/` holds host/bundle work and shared rendering research.
Keep useful controls and authoring instructions in the public guide when moving
a mixed document's research history. Public links and release packages must not
depend on those local records.

Keep release-note drafts in `development/docs/shared/releases/<version>/`.
Publish the finished notes on GitHub Releases.
