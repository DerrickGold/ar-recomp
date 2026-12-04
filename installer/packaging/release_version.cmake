include_guard(GLOBAL)

# Keep release tags verbatim: compact tags such as v0900 and dotted tags such
# as v1.0 are identifiers, not numbers to reformat. Resolve once per release
# and pass the same stamp to every platform and Git-free remote snapshot.
function(builder_resolve_release_version out_name)
    set(_version "${SNESBUILD_VERSION}")
    if(_version STREQUAL "")
        find_package(Git QUIET)
        if(GIT_FOUND)
            get_filename_component(_repo "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../.." ABSOLUTE)
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" describe --tags --always --dirty
                WORKING_DIRECTORY "${_repo}"
                RESULT_VARIABLE _git_result
                OUTPUT_VARIABLE _version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            if(NOT _git_result EQUAL 0)
                set(_version "")
            endif()
        endif()
        if(_version STREQUAL "")
            set(_version "0.0.0-dev")
        endif()
    endif()
    if(NOT _version MATCHES "^[A-Za-z0-9][A-Za-z0-9._+-]*$")
        message(FATAL_ERROR "Release version must use only letters, digits, '.', '_', '+', or '-' and start with a letter or digit: ${_version}")
    endif()
    set(${out_name} "${_version}" PARENT_SCOPE)
endfunction()

# Android's versionCode: an integer that must grow with every release, or a
# sideloaded copy refuses the update as a downgrade. Release tags are not
# numbers, so it counts minutes from 2020-01-01 UTC to the release commit's
# committer time. The same commit always gets the same code, and a newer
# commit a larger one. Git-free remote snapshots receive the coordinator's
# commit time as SNESBUILD_COMMIT_TIME.
function(builder_resolve_android_version_code out_name)
    set(_time "${SNESBUILD_COMMIT_TIME}")
    if(_time STREQUAL "")
        find_package(Git QUIET)
        if(GIT_FOUND)
            get_filename_component(_repo "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../.." ABSOLUTE)
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" log -1 --format=%ct
                WORKING_DIRECTORY "${_repo}"
                RESULT_VARIABLE _git_result
                OUTPUT_VARIABLE _time OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            if(NOT _git_result EQUAL 0)
                set(_time "")
            endif()
        endif()
    endif()
    if(NOT _time MATCHES "^[0-9]+$" OR _time LESS_EQUAL 1577836800)
        message(FATAL_ERROR "The Android versionCode needs the release commit's time: run from a Git checkout or pass SNESBUILD_COMMIT_TIME (got '${_time}')")
    endif()
    math(EXPR _code "(${_time} - 1577836800) / 60")
    if(_code GREATER 2100000000)
        message(FATAL_ERROR "Android versionCode out of range: ${_code}")
    endif()
    set(${out_name} "${_code}" PARENT_SCOPE)
endfunction()
