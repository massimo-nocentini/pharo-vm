# zstd for the ZstdPlugin: release 1.6.0 of facebook/zstd, the SAME archive
# as the cairo stack pins (cmake/cairo-stack/pins.txt, the line
# "zstd 1.6.0 ..."; configure stops when the two pins differ), compiled from
# the C files of its lib/ directory into the hidden static library
# pharo_zstd, never through its own CMake or Makefile:
#
#   lib/common, lib/compress (the multithreaded compressor zstdmt included)
#   and lib/decompress, listed below; not lib/dictBuilder (the plugin trains
#   no dictionary), lib/deprecated nor lib/legacy (ZSTD_LEGACY_SUPPORT=0:
#   frames of the formats before v0.8 are refused, as by the CLI of 1.6.0)
#
# The cairo stack compiles the same archive into libarchive.so (static,
# hidden, scripts/cairo-stack/build.sh) on Linux and macOS, and that library
# may be in the same process: the plugin keeps a copy of its own, hidden, as
# the PCRE2Plugin keeps its PCRE2 (cmake/pcre2.cmake).  One recipe serves
# Linux, macOS, Windows (clang-mingw: no mingw build of the pin) and
# Emscripten.
#
# The archive is taken as every pinned archive is (cmake/emscripten/deps/
# fetch.cmake): from WASM_DEPS_DIR, then <build>/downloads, otherwise
# downloaded from GitHub; its SHA256 is checked whatever its origin, and the
# archive is unpacked under <build>/deps/zstd: nothing of the archive runs at
# configure or build time but the compiler on its sources (its Makefile,
# CMake files and scripts are never used).  -DZSTD_SOURCE_DIR=<tree> takes a
# source tree instead (an extraction of the same archive).  Either tree must
# say ZSTD_VERSION_MAJOR 1, ZSTD_VERSION_MINOR 6 and ZSTD_VERSION_RELEASE 0
# in lib/zstd.h.  No patch.
#
# The list pharo_zstd_definitions below is the one place that names the
# compile definitions of the library: plugins/ZstdPlugin/tests/run-c-tests.sh
# reads the block `set(pharo_zstd_definitions ...)` from this file, so that
# the C test lanes compile zstd as the VM does.  Keep one definition per line.
#
#   ZSTD_LEGACY_SUPPORT=0  no legacy formats (above)
#   ZSTD_TRACE=0           no weak tracing hooks (ZSTD_trace_compress_begin
#                          and friends, which another library could define)
#   ZSTDLIB_VISIBLE=, ZSTDERRORLIB_VISIBLE=, ZDICTLIB_VISIBLE=
#                          empty: zstd.h otherwise marks every API function
#                          visibility("default"), which the hidden preset of
#                          the target cannot override; the plugin then
#                          exports no ZSTD_ symbol (nm -D shows none: the
#                          proof of WP-C5); zstd's copy of xxHash prefixes
#                          its names with ZSTD_ (lib/common/xxhash.h), so they
#                          are hidden the same way
#
# and, by target:
#
#   ZSTD_MULTITHREAD       natively (zstd's workers, ZSTD_c_nbWorkers, and
#                          the plugin-wide ZSTD_threadPool); pthreads on Linux
#                          and macOS, zstd's own Win32 threads on Windows
#   ZSTD_DISABLE_ASM       wherever lib/decompress/huf_decompress_amd64.S is
#                          not compiled: Emscripten, Windows (DA-19), and
#                          every processor but x86_64.  On x86_64 Linux and
#                          macOS the .S file is compiled (ASM, the C
#                          compiler's driver), as zstd's own CMake does
#
# Flags (target options come after the VM's -O2 and -g, so they win): -O3
# -g0, C_STANDARD 99 (gnu99: lib/common/threading.c and pool.c use POSIX),
# hidden visibility, PIC natively; the archive goes to deps/, not build/vm/,
# which cmake/Linux.cmake installs whole.  Warnings are zstd's: no -Werror
# on its files.
#
# Licence: zstd is dual-licensed BSD-3-Clause (LICENSE) or GPLv2 (COPYING);
# the VM takes the BSD option.  Natively LICENSE is copied next to the
# plugin as LICENSE.zstd-plugin (Contents/Resources of the bundle on macOS;
# not LICENSE.zstd, which is the cairo stack's notice for libarchive's zstd in
# the same directory); on Emscripten the LICENSES of the fetch put it in
# wasm/THIRD-PARTY-NOTICES.txt (cmake/emscripten/stage.cmake).

include_guard(GLOBAL)

