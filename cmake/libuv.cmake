# libuv 1.50.0 for LibUVPlugin (isolated native plugin: dedicated uv_run thread +
# completion ring + 1 external semaphore; never touches core aioPoll).

include_guard(GLOBAL)

set(PHARO_LIBUV_VERSION 1.50.0)
set(PHARO_LIBUV_SHA256 b1ec56444ee3f1e10c8bd3eed16ba47016ed0b94fe42137435aaf2e0bd574579)
set(PHARO_LIBUV_URL "https://github.com/libuv/libuv/archive/refs/tags/v${PHARO_LIBUV_VERSION}.tar.gz")
set(LIBUV_SOURCE_DIR "" CACHE PATH
    "A libuv ${PHARO_LIBUV_VERSION} source tree to use instead of the pinned archive")

if(LIBUV_SOURCE_DIR)
    get_filename_component(libuv_SOURCE_DIR "${LIBUV_SOURCE_DIR}" ABSOLUTE)
else()
    if(NOT COMMAND pharo_wasm_dep_fetch)
        include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/deps/fetch.cmake)
    endif()
    pharo_wasm_dep_fetch(libuv
        VERSION ${PHARO_LIBUV_VERSION}
        URL "${PHARO_LIBUV_URL}"
        SHA256 ${PHARO_LIBUV_SHA256}
        FILE libuv-${PHARO_LIBUV_VERSION}.tar.gz
        LICENSES LICENSE)
endif()

if(NOT EXISTS "${libuv_SOURCE_DIR}/CMakeLists.txt" OR NOT EXISTS "${libuv_SOURCE_DIR}/include/uv.h")
    message(FATAL_ERROR "LibUVPlugin: ${libuv_SOURCE_DIR} missing libuv CMakeLists.txt / include/uv.h")
endif()

set(LIBUV_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LIBUV_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(LIBUV_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF)
add_subdirectory(${libuv_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/deps/libuv-build EXCLUDE_FROM_ALL)
set_target_properties(uv_a PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/deps
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden)
