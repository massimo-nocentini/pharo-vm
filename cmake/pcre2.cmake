# PCRE2 for the PCRE2Plugin: release 10.49 of PCRE2Project/pcre2, the SAME
# archive as the cairo stack pins (cmake/cairo-stack/pins.txt, the line
# "pcre2 10.49 ..."; configure stops when the two pins differ), compiled
# twice from its C files, never through its own CMake or configure:
#
#   pharo_pcre2_8   the 8-bit library (pcre2_*_8): ByteStrings (Latin-1) in
#                   non-UTF mode, ByteArrays (raw bytes or UTF-8)
#   pharo_pcre2_32  the 32-bit library (pcre2_*_32): WideStrings, whose
#                   32-bit words are code points, in non-UTF or UTF-32 mode
#
# so that the plugin matches both kinds of Pharo strings in place, without
# conversion.  The JIT (sljit, included by src/pcre2_jit_compile.c) is
# compiled in natively; Emscripten builds the interpreter only.  The settings
# are plugins/PCRE2Plugin/pcre2-config/private/config.h, on the PRIVATE
# include path of the two libraries only.
#
# The archive is taken as cmark-gfm's is (cmake/cmark.cmake): from
# WASM_DEPS_DIR, then <build>/downloads, otherwise downloaded; its SHA256 is
# checked whatever its origin.  -DPCRE2_SOURCE_DIR=<tree> uses a source tree
# instead (an extraction of the same archive).  Either tree must say
# PCRE2_MAJOR 10 and PCRE2_MINOR 49 in src/pcre2.h.generic.
#
# No patch is applied.  The archive's patches/ directory holds upstream's
# backports for OLDER releases; the newest,
# pcre2-10.49-Fix-large-stack-allocation.patch (GHSA-r9hj-j2rw-4q3m), is
# already in 10.49 (src/pcre2_jit_compile.c: STACK_GROWTH_RATE 8192 and the
# large_stack_allocation paths).  That advisory concerns
# pcre2_jit_stack_assign, which the plugin uses for its JIT stacks.
#
# Sources: the 26 files below (both widths) and a copy of
# src/pcre2_chartables.c.dist; left out, since nothing the plugin calls
# references them: pcre2_dfa_match.c, pcre2_convert.c, pcre2_serialize.c,
# pcre2_maketables.c (and the programs pcre2test.c, pcre2grep.c, the POSIX
# wrapper pcre2posix.c, the fuzzers).  Generated at configure time into
# <build>/pcre2-gen (never into the unpacked tree): pcre2.h (a copy of
# src/pcre2.h.generic) and pcre2_chartables.c.
#
# Shared Unicode tables (the user's choice Q7 (c), SPEC section 10): the
# tables of src/pcre2_ucd.c do not depend on the code unit width (the
# ucd_record type is the same for every width; the only width-dependent
# definition in that file is PRIV(dummy_ucd_record), compiled for 32 bits
# only, for code points above 0x10FFFF).  PCRE2 gives them per-width names
# (_pcre2_ucd_records_8, _pcre2_ucd_records_32, ...: pcre2_internal.h, the
# PCRE2_SUFFIX list), so the two libraries would carry two identical copies
# (about 120 KB).  Instead pcre2_ucd.c is compiled ONCE, in pharo_pcre2_32,
# and every source of pharo_pcre2_32 is compiled with -D<name>_32=<name>_8
# for each of its eleven width-independent names (pharo_pcre2_ucd_shared
# below): a token pasted by PCRE2_SUFFIX is rescanned, so every reference and
# the one definition use the _8 name.  pcre2_ucd.c compiled at width 32 thus
# defines the shared tables under their _8 names plus
# _pcre2_dummy_ucd_record_32 (not aliased), and pharo_pcre2_8 does not
# compile pcre2_ucd.c: it takes the tables from pharo_pcre2_32 (an INTERFACE
# link, so that every link that names pharo_pcre2_8 lists pharo_pcre2_32
# after it).  No plugin file includes pcre2_internal.h.  A PCRE2 bump must
# check this list against the new pcre2_ucd.c and pcre2_internal.h (every
# PRIV() definition of pcre2_ucd.c, and which of them are under
# #if PCRE2_CODE_UNIT_WIDTH): the version check below forces that look.
# Proof: `nm` of the plugin shows one definition of each table (WP1), the
# upstream lane of plugins/PCRE2Plugin/tests/run-c-tests.sh runs pcre2test's
# Unicode tests for both widths against libraries built this way (WP3).
#
# Flags (target options come after the VM's -O2 and -g, so they win):
#   -O3 -g0, C_STANDARD 99 with C_EXTENSIONS OFF (-std=c99), as cmark-gfm
#   HAVE_CONFIG_H PCRE2_STATIC NDEBUG PCRE2_CODE_UNIT_WIDTH=<w>: PCRE2_STATIC
#         matters on _WIN32, where without it every pcre2_* symbol is
#         dllexport (pcre2_internal.h) or dllimport (pcre2.h); the plugin
#         target defines it too
#   _DEFAULT_SOURCE on Linux: sljit's MAP_ANONYMOUS is not declared under
#         -std=c99 otherwise
#   PCRE2_PLUGIN_NO_JIT when PCRE2_PLUGIN_JIT is OFF (config.h then leaves
#         SUPPORT_JIT undefined, as on Emscripten)
#   hidden visibility for the two STATIC libraries only: the plugin then
#         exports no pcre2_* or sljit_* symbol (the same process may hold the
#         cairo stack's PCRE2 inside GLib, or MSYS2's libpcre2-8-0.dll); the
#         PCRE2Plugin target keeps the default visibility, since the VM looks
#         its entry points up with dlsym (cmake/plugins.cmake)
#   <build>/pcre2-gen BEFORE every other include directory: a system
#         /usr/include/pcre2.h exists on Linux and in MSYS2
#   PIC natively (the plugin is a shared library); the archives go to deps/,
#         not build/vm/, which cmake/Linux.cmake installs whole
#
# Licences: PCRE2 is BSD-3-Clause WITH PCRE2-exception (LICENCE.md), its JIT
# compiler sljit BSD-2-Clause (deps/sljit/LICENSE).  Natively both are copied
# next to the plugin as LICENSE.pcre2-plugin and LICENSE.sljit
# (Contents/Resources of the bundle on macOS; not LICENSE.pcre2, which is the
# cairo stack's notice for its own PCRE2 in the same directory and would
# overwrite the plugin's copy at build time), always: every native build has the JIT unless
# PCRE2_PLUGIN_JIT is OFF, and LICENCE.md refers to sljit's licence anyway.
# On Emscripten the LICENSES of the fetch put both in
# wasm/THIRD-PARTY-NOTICES.txt (cmake/emscripten/stage.cmake).

