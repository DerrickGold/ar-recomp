cmake_minimum_required(VERSION 3.16)
project(ActRaiserRecomp LANGUAGES C CXX)

set(SNESRECOMP_GO_ROOT "${CMAKE_SOURCE_DIR}/snesrecomp-go")
if(NOT EXISTS "${SNESRECOMP_GO_ROOT}/runtime/runner.cmake")
    message(FATAL_ERROR
        "Missing snesrecomp-go. From the repository root run "
        "git submodule update --init --recursive")
endif()

# A bare configure (no preset, no -DCMAKE_BUILD_TYPE) would otherwise build
# with NO optimization and no -g. Default to the optimized play config; the
# CMakePresets.json presets and any explicit -D still override this.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
    message(STATUS "No build type given — defaulting to RelWithDebInfo")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Set instrumentation before creating any game, test or implementation target.
include(cmake/Sanitizers.cmake)

option(AR_BUILD_EXPERIMENTAL_NDS "Configure the experimental 4 MiB NDS target" OFF)
if(AR_BUILD_EXPERIMENTAL_NDS)
    include(platforms/nds/ExperimentalNds.cmake)
    return()
endif()

option(AR_BUILD_STOCK_US_CORE "Build the retail US game core for a host port" OFF)
if(AR_BUILD_STOCK_US_CORE)
    include(cmake/StockUsCore.cmake)
    actraiser_add_stock_us_core(actraiser_stock_us)
    return()
endif()

# MSVC's C runtime provides the standard math functions without a separate
# libm. Unix-like toolchains still require -lm. An interface target keeps that
# distinction in one place and remains a valid link item on every platform.
add_library(actraiser_math INTERFACE)
if(NOT MSVC)
    target_link_libraries(actraiser_math INTERFACE m)
endif()
include(CTest)

if(BUILD_TESTING)
    add_library(actraiser_angel_input STATIC src/actraiser/actraiser_angel_input.c)
    target_link_libraries(actraiser_angel_input PUBLIC actraiser_math)
    add_test(NAME actraiser_runner_private_boundary
    COMMAND ${CMAKE_COMMAND}
            -DGAME_SOURCE_ROOT=${CMAKE_SOURCE_DIR}/src
            -DSNESRECOMP_RUNNER_PRIVATE_ROOT=${CMAKE_SOURCE_DIR}/snesrecomp-go/runtime/src
            -P ${CMAKE_SOURCE_DIR}/tools/check_runner_boundary.cmake)
    add_test(NAME actraiser_render_backend_boundary
        COMMAND ${CMAKE_COMMAND}
            -DGAME_SOURCE_ROOT=${CMAKE_SOURCE_DIR}/src
            -P ${CMAKE_SOURCE_DIR}/tools/check_render_boundary.cmake)
    add_test(NAME actraiser_render_backend_boundary_negative
        COMMAND ${CMAKE_COMMAND}
            -DGAME_SOURCE_ROOT=${CMAKE_SOURCE_DIR}/src
            -DBOUNDARY_CHECK=${CMAKE_SOURCE_DIR}/tools/check_render_boundary.cmake
            -P ${CMAKE_SOURCE_DIR}/tests/render_boundary_negative_test.cmake)
endif()

# Configure the ROM-free test tier without requiring generated ROM banks. This
# skips the game target; tests link only the hand-written sources they exercise.
option(AR_TESTS_ONLY "Configure only the ROM-free test tier (no ROM required)" OFF)

# Audited height field for the full-town SIM ground and every grounded
# presentation consumer. Shipped builds enable it; pass
# -DAR_SIM3D_TERRAIN_ELEVATION=OFF (or use the control preset) for a strict
# flat-terrain A/B control. The numeric value is shared with ROM-free settings
# tests, so define it outside the game-target-only branch below.
option(AR_SIM3D_TERRAIN_ELEVATION
    "Render the audited SIM town elevation mesh" ON)
if(AR_SIM3D_TERRAIN_ELEVATION)
    set(AR_SIM3D_TERRAIN_ELEVATION_VALUE 1)
else()
    set(AR_SIM3D_TERRAIN_ELEVATION_VALUE 0)
endif()

