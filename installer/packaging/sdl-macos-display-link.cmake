if(EXISTS "${_sdl_stage}/lib/libSDL3.dylib" AND
   EXISTS "${_sdl_stage}/include/SDL3/SDL.h" AND
   EXISTS "${_sdl_stage}/licenses/SDL3/LICENSE.txt")
    return()
endif()

set(_sdl_metal_build "${CMAKE_BINARY_DIR}/deps/sdl-metal-${_sdl_metal_patch}")
execute_process(COMMAND /bin/bash "${GAME_ROOT}/tools/build-macos-display-link-sdl.sh"
    "${_sdl_metal_build}" "${_arch_name}" "${_cache_dir}"
    OUTPUT_FILE "${CMAKE_BINARY_DIR}/sdl-metal-build.log"
    ERROR_FILE "${CMAKE_BINARY_DIR}/sdl-metal-build.log"
    RESULT_VARIABLE _sdl_metal_result)
if(NOT _sdl_metal_result STREQUAL "0")
    message(FATAL_ERROR "SDL3 Metal build failed. See ${CMAKE_BINARY_DIR}/sdl-metal-build.log")
endif()

file(REMOVE_RECURSE "${_sdl_stage}")
file(MAKE_DIRECTORY "${_sdl_stage}/lib")
file(COPY "${_sdl_metal_build}/sdk/include/SDL3" DESTINATION "${_sdl_stage}/include")
file(COPY "${_sdl_metal_build}/sdk/share/licenses/SDL3" DESTINATION "${_sdl_stage}/licenses")
file(REAL_PATH "${_sdl_metal_build}/sdk/lib/libSDL3.dylib" _sdl_metal_library)
file(COPY_FILE "${_sdl_metal_library}" "${_sdl_stage}/lib/libSDL3.dylib")
execute_process(COMMAND install_name_tool -id "@rpath/libSDL3.dylib"
    "${_sdl_stage}/lib/libSDL3.dylib" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND codesign --force --sign - --timestamp=none
    "${_sdl_stage}/lib/libSDL3.dylib" COMMAND_ERROR_IS_FATAL ANY)