include_guard(GLOBAL)

# These three lines stay literal one-liners: packaging/batteries/welcome/libraries.sh reads them
set(PHARO_PCRE2_VERSION 10.49)
set(PHARO_PCRE2_SHA256 53c156e1ba416a20da8e65395daa132da0d80e76910424caca3fcdae7831d384)
set(PHARO_PCRE2_URL "https://github.com/PCRE2Project/pcre2/releases/download/pcre2-${PHARO_PCRE2_VERSION}/pcre2-${PHARO_PCRE2_VERSION}.tar.bz2")
set(PCRE2_SOURCE_DIR "" CACHE PATH
    "A PCRE2 ${PHARO_PCRE2_VERSION} source tree to use instead of the pinned archive")
option(PCRE2_PLUGIN_JIT "Compile the PCRE2 JIT into the PCRE2Plugin" ON)
if(EMSCRIPTEN AND PCRE2_PLUGIN_JIT)
    message(STATUS "PCRE2Plugin: no JIT on Emscripten (PCRE2_PLUGIN_JIT is ignored): the interpreter only")
    set(PCRE2_PLUGIN_JIT OFF)
endif()

# One pin: the cairo stack's line "pcre2 <version> <sha256> <file> <url> ..."
set(pharo_pcre2_pins ${CMAKE_CURRENT_SOURCE_DIR}/cmake/cairo-stack/pins.txt)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${pharo_pcre2_pins})
file(STRINGS ${pharo_pcre2_pins} pharo_pcre2_pin_lines REGEX "^pcre2 ")
list(LENGTH pharo_pcre2_pin_lines pharo_pcre2_pin_count)
set(pharo_pcre2_pin_ok FALSE)
if(pharo_pcre2_pin_count EQUAL 1)
    string(REGEX REPLACE " +" ";" pharo_pcre2_pin_fields "${pharo_pcre2_pin_lines}")
    list(LENGTH pharo_pcre2_pin_fields pharo_pcre2_pin_field_count)
    if(pharo_pcre2_pin_field_count GREATER 4)
        list(GET pharo_pcre2_pin_fields 1 pharo_pcre2_pin_version)
        list(GET pharo_pcre2_pin_fields 2 pharo_pcre2_pin_sha256)
        list(GET pharo_pcre2_pin_fields 4 pharo_pcre2_pin_url)
        if(pharo_pcre2_pin_version STREQUAL PHARO_PCRE2_VERSION
           AND pharo_pcre2_pin_sha256 STREQUAL PHARO_PCRE2_SHA256
           AND pharo_pcre2_pin_url STREQUAL PHARO_PCRE2_URL)
            set(pharo_pcre2_pin_ok TRUE)
        endif()
    endif()
