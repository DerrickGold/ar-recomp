# Freeze the Linux SDKs at the packages audited together for the AppImage releases.
# An explicit lock or version selector still permits testing other SDKs.
set(_sdl_input_lock "${SNESBUILD_SDL_LOCKFILE}")
set(_sdl_requested_version "${SNESBUILD_SDL3_VERSION}")
set(_sdl_metal_display_link_version "3.4.20")
if(NOT _sdl_input_lock AND SNESBUILD_GOOS STREQUAL "darwin" AND
   _sdl_requested_version STREQUAL "3")
    set(_sdl_requested_version "${_sdl_metal_display_link_version}")
endif()
if(NOT _sdl_input_lock AND SNESBUILD_GOOS STREQUAL "linux" AND
   SNESBUILD_SDL3_VERSION STREQUAL "3" AND SNESBUILD_SDL3_TTF_VERSION STREQUAL "3")
    set(_sdl_input_lock "${CMAKE_CURRENT_LIST_DIR}/sdl-sdk-linux-${SNESBUILD_GOARCH}.json")
endif()
set(_sdl_args --goos ${SNESBUILD_GOOS} --goarch ${SNESBUILD_GOARCH}
    --sdl-version ${_sdl_requested_version} --ttf-version ${SNESBUILD_SDL3_TTF_VERSION})
if(_sdl_input_lock)
    list(APPEND _sdl_args --lock "${_sdl_input_lock}")
endif()
execute_process(COMMAND ${CMAKE_COMMAND} -E env GOCACHE=${_go_cache}
    ${GO_EXECUTABLE} -C ${SNESBUILD_MODULE_DIR} run ./cmd/snesbuild sdl resolve ${_sdl_args}
    OUTPUT_VARIABLE _sdl_lock OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
string(JSON _sdl_version GET "${_sdl_lock}" sdl version)
string(JSON _ttf_version GET "${_sdl_lock}" ttf version)
message(STATUS "Bundling SDL3 ${_sdl_version} / SDL3_ttf ${_ttf_version} for ${SNESBUILD_GOOS}/${SNESBUILD_GOARCH}")
file(WRITE "${CMAKE_BINARY_DIR}/sdl-sdk.lock.json" "${_sdl_lock}\n")
set(_sdl_stage "${CMAKE_BINARY_DIR}/deps/sdl3")
set(SNESBUILD_SDL3_BUNDLED FALSE)

# Invalidate the complete SDK whenever either resolved input changes. This
# also drops stale headers, old libraries, and previous staging-format files.
set(_sdl_expected "format=4\n${_sdl_lock}\n")
set(_sdl_metal_display_link FALSE)
if(SNESBUILD_GOOS STREQUAL "darwin" AND _sdl_version STREQUAL _sdl_metal_display_link_version)
    set(_sdl_metal_display_link TRUE)
    file(SHA256 "${CMAKE_CURRENT_LIST_DIR}/../../tools/patches/sdl-${_sdl_version}-metal-display-link.patch"
        _sdl_metal_patch)
    string(APPEND _sdl_expected "metal-display-link=${_sdl_metal_patch}\n")
endif()
set(_sdl_installed "")
if(EXISTS "${_sdl_stage}/sdk.pin")
    file(READ "${_sdl_stage}/sdk.pin" _sdl_installed)
endif()
if(NOT _sdl_installed STREQUAL _sdl_expected)
    file(REMOVE_RECURSE "${_sdl_stage}")
endif()
if(NOT SNESBUILD_GOOS STREQUAL "linux")
    string(JSON _sdl_kind GET "${_sdl_lock}" sdl kind)
    string(JSON _sdl_url GET "${_sdl_lock}" sdl archives 0 url)
    string(JSON _sdl_src_sha GET "${_sdl_lock}" sdl archives 0 sha256)
    string(JSON _sdl_archive GET "${_sdl_lock}" sdl archives 0 archive)
endif()
