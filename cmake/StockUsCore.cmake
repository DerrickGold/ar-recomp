include_guard(GLOBAL)
get_filename_component(_AR_STOCK_US_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

set(ACTRAISER_GEN_DIR "${_AR_STOCK_US_ROOT}/src/gen" CACHE PATH
    "Directory containing generated recomp C translation units")
set(ACTRAISER_FUNCS_DIR "${_AR_STOCK_US_ROOT}/recomp" CACHE PATH
    "Directory containing the matching generated funcs.h")

# Runtime and host objects are built by the port with its own platform config.
function(actraiser_add_stock_us_core target)
    set(manifest "${_AR_STOCK_US_ROOT}/cmake/StockUsCoreSources.txt")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manifest}")
    file(STRINGS "${manifest}" sources REGEX "^src/")
    list(TRANSFORM sources PREPEND "${_AR_STOCK_US_ROOT}/")
    file(GLOB generated CONFIGURE_DEPENDS "${ACTRAISER_GEN_DIR}/*_v2.c")
    if(NOT generated OR NOT EXISTS "${ACTRAISER_FUNCS_DIR}/funcs.h")
        message(FATAL_ERROR "Generate the USA ROM banks and matching funcs.h with tools/regen.sh before building the stock core")
    endif()

    add_library(${target} STATIC ${sources} ${generated})
    target_compile_features(${target} PUBLIC c_std_11)
    target_compile_definitions(${target} PUBLIC AR_STOCK_US=1)
    target_include_directories(${target} PUBLIC
        "${_AR_STOCK_US_ROOT}/src"
        "${_AR_STOCK_US_ROOT}/snesrecomp-go/runtime/include"
        PRIVATE
        "${ACTRAISER_FUNCS_DIR}"
        "${ACTRAISER_GEN_DIR}"
        "${_AR_STOCK_US_ROOT}"
        "${_AR_STOCK_US_ROOT}/third_party/stb")
endfunction()
