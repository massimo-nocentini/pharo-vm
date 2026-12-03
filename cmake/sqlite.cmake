# SQLite for the SQLitePlugin: release 3.54.1, the amalgamation (sqlite3.c,
# sqlite3.h, sqlite3ext.h, shell.c) of sqlite.org, compiled from sqlite3.c
# alone, never through a build system of the archive, as the hidden static
# library pharo_sqlite:
#
#   SQLITE_THREADSAFE=0   every call runs on the VM thread (statements step in
#                         batches of rows, a progress handler enforces a
#                         timeout): no mutex, no pthread symbol
#   FTS5, R*Tree, the math functions and the session extension (with the
#   preupdate hook it needs) compiled in; JSON is in the core
#
# The list pharo_sqlite_options below is the one place that names the
# options: plugins/SQLitePlugin/tests/run-c-tests.sh reads the block
# `set(pharo_sqlite_options ...)` from this file (rule R6), so the C test
# lanes compile sqlite3.c exactly as this file does.  Keep one option per line.
#
# The archive is taken as every pinned archive is (cmake/emscripten/deps/
# fetch.cmake): from WASM_DEPS_DIR, then <build>/downloads, otherwise
# downloaded from sqlite.org; its SHA256 and, with the keyword SHA3_256 of
# that function, the SHA3-256 that sqlite.org publishes on its download page
# are both checked on whichever file was used.  -DSQLITE_SOURCE_DIR=<dir>
# takes an amalgamation directory instead (an extraction of the same zip):
# only the tree check applies then.  Either tree must say
# #define SQLITE_VERSION "3.54.1" in sqlite3.h.
#
# The URL carries the year and the 7-digit version (3.54.1 -> 3540100), so it
# cannot be derived from PHARO_SQLITE_VERSION; it is checked to contain the
# digits derived from it.  The three set(PHARO_SQLITE_...) lines stay literal
# one-liners: packaging/batteries/welcome/libraries.sh reads them.
#
# No patch.  No other pin to agree with: no library of the VM or of the cairo
# stack links SQLite (cmake/cairo-stack/pins.txt lists MSYS2's sqlite as not
# pinned, owning no DLL of the closure).
#
# Flags (target options come after the VM's -O2 and -g, so they win):
#   -O2 -g0 natively, -Os -g0 on Emscripten (SPEC section 10, Q1, whose
#         estimate was +945 KB raw / +414 KB gzip per wasm VM instead of
#         +1.5 MB at -O2; measured: +997,466 B raw / +433,307 B gzip for
#         pharo-web.wasm, +1,045,426 / +455,961 for pharo.wasm, docs/SQLite.md)
#   C_STANDARD 99 with C_EXTENSIONS OFF (-std=c99) for sqlite3.c only (the
#         SQLitePlugin target, glue and engine, is gnu99): sqlite3.c defines
#         _GNU_SOURCE itself under __GNUC__; nothing is included ahead of it
#         (a forced <features.h> breaks mremap)
#   hidden visibility for the STATIC library only (SQLITE_API stays empty):
#         the plugin exports no sqlite3_* symbol, so a system libsqlite3
#         loaded through the FFI cannot clash with it by name; the
#         SQLitePlugin target keeps the default visibility, since the VM looks
#         its entry points up with dlsym (cmake/plugins.cmake)
#   the amalgamation directory BEFORE every other include directory, PUBLIC:
#         Linux and MSYS2 may have a /usr/include/sqlite3.h, and the engine
#         must see the same sqlite3.h and the same options as sqlite3.c
#   PIC natively (the plugin is a shared library); the archive goes to deps/,
#         not build/vm/, which cmake/Linux.cmake installs whole
# No -Werror on sqlite3.c (clang -Wextra gives 7 warnings there, emcc 10+).
#
# Licence: SQLite is in the public domain (no notice is required, neither
# archive has a licence file).  For consistency with the other plugins the
# committed plugins/SQLitePlugin/LICENSE.sqlite-plugin (the blessing and the
# SQLITE_SOURCE_ID of the pin) is copied next to the plugin natively
# (Contents/Resources of the bundle on macOS; the -plugin suffix keeps it from
# colliding with any other notice of that directory), and on Emscripten it is
# appended to the library's item of PHARO_WASM_NOTICES, from which
# cmake/emscripten/stage.cmake writes wasm/THIRD-PARTY-NOTICES.txt (an item
# needs at least 5 fields: <name>|<version>|<url>|<hash>|<licence>).

include_guard(GLOBAL)

