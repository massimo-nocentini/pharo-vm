# libghostty-vt 1.1.0 for the GhosttyPlugin: the terminal emulator core of
# Ghostty, compiled from its pinned release by the pinned Zig 0.17.1 as the
# static, position-independent library behind the target pharo_ghostty_vt.
#
# Three archives, each taken as every pinned archive is (cmake/emscripten/deps/
# fetch.cmake: WASM_DEPS_DIR, then <build>/downloads, otherwise downloaded; its
# SHA256 checked): the source release, the release's own archive of the Zig
# packages it needs (`zig build --system`: Zig downloads nothing, so with the
# three archives in WASM_DEPS_DIR the build is offline), and the Zig of the
# build host.  -DGHOSTTY_VT_SOURCE_DIR and -DGHOSTTY_VT_DEPS_DIR take
# extracted trees instead, -DGHOSTTY_ZIG_EXECUTABLE a Zig: a Zig on the PATH
# is used too when it is exactly the pinned version.
#
# The sources are patched: cmake/ghostty/0001-bounded-time.patch, which says
# why.  A tree given as GHOSTTY_VT_SOURCE_DIR must have the patch already.
#
# The three PHARO_GHOSTTY_VT_... lines stay literal one-liners:
# packaging/batteries/welcome/libraries.sh reads them.  The hashes are those
# of SHA256SUMS of the release, whose minisign signature was checked with
# Ghostty's key when the pin was made (PACKAGING-LIBGHOSTTY.md); Zig's are
# those of https://ziglang.org/download/index.json.  A new libghostty-vt may
# need another Zig (minimum_zig_version of its build.zig.zon).
#
# Flags:
#   -Dtarget       always explicit: a native build would take the CPU of the
#                  build machine (AVX-512 here: SIGILL elsewhere) and its glibc
#                  (arc4random_buf, glibc 2.36)
#   -Dcpu=baseline any CPU of the architecture; simdutf, Highway and Wuffs
#                  choose their AVX2/AVX-512 kernels at run time
#   -Dstrip=true   no debug information of the Zig code; llvm-strip, when CMake
#                  uses it (clang), removes that of the bundled C++ (1.5 MB)
# The caches of Zig (350 MB) are private to the build and removed after it.
#
# The archive exports ghostty_* (the rest is hidden): the plugin must hide
# them (--exclude-libs / -unexported_symbol, cmake/plugins.cmake).

include_guard(GLOBAL)

set(PHARO_GHOSTTY_VT_VERSION 1.1.0)
set(PHARO_GHOSTTY_VT_SHA256 e6bc7f1299b57c74c61fbf8d8a05cc102974d0a848731dae568bb7a362eee570)
set(PHARO_GHOSTTY_VT_URL "https://release.files.ghostty.org/libghostty-vt/1.1.0/libghostty-vt-1.1.0.tar.gz")
set(PHARO_GHOSTTY_VT_DEPS_SHA256 a4165a3ad16193a0740eb77d1b1379d43cfd90f42d42a89bf74ce21794eb5ac8)
set(PHARO_GHOSTTY_VT_DEPS_URL "https://release.files.ghostty.org/libghostty-vt/1.1.0/libghostty-vt-1.1.0-deps.tar.gz")
set(PHARO_ZIG_VERSION 0.17.1)
set(PHARO_ZIG_SHA256_x86_64-linux 3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a)
set(PHARO_ZIG_SHA256_aarch64-linux a1546d5646eb184437918d6635ca6b762a0e889eac09cef720ee7a1ed3fe7795)
set(PHARO_ZIG_SHA256_x86_64-macos 9af07b20319fbd0c92ee46ad23e81d6a782b1aaea2cfb8dcbff35f1d2c7ddbb7)
set(PHARO_ZIG_SHA256_aarch64-macos 75f1bc7a1e9852f17ec9a0c1895f767c4ec56d46bc8a834920eece1d0359dd8d)
set(PHARO_GHOSTTY_VT_GLIBC 2.28)      # of the libc symbols the archive refers to

set(GHOSTTY_VT_SOURCE_DIR "" CACHE PATH
    "A libghostty-vt ${PHARO_GHOSTTY_VT_VERSION} release tree, patched, to use instead of the pinned archive")
