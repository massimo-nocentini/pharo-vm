# utf8proc 2.10.0 for Utf8ProcPlugin (native shared plugin + Emscripten Wasm builtin).
# Pure C99 Unicode normalization (NFC/NFD/NFKC/NFKD), casefolding, UAX #29 grapheme
# cluster breaks, East Asian display width, and character properties complementing SimdUTF.

include_guard(GLOBAL)

set(PHARO_UTF8PROC_VERSION 2.10.0)
set(PHARO_UTF8PROC_SHA256 6f4f1b639daa6dca9f80bc5db1233e9cbaa31a67790887106160b33ef743f136)
set(PHARO_UTF8PROC_URL "https://github.com/JuliaStrings/utf8proc/archive/refs/tags/v${PHARO_UTF8PROC_VERSION}.tar.gz")
set(UTF8PROC_SOURCE_DIR "" CACHE PATH
    "A utf8proc ${PHARO_UTF8PROC_VERSION} source tree to use instead of the pinned archive")

if(UTF8PROC_SOURCE_DIR)
    get_filename_component(utf8proc_SOURCE_DIR "${UTF8PROC_SOURCE_DIR}" ABSOLUTE)
    if(EMSCRIPTEN)
        set_property(GLOBAL APPEND PROPERTY PHARO_WASM_NOTICES
            "utf8proc|${PHARO_UTF8PROC_VERSION}|${utf8proc_SOURCE_DIR}|local tree|${utf8proc_SOURCE_DIR}/LICENSE.md")
    endif()
else()
    if(NOT COMMAND pharo_wasm_dep_fetch)
        include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/deps/fetch.cmake)
    endif()
    pharo_wasm_dep_fetch(utf8proc
        VERSION ${PHARO_UTF8PROC_VERSION}
        URL "${PHARO_UTF8PROC_URL}"
        SHA256 ${PHARO_UTF8PROC_SHA256}
        FILE utf8proc-${PHARO_UTF8PROC_VERSION}.tar.gz
        LICENSES LICENSE.md)
endif()

if(NOT EXISTS "${utf8proc_SOURCE_DIR}/utf8proc.c"
   OR NOT EXISTS "${utf8proc_SOURCE_DIR}/utf8proc.h")
    message(FATAL_ERROR "Utf8ProcPlugin: ${utf8proc_SOURCE_DIR} missing utf8proc.c / utf8proc.h")
endif()

add_library(pharo_utf8proc STATIC
    ${utf8proc_SOURCE_DIR}/utf8proc.c)
target_include_directories(pharo_utf8proc PUBLIC ${utf8proc_SOURCE_DIR})
target_compile_definitions(pharo_utf8proc PUBLIC UTF8PROC_STATIC)
target_compile_options(pharo_utf8proc PRIVATE -O3 -g0)
set_target_properties(pharo_utf8proc PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/deps
    C_VISIBILITY_PRESET hidden)
if(NOT EMSCRIPTEN)
    set_target_properties(pharo_utf8proc PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()