# These three lines stay literal one-liners: packaging/batteries/welcome/libraries.sh reads them
set(PHARO_SQLITE_VERSION 3.54.1)
set(PHARO_SQLITE_SHA256 0a9c8e34352dad46006aa82836d5383bff9dc6bc9ce5a60553c05aa30e6ad1f9)
set(PHARO_SQLITE_URL "https://sqlite.org/2026/sqlite-amalgamation-3540100.zip")
set(PHARO_SQLITE_SHA3_256 92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30)
set(SQLITE_SOURCE_DIR "" CACHE PATH
    "An SQLite ${PHARO_SQLITE_VERSION} amalgamation directory to use instead of the pinned archive")

# The compile options (SPEC 2.2), PUBLIC: the engine sees the same sqlite3.h API.
# Always: THREADSAFE=0, DEFAULT_MEMSTATUS=1, MAX_EXPR_DEPTH=1000, MAX_MMAP_SIZE=0,
# OMIT_LOAD_EXTENSION.  Never: DEFAULT_MEMSTATUS=0, MAX_EXPR_DEPTH=0, OMIT_PROGRESS_CALLBACK,
# OMIT_UTF16, OMIT_JSON, OMIT_DECLTYPE, ENABLE_STMT_SCANSTATUS, DEBUG, DEFAULT_UNIX_VFS
# (tests/run-c-tests.sh, rule R6, checks both lists against this block).
set(pharo_sqlite_options
    SQLITE_THREADSAFE=0
    SQLITE_DEFAULT_MEMSTATUS=1
    SQLITE_DQS=0
    SQLITE_OMIT_LOAD_EXTENSION
    SQLITE_OMIT_DEPRECATED
    SQLITE_OMIT_SHARED_CACHE
    SQLITE_LIKE_DOESNT_MATCH_BLOBS
    SQLITE_DEFAULT_WAL_SYNCHRONOUS=1
    SQLITE_STRICT_SUBTYPE=1
    SQLITE_TRUSTED_SCHEMA=0
    SQLITE_MAX_EXPR_DEPTH=1000
    SQLITE_USE_ALLOCA
    SQLITE_MAX_MMAP_SIZE=0
    SQLITE_ENABLE_FTS5
    SQLITE_ENABLE_RTREE
    SQLITE_ENABLE_MATH_FUNCTIONS
    SQLITE_ENABLE_SESSION
    SQLITE_ENABLE_PREUPDATE_HOOK
)

# The URL must name the pinned version: 3.54.1 -> 3540100
if(NOT PHARO_SQLITE_VERSION MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)$")
    message(FATAL_ERROR "cmake/sqlite.cmake: PHARO_SQLITE_VERSION (${PHARO_SQLITE_VERSION}) is not <major>.<minor>.<patch>")
endif()
set(pharo_sqlite_digits "${CMAKE_MATCH_1}")
foreach(pharo_sqlite_part IN ITEMS "${CMAKE_MATCH_2}" "${CMAKE_MATCH_3}")
    if(pharo_sqlite_part LESS 10)
        string(APPEND pharo_sqlite_digits "0")
    endif()
    string(APPEND pharo_sqlite_digits "${pharo_sqlite_part}")
endforeach()
string(APPEND pharo_sqlite_digits "00")
set(pharo_sqlite_file "sqlite-amalgamation-${pharo_sqlite_digits}.zip")
string(FIND "${PHARO_SQLITE_URL}" "/${pharo_sqlite_file}" pharo_sqlite_at)
if(pharo_sqlite_at EQUAL -1 OR NOT PHARO_SQLITE_URL MATCHES "/${pharo_sqlite_file}$")
    message(FATAL_ERROR "cmake/sqlite.cmake: PHARO_SQLITE_URL (${PHARO_SQLITE_URL}) does not name "
        "${pharo_sqlite_file}, the amalgamation of PHARO_SQLITE_VERSION ${PHARO_SQLITE_VERSION} (${pharo_sqlite_digits})")
endif()

set(pharo_sqlite_licence ${CMAKE_CURRENT_SOURCE_DIR}/plugins/SQLitePlugin/LICENSE.sqlite-plugin)
if(NOT EXISTS "${pharo_sqlite_licence}")
    message(FATAL_ERROR "SQLitePlugin: no ${pharo_sqlite_licence}")
endif()

if(SQLITE_SOURCE_DIR)
    get_filename_component(sqlite_SOURCE_DIR "${SQLITE_SOURCE_DIR}" ABSOLUTE)
    if(EMSCRIPTEN)    # what the fetch and the loop below would have recorded
        set_property(GLOBAL APPEND PROPERTY PHARO_WASM_NOTICES
            "sqlite|${PHARO_SQLITE_VERSION}|${sqlite_SOURCE_DIR}|local tree|${pharo_sqlite_licence}")
    endif()
