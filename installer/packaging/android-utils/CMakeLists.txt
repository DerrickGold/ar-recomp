# The Android Builder's utils/: the same authored files the desktop packages
# install (../utils-content.cmake), for tools/android/build-builder-apk.sh to
# stage with `cmake --install`. It builds nothing; the script adds the Android
# runtime archive, Zig, the NDK sysroot slice and SDL itself.
cmake_minimum_required(VERSION 3.25)
project(actraiser-android-utils NONE)
get_filename_component(INSTALLER_MODULE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
get_filename_component(GAME_ROOT ${INSTALLER_MODULE_DIR}/.. ABSOLUTE)
set(SNESBUILD_MODULE_DIR ${GAME_ROOT}/snesrecomp-go)
include(${CMAKE_CURRENT_SOURCE_DIR}/../utils-content.cmake)