endif()
if(NOT pharo_pcre2_pin_ok)
    message(FATAL_ERROR "cmake/pcre2.cmake and cmake/cairo-stack/pins.txt pin different PCRE2 archives "
        "(pins.txt: '${pharo_pcre2_pin_lines}'; pcre2.cmake: ${PHARO_PCRE2_VERSION} ${PHARO_PCRE2_SHA256} ${PHARO_PCRE2_URL})")
endif()

if(PCRE2_SOURCE_DIR)
    get_filename_component(pcre2_SOURCE_DIR "${PCRE2_SOURCE_DIR}" ABSOLUTE)
    foreach(pharo_pcre2_file IN ITEMS LICENCE.md deps/sljit/LICENSE)
        if(NOT EXISTS "${pcre2_SOURCE_DIR}/${pharo_pcre2_file}")
            message(FATAL_ERROR "PCRE2Plugin: ${pcre2_SOURCE_DIR} has no ${pharo_pcre2_file}")
        endif()
    endforeach()
    if(EMSCRIPTEN)    # what pharo_wasm_dep_fetch would have recorded
        set_property(GLOBAL APPEND PROPERTY PHARO_WASM_NOTICES
            "pcre2|${PHARO_PCRE2_VERSION}|${pcre2_SOURCE_DIR}|local tree|${pcre2_SOURCE_DIR}/LICENCE.md|${pcre2_SOURCE_DIR}/deps/sljit/LICENSE")
    endif()
else()
    if(NOT COMMAND pharo_wasm_dep_fetch)       # Emscripten has it already (cmake/emscripten/deps)
        include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/deps/fetch.cmake)
    endif()
    pharo_wasm_dep_fetch(pcre2
        VERSION ${PHARO_PCRE2_VERSION}
        URL "${PHARO_PCRE2_URL}"
        SHA256 ${PHARO_PCRE2_SHA256}
        FILE pcre2-${PHARO_PCRE2_VERSION}.tar.bz2
        LICENSES LICENCE.md deps/sljit/LICENSE)
endif()

# The tree must be the pin (this also guards the Q7 alias list below)
if(NOT EXISTS "${pcre2_SOURCE_DIR}/src/pcre2.h.generic")
    message(FATAL_ERROR "PCRE2Plugin: ${pcre2_SOURCE_DIR} has no src/pcre2.h.generic")
endif()
file(STRINGS "${pcre2_SOURCE_DIR}/src/pcre2.h.generic" pharo_pcre2_marks
     REGEX "^#define PCRE2_(MAJOR|MINOR) +[0-9]+$")
string(REGEX REPLACE "#define +| +" " " pharo_pcre2_marks "${pharo_pcre2_marks}")
string(STRIP "${pharo_pcre2_marks}" pharo_pcre2_marks)
if(NOT pharo_pcre2_marks STREQUAL "PCRE2_MAJOR 10; PCRE2_MINOR 49")
    message(FATAL_ERROR "PCRE2Plugin: ${pcre2_SOURCE_DIR} is not PCRE2 ${PHARO_PCRE2_VERSION} "
        "(its src/pcre2.h.generic says '${pharo_pcre2_marks}', not PCRE2_MAJOR 10 and PCRE2_MINOR 49)")
endif()

set(pharo_pcre2_dir ${CMAKE_CURRENT_SOURCE_DIR}/plugins/PCRE2Plugin)
set(pharo_pcre2_gen ${CMAKE_CURRENT_BINARY_DIR}/pcre2-gen)
set(pharo_pcre2_sources "")
foreach(pharo_pcre2_file IN ITEMS
        pcre2_auto_possess.c pcre2_chkdint.c pcre2_compile.c pcre2_compile_cgroup.c pcre2_compile_class.c
        pcre2_config.c pcre2_context.c pcre2_error.c pcre2_extuni.c pcre2_find_bracket.c pcre2_jit_compile.c
        pcre2_match.c pcre2_match_data.c pcre2_match_next.c pcre2_newline.c pcre2_ord2utf.c pcre2_pattern_info.c
        pcre2_script_run.c pcre2_string_utils.c pcre2_study.c pcre2_substitute.c pcre2_substring.c pcre2_tables.c
        pcre2_valid_utf.c pcre2_xclass.c)
    list(APPEND pharo_pcre2_sources ${pcre2_SOURCE_DIR}/src/${pharo_pcre2_file})
