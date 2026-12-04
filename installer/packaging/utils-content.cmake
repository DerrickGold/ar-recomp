# The authored part of utils/: build inputs, defaults, docs and licenses. Both
# the desktop packages (CMakeLists.txt) and the Android Builder's payload
# (android-utils/, run by tools/android/build-builder-apk.sh) install exactly
# this list, so the phone builds from the same files a desktop player gets.
# Build machinery (the tools, Zig, SDL and the target's runtime archive) is
# installed by each package itself.
#
# Expects GAME_ROOT, INSTALLER_MODULE_DIR and SNESBUILD_MODULE_DIR.
include_guard(DIRECTORY)
set(BUILDER_PACKAGING_DIR "${CMAKE_CURRENT_LIST_DIR}")

# utils/ is the game's WORKING DIRECTORY at runtime, not just a source drop:
# the generated launcher does `cd "$ROOT/utils"` before exec'ing the binary from
# the bundle root (internal/project/install.go), and the binary is not detected
# as a bundle (PortablePaths_IsBundle looks for game-assets/ beside the
# EXECUTABLE, which ships under utils/), so nothing chdirs away again. Every
# cwd-relative runtime file therefore belongs here -- config.ini is passed as a
# bare `--config config.ini`, and diorama-layers.ini is resolved by UserDataFile,
# which returns the bare leaf.
install(FILES
    ${SNESBUILD_MODULE_DIR}/LICENSE
    ${SNESBUILD_MODULE_DIR}/LICENSE_SCOPE.md
    ${SNESBUILD_MODULE_DIR}/ATTRIBUTION.md
    ${SNESBUILD_MODULE_DIR}/THIRD_PARTY_NOTICES.md
    ${GAME_ROOT}/snesbuild.ini
    DESTINATION utils)
install(FILES ${INSTALLER_MODULE_DIR}/THIRD_PARTY_NOTICES.md
    DESTINATION utils RENAME ACTRAISER-THIRD-PARTY-NOTICES.md)

# USER-EDITABLE FILES SHIP AS DEFAULTS, NOT AS THE LIVE FILES.
#
# These three used to install straight to utils/, which made upgrading destructive:
# extracting a new bundle over an existing install overwrote whatever the archive
# carried, so a user lost their display settings (config.ini), every authored
# diorama room (diorama-layers.ini), and their asset mappings
# (game-assets/manifest.ini). Measured, not assumed -- a played install lost all
# three. settings.ini and saves/ survived only because nothing ships them.
#
# Shipping to utils/defaults/ instead means extraction can only ever overwrite the
# DEFAULTS. The game applies them at startup (IniUpgrade_ApplyShippedDefaults).
# Personal settings and asset entries merge conservatively. Diorama layers are
# authored release content: changed bundled bytes replace the live copy after a
# backup, including existing rooms and removed tile patches. Live files are
# never in the archive, so extraction itself cannot clobber them.
#
# The paths matter: utils/ is the game's working directory (the launcher cd's into
# it), so the LIVE files must resolve there -- config.ini is passed as a bare
# `--config config.ini` and diorama-layers.ini via UserDataFile's bare leaf.
# config.ini ships from the TEMPLATE for the same reason the manifest does: the
# file at ${GAME_ROOT}/config.ini is the developer's own live config, and
# whatever was switched on in it at release time went out to every install --
# which is how AR_MOONJUMP, AR_NO_KNOCKBACK and AR_RANGED_SWORD came to be
# enabled in a shipped default. `make check-constants` holds the template stock.
install(FILES
    ${BUILDER_PACKAGING_DIR}/templates/config.ini
    DESTINATION utils/defaults)
# diorama-layers.ini is authored CONTENT, not personal settings: its per-room
# overrides are the project's work and are meant to ship as they are.
install(FILES
    ${GAME_ROOT}/diorama-layers.ini
    ${GAME_ROOT}/action-effects.ini
    DESTINATION utils/defaults)
# The manifest ships from the TEMPLATE, not from the working copy at
# ${GAME_ROOT}/game-assets/manifest.ini. That file is live and user-edited --
# the builder writes to it, players hand-edit it, and a developer's own
# experiments accumulate in it -- so vending it shipped whatever happened to be
# checked out at release time. The template lives beside the builder's other
# embedded assets because `go:embed` cannot reach outside its own package, and
# the same bytes seed a fresh install from inside actraiser-builder.
install(FILES ${INSTALLER_MODULE_DIR}/internal/builder/assets/manifest.ini
    DESTINATION utils/defaults/game-assets)

# Buildable project source (authored input only; generated C is excluded and
# regenerated locally from the user's ROM).
install(DIRECTORY ${GAME_ROOT}/recomp/ DESTINATION utils/recomp FILES_MATCHING
    PATTERN "*.cfg" PATTERN "module.ini")
install(DIRECTORY ${GAME_ROOT}/src/ DESTINATION utils/src
    PATTERN "gen" EXCLUDE
    PATTERN "generated" EXCLUDE
    PATTERN ".DS_Store" EXCLUDE)
install(DIRECTORY ${GAME_ROOT}/third_party/stb/ DESTINATION utils/third_party/stb
    PATTERN ".DS_Store" EXCLUDE)
install(DIRECTORY ${GAME_ROOT}/third_party/sheenbidi/ DESTINATION utils/third_party/sheenbidi
    PATTERN ".DS_Store" EXCLUDE)
install(FILES ${GAME_ROOT}/third_party/sheenbidi/LICENSE
    DESTINATION utils/licenses/SheenBidi)