include("${SNESRECOMP_GO_ROOT}/runtime/runner.cmake")
message(STATUS "snesrecomp runner: independent portable runtime")
add_library(snesrecomp_sdk_headers INTERFACE)
target_include_directories(snesrecomp_sdk_headers INTERFACE
    ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
add_library(snesrecomp::sdk ALIAS snesrecomp_sdk_headers)
# Small standalone game/test targets also use the header-only UTF-8 filesystem
# boundary. Only the public SDK headers are visible, never runtime internals.
include_directories(${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
if(BUILD_TESTING)
    add_executable(actraiser_utf8_fs_test
        snesrecomp-go/runtime/tests/utf8_fs_test.c)
    add_test(NAME actraiser_utf8_fs COMMAND actraiser_utf8_fs_test)
endif()

# Architecture-specific paths are optional accelerators. The compiler's
# target macros decide which implementation is available, which is correct
# for native and cross builds alike. This switch can force the portable C11
# implementation without changing source files or removing their test oracle.
if(SNESRECOMP_ENABLE_SIMD)
    message(STATUS "snesrecomp SIMD: enabled when supported by build target")
else()
    message(STATUS "snesrecomp SIMD: portable implementation forced")
endif()

if(IOS AND AR_IOS_SDL_SOURCE)
    set(SDL_SHARED OFF)
    set(SDL_STATIC ON)
    set(SDL_TEST_LIBRARY OFF)
    set(SDL_INSTALL OFF)
    add_subdirectory("${AR_IOS_SDL_SOURCE}" sdl3 EXCLUDE_FROM_ALL)
else()
    find_package(SDL3 3.4.0 REQUIRED)
endif()

# Optional local USB reader for original Xbox One controllers on macOS.
# Empty by default: normal builds keep their existing SDL dependencies.
set(AR_XBOX_USB_ROOT "" CACHE PATH "Path to the shared Xbox USB bridge module")

# Standalone GPU PPU parity/throughput harness. The live experiment shares its
# global-motion kernels, but does not link the harness or offline tile packet.
option(AR_PPU_GPU_PROBE "Build the experimental GPU background parity/throughput probe" OFF)
if(AR_PPU_GPU_PROBE)
    add_executable(actraiser_ppu_gpu_probe
        tools/ppu_gpu/probe.c tools/ppu_gpu/packet.c tools/ppu_gpu/runner_events_stub.c
        src/platform/sdl/gpu_global_motion_sdl.c
        src/render/gpu_compile_log.c
        tools/ppu_gpu/motion_checks.c src/present/presentation_frame_generation.c
        src/action/action_scene_snapshot.c src/action/action_room_scene.c src/action/action_bg_world.c
        src/actraiser/quintet_lzss.c
        ${SNESRECOMP_RUNNER_ROOT}/src/scene_renderer.c
        ${SNESRECOMP_RUNNER_DEVICE_ROOT}/src/snes/ppu.c
        ${SNESRECOMP_RUNNER_SAVELOAD_SOURCE})
    target_include_directories(actraiser_ppu_gpu_probe PRIVATE src tools/ppu_gpu
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
        ${SNESRECOMP_RUNNER_PRIVATE_INCLUDE_DIRS})
    target_link_libraries(actraiser_ppu_gpu_probe PRIVATE SDL3::SDL3 actraiser_math)
    target_compile_definitions(actraiser_ppu_gpu_probe PRIVATE
        SNESRECOMP_ENABLE_SIMD=$<BOOL:${SNESRECOMP_ENABLE_SIMD}>)
    # This isolated PPU has no runner callbacks. Drop unreferenced register-write
    # entry points just as the native/WASM editor comparison tools do.
    if(MSVC)
        target_compile_options(actraiser_ppu_gpu_probe PRIVATE /Gy)
        target_link_options(actraiser_ppu_gpu_probe PRIVATE /OPT:REF)
    else()
        target_compile_options(actraiser_ppu_gpu_probe PRIVATE -ffunction-sections -fdata-sections)
        if(APPLE)
            target_link_options(actraiser_ppu_gpu_probe PRIVATE -Wl,-dead_strip)
        else()
            target_link_options(actraiser_ppu_gpu_probe PRIVATE -Wl,--gc-sections)
        endif()
    endif()
    if(BUILD_TESTING)
        add_test(NAME actraiser_ppu_gpu_probe COMMAND actraiser_ppu_gpu_probe --iterations 8)
        set_tests_properties(actraiser_ppu_gpu_probe PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME actraiser_ppu_gpu_motion_probe COMMAND actraiser_ppu_gpu_probe --motion --iterations 8)
        set_tests_properties(actraiser_ppu_gpu_motion_probe PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()

# The game source manifest includes these too. Small ROM-free consumers share
# this target so the host byte-provider contract has no SDL dependency.
add_library(actraiser_font_resources STATIC
    src/localization/font_resource.c src/host/font_resources.c)
target_include_directories(actraiser_font_resources PUBLIC ${CMAKE_SOURCE_DIR}/src)

# Regional rules form one portable domain library. Reuse the shipping
# manifest so adding a rule never requires editing each consumer's test list.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/snesbuild.ini")
file(STRINGS "${CMAKE_SOURCE_DIR}/snesbuild.ini" _AR_REGIONAL_SOURCE_LINES
    REGEX "^[ \t]*source[ \t]*=[ \t]*src/regional/.*[.]c[ \t]*$")
set(_AR_REGIONAL_SOURCES)
foreach(_line IN LISTS _AR_REGIONAL_SOURCE_LINES)
    string(REGEX REPLACE "^[ \t]*source[ \t]*=[ \t]*" "" _source "${_line}")
    string(STRIP "${_source}" _source)
    list(APPEND _AR_REGIONAL_SOURCES "${_source}")
endforeach()
add_library(actraiser_death_heim_rush STATIC
    src/actraiser/actraiser_death_heim_rush.c)
target_include_directories(actraiser_death_heim_rush PUBLIC ${CMAKE_SOURCE_DIR}/src)
add_library(actraiser_regional_rules STATIC ${_AR_REGIONAL_SOURCES})
target_include_directories(actraiser_regional_rules PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(actraiser_regional_rules PUBLIC snesrecomp::sdk actraiser_death_heim_rush)

# The template grammar is independent of the game, file system and renderer.
add_library(ar_text_template STATIC src/localization/text_template.c)
target_include_directories(ar_text_template PUBLIC ${CMAKE_SOURCE_DIR}/src)
add_library(actraiser_text_style STATIC src/actraiser/actraiser_localization_text_style.c)
target_include_directories(actraiser_text_style PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(actraiser_text_style PUBLIC ar_text_template)
if(BUILD_TESTING)
    add_executable(ar_text_template_probe tests/text_template_probe.c)
    target_link_libraries(ar_text_template_probe PRIVATE ar_text_template)
endif()

# Enhanced Unicode text remains optional at the platform binding. The pack,
# contract, session, and cache layers are portable C and still build when a
# port supplies no SDL3_ttf rasterizer yet.
option(AR_ENHANCED_TEXT "Build the desktop SDL3_ttf text backend" ON)
# Source-local settings also apply to the manifest-driven game target, without
# exposing a third-party API or dependency macro to every game source file.
file(STRINGS "${CMAKE_SOURCE_DIR}/snesbuild.ini" _AR_BIDI_SOURCE_LINES
    REGEX "^source = third_party/sheenbidi/.*[.]c$")
set(_AR_BIDI_SOURCES)
foreach(_line IN LISTS _AR_BIDI_SOURCE_LINES)
    string(REGEX REPLACE "^source = " "" _source "${_line}")
    list(APPEND _AR_BIDI_SOURCES "${_source}")
endforeach()
set_property(SOURCE src/platform/sdl/bidi_text_sdl.c
    ${_AR_BIDI_SOURCES} PROPERTY INCLUDE_DIRECTORIES
    "${CMAKE_SOURCE_DIR}/third_party/sheenbidi/Headers;${CMAKE_SOURCE_DIR}/third_party/sheenbidi/Source")
if(AR_ENHANCED_TEXT)
    find_package(SDL3_ttf 3.2.0 REQUIRED)
    add_library(actraiser_bidi_text STATIC
        src/platform/sdl/bidi_text_sdl.c
        src/platform/sdl/styled_run_sdl.c
        src/platform/sdl/styled_paint_sdl.c
        ${_AR_BIDI_SOURCES})
    target_include_directories(actraiser_bidi_text PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_bidi_text PRIVATE SDL3::SDL3 SDL3_ttf::SDL3_ttf)
    target_compile_definitions(actraiser_bidi_text PRIVATE AR_HAS_SDL3_TTF=1)
    set(_AR_ENHANCED_TEXT 1)
else()
    set(_AR_ENHANCED_TEXT 0)
endif()

if(BUILD_TESTING)
    add_test(NAME actraiser_bidi_source_manifest
        COMMAND ${CMAKE_COMMAND} -DGAME_ROOT=${CMAKE_SOURCE_DIR}
        -P ${CMAKE_SOURCE_DIR}/tests/bidi_source_manifest_test.cmake)
endif()

if(_AR_ENHANCED_TEXT)
    # Also available in ROM-free source checkouts and tests-only builds.
    add_executable(actraiser_font_coverage
        tools/font_coverage_probe.c
        src/localization/text_backend.c
        src/platform/sdl/font_coverage_cli.c
        src/localization/text_rasterizer.c
        src/localization/unicode_grapheme.c
        src/platform/sdl/text_rasterizer_sdl.c src/platform/sdl/text_fonts_sdl.c)
    target_include_directories(actraiser_font_coverage PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(actraiser_font_coverage PRIVATE AR_HAS_SDL3_TTF=1)
    target_link_libraries(actraiser_font_coverage PRIVATE
        SDL3::SDL3 SDL3_ttf::SDL3_ttf actraiser_bidi_text actraiser_math actraiser_font_resources)

    # Presenter resource lifetime is shared by the preview and both focused
    # render harnesses. Keep this closure in one place when its internals move.
    add_library(actraiser_localized_text_presenter STATIC
        src/render/localized_text_presenter.c src/render/localized_text_resources.c)
    target_include_directories(actraiser_localized_text_presenter PUBLIC ${CMAKE_SOURCE_DIR}/src)

    add_executable(actraiser_text_preview
        tools/text_preview_probe.c
        src/platform/sdl/text_preview_cli.c
        src/render/gpu_compile_log.c
        src/platform/sdl/render_sdl.c
        src/platform/sdl/smaa_sdl.c
        src/platform/sdl/metal_drawable_sdl.c
        src/platform/sdl/host_clock_sdl.c
        src/platform/sdl/text_rasterizer_sdl.c src/platform/sdl/text_fonts_sdl.c
        src/localization/dialogue_session.c src/localization/language_pack.c
        src/localization/text_template.c src/localization/language_contract.c
        src/localization/language_row_shape.c src/localization/language_keyboard.c
        src/localization/text_backend.c src/localization/text_rasterizer.c
        src/localization/unicode_grapheme.c src/localization/localization_frame.c
        src/localization/enhanced_text_settings.c src/localization/text_cell_record.c
        src/actraiser/actraiser_localization_routes.c
        src/actraiser/actraiser_localization_grid.c
        src/actraiser/actraiser_localization_name_compose.c
        src/actraiser/actraiser_localization_credits.c
        src/actraiser/actraiser_localization_hud.c
        src/actraiser/actraiser_localization_art.c
        src/actraiser/actraiser_localization_world_navigation.c
        src/actraiser/actraiser_localization_text_normalize.c
        src/actraiser/actraiser_localization_text_style.c
        src/actraiser/actraiser_dialogue_window.c
        src/actraiser/actraiser_localization_fixed_text.c
        src/render/render_device.c src/render/hud_layout.c
        src/render/text_surface_cache.c src/render/text_cell_composite.c
        src/render/localized_text_layout.c
        src/render/localized_text_draw.c src/render/localized_text_artwork.c
        src/app/performance_metrics.c)
    target_include_directories(actraiser_text_preview PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(actraiser_text_preview PRIVATE AR_HAS_SDL3_TTF=1)
    target_link_libraries(actraiser_text_preview PRIVATE
            actraiser_localized_text_presenter
        SDL3::SDL3 SDL3_ttf::SDL3_ttf actraiser_bidi_text actraiser_math actraiser_font_resources)

    # A second host proves the parser/session/renderer do not need game routes,
    # a ROM, native language assets, or hardware state.
    add_executable(ar_dialogue_sample
        tools/dialogue_sample.c
        src/localization/dialogue_session.c
        src/localization/language_pack.c
        src/localization/text_template.c
        src/localization/text_backend.c
        src/localization/text_rasterizer.c
        src/localization/unicode_grapheme.c
        src/platform/sdl/text_rasterizer_sdl.c
        src/platform/sdl/text_fonts_sdl.c)
    target_include_directories(ar_dialogue_sample PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(ar_dialogue_sample PRIVATE AR_HAS_SDL3_TTF=1)
    target_link_libraries(ar_dialogue_sample PRIVATE
        SDL3::SDL3 SDL3_ttf::SDL3_ttf actraiser_bidi_text actraiser_math actraiser_font_resources)
    if(BUILD_TESTING)
        add_test(NAME ar_dialogue_sample_offscreen COMMAND ar_dialogue_sample --offscreen
            "${CMAKE_CURRENT_BINARY_DIR}/dialogue-sample.png"
            "${CMAKE_SOURCE_DIR}/game-assets/fonts/noto/NotoSans-SemiCondensedExtraBold.ttf"
            "${CMAKE_SOURCE_DIR}/tests/fixtures/unicode-fonts/fonts/NotoSansJP-Bold.otf")
    endif()
endif()

set(ACTRAISER_GEN_DIR "${CMAKE_SOURCE_DIR}/src/gen" CACHE PATH
    "Directory containing generated recomp C translation units")
file(GLOB ACTRAISER_GEN_SOURCES CONFIGURE_DEPENDS "${ACTRAISER_GEN_DIR}/*.c")
if(NOT ACTRAISER_GEN_SOURCES AND NOT AR_TESTS_ONLY)
    message(FATAL_ERROR
        "${ACTRAISER_GEN_DIR} is empty — run `tools/regen.sh` (which performs "
        "ActRaiser native-source preparation before generic regeneration) before building. "
        "(Configure with -DAR_TESTS_ONLY=ON to build only the ROM-free test tier.)")
endif()

# CMake updates the target when regeneration replaces bankXX_v2.c with
# bankXX_partNN_v2.c, but Make/Ninja leave the removed source's old .o/.d files
# on disk. They are not linked, yet the large debug objects can waste hundreds
# of MiB and make build inspection misleading. On every configure, remove only
# generated-bank artifacts whose matching source basename no longer exists;
# active incremental objects are deliberately preserved.
set(_AR_GEN_SOURCE_NAMES)
foreach(_src IN LISTS ACTRAISER_GEN_SOURCES)
    get_filename_component(_name "${_src}" NAME)
    list(APPEND _AR_GEN_SOURCE_NAMES "${_name}")
endforeach()

set(_AR_GEN_OBJ_DIR
    "${CMAKE_BINARY_DIR}/CMakeFiles/ActRaiserRecomp.dir/src/gen")
if(IS_DIRECTORY "${_AR_GEN_OBJ_DIR}")
    file(GLOB _AR_GEN_OBJECT_ARTIFACTS
        "${_AR_GEN_OBJ_DIR}/bank*_v2.c.o"
        "${_AR_GEN_OBJ_DIR}/bank*_v2.c.o.d"
        "${_AR_GEN_OBJ_DIR}/bank*_v2.c.obj")
    set(_AR_STALE_COUNT 0)
    set(_AR_STALE_BYTES 0)
    foreach(_artifact IN LISTS _AR_GEN_OBJECT_ARTIFACTS)
        get_filename_component(_artifact_name "${_artifact}" NAME)
        string(REGEX REPLACE "\\.(o|obj)(\\.d)?$" ""
            _source_name "${_artifact_name}")
        if(NOT _source_name IN_LIST _AR_GEN_SOURCE_NAMES)
            file(SIZE "${_artifact}" _artifact_size)
            math(EXPR _AR_STALE_BYTES
                "${_AR_STALE_BYTES} + ${_artifact_size}")
            math(EXPR _AR_STALE_COUNT "${_AR_STALE_COUNT} + 1")
            file(REMOVE "${_artifact}")
        endif()
    endforeach()
    if(_AR_STALE_COUNT GREATER 0)
        math(EXPR _AR_STALE_MIB
            "(${_AR_STALE_BYTES} + 1048575) / 1048576")
        message(STATUS
            "ActRaiserRecomp: removed ${_AR_STALE_COUNT} stale generated "
            "build artifact(s), ${_AR_STALE_MIB} MiB")
    endif()
endif()

# The ActRaiserRecomp game target links the generated ROM banks + funcs.h, so it
# is skipped entirely under AR_TESTS_ONLY (a ROM-free checkout). The BUILD_TESTING
# test tier below is independent of this target and always available.
if(NOT AR_TESTS_ONLY)

# snesbuild.ini is the sole game-source list for both local builds and shipped
# hermetic rebuilds. A second CMake list once let a local build pass while the
# bundle failed to link. Add sources to the manifest; its paths are relative to
# this directory, and CMAKE_CONFIGURE_DEPENDS picks up edits automatically.
set(ACTRAISER_MANIFEST ${CMAKE_CURRENT_SOURCE_DIR}/snesbuild.ini)
if(NOT EXISTS ${ACTRAISER_MANIFEST})
    message(FATAL_ERROR "snesbuild.ini is missing; it holds the game source list")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${ACTRAISER_MANIFEST})

file(STRINGS ${ACTRAISER_MANIFEST} ACTRAISER_MANIFEST_SOURCE_LINES
    REGEX "^[ \t]*source[ \t]*=")
set(ACTRAISER_GAME_SOURCES "")
foreach(_ar_line IN LISTS ACTRAISER_MANIFEST_SOURCE_LINES)
    string(REGEX REPLACE "^[ \t]*source[ \t]*=[ \t]*" "" _ar_source "${_ar_line}")
    string(STRIP "${_ar_source}" _ar_source)
    if(NOT _ar_source STREQUAL "")
        if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${_ar_source})
            message(FATAL_ERROR
                "snesbuild.ini lists ${_ar_source}, which does not exist")
        endif()
        list(APPEND ACTRAISER_GAME_SOURCES ${_ar_source})
    endif()
endforeach()
# An empty list would otherwise link a game with no game in it.
if(ACTRAISER_GAME_SOURCES STREQUAL "")
    message(FATAL_ERROR "snesbuild.ini declares no `source =` entries")
endif()

add_library(snesrecomp_runtime STATIC
    ${SNESRECOMP_RUNNER_SOURCES})
snesrecomp_configure_runtime_target(snesrecomp_runtime)
add_library(snesrecomp::runtime ALIAS snesrecomp_runtime)

list(FILTER ACTRAISER_GAME_SOURCES EXCLUDE REGEX "(^|/)src/regional/")
list(FILTER ACTRAISER_GAME_SOURCES EXCLUDE REGEX "(^|/)src/actraiser/actraiser_death_heim_rush[.]c$")
add_executable(ActRaiserRecomp
    # game-specific runtime, from snesbuild.ini (see above)
    ${ACTRAISER_GAME_SOURCES}
    # recompiled banks (generated)
    ${ACTRAISER_GEN_SOURCES}
)
include(cmake/ImportedGames.cmake)
target_link_libraries(ActRaiserRecomp PRIVATE actraiser_regional_rules)
if(IOS)
    if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
        set(AR_IOS_PLATFORM iPhoneSimulator)
    else()
        set(AR_IOS_PLATFORM iPhoneOS)
    endif()
    set_target_properties(ActRaiserRecomp PROPERTIES MACOSX_BUNDLE TRUE
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "${AR_IOS_BUNDLE_ID}"
        XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1"
        XCODE_ATTRIBUTE_CODE_SIGN_STYLE Automatic
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/tools/ios/Info.plist.in")
    set(_ios_rom "${CMAKE_CURRENT_SOURCE_DIR}/build/ios/user-rom.sfc")
    set(_ios_defaults installer/packaging/templates/config.ini action-effects.ini diorama-layers.ini)
    set_source_files_properties("${_ios_rom}" ${_ios_defaults} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_sources(ActRaiserRecomp PRIVATE "${_ios_rom}" ${_ios_defaults})
    if(CMAKE_GENERATOR STREQUAL "Xcode")
        # Let Xcode's Signing & Capabilities editor set the installed ID.
        set(AR_IOS_BUNDLE_ID "$(PRODUCT_BUNDLE_IDENTIFIER)")
    endif()
    target_compile_definitions(ActRaiserRecomp PRIVATE AR_IOS=1)
    target_link_options(ActRaiserRecomp PRIVATE -ObjC)
endif()

# Use the same original sword artwork as Builder-produced game executables.
# Raw development builds remain regular binaries, with no app-bundle staging.
if(WIN32)
    enable_language(RC)
    target_sources(ActRaiserRecomp PRIVATE installer/internal/appicons/game.rc)
    target_include_directories(ActRaiserRecomp PRIVATE installer/internal/appicons)
    set_property(SOURCE installer/internal/appicons/game.rc APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/installer/internal/appicons/assets/game/icon.ico")
endif()

# Source builds stage the ActRaiser language/archive helper beside the game.
# Released bundles retain it under utils/tools after build-only cleanup.
find_program(ACTRAISER_GO_EXECUTABLE NAMES go)
if(ACTRAISER_GO_EXECUTABLE AND NOT CMAKE_CROSSCOMPILING)
    set(ACTRAISER_INSTALLER_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/installer")
    file(GLOB_RECURSE ACTRAISER_BUILDER_INPUTS CONFIGURE_DEPENDS
        "${ACTRAISER_INSTALLER_ROOT}/cmd/*.go"
        "${ACTRAISER_INSTALLER_ROOT}/internal/*")
    set(ACTRAISER_BUILDER_HELPER
        "${CMAKE_CURRENT_BINARY_DIR}/actraiser-builder${CMAKE_EXECUTABLE_SUFFIX}")
    add_custom_command(OUTPUT "${ACTRAISER_BUILDER_HELPER}"
        COMMAND ${CMAKE_COMMAND} -E env
            "GOCACHE=${CMAKE_BINARY_DIR}/go-cache"
            ${ACTRAISER_GO_EXECUTABLE} generate -run "cmd/glyphs" ./internal/builder
        COMMAND ${CMAKE_COMMAND} -E env
            "GOCACHE=${CMAKE_BINARY_DIR}/go-cache" CGO_ENABLED=0
            ${ACTRAISER_GO_EXECUTABLE} build -trimpath
                -o "${ACTRAISER_BUILDER_HELPER}" ./cmd/actraiser-builder
        WORKING_DIRECTORY "${ACTRAISER_INSTALLER_ROOT}"
        DEPENDS ${ACTRAISER_BUILDER_INPUTS} "${ACTRAISER_INSTALLER_ROOT}/go.mod"
            "${ACTRAISER_INSTALLER_ROOT}/go.sum"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/render/button_glyph_pixels.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/localization/button_prompt.h"
        COMMENT "Building ActRaiser Builder language/archive helper"
        VERBATIM)
    add_custom_target(actraiser_builder_helper DEPENDS "${ACTRAISER_BUILDER_HELPER}")
    add_dependencies(ActRaiserRecomp actraiser_builder_helper)
endif()

target_include_directories(ActRaiserRecomp PRIVATE
    ${ACTRAISER_GEN_DIR}
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/recomp
    ${CMAKE_SOURCE_DIR}/third_party/stb
    ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
)

if(SNESRECOMP_ENABLE_TRACE)
    set(_SNESRECOMP_TRACE 1)
else()
    set(_SNESRECOMP_TRACE 0)
endif()
if(SNESRECOMP_ENABLE_TRACE OR SNESRECOMP_ENABLE_TRACE_RECORDER)
    set(_SNESRECOMP_TRACE_RECORDER 1)
    message(STATUS
        "ActRaiserRecomp: JSONL/watch trace recorder ENABLED (diagnostic build)")
else()
    set(_SNESRECOMP_TRACE_RECORDER 0)
    message(STATUS
        "ActRaiserRecomp: JSONL/watch trace recorder omitted (play/release build)")
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Release" OR
   CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo" OR
   CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
    set(_ACTRAISER_RUN_DIR_DEFAULT OFF)
else()
    set(_ACTRAISER_RUN_DIR_DEFAULT ON)
endif()
option(ACTRAISER_ENABLE_RUN_DIR_BY_DEFAULT
       "Create a timestamped diagnostic run directory on every launch"
       ${_ACTRAISER_RUN_DIR_DEFAULT})
if(ACTRAISER_ENABLE_RUN_DIR_BY_DEFAULT)
    set(_ACTRAISER_RUN_DIR_DEFAULT 1)
    message(STATUS
        "ActRaiserRecomp: per-run diagnostic bundles default ON (development build)")
else()
    set(_ACTRAISER_RUN_DIR_DEFAULT 0)
    message(STATUS
        "ActRaiserRecomp: per-run diagnostic bundles default OFF (play/release build)")
endif()

# SNESRECOMP_WATCHDOG: deterministic bring-up instrumentation that reports
# excessive loop work within a frame, independent of host load. A watchdog
# yield is not a valid emulated frame boundary. It is not free: the generated
# code calls WatchdogCheck at EVERY loop header (thousands of sites per bank),
# and escaping a stuck frame necessarily abandons it. Default ON for the
# development configurations and OFF for Release, so shipping builds carry
# neither the per-loop-header budget check nor the abandon path.
if(NOT DEFINED SNESRECOMP_WATCHDOG)
    if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
        set(_SNESRECOMP_WATCHDOG_DEFAULT OFF)
    else()
        set(_SNESRECOMP_WATCHDOG_DEFAULT ON)
    endif()
else()
    set(_SNESRECOMP_WATCHDOG_DEFAULT ${SNESRECOMP_WATCHDOG})
endif()
option(SNESRECOMP_WATCHDOG "Build the loop-header watchdog (dev instrumentation)"
       ${_SNESRECOMP_WATCHDOG_DEFAULT})
if(SNESRECOMP_WATCHDOG)
    set(_SNESRECOMP_WATCHDOG 1)
    message(STATUS "ActRaiserRecomp: hang watchdog ENABLED (dev build)")
else()
    set(_SNESRECOMP_WATCHDOG 0)
    message(STATUS "ActRaiserRecomp: hang watchdog omitted (release build)")
endif()

target_compile_definitions(ActRaiserRecomp PRIVATE
    AR_ASYNC_RUNTIME_LOG=1
    SYSTEM_VOLUME_MIXER_AVAILABLE=0
    SNESRECOMP_TRACE=${_SNESRECOMP_TRACE}
    SNESRECOMP_TRACE_RECORDER=${_SNESRECOMP_TRACE_RECORDER}
    AR_RUN_DIR_DEFAULT_ENABLED=${_ACTRAISER_RUN_DIR_DEFAULT}
    SNESRECOMP_REVERSE_DEBUG=0
    SNESRECOMP_WATCHDOG=${_SNESRECOMP_WATCHDOG}
    AR_HAS_SDL3_TTF=${_AR_ENHANCED_TEXT}
)
target_compile_definitions(snesrecomp_runtime PRIVATE
    SYSTEM_VOLUME_MIXER_AVAILABLE=0
    SNESRECOMP_TRACE=${_SNESRECOMP_TRACE}
    SNESRECOMP_TRACE_RECORDER=${_SNESRECOMP_TRACE_RECORDER}
    SNESRECOMP_REVERSE_DEBUG=0
    SNESRECOMP_WATCHDOG=${_SNESRECOMP_WATCHDOG}
)

if(NOT MSVC)
    # Warnings are worth having on the code we write and worthless on the code
    # we generate: src/gen is roughly 8,000 warnings of machine-emitted 65816
    # translation, which would bury the ~10 the hand-written sources produce.
    # The blanket `-w` that used to sit on the whole target hid both -- and hid
    # two calls with no prototype in scope, which C silently gives `int f()`
    # and which therefore had the wrong return type.
    #
    # -w wins over -Wall in clang regardless of order, so the polarity has to
    # be this way round: real warnings on the target, `-w` re-applied to the
    # generated sources per file. runtime is maintained here and keeps
    # its warnings visible.
    foreach(_ar_game_target IN ITEMS ActRaiserRecomp actraiser_regional_rules)
        target_compile_options(${_ar_game_target} PRIVATE
            -Wall -Wextra
            # Designated initializers are the house style for the settings
            # descriptor registry; 219 of the 224 hits are that one table.
            -Wno-missing-field-initializers
            # Third-party: the snesrecomp runtime's types.h carries a pragma clang
            # does not know.
            -Wno-unknown-pragmas
            -Wno-unused-parameter
            # A missing prototype is an error, not a warning. Every hand-written
            # source passes; render fixtures are intentionally built separately.
            -Werror=implicit-function-declaration
            -Werror=implicit-int)
    endforeach()
    set_source_files_properties(
        ${ACTRAISER_GEN_SOURCES}
        PROPERTIES COMPILE_OPTIONS "-w")
endif()

# AR_SIM3D_PICKER_TOPDOWN: restore the authentic flat view while a SIM position
# picker is active (Direct the People / Building Direction and every targeted
# miracle). Off while the projected ground is evaluated for targeting -- the
# path is retained, not deleted. Gameplay, $7F:9215, D-pad targeting, and the
# selected cell are identical either way; only those frames' presentation
# changes. The sim3d_demo checkpoints read the compiled value back out of the
# D1 trace and assert the matching picker contract, so neither setting leaves
# the picker frames unverified.
option(AR_SIM3D_PICKER_TOPDOWN
    "Use the authentic top-down view while a SIM map picker is active" OFF)
if(AR_SIM3D_PICKER_TOPDOWN)
    target_compile_definitions(ActRaiserRecomp PRIVATE AR_SIM3D_PICKER_TOPDOWN=1)
else()
    target_compile_definitions(ActRaiserRecomp PRIVATE AR_SIM3D_PICKER_TOPDOWN=0)
endif()

target_compile_definitions(ActRaiserRecomp PRIVATE
    AR_SIM3D_TERRAIN_ELEVATION=${AR_SIM3D_TERRAIN_ELEVATION_VALUE})

target_link_libraries(ActRaiserRecomp PRIVATE
    snesrecomp::runtime
    SDL3::SDL3
    actraiser_math
)
if(AR_XBOX_USB_ROOT)
    if(NOT APPLE)
        message(FATAL_ERROR "AR_XBOX_USB_ROOT is currently supported only on macOS")
    endif()
    set(XBOX_USB_ENABLE_SDL ON)
    add_subdirectory("${AR_XBOX_USB_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/xbox-usb")
    target_link_libraries(ActRaiserRecomp PRIVATE xbox_usb_sdl)
    target_compile_definitions(ActRaiserRecomp PRIVATE AR_XBOX_USB_BRIDGE=1)
endif()

if(AR_ENHANCED_TEXT)
    target_link_libraries(ActRaiserRecomp PRIVATE SDL3_ttf::SDL3_ttf)
endif()

endif() # NOT AR_TESTS_ONLY

if(BUILD_TESTING)
    include(cmake/TestSupport.cmake)

    add_executable(actraiser_test_assertions_test tests/test_assertions_test.c)
    target_compile_definitions(actraiser_test_assertions_test PRIVATE NDEBUG=1)
    add_test(NAME actraiser_test_assertions COMMAND actraiser_test_assertions_test)

    # Quality and generator-contract checks must never disappear silently.
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME actraiser_ar2_tools
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/ar2_tools_test.py)
    if(Python3_Interpreter_FOUND)
        add_test(NAME ar_text_template_contract
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/text_template_contract_test.py
                $<TARGET_FILE:ar_text_template_probe>
                ${CMAKE_SOURCE_DIR}/tests/fixtures/text_template.json)
    endif()
    if(Python3_Interpreter_FOUND)
        if(UNIX)
            add_test(NAME actraiser_nds_replay
                COMMAND ${Python3_EXECUTABLE} -B
                    ${CMAKE_SOURCE_DIR}/tests/nds_replay_test.py)
            add_test(NAME actraiser_local_release_gate
                COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_SOURCE_DIR}/tests/local_release_gate_test.py)
            add_test(NAME actraiser_remote_release
                COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_SOURCE_DIR}/tests/remote_release_test.py)
            add_test(NAME actraiser_linux_sdk_volume
                COMMAND ${Python3_EXECUTABLE} -B
                    ${CMAKE_SOURCE_DIR}/tests/linux_sdk_volume_test.py)
        endif()
        add_test(NAME actraiser_shader_tools
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/shader_tools_test.py)
        add_test(NAME actraiser_tooling_quality
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/tooling_quality_test.py)
        set_tests_properties(actraiser_tooling_quality PROPERTIES
            ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
        add_test(NAME actraiser_pipeline_performance_tool
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/pipeline_performance_tool_test.py)
        add_test(NAME actraiser_frame_pacing_tool
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/frame_pacing_tool_test.py)
        add_test(NAME actraiser_input_latency_tool
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/input_latency_tool_test.py)
        add_test(NAME actraiser_metal_presentation_tool
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/metal_presentation_tool_test.py)
        set_tests_properties(actraiser_pipeline_performance_tool PROPERTIES
            ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
        add_test(NAME actraiser_action_editor_build
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/action_editor_build_test.py)
        set_tests_properties(actraiser_action_editor_build PROPERTIES
            ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
        add_test(NAME actraiser_action_audit_browser
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/action_audit_browser_test.py)
        set_tests_properties(actraiser_action_audit_browser PROPERTIES
            ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
        add_test(NAME actraiser_action_editor_compositor_build
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/action_editor_compositor_build_test.py)
        set_tests_properties(actraiser_action_editor_compositor_build PROPERTIES
            ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
        add_test(NAME actraiser_sim3d_metadata_tool
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/sim3d_metadata_tool_test.py)
        set_tests_properties(actraiser_sim3d_metadata_tool PROPERTIES
            ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
        # Shipped builds compile from snesbuild.ini; prove it matches src/
        # without the ROM the game target needs.
        add_test(NAME actraiser_source_manifest
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tools/check_source_manifest.py)
        set_tests_properties(actraiser_source_manifest PROPERTIES
            ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
        # Private *_internal.h headers stay inside the family they serve.
        add_test(NAME actraiser_private_headers
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tools/check_private_headers.py)
        add_test(NAME actraiser_private_headers_negative
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tools/check_private_headers.py --self-test)
        set_tests_properties(actraiser_private_headers actraiser_private_headers_negative
            PROPERTIES ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
        # A .c file never re-declares another module's global variables;
        # the owner's header declares each one.
        add_test(NAME actraiser_global_owners
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tools/check_global_owners.py)
        add_test(NAME actraiser_global_owners_negative
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tools/check_global_owners.py --self-test)
        set_tests_properties(actraiser_global_owners actraiser_global_owners_negative
            PROPERTIES ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
        add_test(NAME actraiser_save_ownership
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tools/check_save_ownership.py)
        # Layout ratchet: no authored file may gain style violations.
        add_test(NAME actraiser_style
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tools/check_style.py)
        set_tests_properties(actraiser_style PROPERTIES
            ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
    endif()
    if(Python3_Interpreter_FOUND AND TARGET actraiser_font_coverage)
        add_test(NAME actraiser_language_font_coverage
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/language_font_coverage_test.py
                $<TARGET_FILE:actraiser_font_coverage>
                $<TARGET_FILE:actraiser_text_rasterizer_sdl_test>)
    endif()

    add_executable(actraiser_unicode_grapheme_test
        tests/unicode_grapheme_test.c
        src/localization/interface_text.c)
    target_link_libraries(actraiser_unicode_grapheme_test PRIVATE
        actraiser_text_test_support)
    target_include_directories(actraiser_unicode_grapheme_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_unicode_grapheme
        COMMAND actraiser_unicode_grapheme_test)

    add_executable(actraiser_ui_catalog_test
        tests/ui_catalog_test.c src/localization/ui_catalog.c)
    target_include_directories(actraiser_ui_catalog_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_ui_catalog COMMAND actraiser_ui_catalog_test)

    add_executable(actraiser_text_backend_test
        tests/text_backend_test.c)
    target_link_libraries(actraiser_text_backend_test PRIVATE
        actraiser_text_test_support)
    target_include_directories(actraiser_text_backend_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_text_backend COMMAND actraiser_text_backend_test)

    add_executable(actraiser_text_bitmap_effects_test
        tests/text_bitmap_effects_test.c)
    target_link_libraries(actraiser_text_bitmap_effects_test PRIVATE
        actraiser_text_test_support)
    target_include_directories(actraiser_text_bitmap_effects_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_text_bitmap_effects
        COMMAND actraiser_text_bitmap_effects_test)
    target_link_libraries(actraiser_text_backend_test PRIVATE actraiser_font_resources)

    add_executable(actraiser_font_resource_test tests/font_resource_test.c)
    target_link_libraries(actraiser_font_resource_test PRIVATE actraiser_font_resources)
    target_compile_definitions(actraiser_font_resource_test PRIVATE
        "AR_FONT_RESOURCE_TEST_FILE=\"${CMAKE_CURRENT_BINARY_DIR}/font-resource-test.bin\"")
    add_test(NAME actraiser_font_resource COMMAND actraiser_font_resource_test)

    add_executable(actraiser_text_backend_no_ttf_test
        tests/text_backend_no_ttf_test.c src/platform/sdl/text_rasterizer_sdl.c src/platform/sdl/text_fonts_sdl.c)
    target_link_libraries(actraiser_text_backend_no_ttf_test PRIVATE
        actraiser_text_test_support)
    target_link_libraries(actraiser_text_backend_no_ttf_test PRIVATE actraiser_font_resources)
    target_compile_definitions(actraiser_text_backend_no_ttf_test PRIVATE AR_HAS_SDL3_TTF=0)
    add_test(NAME actraiser_text_backend_no_ttf COMMAND actraiser_text_backend_no_ttf_test)

    add_executable(actraiser_enhanced_text_settings_test
        tests/enhanced_text_settings_test.c
        src/localization/enhanced_text_settings.c)
    target_link_libraries(actraiser_enhanced_text_settings_test PRIVATE
        actraiser_text_test_support)
    target_include_directories(actraiser_enhanced_text_settings_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_enhanced_text_settings
        COMMAND actraiser_enhanced_text_settings_test)

    add_executable(actraiser_text_surface_cache_test
        tests/text_surface_cache_test.c
        src/render/ui_text_renderer.c
        src/render/text_surface_cache.c)
    target_link_libraries(actraiser_text_surface_cache_test PRIVATE
        actraiser_performance_test_support
        actraiser_render_test_support
        actraiser_text_test_support)
    target_include_directories(actraiser_text_surface_cache_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_text_surface_cache_test PRIVATE
        actraiser_math actraiser_font_resources)
    add_test(NAME actraiser_text_surface_cache
        COMMAND actraiser_text_surface_cache_test)

    add_executable(actraiser_localized_text_layout_test
        tests/localized_text_layout_test.c
        src/render/localized_text_layout.c)
    target_include_directories(actraiser_localized_text_layout_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_localized_text_layout
        COMMAND actraiser_localized_text_layout_test)

    if(TARGET SDL3_ttf::SDL3_ttf)
        add_executable(actraiser_text_rasterizer_sdl_test
            tests/text_rasterizer_sdl_test.c
            src/platform/sdl/text_rasterizer_sdl.c src/platform/sdl/text_fonts_sdl.c)
        target_link_libraries(actraiser_text_rasterizer_sdl_test PRIVATE
            actraiser_text_test_support)
        target_include_directories(actraiser_text_rasterizer_sdl_test PRIVATE
            ${CMAKE_SOURCE_DIR}/src)
        target_compile_definitions(actraiser_text_rasterizer_sdl_test PRIVATE
            AR_HAS_SDL3_TTF=1
            "AR_TEST_SNAPSHOT_FONT_PATH=\"${CMAKE_CURRENT_BINARY_DIR}/rasterizer-snapshot-font.bin\""
            "AR_TEST_FONT_PATH=\"${CMAKE_SOURCE_DIR}/game-assets/fonts/noto/NotoSans-SemiCondensedExtraBold.ttf\""
            "AR_TEST_JAPANESE_FONT_PATH=\"${CMAKE_SOURCE_DIR}/tests/fixtures/unicode-fonts/fonts/NotoSansJP-Bold.otf\""
            "AR_TEST_HEBREW_FONT_PATH=\"${CMAKE_SOURCE_DIR}/game-assets/fonts/noto/NotoSansHebrew-Bold.ttf\""
            "AR_TEST_ARABIC_FONT_PATH=\"${CMAKE_SOURCE_DIR}/tests/fixtures/unicode-fonts/fonts/NotoSansArabic[wdth,wght].ttf\"")
        target_link_libraries(actraiser_text_rasterizer_sdl_test PRIVATE
            SDL3::SDL3 SDL3_ttf::SDL3_ttf actraiser_bidi_text actraiser_math actraiser_font_resources)
        add_test(NAME actraiser_text_rasterizer_sdl
            COMMAND actraiser_text_rasterizer_sdl_test)

        add_executable(ar_styled_text_sdl_test
            tests/styled_text_sdl_test.c
            src/platform/sdl/text_rasterizer_sdl.c
            src/platform/sdl/text_fonts_sdl.c)
        target_link_libraries(ar_styled_text_sdl_test PRIVATE
            actraiser_text_test_support)
        target_include_directories(ar_styled_text_sdl_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
        target_compile_definitions(ar_styled_text_sdl_test PRIVATE
            AR_HAS_SDL3_TTF=1
            "AR_TEST_HEBREW_FONT_PATH=\"${CMAKE_SOURCE_DIR}/game-assets/fonts/noto/NotoSansHebrew-Bold.ttf\""
            "AR_TEST_FONT_PATH=\"${CMAKE_SOURCE_DIR}/game-assets/fonts/noto/NotoSans-SemiCondensedExtraBold.ttf\""
            "AR_TEST_JAPANESE_FONT_PATH=\"${CMAKE_SOURCE_DIR}/tests/fixtures/unicode-fonts/fonts/NotoSansJP-Bold.otf\""
            "AR_TEST_ARABIC_FONT_PATH=\"${CMAKE_SOURCE_DIR}/tests/fixtures/unicode-fonts/fonts/NotoSansArabic[wdth,wght].ttf\"")
        target_link_libraries(ar_styled_text_sdl_test PRIVATE
            SDL3::SDL3 SDL3_ttf::SDL3_ttf actraiser_bidi_text actraiser_math actraiser_font_resources)
        add_test(NAME ar_styled_text_sdl COMMAND ar_styled_text_sdl_test)

        add_executable(actraiser_localized_text_presenter_test
            tests/localized_text_presenter_test.c
            src/render/hud_layout.c
            src/localization/localization_frame.c
            src/localization/enhanced_text_settings.c
            src/render/text_surface_cache.c
            src/render/localized_text_layout.c
            src/render/localized_text_draw.c
            src/render/localized_text_artwork.c
            src/localization/text_cell_record.c
            src/render/text_cell_composite.c
            src/platform/sdl/text_rasterizer_sdl.c src/platform/sdl/text_fonts_sdl.c
            # The renderer itself never links this: the test uses the game's
            # own menu geometry so its layout results stay comparable, and
            # separately checks a hand-built grid the game never publishes.
            src/actraiser/actraiser_localization_grid.c
            src/actraiser/actraiser_localization_routes.c
            src/localization/language_row_shape.c)
        target_link_libraries(actraiser_localized_text_presenter_test PRIVATE
            actraiser_localized_text_presenter
            actraiser_performance_test_support actraiser_render_test_support actraiser_text_test_support)
        target_include_directories(actraiser_localized_text_presenter_test PRIVATE
            ${CMAKE_SOURCE_DIR}/src)
        target_compile_definitions(actraiser_localized_text_presenter_test PRIVATE
            AR_HAS_SDL3_TTF=1
            "AR_TEST_ARABIC_FONT_PATH=\"${CMAKE_SOURCE_DIR}/tests/fixtures/unicode-fonts/fonts/NotoSansArabic[wdth,wght].ttf\""
            "AR_TEST_FONT_PATH=\"${CMAKE_SOURCE_DIR}/game-assets/fonts/noto/NotoSans-SemiCondensedExtraBold.ttf\"")
        target_link_libraries(actraiser_localized_text_presenter_test PRIVATE
            SDL3::SDL3 SDL3_ttf::SDL3_ttf actraiser_bidi_text actraiser_math actraiser_font_resources)
        add_test(NAME actraiser_localized_text_presenter
            COMMAND actraiser_localized_text_presenter_test)

        add_executable(actraiser_localized_text_live_line_test
            tests/localized_text_live_line_test.c
            src/render/hud_layout.c
            src/localization/localization_frame.c
            src/localization/enhanced_text_settings.c
            src/render/text_surface_cache.c
            src/render/localized_text_layout.c
            src/render/localized_text_draw.c
            src/render/localized_text_artwork.c
            src/localization/text_cell_record.c
            src/render/text_cell_composite.c
            src/platform/sdl/text_rasterizer_sdl.c src/platform/sdl/text_fonts_sdl.c)
        target_link_libraries(actraiser_localized_text_live_line_test PRIVATE
            actraiser_localized_text_presenter
            actraiser_performance_test_support actraiser_render_test_support actraiser_text_test_support)
        target_include_directories(actraiser_localized_text_live_line_test PRIVATE
            ${CMAKE_SOURCE_DIR}/src)
        target_compile_definitions(actraiser_localized_text_live_line_test PRIVATE
            AR_HAS_SDL3_TTF=1
            "AR_TEST_FONT_PATH=\"${CMAKE_SOURCE_DIR}/game-assets/fonts/noto/NotoSans-SemiCondensedExtraBold.ttf\"")
        target_link_libraries(actraiser_localized_text_live_line_test PRIVATE
            SDL3::SDL3 SDL3_ttf::SDL3_ttf actraiser_bidi_text actraiser_math actraiser_font_resources)
        add_test(NAME actraiser_localized_text_live_line
            COMMAND actraiser_localized_text_live_line_test)
    endif()

    add_executable(actraiser_localization_grid_test
        tests/actraiser_localization_grid_test.c
        src/actraiser/actraiser_localization_grid.c
        src/localization/language_row_shape.c)
    target_link_libraries(actraiser_localization_grid_test PRIVATE actraiser_localization_frame_test_support)
    target_include_directories(actraiser_localization_grid_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_localization_grid
        COMMAND actraiser_localization_grid_test)

    add_executable(actraiser_language_pack_runtime_test
        tests/language_pack_test.c
        src/localization/language_keyboard.c
        src/localization/language_contract.c
        src/localization/language_row_shape.c)
    target_link_libraries(actraiser_language_pack_runtime_test PRIVATE
        actraiser_text_test_support)
    add_executable(actraiser_language_pack_discovery_test
        tests/language_pack_discovery_test.c
        src/localization/pack_discovery.c)
    target_link_libraries(actraiser_language_pack_discovery_test PRIVATE
        actraiser_text_test_support)
    target_include_directories(actraiser_language_pack_discovery_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_language_pack_discovery COMMAND actraiser_language_pack_discovery_test)
    add_executable(actraiser_language_pack_desktop_test
        tests/language_pack_desktop_test.c src/localization/pack_discovery.c
        src/platform/sdl/pack_discovery_sdl.c)
    target_link_libraries(actraiser_language_pack_desktop_test PRIVATE
        actraiser_text_test_support)
    target_include_directories(actraiser_language_pack_desktop_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_language_pack_desktop_test PRIVATE SDL3::SDL3)
    target_include_directories(actraiser_language_pack_runtime_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_language_pack_runtime
        COMMAND actraiser_language_pack_runtime_test)

    add_executable(actraiser_dialogue_session_test
        tests/dialogue_session_test.c
        src/localization/dialogue_session.c
        src/actraiser/actraiser_dialogue_adapter.c
        src/localization/language_keyboard.c
        src/localization/language_contract.c
        src/localization/language_row_shape.c)
    target_link_libraries(actraiser_dialogue_session_test PRIVATE
        actraiser_text_test_support)
    target_include_directories(actraiser_dialogue_session_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_dialogue_session
        COMMAND actraiser_dialogue_session_test)

    add_executable(ar_dialogue_portability_test
        tests/dialogue_portability_test.c
        src/localization/dialogue_session.c)
    target_link_libraries(ar_dialogue_portability_test PRIVATE
        actraiser_text_test_support)
    target_include_directories(ar_dialogue_portability_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME ar_dialogue_portability COMMAND ar_dialogue_portability_test)

    add_executable(ar_text_appearance_test tests/text_appearance_test.c)
    target_link_libraries(ar_text_appearance_test PRIVATE ar_text_template)
    add_test(NAME ar_text_appearance COMMAND ar_text_appearance_test)

    add_executable(actraiser_text_cell_record_test
        tests/text_cell_record_test.c
        src/localization/text_cell_record.c)
    target_include_directories(actraiser_text_cell_record_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_text_cell_record
        COMMAND actraiser_text_cell_record_test)

    add_executable(actraiser_text_cell_composite_test
        tests/text_cell_composite_test.c
        src/render/text_cell_composite.c)
    target_include_directories(actraiser_text_cell_composite_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_text_cell_composite
        COMMAND actraiser_text_cell_composite_test)

    add_executable(actraiser_localization_frame_test
        tests/localization_frame_test.c)
    target_link_libraries(actraiser_localization_frame_test PRIVATE actraiser_localization_frame_test_support)
    target_include_directories(actraiser_localization_frame_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_localization_frame
        COMMAND actraiser_localization_frame_test)

    add_executable(actraiser_localization_text_style_test
        tests/actraiser_localization_text_style_test.c
        src/localization/dialogue_session.c
        src/actraiser/actraiser_localization_name_compose.c
        src/actraiser/actraiser_localization_text_normalize.c)
    target_link_libraries(actraiser_localization_text_style_test PRIVATE actraiser_localization_frame_test_support)
    target_link_libraries(actraiser_localization_text_style_test PRIVATE actraiser_text_style)
    add_test(NAME actraiser_localization_text_style COMMAND actraiser_localization_text_style_test)

    add_executable(actraiser_localization_world_navigation_test
        tests/actraiser_localization_world_navigation_test.c
        src/actraiser/actraiser_localization_world_navigation.c)
    target_link_libraries(actraiser_localization_world_navigation_test PRIVATE actraiser_localization_frame_test_support)
    target_link_libraries(actraiser_localization_world_navigation_test PRIVATE actraiser_text_style)
    target_include_directories(actraiser_localization_world_navigation_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_localization_world_navigation
        COMMAND actraiser_localization_world_navigation_test)

    add_executable(actraiser_localization_routes_test
        tests/actraiser_localization_routes_test.c
        src/actraiser/actraiser_localization_routes.c)
    target_include_directories(actraiser_localization_routes_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_localization_routes
        COMMAND actraiser_localization_routes_test)

    add_executable(actraiser_localization_compose_state_test
        tests/actraiser_localization_compose_state_test.c
        src/actraiser/actraiser_localization_compose_state.c
        src/actraiser/actraiser_localization_speed_text.c
        src/actraiser/actraiser_localization_grid.c
        src/localization/language_contract.c
        src/localization/language_keyboard.c
        src/localization/language_row_shape.c
        src/actraiser/actraiser_localization_hud.c
        src/actraiser/actraiser_localization_art.c
        src/actraiser/actraiser_localization_routes.c)
    target_link_libraries(actraiser_localization_compose_state_test PRIVATE actraiser_localization_frame_test_support)
    target_link_libraries(actraiser_localization_compose_state_test PRIVATE actraiser_text_style)
    target_include_directories(actraiser_localization_compose_state_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_localization_compose_state
        COMMAND actraiser_localization_compose_state_test)

    add_executable(actraiser_localization_values_test
        tests/actraiser_localization_values_test.c
        src/actraiser/actraiser_miracle_translation.c
        src/actraiser/actraiser_localization_values.c
        src/localization/language_keyboard.c
        src/localization/language_contract.c
        src/localization/language_row_shape.c)
    target_link_libraries(actraiser_localization_values_test PRIVATE
        actraiser_text_test_support)
    target_link_libraries(actraiser_localization_values_test PRIVATE actraiser_regional_rules)
    target_include_directories(actraiser_localization_values_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_localization_values
        COMMAND actraiser_localization_values_test)

    add_executable(actraiser_localization_name_entry_test
        tests/actraiser_localization_name_entry_test.c
        src/actraiser/actraiser_localization_name_entry.c
        src/localization/language_keyboard.c)
    target_link_libraries(actraiser_localization_name_entry_test PRIVATE
        actraiser_text_test_support)
    target_include_directories(actraiser_localization_name_entry_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_localization_name_entry
        COMMAND actraiser_localization_name_entry_test)

    add_executable(actraiser_localization_art_test
        tests/actraiser_localization_art_test.c
        src/actraiser/actraiser_localization_art.c)
    target_include_directories(actraiser_localization_art_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_localization_art
        COMMAND actraiser_localization_art_test)

    add_executable(actraiser_credits_test
        tests/actraiser_credits_test.c
        src/actraiser/actraiser_credits.c
        src/actraiser/actraiser_bg3_upload.c
        src/actraiser/actraiser_hud.c)
    target_include_directories(actraiser_credits_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_credits COMMAND actraiser_credits_test)

    add_executable(actraiser_action_sprites_test
        tests/actraiser_action_sprites_test.c
        src/actraiser/enhancements/actraiser_widescreen_sprites.c
        src/actraiser/actraiser_sprite_ownership.c
        src/present/display_geometry.c
        src/render/presentation_layout.c
        src/action/action_obj_apron.c
        src/action/action_effect_clock.c)
    target_include_directories(actraiser_action_sprites_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_action_sprites_activation COMMAND actraiser_action_sprites_test)
    add_test(NAME actraiser_action_sprites_priority COMMAND actraiser_action_sprites_test priority)
    add_test(NAME actraiser_action_sprites_empty COMMAND actraiser_action_sprites_test empty)
    add_test(NAME actraiser_sim_camera COMMAND actraiser_action_sprites_test sim-camera)
    add_test(NAME actraiser_sim_bubble_sprites COMMAND actraiser_action_sprites_test sim-bubbles)

    add_executable(actraiser_sprite_ownership_test
        tests/actraiser_sprite_ownership_test.c
        src/actraiser/actraiser_sprite_ownership.c
        src/actraiser/actraiser_sprite_upload.c)
    target_include_directories(actraiser_sprite_ownership_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_sprite_ownership COMMAND actraiser_sprite_ownership_test)

    add_executable(actraiser_voxel_sprite_capture_test
        tests/voxel_sprite_capture_test.c src/actraiser/actraiser_sprite_ownership.c)
    target_include_directories(actraiser_voxel_sprite_capture_test PRIVATE
        src tests ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_voxel_sprite_capture_test PRIVATE actraiser_math)
    add_test(NAME actraiser_voxel_sprite_capture COMMAND actraiser_voxel_sprite_capture_test)

    add_executable(actraiser_hud_test
        tests/actraiser_hud_test.c
        src/actraiser/actraiser_hud.c
        src/actraiser/actraiser_bg3_upload.c
        src/actraiser/actraiser_credits.c)
    target_include_directories(actraiser_hud_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_hud COMMAND actraiser_hud_test)

    add_executable(actraiser_localization_credits_test
        tests/actraiser_localization_credits_test.c
        src/actraiser/actraiser_localization_credits.c)
    target_link_libraries(actraiser_localization_credits_test PRIVATE actraiser_localization_frame_test_support)
    target_link_libraries(actraiser_localization_credits_test PRIVATE actraiser_text_style)
    target_include_directories(actraiser_localization_credits_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_localization_credits COMMAND actraiser_localization_credits_test)

    # Go owns extraction and authoring. ROM-free regression fixtures, the
    # game's C loader and native-tile pixel probe run without Python or a ROM.
    find_program(ACTRAISER_GO_EXECUTABLE NAMES go)
    if(ACTRAISER_GO_EXECUTABLE)
        add_test(NAME actraiser_go_ui_catalog
            COMMAND ${ACTRAISER_GO_EXECUTABLE} test ./internal/interfacecatalog -count=1)
        set_tests_properties(actraiser_go_ui_catalog PROPERTIES
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/installer"
            ENVIRONMENT "GOCACHE=${CMAKE_BINARY_DIR}/go-cache"
            TIMEOUT 120)
        add_test(NAME actraiser_go_localization
            COMMAND ${ACTRAISER_GO_EXECUTABLE} test ./internal/localization
                -count=1)
        set_tests_properties(actraiser_go_localization PROPERTIES
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/installer"
            ENVIRONMENT "GOCACHE=${CMAKE_BINARY_DIR}/go-cache;AR_AUTHOR_RUNTIME_PROBE=$<TARGET_FILE:actraiser_language_pack_runtime_test>;AR_NATIVE_GRAPHICS_PROBE=$<TARGET_FILE:actraiser_localization_art_test>;AR_CREDITS_RUNTIME_PROBE=$<TARGET_FILE:actraiser_localization_credits_test>"
            TIMEOUT 120)
        if(TARGET actraiser_text_preview)
            add_test(NAME actraiser_workshop_playback
                COMMAND ${ACTRAISER_GO_EXECUTABLE} test ./internal/builder -run ^TestLocalizationPlayback -count=1)
            set_tests_properties(actraiser_workshop_playback PROPERTIES
                WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/installer"
                ENVIRONMENT "GOCACHE=${CMAKE_BINARY_DIR}/go-cache;AR_AUTHOR_TEXT_PREVIEW=$<TARGET_FILE:actraiser_text_preview>"
                TIMEOUT 120)
            add_test(NAME actraiser_go_text_playback
                COMMAND ${ACTRAISER_GO_EXECUTABLE} test ./internal/textpreview -count=1)
            set_tests_properties(actraiser_go_text_playback PROPERTIES
                WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/installer"
                ENVIRONMENT "GOCACHE=${CMAKE_BINARY_DIR}/go-cache;AR_AUTHOR_TEXT_PREVIEW=$<TARGET_FILE:actraiser_text_preview>"
                TIMEOUT 120)
        endif()
        add_test(NAME actraiser_go_language_distribution
            COMMAND ${ACTRAISER_GO_EXECUTABLE} test ./internal/languagecli -count=1)
        set_tests_properties(actraiser_go_language_distribution PROPERTIES
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/installer"
            ENVIRONMENT "GOCACHE=${CMAKE_BINARY_DIR}/go-cache;AR_LANGUAGE_DESKTOP_PROBE=$<TARGET_FILE:actraiser_language_pack_desktop_test>"
            TIMEOUT 120)
    endif()

    if(Python3_Interpreter_FOUND)
        add_test(NAME actraiser_font_asset
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/font_asset_test.py)
        add_test(NAME actraiser_language_pack_v1
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/language_pack_v1_test.py)
        add_test(NAME actraiser_language_pack_catalog
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/language_pack_catalog_test.py)
        add_test(NAME actraiser_language_contract_generation
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tools/generate_language_contract_data.py
                --check)
        add_test(NAME actraiser_localization_route_generation
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tools/generate_actraiser_localization_routes.py
                --check)
        add_test(NAME actraiser_localization_compose_route_generation
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tools/generate_actraiser_localization_compose_routes.py
                --check)
        set_tests_properties(
            actraiser_language_pack_v1
            actraiser_language_pack_catalog
            actraiser_language_contract_generation
            actraiser_localization_route_generation
            actraiser_localization_compose_route_generation
            actraiser_font_asset
            PROPERTIES ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
    endif()

    add_executable(actraiser_consolidated_utils_test
        tests/consolidated_utils_test.c
        src/replacements/manifest_utils.c
    )
    target_link_libraries(actraiser_consolidated_utils_test PRIVATE
        actraiser_performance_test_support)
    target_include_directories(actraiser_consolidated_utils_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_consolidated_utils
        COMMAND actraiser_consolidated_utils_test)

    add_executable(actraiser_action_load_pacing_test
        tests/action_load_pacing_test.c
    )
    target_include_directories(actraiser_action_load_pacing_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/action
    )
    add_test(NAME actraiser_action_load_pacing
        COMMAND actraiser_action_load_pacing_test)

    add_executable(actraiser_audio_session_test
        tests/audio_session_test.c src/audio/audio_session.c)
    target_include_directories(actraiser_audio_session_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_audio_session_test PRIVATE SDL3::SDL3)
    add_test(NAME actraiser_audio_session COMMAND actraiser_audio_session_test)

    add_executable(actraiser_host_ppu_output_test
        tests/host_ppu_output_test.c src/host/host_ppu_output.c src/host/host_frame_surfaces.c)
    target_include_directories(actraiser_host_ppu_output_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_host_ppu_output COMMAND actraiser_host_ppu_output_test)

    add_executable(actraiser_host_input_test
        tests/host_input_test.c src/host/host_input.c src/diorama/diorama_camera.c
        src/platform/sdl/xbox_usb_gamepad_sdl.c)
    target_include_directories(actraiser_host_input_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_host_input_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_host_input COMMAND actraiser_host_input_test)

    add_executable(actraiser_diorama_controls_test
        tests/diorama_controls_test.c src/diorama/diorama_controls.c
        src/diorama/diorama_camera.c)
    target_include_directories(actraiser_diorama_controls_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_diorama_controls_test PRIVATE snesrecomp::sdk actraiser_math)
    add_test(NAME actraiser_diorama_controls COMMAND actraiser_diorama_controls_test)

    add_executable(actraiser_host_audio_pause_test
        tests/host_audio_pause_test.c
        src/host/host_audio.c
    )
    target_include_directories(actraiser_host_audio_pause_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/host
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_host_audio_pause_test PRIVATE
        SDL3::SDL3
        actraiser_math
    )
    add_test(NAME actraiser_host_audio_pause
        COMMAND actraiser_host_audio_pause_test)
    set_tests_properties(actraiser_host_audio_pause PROPERTIES
        ENVIRONMENT "SDL_AUDIODRIVER=dummy")

    add_executable(actraiser_host_display_pacing_test
        tests/host_display_pacing_test.c
        src/host/host_display_pacing.c
    )
    target_include_directories(actraiser_host_display_pacing_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/host
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_host_display_pacing
        COMMAND actraiser_host_display_pacing_test)

    add_executable(actraiser_host_display_refresh_cache_test
        tests/host_display_refresh_cache_test.c
        src/host/host_display_refresh_cache.c
    )
    target_include_directories(actraiser_host_display_refresh_cache_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/host
    )
    add_test(NAME actraiser_host_display_refresh_cache
        COMMAND actraiser_host_display_refresh_cache_test)

    add_executable(actraiser_input_replay_test
        tests/input_replay_test.c
        src/app/input_replay.c
        ${SNESRECOMP_RUNNER_ROOT}/src/runner/replay.c
        ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c
    )
    target_include_directories(actraiser_input_replay_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_input_replay COMMAND actraiser_input_replay_test)

    add_executable(actraiser_scene3d_math_test
        tests/scene3d_math_test.c
    )
    target_link_libraries(actraiser_scene3d_math_test PRIVATE
        actraiser_scene_math_test_support)
    target_include_directories(actraiser_scene3d_math_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    target_link_libraries(actraiser_scene3d_math_test PRIVATE actraiser_math)
    add_test(NAME actraiser_scene3d_math COMMAND actraiser_scene3d_math_test)

    add_executable(actraiser_presentation_upload_mirror_test
        tests/presentation_upload_mirror_test.c
        src/present/presentation_upload_mirror.c
    )
    target_link_libraries(actraiser_presentation_upload_mirror_test PRIVATE
        actraiser_performance_test_support
        actraiser_render_test_support)
    target_include_directories(actraiser_presentation_upload_mirror_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_presentation_upload_mirror
        COMMAND actraiser_presentation_upload_mirror_test)
    add_executable(actraiser_diorama_upload_test
        tests/diorama_upload_test.c
        src/diorama/diorama_upload.c
        src/present/presentation_upload_mirror.c)
    target_link_libraries(actraiser_diorama_upload_test PRIVATE
        actraiser_performance_test_support actraiser_render_test_support)
    target_include_directories(actraiser_diorama_upload_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_diorama_upload COMMAND actraiser_diorama_upload_test)

    add_executable(actraiser_upload_rect_run_test
        tests/upload_rect_run_test.c
        src/render/upload_rect_run.c
    )
    target_include_directories(actraiser_upload_rect_run_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_upload_rect_run
        COMMAND actraiser_upload_rect_run_test)

    add_executable(actraiser_render_device_test
        tests/render_device_test.c
        src/present/presentation_upload_mirror.c
        src/render/presentation_layout.c
        src/render/render_output.c
    )
    target_link_libraries(actraiser_render_device_test PRIVATE
        actraiser_performance_test_support
        actraiser_render_test_support)
    target_include_directories(actraiser_render_device_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_render_device COMMAND actraiser_render_device_test)

    add_executable(actraiser_hud_layout_test
        tests/hud_layout_test.c
        src/render/hud_layout.c
    )
    target_include_directories(actraiser_hud_layout_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_hud_layout COMMAND actraiser_hud_layout_test)

    add_executable(actraiser_bg3_composite_policy_test
        tests/bg3_composite_policy_test.c
        src/render/bg3_composite_policy.c
    )
    target_include_directories(actraiser_bg3_composite_policy_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_bg3_composite_policy
        COMMAND actraiser_bg3_composite_policy_test)

    add_executable(actraiser_sim_world_navigation_palace_test
        tests/sim_world_navigation_palace_test.c
        src/sim/world_nav/sim_world_navigation_palace.c)
    target_include_directories(actraiser_sim_world_navigation_palace_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_sim_world_navigation_palace
        COMMAND actraiser_sim_world_navigation_palace_test)

    add_executable(actraiser_world_navigation_travel_test
        tests/world_navigation_travel_test.c src/sim/world_nav/world_navigation_travel.c)
    target_include_directories(actraiser_world_navigation_travel_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_world_navigation_travel_test PRIVATE actraiser_math)
    add_test(NAME actraiser_world_navigation_travel COMMAND actraiser_world_navigation_travel_test)

    set(AR_WORLD_NAV_TEST_SOURCES
        src/present/presentation_upload_mirror.c
        src/sim/sim_render_visibility.c
        src/sim/sim3d/sim3d_mesh_set.c
        src/platform/sdl/parallel_work_sdl.c
        src/sim/sim3d/sim3d_performance.c
        src/sim/sim3d/present_sim3d_environment.c
        src/sim/world_nav/present_world_nav.c
        src/sim/world_nav/present_world_nav_imports.c
        tests/support/world_nav_text_stubs.c
        src/sim/world_nav/present_world_nav_terrain.c
        src/sim/world_nav/present_world_nav_ground.c
        src/sim/world_nav/present_world_nav_models.c
        src/sim/world_nav/present_world_nav_weather.c
        src/sim/world_nav/present_sim_globe.c
        src/sim/world_nav/present_world_nav_composition.c
        src/sim/world_nav/present_sim_globe_mapping.c
        src/sim/world_nav/present_world_nav_geometry.c
        src/sim/world_nav/present_world_nav_model_mesh.c
        src/sim/voxels/sim_background_voxel_project.c
        src/sim/world_nav/present_world_nav_sky.c
        src/sim/world_nav/present_completion_vista.c
        src/sim/world_nav/sim_completion_cherubs.c
        src/sim/world_nav/sim_world_navigation_globe.c
        src/sim/world_nav/sim_world_navigation_mountains.c
        src/sim/world_nav/sim_world_navigation_mountain_transition.c
        src/sim/world_nav/sim_world_navigation_clouds.c
        src/sim/world_nav/sim_world_navigation_sky_clouds.c
        src/render/cloud_material.c
        src/sim/mountains/sim_background_mountain_mesh.c
        src/sim/mountains/sim_background_mountain_objects.c
        src/render/presentation_layout.c
        src/render/render_output.c
        src/sim/sim_world_map.c
        src/sim/world_nav/sim_world_navigation_scene.c
        src/actraiser/actraiser_sprite_ownership.c
        src/sim/world_nav/sim_world_navigation_art.c
        src/sim/town/sim_town_ground_art.c
        src/sim/world_nav/sim_world_navigation_towns.c
        src/sim/voxels/sim_background_voxel_model_cache.c
        src/sim/voxels/sim_background_voxel_biome.c
        src/sim/voxels/sim_background_voxel_lighting.c
        src/sim/voxels/sim_background_voxel_surface.c
        src/sim/voxels/sim_background_voxel_palette.c
        src/sim/voxels/sim_background_voxel_proportions.c
        src/sim/world_nav/sim_world_navigation_terrain.c
        src/sim/world_nav/sim_world_navigation_cliffs.c
    )
    add_executable(actraiser_present_world_nav_test
        tests/present_world_nav_test.c tests/present_world_nav_sim_stubs.c
        ${AR_WORLD_NAV_TEST_SOURCES})
    target_link_libraries(actraiser_present_world_nav_test PRIVATE
        actraiser_performance_test_support actraiser_render_test_support actraiser_scene_math_test_support actraiser_town_model_test_support)
    target_link_libraries(actraiser_present_world_nav_test PRIVATE actraiser_ar2_world_test_support)
    add_executable(actraiser_present_sim_globe_mapping_test
        tests/present_sim_globe_mapping_test.c src/sim/world_nav/present_sim_globe_mapping.c
        src/sim/world_nav/sim_world_navigation_globe.c)
    target_link_libraries(actraiser_present_sim_globe_mapping_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_present_sim_globe_mapping_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_present_sim_globe_mapping_test PRIVATE actraiser_math)
    add_test(NAME actraiser_present_sim_globe_mapping COMMAND actraiser_present_sim_globe_mapping_test)
    add_executable(actraiser_present_sim_globe_focus_test
        tests/present_sim_globe_focus_test.c src/sim/sim_render_visibility.c)
    target_include_directories(actraiser_present_sim_globe_focus_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_present_sim_globe_focus_test PRIVATE actraiser_math)
    add_test(NAME actraiser_present_sim_globe_focus COMMAND actraiser_present_sim_globe_focus_test)
    add_executable(actraiser_present_sim_globe_water_test
        tests/present_sim_globe_water_test.c src/sim/world_nav/present_sim_globe_water.c
        src/sim/world_nav/present_sim_globe_mapping.c src/sim/world_nav/sim_world_navigation_globe.c)
    target_link_libraries(actraiser_present_sim_globe_water_test PRIVATE
        actraiser_town_model_test_support actraiser_performance_test_support)
    target_include_directories(actraiser_present_sim_globe_water_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_present_sim_globe_water_test PRIVATE actraiser_math)
    add_test(NAME actraiser_present_sim_globe_water COMMAND actraiser_present_sim_globe_water_test)
    add_executable(actraiser_present_sim_globe_project_test
        tests/present_sim_globe_project_test.c src/sim/world_nav/present_sim_globe_project.c
        src/sim/world_nav/present_sim_globe_mapping.c
        src/sim/world_nav/sim_world_navigation_globe.c)
    target_link_libraries(actraiser_present_sim_globe_project_test PRIVATE
        actraiser_scene_math_test_support
        actraiser_town_model_test_support)
    target_include_directories(actraiser_present_sim_globe_project_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_present_sim_globe_project_test PRIVATE actraiser_math)
    add_test(NAME actraiser_present_sim_globe_project COMMAND actraiser_present_sim_globe_project_test)

    add_executable(actraiser_present_sim3d_project_test
        tests/present_sim3d_project_test.c src/sim/sim3d/present_sim3d_project.c
        src/sim/sim3d/present_sim3d_geometry.c src/sim/world_nav/present_sim_globe_project.c
        src/sim/world_nav/present_sim_globe_mapping.c
        src/sim/sim_render_visibility.c src/sim/sim_world_map.c
        src/sim/world_nav/sim_world_navigation_globe.c src/sim/world_nav/sim_world_navigation_terrain.c)
    target_link_libraries(actraiser_present_sim3d_project_test PRIVATE
        actraiser_render_test_support
        actraiser_scene_math_test_support
        actraiser_town_model_test_support)
    target_include_directories(actraiser_present_sim3d_project_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(actraiser_present_sim3d_project_test PRIVATE AR_SIM3D_TERRAIN_ELEVATION=1)
    target_link_libraries(actraiser_present_sim3d_project_test PRIVATE actraiser_math)
    add_test(NAME actraiser_present_sim3d_project COMMAND actraiser_present_sim3d_project_test)
    target_include_directories(actraiser_present_world_nav_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_present_world_nav_test PRIVATE
        SDL3::SDL3
        actraiser_math
    )
    target_compile_definitions(actraiser_present_world_nav_test PRIVATE
        AR_WORLD_NAV_CACHE_TESTING=1
        AR_SIM3D_TERRAIN_ELEVATION=${AR_SIM3D_TERRAIN_ELEVATION_VALUE})
    add_test(NAME actraiser_present_world_nav
        COMMAND actraiser_present_world_nav_test)
    set_tests_properties(actraiser_present_world_nav PROPERTIES
        ENVIRONMENT "AR_SIM3D_WORLD_GPU_MODELS=0")
    add_test(NAME actraiser_present_world_nav_profiled
        COMMAND actraiser_present_world_nav_test)
    set_tests_properties(actraiser_present_world_nav_profiled PROPERTIES
        ENVIRONMENT "AR_SIM3D_PERF=1")
    add_test(NAME actraiser_present_world_nav_radial_fallback
        COMMAND actraiser_present_world_nav_test)
    set_tests_properties(actraiser_present_world_nav_radial_fallback PROPERTIES
        ENVIRONMENT "AR_SIM3D_WORLD_GPU_MODELS=1")

    # Full presenter + production shaders/depth, without a live game/runner.
    # Synthetic data is portable; an optional local ROM/WRAM pair also permits
    # frozen populated-town orbital captures without modifying any save.
    # SIM snapshots additionally validate continuous-globe town presentation
    # with shared model/mountain/cloud rendering and frozen captures.
    add_executable(actraiser_present_world_nav_gpu_test
        tests/present_world_nav_gpu_test.c ${AR_WORLD_NAV_TEST_SOURCES}
        src/sim/sim3d/present_sim3d_geometry.c
        src/sim/sim3d/present_sim3d_backdrop.c
        src/sim/sim3d/sim_backdrop_render.c
        src/sim/world_nav/present_sim_globe_mountains.c
        src/sim/world_nav/present_sim_globe_terrain.c
        src/sim/world_nav/present_sim_globe_water.c
        src/sim/world_nav/present_sim_globe_project.c
        src/app/session_fatal.c
        src/sim/sim_world_map_compose.c
        src/sim/sim3d/present_sim3d_terrain.c
        src/sim/sim3d/present_sim3d_clouds.c
        src/sim/voxels/sim_background_voxel_lod.c
        src/sim/voxels/sim_background_voxel_renderer.c
        src/render/upload_rect_run.c
        src/sim/voxels/sim_background_voxel_terrain_depth.c
        src/sim/mountains/sim_background_mountain_render.c
        src/platform/sdl/sim_cloud_effect_backend_sdl.c
        src/render/gpu_compile_log.c
        src/platform/sdl/completion_vista_backend_sdl.c
        src/platform/sdl/sim3d_depth_pass_sdl.c
        src/platform/sdl/sim3d_depth_pass_pipelines_sdl.c
        src/platform/sdl/sim3d_depth_pass_meshes_sdl.c)
    target_link_libraries(actraiser_present_world_nav_gpu_test PRIVATE
        actraiser_scene_math_test_support actraiser_town_model_test_support actraiser_ar2_world_test_support)
    target_link_libraries(actraiser_present_world_nav_gpu_test PRIVATE
        actraiser_render_sdl_test_support)
    target_include_directories(actraiser_present_world_nav_gpu_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_present_world_nav_gpu_test PRIVATE
        SDL3::SDL3 actraiser_math)
    target_compile_definitions(actraiser_present_world_nav_gpu_test PRIVATE
        AR_SIM_GLOBE_TESTING=1
        AR_SIM3D_TERRAIN_ELEVATION=${AR_SIM3D_TERRAIN_ELEVATION_VALUE})
    add_test(NAME actraiser_present_world_nav_gpu
        COMMAND actraiser_present_world_nav_gpu_test)
    add_test(NAME actraiser_present_world_nav_ground_atlas_gpu
        COMMAND actraiser_present_world_nav_gpu_test --ground-atlas ${CMAKE_CURRENT_BINARY_DIR})
    add_test(NAME actraiser_death_heim_completion_gpu
        COMMAND actraiser_present_world_nav_gpu_test --death-heim-completion ${CMAKE_CURRENT_BINARY_DIR})
    add_test(NAME actraiser_present_world_nav_lod_gpu
        COMMAND actraiser_present_world_nav_gpu_test --town-lod)
    add_test(NAME actraiser_present_world_nav_resize_gpu
        COMMAND actraiser_present_world_nav_gpu_test --resize-output)
    add_test(NAME actraiser_present_world_nav_resize_visible_gpu
        COMMAND actraiser_present_world_nav_gpu_test --resize-output)
    set_tests_properties(actraiser_present_world_nav_resize_visible_gpu PROPERTIES
        ENVIRONMENT "SDL_AUDIODRIVER=dummy;AR_TEST_VISIBLE_WINDOW=1" SKIP_RETURN_CODE 77)
    set_tests_properties(actraiser_present_world_nav_gpu
        actraiser_present_world_nav_ground_atlas_gpu actraiser_present_world_nav_resize_gpu
        actraiser_present_world_nav_lod_gpu actraiser_death_heim_completion_gpu PROPERTIES
        ENVIRONMENT "SDL_AUDIODRIVER=dummy" SKIP_RETURN_CODE 77)

    add_executable(actraiser_parallel_work_test tests/parallel_work_test.c
        src/platform/sdl/parallel_work_sdl.c
        src/platform/sdl/host_clock_sdl.c)
    target_link_libraries(actraiser_parallel_work_test PRIVATE
        actraiser_performance_test_support)
    target_include_directories(actraiser_parallel_work_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_parallel_work_test PRIVATE SDL3::SDL3)
    add_test(NAME actraiser_parallel_work COMMAND actraiser_parallel_work_test)

    add_executable(actraiser_frame_producer_test tests/frame_producer_test.c
        src/platform/sdl/frame_producer_sdl.c)
    target_include_directories(actraiser_frame_producer_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_frame_producer_test PRIVATE SDL3::SDL3)
    add_test(NAME actraiser_frame_producer COMMAND actraiser_frame_producer_test)

    add_executable(actraiser_gpu_prototype_policy_test tests/gpu_prototype_policy_test.c)
    target_include_directories(actraiser_gpu_prototype_policy_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_gpu_prototype_policy_test PRIVATE SDL3::SDL3)
    add_test(NAME actraiser_gpu_prototype_policy COMMAND actraiser_gpu_prototype_policy_test)

    add_executable(actraiser_gamepad_poll_test tests/gamepad_poll_test.c
        src/platform/sdl/gamepad_poll_sdl.c)
    target_include_directories(actraiser_gamepad_poll_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_gamepad_poll_test PRIVATE SDL3::SDL3)
    add_test(NAME actraiser_gamepad_poll COMMAND actraiser_gamepad_poll_test)

    add_executable(actraiser_frame_queue_test tests/frame_queue_test.c
        src/host/frame_queue.c src/platform/sdl/frame_producer_sdl.c
        src/diorama/diorama_trunk_guard.c src/diorama/diorama_trunk_guard_layout.c
        src/action/action_voxel.c src/diorama/diorama_capture_blend.c)
    target_include_directories(actraiser_frame_queue_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_frame_queue_test PRIVATE snesrecomp::sdk SDL3::SDL3)
    add_test(NAME actraiser_frame_queue COMMAND actraiser_frame_queue_test)

    add_executable(actraiser_frame_playout_test tests/frame_playout_test.c)
    target_include_directories(actraiser_frame_playout_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_frame_playout_test PRIVATE actraiser_math)
    add_test(NAME actraiser_frame_playout COMMAND actraiser_frame_playout_test)

    add_executable(actraiser_frame_pipeline_test tests/frame_pipeline_test.c
        src/host/frame_queue.c src/platform/sdl/frame_producer_sdl.c
        src/diorama/diorama_trunk_guard_layout.c
        src/action/action_voxel.c src/diorama/diorama_capture_blend.c)
    target_include_directories(actraiser_frame_pipeline_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_frame_pipeline_test PRIVATE snesrecomp::sdk SDL3::SDL3)
    add_test(NAME actraiser_frame_pipeline COMMAND actraiser_frame_pipeline_test)

    add_executable(actraiser_performance_metrics_test
        tests/performance_metrics_test.c
        src/app/performance_overlay.c)
    target_link_libraries(actraiser_performance_metrics_test PRIVATE
        actraiser_performance_test_support
        actraiser_render_test_support)
    target_include_directories(actraiser_performance_metrics_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_performance_metrics_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_performance_metrics COMMAND actraiser_performance_metrics_test)

    add_executable(actraiser_present_sim_sun_test
        tests/present_sim_sun_test.c src/sim/sim3d/present_sim_sun.c)
    target_include_directories(actraiser_present_sim_sun_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_present_sim_sun_test PRIVATE actraiser_math)
    add_test(NAME actraiser_present_sim_sun COMMAND actraiser_present_sim_sun_test)

    add_executable(actraiser_present_sim3d_clouds_test
        tests/present_sim3d_clouds_test.c src/sim/sim3d/present_sim3d_clouds.c src/render/cloud_material.c
        src/sim/sim3d/present_sim3d_environment.c
        src/sim/world_nav/sim_world_navigation_globe.c)
    target_link_libraries(actraiser_present_sim3d_clouds_test PRIVATE
        actraiser_scene_math_test_support)
    target_include_directories(actraiser_present_sim3d_clouds_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_present_sim3d_clouds_test PRIVATE actraiser_math)
    add_test(NAME actraiser_present_sim3d_clouds COMMAND actraiser_present_sim3d_clouds_test)

    add_executable(actraiser_present_sim3d_underlay_test
        tests/present_sim3d_underlay_test.c src/sim/sim3d/present_sim3d_underlay.c)
    target_include_directories(actraiser_present_sim3d_underlay_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_present_sim3d_underlay COMMAND actraiser_present_sim3d_underlay_test)

    add_executable(actraiser_sim_world_navigation_globe_test
        tests/sim_world_navigation_globe_test.c
        src/sim/world_nav/sim_world_navigation_globe.c)
    target_include_directories(actraiser_sim_world_navigation_globe_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_sim_world_navigation_globe_test PRIVATE actraiser_math)
    add_test(NAME actraiser_sim_world_navigation_globe
        COMMAND actraiser_sim_world_navigation_globe_test)

    add_executable(actraiser_sim_completion_cherubs_test
        tests/sim_completion_cherubs_test.c
        src/sim/world_nav/sim_completion_cherubs.c)
    target_include_directories(actraiser_sim_completion_cherubs_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_sim_completion_cherubs
        COMMAND actraiser_sim_completion_cherubs_test)

    add_executable(actraiser_sim_world_navigation_terrain_test
        tests/sim_world_navigation_terrain_test.c
        src/sim/sim_world_map.c
        src/sim/world_nav/sim_world_navigation_terrain.c
        src/sim/world_nav/sim_world_navigation_cliffs.c
    )
    target_link_libraries(actraiser_sim_world_navigation_terrain_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_world_navigation_terrain_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_sim_world_navigation_terrain_test PRIVATE
        actraiser_math)
    add_test(NAME actraiser_sim_world_navigation_terrain
        COMMAND actraiser_sim_world_navigation_terrain_test)

    add_executable(actraiser_sim_world_navigation_art_test
        tests/sim_world_navigation_art_test.c
        src/sim/world_nav/sim_world_navigation_art.c
        src/sim/world_nav/sim_world_navigation_towns.c
        src/sim/sim_world_map.c
        src/sim/town/sim_town_ground_art.c
    )
    target_link_libraries(actraiser_sim_world_navigation_art_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_world_navigation_art_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    target_link_libraries(actraiser_sim_world_navigation_art_test PRIVATE
        actraiser_math
    )
    add_test(NAME actraiser_sim_world_navigation_art
        COMMAND actraiser_sim_world_navigation_art_test)

    add_executable(actraiser_sim_town_ground_art_test
        tests/sim_town_ground_art_test.c
        src/sim/town/sim_town_ground_art.c)
    target_link_libraries(actraiser_sim_town_ground_art_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_town_ground_art_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_sim_town_ground_art
        COMMAND actraiser_sim_town_ground_art_test)

    add_executable(actraiser_render_sdl_state_test
        tests/render_sdl_state_test.c
        src/render/render_output.c
        src/render/presentation_layout.c
    )
    target_link_libraries(actraiser_render_sdl_state_test PRIVATE
        actraiser_render_sdl_test_support)
    target_include_directories(actraiser_render_sdl_state_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    target_link_libraries(actraiser_render_sdl_state_test PRIVATE
        SDL3::SDL3
        actraiser_math
    )
    add_test(NAME actraiser_render_sdl_state
        COMMAND actraiser_render_sdl_state_test)

    add_executable(actraiser_render_sdl_upload_test tests/render_sdl_upload_test.c)
    target_link_libraries(actraiser_render_sdl_upload_test PRIVATE
        actraiser_render_sdl_test_support SDL3::SDL3 actraiser_math)
    target_include_directories(actraiser_render_sdl_upload_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_render_sdl_upload COMMAND actraiser_render_sdl_upload_test)
    set_tests_properties(actraiser_render_sdl_upload PROPERTIES SKIP_RETURN_CODE 77)

    add_executable(actraiser_render_sdl_preparation_test tests/render_sdl_preparation_test.c)
    target_link_libraries(actraiser_render_sdl_preparation_test PRIVATE
        actraiser_render_sdl_test_support SDL3::SDL3 actraiser_math)
    target_include_directories(actraiser_render_sdl_preparation_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_render_sdl_preparation COMMAND actraiser_render_sdl_preparation_test)
    set_tests_properties(actraiser_render_sdl_preparation PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)

    add_executable(actraiser_metal_drawable_policy_test tests/metal_drawable_policy_test.c)
    target_link_libraries(actraiser_metal_drawable_policy_test PRIVATE actraiser_render_sdl_test_support)
    add_test(NAME actraiser_metal_drawable_policy COMMAND actraiser_metal_drawable_policy_test)
    set_tests_properties(actraiser_metal_drawable_policy PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)

    add_executable(actraiser_render_sdl_present_test
        tests/render_sdl_present_test.c src/platform/sdl/host_clock_sdl.c
        src/platform/sdl/metal_drawable_sdl.c
        src/platform/sdl/smaa_sdl.c
        src/render/gpu_compile_log.c)
    target_link_libraries(actraiser_render_sdl_present_test PRIVATE
        actraiser_performance_test_support
        actraiser_render_test_support)
    target_include_directories(actraiser_render_sdl_present_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_render_sdl_present_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_render_sdl_present COMMAND actraiser_render_sdl_present_test)

    add_executable(actraiser_render_upload_metrics_test
        tests/render_upload_metrics_test.c
        src/present/presentation_upload_mirror.c
        src/sim/sim3d/sim3d_performance.c src/diorama/diorama_performance.c)
    target_link_libraries(actraiser_render_upload_metrics_test PRIVATE
        actraiser_render_sdl_test_support)
    target_include_directories(actraiser_render_upload_metrics_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_render_upload_metrics_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_render_upload_metrics COMMAND actraiser_render_upload_metrics_test)

    add_executable(actraiser_diagnostic_writer_test
        tests/diagnostic_writer_test.c src/platform/sdl/diagnostic_writer_sdl.c
        src/app/frame_trace.c src/host/atomic_replace.c)
    target_include_directories(actraiser_diagnostic_writer_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_diagnostic_writer_test PRIVATE SDL3::SDL3)
    add_test(NAME actraiser_diagnostic_writer COMMAND ${CMAKE_COMMAND}
        -DTEST_EXECUTABLE=$<TARGET_FILE:actraiser_diagnostic_writer_test>
        -DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/diagnostic-writer-fixture
        -P ${CMAKE_SOURCE_DIR}/tests/native_temp_fixture.cmake)
    set_tests_properties(actraiser_diagnostic_writer PROPERTIES TIMEOUT 10)

    add_executable(actraiser_run_retention_test
        tests/run_retention_test.c src/app/run_retention.c)
    target_include_directories(actraiser_run_retention_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_run_retention_test PRIVATE SDL3::SDL3)
    add_test(NAME actraiser_run_retention COMMAND ${CMAKE_COMMAND}
        -DTEST_EXECUTABLE=$<TARGET_FILE:actraiser_run_retention_test>
        -DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/retention-fixture
        -P ${CMAKE_SOURCE_DIR}/tests/native_temp_fixture.cmake)

    add_executable(actraiser_gpu_texture_upload_layout_test tests/gpu_texture_upload_layout_test.c)
    target_include_directories(actraiser_gpu_texture_upload_layout_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_gpu_texture_upload_layout COMMAND actraiser_gpu_texture_upload_layout_test)

    add_executable(actraiser_present_sim3d_canvas_test
        tests/present_sim3d_canvas_test.c src/sim/sim3d/present_sim3d_canvas.c
        src/render/upload_rect_run.c)
    target_link_libraries(actraiser_present_sim3d_canvas_test PRIVATE
        actraiser_render_test_support)
    target_include_directories(actraiser_present_sim3d_canvas_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_present_sim3d_canvas_test PRIVATE actraiser_math)
    add_test(NAME actraiser_present_sim3d_canvas COMMAND actraiser_present_sim3d_canvas_test)

    add_executable(actraiser_camera_orbit_test
        tests/camera_orbit_test.c
        src/render/camera_orbit.c
    )
    target_include_directories(actraiser_camera_orbit_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    target_link_libraries(actraiser_camera_orbit_test PRIVATE actraiser_math)
    add_test(NAME actraiser_camera_orbit COMMAND actraiser_camera_orbit_test)

    add_executable(actraiser_sim_frame_capture_test
        tests/sim_frame_capture_test.c src/sim/sim_frame_capture.c)
    target_include_directories(actraiser_sim_frame_capture_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_sim_frame_capture COMMAND actraiser_sim_frame_capture_test)

    add_executable(actraiser_sim3d_camera_test
        tests/sim3d_camera_test.c src/sim/sim3d/sim3d_camera.c
        src/sim/sim3d/sim3d_camera_motion.c
        src/render/camera_orbit.c)
    target_link_libraries(actraiser_sim3d_camera_test PRIVATE
        actraiser_scene_math_test_support)
    target_include_directories(actraiser_sim3d_camera_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_sim3d_camera_test PRIVATE actraiser_math)
    add_test(NAME actraiser_sim3d_camera COMMAND actraiser_sim3d_camera_test)

    add_executable(actraiser_sim3d_camera_motion_test
        tests/sim3d_camera_motion_test.c src/sim/sim3d/sim3d_camera_motion.c)
    target_include_directories(actraiser_sim3d_camera_motion_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_sim3d_camera_motion_test PRIVATE actraiser_math)
    add_test(NAME actraiser_sim3d_camera_motion COMMAND actraiser_sim3d_camera_motion_test)

    add_executable(actraiser_sim_town_canvas_test
        tests/sim_town_canvas_test.c
    )
    target_link_libraries(actraiser_sim_town_canvas_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_town_canvas_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_sim_town_canvas
        COMMAND actraiser_sim_town_canvas_test)

    add_executable(actraiser_sim_town_terrain_test
        tests/sim_town_terrain_test.c
    )
    target_link_libraries(actraiser_sim_town_terrain_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_town_terrain_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    target_link_libraries(actraiser_sim_town_terrain_test PRIVATE
        actraiser_math)
    add_test(NAME actraiser_sim_town_terrain
        COMMAND actraiser_sim_town_terrain_test)

    add_executable(actraiser_sim_backdrop_render_test
        tests/sim_backdrop_render_test.c
        src/sim/sim3d/sim_backdrop_render.c
    )
    target_link_libraries(actraiser_sim_backdrop_render_test PRIVATE
        actraiser_scene_math_test_support)
    target_include_directories(actraiser_sim_backdrop_render_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    target_link_libraries(actraiser_sim_backdrop_render_test PRIVATE
        actraiser_math)
    add_test(NAME actraiser_sim_backdrop_render
        COMMAND actraiser_sim_backdrop_render_test)

    add_executable(actraiser_sim_background_voxels_test
        tests/sim_background_voxels_test.c
    )
    target_link_libraries(actraiser_sim_background_voxels_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_background_voxels_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_sim_background_voxels_test PRIVATE
        actraiser_math)
    add_test(NAME actraiser_sim_background_voxels
        COMMAND actraiser_sim_background_voxels_test)
    add_test(NAME actraiser_sim_background_voxels_reverse_rows
        COMMAND actraiser_sim_background_voxels_test --dispatch-rows)

    # Exercise every pixel-publication fixture with real host helpers too;
    # the normal classification test and domain module stay platform-free.
    add_executable(actraiser_sim_background_parallel_test
        tests/sim_background_voxels_test.c
        src/platform/sdl/parallel_work_sdl.c
        src/platform/sdl/host_clock_sdl.c)
    target_link_libraries(actraiser_sim_background_parallel_test PRIVATE
        actraiser_performance_test_support
        actraiser_town_model_test_support)
    target_compile_definitions(actraiser_sim_background_parallel_test PRIVATE
        AR_TEST_THREADED_ROWS=1)
    target_include_directories(actraiser_sim_background_parallel_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_sim_background_parallel_test PRIVATE
        SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_sim_background_parallel
        COMMAND actraiser_sim_background_parallel_test --dispatch-rows)

    add_executable(actraiser_sim_background_voxel_landmarks_test
        tests/sim_background_voxel_landmarks_test.c
    )
    target_link_libraries(actraiser_sim_background_voxel_landmarks_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(
        actraiser_sim_background_voxel_landmarks_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_sim_background_voxel_landmarks
        COMMAND actraiser_sim_background_voxel_landmarks_test)

    add_executable(actraiser_sim_background_mountains_test
        tests/sim_background_mountains_test.c
        src/sim/mountains/sim_background_mountain_objects.c
    )
    target_link_libraries(actraiser_sim_background_mountains_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_background_mountains_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_sim_background_mountains
        COMMAND actraiser_sim_background_mountains_test)

    add_executable(actraiser_sim_background_mountain_relief_test
        tests/sim_background_mountain_relief_test.c
    )
    target_link_libraries(actraiser_sim_background_mountain_relief_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(
        actraiser_sim_background_mountain_relief_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_sim_background_mountain_relief
        COMMAND actraiser_sim_background_mountain_relief_test)

    add_executable(actraiser_sim_world_navigation_materials_test
        tests/sim_world_navigation_materials_test.c
        src/sim/world_nav/sim_world_navigation_towns.c
        src/sim/world_nav/sim_world_navigation_terrain.c
        src/sim/world_nav/sim_world_navigation_clouds.c
        src/sim/world_nav/sim_world_navigation_sky_clouds.c
        src/render/cloud_material.c
        src/sim/world_nav/sim_world_navigation_globe.c
        src/sim/world_nav/sim_world_navigation_mountains.c
        src/sim/world_nav/sim_world_navigation_mountain_transition.c
        src/sim/mountains/sim_background_mountain_mesh.c
        src/sim/mountains/sim_background_mountain_objects.c
        src/sim/town/sim_town_ground_art.c
        src/sim/sim_world_map.c
    )
    target_link_libraries(actraiser_sim_world_navigation_materials_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_world_navigation_materials_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_sim_world_navigation_materials_test PRIVATE actraiser_math)
    add_test(NAME actraiser_sim_world_navigation_materials
        COMMAND actraiser_sim_world_navigation_materials_test)

    add_executable(actraiser_sim_background_voxel_models_test
        tests/sim_background_voxel_models_test.c
    )
    target_link_libraries(actraiser_sim_background_voxel_models_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_background_voxel_models_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_sim_background_voxel_models_test PRIVATE actraiser_math)
    add_test(NAME actraiser_sim_background_voxel_models
        COMMAND actraiser_sim_background_voxel_models_test)

    add_executable(actraiser_sim_background_voxel_biome_test
        tests/sim_background_voxel_biome_test.c
        src/sim/voxels/sim_background_voxel_biome.c
    )
    target_include_directories(actraiser_sim_background_voxel_biome_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_sim_background_voxel_biome_test PRIVATE
        actraiser_math)
    add_test(NAME actraiser_sim_background_voxel_biome
        COMMAND actraiser_sim_background_voxel_biome_test)

    add_executable(actraiser_sim_background_voxel_model_cache_test
        tests/sim_background_voxel_model_cache_test.c
        src/sim/voxels/sim_background_voxel_model_cache.c
        src/sim/voxels/sim_background_voxel_lighting.c
        src/sim/voxels/sim_background_voxel_surface.c
        src/sim/voxels/sim_background_voxel_biome.c
    )
    target_link_libraries(actraiser_sim_background_voxel_model_cache_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_background_voxel_model_cache_test
        PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_sim_background_voxel_model_cache_test PRIVATE actraiser_math)
    add_test(NAME actraiser_sim_background_voxel_model_cache
        COMMAND actraiser_sim_background_voxel_model_cache_test)

    add_executable(actraiser_sim_background_voxel_model_cache_storage_test
        tests/sim_background_voxel_model_cache_storage_test.c
        src/sim/voxels/sim_background_voxel_lighting.c
        src/sim/voxels/sim_background_voxel_surface.c
        src/sim/voxels/sim_background_voxel_biome.c)
    target_link_libraries(actraiser_sim_background_voxel_model_cache_storage_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_background_voxel_model_cache_storage_test
        PRIVATE ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_sim_background_voxel_model_cache_storage_test PRIVATE actraiser_math)
    add_test(NAME actraiser_sim_background_voxel_model_cache_storage
        COMMAND actraiser_sim_background_voxel_model_cache_storage_test)

    add_executable(actraiser_sim_background_voxel_lod_test
        tests/sim_background_voxel_lod_test.c
        src/sim/voxels/sim_background_voxel_lod.c
    )
    target_include_directories(actraiser_sim_background_voxel_lod_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_sim_background_voxel_lod
        COMMAND actraiser_sim_background_voxel_lod_test)

    add_executable(actraiser_sim_background_voxel_preset_test
        tests/sim_background_voxel_preset_test.c
        src/sim/voxels/sim_background_voxel_preset.c
    )
    target_include_directories(actraiser_sim_background_voxel_preset_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_sim_background_voxel_preset
        COMMAND actraiser_sim_background_voxel_preset_test)

    add_executable(actraiser_sim_background_voxel_palette_test
        tests/sim_background_voxel_palette_test.c
        src/sim/voxels/sim_background_voxel_palette.c
    )
    target_link_libraries(actraiser_sim_background_voxel_palette_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_background_voxel_palette_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_sim_background_voxel_palette
        COMMAND actraiser_sim_background_voxel_palette_test)

    add_executable(actraiser_sim_background_voxel_lighting_test
        tests/sim_background_voxel_lighting_test.c
        src/sim/voxels/sim_background_voxel_lighting.c
        src/sim/voxels/sim_background_voxel_surface.c
    )
    target_include_directories(actraiser_sim_background_voxel_lighting_test
        PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_sim_background_voxel_lighting_test PRIVATE
        actraiser_math actraiser_town_model_test_support)
    add_test(NAME actraiser_sim_background_voxel_lighting
        COMMAND actraiser_sim_background_voxel_lighting_test)

    add_executable(actraiser_sim_background_voxel_proportions_test
        tests/sim_background_voxel_proportions_test.c
        src/sim/voxels/sim_background_voxel_proportions.c
    )
    target_link_libraries(actraiser_sim_background_voxel_proportions_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_background_voxel_proportions_test
        PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_sim_background_voxel_proportions_test PRIVATE actraiser_math)
    add_test(NAME actraiser_sim_background_voxel_proportions
        COMMAND actraiser_sim_background_voxel_proportions_test)

    add_executable(actraiser_sim_background_voxel_region_test
        tests/sim_background_voxel_region_test.c
    )
    target_link_libraries(actraiser_sim_background_voxel_region_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_background_voxel_region_test
        PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_sim_background_voxel_region
        COMMAND actraiser_sim_background_voxel_region_test)

    add_executable(actraiser_sim_world_map_test
        tests/sim_world_map_test.c
        src/sim/sim_world_map.c
        src/sim/sim_world_map_compose.c
    )
    target_include_directories(actraiser_sim_world_map_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_sim_world_map COMMAND actraiser_sim_world_map_test)

    add_executable(actraiser_game_test
        tests/actraiser_game_test.c
    )
    target_include_directories(actraiser_game_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_game COMMAND actraiser_game_test)

    add_executable(actraiser_action_effect_capture_test
        tests/action_effect_capture_test.c
        src/action/action_effect_capture.c src/action/action_effect_clock.c
        src/action/action_trunk_life.c src/action/action_field_motion.c src/action/action_woodland.c
        src/diorama/diorama_layer_order.c)
    target_include_directories(actraiser_action_effect_capture_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_effect_capture_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_effect_capture COMMAND actraiser_action_effect_capture_test)

    add_executable(actraiser_action_trunk_test tests/action_trunk_test.c src/action/action_trunk_life.c)
    target_include_directories(actraiser_action_trunk_test PRIVATE src)
    target_link_libraries(actraiser_action_trunk_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_trunk COMMAND actraiser_action_trunk_test)

    add_executable(actraiser_action_effect_recipes_test
        tests/action_effect_recipes_test.c src/action/action_effect_recipes.c src/action/action_ray_field.c src/action/action_atmosphere_field.c src/action/action_atmosphere_field_capture.c src/action/action_moon_field_capture.c
        src/action/action_moon_field.c
        src/action/action_castle_field.c
        src/action/action_glow_field.c
        src/action/action_arc_field.c
        src/action/action_surface_field.c
        src/action/action_map_effect_scene.c
        src/action/action_projectile_field.c
        src/action/action_actor_effects.c
        src/action/action_glow_field_capture.c
        src/action/action_marsh_field.c
        src/action/action_castle_field_capture.c
        src/action/action_marsh_field_capture.c
        src/action/action_water_field.c src/action/action_water_field_capture.c src/action/action_ray_field_capture.c src/action/action_effect_members.c src/action/action_scenery_occlusion.c
        src/action/action_floor_support.c src/action/action_bg_world.c)
    target_include_directories(actraiser_action_effect_recipes_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_action_effect_recipes_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_effect_recipes COMMAND actraiser_action_effect_recipes_test
        ${CMAKE_SOURCE_DIR}/action-effects.ini)

    add_executable(actraiser_action_effects_test
        tests/action_effects_test.c
        src/action/action_effect_clock.c
        src/action/action_effects.c
        src/action/action_environment_scene.c
        src/action/action_map_effect_scene.c
        src/action/action_ray_field.c src/action/action_atmosphere_field.c src/action/action_atmosphere_field_capture.c src/action/action_moon_field_capture.c
        src/action/action_moon_field.c
        src/action/action_castle_field.c
        src/action/action_glow_field.c
        src/action/action_arc_field.c
        src/action/action_surface_field.c

        src/action/action_projectile_field.c
        src/action/action_actor_effects.c
        src/action/action_glow_field_capture.c
        src/action/action_marsh_field.c
        src/action/action_castle_field_capture.c
        src/action/action_marsh_field_capture.c
        src/action/action_water_field.c src/action/action_water_field_capture.c
        src/action/action_ray_field_capture.c
        src/action/action_forest_effect_capture.c
        src/action/action_cave_effect_capture.c
        src/action/action_floor_support.c
        src/action/action_bloodpool_effect_capture.c
        src/action/action_landing_dust.c
        src/action/action_bg_world.c
    )
    target_include_directories(actraiser_action_effects_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/action
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_action_effects COMMAND actraiser_action_effects_test)

    add_executable(actraiser_action_camera_bounds_test
        tests/action_camera_bounds_test.c
        src/action/action_camera_bounds.c
    )
    target_include_directories(actraiser_action_camera_bounds_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/action
    )
    add_test(NAME actraiser_action_camera_bounds
        COMMAND actraiser_action_camera_bounds_test)

    add_executable(actraiser_aspect_ratio_test
        tests/aspect_ratio_test.c
        src/present/display_geometry.c
        src/render/presentation_layout.c
        src/action/action_camera_bounds.c
    )
    target_include_directories(actraiser_aspect_ratio_test PRIVATE src)
    add_test(NAME actraiser_aspect_ratio COMMAND actraiser_aspect_ratio_test)

    # SPEC-bg-hle BH2: the action-stage WRAM world decoder is a pure source
    # provider. This target pins page addressing, metatile expansion, finite
    # bounds, atomic publication, and exact-byte cache invalidation without a
    # ROM, generated banks, or the PPU.
    add_executable(actraiser_action_bg_world_test
        tests/action_bg_world_test.c
        src/action/action_bg_world.c
    )
    target_include_directories(actraiser_action_bg_world_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/action
    )
    add_test(NAME actraiser_action_bg_world
        COMMAND actraiser_action_bg_world_test)

    # CPU contracts for the shared $02:B90D/$02:B95A action metatile strip
    # HLE, including their distinct geometry and stack/register/flag effects.
    add_executable(actraiser_action_metatile_hle_test
        tests/actraiser_action_metatile_hle_test.c
        src/actraiser/actraiser_action_metatile.c
        src/actraiser/cpu_65816_math.c
    )
    target_link_libraries(actraiser_action_metatile_hle_test PRIVATE
        actraiser_cpu_hle_test_support)
    target_include_directories(actraiser_action_metatile_hle_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/action
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_action_metatile_hle
        COMMAND actraiser_action_metatile_hle_test)

    # CPU and guarded-native-fallback contracts for action-only command-5/4
    # background staging. Synthetic compressed assets pin script traversal,
    # LoROM conversion, WRAM outputs, byte order, scratch, registers and RTS.
    add_executable(actraiser_action_room_loader_hle_test
        tests/actraiser_action_room_loader_hle_test.c
        src/actraiser/actraiser_lzss.c
        src/actraiser/actraiser_action_room_loader.c
    )
    target_link_libraries(actraiser_action_room_loader_hle_test PRIVATE
        actraiser_rom_decode_test_support)
    target_link_libraries(actraiser_action_room_loader_hle_test PRIVATE
        actraiser_cpu_hle_test_support)
    target_include_directories(actraiser_action_room_loader_hle_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/actraiser
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_action_room_loader_hle
        COMMAND actraiser_action_room_loader_hle_test)

    # CPU, PPU-port, workspace and guarded-native-fallback contracts for the
    # action-only command-7/6 character and palette staging handlers.
    add_executable(actraiser_action_room_graphics_hle_test
        tests/actraiser_action_room_graphics_hle_test.c
        src/actraiser/actraiser_lzss.c
        src/actraiser/actraiser_action_room_graphics.c
        src/actraiser/regional/actraiser_actor_art.c
        src/actraiser/regional/actraiser_regional_media.c
        ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c)
    target_link_libraries(actraiser_action_room_graphics_hle_test PRIVATE
        actraiser_rom_decode_test_support)
    target_link_libraries(actraiser_action_room_graphics_hle_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_action_room_graphics_hle_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/actraiser
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_action_room_graphics_hle
        COMMAND actraiser_action_room_graphics_hle_test)

    # CPU, PPU-port, direct-page and guarded-native-fallback contracts for
    # the action-only command-3 28-byte video-profile applicator.
    add_executable(actraiser_action_video_config_hle_test
        tests/actraiser_action_video_config_hle_test.c
        src/actraiser/actraiser_action_video_config.c
    )
    target_link_libraries(actraiser_action_video_config_hle_test PRIVATE
        actraiser_cpu_hle_test_support)
    target_include_directories(actraiser_action_video_config_hle_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/actraiser
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_action_video_config_hle
        COMMAND actraiser_action_video_config_hle_test)

    # CPU contracts for the shared per-town/global lair-bit resolver family,
    # its six operations, stack writes, registers, and final flags.
    add_executable(actraiser_town_lair_bits_hle_test
        tests/actraiser_town_lair_bits_hle_test.c
        src/actraiser/actraiser_town_lair_bits.c
        src/actraiser/cpu_65816_math.c
    )
    target_link_libraries(actraiser_town_lair_bits_hle_test PRIVATE
        actraiser_cpu_hle_test_support)
    target_include_directories(actraiser_town_lair_bits_hle_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_town_lair_bits_hle
        COMMAND actraiser_town_lair_bits_hle_test)

    # Exact-state regression for the retail Aitos forced-event latch collision.
    # Near misses must remain byte-for-byte untouched.
    add_executable(actraiser_event_bugfixes_test
        tests/actraiser_event_bugfixes_test.c
        src/actraiser/actraiser_event_bugfixes.c
    )
    target_include_directories(actraiser_event_bugfixes_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_event_bugfixes
        COMMAND actraiser_event_bugfixes_test)

    add_executable(actraiser_action_bg_plan_test
        tests/action_bg_plan_test.c
        src/action/action_bg_plan.c
    )
    target_include_directories(actraiser_action_bg_plan_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/action
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_action_bg_plan
        COMMAND actraiser_action_bg_plan_test)

    add_executable(actraiser_action_bg_tuner_test
        tests/action_bg_tuner_test.c
        src/action/action_bg_plan.c
        src/action/action_bg_tuner.c
    )
    target_include_directories(actraiser_action_bg_tuner_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/action
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_action_bg_tuner
        COMMAND actraiser_action_bg_tuner_test)

    add_executable(actraiser_action_voxel_test tests/action_voxel_test.c
        src/action/action_trunk.c src/action/action_voxel.c src/action/action_voxel_build.c
        src/diorama/diorama_trunk_guard.c src/diorama/diorama_trunk_guard_layout.c
        src/action/action_scene_snapshot.c src/action/action_room_scene.c
        src/diorama/diorama_capture_blend.c src/diorama/diorama_layer_order.c)
    target_include_directories(actraiser_action_voxel_test PRIVATE src tests ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_voxel_test PRIVATE actraiser_rom_decode_test_support)
    add_test(NAME actraiser_action_voxel COMMAND actraiser_action_voxel_test)

    add_executable(actraiser_action_voxel_native_surface_test
        tests/action_voxel_native_surface_test.c)
    target_include_directories(actraiser_action_voxel_native_surface_test PRIVATE src)
    add_test(NAME actraiser_action_voxel_native_surface
        COMMAND actraiser_action_voxel_native_surface_test)

    # Read-only room-depth diagnostics. Uses the production compiler and INI
    # resolver without SDL, the game, a GPU, or a second material policy.
    add_executable(actraiser_voxel_depth_audit tools/action_editor/voxel_depth_export.c
        src/action/action_voxel.c src/action/action_trunk.c
        src/action/action_scene_snapshot.c src/action/action_room_scene.c
        src/diorama/diorama_capture_blend.c src/diorama/diorama_layer_order.c)
    target_include_directories(actraiser_voxel_depth_audit PRIVATE src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_voxel_depth_audit PRIVATE actraiser_rom_decode_test_support)
    if(Python3_Interpreter_FOUND)
        add_test(NAME actraiser_voxel_surface_audit
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_voxel_surface_audit.py)
        add_test(NAME actraiser_voxel_surface_coverage
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_voxel_surface_coverage.py)
        add_test(NAME actraiser_voxel_visual_plan
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_voxel_visual_plan.py)
        set_tests_properties(actraiser_voxel_visual_plan PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
        set_tests_properties(actraiser_voxel_surface_coverage PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
        set_tests_properties(actraiser_voxel_surface_audit PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
        add_test(NAME actraiser_voxel_depth_audit_adversarial
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_voxel_depth_audit_adversarial.py)
        add_test(NAME actraiser_voxel_depth_audit_native
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_voxel_depth_audit_native.py)
        set_tests_properties(actraiser_voxel_depth_audit_adversarial actraiser_voxel_depth_audit_native
            PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
        set_tests_properties(actraiser_voxel_depth_audit_native PROPERTIES
            ENVIRONMENT "AR_VOXEL_DEPTH_BINARY=$<TARGET_FILE:actraiser_voxel_depth_audit>")
    endif()

    add_executable(actraiser_action_voxel_split_test tests/action_voxel_split_test.c
        src/action/action_voxel.c src/action/action_voxel_build.c
        src/action/action_scene_snapshot.c src/action/action_room_scene.c
        src/diorama/diorama_capture_blend.c src/diorama/diorama_layer_order.c)
    target_include_directories(actraiser_action_voxel_split_test PRIVATE src tests ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_voxel_split_test PRIVATE actraiser_rom_decode_test_support)
    add_test(NAME actraiser_action_voxel_split COMMAND actraiser_action_voxel_split_test)

    add_executable(actraiser_action_voxel_mountain_cloud_test tests/action_voxel_mountain_cloud_test.c
        src/action/action_voxel.c src/action/action_voxel_build.c
        src/action/action_scene_snapshot.c src/action/action_room_scene.c
        src/diorama/diorama_capture_blend.c src/diorama/diorama_layer_order.c)
    target_include_directories(actraiser_action_voxel_mountain_cloud_test PRIVATE src tests ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_voxel_mountain_cloud_test PRIVATE actraiser_rom_decode_test_support)
    add_test(NAME actraiser_action_voxel_mountain_cloud COMMAND actraiser_action_voxel_mountain_cloud_test)

    add_executable(actraiser_diorama_voxel_source_cache_test
        tests/diorama_voxel_source_cache_test.c
        src/action/action_voxel.c src/action/action_voxel_build.c
        src/action/action_room_scene.c
        src/diorama/diorama_capture_blend.c src/diorama/diorama_layer_order.c)
    target_include_directories(actraiser_diorama_voxel_source_cache_test PRIVATE
        src tests ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_diorama_voxel_source_cache_test PRIVATE
        actraiser_rom_decode_test_support)
    add_test(NAME actraiser_diorama_voxel_source_cache
        COMMAND actraiser_diorama_voxel_source_cache_test)

    add_executable(actraiser_action_bg_test
        tests/actraiser_action_bg_test.c
        src/action/action_bg_plan.c
        src/action/action_bg_world.c
        src/action/action_room_scene.c src/action/action_room_terrain.c src/action/action_room_mosaic.c
        src/actraiser/actraiser_action_bg.c
        src/action/action_trunk.c src/action/action_voxel.c src/action/action_voxel_build.c
        src/diorama/diorama_capture_blend.c src/diorama/diorama_layer_order.c)
    target_link_libraries(actraiser_action_bg_test PRIVATE
        actraiser_rom_decode_test_support)
    target_link_libraries(actraiser_action_bg_test PRIVATE actraiser_regional_rules)
    target_include_directories(actraiser_action_bg_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/action
        ${CMAKE_SOURCE_DIR}/src/actraiser
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
        ${SNESRECOMP_RUNNER_PRIVATE_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_action_bg COMMAND actraiser_action_bg_test)
    set(ACTRAISER_TEST_ROM "${PROJECT_SOURCE_DIR}/ar.sfc" CACHE FILEPATH
        "Local US ActRaiser ROM for integration tests")
    if(EXISTS "${ACTRAISER_TEST_ROM}")
        if(ACTRAISER_GO_EXECUTABLE)
            add_test(NAME actraiser_xref_callers
                COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tests/xref_callers_test.py"
                    --rom "${ACTRAISER_TEST_ROM}" --go "${ACTRAISER_GO_EXECUTABLE}")
            set_tests_properties(actraiser_xref_callers PROPERTIES
                ENVIRONMENT "GOCACHE=${CMAKE_BINARY_DIR}/go-cache"
                TIMEOUT 120)
        endif()
        add_test(NAME actraiser_voxel_room_worker
            COMMAND actraiser_action_bg_test "${ACTRAISER_TEST_ROM}" --room-worker)
        add_test(NAME actraiser_voxel_animation_cache
            COMMAND actraiser_action_bg_test "${ACTRAISER_TEST_ROM}" --animation-cache)
        add_test(NAME actraiser_voxel_authored_cache
            COMMAND actraiser_action_bg_test "${ACTRAISER_TEST_ROM}" --voxel-edits)
        add_test(NAME actraiser_voxel_castle_animation
            COMMAND actraiser_action_bg_test "${ACTRAISER_TEST_ROM}" --castle-animation)
    endif()

    if(Python3_Interpreter_FOUND)
        add_test(NAME actraiser_bg_hle_census
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/bg_hle_census_test.py)
        set_tests_properties(actraiser_bg_hle_census PROPERTIES
            ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
    endif()

    add_executable(actraiser_cloud_material_test
        tests/cloud_material_test.c src/render/cloud_material.c)
    target_include_directories(actraiser_cloud_material_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests)
    target_link_libraries(actraiser_cloud_material_test PRIVATE actraiser_math)
    add_test(NAME actraiser_cloud_material COMMAND actraiser_cloud_material_test)

    add_executable(actraiser_action_ground_cover_test
        tests/action_ground_cover_test.c src/action/action_ground_cover.c)
    target_include_directories(actraiser_action_ground_cover_test PRIVATE src tests)
    target_link_libraries(actraiser_action_ground_cover_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_ground_cover COMMAND actraiser_action_ground_cover_test)

    add_executable(actraiser_diorama_ground_cover_test
        tests/diorama_ground_cover_test.c src/action/action_ground_cover.c)
    target_include_directories(actraiser_diorama_ground_cover_test PRIVATE src tests)
    target_link_libraries(actraiser_diorama_ground_cover_test PRIVATE actraiser_math)
    add_test(NAME actraiser_diorama_ground_cover COMMAND actraiser_diorama_ground_cover_test)

    add_executable(actraiser_diorama_owned_heat_test
        tests/diorama_owned_heat_test.c)
    target_include_directories(actraiser_diorama_owned_heat_test PRIVATE src tests
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_diorama_owned_heat_test PRIVATE actraiser_math)
    add_test(NAME actraiser_diorama_owned_heat COMMAND actraiser_diorama_owned_heat_test)

    add_executable(actraiser_diorama_trunk_guard_upload_test
        tests/diorama_trunk_guard_upload_test.c
        src/diorama/diorama_trunk_guard_upload.c src/diorama/diorama_trunk_guard.c src/diorama/diorama_trunk_guard_layout.c
        src/present/presentation_upload_mirror.c src/render/render_device.c)
    target_include_directories(actraiser_diorama_trunk_guard_upload_test PRIVATE src tests)
    target_link_libraries(actraiser_diorama_trunk_guard_upload_test PRIVATE
        actraiser_math actraiser_performance_test_support)
    add_test(NAME actraiser_diorama_trunk_guard_upload COMMAND actraiser_diorama_trunk_guard_upload_test)

    add_executable(actraiser_diorama_voxel_guard_upload_test
        tests/diorama_voxel_guard_upload_test.c
        src/diorama/diorama_voxel_guard_upload.c src/diorama/diorama_trunk_guard_layout.c
        src/present/presentation_upload_mirror.c src/render/render_device.c)
    target_include_directories(actraiser_diorama_voxel_guard_upload_test PRIVATE src tests
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_diorama_voxel_guard_upload_test PRIVATE
        actraiser_math actraiser_performance_test_support)
    add_test(NAME actraiser_diorama_voxel_guard_upload COMMAND actraiser_diorama_voxel_guard_upload_test)

    add_executable(actraiser_diorama_voxel_source_clip_test tests/diorama_voxel_source_clip_test.c)
    target_include_directories(actraiser_diorama_voxel_source_clip_test PRIVATE src tests
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_diorama_voxel_source_clip_test PRIVATE actraiser_math)
    add_test(NAME actraiser_diorama_voxel_source_clip COMMAND actraiser_diorama_voxel_source_clip_test)

    set(AR_ACTION_EFFECT_TEST_SOURCES
        src/action/action_map_effect_scene.c
        src/action/action_effect_render.c
        src/action/action_cave_effect_render.c
        src/action/action_bloodpool_effect_render.c
        src/action/action_bloodpool_detail_render.c
        src/action/action_castle_effect_render.c
        src/action/action_scene_effect_render.c
        src/action/action_authored_effect_render.c
        src/action/action_scenery_shadow.c
        src/action/action_authored_fields.c
        src/action/action_field_motion.c src/action/action_woodland.c
        src/action/action_effect_members.c
        src/action/action_effect_receivers.c
        src/action/action_effect_preview.c
        src/action/action_ray_field.c src/action/action_atmosphere_field.c src/action/action_atmosphere_field_capture.c src/action/action_moon_field_capture.c
        src/action/action_moon_field.c
        src/action/action_castle_field.c
        src/action/action_glow_field.c
        src/action/action_arc_field.c
        src/action/action_surface_field.c

        src/action/action_projectile_field.c
        src/action/action_actor_effects.c
        src/action/action_glow_field_capture.c
        src/action/action_marsh_field.c
        src/action/action_castle_field_capture.c
        src/action/action_marsh_field_capture.c
        src/action/action_water_field.c src/action/action_water_field_capture.c
        src/action/action_ray_field_capture.c
        src/action/action_bg_world.c
        src/action/action_ray_field_render.c
        src/action/action_environment_geometry.c
        src/action/action_effect_masks.c
        src/render/cloud_material.c
        src/action/action_scene_lightning_render.c
        src/action/action_effect_projection.c
        src/diorama/diorama_projection.c
        src/diorama/diorama_depth_shapes.c
        src/render/scene3d_math.c
        src/action/action_floor_support.c
    )
    add_executable(actraiser_action_authored_fields_test
        tests/action_authored_fields_test.c ${AR_ACTION_EFFECT_TEST_SOURCES}
        src/action/action_effect_recipes.c src/action/action_scenery_occlusion.c src/action/action_floor_support.c src/action/action_bg_world.c)
    target_include_directories(actraiser_action_authored_fields_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/src/action ${CMAKE_SOURCE_DIR}/src/diorama ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_authored_fields_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_authored_fields COMMAND actraiser_action_authored_fields_test)

    add_executable(actraiser_action_effect_manifest_test
        tests/action_effect_manifest_test.c ${AR_ACTION_EFFECT_TEST_SOURCES}
        src/action/action_effect_manifest.c src/action/action_effect_recipes.c
        src/action/action_scenery_occlusion.c)
    target_include_directories(actraiser_action_effect_manifest_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_effect_manifest_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_effect_manifest COMMAND actraiser_action_effect_manifest_test
        ${CMAKE_CURRENT_BINARY_DIR}/action-effects-test.ini)

    add_executable(actraiser_action_water_recipe_test
        tests/action_water_recipe_test.c ${AR_ACTION_EFFECT_TEST_SOURCES}
        src/action/action_effect_recipes.c src/action/action_floor_support.c src/action/action_scenery_occlusion.c
        src/action/action_bg_world.c)
    target_include_directories(actraiser_action_water_recipe_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_water_recipe_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_water_recipe COMMAND actraiser_action_water_recipe_test)
    add_test(NAME actraiser_action_water_bundled_recipe COMMAND actraiser_action_water_recipe_test --bundle)
    add_executable(actraiser_action_actor_binding_test
        tests/action_actor_binding_test.c ${AR_ACTION_EFFECT_TEST_SOURCES}
        src/action/action_effect_recipes.c src/action/action_floor_support.c src/action/action_scenery_occlusion.c
        src/action/action_bg_world.c)
    target_include_directories(actraiser_action_actor_binding_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_actor_binding_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_actor_binding COMMAND actraiser_action_actor_binding_test)
    set_tests_properties(actraiser_action_actor_binding PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(actraiser_action_surface_recipe_test
        tests/action_surface_recipe_test.c ${AR_ACTION_EFFECT_TEST_SOURCES}
        src/action/action_effect_recipes.c src/action/action_floor_support.c src/action/action_scenery_occlusion.c
        src/action/action_bg_world.c)
    target_include_directories(actraiser_action_surface_recipe_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_surface_recipe_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_surface_recipe COMMAND actraiser_action_surface_recipe_test)
    set_tests_properties(actraiser_action_surface_recipe PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(actraiser_action_projectile_recipe_test
        tests/action_projectile_recipe_test.c ${AR_ACTION_EFFECT_TEST_SOURCES}
        src/action/action_effect_recipes.c src/action/action_floor_support.c src/action/action_scenery_occlusion.c
        src/action/action_bg_world.c)
    target_include_directories(actraiser_action_projectile_recipe_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_projectile_recipe_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_projectile_recipe COMMAND actraiser_action_projectile_recipe_test)
    set_tests_properties(actraiser_action_projectile_recipe PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(actraiser_action_arc_recipe_test
        tests/action_arc_recipe_test.c ${AR_ACTION_EFFECT_TEST_SOURCES}
        src/action/action_effect_recipes.c src/action/action_floor_support.c src/action/action_scenery_occlusion.c
        src/action/action_bg_world.c)
    target_include_directories(actraiser_action_arc_recipe_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_arc_recipe_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_arc_recipe COMMAND actraiser_action_arc_recipe_test)
    set_tests_properties(actraiser_action_arc_recipe PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(actraiser_action_glow_recipe_test
        tests/action_glow_recipe_test.c ${AR_ACTION_EFFECT_TEST_SOURCES}
        src/action/action_effect_recipes.c src/action/action_floor_support.c src/action/action_scenery_occlusion.c
        src/action/action_bg_world.c)
    target_include_directories(actraiser_action_glow_recipe_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_glow_recipe_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_glow_recipe COMMAND actraiser_action_glow_recipe_test)
    set_tests_properties(actraiser_action_glow_recipe PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(actraiser_action_voxel_recipe_test
        tests/action_castle_recipe_test.c ${AR_ACTION_EFFECT_TEST_SOURCES}
        src/action/action_effect_recipes.c src/action/action_floor_support.c src/action/action_scenery_occlusion.c
        src/action/action_bg_world.c)
    target_include_directories(actraiser_action_voxel_recipe_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_voxel_recipe_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_voxel_recipe COMMAND actraiser_action_voxel_recipe_test)
    set_tests_properties(actraiser_action_voxel_recipe PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

  add_executable(actraiser_action_marsh_recipe_test
        tests/action_marsh_recipe_test.c ${AR_ACTION_EFFECT_TEST_SOURCES}
        src/action/action_effect_recipes.c src/action/action_floor_support.c src/action/action_scenery_occlusion.c
        src/action/action_bg_world.c)
    target_include_directories(actraiser_action_marsh_recipe_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_marsh_recipe_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_marsh_recipe COMMAND actraiser_action_marsh_recipe_test)
    set_tests_properties(actraiser_action_marsh_recipe PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    add_executable(actraiser_action_moon_recipe_test
        tests/action_moon_recipe_test.c ${AR_ACTION_EFFECT_TEST_SOURCES}
        src/action/action_effect_recipes.c src/action/action_floor_support.c src/action/action_scenery_occlusion.c
        src/action/action_bg_world.c)
    target_include_directories(actraiser_action_moon_recipe_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_moon_recipe_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_moon_recipe COMMAND actraiser_action_moon_recipe_test)
    set_tests_properties(actraiser_action_moon_recipe PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(actraiser_action_water_bundled_recipe PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(actraiser_action_atmosphere_recipe_test
        tests/action_atmosphere_recipe_test.c ${AR_ACTION_EFFECT_TEST_SOURCES}
        src/action/action_effect_recipes.c src/action/action_floor_support.c src/action/action_scenery_occlusion.c
        src/action/action_bg_world.c)
    target_include_directories(actraiser_action_atmosphere_recipe_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_atmosphere_recipe_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_atmosphere_recipe COMMAND actraiser_action_atmosphere_recipe_test)
    set_tests_properties(actraiser_action_atmosphere_recipe PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(actraiser_action_water_bundled_recipe PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(actraiser_action_native_recipe_test
        tests/action_native_recipe_test.c ${AR_ACTION_EFFECT_TEST_SOURCES}
        src/action/action_effect_recipes.c src/action/action_scenery_occlusion.c
        src/action/action_floor_support.c src/action/action_bg_world.c)
    target_include_directories(actraiser_action_native_recipe_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/src/action
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_native_recipe_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_native_recipe COMMAND actraiser_action_native_recipe_test)
    add_test(NAME actraiser_action_bundled_recipe COMMAND actraiser_action_native_recipe_test --bundle)
    set_tests_properties(actraiser_action_bundled_recipe PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(actraiser_action_effect_render_test
        tests/action_effect_render_test.c ${AR_ACTION_EFFECT_TEST_SOURCES})
    target_include_directories(actraiser_action_effect_render_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/action
        ${CMAKE_SOURCE_DIR}/src/diorama
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_action_effect_render_test PRIVATE
        SDL3::SDL3
        actraiser_math
    )
    add_test(NAME actraiser_action_effect_render
        COMMAND actraiser_action_effect_render_test)
    add_test(NAME actraiser_action_effect_render_deferred COMMAND actraiser_action_effect_render_test)
    set_tests_properties(actraiser_action_effect_render_deferred PROPERTIES
        ENVIRONMENT "AR_TEST_DEFERRED_RECIPES=1")

    add_executable(actraiser_sim3d_textures_test
        tests/sim3d_textures_test.c src/sim/sim3d/sim3d_textures.c
        src/present/presentation_upload_mirror.c)
    target_link_libraries(actraiser_sim3d_textures_test PRIVATE
        actraiser_performance_test_support
        actraiser_render_test_support)
    target_include_directories(actraiser_sim3d_textures_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_sim3d_textures COMMAND actraiser_sim3d_textures_test)

    add_executable(actraiser_present_hd_replacements_test
        tests/present_hd_replacements_test.c src/replacements/present_hd_replacements.c)
    target_link_libraries(actraiser_present_hd_replacements_test PRIVATE
        actraiser_render_test_support)
    target_include_directories(actraiser_present_hd_replacements_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_present_hd_replacements_test PRIVATE actraiser_math)
    add_test(NAME actraiser_present_hd_replacements COMMAND actraiser_present_hd_replacements_test)

    add_executable(actraiser_present_hud_test
        tests/present_hud_test.c src/render/present_hud.c
        src/render/hud_layout.c src/render/text_cell_composite.c
        src/present/presentation_upload_mirror.c)
    target_link_libraries(actraiser_present_hud_test PRIVATE
        actraiser_performance_test_support
        actraiser_render_test_support)
    target_include_directories(actraiser_present_hud_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_present_hud_test PRIVATE actraiser_math)
    add_test(NAME actraiser_present_hud COMMAND actraiser_present_hud_test)

    add_executable(actraiser_present_action_effects_test
        tests/present_action_effects_test.c
        src/action/present_action_effects.c
        src/platform/sdl/background_worker_sdl.c
        ${AR_ACTION_EFFECT_TEST_SOURCES}
        src/render/effect_batch.c
        src/render/render_output.c
        src/render/presentation_layout.c
        src/present/presentation_upload_mirror.c)
    target_link_libraries(actraiser_present_action_effects_test PRIVATE
        actraiser_performance_test_support
        actraiser_render_test_support)
    target_include_directories(actraiser_present_action_effects_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_present_action_effects_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_present_action_effects COMMAND actraiser_present_action_effects_test)

    add_executable(actraiser_diorama_camera_test
        tests/diorama_camera_test.c src/diorama/diorama_camera.c)
    target_include_directories(actraiser_diorama_camera_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_diorama_camera_test PRIVATE actraiser_math)
    add_test(NAME actraiser_diorama_camera COMMAND actraiser_diorama_camera_test)

    file(STRINGS "${CMAKE_SOURCE_DIR}/tools/action_editor/compositor_sources.txt"
        _diorama_compositor_sources)
    set(AR_DIORAMA_DEPTH_GPU_SOURCES
        src/platform/sdl/diorama_depth_pass_sdl.c
        src/platform/sdl/diorama_depth_alpha_sdl.c)
    add_executable(actraiser_diorama_compositor_test
        tests/diorama_compositor_test.c src/render/cloud_material.c ${_diorama_compositor_sources})
    target_compile_definitions(actraiser_diorama_compositor_test PRIVATE AR_DIORAMA_VOXEL_CACHE_TEST=1)
    target_include_directories(actraiser_diorama_compositor_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_diorama_compositor_test PRIVATE actraiser_math)
    add_test(NAME actraiser_diorama_compositor COMMAND actraiser_diorama_compositor_test)

    add_executable(actraiser_action_camera_test tests/actraiser_action_camera_test.c
        src/actraiser/enhancements/actraiser_action_camera.c
        tests/diorama_compositor_test.c src/render/cloud_material.c ${_diorama_compositor_sources})
    target_compile_definitions(actraiser_action_camera_test PRIVATE AR_COMPOSITOR_WASM=1)
    target_include_directories(actraiser_action_camera_test PRIVATE src tests
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_camera_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_camera COMMAND actraiser_action_camera_test)

    add_executable(actraiser_diorama_snapshot_test
        tests/diorama_snapshot_test.c src/diorama/diorama_snapshot.c)
    target_include_directories(actraiser_diorama_snapshot_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_diorama_snapshot_test PRIVATE actraiser_render_test_support)
    add_test(NAME actraiser_diorama_snapshot COMMAND actraiser_diorama_snapshot_test)

    add_executable(actraiser_diorama_object_snapshot_test
        tests/diorama_object_snapshot_test.c src/diorama/diorama_object_snapshot.c)
    target_include_directories(actraiser_diorama_object_snapshot_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_diorama_object_snapshot_test PRIVATE actraiser_math)
    add_test(NAME actraiser_diorama_object_snapshot COMMAND actraiser_diorama_object_snapshot_test)

    add_executable(actraiser_action_editor_objects_test
        tests/action_editor_objects_test.c tools/action_editor/object_preview.c
        src/diorama/diorama_object_snapshot.c src/diorama/diorama.c
        src/diorama/diorama_layer_order.c src/diorama/diorama_projection.c
        src/diorama/diorama_depth_shapes.c src/diorama/diorama_skybox_uv.c
        src/action/action_voxel.c src/render/render_device.c
        src/action/action_ground_cover.c src/diorama/diorama_trunk_guard_layout.c
        src/render/scene3d_math.c src/render/presentation_layout.c)
    target_include_directories(actraiser_action_editor_objects_test PRIVATE src tests tools/action_editor
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS} snesrecomp-go/runtime/src
        snesrecomp-go/runtime/src/runner snesrecomp-go/runtime/src/core)
    target_link_libraries(actraiser_action_editor_objects_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_editor_objects COMMAND actraiser_action_editor_objects_test)

    add_executable(actraiser_action_editor_voxel_pick_test
        tests/action_editor_voxel_pick_test.c tools/action_editor/voxel_pick.c)
    target_include_directories(actraiser_action_editor_voxel_pick_test PRIVATE
        src tests tools/action_editor ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_editor_voxel_pick_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_editor_voxel_pick COMMAND actraiser_action_editor_voxel_pick_test)

    add_executable(actraiser_action_editor_depth_bridge_test tests/action_editor_depth_bridge_test.c)
    target_include_directories(actraiser_action_editor_depth_bridge_test PRIVATE
        src tests ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_action_editor_depth_bridge_test PRIVATE actraiser_math)
    add_test(NAME actraiser_action_editor_depth_bridge COMMAND actraiser_action_editor_depth_bridge_test)

    add_executable(actraiser_diorama_replay
        tools/action_editor/replay_compositor.c tools/action_editor/compositor_profile_stub.c
        src/diorama/diorama_snapshot.c src/render/cloud_material.c ${_diorama_compositor_sources}
        src/platform/sdl/diorama_effect_backend_sdl.c
        src/render/gpu_compile_log.c src/app/session_fatal.c)
    target_include_directories(actraiser_diorama_replay PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_diorama_replay PRIVATE actraiser_render_sdl_test_support)

    add_executable(actraiser_diorama_voxel_subscreen_gpu_test
        tests/diorama_voxel_subscreen_gpu_test.c tools/action_editor/compositor_profile_stub.c
        src/render/cloud_material.c ${_diorama_compositor_sources}
        ${AR_DIORAMA_DEPTH_GPU_SOURCES} src/platform/sdl/diorama_depth_sink_sdl.c
        src/platform/sdl/diorama_effect_backend_sdl.c
        src/render/gpu_compile_log.c src/app/session_fatal.c)
    target_include_directories(actraiser_diorama_voxel_subscreen_gpu_test PRIVATE
        src tests ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_diorama_voxel_subscreen_gpu_test PRIVATE actraiser_render_sdl_test_support)
    add_test(NAME actraiser_diorama_voxel_subscreen_gpu COMMAND actraiser_diorama_voxel_subscreen_gpu_test)
    set_tests_properties(actraiser_diorama_voxel_subscreen_gpu PROPERTIES SKIP_RETURN_CODE 77)


    # Complete room assets exercise every environmental family without relying
    # on raw warps into intermediate rooms that require natural game setup.
    file(STRINGS "${CMAKE_SOURCE_DIR}/tools/action_editor/environment_sources.txt" _room_environment_sources)
    # Interpose only the editor's scanout call so the same production room
    # planner feeds native, reference and packet oracles. No test hooks in the
    # runtime or editor, and no ROM-derived fixtures in the repository.
    add_library(actraiser_room_capture_oracle OBJECT tools/action_editor/room_scene.c)
    target_compile_definitions(actraiser_room_capture_oracle PRIVATE
        sr_scene_renderer_render=TestRoomCapture_Render)
    target_include_directories(actraiser_room_capture_oracle PRIVATE src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_executable(actraiser_action_room_capture_test tests/action_room_capture_test.c
        $<TARGET_OBJECTS:actraiser_room_capture_oracle>
        ${_room_environment_sources}
        src/action/action_scene_snapshot.c src/action/action_room_scene.c
        src/action/action_bg_world.c src/action/action_bg_plan.c src/action/action_camera_bounds.c
        src/action/action_voxel.c src/diorama/diorama.c src/diorama/diorama_astral_rift.c src/diorama/diorama_capture_blend.c src/diorama/diorama_layer_order.c
        src/action/action_ground_cover.c
        src/diorama/diorama_projection.c src/diorama/diorama_skybox_uv.c src/diorama/diorama_depth_shapes.c
        src/render/scene3d_math.c src/render/presentation_layout.c
        snesrecomp-go/runtime/src/scene_renderer.c snesrecomp-go/runtime/src/snes/ppu.c)
    target_include_directories(actraiser_action_room_capture_test PRIVATE src tests tools/action_editor
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS} snesrecomp-go/runtime/src
        snesrecomp-go/runtime/src/runner snesrecomp-go/runtime/src/core)
    target_link_libraries(actraiser_action_room_capture_test PRIVATE actraiser_math)
    add_executable(actraiser_action_room_gpu_compare
        tools/ppu_gpu/runner_events_stub.c
        tools/action_editor/check_native_projection.c tools/action_editor/room_preview.c tools/action_editor/voxel_pick.c
        ${AR_DIORAMA_DEPTH_GPU_SOURCES} src/platform/sdl/diorama_depth_sink_sdl.c
        tools/action_editor/receiver_preview.c
        tools/action_editor/object_preview.c src/diorama/diorama_object_snapshot.c
        tools/action_editor/room_scene.c tools/action_editor/compositor_profile_stub.c
        ${_room_environment_sources} ${_diorama_compositor_sources}
        src/action/action_scene_snapshot.c src/action/action_room_scene.c
        src/action/action_bg_world.c src/diorama/diorama_capture_blend.c
        src/diorama/diorama_rom_backdrop.c src/diorama/diorama_snapshot.c
        src/diorama/diorama_trunk_guard_upload.c src/diorama/diorama_voxel_guard_upload.c
        src/present/presentation_upload_mirror.c
        snesrecomp-go/runtime/src/scene_renderer.c snesrecomp-go/runtime/src/snes/ppu.c
        src/platform/sdl/diorama_effect_backend_sdl.c
        src/render/gpu_compile_log.c src/platform/sdl/action_effect_source_sdl.c
        src/app/session_fatal.c src/actraiser/quintet_lzss.c
        ${SNESRECOMP_RUNNER_SAVELOAD_SOURCE})
    target_include_directories(actraiser_action_room_gpu_compare PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
        ${CMAKE_SOURCE_DIR}/snesrecomp-go/runtime/src
        ${CMAKE_SOURCE_DIR}/snesrecomp-go/runtime/src/runner
        ${CMAKE_SOURCE_DIR}/snesrecomp-go/runtime/src/core)
    target_link_libraries(actraiser_action_room_gpu_compare PRIVATE actraiser_render_sdl_test_support)

    # Benchmark the same complete-room renderer on native GPU backends. Keep
    # source coverage identical to the visual oracle; only its driver differs.
    get_target_property(_room_gpu_sources actraiser_action_room_gpu_compare SOURCES)
    list(REMOVE_ITEM _room_gpu_sources tools/action_editor/check_native_projection.c)
    add_executable(actraiser_action_room_benchmark
        tools/action_editor/benchmark_native.c tools/voxel_terrain/terrain_upload_benchmark.c
        src/platform/sdl/frame_producer_sdl.c ${_room_gpu_sources})
    get_target_property(_room_gpu_includes actraiser_action_room_gpu_compare INCLUDE_DIRECTORIES)
    target_include_directories(actraiser_action_room_benchmark PRIVATE ${_room_gpu_includes})
    target_link_libraries(actraiser_action_room_benchmark PRIVATE actraiser_render_sdl_test_support)
    if(Python3_Interpreter_FOUND)
        add_test(NAME actraiser_action_room_benchmark_tools
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/action_room_benchmark_test.py
                --binary $<TARGET_FILE:actraiser_action_room_benchmark>)
        set_tests_properties(actraiser_action_room_benchmark_tools PROPERTIES
            ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
    endif()

    foreach(_room_oracle IN ITEMS actraiser_action_room_gpu_compare actraiser_action_room_benchmark actraiser_action_room_capture_test actraiser_action_editor_objects_test)
        if(MSVC)
            target_compile_options(${_room_oracle} PRIVATE /Gy)
            target_link_options(${_room_oracle} PRIVATE /OPT:REF)
        else()
            target_compile_options(${_room_oracle} PRIVATE -ffunction-sections -fdata-sections)
            if(APPLE)
                target_link_options(${_room_oracle} PRIVATE -Wl,-dead_strip)
            else()
                target_link_options(${_room_oracle} PRIVATE -Wl,--gc-sections)
            endif()
        endif()
    endforeach()

    add_executable(actraiser_diorama_projection_test
        tests/diorama_projection_test.c
        src/diorama/diorama_projection.c
        src/diorama/diorama_depth_shapes.c
    )
    target_link_libraries(actraiser_diorama_projection_test PRIVATE
        actraiser_scene_math_test_support)
    target_include_directories(actraiser_diorama_projection_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/diorama
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_diorama_projection_test PRIVATE
        SDL3::SDL3
        actraiser_math
    )
    add_test(NAME actraiser_diorama_projection
        COMMAND actraiser_diorama_projection_test)

    add_executable(actraiser_sim_phase0_trace_test
        tests/sim_phase0_trace_test.c
        src/sim/sim_phase0_trace.c
    )
    target_include_directories(actraiser_sim_phase0_trace_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_sim_phase0_trace
        COMMAND actraiser_sim_phase0_trace_test)

    add_executable(actraiser_sim_render_metadata_test
        tests/sim_render_metadata_test.c
        src/sim/sim_render_metadata.c
        src/sim/sim_render_visibility.c
        src/sim/sim_world_map.c
        src/sim/world_nav/sim_world_navigation_scene.c
        src/actraiser/actraiser_sprite_ownership.c
        src/sim/world_nav/sim_world_navigation_towns.c
    )
    target_link_libraries(actraiser_sim_render_metadata_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_sim_render_metadata_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_sim_render_metadata_test PRIVATE
        actraiser_math)
    # The picker-view test asserts whichever policy the app is built with.
    if(AR_SIM3D_PICKER_TOPDOWN)
        target_compile_definitions(actraiser_sim_render_metadata_test
            PRIVATE AR_SIM3D_PICKER_TOPDOWN=1)
    else()
        target_compile_definitions(actraiser_sim_render_metadata_test
            PRIVATE AR_SIM3D_PICKER_TOPDOWN=0)
    endif()
    add_test(NAME actraiser_sim_render_metadata
        COMMAND actraiser_sim_render_metadata_test)

    add_executable(actraiser_sim_visual_patches_test
        tests/sim_visual_patches_test.c
        src/sim/sim_visual_patches.c
    )
    target_include_directories(actraiser_sim_visual_patches_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_sim_visual_patches
        COMMAND actraiser_sim_visual_patches_test)

    add_executable(actraiser_settings_test
        tests/settings_test.c
        src/platform/sdl/settings_persistence_sdl.c
        src/app/config.c
        src/app/settings.c
        src/present/display_geometry.c
        src/render/presentation_layout.c
        src/host/atomic_replace.c
        # settings.c's randomizer rows call into the transform for their
        # availability gate and their on-change refresh. It is pure ROM-buffer
        # work with no SDL/PPU closure, so linking it here costs nothing.
        src/randomizer/randomizer.c src/action/action_placements.c
        src/app/input_map.c
        src/actraiser/actraiser_rumble.c
        src/platform/sdl/gamepad_poll_sdl.c
        src/app/user_data_dir.c
    )
    target_link_libraries(actraiser_settings_test PRIVATE
        actraiser_campaign_test_support)
    # settings.c owns the input-binding descriptors, so the registry test now
    # links the SDL-backed key/button naming they serialize through.
    target_link_libraries(actraiser_settings_test PRIVATE
        SDL3::SDL3 actraiser_math actraiser_angel_input)
    target_include_directories(actraiser_settings_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_compile_definitions(actraiser_settings_test PRIVATE
        AR_SIM3D_TERRAIN_ELEVATION=${AR_SIM3D_TERRAIN_ELEVATION_VALUE})
    add_test(NAME actraiser_settings COMMAND actraiser_settings_test)

    add_executable(actraiser_lair_history_test
        tests/actraiser_lair_history_test.c src/actraiser/actraiser_lair_history.c
    )
    target_link_libraries(actraiser_lair_history_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules actraiser_save_test_support)
    target_include_directories(actraiser_lair_history_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_lair_history COMMAND actraiser_lair_history_test)

    add_executable(actraiser_regional_lair_history_test
        tests/regional_lair_history_test.c)
    target_link_libraries(actraiser_regional_lair_history_test PRIVATE actraiser_regional_rules)
    target_include_directories(actraiser_regional_lair_history_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_regional_lair_history COMMAND actraiser_regional_lair_history_test)

    add_executable(actraiser_lair_reloads_test tests/actraiser_lair_reloads_test.c
        src/actraiser/actraiser_lair_reloads.c
        ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c)
    target_link_libraries(actraiser_lair_reloads_test PRIVATE
        actraiser_regional_rules actraiser_save_test_support)
    target_include_directories(actraiser_lair_reloads_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_lair_reloads COMMAND actraiser_lair_reloads_test)

    add_executable(actraiser_regional_score_feedback_test tests/regional_score_feedback_test.c)
    target_link_libraries(actraiser_regional_score_feedback_test PRIVATE actraiser_regional_rules)
    target_include_directories(actraiser_regional_score_feedback_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_regional_score_feedback COMMAND actraiser_regional_score_feedback_test)

    add_executable(actraiser_score_feedback_test tests/actraiser_score_feedback_test.c
        src/actraiser/actraiser_score_feedback.c
       )
    target_link_libraries(actraiser_score_feedback_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_score_feedback_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_score_feedback COMMAND actraiser_score_feedback_test)

    add_executable(actraiser_lives_display_test tests/actraiser_lives_display_test.c
        src/actraiser/actraiser_lives_display.c)
    target_link_libraries(actraiser_lives_display_test PRIVATE
        actraiser_hle_fatal_test_support)
    target_include_directories(actraiser_lives_display_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_lives_display COMMAND actraiser_lives_display_test)

    add_executable(actraiser_sources_test tests/actraiser_sources_test.c
        src/actraiser/actraiser_sources.c
       )
    target_link_libraries(actraiser_sources_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_sources_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_sources COMMAND actraiser_sources_test)

    add_executable(actraiser_story_prerequisites_test tests/actraiser_story_prerequisites_test.c
        src/actraiser/actraiser_story_prerequisites.c
       )
    target_link_libraries(actraiser_story_prerequisites_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_story_prerequisites_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_story_prerequisites COMMAND actraiser_story_prerequisites_test)

    add_executable(actraiser_town_status_test tests/actraiser_town_status_test.c
        src/actraiser/actraiser_town_status.c src/actraiser/regional/actraiser_regional_town_status.c
       )
    target_link_libraries(actraiser_town_status_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_town_status_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_town_status COMMAND actraiser_town_status_test)

    add_executable(actraiser_construction_test tests/actraiser_construction_test.c
        src/actraiser/regional/actraiser_regional_construction.c
        src/actraiser/actraiser_town_status.c src/actraiser/regional/actraiser_regional_town_status.c
       )
    target_link_libraries(actraiser_construction_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_construction_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_construction COMMAND actraiser_construction_test)

    add_executable(actraiser_sim_combat_test tests/actraiser_sim_combat_test.c
        src/actraiser/actraiser_sim_combat.c src/actraiser/regional/actraiser_regional_sim_combat.c src/actraiser/actraiser_sim_actor.c
       )
    target_link_libraries(actraiser_sim_combat_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_sim_combat_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_sim_combat COMMAND actraiser_sim_combat_test)

    add_executable(actraiser_sim_ai_test tests/actraiser_sim_ai_test.c
        src/actraiser/actraiser_sim_ai.c src/actraiser/regional/actraiser_regional_sim_ai.c
        src/actraiser/actraiser_sim_actor.c
        src/actraiser/actraiser_native_call.c
       )
    target_link_libraries(actraiser_sim_ai_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_sim_ai_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_sim_ai COMMAND actraiser_sim_ai_test)

    add_executable(actraiser_town_census_test tests/actraiser_town_census_test.c
        src/actraiser/actraiser_town_census.c
        src/actraiser/actraiser_bugfixes.c src/actraiser/actraiser_cell_map.c
        src/actraiser/actraiser_town_metatile.c src/actraiser/actraiser_town_structure_steps.c
        src/actraiser/cpu_65816_math.c)
    target_link_libraries(actraiser_town_census_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_town_census_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_town_census COMMAND actraiser_town_census_test)

    add_executable(actraiser_town_redevelopment_test tests/actraiser_town_redevelopment_test.c
        src/actraiser/actraiser_town_redevelopment.c src/actraiser/actraiser_cell_map.c
        src/actraiser/cpu_65816_math.c)
    target_link_libraries(actraiser_town_redevelopment_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_town_redevelopment_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_town_redevelopment COMMAND actraiser_town_redevelopment_test)

    add_executable(actraiser_level_goals_test tests/actraiser_level_goals_test.c
        src/actraiser/actraiser_level_goals.c src/actraiser/regional/actraiser_regional_level_goals.c
       )
    target_link_libraries(actraiser_level_goals_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_level_goals_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_level_goals COMMAND actraiser_level_goals_test)

    add_executable(actraiser_regional_lair_projection_test
        tests/regional_lair_projection_test.c
        ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c)
    target_link_libraries(actraiser_regional_lair_projection_test PRIVATE actraiser_regional_rules)
    target_include_directories(actraiser_regional_lair_projection_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_regional_lair_projection COMMAND actraiser_regional_lair_projection_test)

    add_executable(actraiser_regional_host_test
        tests/regional_host_test.c src/settings_overlay/regional/regional_host.c)
    target_include_directories(actraiser_regional_host_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_regional_host_test PRIVATE SDL3::SDL3)
    add_test(NAME actraiser_regional_host COMMAND actraiser_regional_host_test)

    add_executable(actraiser_regional_policy_test
        src/actraiser/regional/actraiser_regional_choices.c
        src/settings_overlay/regional/regional_menu.c
        tests/regional_policy_test.c
        src/settings_overlay/regional/regional_ui.c
        src/localization/ui_catalog.c)
    target_link_libraries(actraiser_regional_policy_test PRIVATE actraiser_regional_rules)
    target_include_directories(actraiser_regional_policy_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_regional_policy COMMAND actraiser_regional_policy_test)

    add_executable(actraiser_settings_session_test
        tests/settings_session_test.c src/app/settings_session.c)
    target_include_directories(actraiser_settings_session_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_settings_session COMMAND actraiser_settings_session_test)

    add_executable(actraiser_settings_persistence_test
        tests/settings_persistence_test.c src/platform/sdl/settings_persistence_sdl.c)
    target_include_directories(actraiser_settings_persistence_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_settings_persistence_test PRIVATE SDL3::SDL3)
    add_test(NAME actraiser_settings_persistence COMMAND actraiser_settings_persistence_test)

    add_executable(actraiser_settings_overlay_test
        src/actraiser/regional/actraiser_regional_choices.c
        src/settings_overlay/regional/regional_menu.c
        tests/settings_overlay_test.c
        src/settings_overlay/regional/regional_ui.c
        src/app/performance_overlay.c
        src/settings_overlay/settings_overlay_localization.c
        src/settings_overlay/layers/layer_localization.c
        src/localization/ui_catalog.c
        src/app/config.c
        src/app/settings.c
        src/present/display_geometry.c
        src/host/atomic_replace.c
        src/randomizer/randomizer.c src/action/action_placements.c
        src/settings_overlay/settings_overlay.c
        src/settings_overlay/layers/layer_menu.c
        src/settings_overlay/regional/regional_panel.c
        src/settings_overlay/settings_overlay_widgets.c
        src/settings_overlay/touch/touch_menu.c
        src/settings_overlay/save_slots/save_slot_menu.c
        src/settings_overlay/menu_input.c
        src/settings_overlay/settings_overlay_artwork.c
        src/settings_overlay/layers/layer_palette.c
        src/localization/interface_text.c
        src/render/ui_text_renderer.c
        src/render/text_surface_cache.c
        src/settings_overlay/settings_overlay_debug_panel.c
        src/render/presentation_layout.c
        src/render/render_output.c
        tests/host_clock_stub.c
        src/host/host_display_status.c
        src/host/touch_controls.c
        src/app/input_map.c
        src/platform/sdl/gamepad_poll_sdl.c
        src/app/user_data_dir.c
        # The layer editor's row model. Pure, so it adds no SDL/PPU closure to
        # this target -- which is the whole reason the overlay reaches the
        # override table through injected hooks rather than calling diorama.c.
        src/diorama/diorama_layer_editor.c
        src/diorama/diorama_layer_order.c
        # The live BG Extents tab is another pure custom-row model. Runtime
        # injection happens through its session singleton; no PPU/SDL closure.
        src/action/action_bg_plan.c
        src/action/action_bg_tuner.c)
    target_link_libraries(actraiser_settings_overlay_test PRIVATE
        actraiser_render_sdl_test_support actraiser_text_test_support actraiser_rom_decode_test_support actraiser_campaign_test_support)
    target_link_libraries(actraiser_settings_overlay_test PRIVATE
        actraiser_regional_rules actraiser_angel_input)
    target_include_directories(actraiser_settings_overlay_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/diorama
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_settings_overlay_test PRIVATE
        SDL3::SDL3
        actraiser_math
        actraiser_font_resources
    )
    if(TARGET SDL3_ttf::SDL3_ttf)
        target_sources(actraiser_settings_overlay_test PRIVATE
            src/platform/sdl/text_rasterizer_sdl.c src/platform/sdl/text_fonts_sdl.c)
        target_link_libraries(actraiser_settings_overlay_test PRIVATE SDL3_ttf::SDL3_ttf actraiser_bidi_text)
        target_compile_definitions(actraiser_settings_overlay_test PRIVATE
            AR_HAS_SDL3_TTF=1
            "AR_OVERLAY_UI_FONT=\"${CMAKE_SOURCE_DIR}/game-assets/fonts/noto/NotoSans-SemiCondensedExtraBold.ttf\""
            "AR_OVERLAY_UI_JP_FONT=\"${CMAKE_SOURCE_DIR}/game-assets/fonts/noto/NotoSansJP-Bold.otf\""
            "AR_OVERLAY_UI_AR_FONT=\"${CMAKE_SOURCE_DIR}/game-assets/fonts/noto/NotoSansArabic-Bold.ttf\""
            "AR_OVERLAY_UI_HE_FONT=\"${CMAKE_SOURCE_DIR}/game-assets/fonts/noto/NotoSansHebrew-Bold.ttf\"")
    endif()
    target_compile_definitions(actraiser_settings_overlay_test PRIVATE
        # Stub the touchscreen query without interposing a symbol in SDL itself.
        SDL_GetTouchDeviceType=Test_TouchDeviceType
        AR_SIM3D_TERRAIN_ELEVATION=${AR_SIM3D_TERRAIN_ELEVATION_VALUE})
    add_test(NAME actraiser_settings_overlay COMMAND actraiser_settings_overlay_test)
    set_tests_properties(actraiser_settings_overlay PROPERTIES
        ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy")
    add_test(NAME actraiser_settings_overlay_minimum
        COMMAND actraiser_settings_overlay_test)
    set_tests_properties(actraiser_settings_overlay_minimum PROPERTIES
        ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy;AR_OVERLAY_TEST_SIZE=464x208")
    add_test(NAME actraiser_settings_overlay_pillarbox
        COMMAND actraiser_settings_overlay_test)
    set_tests_properties(actraiser_settings_overlay_pillarbox PROPERTIES
        ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy;AR_OVERLAY_TEST_SIZE=1280x720")

    add_executable(actraiser_scheduled_settings_test
        tests/scheduled_settings_test.c
        src/app/scheduled_settings.c
    )
    target_include_directories(actraiser_scheduled_settings_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_scheduled_settings
        COMMAND actraiser_scheduled_settings_test)

    add_executable(actraiser_dev_tools_capture_trace_test
        tests/dev_tools_capture_trace_test.c src/dev/dev_tools_capture.c src/platform/sdl/image_write_sdl.c)
    target_link_libraries(actraiser_dev_tools_capture_trace_test PRIVATE SDL3::SDL3)
    target_include_directories(actraiser_dev_tools_capture_trace_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_dev_tools_capture_trace
        COMMAND actraiser_dev_tools_capture_trace_test)

    add_executable(actraiser_auto_canvas_test
        tests/auto_canvas_test.c
        src/present/display_geometry.c
        src/render/presentation_layout.c)
    target_include_directories(actraiser_auto_canvas_test PRIVATE src)
    target_link_libraries(actraiser_auto_canvas_test PRIVATE SDL3::SDL3)
    add_test(NAME actraiser_auto_canvas COMMAND actraiser_auto_canvas_test)

    # SDL3 render-pipeline regression guard: presents a known framebuffer
    # through the same texture/FRect/logical-presentation path main.c uses and
    # asserts the read-back frame is not black (the prior SDL3 attempt's bug).
    add_executable(actraiser_render_pipeline_test
        tests/render_pipeline_test.c
        src/render/presentation_layout.c
        src/platform/sdl/presentation_geometry_sdl.c
    )
    target_include_directories(actraiser_render_pipeline_test PRIVATE src)
    target_link_libraries(actraiser_render_pipeline_test PRIVATE
        SDL3::SDL3
        actraiser_math
    )
    add_test(NAME actraiser_render_pipeline
        COMMAND actraiser_render_pipeline_test)
    set_tests_properties(actraiser_render_pipeline PROPERTIES
        ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy")

    # Scene -> CRT resolve -> host UI sequencing. The tiny present_frame.c
    # orchestrator is linked against test stubs so this remains deterministic
    # and GPU-free while guarding the order that keeps UI above pillar bars.
    add_executable(actraiser_presentation_view_test
        tests/presentation_view_test.c src/present/presentation_view.c
        src/sim/world_nav/present_sky_palace.c src/sim/world_nav/sim_world_navigation_palace.c)
    target_link_libraries(actraiser_presentation_view_test PRIVATE
        actraiser_render_test_support)
    target_include_directories(actraiser_presentation_view_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_presentation_view COMMAND actraiser_presentation_view_test)

    add_executable(actraiser_render_preparation_test
        tests/render_preparation_test.c src/present/render_preparation.c)
    target_include_directories(actraiser_render_preparation_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_render_preparation COMMAND actraiser_render_preparation_test)

    add_executable(actraiser_preparation_indicator_test
        tests/preparation_indicator_test.c src/present/preparation_indicator.c
        src/actraiser/quintet_lzss.c)
    target_include_directories(actraiser_preparation_indicator_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_preparation_indicator COMMAND actraiser_preparation_indicator_test)

    add_executable(actraiser_present_frame_order_test
        tests/present_frame_order_test.c
        src/platform/sdl/host_clock_sdl.c
        src/present/present_frame.c
        src/present/render_comparison.c
        src/app/session_fatal.c
    )
    target_link_libraries(actraiser_present_frame_order_test PRIVATE
        actraiser_performance_test_support actraiser_text_test_support)
    target_include_directories(actraiser_present_frame_order_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_present_frame_order_test PRIVATE
        SDL3::SDL3
        actraiser_math
    )
    add_test(NAME actraiser_present_frame_order
        COMMAND actraiser_present_frame_order_test)
    add_test(NAME actraiser_present_frame_scene_failure
        COMMAND actraiser_present_frame_order_test scene-failure)

    add_executable(actraiser_render_comparison_test
        tests/render_comparison_test.c
        src/present/render_comparison.c
    )
    target_include_directories(actraiser_render_comparison_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_render_comparison
        COMMAND actraiser_render_comparison_test)

    add_executable(actraiser_host_comparison_window_test
        tests/host_comparison_window_test.c
        src/render/presentation_layout.c)
    target_include_directories(actraiser_host_comparison_window_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_host_comparison_window_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_host_comparison_window COMMAND actraiser_host_comparison_window_test)

    add_executable(actraiser_session_fatal_test
        tests/session_fatal_test.c
        src/app/session_fatal.c
    )
    target_include_directories(actraiser_session_fatal_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_session_fatal
        COMMAND actraiser_session_fatal_test)
    add_executable(actraiser_session_recovery_test
        tests/session_recovery_test.c src/app/session_recovery.c src/localization/ui_catalog.c)
    target_include_directories(actraiser_session_recovery_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_session_recovery COMMAND actraiser_session_recovery_test)

    add_executable(actraiser_presentation_outcome_test
        tests/presentation_outcome_test.c
    )
    target_include_directories(actraiser_presentation_outcome_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_presentation_outcome
        COMMAND actraiser_presentation_outcome_test)

    add_executable(actraiser_hle_fatal_test
        tests/actraiser_hle_fatal_test.c)
    target_link_libraries(actraiser_hle_fatal_test PRIVATE
        actraiser_hle_fatal_test_support)
    add_test(NAME actraiser_hle_fatal
        COMMAND actraiser_hle_fatal_test)

    add_executable(actraiser_audio_presentation_policy_test
        tests/audio_presentation_policy_test.c
        src/audio/audio_presentation_policy.c
    )
    target_include_directories(actraiser_audio_presentation_policy_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_audio_presentation_policy
        COMMAND actraiser_audio_presentation_policy_test)

    add_executable(actraiser_native_audio_trace_test
        tests/native_audio_trace_test.c
        src/dev/native_audio_trace.c
    )
    target_include_directories(actraiser_native_audio_trace_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_native_audio_trace
        COMMAND actraiser_native_audio_trace_test)

    add_executable(actraiser_native_audio_pcm_capture_test
        tests/native_audio_pcm_capture_test.c
        src/dev/native_audio_pcm_capture.c
    )
    target_include_directories(actraiser_native_audio_pcm_capture_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_native_audio_pcm_capture
        COMMAND actraiser_native_audio_pcm_capture_test)

    add_executable(actraiser_native_audio_mixer_test
        tests/native_audio_mixer_test.c
        src/audio/native_audio_mixer.c
    )
    target_include_directories(actraiser_native_audio_mixer_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_native_audio_mixer
        COMMAND actraiser_native_audio_mixer_test)

    add_executable(actraiser_native_audio_extension_test
        tests/native_audio_extension_test.c
        src/audio/native_audio_extension.c
        ${SNESRECOMP_RUNNER_SAVELOAD_SOURCE}
    )
    target_include_directories(actraiser_native_audio_extension_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
        ${SNESRECOMP_RUNNER_PRIVATE_INCLUDE_DIRS})
    add_test(NAME actraiser_native_audio_extension
        COMMAND actraiser_native_audio_extension_test)

    add_executable(actraiser_dsp_bus_mix_test
        tests/dsp_bus_mix_test.c
        tests/runner_audio_trace_stub.c
        ${SNESRECOMP_RUNNER_DSP_SOURCE}
        ${SNESRECOMP_RUNNER_DSP_ACCURACY_SOURCES}
        ${SNESRECOMP_RUNNER_SAVELOAD_SOURCE}
    )
    target_include_directories(actraiser_dsp_bus_mix_test PRIVATE
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
        ${SNESRECOMP_RUNNER_PRIVATE_INCLUDE_DIRS})
    target_compile_features(actraiser_dsp_bus_mix_test PRIVATE cxx_std_20)
    add_test(NAME actraiser_dsp_bus_mix
        COMMAND actraiser_dsp_bus_mix_test)

    add_executable(actraiser_dsp_voice_benchmark
        tools/benchmark_dsp_voices.c
        tests/runner_audio_trace_stub.c
        ${SNESRECOMP_RUNNER_DSP_SOURCE}
        ${SNESRECOMP_RUNNER_DSP_ACCURACY_SOURCES}
        ${SNESRECOMP_RUNNER_SAVELOAD_SOURCE}
    )
    target_include_directories(actraiser_dsp_voice_benchmark PRIVATE
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
        ${SNESRECOMP_RUNNER_PRIVATE_INCLUDE_DIRS})
    target_compile_features(actraiser_dsp_voice_benchmark PRIVATE cxx_std_20)

    # Generated-shader distribution guard: asserts the COMMITTED shader blobs
    # (src/shaders/*_frag.h, produced by tools/build_shaders.py) are accepted by
    # the live GPU backend, and that the per-format entrypoint name is real.
    # Skips itself where no GPU device exists. Deliberately NOT run under the
    # dummy video driver: it needs a genuine Metal/Vulkan device.
    add_executable(actraiser_shader_blob_test
        tests/shader_blob_test.c
    )
    target_include_directories(actraiser_shader_blob_test PRIVATE src)
    target_link_libraries(actraiser_shader_blob_test PRIVATE
        SDL3::SDL3
        actraiser_math
    )
    add_test(NAME actraiser_shader_blob
        COMMAND actraiser_shader_blob_test)
    set_tests_properties(actraiser_shader_blob PROPERTIES
        ENVIRONMENT "SDL_AUDIODRIVER=dummy")

    # Game-facing semantic parameters must cross effect backend boundaries
    # without exposing native shader state. Exercise CRT, diorama, and SIM
    # adapters through lazy-create/bind/unbind/reset/recreate lifecycles on a
    # real GPU renderer.
    add_executable(actraiser_render_effect_backends_sdl_test
        tests/render_effect_backends_sdl_test.c
        src/platform/sdl/crt_post_sdl.c
        src/render/presentation_layout.c
        src/render/gpu_compile_log.c
        src/platform/sdl/diorama_effect_backend_sdl.c
        src/platform/sdl/sim_shadow_effect_backend_sdl.c
        src/platform/sdl/sim_cloud_effect_backend_sdl.c
        src/platform/sdl/hd_mode7_sdl.c
        src/platform/sdl/presentation_geometry_sdl.c
        src/app/session_fatal.c
    )
    target_link_libraries(actraiser_render_effect_backends_sdl_test PRIVATE
        actraiser_render_sdl_test_support)
    target_include_directories(actraiser_render_effect_backends_sdl_test
        PRIVATE ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_render_effect_backends_sdl_test PRIVATE
        SDL3::SDL3
        actraiser_math
    )
    add_test(NAME actraiser_render_effect_backends_sdl
        COMMAND actraiser_render_effect_backends_sdl_test)
    set_tests_properties(actraiser_render_effect_backends_sdl PROPERTIES
        ENVIRONMENT "SDL_AUDIODRIVER=dummy"
        SKIP_RETURN_CODE 77)

    # Verify that the SDL render sequence stays on the SDL_Init thread. The
    # dummy driver and software renderer keep the test headless and ROM-free.
    add_executable(actraiser_main_thread_boot_test
        tests/main_thread_boot_test.c
    )
    target_link_libraries(actraiser_main_thread_boot_test PRIVATE
        SDL3::SDL3
        actraiser_math
    )
    add_test(NAME actraiser_main_thread_boot
        COMMAND actraiser_main_thread_boot_test)
    set_tests_properties(actraiser_main_thread_boot PROPERTIES
        ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy")

    # End-to-end guard using the REAL PPU: renders a backdrop through the actual
    # scanline renderer (which writes RGB with alpha=0), presents it through the
    # SDL3 path, and asserts the frame is visible — catching the SDL3 default
    # BLENDMODE_BLEND black-screen regression with genuine emulator output.
    add_executable(actraiser_ppu_render_pipeline_test
        tests/ppu_render_pipeline_test.c
        src/platform/sdl/host_clock_sdl.c
        src/sim/sim3d/sim3d.c
        src/sim/voxels/sim_background_voxel_preset.c
        src/sim/sim_render_metadata.c
        src/sim/sim_render_visibility.c
        src/sim/sim_render_metadata_trace.c
        src/sim/sim_world_map.c
        src/sim/world_nav/sim_world_navigation_scene.c
        src/actraiser/actraiser_sprite_ownership.c
        src/sim/world_nav/sim_world_navigation_towns.c
        src/sim/world_nav/sim_world_navigation_capture.c
        src/sim/world_nav/sim_world_navigation_palace.c
        src/sim/sim_render_atlas.c
        ${SNESRECOMP_RUNNER_ROOT}/src/runner/runner.c
        ${SNESRECOMP_RUNNER_ROOT}/src/runner/runner_audio_trace.c
        ${SNESRECOMP_RUNNER_ROOT}/src/runner/runner_audio_control.c
        ${SNESRECOMP_RUNNER_ROOT}/src/runner/runner_ppu_services.c
        ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c
        ${SNESRECOMP_RUNNER_ROOT}/tests/runner_semantic_digest_stub.c
        ${SNESRECOMP_RUNNER_ROOT}/tests/apu_sync_stub.c
        tests/audio_mix_control_stub.c
        ${SNESRECOMP_RUNNER_DEVICE_ROOT}/src/snes/ppu.c
        ${SNESRECOMP_RUNNER_SAVELOAD_SOURCE}
    )
    target_link_libraries(actraiser_ppu_render_pipeline_test PRIVATE
        actraiser_performance_test_support
        actraiser_town_model_test_support)
    target_include_directories(actraiser_ppu_render_pipeline_test PRIVATE
        ${CMAKE_SOURCE_DIR}
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
        ${SNESRECOMP_RUNNER_PRIVATE_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_ppu_render_pipeline_test PRIVATE
        SDL3::SDL3
        actraiser_math
    )
    add_test(NAME actraiser_ppu_render_pipeline
        COMMAND actraiser_ppu_render_pipeline_test)
    set_tests_properties(actraiser_ppu_render_pipeline PROPERTIES
        ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy")

    # Pins the exact-vs-decoded OAM position equivalence over the whole in-cap
    # window (Phase 1's byte-identity claim), the divergence at the wrap
    # threshold, and range-vs-explicit-part rasterization identity.
    add_executable(actraiser_ppu_exact_pos_test
        tests/ppu_exact_pos_test.c
        ${SNESRECOMP_RUNNER_DEVICE_ROOT}/src/snes/ppu.c
        ${SNESRECOMP_RUNNER_SAVELOAD_SOURCE}
    )
    target_include_directories(actraiser_ppu_exact_pos_test PRIVATE
        ${CMAKE_SOURCE_DIR}
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
        ${SNESRECOMP_RUNNER_PRIVATE_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_ppu_exact_pos_test PRIVATE actraiser_math)
    add_test(NAME actraiser_ppu_exact_pos
        COMMAND actraiser_ppu_exact_pos_test)

    add_executable(actraiser_hd_manifest_test
        tests/hd_manifest_test.c
        src/replacements/manifest_utils.c
        src/replacements/asset_condition.c
        src/replacements/hd_replacements.c
    )
    target_include_directories(actraiser_hd_manifest_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_hd_manifest COMMAND actraiser_hd_manifest_test)

    add_executable(actraiser_scene_inspector_test
        tests/scene_inspector_test.c
        src/dev/scene_inspector.c
        src/sim/sim_render_metadata.c
        src/sim/sim_render_visibility.c
        src/sim/sim_world_map.c
        src/sim/world_nav/sim_world_navigation_scene.c
        src/actraiser/actraiser_sprite_ownership.c
        src/sim/world_nav/sim_world_navigation_towns.c
    )
    target_link_libraries(actraiser_scene_inspector_test PRIVATE
        actraiser_town_model_test_support)
    target_include_directories(actraiser_scene_inspector_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/dev
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
        ${SNESRECOMP_RUNNER_PRIVATE_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_scene_inspector COMMAND actraiser_scene_inspector_test)

    add_executable(actraiser_scene_asset_dump_test
        tests/scene_asset_dump_test.c
        ${SNESRECOMP_RUNNER_CRC32_SOURCE}
        src/dev/scene_asset_dump.c
        src/platform/sdl/image_write_sdl.c
    )
    target_include_directories(actraiser_scene_asset_dump_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/dev
        ${CMAKE_SOURCE_DIR}/third_party/stb
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_scene_asset_dump_test PRIVATE SDL3::SDL3)
    add_test(NAME actraiser_scene_asset_dump COMMAND actraiser_scene_asset_dump_test)

    add_executable(actraiser_instrument_manifest_test
        tests/instrument_manifest_test.c
        src/replacements/manifest_utils.c
        src/replacements/instrument_replacements.c
    )
    target_link_libraries(actraiser_instrument_manifest_test PRIVATE
        actraiser_performance_test_support)
    target_include_directories(actraiser_instrument_manifest_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    if(NOT MSVC)
        target_link_libraries(actraiser_instrument_manifest_test PRIVATE m)
    endif()
    add_test(NAME actraiser_instrument_manifest
        COMMAND actraiser_instrument_manifest_test)

    add_executable(actraiser_music_manifest_test
        tests/music_manifest_test.c
        src/replacements/manifest_utils.c
        src/replacements/music_replacements.c
        src/replacements/asset_condition.c
        src/replacements/hd_replacements.c
        third_party/stb/stb_vorbis.c
    )
    target_link_libraries(actraiser_music_manifest_test PRIVATE
        actraiser_performance_test_support)
    target_include_directories(actraiser_music_manifest_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/third_party/stb
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_music_manifest_test PRIVATE actraiser_math)
    add_test(NAME actraiser_music_manifest COMMAND actraiser_music_manifest_test
        ${CMAKE_SOURCE_DIR}/tests/fixtures/audio/stream-probe.ogg)

    add_executable(actraiser_save_editor_test
        tests/save_editor_test.c src/save/save_editor.c)
    target_include_directories(actraiser_save_editor_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_save_editor COMMAND actraiser_save_editor_test)

    add_executable(actraiser_save_file_dialog_test
        tests/save_file_dialog_test.c src/save/save_file_dialog.c)
    target_include_directories(actraiser_save_file_dialog_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_save_file_dialog_test PRIVATE SDL3::SDL3)
    add_test(NAME actraiser_save_file_dialog COMMAND actraiser_save_file_dialog_test)

    add_executable(actraiser_save_system_test
        tests/save_system_test.c
    )
    target_link_libraries(actraiser_save_system_test PRIVATE actraiser_save_test_support)
    target_include_directories(actraiser_save_system_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_compile_definitions(actraiser_save_system_test PRIVATE
        ACTRAISER_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    )
    add_test(NAME actraiser_save_system COMMAND actraiser_save_system_test)

    add_executable(actraiser_save_snapshot_test tests/save_snapshot_test.c)
    target_link_libraries(actraiser_save_snapshot_test PRIVATE actraiser_save_test_support)
    add_test(NAME actraiser_save_snapshot COMMAND actraiser_save_snapshot_test)

    add_executable(actraiser_world_resume_test tests/actraiser_world_resume_test.c
        src/actraiser/enhancements/actraiser_world_resume.c)
    target_include_directories(actraiser_world_resume_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_world_resume_test PRIVATE actraiser_save_test_support)
    add_test(NAME actraiser_world_resume COMMAND actraiser_world_resume_test)

    add_executable(actraiser_save_transaction_test
        tests/actraiser_save_transaction_test.c
        src/actraiser/actraiser_save_transaction.c
    )
    target_link_libraries(actraiser_save_transaction_test PRIVATE
        actraiser_hle_fatal_test_support actraiser_save_test_support)
    target_include_directories(actraiser_save_transaction_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_save_transaction COMMAND actraiser_save_transaction_test)

    add_executable(actraiser_story_snapshot_test
        tests/actraiser_story_snapshot_test.c
        src/actraiser/actraiser_story_snapshot.c
    )
    target_link_libraries(actraiser_story_snapshot_test PRIVATE actraiser_save_test_support)
    target_include_directories(actraiser_story_snapshot_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_story_snapshot COMMAND actraiser_story_snapshot_test)

    add_executable(actraiser_regional_test_values_test tests/regional_test_values_test.c)
    target_link_libraries(actraiser_regional_test_values_test PRIVATE actraiser_regional_rules)
    add_test(NAME actraiser_regional_test_values COMMAND actraiser_regional_test_values_test)

    add_executable(actraiser_regional_session_test
        tests/regional_session_test.c
        tests/regional_session/activation.c
        tests/regional_session/persistence.c
        tests/regional_session/codec.c
        tests/regional_session/profiles.c
        tests/regional_session/randomizer.c
        tests/regional_session/fixture.c
    )
    target_link_libraries(actraiser_regional_session_test PRIVATE
        actraiser_campaign_test_support)
    target_link_libraries(actraiser_regional_session_test PRIVATE
        actraiser_regional_rules actraiser_save_test_support)
    target_include_directories(actraiser_regional_session_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests)
    foreach(suite activation persistence codec profiles randomizer)
        add_test(NAME actraiser_regional_session_${suite}
            COMMAND actraiser_regional_session_test ${suite})
        set_tests_properties(actraiser_regional_session_${suite} PROPERTIES LABELS "regional;session")
    endforeach()

    add_executable(actraiser_regional_timers_test tests/regional_timers_test.c)
    target_link_libraries(actraiser_regional_timers_test PRIVATE actraiser_regional_rules)
    target_include_directories(actraiser_regional_timers_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_regional_timers COMMAND actraiser_regional_timers_test)

    add_executable(actraiser_regional_campaign_test
        tests/regional_campaign_test.c
    )
    target_link_libraries(actraiser_regional_campaign_test PRIVATE
        actraiser_campaign_test_support)
    target_link_libraries(actraiser_regional_campaign_test PRIVATE
        actraiser_regional_rules actraiser_save_test_support)
    target_include_directories(actraiser_regional_campaign_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_regional_campaign COMMAND actraiser_regional_campaign_test)

    add_executable(actraiser_save_paths_test tests/save_paths_test.c src/save/save_paths.c)
    target_include_directories(actraiser_save_paths_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_save_paths COMMAND actraiser_save_paths_test)

    add_executable(actraiser_save_slots_test tests/save_slots_test.c
        src/save/save_slots.c src/save/save_slot_manager.c src/save/save_editor.c
        src/actraiser/regional/actraiser_regional_editor.c
        src/actraiser/regional/actraiser_regional_choices.c)
    target_link_libraries(actraiser_save_slots_test PRIVATE
        actraiser_campaign_test_support)
    target_link_libraries(actraiser_save_slots_test PRIVATE
        actraiser_regional_rules actraiser_save_test_support)
    target_include_directories(actraiser_save_slots_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_save_slots COMMAND actraiser_save_slots_test)

    # Exercise the conversion against the same complete campaign/save stack.
    add_executable(actraiser_population_conversion_test
        tests/actraiser_population_conversion_test.c
        src/actraiser/regional/actraiser_population_conversion.c
        src/actraiser/actraiser_story_snapshot.c src/actraiser/actraiser_town_redevelopment.c
        src/actraiser/actraiser_town_census.c src/actraiser/actraiser_level_goals.c
        src/actraiser/actraiser_cell_map.c
        src/actraiser/cpu_65816_math.c)
    target_link_libraries(actraiser_population_conversion_test PRIVATE
        actraiser_campaign_test_support)
    target_link_libraries(actraiser_population_conversion_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules actraiser_save_test_support)
    target_include_directories(actraiser_population_conversion_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_population_conversion COMMAND actraiser_population_conversion_test)

    add_executable(actraiser_regional_arrival_test tests/actraiser_regional_arrival_test.c
        src/actraiser/regional/actraiser_regional_arrival.c
       )
    target_link_libraries(actraiser_regional_arrival_test PRIVATE
        actraiser_cpu_hle_test_support)
    target_include_directories(actraiser_regional_arrival_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_regional_arrival COMMAND actraiser_regional_arrival_test)

    add_executable(actraiser_statue_volley_test tests/actraiser_statue_volley_test.c
        src/actraiser/actraiser_statue_volley.c)
    target_link_libraries(actraiser_statue_volley_test PRIVATE
        actraiser_rom_decode_test_support)
    target_link_libraries(actraiser_statue_volley_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_statue_volley_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_statue_volley COMMAND actraiser_statue_volley_test)

    add_executable(actraiser_actor_stats_test tests/actraiser_actor_stats_test.c
        src/randomizer/randomizer.c src/action/action_placements.c
        src/actraiser/actraiser_rumble.c
        src/actraiser/actraiser_difficulty.c
        src/actraiser/actraiser_actor_stats.c src/actraiser/actraiser_platform_skull.c src/actraiser/actraiser_cast_hold.c
       )
    target_link_libraries(actraiser_actor_stats_test PRIVATE
        actraiser_campaign_test_support)
    target_link_libraries(actraiser_actor_stats_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_actor_stats_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_actor_stats COMMAND actraiser_actor_stats_test)

    add_executable(actraiser_platform_skull_test tests/actraiser_platform_skull_test.c
        src/actraiser/actraiser_platform_skull.c
       )
    target_link_libraries(actraiser_platform_skull_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_platform_skull_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_platform_skull COMMAND actraiser_platform_skull_test)

    add_executable(actraiser_freeze_timer_test tests/actraiser_freeze_timer_test.c
        src/actraiser/actraiser_cheats.c)
    target_include_directories(actraiser_freeze_timer_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_freeze_timer COMMAND actraiser_freeze_timer_test)

    add_executable(actraiser_difficulty_test tests/actraiser_difficulty_test.c
        src/actraiser/actraiser_rumble.c
        src/actraiser/actraiser_difficulty.c
       )
    target_link_libraries(actraiser_difficulty_test PRIVATE
        actraiser_rom_decode_test_support)
    target_link_libraries(actraiser_difficulty_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_difficulty_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_difficulty COMMAND actraiser_difficulty_test)

    add_executable(actraiser_score_lives_test tests/actraiser_score_lives_test.c
        src/actraiser/actraiser_score_lives.c
        src/actraiser/cpu_65816_math.c)
    target_link_libraries(actraiser_score_lives_test PRIVATE
        actraiser_hle_fatal_test_support actraiser_regional_rules)
    target_include_directories(actraiser_score_lives_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_score_lives COMMAND actraiser_score_lives_test)

    add_executable(actraiser_action_start_test tests/actraiser_action_start_test.c
        src/actraiser/actraiser_action_start.c
       )
    target_link_libraries(actraiser_action_start_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_action_start_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_action_start COMMAND actraiser_action_start_test)

    add_executable(actraiser_mode_entry_test tests/actraiser_mode_entry_test.c
        src/actraiser/actraiser_mode_entry.c
       )
    target_link_libraries(actraiser_mode_entry_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_mode_entry_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_mode_entry COMMAND actraiser_mode_entry_test)

    add_executable(regional_spell_inventory_test tests/regional_spell_inventory_test.c)
    target_link_libraries(regional_spell_inventory_test PRIVATE actraiser_regional_rules)
    target_include_directories(regional_spell_inventory_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME regional_spell_inventory COMMAND regional_spell_inventory_test)

    add_executable(actraiser_action_inventory_test tests/actraiser_action_inventory_test.c
        src/actraiser/actraiser_action_inventory.c src/actraiser/actraiser_scroll_cast.c
        src/actraiser/regional/actraiser_regional_media.c
        ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c
       )
    target_link_libraries(actraiser_action_inventory_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_action_inventory_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_action_inventory COMMAND actraiser_action_inventory_test)

    add_executable(actraiser_stage_hazards_test tests/actraiser_stage_hazards_test.c
        src/actraiser/actraiser_stage_hazards.c
       )
    target_link_libraries(actraiser_stage_hazards_test PRIVATE
        actraiser_hle_fatal_test_support actraiser_regional_rules)
    target_include_directories(actraiser_stage_hazards_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_stage_hazards COMMAND actraiser_stage_hazards_test)

    add_executable(actraiser_stage_terrain_test tests/actraiser_stage_terrain_test.c
        src/actraiser/actraiser_stage_terrain.c
        src/action/action_room_scene.c src/action/action_room_terrain.c src/action/action_room_mosaic.c)
    target_link_libraries(actraiser_stage_terrain_test PRIVATE
        actraiser_rom_decode_test_support)
    target_link_libraries(actraiser_stage_terrain_test PRIVATE
        actraiser_hle_fatal_test_support actraiser_regional_rules)
    target_include_directories(actraiser_stage_terrain_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_stage_terrain COMMAND actraiser_stage_terrain_test)

    add_executable(actraiser_stage_placements_test tests/actraiser_stage_placements_test.c
        ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c
        src/actraiser/actraiser_stage_placements.c
        src/action/action_placements.c
       )
    target_link_libraries(actraiser_stage_placements_test PRIVATE
        actraiser_hle_fatal_test_support actraiser_regional_rules)
    target_include_directories(actraiser_stage_placements_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_stage_placements COMMAND actraiser_stage_placements_test)

    add_executable(regional_actor_art_test tests/regional_actor_art_test.c)
    target_link_libraries(regional_actor_art_test PRIVATE actraiser_regional_rules)
    target_include_directories(regional_actor_art_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME regional_actor_art COMMAND regional_actor_art_test)

    add_executable(actraiser_actor_art_test tests/actraiser_actor_art_test.c
        src/actraiser/regional/actraiser_actor_art.c)
    target_link_libraries(actraiser_actor_art_test PRIVATE actraiser_regional_rules)
    target_include_directories(actraiser_actor_art_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_actor_art COMMAND actraiser_actor_art_test)

    add_executable(regional_media_test tests/regional_media_test.c
        src/actraiser/regional/actraiser_regional_media.c
        src/host/regional_media_files.c
        ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c)
    target_link_libraries(regional_media_test PRIVATE actraiser_regional_rules)
    target_include_directories(regional_media_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME regional_media COMMAND regional_media_test)

    add_executable(actraiser_town_art_test tests/actraiser_town_art_test.c
        src/actraiser/regional/actraiser_town_art.c
        src/actraiser/regional/actraiser_regional_media.c
          ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c)
    target_link_libraries(actraiser_town_art_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_town_art_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_town_art COMMAND actraiser_town_art_test)

    add_executable(actraiser_title_art_test tests/actraiser_title_art_test.c
        src/actraiser/regional/actraiser_title_art.c
        src/actraiser/regional/actraiser_regional_media.c
          ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c)
    target_link_libraries(actraiser_title_art_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_title_art_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_title_art COMMAND actraiser_title_art_test)

    add_executable(actraiser_regional_mosaic_test tests/actraiser_regional_mosaic_test.c
        src/actraiser/regional/actraiser_regional_mosaic.c
        src/action/action_room_mosaic.c src/action/action_room_scene.c)
    target_link_libraries(actraiser_regional_mosaic_test PRIVATE
        actraiser_rom_decode_test_support)
    target_link_libraries(actraiser_regional_mosaic_test PRIVATE
        actraiser_hle_fatal_test_support actraiser_regional_rules)
    target_include_directories(actraiser_regional_mosaic_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_regional_mosaic COMMAND actraiser_regional_mosaic_test)

    add_executable(randomizer_stats_test tests/randomizer_stats_test.c
        src/randomizer/randomizer.c src/action/action_placements.c)
    target_link_libraries(randomizer_stats_test PRIVATE
        actraiser_campaign_test_support)
    target_include_directories(randomizer_stats_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME randomizer_stats COMMAND randomizer_stats_test)

    add_executable(randomizer_placements_test tests/randomizer_placements_test.c
        src/randomizer/randomizer.c src/action/action_placements.c)
    target_link_libraries(randomizer_placements_test PRIVATE
        actraiser_campaign_test_support)
    target_link_libraries(randomizer_placements_test PRIVATE actraiser_regional_rules)
    target_include_directories(randomizer_placements_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME randomizer_placements COMMAND randomizer_placements_test)

    add_executable(regional_placements_test tests/regional_placements_test.c
        src/action/action_placements.c)
    target_link_libraries(regional_placements_test PRIVATE actraiser_regional_rules)
    target_include_directories(regional_placements_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME regional_placements COMMAND regional_placements_test)

    add_executable(actraiser_scene_music_test tests/actraiser_scene_music_test.c
        src/actraiser/actraiser_scene_music.c
       )
    target_link_libraries(actraiser_scene_music_test PRIVATE
        actraiser_hle_fatal_test_support actraiser_regional_rules)
    target_include_directories(actraiser_scene_music_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_scene_music COMMAND actraiser_scene_music_test)

    add_executable(actraiser_death_heim_rush_test tests/actraiser_death_heim_rush_test.c)
    target_link_libraries(actraiser_death_heim_rush_test PRIVATE actraiser_death_heim_rush)
    target_include_directories(actraiser_death_heim_rush_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    add_test(NAME actraiser_death_heim_rush COMMAND actraiser_death_heim_rush_test)

    add_executable(actraiser_death_heim_runtime_test
        tests/actraiser_death_heim_runtime_test.c
        src/actraiser/actraiser_death_heim_runtime.c
        ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c)
    target_link_libraries(actraiser_death_heim_runtime_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_death_heim_rush)
    target_include_directories(actraiser_death_heim_runtime_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    add_test(NAME actraiser_death_heim_runtime COMMAND actraiser_death_heim_runtime_test)

    add_executable(actraiser_death_heim_arena_test
        tests/actraiser_death_heim_arena_test.c
        src/actraiser/actraiser_death_heim_arena.c)
    target_link_libraries(actraiser_death_heim_arena_test PRIVATE
        actraiser_hle_fatal_test_support actraiser_death_heim_rush)
    target_include_directories(actraiser_death_heim_arena_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    add_test(NAME actraiser_death_heim_arena COMMAND actraiser_death_heim_arena_test)

    add_executable(actraiser_death_heim_eyes_test
        tests/actraiser_death_heim_eyes_test.c
        src/actraiser/actraiser_death_heim_eyes.c)
    target_link_libraries(actraiser_death_heim_eyes_test PRIVATE
        snesrecomp::sdk actraiser_death_heim_rush)
    target_include_directories(actraiser_death_heim_eyes_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    add_test(NAME actraiser_death_heim_eyes COMMAND actraiser_death_heim_eyes_test)

    add_executable(actraiser_death_heim_teleport_assets_test
        tests/actraiser_death_heim_teleport_assets_test.c
        src/actraiser/actraiser_death_heim_teleport_assets.c)
    target_link_libraries(actraiser_death_heim_teleport_assets_test PRIVATE
        actraiser_hle_fatal_test_support actraiser_rom_decode_test_support)
    target_include_directories(actraiser_death_heim_teleport_assets_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    add_test(NAME actraiser_death_heim_teleport_assets COMMAND actraiser_death_heim_teleport_assets_test)

    add_executable(actraiser_boss_rules_test tests/actraiser_boss_rules_test.c
        src/actraiser/actraiser_boss_rules.c)
    target_link_libraries(actraiser_boss_rules_test PRIVATE
        actraiser_rom_decode_test_support)
    target_link_libraries(actraiser_boss_rules_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_boss_rules_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_boss_rules COMMAND actraiser_boss_rules_test)

    add_executable(actraiser_fire_enemy_test tests/actraiser_fire_enemy_test.c
        src/actraiser/actraiser_fire_enemy.c)
    target_link_libraries(actraiser_fire_enemy_test PRIVATE
        actraiser_rom_decode_test_support)
    target_link_libraries(actraiser_fire_enemy_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_fire_enemy_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_fire_enemy COMMAND actraiser_fire_enemy_test)

    add_executable(actraiser_tree_attack_test tests/actraiser_tree_attack_test.c
        src/actraiser/actraiser_tree_attack.c
        ${SNESRECOMP_RUNNER_ROOT}/src/core/native_leaf.c)
    target_link_libraries(actraiser_tree_attack_test PRIVATE
        actraiser_rom_decode_test_support)
    target_link_libraries(actraiser_tree_attack_test PRIVATE
        actraiser_hle_fatal_test_support)
    target_include_directories(actraiser_tree_attack_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_tree_attack COMMAND actraiser_tree_attack_test)

    add_executable(actraiser_action_motion_test tests/actraiser_action_motion_test.c
        src/actraiser/actraiser_action_motion.c)
    target_link_libraries(actraiser_action_motion_test PRIVATE
        actraiser_rom_decode_test_support)
    target_link_libraries(actraiser_action_motion_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_action_motion_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_action_motion COMMAND actraiser_action_motion_test)

    add_executable(actraiser_regional_fingerprint_test
        tests/regional_fingerprint_test.c
        ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c)
    target_link_libraries(actraiser_regional_fingerprint_test PRIVATE actraiser_regional_rules)
    target_include_directories(actraiser_regional_fingerprint_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_regional_fingerprint COMMAND actraiser_regional_fingerprint_test)

    add_executable(actraiser_regional_runtime_test
        tests/actraiser_regional_runtime_test.c
        src/actraiser/regional/actraiser_regional_runtime.c
        src/actraiser/regional/actraiser_regional_editor.c
        src/actraiser/regional/actraiser_regional_choices.c
        src/actraiser/regional/actraiser_regional_media.c
        src/actraiser/actraiser_score_feedback.c
        src/actraiser/actraiser_lives_display.c
        src/actraiser/actraiser_sources.c
        src/actraiser/actraiser_story_prerequisites.c src/actraiser/actraiser_lair_reloads.c
        src/actraiser/actraiser_lair_history.c
        src/actraiser/actraiser_speed_selector.c
        src/actraiser/actraiser_magic_gesture.c
        src/actraiser/actraiser_quake.c
        src/actraiser/actraiser_scroll_cast.c
        src/actraiser/actraiser_retry.c
        src/actraiser/actraiser_town_wait.c
        src/actraiser/actraiser_fishing.c
        src/actraiser/actraiser_native_call.c
        ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c)
    target_link_libraries(actraiser_regional_runtime_test PRIVATE
        actraiser_campaign_test_support)
    target_link_libraries(actraiser_regional_runtime_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules actraiser_save_test_support)
    target_include_directories(actraiser_regional_runtime_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_regional_runtime COMMAND actraiser_regional_runtime_test)

    add_executable(actraiser_regional_characterization_test
        tests/regional_characterization_test.c
        src/actraiser/regional/actraiser_regional_choices.c
        ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c)
    target_link_libraries(actraiser_regional_characterization_test PRIVATE
        actraiser_campaign_test_support)
    target_link_libraries(actraiser_regional_characterization_test PRIVATE
        actraiser_regional_rules actraiser_save_test_support)
    target_include_directories(actraiser_regional_characterization_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_regional_characterization
        COMMAND actraiser_regional_characterization_test)

    add_executable(actraiser_regional_families_test
        tests/regional_families_test.c)
    target_link_libraries(actraiser_regional_families_test PRIVATE actraiser_regional_rules)
    target_include_directories(actraiser_regional_families_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_regional_families COMMAND actraiser_regional_families_test)

    add_executable(actraiser_scroll_cast_test tests/actraiser_scroll_cast_test.c
        src/actraiser/actraiser_scroll_cast.c
       )
    target_link_libraries(actraiser_scroll_cast_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_scroll_cast_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_scroll_cast COMMAND actraiser_scroll_cast_test)

    add_executable(actraiser_retry_test tests/actraiser_retry_test.c
        src/actraiser/actraiser_retry.c
       )
    target_link_libraries(actraiser_retry_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_retry_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_retry COMMAND actraiser_retry_test)

    add_executable(actraiser_town_wait_test tests/actraiser_town_wait_test.c
        src/actraiser/actraiser_town_wait.c
       )
    target_link_libraries(actraiser_town_wait_test PRIVATE
        actraiser_cpu_hle_test_support)
    target_include_directories(actraiser_town_wait_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_town_wait COMMAND actraiser_town_wait_test)

    add_executable(actraiser_fishing_test tests/actraiser_fishing_test.c
        src/actraiser/actraiser_fishing.c src/actraiser/actraiser_native_call.c
       )
    target_link_libraries(actraiser_fishing_test PRIVATE
        actraiser_cpu_hle_test_support)
    target_include_directories(actraiser_fishing_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_fishing COMMAND actraiser_fishing_test)

    add_executable(actraiser_development_test tests/actraiser_development_test.c
        src/actraiser/actraiser_development.c src/actraiser/actraiser_native_call.c
       )
    target_link_libraries(actraiser_development_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_development_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_development COMMAND actraiser_development_test)

    add_executable(actraiser_recovery_test tests/actraiser_recovery_test.c
        src/actraiser/actraiser_recovery.c src/actraiser/actraiser_native_call.c
       )
    target_link_libraries(actraiser_recovery_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_recovery_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_recovery COMMAND actraiser_recovery_test)

    add_executable(actraiser_angel_test tests/actraiser_angel_test.c
        src/actraiser/actraiser_angel.c src/actraiser/actraiser_native_call.c)
    target_link_libraries(actraiser_angel_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_angel_input)
    target_include_directories(actraiser_angel_test PRIVATE src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_angel COMMAND actraiser_angel_test)

    add_executable(actraiser_quake_test tests/actraiser_quake_test.c
        src/actraiser/actraiser_quake.c src/actraiser/actraiser_native_call.c
       )
    target_link_libraries(actraiser_quake_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_quake_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_quake COMMAND actraiser_quake_test)

    add_executable(actraiser_report_command_test tests/actraiser_report_command_test.c
        src/actraiser/actraiser_report_command.c src/actraiser/actraiser_native_call.c
       )
    target_link_libraries(actraiser_report_command_test PRIVATE
        actraiser_cpu_hle_test_support)
    target_include_directories(actraiser_report_command_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_report_command COMMAND actraiser_report_command_test)

    add_executable(actraiser_magic_gesture_test tests/actraiser_magic_gesture_test.c
        src/actraiser/actraiser_magic_gesture.c
       )
    target_link_libraries(actraiser_magic_gesture_test PRIVATE
        actraiser_cpu_hle_test_support)
    target_include_directories(actraiser_magic_gesture_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_magic_gesture COMMAND actraiser_magic_gesture_test)

    # Shared pure character-pack validation; all ordinary fixtures are synthetic.
    add_library(actraiser_ar2_master_test_support STATIC
        src/actraiser/actraiser_ar2_master_assets.c
        src/actraiser/actraiser_ar2_master_pack.c
        ${SNESRECOMP_RUNNER_ROOT}/src/support/sha256.c)
    target_link_libraries(actraiser_ar2_master_test_support PUBLIC actraiser_rom_decode_test_support)
    target_include_directories(actraiser_ar2_master_test_support PUBLIC
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_executable(actraiser_ar2_master_test tests/actraiser_ar2_master_test.c)
    target_link_libraries(actraiser_ar2_master_test PRIVATE actraiser_ar2_master_test_support)
    add_test(NAME actraiser_ar2_master COMMAND actraiser_ar2_master_test)
    add_executable(actraiser_ar2_master_runtime_test tests/actraiser_ar2_master_runtime_test.c
        src/actraiser/actraiser_rumble.c
        src/actraiser/actraiser_ar2_master.c
        src/actraiser/actraiser_ar2_master_presentation.c)
    target_link_libraries(actraiser_ar2_master_runtime_test PRIVATE actraiser_ar2_master_test_support)
    add_test(NAME actraiser_ar2_master_runtime COMMAND actraiser_ar2_master_runtime_test)

    add_executable(actraiser_speed_selector_test tests/actraiser_speed_selector_test.c
        src/actraiser/actraiser_speed_selector.c
       )
    target_link_libraries(actraiser_speed_selector_test PRIVATE
        actraiser_cpu_hle_test_support)
    target_include_directories(actraiser_speed_selector_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_speed_selector COMMAND actraiser_speed_selector_test)

    add_executable(actraiser_miracle_test
        tests/actraiser_miracle_test.c
        src/actraiser/actraiser_miracle.c
        src/actraiser/actraiser_native_call.c
       )
    target_link_libraries(actraiser_miracle_test PRIVATE
        actraiser_cpu_hle_test_support actraiser_regional_rules)
    target_include_directories(actraiser_miracle_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_miracle COMMAND actraiser_miracle_test)

    add_executable(actraiser_miracle_text_test tests/actraiser_miracle_text_test.c
        src/actraiser/actraiser_miracle_text.c)
    target_link_libraries(actraiser_miracle_text_test PRIVATE actraiser_regional_rules)
    target_include_directories(actraiser_miracle_text_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_miracle_text COMMAND actraiser_miracle_text_test)

    add_executable(actraiser_debug_state_test
        tests/debug_state_test.c
        src/dev/debug_state.c
    )
    target_include_directories(actraiser_debug_state_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_debug_state COMMAND actraiser_debug_state_test)

    # Shared instruction-exact arithmetic used by CPU-facing HLE wrappers.
    # Pin carry-in, carry-out, overflow, and packed-BCD adjustment directly.
    add_executable(actraiser_cpu_65816_math_test
        tests/cpu_65816_math_test.c
        src/actraiser/cpu_65816_math.c
    )
    target_include_directories(actraiser_cpu_65816_math_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_cpu_65816_math
        COMMAND actraiser_cpu_65816_math_test)

    # CPU-facing contract for the shared $00:84F3 save-checksum HLE. The
    # existing save-system suite pins the binary algorithm; this additionally
    # pins DP/register/P/RTL effects and the native decimal-mode edge.
    add_executable(actraiser_save_checksum_hle_test
        tests/actraiser_save_checksum_hle_test.c
        src/actraiser/actraiser_save_checksum.c
        src/actraiser/cpu_65816_math.c
    )
    target_link_libraries(actraiser_save_checksum_hle_test PRIVATE
        actraiser_hle_fatal_test_support actraiser_save_test_support)
    target_include_directories(actraiser_save_checksum_hle_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_save_checksum_hle
        COMMAND actraiser_save_checksum_hle_test)

    add_executable(actraiser_localization_text_test
        tests/actraiser_localization_text_test.c
        src/actraiser/actraiser_localization_text.c
        src/actraiser/actraiser_hud.c)
    add_executable(sim_menu_model_test
        tests/sim_menu_model_test.c src/sim/menu/sim_menu_model.c)
    target_include_directories(sim_menu_model_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sim_menu_model COMMAND sim_menu_model_test)
    add_executable(dialogue_pager_test tests/dialogue_pager_test.c)
    target_link_libraries(dialogue_pager_test PRIVATE actraiser_text_test_support)
    add_test(NAME dialogue_pager COMMAND dialogue_pager_test)
    add_executable(sim_menu_help_test tests/sim_menu_help_test.c
        src/sim/menu/sim_menu_help.c)
    target_link_libraries(sim_menu_help_test PRIVATE
        actraiser_text_test_support)
    target_include_directories(sim_menu_help_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sim_menu_help COMMAND sim_menu_help_test)
    add_executable(sim_menu_capture_test
        tests/sim_menu_capture_test.c src/sim/menu/sim_menu_capture.c)
    target_include_directories(sim_menu_capture_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(sim_menu_capture_test PRIVATE SDL3::SDL3)
    add_test(NAME sim_menu_capture COMMAND sim_menu_capture_test)

    add_executable(sim_menu_art_test tests/sim_menu_art_test.c src/sim/menu/sim_menu_art.c)
    target_include_directories(sim_menu_art_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME sim_menu_art COMMAND sim_menu_art_test)
    add_executable(present_sim_menu_test tests/present_sim_menu_test.c
        src/sim/menu/present_sim_menu.c src/sim/menu/sim_menu_model.c
        src/render/text_cell_composite.c src/render/localized_text_layout.c
        src/localization/ui_catalog.c)
    target_link_libraries(present_sim_menu_test PRIVATE actraiser_render_test_support)
    add_test(NAME present_sim_menu COMMAND present_sim_menu_test)
    add_executable(actraiser_sim_menu_test tests/actraiser_sim_menu_test.c
        src/actraiser/actraiser_sim_menu.c src/sim/menu/sim_menu_model.c
        src/sim/menu/sim_menu_help.c)
    target_link_libraries(actraiser_sim_menu_test PRIVATE
        actraiser_text_test_support)
    target_include_directories(actraiser_sim_menu_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_sim_menu COMMAND actraiser_sim_menu_test)
    target_include_directories(actraiser_localization_text_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_localization_text
        COMMAND actraiser_localization_text_test)

    add_executable(actraiser_localization_schedule_test
        tests/actraiser_localization_schedule_test.c
        src/sim/menu/sim_menu_model.c
        src/sim/menu/sim_menu_help.c
        src/actraiser/actraiser_localization_schedule.c
        src/actraiser/actraiser_miracle_text.c
        src/actraiser/actraiser_miracle_translation.c
        src/actraiser/actraiser_hud.c
        src/actraiser/actraiser_localization_runtime.c
        src/sim/menu/sim_menu_localization.c
        src/actraiser/actraiser_localization_world_navigation.c
        src/actraiser/actraiser_localization_credits.c
        src/actraiser/actraiser_localization_text.c
        src/actraiser/actraiser_localization_routes.c
        src/actraiser/actraiser_localization_compose_state.c
        src/actraiser/actraiser_localization_speed_text.c
        src/actraiser/actraiser_localization_grid.c
        src/actraiser/actraiser_localization_name_compose.c
        src/actraiser/actraiser_localization_text_normalize.c
        src/actraiser/actraiser_localization_text_style.c
        src/actraiser/actraiser_dialogue_window.c
        src/actraiser/actraiser_localization_fixed_text.c
        src/actraiser/actraiser_localization_hud.c
        src/actraiser/actraiser_localization_values.c
        src/actraiser/actraiser_localization_name_entry.c
        src/actraiser/actraiser_localization_art.c
        src/localization/dialogue_session.c
        src/actraiser/actraiser_dialogue_adapter.c
        src/localization/language_keyboard.c
        src/localization/language_contract.c
        src/localization/language_row_shape.c)
    target_link_libraries(actraiser_localization_schedule_test PRIVATE actraiser_localization_frame_test_support)
    target_link_libraries(actraiser_localization_schedule_test PRIVATE
        actraiser_regional_rules actraiser_save_test_support)
    target_include_directories(actraiser_localization_schedule_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_localization_schedule
        COMMAND actraiser_localization_schedule_test)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/localization-schedule-native")
    target_compile_definitions(actraiser_localization_schedule_test PRIVATE
        AR_TEST_NATIVE_FIXTURE_DIR="${CMAKE_CURRENT_BINARY_DIR}/localization-schedule-native")
    set_tests_properties(actraiser_localization_schedule PROPERTIES ENVIRONMENT
        "AR_LOCALIZATION_PACK=${CMAKE_SOURCE_DIR}/tests/fixtures/localization-schedule/pack.ini;AR_LOCALIZATION_NATIVE_PACK=${CMAKE_CURRENT_BINARY_DIR}/localization-schedule-native/pack.ini")

    # Exhaustive semantic grids plus the complete CPU-facing contracts for the
    # shared $03:9710 cell-to-mark-map index and $03:96EF traversal-predicate
    # HLEs. Raw-width and decimal-mode cases pin instruction-level edges too.
    add_executable(actraiser_cell_map_hle_test
        tests/actraiser_cell_map_hle_test.c
        src/actraiser/actraiser_cell_map.c
        src/actraiser/cpu_65816_math.c
    )
    target_link_libraries(actraiser_cell_map_hle_test PRIVATE
        actraiser_cpu_hle_test_support)
    target_include_directories(actraiser_cell_map_hle_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_cell_map_hle
        COMMAND actraiser_cell_map_hle_test)

    # Shared semantic town-metatile copy/draw-list execution plus the complete
    # CPU contracts for $03:9B5A, $03:9C43, and $03:A591.
    add_executable(actraiser_town_metatile_hle_test
        tests/actraiser_town_metatile_hle_test.c
        src/actraiser/actraiser_town_metatile.c
        src/actraiser/cpu_65816_math.c
    )
    target_link_libraries(actraiser_town_metatile_hle_test PRIVATE
        actraiser_cpu_hle_test_support)
    target_include_directories(actraiser_town_metatile_hle_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_town_metatile_hle
        COMMAND actraiser_town_metatile_hle_test)

    # Shared semantic town-structure step-program resolution/arming plus the
    # complete CPU contracts for rebuild $03:A4A8 and construction $03:A4B8.
    add_executable(actraiser_town_structure_steps_hle_test
        tests/actraiser_town_structure_steps_hle_test.c
        src/actraiser/actraiser_town_structure_steps.c
        src/actraiser/cpu_65816_math.c
    )
    target_link_libraries(actraiser_town_structure_steps_hle_test PRIVATE
        actraiser_cpu_hle_test_support)
    target_include_directories(actraiser_town_structure_steps_hle_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_town_structure_steps_hle
        COMMAND actraiser_town_structure_steps_hle_test)

    add_executable(actraiser_presentation_frame_generation_test
        tests/presentation_frame_generation_test.c
        src/present/presentation_frame_generation.c
    )
    target_include_directories(actraiser_presentation_frame_generation_test
        PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_presentation_frame_generation_test PRIVATE
        actraiser_math)
    add_test(NAME actraiser_presentation_frame_generation
        COMMAND actraiser_presentation_frame_generation_test)

    add_executable(actraiser_presentation_frame_generation_oracle_test
        tests/presentation_frame_generation_oracle_test.c
        src/present/presentation_frame_generation.c
    )
    target_include_directories(actraiser_presentation_frame_generation_oracle_test
        PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_presentation_frame_generation_oracle_test
        PRIVATE actraiser_math)
    add_test(NAME actraiser_presentation_frame_generation_oracle
        COMMAND actraiser_presentation_frame_generation_oracle_test)

    add_executable(actraiser_diorama_depth_shapes_test
        tests/diorama_depth_shapes_test.c
        src/diorama/diorama_depth_shapes.c
    )
    target_include_directories(actraiser_diorama_depth_shapes_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src/diorama)
    target_link_libraries(actraiser_diorama_depth_shapes_test PRIVATE
        actraiser_math)
    add_test(NAME actraiser_diorama_depth_shapes
        COMMAND actraiser_diorama_depth_shapes_test)

    add_executable(actraiser_diorama_gpu_policy_test tests/diorama_gpu_policy_test.c)
    target_include_directories(actraiser_diorama_gpu_policy_test PRIVATE src tests
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_diorama_gpu_policy COMMAND actraiser_diorama_gpu_policy_test)

    add_executable(actraiser_diorama_bg_decode_test tests/diorama_bg_decode_test.c)
    target_include_directories(actraiser_diorama_bg_decode_test PRIVATE src tests
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_diorama_bg_decode COMMAND actraiser_diorama_bg_decode_test)

    add_executable(actraiser_diorama_frame_generation_test
        tests/diorama_frame_generation_test.c
        src/diorama/diorama_trunk_guard.c src/diorama/diorama_trunk_guard_layout.c
        src/action/action_voxel.c
        src/diorama/diorama_capture_blend.c
        src/action/action_effect_masks.c
        src/render/cloud_material.c
        src/diorama/diorama_projection.c
        src/diorama/diorama_depth_shapes.c
        src/render/scene3d_math.c
        src/platform/sdl/action_scene_pass_sdl.c
        src/render/gpu_compile_log.c
        src/platform/sdl/diorama_frame_generation_sdl.c
        src/app/frame_trace.c src/host/atomic_replace.c src/platform/sdl/diagnostic_writer_sdl.c
        src/platform/sdl/action_effect_source_sdl.c
        src/platform/sdl/gpu_block_motion_sdl.c
        src/platform/sdl/gpu_global_motion_sdl.c
        src/platform/sdl/gpu_frame_handoff_sdl.c
        src/present/presentation_frame_generation.c
        src/platform/sdl/presentation_geometry_sdl.c
        src/render/presentation_layout.c
    )
    add_executable(actraiser_gpu_frame_handoff_test
        tests/gpu_frame_handoff_test.c
        src/platform/sdl/gpu_frame_handoff_sdl.c
        src/platform/sdl/action_scene_pass_sdl.c
        src/render/gpu_compile_log.c)
    target_include_directories(actraiser_gpu_frame_handoff_test PRIVATE src tests)
    target_link_libraries(actraiser_gpu_frame_handoff_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_gpu_frame_handoff COMMAND actraiser_gpu_frame_handoff_test)
    add_test(NAME actraiser_gpu_frame_handoff_worker
        COMMAND actraiser_gpu_frame_handoff_test --worker)
    set_tests_properties(actraiser_gpu_frame_handoff actraiser_gpu_frame_handoff_worker
        PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)

    add_executable(actraiser_action_scene_pass_gpu_test
        tests/action_scene_pass_gpu_test.c
        src/platform/sdl/action_scene_pass_sdl.c
        src/render/gpu_compile_log.c
        src/platform/sdl/gpu_global_motion_sdl.c
        src/present/presentation_frame_generation.c
        src/diorama/diorama_projection.c
        src/diorama/diorama_depth_shapes.c
        src/render/scene3d_math.c)
    target_include_directories(actraiser_action_scene_pass_gpu_test PRIVATE src tests)
    target_link_libraries(actraiser_action_scene_pass_gpu_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_action_scene_pass_gpu COMMAND actraiser_action_scene_pass_gpu_test)
    set_tests_properties(actraiser_action_scene_pass_gpu PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(actraiser_diorama_depth_pass_gpu_test
        tests/diorama_depth_pass_gpu_test.c
        ${AR_DIORAMA_DEPTH_GPU_SOURCES}
        src/render/gpu_compile_log.c)
    target_include_directories(actraiser_diorama_depth_pass_gpu_test PRIVATE src tests)
    target_link_libraries(actraiser_diorama_depth_pass_gpu_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_diorama_depth_pass_gpu COMMAND actraiser_diorama_depth_pass_gpu_test)
    set_tests_properties(actraiser_diorama_depth_pass_gpu PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(actraiser_diorama_depth_alpha_gpu_test
        tests/diorama_depth_alpha_gpu_test.c ${AR_DIORAMA_DEPTH_GPU_SOURCES}
        src/render/gpu_compile_log.c)
    target_include_directories(actraiser_diorama_depth_alpha_gpu_test PRIVATE src tests)
    target_link_libraries(actraiser_diorama_depth_alpha_gpu_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_diorama_depth_alpha_gpu COMMAND actraiser_diorama_depth_alpha_gpu_test)
    set_tests_properties(actraiser_diorama_depth_alpha_gpu PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(actraiser_diorama_depth_alpha_util_test
        tests/diorama_depth_alpha_util_test.c)
    target_include_directories(actraiser_diorama_depth_alpha_util_test PRIVATE src tests)
    target_link_libraries(actraiser_diorama_depth_alpha_util_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_diorama_depth_alpha_util COMMAND actraiser_diorama_depth_alpha_util_test)
    add_executable(actraiser_diorama_depth_alpha_targets_gpu_test
        tests/diorama_depth_alpha_targets_gpu_test.c
        tests/diorama_depth_alpha_legacy_fixture.c
        ${AR_DIORAMA_DEPTH_GPU_SOURCES} src/render/gpu_compile_log.c)
    target_include_directories(actraiser_diorama_depth_alpha_targets_gpu_test PRIVATE src tests)
    target_link_libraries(actraiser_diorama_depth_alpha_targets_gpu_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_diorama_depth_alpha_targets_gpu COMMAND actraiser_diorama_depth_alpha_targets_gpu_test)
    set_tests_properties(actraiser_diorama_depth_alpha_targets_gpu PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(actraiser_diorama_depth_material_gpu_test
        tests/diorama_depth_material_gpu_test.c
        ${AR_DIORAMA_DEPTH_GPU_SOURCES}
        src/platform/sdl/diorama_effect_backend_sdl.c
        src/render/gpu_compile_log.c src/app/session_fatal.c)
    target_include_directories(actraiser_diorama_depth_material_gpu_test PRIVATE src tests)
    target_link_libraries(actraiser_diorama_depth_material_gpu_test PRIVATE
        actraiser_render_sdl_test_support SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_diorama_depth_material_gpu COMMAND actraiser_diorama_depth_material_gpu_test)
    add_test(NAME actraiser_diorama_depth_material_hybrid_gpu
        COMMAND actraiser_diorama_depth_material_gpu_test --hybrid)
    set_tests_properties(actraiser_diorama_depth_material_gpu actraiser_diorama_depth_material_hybrid_gpu
        PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(actraiser_diorama_depth_sink_gpu_test
        tests/diorama_depth_sink_gpu_test.c
        ${AR_DIORAMA_DEPTH_GPU_SOURCES}
        src/platform/sdl/diorama_depth_sink_sdl.c src/render/gpu_compile_log.c)
    target_include_directories(actraiser_diorama_depth_sink_gpu_test PRIVATE src tests)
    target_link_libraries(actraiser_diorama_depth_sink_gpu_test PRIVATE
        actraiser_render_sdl_test_support SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_diorama_depth_sink_gpu COMMAND actraiser_diorama_depth_sink_gpu_test)
    add_test(NAME actraiser_diorama_depth_sink_hybrid_gpu
        COMMAND actraiser_diorama_depth_sink_gpu_test --hybrid)
    set_tests_properties(actraiser_diorama_depth_sink_gpu actraiser_diorama_depth_sink_hybrid_gpu
        PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(actraiser_scenery_depth_test
        tests/scenery_depth_test.c src/diorama/diorama_edge_aa.c)
    target_include_directories(actraiser_scenery_depth_test PRIVATE src tests)
    target_link_libraries(actraiser_scenery_depth_test PRIVATE actraiser_math)
    add_test(NAME actraiser_scenery_depth COMMAND actraiser_scenery_depth_test)
    add_executable(actraiser_diorama_bg_gpu_test
        tests/diorama_bg_gpu_test.c src/platform/sdl/diorama_bg_gpu_sdl.c
        src/app/session_fatal.c
        src/render/gpu_compile_log.c
        src/platform/sdl/presentation_geometry_sdl.c src/render/presentation_layout.c)
    add_executable(actraiser_diorama_trunk_gpu_test tests/diorama_trunk_gpu_test.c
        src/platform/sdl/diorama_trunk_gpu_sdl.c src/action/action_trunk.c
        src/action/action_room_scene.c src/diorama/diorama_layer_order.c
        src/render/gpu_compile_log.c src/platform/sdl/presentation_geometry_sdl.c src/render/presentation_layout.c)
    target_include_directories(actraiser_diorama_trunk_gpu_test PRIVATE src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_diorama_trunk_gpu_test PRIVATE
        actraiser_render_sdl_test_support actraiser_rom_decode_test_support SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_diorama_trunk_gpu COMMAND actraiser_diorama_trunk_gpu_test)
    set_tests_properties(actraiser_diorama_trunk_gpu PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
    add_executable(actraiser_gpu_block_motion_test
        tests/gpu_block_motion_test.c src/platform/sdl/gpu_block_motion_sdl.c
        src/render/gpu_compile_log.c
        src/present/presentation_frame_generation.c)
    add_executable(actraiser_gpu_global_motion_test
        tests/gpu_global_motion_test.c src/platform/sdl/gpu_global_motion_sdl.c
        src/render/gpu_compile_log.c src/present/presentation_frame_generation.c)
    target_include_directories(actraiser_gpu_global_motion_test PRIVATE src tests)
    target_link_libraries(actraiser_gpu_global_motion_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_gpu_global_motion COMMAND actraiser_gpu_global_motion_test)
    set_tests_properties(actraiser_gpu_global_motion PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    target_include_directories(actraiser_gpu_block_motion_test PRIVATE src)
    target_link_libraries(actraiser_gpu_block_motion_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_gpu_block_motion COMMAND actraiser_gpu_block_motion_test)
    set_tests_properties(actraiser_gpu_block_motion PROPERTIES SKIP_RETURN_CODE 77
        ENVIRONMENT "AR_GPU_ACTOR_STATIONARY_REJECT=0" TIMEOUT 60)
    add_test(NAME actraiser_gpu_block_motion_stationary COMMAND actraiser_gpu_block_motion_test)
    set_tests_properties(actraiser_gpu_block_motion_stationary PROPERTIES SKIP_RETURN_CODE 77
        ENVIRONMENT "AR_GPU_ACTOR_STATIONARY_REJECT=1" TIMEOUT 60)
    add_executable(actraiser_gpu_motion_layers_test tests/gpu_motion_layers_test.c
        src/platform/sdl/gpu_global_motion_sdl.c src/platform/sdl/gpu_block_motion_sdl.c
        src/platform/sdl/gpu_frame_handoff_sdl.c src/platform/sdl/action_scene_pass_sdl.c
        src/render/gpu_compile_log.c)
    target_include_directories(actraiser_gpu_motion_layers_test PRIVATE src tests)
    target_link_libraries(actraiser_gpu_motion_layers_test PRIVATE SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_gpu_motion_layers COMMAND actraiser_gpu_motion_layers_test)
    set_tests_properties(actraiser_gpu_motion_layers PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    target_include_directories(actraiser_diorama_bg_gpu_test PRIVATE src)
    target_link_libraries(actraiser_diorama_bg_gpu_test PRIVATE
        actraiser_render_sdl_test_support SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_diorama_bg_gpu COMMAND actraiser_diorama_bg_gpu_test)
    set_tests_properties(actraiser_diorama_bg_gpu PROPERTIES SKIP_RETURN_CODE 77
        ENVIRONMENT "AR_GPU_BG_DECODE=fragment" TIMEOUT 30)
    add_test(NAME actraiser_diorama_bg_gpu_native COMMAND actraiser_diorama_bg_gpu_test)
    set_tests_properties(actraiser_diorama_bg_gpu_native PROPERTIES SKIP_RETURN_CODE 77
        ENVIRONMENT "AR_GPU_BG_DECODE=native" TIMEOUT 30)
    target_link_libraries(actraiser_diorama_frame_generation_test PRIVATE
        actraiser_render_sdl_test_support)
    target_include_directories(actraiser_diorama_frame_generation_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_diorama_frame_generation_test PRIVATE
        SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_diorama_frame_generation
        COMMAND actraiser_diorama_frame_generation_test)
    set_tests_properties(actraiser_diorama_frame_generation PROPERTIES
        ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy")
    add_test(NAME actraiser_diorama_frame_generation_compute
        COMMAND actraiser_diorama_frame_generation_test)
    set_tests_properties(actraiser_diorama_frame_generation_compute PROPERTIES
        ENVIRONMENT "SDL_AUDIODRIVER=dummy;AR_REQUIRE_GPU_RENDERER=1;AR_GPU_BG_MOTION=validate"
        SKIP_RETURN_CODE 77)
    add_test(NAME actraiser_diorama_frame_generation_owned
        COMMAND actraiser_diorama_frame_generation_test)
    set_tests_properties(actraiser_diorama_frame_generation_owned PROPERTIES
        ENVIRONMENT "SDL_AUDIODRIVER=dummy;AR_REQUIRE_GPU_RENDERER=1;AR_GPU_BG_MOTION=owned"
        SKIP_RETURN_CODE 77)
    foreach(handoff IN ITEMS unpack all)
        add_test(NAME actraiser_diorama_frame_generation_native_${handoff}
            COMMAND actraiser_diorama_frame_generation_test)
        set_tests_properties(actraiser_diorama_frame_generation_native_${handoff} PROPERTIES
            ENVIRONMENT "SDL_AUDIODRIVER=dummy;AR_REQUIRE_GPU_RENDERER=1;AR_GPU_BG_MOTION=owned;AR_GPU_FRAME_HANDOFF=${handoff}"
            SKIP_RETURN_CODE 77)
    endforeach()
    add_test(NAME actraiser_diorama_frame_generation_resident
        COMMAND actraiser_diorama_frame_generation_test)
    set_tests_properties(actraiser_diorama_frame_generation_resident PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 30
        FAIL_REGULAR_EXPRESSION "unpack-frames=[1-9];atlas-output-bytes=[1-9]"
        ENVIRONMENT "AR_REQUIRE_GPU_RENDERER=1;AR_GPU_BG_MOTION=owned;AR_GPU_FRAME_HANDOFF=all;AR_GPU_EFFECT_PROJECTION=resident;AR_GPU_DIRECT_LAYERS=auto")
    add_test(NAME actraiser_diorama_frame_generation_packed
        COMMAND actraiser_diorama_frame_generation_test)
    set_tests_properties(actraiser_diorama_frame_generation_packed PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 30
        FAIL_REGULAR_EXPRESSION "unpack-frames=[1-9];atlas-output-bytes=[1-9]"
        ENVIRONMENT "AR_REQUIRE_GPU_RENDERER=1;AR_GPU_BG_MOTION=owned;AR_GPU_FRAME_HANDOFF=all;AR_GPU_EFFECT_PROJECTION=resident;AR_GPU_DIRECT_LAYERS=auto;AR_GPU_EFFECT_PACKING=1")
    add_test(NAME actraiser_diorama_frame_generation_direct_layers COMMAND actraiser_diorama_frame_generation_test)
    set_tests_properties(actraiser_diorama_frame_generation_direct_layers PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 60
        ENVIRONMENT "AR_REQUIRE_GPU_RENDERER=1;AR_GPU_BG_MOTION=owned;AR_GPU_FRAME_HANDOFF=all;AR_GPU_EFFECT_PROJECTION=resident;AR_GPU_DIRECT_LAYERS=1")
    add_test(NAME actraiser_diorama_frame_generation_atlas COMMAND actraiser_diorama_frame_generation_test)
    set_tests_properties(actraiser_diorama_frame_generation_atlas PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 60
        ENVIRONMENT "AR_REQUIRE_GPU_RENDERER=1;AR_GPU_BG_MOTION=owned;AR_GPU_FRAME_HANDOFF=all;AR_GPU_EFFECT_PROJECTION=resident;AR_GPU_DIRECT_LAYERS=0")
    # The exact shortcuts default on for Metal/Vulkan; keep an explicit
    # reference-path run so both policies stay covered by the same test.
    add_test(NAME actraiser_diorama_frame_generation_reference_shortcuts
        COMMAND actraiser_diorama_frame_generation_test)
    set_tests_properties(actraiser_diorama_frame_generation_reference_shortcuts PROPERTIES
        ENVIRONMENT "SDL_AUDIODRIVER=dummy;AR_REQUIRE_GPU_RENDERER=1;AR_GPU_BG_MOTION=owned;AR_GPU_FRAME_HANDOFF=all;AR_GPU_CAMERA_MOTION_BOUND=0;AR_GPU_ACTOR_STATIONARY_REJECT=0;AR_GPU_EFFECT_BATCHING=0"
        SKIP_RETURN_CODE 77 TIMEOUT 30)
    add_test(NAME actraiser_diorama_frame_generation_camera_bound
        COMMAND actraiser_diorama_frame_generation_test)
    set_tests_properties(actraiser_diorama_frame_generation_camera_bound PROPERTIES
        ENVIRONMENT "SDL_AUDIODRIVER=dummy;AR_REQUIRE_GPU_RENDERER=1;AR_GPU_BG_MOTION=owned;AR_GPU_FRAME_HANDOFF=all;AR_GPU_CAMERA_MOTION_BOUND=1"
        SKIP_RETURN_CODE 77 TIMEOUT 30)
    add_test(NAME actraiser_diorama_frame_generation_gpu
        COMMAND actraiser_diorama_frame_generation_test)
    set_tests_properties(actraiser_diorama_frame_generation_gpu PROPERTIES
        ENVIRONMENT "SDL_AUDIODRIVER=dummy;AR_REQUIRE_GPU_RENDERER=1"
        SKIP_RETURN_CODE 77)

    # Production renderer/backend contract: compile the shipped vertex and
    # fragment shaders, build the real D32 pipelines, submit occluded geometry,
    # and read the cycled SDL_GPU target back through its SDL_Texture wrapper.
    # A host with no GPU renderer skips; Metal/Vulkan/D3D12 runners exercise
    # their native shader blob and synchronization path.
    add_executable(actraiser_sim3d_depth_pass_gpu_test
        src/sim/sim3d/sim3d_mesh_set.c
        tests/sim3d_depth_pass_gpu_test.c
        src/sim/world_nav/present_world_nav_geometry.c
        src/platform/sdl/sim3d_depth_pass_sdl.c
        src/render/gpu_compile_log.c
        src/platform/sdl/sim3d_depth_pass_pipelines_sdl.c
        src/platform/sdl/sim3d_depth_pass_meshes_sdl.c
    )
    target_link_libraries(actraiser_sim3d_depth_pass_gpu_test PRIVATE
        actraiser_render_sdl_test_support actraiser_scene_math_test_support)
    target_include_directories(actraiser_sim3d_depth_pass_gpu_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests/support)
    target_compile_definitions(actraiser_sim3d_depth_pass_gpu_test PRIVATE
        AR_SIM3D_DEPTH_TEST_REFERENCE=1)
    target_link_libraries(actraiser_sim3d_depth_pass_gpu_test PRIVATE
        SDL3::SDL3 actraiser_math)
    add_test(NAME actraiser_sim3d_depth_pass_gpu
        COMMAND actraiser_sim3d_depth_pass_gpu_test)
    set_tests_properties(actraiser_sim3d_depth_pass_gpu PROPERTIES
        ENVIRONMENT "SDL_AUDIODRIVER=dummy"
        SKIP_RETURN_CODE 77)

    add_executable(actraiser_church_art_test tests/church_art_test.c src/sim/church/church_art.c)
    target_include_directories(actraiser_church_art_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests)
    add_test(NAME actraiser_church_art COMMAND actraiser_church_art_test)

    add_executable(actraiser_present_church_test
        tests/present_church_test.c src/sim/church/present_church.c)
    target_link_libraries(actraiser_present_church_test PRIVATE actraiser_render_test_support)
    target_include_directories(actraiser_present_church_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    add_test(NAME actraiser_present_church COMMAND actraiser_present_church_test)

    add_executable(actraiser_church_capture_test
        tests/actraiser_church_capture_test.c
        src/actraiser/actraiser_church_capture.c
        src/actraiser/actraiser_sprite_ownership.c)
    target_include_directories(actraiser_church_capture_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_church_capture COMMAND actraiser_church_capture_test)

    add_executable(actraiser_church_lighting_test
        tests/church_lighting_test.c src/sim/church/church_lighting.c)
    target_link_libraries(actraiser_church_lighting_test PRIVATE
        actraiser_scene_math_test_support actraiser_math)
    target_include_directories(actraiser_church_lighting_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_church_lighting COMMAND actraiser_church_lighting_test)

    add_executable(actraiser_church_exterior_test
        tests/church_exterior_test.c src/sim/church/church_exterior.c
        src/sim/voxels/sim_background_voxel_model_cache.c
        src/sim/voxels/sim_background_voxel_lighting.c
        src/sim/voxels/sim_background_voxel_surface.c
        src/sim/voxels/sim_background_voxel_biome.c
        src/sim/voxels/sim_background_voxel_proportions.c)
    target_link_libraries(actraiser_church_exterior_test PRIVATE
        actraiser_town_model_test_support actraiser_math)
    target_include_directories(actraiser_church_exterior_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(actraiser_church_exterior_test PRIVATE AR_SIM3D_TERRAIN_ELEVATION=1)
    add_test(NAME actraiser_church_exterior COMMAND actraiser_church_exterior_test)

    add_executable(actraiser_church_landscape_test
        tests/church_landscape_test.c src/sim/church/church_landscape.c)
    target_link_libraries(actraiser_church_landscape_test PRIVATE actraiser_math)
    target_include_directories(actraiser_church_landscape_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_church_landscape COMMAND actraiser_church_landscape_test)

    add_executable(actraiser_church_detail_test tests/church_detail_test.c
        src/sim/church/church_detail.c)
    target_link_libraries(actraiser_church_detail_test PRIVATE actraiser_math)
    target_include_directories(actraiser_church_detail_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_church_detail COMMAND actraiser_church_detail_test)

    # Opt-in ROM-free review window for the church interior prototype.
    add_executable(actraiser_church_preview
        tools/church_preview.c src/sim/church/church_detail.c src/sim/church/church_scene.c
        src/sim/mountains/sim_background_mountain_render.c
        src/sim/mountains/sim_background_mountain_mesh.c
        src/sim/mountains/sim_background_mountain_objects.c
        src/sim/voxels/sim_background_voxel_lod.c
        src/sim/church/church_lighting.c src/sim/church/church_exterior.c
        src/sim/voxels/sim_background_voxel_project.c
        src/platform/sdl/sim3d_depth_pass_sdl.c
        src/render/gpu_compile_log.c
        src/platform/sdl/sim3d_depth_pass_pipelines_sdl.c
        src/platform/sdl/sim3d_depth_pass_meshes_sdl.c
        src/sim/voxels/sim_background_voxel_model_cache.c
        src/sim/voxels/sim_background_voxel_lighting.c
        src/sim/voxels/sim_background_voxel_surface.c
        src/sim/voxels/sim_background_voxel_biome.c
        src/sim/voxels/sim_background_voxel_palette.c
        src/sim/voxels/sim_background_voxel_proportions.c)
    target_link_libraries(actraiser_church_preview PRIVATE
        actraiser_render_sdl_test_support actraiser_scene_math_test_support
        actraiser_town_model_test_support SDL3::SDL3 actraiser_math)
    target_include_directories(actraiser_church_preview PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(actraiser_church_preview PRIVATE
        AR_SIM3D_TERRAIN_ELEVATION=${AR_SIM3D_TERRAIN_ELEVATION_VALUE})

    add_test(NAME actraiser_church_scene_gpu COMMAND actraiser_church_preview --verify)
    set_tests_properties(actraiser_church_scene_gpu PROPERTIES SKIP_RETURN_CODE 77)

    # Opt-in architectural benchmark; not used by shipping game views.
    add_executable(actraiser_model_projection_benchmark
        tools/benchmark_model_projection.c
        src/sim/world_nav/present_world_nav_geometry.c
        src/platform/sdl/sim3d_depth_pass_sdl.c
        src/render/gpu_compile_log.c
        src/platform/sdl/sim3d_depth_pass_pipelines_sdl.c
        src/platform/sdl/sim3d_depth_pass_meshes_sdl.c
        src/platform/sdl/parallel_work_sdl.c
        src/platform/sdl/host_clock_sdl.c
        src/sim/voxels/sim_background_voxel_model_cache.c
        src/sim/voxels/sim_background_voxel_lighting.c
        src/sim/voxels/sim_background_voxel_surface.c
        src/sim/voxels/sim_background_voxel_biome.c
        src/sim/voxels/sim_background_voxel_palette.c
        src/sim/voxels/sim_background_voxel_proportions.c
        src/sim/world_nav/sim_world_navigation_globe.c)
    target_link_libraries(actraiser_model_projection_benchmark PRIVATE
        actraiser_render_sdl_test_support actraiser_scene_math_test_support actraiser_town_model_test_support)
    target_include_directories(actraiser_model_projection_benchmark PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests/support ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_compile_definitions(actraiser_model_projection_benchmark PRIVATE
        AR_SIM3D_DEPTH_TEST_REFERENCE=1)
    target_link_libraries(actraiser_model_projection_benchmark PRIVATE SDL3::SDL3 actraiser_math)

    # Geometry of the framebuffer margin-gap
    # fill. Pure, so it needs neither SDL nor the PPU.
    add_executable(actraiser_ws_gap_test
        tests/actraiser_ws_gap_test.c
        src/actraiser/enhancements/actraiser_ws_gap.c
    )
    target_include_directories(actraiser_ws_gap_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/actraiser
    )
    add_test(NAME actraiser_ws_gap COMMAND actraiser_ws_gap_test)

    # BG2 valid-span classification and the
    # skybox quad's UV range, including the no-op guarantee that a padded
    # margin reproduces the pre-fix UV values exactly, and the raster hold
    # with the room-scene camera probe that feeds it.
    add_executable(actraiser_diorama_skybox_uv_test
        tests/diorama_skybox_uv_test.c
        src/diorama/diorama_skybox_uv.c
        src/action/action_bg_plan.c
        src/action/action_room_scene.c
    )
    target_include_directories(actraiser_diorama_skybox_uv_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/diorama
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_diorama_skybox_uv_test PRIVATE
        actraiser_math actraiser_rom_decode_test_support)
    add_test(NAME actraiser_diorama_skybox_uv
        COMMAND actraiser_diorama_skybox_uv_test)

    # The action OBJ apron channel: where the two resolve bands sit in surface
    # columns, what is admitted into them, and the capacity's overflow
    # accounting. The negative property (an apron column is NEVER a display
    # column) is what the phase's byte-identity gate rests on.
    add_executable(actraiser_action_obj_apron_test
        tests/action_obj_apron_test.c
        src/action/action_obj_apron.c
    )
    target_include_directories(actraiser_action_obj_apron_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/action
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_action_obj_apron
        COMMAND actraiser_action_obj_apron_test)

    # Shared PPU priority-band routing and captured diorama plane masks.
    add_executable(actraiser_diorama_capture_test
        tests/diorama_capture_test.c src/diorama/diorama_capture.c)
    target_include_directories(actraiser_diorama_capture_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_diorama_capture COMMAND actraiser_diorama_capture_test)

    add_executable(actraiser_death_heim_hub_test
        tests/actraiser_death_heim_hub_test.c
        src/actraiser/enhancements/actraiser_death_heim_hub.c
        src/action/action_obj_apron.c
        src/diorama/diorama_layer_order.c)
    target_include_directories(actraiser_death_heim_hub_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/recomp
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    target_link_libraries(actraiser_death_heim_hub_test PRIVATE actraiser_math)
    add_test(NAME actraiser_death_heim_hub COMMAND actraiser_death_heim_hub_test)

    # Which captured layers are half-added with the subscreen and carry 50% alpha.
    add_executable(actraiser_diorama_capture_blend_test
        tests/diorama_capture_blend_test.c
        src/diorama/diorama_capture_blend.c
    )
    target_include_directories(actraiser_diorama_capture_blend_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/diorama
    )
    add_test(NAME actraiser_diorama_capture_blend
        COMMAND actraiser_diorama_capture_blend_test)

    # The final arena's atmosphere uses exactly its authentic native rows.
    add_executable(actraiser_diorama_death_heim_nebula_window_test
        tests/diorama_death_heim_nebula_window_test.c
    )
    target_include_directories(actraiser_diorama_death_heim_nebula_window_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    target_link_libraries(actraiser_diorama_death_heim_nebula_window_test PRIVATE actraiser_math)
    add_test(NAME actraiser_diorama_death_heim_nebula_window
        COMMAND actraiser_diorama_death_heim_nebula_window_test)

    # Preserve ordinary source triangles outside grounded desert columns.
    add_executable(actraiser_diorama_desert_column_source_test
        tests/diorama_desert_column_source_test.c
    )
    target_include_directories(actraiser_diorama_desert_column_source_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    target_link_libraries(actraiser_diorama_desert_column_source_test PRIVATE actraiser_math)
    add_test(NAME actraiser_diorama_desert_column_source
        COMMAND actraiser_diorama_desert_column_source_test)

    # Finite Marahna terminal ink: exact source overlap and corner ownership.
    add_executable(actraiser_diorama_jungle_terminal_test
        tests/diorama_jungle_terminal_test.c
    )
    target_include_directories(actraiser_diorama_jungle_terminal_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    target_link_libraries(actraiser_diorama_jungle_terminal_test PRIVATE actraiser_math)
    add_test(NAME actraiser_diorama_jungle_terminal
        COMMAND actraiser_diorama_jungle_terminal_test)

    # Coarse alpha-occupancy mesh filtering for sparse diorama object planes.
    # Pure -- verifies pitch handling, conservative dilation, and the grid's
    # six-indices-per-cell compaction contract.
    add_executable(actraiser_diorama_coverage_test
        tests/diorama_coverage_test.c
    )
    target_include_directories(actraiser_diorama_coverage_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_diorama_coverage
        COMMAND actraiser_diorama_coverage_test)

    # Screen-space coverage fringe for tilted diorama plane boundaries. Pure --
    # pins outward miters, transparent outer coverage, valid texel-centre UVs,
    # and selective edge ownership for attached geometry.
    add_executable(actraiser_diorama_edge_aa_test
        tests/diorama_edge_aa_test.c
        src/diorama/diorama_edge_aa.c
    )
    target_include_directories(actraiser_diorama_edge_aa_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    target_link_libraries(actraiser_diorama_edge_aa_test PRIVATE
        actraiser_math)
    add_test(NAME actraiser_diorama_edge_aa
        COMMAND actraiser_diorama_edge_aa_test)

    # Shared projected aperture for BG planes authored in front of the focal
    # playfield. Pure -- verifies exact boundary ownership, a smooth interior
    # transition, and preservation of the layer's UV/colour payload.
    add_executable(actraiser_diorama_aperture_test
        tests/diorama_aperture_test.c
        src/diorama/diorama_aperture.c
    )
    target_include_directories(actraiser_diorama_aperture_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    target_link_libraries(actraiser_diorama_aperture_test PRIVATE
        actraiser_math)
    add_test(NAME actraiser_diorama_aperture
        COMMAND actraiser_diorama_aperture_test)

    # Adaptive grouping policy for authored stack/voxel copies. Pure -- pins
    # indexed bounds, source-resolution gating, and the raster-cost threshold.
    add_executable(actraiser_diorama_stack_group_test
        tests/diorama_stack_group_test.c
        src/diorama/diorama_stack_group.c
    )
    target_include_directories(actraiser_diorama_stack_group_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_diorama_stack_group
        COMMAND actraiser_diorama_stack_group_test)

    # F3/F4 (handback 2026-07-26): per-room ($18,$19) layer z/alpha overrides.
    # Pure -- no SDL, no PPU, no file I/O.
    add_executable(actraiser_diorama_layer_order_test
        tests/diorama_layer_order_test.c
        src/diorama/diorama_layer_order.c
    )
    target_include_directories(actraiser_diorama_layer_order_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/diorama
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_diorama_layer_order
        COMMAND actraiser_diorama_layer_order_test)

    # Persistence has no renderer dependency; exercise real files and failed replacement.
    add_executable(actraiser_diorama_layer_manifest_test
        tests/diorama_layer_manifest_test.c
        src/diorama/diorama_layer_manifest.c
        src/diorama/diorama_layer_order.c
        src/host/atomic_replace.c)
    target_include_directories(actraiser_diorama_layer_manifest_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(actraiser_diorama_layer_manifest_test PRIVATE snesrecomp::sdk)
    add_test(NAME actraiser_diorama_layer_manifest COMMAND actraiser_diorama_layer_manifest_test)

    add_executable(actraiser_action_scene_snapshot_test
        tests/action_scene_snapshot_test.c src/action/action_scene_snapshot.c)
    target_include_directories(actraiser_action_scene_snapshot_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_action_scene_snapshot COMMAND actraiser_action_scene_snapshot_test)

    # Native half of the editor's WASM comparison gate; accepts portable scenes,
    # never reads the ROM or starts gameplay.
    add_executable(actraiser_action_scene_replay
        tools/action_editor/replay_scene.c src/action/action_scene_snapshot.c
        src/action/action_room_scene.c)
    target_link_libraries(actraiser_action_scene_replay PRIVATE actraiser_rom_decode_test_support)
    target_include_directories(actraiser_action_scene_replay PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})

    # ROM backdrop HLE uses the stock asset script and compressed-asset format.
    # This exercises command inheritance plus literal/back-reference decoding
    # with synthetic data, so no copyrighted ROM is required by the suite. The
    # binary also accepts an optional local ROM path for a 98-source census.
    add_executable(actraiser_diorama_rom_backdrop_test
        tests/diorama_rom_backdrop_test.c
        src/action/action_room_scene.c
        src/diorama/diorama_rom_backdrop.c
    )
    target_link_libraries(actraiser_diorama_rom_backdrop_test PRIVATE
        actraiser_rom_decode_test_support)
    target_include_directories(actraiser_diorama_rom_backdrop_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/diorama
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_diorama_rom_backdrop
        COMMAND actraiser_diorama_rom_backdrop_test)

    # Shared byte-exact Quintet LZSS core used by both immutable host assets
    # and the formal $02:C5C9 CPU HLE. Pins bit phases, dictionary overlap,
    # truncation, and the native scratch metadata without requiring the ROM.
    add_executable(actraiser_quintet_lzss_test
        tests/quintet_lzss_test.c
    )
    target_link_libraries(actraiser_quintet_lzss_test PRIVATE
        actraiser_rom_decode_test_support)
    target_include_directories(actraiser_quintet_lzss_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_quintet_lzss
        COMMAND actraiser_quintet_lzss_test)

    add_executable(actraiser_ar2_world_test
        tests/ar2_world_test.c src/actraiser2/module/ar2_world.c)
    target_include_directories(actraiser_ar2_world_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_ar2_world COMMAND actraiser_ar2_world_test)

    add_executable(actraiser_ar2_world_atlas_test
        tests/ar2_world_atlas_test.c
    )
    target_link_libraries(actraiser_ar2_world_atlas_test PRIVATE
        actraiser_ar2_world_test_support)
    target_include_directories(actraiser_ar2_world_atlas_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME actraiser_ar2_world_atlas
        COMMAND actraiser_ar2_world_atlas_test)

    # CPU-facing contract for the $02:C5C9 whole-body HLE: output and ring
    # bytes plus all caller-visible DP scratch, registers, and RTL stack pop.
    add_executable(actraiser_lzss_hle_test
        tests/actraiser_lzss_hle_test.c
        src/actraiser/actraiser_lzss.c
    )
    target_link_libraries(actraiser_lzss_hle_test PRIVATE
        actraiser_rom_decode_test_support)
    target_link_libraries(actraiser_lzss_hle_test PRIVATE
        actraiser_hle_fatal_test_support)
    target_include_directories(actraiser_lzss_hle_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_lzss_hle
        COMMAND actraiser_lzss_hle_test)

    # The in-game layer editor's row model and strategy authoring. Pure for the
    # same reason the depth shapes are: the overlay that consumes it is SDL, and
    # its test target deliberately does not link diorama.c.
    add_executable(actraiser_diorama_layer_editor_test
        tests/diorama_layer_editor_test.c
        src/diorama/diorama_layer_editor.c
        src/diorama/diorama_layer_order.c
    )
    target_include_directories(actraiser_diorama_layer_editor_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/diorama
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS}
    )
    add_test(NAME actraiser_diorama_layer_editor
        COMMAND actraiser_diorama_layer_editor_test)

    # Upgrade-safe INI merging. Pure string transform -- no SDL, no I/O -- and it
    # decides whether a user's settings survive extracting a new bundle over an
    # existing install, so it is gated like any other correctness module.
    add_executable(actraiser_ini_upgrade_test
        tests/ini_upgrade_test.c
        src/app/ini_upgrade.c
        src/app/ini_upgrade_apply.c
        src/app/user_data_dir.c
        src/host/atomic_replace.c
    )
    target_include_directories(actraiser_ini_upgrade_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    add_test(NAME actraiser_ini_upgrade COMMAND actraiser_ini_upgrade_test)

    # In-game manual: page indexing and reader kinematics. Pure -- no SDL, no
    # stdio -- because the reader's SDL shim is untestable and everything that
    # decides behaviour should not be. Its load-bearing case asserts the leaf
    # never dips behind a settled page, which is what makes the reader's single
    # fixed draw order correct on a renderer with no depth test.
    add_executable(actraiser_manual_pages_test
        tests/manual_pages_test.c
        src/manual/manual_pages.c
        # ManualTurn_SheetExtents solves the sheet's world extents by probing the
        # projection, so the module depends on scene3d_math -- the one place the
        # settled page and the turning leaf are guaranteed to agree.
    )
    target_link_libraries(actraiser_manual_pages_test PRIVATE
        actraiser_scene_math_test_support)
    target_include_directories(actraiser_manual_pages_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/manual
    )
    target_link_libraries(actraiser_manual_pages_test PRIVATE actraiser_math)
    add_test(NAME actraiser_manual_pages COMMAND actraiser_manual_pages_test)

    # The reader's control scheme and its per-frame decode budget. Its own
    # translation unit precisely so this target exists: manual_reader.c owns
    # textures, a JPEG decoder and the window, and none of that has to be linked
    # to assert that PageDown turns a page.
    add_executable(actraiser_manual_input_test
        tests/manual_input_test.c
        src/manual/manual_input.c
        src/manual/manual_caption.c
        src/localization/ui_catalog.c
        src/localization/interface_text.c
    )
    target_link_libraries(actraiser_manual_input_test PRIVATE
        actraiser_text_test_support)
    target_include_directories(actraiser_manual_input_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/manual
    )
    target_link_libraries(actraiser_manual_input_test PRIVATE SDL3::SDL3)
    add_test(NAME actraiser_manual_input COMMAND actraiser_manual_input_test)

    # Cartridge-specific source pointers, sample pools, bootstrap signature,
    # and resident-uploader timing must stay in the game adapter rather than
    # leaking back into the portable runner.
    add_executable(actraiser_spc_upload_adapter_test
        tests/actraiser_spc_upload_test.c
        src/actraiser/actraiser_spc_upload.c
        snesrecomp-go/runtime/src/support/spc_upload.c)
    target_include_directories(actraiser_spc_upload_adapter_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${SNESRECOMP_RUNNER_PUBLIC_INCLUDE_DIRS})
    add_test(NAME actraiser_spc_upload_adapter
        COMMAND actraiser_spc_upload_adapter_test)
endif()

# ROM-free targets are authored consumers of the SDK unless they explicitly
# compile runner implementation sources. Give every local target the public
# headers through a target relationship instead of a directory-wide include
# path; focused hardware tests add the private roots themselves above.
if(BUILD_TESTING)
    get_property(_ar_directory_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_ar_target IN LISTS _ar_directory_targets)
        get_target_property(_ar_target_type ${_ar_target} TYPE)
        if(_ar_target_type STREQUAL "EXECUTABLE" OR
           _ar_target_type STREQUAL "STATIC_LIBRARY" OR
           _ar_target_type STREQUAL "SHARED_LIBRARY" OR
           _ar_target_type STREQUAL "MODULE_LIBRARY" OR
           _ar_target_type STREQUAL "OBJECT_LIBRARY")
            target_link_libraries(${_ar_target} PRIVATE snesrecomp::sdk)
        endif()
    endforeach()
endif()