endforeach()
set(pharo_pcre2_ucd ${pcre2_SOURCE_DIR}/src/pcre2_ucd.c)
foreach(pharo_pcre2_file IN LISTS pharo_pcre2_sources pharo_pcre2_ucd ITEMS
        ${pcre2_SOURCE_DIR}/src/pcre2_chartables.c.dist ${pcre2_SOURCE_DIR}/deps/sljit/sljit_src/sljitLir.c)
    if(NOT EXISTS "${pharo_pcre2_file}")
        message(FATAL_ERROR "PCRE2Plugin: no ${pharo_pcre2_file}")
    endif()
endforeach()
file(MAKE_DIRECTORY ${pharo_pcre2_gen})
configure_file(${pcre2_SOURCE_DIR}/src/pcre2.h.generic ${pharo_pcre2_gen}/pcre2.h COPYONLY)
configure_file(${pcre2_SOURCE_DIR}/src/pcre2_chartables.c.dist ${pharo_pcre2_gen}/pcre2_chartables.c COPYONLY)

# The width-independent definitions of src/pcre2_ucd.c (Q7, above): every
# PRIV() it defines but PRIV(dummy_ucd_record)
set(pharo_pcre2_ucd_shared
    ucd_records ucd_stage1 ucd_stage2 ucd_caseless_sets ucd_turkish_dotted_i_caseset
    ucd_nocase_ranges ucd_nocase_ranges_size ucd_digit_sets ucd_script_sets ucd_boolprop_sets
    unicode_version)
set(pharo_pcre2_ucd_aliases "")
foreach(pharo_pcre2_name IN LISTS pharo_pcre2_ucd_shared)
    list(APPEND pharo_pcre2_ucd_aliases _pcre2_${pharo_pcre2_name}_32=_pcre2_${pharo_pcre2_name}_8)
endforeach()

foreach(w 8 32)
    if(w EQUAL 32)
        add_library(pharo_pcre2_${w} STATIC ${pharo_pcre2_sources} ${pharo_pcre2_ucd} ${pharo_pcre2_gen}/pcre2_chartables.c)
        target_compile_definitions(pharo_pcre2_${w} PRIVATE ${pharo_pcre2_ucd_aliases})
    else()
        add_library(pharo_pcre2_${w} STATIC ${pharo_pcre2_sources} ${pharo_pcre2_gen}/pcre2_chartables.c)
    endif()
    target_include_directories(pharo_pcre2_${w} BEFORE PRIVATE
        ${pharo_pcre2_dir}/pcre2-config/private ${pharo_pcre2_gen} ${pcre2_SOURCE_DIR}/src)
    target_compile_definitions(pharo_pcre2_${w} PRIVATE HAVE_CONFIG_H PCRE2_STATIC NDEBUG PCRE2_CODE_UNIT_WIDTH=${w})
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(pharo_pcre2_${w} PRIVATE _DEFAULT_SOURCE)   # MAP_ANONYMOUS under -std=c99
    endif()
    if(NOT PCRE2_PLUGIN_JIT)
        target_compile_definitions(pharo_pcre2_${w} PRIVATE PCRE2_PLUGIN_NO_JIT)
    endif()
    target_compile_options(pharo_pcre2_${w} PRIVATE -O3 -g0)
    set_target_properties(pharo_pcre2_${w} PROPERTIES
        C_STANDARD 99 C_EXTENSIONS OFF
        C_VISIBILITY_PRESET hidden
        ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/deps)
    if(NOT EMSCRIPTEN)
        set_target_properties(pharo_pcre2_${w} PROPERTIES POSITION_INDEPENDENT_CODE ON)
    endif()
endforeach()
# the 8-bit library's Unicode tables are in pharo_pcre2_32 (Q7, above)
target_link_libraries(pharo_pcre2_8 INTERFACE pharo_pcre2_32)

if(NOT EMSCRIPTEN)
    # next to the plugin on Linux and Windows (build/vm/, packaged whole), in
    # Contents/Resources of the bundle on macOS, as cmark-gfm's
    if(OSX)
        set(PHARO_PCRE2_LICENSE_DIR "${EXECUTABLE_OUTPUT_PATH}/${VM_EXECUTABLE_NAME}.app/Contents/Resources")
    else()
        set(PHARO_PCRE2_LICENSE_DIR "${LIBRARY_OUTPUT_DIRECTORY}")
    endif()
    configure_file(${pcre2_SOURCE_DIR}/LICENCE.md ${PHARO_PCRE2_LICENSE_DIR}/LICENSE.pcre2-plugin COPYONLY)
    configure_file(${pcre2_SOURCE_DIR}/deps/sljit/LICENSE ${PHARO_PCRE2_LICENSE_DIR}/LICENSE.sljit COPYONLY)
endif()