# These three lines stay literal one-liners (as cmake/pcre2.cmake's)
set(PHARO_ZSTD_VERSION 1.6.0)
set(PHARO_ZSTD_SHA256 2ba599ae2a257976278e7e71e998433a387bfd18aa7b78678229fd5d84f5e9b8)
set(PHARO_ZSTD_URL "https://github.com/facebook/zstd/releases/download/v${PHARO_ZSTD_VERSION}/zstd-${PHARO_ZSTD_VERSION}.tar.gz")
set(ZSTD_SOURCE_DIR "" CACHE PATH
    "A zstd ${PHARO_ZSTD_VERSION} source tree to use instead of the pinned archive")

# One pin: the cairo stack's line "zstd <version> <sha256> <file> <url> ..."
set(pharo_zstd_pins ${CMAKE_CURRENT_SOURCE_DIR}/cmake/cairo-stack/pins.txt)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${pharo_zstd_pins})
file(STRINGS ${pharo_zstd_pins} pharo_zstd_pin_lines REGEX "^zstd ")
list(LENGTH pharo_zstd_pin_lines pharo_zstd_pin_count)
set(pharo_zstd_pin_ok FALSE)
if(pharo_zstd_pin_count EQUAL 1)
    string(REGEX REPLACE " +" ";" pharo_zstd_pin_fields "${pharo_zstd_pin_lines}")
    list(LENGTH pharo_zstd_pin_fields pharo_zstd_pin_field_count)
    if(pharo_zstd_pin_field_count GREATER 4)
        list(GET pharo_zstd_pin_fields 1 pharo_zstd_pin_version)
        list(GET pharo_zstd_pin_fields 2 pharo_zstd_pin_sha256)
        list(GET pharo_zstd_pin_fields 3 pharo_zstd_pin_file)
        list(GET pharo_zstd_pin_fields 4 pharo_zstd_pin_url)
        if(pharo_zstd_pin_version STREQUAL PHARO_ZSTD_VERSION
           AND pharo_zstd_pin_sha256 STREQUAL PHARO_ZSTD_SHA256
           AND pharo_zstd_pin_file STREQUAL "zstd-${PHARO_ZSTD_VERSION}.tar.gz"
           AND pharo_zstd_pin_url STREQUAL PHARO_ZSTD_URL)
            set(pharo_zstd_pin_ok TRUE)
        endif()
    endif()
endif()
if(NOT pharo_zstd_pin_ok)
    message(FATAL_ERROR "cmake/zstd.cmake and cmake/cairo-stack/pins.txt pin different zstd archives "
        "(pins.txt: '${pharo_zstd_pin_lines}'; zstd.cmake: ${PHARO_ZSTD_VERSION} ${PHARO_ZSTD_SHA256} ${PHARO_ZSTD_URL})")
endif()

if(ZSTD_SOURCE_DIR)
    get_filename_component(zstd_SOURCE_DIR "${ZSTD_SOURCE_DIR}" ABSOLUTE)
    if(NOT EXISTS "${zstd_SOURCE_DIR}/LICENSE")
        message(FATAL_ERROR "ZstdPlugin: ${zstd_SOURCE_DIR} has no LICENSE")
    endif()
    if(EMSCRIPTEN)    # what pharo_wasm_dep_fetch would have recorded
        set_property(GLOBAL APPEND PROPERTY PHARO_WASM_NOTICES
            "zstd|${PHARO_ZSTD_VERSION}|${zstd_SOURCE_DIR}|local tree|${zstd_SOURCE_DIR}/LICENSE")
    endif()
else()
    if(NOT COMMAND pharo_wasm_dep_fetch)       # Emscripten has it already (cmake/emscripten/deps)
        include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/deps/fetch.cmake)
    endif()
    pharo_wasm_dep_fetch(zstd
        VERSION ${PHARO_ZSTD_VERSION}
        URL "${PHARO_ZSTD_URL}"
        SHA256 ${PHARO_ZSTD_SHA256}
        FILE zstd-${PHARO_ZSTD_VERSION}.tar.gz
        LICENSES LICENSE)
endif()

# The tree must be the pin
if(NOT EXISTS "${zstd_SOURCE_DIR}/lib/zstd.h")
    message(FATAL_ERROR "ZstdPlugin: ${zstd_SOURCE_DIR} has no lib/zstd.h")
endif()
file(STRINGS "${zstd_SOURCE_DIR}/lib/zstd.h" pharo_zstd_marks
     REGEX "^#define ZSTD_VERSION_(MAJOR|MINOR|RELEASE) +[0-9]+$")
string(REGEX REPLACE "#define +| +" " " pharo_zstd_marks "${pharo_zstd_marks}")
string(STRIP "${pharo_zstd_marks}" pharo_zstd_marks)
if(NOT pharo_zstd_marks STREQUAL "ZSTD_VERSION_MAJOR 1; ZSTD_VERSION_MINOR 6; ZSTD_VERSION_RELEASE 0")
    message(FATAL_ERROR "ZstdPlugin: ${zstd_SOURCE_DIR} is not zstd ${PHARO_ZSTD_VERSION} "
        "(its lib/zstd.h says '${pharo_zstd_marks}')")