set(GHOSTTY_VT_DEPS_DIR "" CACHE PATH
    "The unpacked -deps archive of that release, to use instead of the pinned archive")
set(GHOSTTY_ZIG_EXECUTABLE "" CACHE FILEPATH
    "The zig ${PHARO_ZIG_VERSION} that compiles libghostty-vt (default: one on the PATH, else the pinned archive)")

function(pharo_ghostty_arch outVar processor)
    string(TOLOWER "${processor}" processor)
    if(processor MATCHES "^(x86_64|amd64)$")
        set(${outVar} x86_64 PARENT_SCOPE)
    elseif(processor MATCHES "^(aarch64|arm64)$")
        set(${outVar} aarch64 PARENT_SCOPE)
    else()
        message(FATAL_ERROR "GhosttyPlugin: no libghostty-vt target for the processor '${processor}' (-DFEATURE_PLUGIN_GHOSTTY=OFF)")
    endif()
endfunction()

# The target of the VM
set(pharo_ghostty_processor "${CMAKE_SYSTEM_PROCESSOR}")
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    list(LENGTH CMAKE_OSX_ARCHITECTURES pharo_ghostty_count)
    if(NOT pharo_ghostty_count EQUAL 1)
        message(FATAL_ERROR "GhosttyPlugin: one architecture at a time (CMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES})")
    endif()
    set(pharo_ghostty_processor "${CMAKE_OSX_ARCHITECTURES}")
endif()
pharo_ghostty_arch(pharo_ghostty_arch_name "${pharo_ghostty_processor}")
if(APPLE)
    set(pharo_ghostty_target "${pharo_ghostty_arch_name}-macos.11.0")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(pharo_ghostty_target "${pharo_ghostty_arch_name}-linux-gnu.${PHARO_GHOSTTY_VT_GLIBC}")
else()
    message(FATAL_ERROR "GhosttyPlugin: not on ${CMAKE_SYSTEM_NAME} (-DFEATURE_PLUGIN_GHOSTTY=OFF)")
endif()

if(NOT COMMAND pharo_wasm_dep_fetch)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/deps/fetch.cmake)
endif()
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/thirdPartyNotice.cmake)

