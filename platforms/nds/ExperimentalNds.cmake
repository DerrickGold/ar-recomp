find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(AR_NDS_ROM "${CMAKE_CURRENT_SOURCE_DIR}/ar.sfc" CACHE FILEPATH
    "Local retail US ROM for the experimental NDS target")
set(AR_NDS_SNESDS_ROOT "" CACHE PATH "Override the pinned snesrecomp-nds submodule")
set(AR_NDS_JOBS 8 CACHE STRING "Parallel workers for the NDS build")
option(AR_NDS_REPLAY_CHECKPOINTS "Include instrumentation for interpreter replays" OFF)
option(AR_NDS_ADAPTIVE_VIEWPORT "Fit the action and town viewport to the DS screen" ON)
option(AR_NDS_FAT_SAVES "Enable flashcart SRAM persistence" ON)

option(AR_NDS_EMBED_ROM "Bundle the input ROM in NitroFS for local testing" OFF)

set(nds_options)
if(AR_NDS_EMBED_ROM)
    list(APPEND nds_options --embed-rom)
endif()
if(AR_NDS_SNESDS_ROOT)
    list(APPEND nds_options --snesds "${AR_NDS_SNESDS_ROOT}")
endif()
if(AR_NDS_REPLAY_CHECKPOINTS)
    list(APPEND nds_options --checkpoints)
endif()
if(NOT AR_NDS_ADAPTIVE_VIEWPORT)
    list(APPEND nds_options --fixed-viewport)
endif()
if(NOT AR_NDS_FAT_SAVES)
    list(APPEND nds_options --no-fat-saves)
endif()

add_custom_target(nds-stock-us
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/build.py"
        --rom "${AR_NDS_ROM}" --output "${CMAKE_CURRENT_BINARY_DIR}/nds"
        --jobs "${AR_NDS_JOBS}" ${nds_options}
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/nds/ActRaiserDS.nds"
    USES_TERMINAL
    VERBATIM)
