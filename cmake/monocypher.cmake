# Monocypher 4.0.3 for MonocypherPlugin (native shared plugin + Emscripten Wasm builtin).
# Pure C99 modern cryptography (BLAKE2b, XChaCha20-Poly1305 AEAD, X25519, Ed25519,
# SHA-512, Argon2i/d/id) in two self-contained source files with zero external dependencies.

include_guard(GLOBAL)

set(PHARO_MONOCYPHER_VERSION 4.0.3)
set(PHARO_MONOCYPHER_SHA256 a7cbae546fbdc489bca632c3747e1ceb8ca3d4bd39e2706a0916f28ccd280e50)
set(PHARO_MONOCYPHER_URL "https://github.com/LoupVaillant/Monocypher/archive/refs/tags/${PHARO_MONOCYPHER_VERSION}.tar.gz")
set(MONOCYPHER_SOURCE_DIR "" CACHE PATH
    "A Monocypher ${PHARO_MONOCYPHER_VERSION} source tree to use instead of the pinned archive")

if(MONOCYPHER_SOURCE_DIR)
    get_filename_component(monocypher_SOURCE_DIR "${MONOCYPHER_SOURCE_DIR}" ABSOLUTE)
    if(EMSCRIPTEN)
        set_property(GLOBAL APPEND PROPERTY PHARO_WASM_NOTICES
            "monocypher|${PHARO_MONOCYPHER_VERSION}|${monocypher_SOURCE_DIR}|local tree|${monocypher_SOURCE_DIR}/LICENCE.md")
    endif()
else()
    if(NOT COMMAND pharo_wasm_dep_fetch)
        include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/deps/fetch.cmake)
    endif()
    pharo_wasm_dep_fetch(monocypher
        VERSION ${PHARO_MONOCYPHER_VERSION}
        URL "${PHARO_MONOCYPHER_URL}"
        SHA256 ${PHARO_MONOCYPHER_SHA256}
        FILE monocypher-${PHARO_MONOCYPHER_VERSION}.tar.gz
        LICENSES LICENCE.md)
endif()

if(NOT EXISTS "${monocypher_SOURCE_DIR}/src/monocypher.c"
   OR NOT EXISTS "${monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c")
    message(FATAL_ERROR "MonocypherPlugin: ${monocypher_SOURCE_DIR} missing monocypher sources")
endif()

add_library(pharo_monocypher STATIC
    ${monocypher_SOURCE_DIR}/src/monocypher.c
    ${monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c)
target_include_directories(pharo_monocypher PUBLIC
    ${monocypher_SOURCE_DIR}/src
    ${monocypher_SOURCE_DIR}/src/optional)
target_compile_options(pharo_monocypher PRIVATE -O3 -g0)
set_target_properties(pharo_monocypher PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/deps
    C_VISIBILITY_PRESET hidden)
if(NOT EMSCRIPTEN)
    set_target_properties(pharo_monocypher PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()