endif()

set(pharo_zstd_lib ${zstd_SOURCE_DIR}/lib)
set(pharo_zstd_sources "")
foreach(pharo_zstd_file IN ITEMS
        common/debug.c common/entropy_common.c common/error_private.c common/fse_decompress.c
        common/pool.c common/threading.c common/xxhash.c common/zstd_common.c
        compress/fse_compress.c compress/hist.c compress/huf_compress.c compress/zstd_compress.c
        compress/zstd_compress_literals.c compress/zstd_compress_sequences.c
        compress/zstd_compress_superblock.c compress/zstd_double_fast.c compress/zstd_fast.c
        compress/zstd_lazy.c compress/zstd_ldm.c compress/zstd_opt.c compress/zstd_preSplit.c
        compress/zstdmt_compress.c
        decompress/huf_decompress.c decompress/zstd_ddict.c decompress/zstd_decompress.c
        decompress/zstd_decompress_block.c)
    if(NOT EXISTS "${pharo_zstd_lib}/${pharo_zstd_file}")
        message(FATAL_ERROR "ZstdPlugin: no ${pharo_zstd_lib}/${pharo_zstd_file}")
    endif()
    list(APPEND pharo_zstd_sources ${pharo_zstd_lib}/${pharo_zstd_file})
endforeach()

set(pharo_zstd_definitions
    ZSTD_LEGACY_SUPPORT=0
    ZSTD_TRACE=0
    ZSTDLIB_VISIBLE=
    ZSTDERRORLIB_VISIBLE=
    ZDICTLIB_VISIBLE=
)

# The assembly of the Huffman decoder: x86_64 Linux and macOS only
set(pharo_zstd_processor "${CMAKE_SYSTEM_PROCESSOR}")
if(OSX AND CMAKE_OSX_ARCHITECTURES)
    set(pharo_zstd_processor "${CMAKE_OSX_ARCHITECTURES}")
endif()
if(NOT EMSCRIPTEN AND NOT WIN32 AND pharo_zstd_processor MATCHES "^(x86_64|AMD64|amd64)$")
    enable_language(ASM)
    set(PHARO_ZSTD_ASM ON)
    list(APPEND pharo_zstd_sources ${pharo_zstd_lib}/decompress/huf_decompress_amd64.S)
else()
    set(PHARO_ZSTD_ASM OFF)
endif()

add_library(pharo_zstd STATIC ${pharo_zstd_sources})
target_include_directories(pharo_zstd BEFORE PUBLIC ${pharo_zstd_lib})     # zstd.h, zstd_errors.h
target_compile_definitions(pharo_zstd PUBLIC ${pharo_zstd_definitions})   # the plugin sees zstd.h as zstd does
if(NOT PHARO_ZSTD_ASM)
    target_compile_definitions(pharo_zstd PRIVATE ZSTD_DISABLE_ASM)
endif()
if(EMSCRIPTEN)
    set(PHARO_ZSTD_MULTITHREAD OFF)
else()
    set(PHARO_ZSTD_MULTITHREAD ON)
    target_compile_definitions(pharo_zstd PUBLIC ZSTD_MULTITHREAD)
    if(NOT WIN32)
        find_package(Threads REQUIRED)
        target_link_libraries(pharo_zstd PUBLIC Threads::Threads)
    endif()
endif()
target_compile_options(pharo_zstd PRIVATE -O3 -g0)
set_target_properties(pharo_zstd PROPERTIES
    C_STANDARD 99
    C_VISIBILITY_PRESET hidden
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/deps)
if(NOT EMSCRIPTEN)
    set_target_properties(pharo_zstd PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()
message(STATUS "ZstdPlugin: zstd ${PHARO_ZSTD_VERSION} from ${zstd_SOURCE_DIR} (multithreaded ${PHARO_ZSTD_MULTITHREAD}, assembly ${PHARO_ZSTD_ASM})")

if(NOT EMSCRIPTEN)
    # next to the plugin on Linux and Windows (build/vm/, packaged whole), in
    # Contents/Resources of the bundle on macOS, as PCRE2's
    if(OSX)
        set(PHARO_ZSTD_LICENSE_DIR "${EXECUTABLE_OUTPUT_PATH}/${VM_EXECUTABLE_NAME}.app/Contents/Resources")
    else()
        set(PHARO_ZSTD_LICENSE_DIR "${LIBRARY_OUTPUT_DIRECTORY}")
    endif()
    configure_file(${zstd_SOURCE_DIR}/LICENSE ${PHARO_ZSTD_LICENSE_DIR}/LICENSE.zstd-plugin COPYONLY)
endif()