# Zig: the one given, one on the PATH of the pinned version, else the pinned archive
function(pharo_zig_version outVar zig)
    execute_process(COMMAND "${zig}" version OUTPUT_VARIABLE version
        ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
    set(${outVar} "${version}" PARENT_SCOPE)
endfunction()
set(pharo_zig "")
if(GHOSTTY_ZIG_EXECUTABLE)
    pharo_zig_version(pharo_zig_found "${GHOSTTY_ZIG_EXECUTABLE}")
    if(NOT pharo_zig_found STREQUAL PHARO_ZIG_VERSION)
        message(FATAL_ERROR "GHOSTTY_ZIG_EXECUTABLE (${GHOSTTY_ZIG_EXECUTABLE}) is '${pharo_zig_found}', not Zig ${PHARO_ZIG_VERSION}")
    endif()
    set(pharo_zig "${GHOSTTY_ZIG_EXECUTABLE}")
elseif(NOT EXISTS "${CMAKE_BINARY_DIR}/deps/zig.stamp")
    # (a tree that unpacked the pinned Zig keeps it: another path of zig would
    # change the command below, and compile the library again)
    find_program(PHARO_ZIG_ON_PATH zig)
    mark_as_advanced(PHARO_ZIG_ON_PATH)
    if(PHARO_ZIG_ON_PATH)
        pharo_zig_version(pharo_zig_found "${PHARO_ZIG_ON_PATH}")
        get_filename_component(pharo_zig_real "${PHARO_ZIG_ON_PATH}" REALPATH)
        get_filename_component(pharo_zig_dir "${pharo_zig_real}" DIRECTORY)
        # (LICENSE: an unpacked archive of ziglang.org, not a distribution's package)
        if(pharo_zig_found STREQUAL PHARO_ZIG_VERSION AND EXISTS "${pharo_zig_dir}/LICENSE")
            set(pharo_zig "${pharo_zig_real}")
        else()
            message(STATUS "GhosttyPlugin: ${PHARO_ZIG_ON_PATH} (Zig '${pharo_zig_found}') is not an unpacked Zig ${PHARO_ZIG_VERSION}: not used")
        endif()
    endif()
endif()
if(NOT pharo_zig)
    pharo_ghostty_arch(pharo_zig_host "${CMAKE_HOST_SYSTEM_PROCESSOR}")
    if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
        string(APPEND pharo_zig_host "-macos")
    elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
        string(APPEND pharo_zig_host "-linux")
    else()
        message(FATAL_ERROR "GhosttyPlugin: no pinned Zig for ${CMAKE_HOST_SYSTEM_NAME}: give one as GHOSTTY_ZIG_EXECUTABLE")
    endif()
    pharo_wasm_dep_fetch(zig
        VERSION ${PHARO_ZIG_VERSION}
        URL "https://ziglang.org/download/${PHARO_ZIG_VERSION}/zig-${pharo_zig_host}-${PHARO_ZIG_VERSION}.tar.xz"
        SHA256 ${PHARO_ZIG_SHA256_${pharo_zig_host}}
        FILE zig-${pharo_zig_host}-${PHARO_ZIG_VERSION}.tar.xz
        LICENSES LICENSE)
    set(pharo_zig "${zig_SOURCE_DIR}/zig")
endif()
get_filename_component(pharo_zig "${pharo_zig}" REALPATH)
message(STATUS "GhosttyPlugin: Zig ${PHARO_ZIG_VERSION} ${pharo_zig}, target ${pharo_ghostty_target}")

set(pharo_ghostty_patch "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ghostty/0001-bounded-time.patch")
if(GHOSTTY_VT_SOURCE_DIR)
    get_filename_component(ghostty-vt_SOURCE_DIR "${GHOSTTY_VT_SOURCE_DIR}" ABSOLUTE)
else()
    pharo_wasm_dep_fetch(ghostty-vt
        VERSION ${PHARO_GHOSTTY_VT_VERSION}
        URL "${PHARO_GHOSTTY_VT_URL}"
        SHA256 ${PHARO_GHOSTTY_VT_SHA256}
        FILE libghostty-vt-${PHARO_GHOSTTY_VT_VERSION}.tar.gz
        LICENSES LICENSE
        PATCHES "${pharo_ghostty_patch}")
endif()
if(GHOSTTY_VT_DEPS_DIR)
    get_filename_component(ghostty-vt-deps_SOURCE_DIR "${GHOSTTY_VT_DEPS_DIR}" ABSOLUTE)
else()
    pharo_wasm_dep_fetch(ghostty-vt-deps
        VERSION ${PHARO_GHOSTTY_VT_VERSION}
        URL "${PHARO_GHOSTTY_VT_DEPS_URL}"
        SHA256 ${PHARO_GHOSTTY_VT_DEPS_SHA256}
        FILE libghostty-vt-${PHARO_GHOSTTY_VT_VERSION}-deps.tar.gz)
endif()

# The tree must be the pin (LIB_VERSION is in the release archives only: a git
# checkout or GitHub's archive would build the Ghostty application)
set(pharo_ghostty_mark "")
if(EXISTS "${ghostty-vt_SOURCE_DIR}/LIB_VERSION")
    file(STRINGS "${ghostty-vt_SOURCE_DIR}/LIB_VERSION" pharo_ghostty_mark LIMIT_COUNT 1)
endif()
if(NOT pharo_ghostty_mark STREQUAL PHARO_GHOSTTY_VT_VERSION OR NOT EXISTS "${ghostty-vt_SOURCE_DIR}/include/ghostty/vt.h")
    message(FATAL_ERROR "GhosttyPlugin: ${ghostty-vt_SOURCE_DIR} is not the release libghostty-vt ${PHARO_GHOSTTY_VT_VERSION} (LIB_VERSION '${pharo_ghostty_mark}')")
endif()

# Without the patch some output stops the VM for seconds
file(STRINGS "${ghostty-vt_SOURCE_DIR}/src/terminal/page.zig" pharo_ghostty_mark REGEX "^pub const grapheme_max_len = 16;")
if(NOT pharo_ghostty_mark)
    message(FATAL_ERROR "GhosttyPlugin: ${ghostty-vt_SOURCE_DIR} is not patched (there: patch -p1 -i ${pharo_ghostty_patch})")
endif()

set(pharo_ghostty_out "${CMAKE_CURRENT_BINARY_DIR}/deps/ghostty-vt-out")
set(pharo_ghostty_cache "${CMAKE_CURRENT_BINARY_DIR}/deps/ghostty-vt-cache")
set(pharo_ghostty_library "${pharo_ghostty_out}/lib/libghostty-vt.a")
set(pharo_ghostty_strip "")
if(CMAKE_STRIP MATCHES "llvm-strip")      # (with clang; GNU strip refuses the archive: its members have absolute names)
    set(pharo_ghostty_strip COMMAND "${CMAKE_STRIP}" --strip-debug "${pharo_ghostty_library}")
endif()
# What the library is made of: built again when this changes, not at every edit of this file
set(pharo_ghostty_flags -Demit-lib-vt -Doptimize=ReleaseFast -Dstrip=true -Dcpu=baseline -Dtarget=${pharo_ghostty_target})
file(SHA256 "${pharo_ghostty_patch}" pharo_ghostty_hash)
set(pharo_ghostty_text "${PHARO_GHOSTTY_VT_SHA256} ${pharo_ghostty_hash} ${PHARO_GHOSTTY_VT_DEPS_SHA256} zig ${PHARO_ZIG_VERSION} ${pharo_ghostty_flags}\n")
set(pharo_ghostty_old "")
if(EXISTS "${pharo_ghostty_out}.flags")
    file(READ "${pharo_ghostty_out}.flags" pharo_ghostty_old)
endif()
if(NOT pharo_ghostty_old STREQUAL pharo_ghostty_text)
    file(WRITE "${pharo_ghostty_out}.flags" "${pharo_ghostty_text}")
endif()
add_custom_command(OUTPUT "${pharo_ghostty_library}"
    COMMAND ${CMAKE_COMMAND} -E remove_directory "${pharo_ghostty_cache}"
    COMMAND ${CMAKE_COMMAND} -E env
        "ZIG_GLOBAL_CACHE_DIR=${pharo_ghostty_cache}/global" "ZIG_LOCAL_CACHE_DIR=${pharo_ghostty_cache}/local"
        "${pharo_zig}" build -j4 --prefix "${pharo_ghostty_out}" --system "${ghostty-vt-deps_SOURCE_DIR}"
        ${pharo_ghostty_flags}
    ${pharo_ghostty_strip}
    COMMAND ${CMAKE_COMMAND} -E remove_directory "${pharo_ghostty_cache}"
    WORKING_DIRECTORY "${ghostty-vt_SOURCE_DIR}"
    DEPENDS "${pharo_ghostty_out}.flags"
    COMMENT "Compiling libghostty-vt ${PHARO_GHOSTTY_VT_VERSION} for ${pharo_ghostty_target} (about 3 minutes)"
    VERBATIM)
add_custom_target(pharo_ghostty_vt_build DEPENDS "${pharo_ghostty_library}")
add_library(pharo_ghostty_vt STATIC IMPORTED)
set_target_properties(pharo_ghostty_vt PROPERTIES
    IMPORTED_LOCATION "${pharo_ghostty_library}"
    INTERFACE_INCLUDE_DIRECTORIES "${ghostty-vt_SOURCE_DIR}/include"
    INTERFACE_COMPILE_DEFINITIONS GHOSTTY_STATIC)
add_dependencies(pharo_ghostty_vt pharo_ghostty_vt_build)

# One licence file next to the plugin, for the code that the archive holds
# ("use": "linked" in deps/libghostty-vt-third-party.json; aro only builds) and
# for what these parts took from others.  LLVM's compiler-rt, from which Zig's
# is ported too, asks for no notice in a binary (the exception of its licence).
if(APPLE)
    set(PHARO_GHOSTTY_LICENSE_DIR "${EXECUTABLE_OUTPUT_PATH}/${VM_EXECUTABLE_NAME}.app/Contents/Resources")
else()
    set(PHARO_GHOSTTY_LICENSE_DIR "${LIBRARY_OUTPUT_DIRECTORY}")
endif()
get_filename_component(pharo_zig_dir "${pharo_zig}" DIRECTORY)
# The BSD-3-Clause notice of PyTorch, inside the one header of simdutf (as in cmake/simdutf.cmake)
pharo_third_party_notice(ghostty-vt "${ghostty-vt_SOURCE_DIR}/pkg/simdutf/vendor/simdutf.h"
    LICENSE.ghostty-vt-isadetection pharo_ghostty_isadetection START "/* From\nhttps://github.com/endorno/pytorch")
set(pharo_ghostty_licences
    "libghostty-vt ${PHARO_GHOSTTY_VT_VERSION}|${ghostty-vt_SOURCE_DIR}/LICENSE"
    "simdutf 9.0.0|${ghostty-vt_SOURCE_DIR}/pkg/simdutf/vendor/LICENSE-MIT"
    "PyTorch's CPU detection (in simdutf)|${pharo_ghostty_isadetection}"
    "Highway 1.2.0|${ghostty-vt-deps_SOURCE_DIR}/N-V-__8AAGmZhABbsPJLfbqrh6JTHsXhY6qCaLAQyx25e0XE/LICENSE-BSD3"
    "Wuffs 0.4.0-alpha.10|${ghostty-vt-deps_SOURCE_DIR}/N-V-__8AAP5JWgCGP_AD0teWpa4krRvE9VPZzvviGdbmN4jI/LICENSE-MIT"
    "translate-c 2.0.0|${ghostty-vt-deps_SOURCE_DIR}/translate_c-2.0.0-Q_BUWltOBwBYABF84EUL208pIFeUIwbBs29FmVBaafN5/LICENSE"
    "uucode 0.2.0|${ghostty-vt-deps_SOURCE_DIR}/uucode-0.2.0-ZZjBPm6FVgBcY-79AHV8ckQj86z0JwOyVyj89VeZrEiv/LICENSE.md"
    # (uucode's archive names this licence but does not hold it; aro's does)
    "Unicode data (in uucode)|${ghostty-vt-deps_SOURCE_DIR}/aro-0.0.0-JSD1QtuBNwCASyBtNF3pqTl_W3oAJQGEVyFAtrBSE_Pa/LICENSE-UNICODE"
    # (named by libghostty-vt's UTF8Decoder.zig and by uucode, held by neither archive)
    "Bjoern Hoehrmann's UTF-8 decoder (in libghostty-vt and uucode)|${CMAKE_CURRENT_SOURCE_DIR}/plugins/GhosttyPlugin/LICENSE.hoehrmann-utf8"
    # (named by libghostty-vt's x11_color.zig, held by no archive)
    "X11's colour names, rgb.txt (in libghostty-vt)|${CMAKE_CURRENT_SOURCE_DIR}/plugins/GhosttyPlugin/LICENSE.x11-rgb"
    "Zig ${PHARO_ZIG_VERSION} (standard library and compiler-rt)|${pharo_zig_dir}/LICENSE"
    # (cos, exp, log and others are ported from it)
    "musl (mathematics in Zig's compiler-rt)|${pharo_zig_dir}/lib/libc/musl/COPYRIGHT")
set(pharo_ghostty_text "")
foreach(pharo_ghostty_item IN LISTS pharo_ghostty_licences)
    string(REPLACE "|" ";" pharo_ghostty_item "${pharo_ghostty_item}")
    list(GET pharo_ghostty_item 0 pharo_ghostty_name)
    list(GET pharo_ghostty_item 1 pharo_ghostty_file)
    if(NOT EXISTS "${pharo_ghostty_file}")
        message(FATAL_ERROR "GhosttyPlugin: no licence of ${pharo_ghostty_name} (${pharo_ghostty_file})")
    endif()
    file(READ "${pharo_ghostty_file}" pharo_ghostty_licence)
    string(APPEND pharo_ghostty_text "==== ${pharo_ghostty_name} ====\n\n${pharo_ghostty_licence}\n")
endforeach()
file(MAKE_DIRECTORY "${PHARO_GHOSTTY_LICENSE_DIR}")
file(WRITE "${PHARO_GHOSTTY_LICENSE_DIR}/LICENSE.ghostty-vt" "${pharo_ghostty_text}")