else()
    if(NOT COMMAND pharo_wasm_dep_fetch)       # Emscripten has it already (cmake/emscripten/deps)
        include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/deps/fetch.cmake)
    endif()
    pharo_wasm_dep_fetch(sqlite
        VERSION ${PHARO_SQLITE_VERSION}
        URL "${PHARO_SQLITE_URL}"
        SHA256 ${PHARO_SQLITE_SHA256}
        SHA3_256 ${PHARO_SQLITE_SHA3_256}
        FILE ${pharo_sqlite_file})
    if(EMSCRIPTEN)
        # the fetch recorded sqlite|<version>|<url>|<sha256> (no licence file in the
        # archive): append the committed licence, as cmake/thirdPartyNotice.cmake does
        get_property(pharo_sqlite_items GLOBAL PROPERTY PHARO_WASM_NOTICES)
        set(pharo_sqlite_updated "")
        set(pharo_sqlite_found FALSE)
        foreach(pharo_sqlite_item IN LISTS pharo_sqlite_items)
            string(FIND "${pharo_sqlite_item}" "sqlite|" pharo_sqlite_at)
            if(pharo_sqlite_at EQUAL 0)
                string(APPEND pharo_sqlite_item "|${pharo_sqlite_licence}")
                set(pharo_sqlite_found TRUE)
            endif()
            list(APPEND pharo_sqlite_updated "${pharo_sqlite_item}")
        endforeach()
        if(NOT pharo_sqlite_found)
            message(FATAL_ERROR "SQLitePlugin: PHARO_WASM_NOTICES has no item for sqlite")
        endif()
        set_property(GLOBAL PROPERTY PHARO_WASM_NOTICES "${pharo_sqlite_updated}")
    endif()
endif()

# The tree must be the pin
foreach(pharo_sqlite_name IN ITEMS sqlite3.c sqlite3.h)
    if(NOT EXISTS "${sqlite_SOURCE_DIR}/${pharo_sqlite_name}")
        message(FATAL_ERROR "SQLitePlugin: ${sqlite_SOURCE_DIR} has no ${pharo_sqlite_name}")
    endif()
endforeach()
file(STRINGS "${sqlite_SOURCE_DIR}/sqlite3.h" pharo_sqlite_mark REGEX "^#define SQLITE_VERSION +\"")
string(REGEX REPLACE "^#define SQLITE_VERSION +" "" pharo_sqlite_mark "${pharo_sqlite_mark}")
if(NOT pharo_sqlite_mark STREQUAL "\"${PHARO_SQLITE_VERSION}\"")
    message(FATAL_ERROR "SQLitePlugin: ${sqlite_SOURCE_DIR} is not SQLite ${PHARO_SQLITE_VERSION} "
        "(its sqlite3.h says SQLITE_VERSION ${pharo_sqlite_mark})")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${sqlite_SOURCE_DIR}/sqlite3.h" "${pharo_sqlite_licence}")

add_library(pharo_sqlite STATIC ${sqlite_SOURCE_DIR}/sqlite3.c)
target_include_directories(pharo_sqlite BEFORE PUBLIC ${sqlite_SOURCE_DIR})
target_compile_definitions(pharo_sqlite PUBLIC ${pharo_sqlite_options})
if(EMSCRIPTEN)
    target_compile_options(pharo_sqlite PRIVATE -Os -g0)
else()
    target_compile_options(pharo_sqlite PRIVATE -O2 -g0)
    set_target_properties(pharo_sqlite PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()
set_target_properties(pharo_sqlite PROPERTIES
    C_STANDARD 99 C_EXTENSIONS OFF
    C_VISIBILITY_PRESET hidden
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/deps)

if(NOT EMSCRIPTEN)
    # next to the plugin on Linux and Windows (build/vm/, packaged whole), in
    # Contents/Resources of the bundle on macOS, as PCRE2's
    if(OSX)
        set(PHARO_SQLITE_LICENSE_DIR "${EXECUTABLE_OUTPUT_PATH}/${VM_EXECUTABLE_NAME}.app/Contents/Resources")
    else()
        set(PHARO_SQLITE_LICENSE_DIR "${LIBRARY_OUTPUT_DIRECTORY}")
    endif()
    configure_file(${pharo_sqlite_licence} ${PHARO_SQLITE_LICENSE_DIR}/LICENSE.sqlite-plugin COPYONLY)
endif()