install(DIRECTORY ${GAME_ROOT}/third_party/smaa/ DESTINATION utils/third_party/smaa
    PATTERN ".DS_Store" EXCLUDE)
install(FILES
    ${GAME_ROOT}/third_party/unicode/NOTICE
    ${GAME_ROOT}/third_party/unicode/utf8proc-LICENSE.md
    DESTINATION utils/third_party/unicode)

# Bundle player and content-author guides. Native research references and
# published release notes are available on GitHub.
install(FILES ${GAME_ROOT}/LICENSE
    DESTINATION utils/docs RENAME GAME-LICENSE.txt)
install(DIRECTORY ${BUILDER_PACKAGING_DIR}/licenses/appicons/
    DESTINATION utils/licenses/appicons)
install(FILES
    ${GAME_ROOT}/docs/README.md
    ${GAME_ROOT}/docs/manual.md
    ${GAME_ROOT}/docs/builder-workshop.md
    ${GAME_ROOT}/docs/desktop-packaging.md
    ${GAME_ROOT}/docs/android.md
    ${GAME_ROOT}/docs/language-pack-format.md
    ${GAME_ROOT}/docs/language-packs.md
    ${GAME_ROOT}/docs/instrument-packs.md
    ${GAME_ROOT}/docs/language-authoring-reference.json
    ${GAME_ROOT}/docs/language-archive.schema.json
    ${GAME_ROOT}/docs/text-template-core.md
    ${GAME_ROOT}/docs/diorama-depth-shapes.md
    ${GAME_ROOT}/docs/performance-overlay.md
    DESTINATION utils/docs)
install(FILES
    ${GAME_ROOT}/docs/actraiser-1/README.md
    ${GAME_ROOT}/docs/actraiser-1/action-environments.md
    ${GAME_ROOT}/docs/actraiser-1/regional-settings.md
    ${GAME_ROOT}/docs/actraiser-1/regional-media.md
    ${GAME_ROOT}/docs/actraiser-1/regional-differences.md
    ${GAME_ROOT}/docs/actraiser-1/randomizer.md
    DESTINATION utils/docs/actraiser-1)
# Independently authored syntax/demo artifacts; no retail prose.
install(DIRECTORY ${GAME_ROOT}/examples/language-pack/ DESTINATION utils/examples/language-pack
    PATTERN ".DS_Store" EXCLUDE)
install(FILES ${GAME_ROOT}/examples/example.fr-ca.arlang DESTINATION utils/examples)
# Vended runner SDK: generated/game sources compile against public headers and
# link this target-matched archive. Private headers, implementation sources,
# tests, examples, and source-build manifests intentionally do not ship.
install(DIRECTORY ${SNESBUILD_MODULE_DIR}/runtime/include/
    DESTINATION utils/snesrecomp-go/runtime/include
    PATTERN ".DS_Store" EXCLUDE)
install(FILES
    ${SNESBUILD_MODULE_DIR}/runtime/LICENSE
    ${SNESBUILD_MODULE_DIR}/runtime/NOTICE.md
    ${SNESBUILD_MODULE_DIR}/runtime/PROVENANCE.md
    DESTINATION utils/snesrecomp-go/runtime)
install(FILES ${SNESBUILD_MODULE_DIR}/runtime/licenses/Snaggletooth-LICENSE.txt
    DESTINATION utils/snesrecomp-go/runtime/licenses
)
install(FILES ${SNESBUILD_MODULE_DIR}/runtime/BINARY_SDK.md
    DESTINATION utils/snesrecomp-go/runtime RENAME README.md)
install(FILES
    ${SNESBUILD_MODULE_DIR}/runtime/docs/README.md
    ${SNESBUILD_MODULE_DIR}/runtime/docs/API_REFERENCE.md
    ${SNESBUILD_MODULE_DIR}/runtime/docs/GAME_ENHANCEMENT_INTEGRATION.md
    ${SNESBUILD_MODULE_DIR}/runtime/docs/INPUT_AND_BOOT.md
    DESTINATION utils/snesrecomp-go/runtime/docs)

# Licensed interface/game fonts are redistributed with their notices. Retail
# prose/source projects and ROM-owned graphics remain local.
install(FILES
    ${GAME_ROOT}/game-assets/fonts/noto/NotoSans-SemiCondensedExtraBold.ttf
    ${GAME_ROOT}/game-assets/fonts/noto/OFL.txt
    ${GAME_ROOT}/game-assets/fonts/noto/NotoSansJP-Bold.otf
    ${GAME_ROOT}/game-assets/fonts/noto/NotoSansJP-OFL.txt
    ${GAME_ROOT}/game-assets/fonts/noto/NotoSansArabic-Bold.ttf
    ${GAME_ROOT}/game-assets/fonts/noto/NotoSansHebrew-Bold.ttf
    ${GAME_ROOT}/game-assets/fonts/noto/README.md
    DESTINATION utils/game-assets/fonts/noto)

# game-assets: initially empty HD/music folders. The bundled manual and optional
# HD title are already embedded in actraiser-builder; the manual is materialized when the
# builder starts, while the title is installed only from the Assets-tab toggle.
# manifest.ini itself is user-editable and ships as a template under
# utils/defaults/game-assets/ above, so an upgrade cannot overwrite the entries
# a user added; actraiser-builder materializes the live copy when there is none.
install(FILES ${BUILDER_PACKAGING_DIR}/templates/audio-README.txt
    DESTINATION utils/game-assets/audio RENAME README.txt)
install(FILES ${BUILDER_PACKAGING_DIR}/templates/hd-README.txt
    DESTINATION utils/game-assets/hd RENAME README.txt)
