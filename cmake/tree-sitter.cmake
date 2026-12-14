# Tree-sitter runtime and bundled grammars for TreeSitterPlugin.
#
# Runtime:
#   tree-sitter 0.27.3 (MIT, lib/src/lib.c, ABI 15 / min ABI 13)
# Bundled official grammars (all MIT, pure C11, ABI 14-15, zero C++):
#   json       tree-sitter-json 0.24.8       (src/parser.c)
#   c          tree-sitter-c 0.24.2          (src/parser.c)
#   javascript tree-sitter-javascript 0.25.0 (src/parser.c + src/scanner.c)
#   python     tree-sitter-python 0.25.0     (src/parser.c + src/scanner.c)
#
# Never runs upstream Cargo / CMakeLists.txt: compiled directly as the hidden
# static library pharo_tree_sitter with our flags (-O3 -g0 natively, -Os -g0
# on Emscripten, -DNDEBUG, C11, hidden visibility, PIC natively).  Archives
# come from WASM_DEPS_DIR, then <build>/downloads, else GitHub with strict
# SHA256 verification via pharo_wasm_dep_fetch.  Each grammar's upstream
# queries/highlights.scm is embedded as a byte array into deps/ts_highlights_gen.h
# at configure time so built-in highlighting stays synced with the pinned tags.

include_guard(GLOBAL)

set(PHARO_TREESITTER_VERSION 0.27.3)
set(PHARO_TREESITTER_SHA256 4aa0c32f52ea3088a26e96caded6c663ff8f10069a0e11011f15f320c0e0e0d7)
set(PHARO_TREESITTER_URL "https://github.com/tree-sitter/tree-sitter/archive/refs/tags/v${PHARO_TREESITTER_VERSION}.tar.gz")

set(PHARO_TREESITTER_JSON_VERSION 0.24.8)
set(PHARO_TREESITTER_JSON_SHA256 acf6e8362457e819ed8b613f2ad9a0e1b621a77556c296f3abea58f7880a9213)
set(PHARO_TREESITTER_JSON_URL "https://github.com/tree-sitter/tree-sitter-json/archive/refs/tags/v${PHARO_TREESITTER_JSON_VERSION}.tar.gz")

set(PHARO_TREESITTER_C_VERSION 0.24.2)
set(PHARO_TREESITTER_C_SHA256 2eeb4db31f8fa0865e45488503d13403923bcb485a1bdb637abff8c42dd97364)
set(PHARO_TREESITTER_C_URL "https://github.com/tree-sitter/tree-sitter-c/archive/refs/tags/v${PHARO_TREESITTER_C_VERSION}.tar.gz")

set(PHARO_TREESITTER_JS_VERSION 0.25.0)
set(PHARO_TREESITTER_JS_SHA256 9712fc283d3dc01d996d20b6392143445d05867a7aad76fdd723824468428b86)
set(PHARO_TREESITTER_JS_URL "https://github.com/tree-sitter/tree-sitter-javascript/archive/refs/tags/v${PHARO_TREESITTER_JS_VERSION}.tar.gz")

set(PHARO_TREESITTER_PY_VERSION 0.25.0)
set(PHARO_TREESITTER_PY_SHA256 4609a3665a620e117acf795ff01b9e965880f81745f287a16336f4ca86cf270c)
set(PHARO_TREESITTER_PY_URL "https://github.com/tree-sitter/tree-sitter-python/archive/refs/tags/v${PHARO_TREESITTER_PY_VERSION}.tar.gz")

set(TREESITTER_SOURCE_DIR "" CACHE PATH
    "A tree-sitter ${PHARO_TREESITTER_VERSION} source tree to use instead of the pinned archive")

if(NOT COMMAND pharo_wasm_dep_fetch)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/deps/fetch.cmake)
endif()

if(TREESITTER_SOURCE_DIR)
    get_filename_component(tree-sitter_SOURCE_DIR "${TREESITTER_SOURCE_DIR}" ABSOLUTE)
    if(NOT EXISTS "${tree-sitter_SOURCE_DIR}/LICENSE")
        message(FATAL_ERROR "TreeSitterPlugin: ${tree-sitter_SOURCE_DIR} has no LICENSE")
    endif()
    if(EMSCRIPTEN)
        set_property(GLOBAL APPEND PROPERTY PHARO_WASM_NOTICES
            "tree-sitter|${PHARO_TREESITTER_VERSION}|${tree-sitter_SOURCE_DIR}|local tree|${tree-sitter_SOURCE_DIR}/LICENSE")
    endif()
else()
    pharo_wasm_dep_fetch(tree-sitter
        VERSION ${PHARO_TREESITTER_VERSION}
        URL "${PHARO_TREESITTER_URL}"
        SHA256 ${PHARO_TREESITTER_SHA256}
        FILE tree-sitter-${PHARO_TREESITTER_VERSION}.tar.gz
        LICENSES LICENSE)
endif()

pharo_wasm_dep_fetch(tree-sitter-json
    VERSION ${PHARO_TREESITTER_JSON_VERSION}
    URL "${PHARO_TREESITTER_JSON_URL}"
    SHA256 ${PHARO_TREESITTER_JSON_SHA256}
    FILE tree-sitter-json-${PHARO_TREESITTER_JSON_VERSION}.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-c
    VERSION ${PHARO_TREESITTER_C_VERSION}
    URL "${PHARO_TREESITTER_C_URL}"
    SHA256 ${PHARO_TREESITTER_C_SHA256}
    FILE tree-sitter-c-${PHARO_TREESITTER_C_VERSION}.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-javascript
    VERSION ${PHARO_TREESITTER_JS_VERSION}
    URL "${PHARO_TREESITTER_JS_URL}"
    SHA256 ${PHARO_TREESITTER_JS_SHA256}
    FILE tree-sitter-javascript-${PHARO_TREESITTER_JS_VERSION}.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-python
    VERSION ${PHARO_TREESITTER_PY_VERSION}
    URL "${PHARO_TREESITTER_PY_URL}"
    SHA256 ${PHARO_TREESITTER_PY_SHA256}
    FILE tree-sitter-python-${PHARO_TREESITTER_PY_VERSION}.tar.gz
    LICENSES LICENSE)

# Verify core tree-sitter sources and ABI version
if(NOT EXISTS "${tree-sitter_SOURCE_DIR}/lib/src/lib.c"
   OR NOT EXISTS "${tree-sitter_SOURCE_DIR}/lib/include/tree_sitter/api.h")
    message(FATAL_ERROR "TreeSitterPlugin: ${tree-sitter_SOURCE_DIR} is missing lib/src/lib.c or api.h")
endif()
file(STRINGS "${tree-sitter_SOURCE_DIR}/lib/include/tree_sitter/api.h" pharo_ts_abi_line
     REGEX "^#define TREE_SITTER_LANGUAGE_VERSION 15$")
if(NOT pharo_ts_abi_line)
    message(FATAL_ERROR "TreeSitterPlugin: ${tree-sitter_SOURCE_DIR} does not define TREE_SITTER_LANGUAGE_VERSION 15")
endif()

set(pharo_ts_sources
    ${tree-sitter_SOURCE_DIR}/lib/src/lib.c
    ${tree-sitter-json_SOURCE_DIR}/src/parser.c
    ${tree-sitter-c_SOURCE_DIR}/src/parser.c
    ${tree-sitter-javascript_SOURCE_DIR}/src/parser.c
    ${tree-sitter-javascript_SOURCE_DIR}/src/scanner.c
    ${tree-sitter-python_SOURCE_DIR}/src/parser.c
    ${tree-sitter-python_SOURCE_DIR}/src/scanner.c
)
foreach(pharo_ts_file IN LISTS pharo_ts_sources)
    if(NOT EXISTS "${pharo_ts_file}")
        message(FATAL_ERROR "TreeSitterPlugin: missing expected source ${pharo_ts_file}")
    endif()
endforeach()

# Generate deps/ts_highlights_gen.h from each grammar's queries/highlights.scm
function(pharo_ts_format_hex_array var_name file_path out_var)
    if(NOT EXISTS "${file_path}")
        message(FATAL_ERROR "TreeSitterPlugin: missing highlights query ${file_path}")
    endif()
    file(READ "${file_path}" _hex HEX)
    string(LENGTH "${_hex}" _hex_len)
    math(EXPR _byte_len "${_hex_len} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")
    set(${out_var}
        "static const unsigned char ${var_name}[] = {\n${_bytes}0x00\n};\nstatic const size_t ${var_name}_len = ${_byte_len}u;\n"
        PARENT_SCOPE)
endfunction()

set(pharo_ts_gen_dir "${CMAKE_CURRENT_BINARY_DIR}/deps/treesitter-gen")
file(MAKE_DIRECTORY "${pharo_ts_gen_dir}")

pharo_ts_format_hex_array(ts_highlights_json "${tree-sitter-json_SOURCE_DIR}/queries/highlights.scm" _hl_json)
pharo_ts_format_hex_array(ts_highlights_c "${tree-sitter-c_SOURCE_DIR}/queries/highlights.scm" _hl_c)
pharo_ts_format_hex_array(ts_highlights_javascript "${tree-sitter-javascript_SOURCE_DIR}/queries/highlights.scm" _hl_js)
pharo_ts_format_hex_array(ts_highlights_python "${tree-sitter-python_SOURCE_DIR}/queries/highlights.scm" _hl_py)

string(CONCAT _ts_hl_header
    "/* Generated by cmake/tree-sitter.cmake from pinned upstream highlights.scm files. */\n"
    "#ifndef PHARO_TS_HIGHLIGHTS_GEN_H\n"
    "#define PHARO_TS_HIGHLIGHTS_GEN_H\n"
    "#include <stddef.h>\n"
    "${_hl_json}"
    "${_hl_c}"
    "${_hl_js}"
    "${_hl_py}"
    "#endif /* PHARO_TS_HIGHLIGHTS_GEN_H */\n")
file(WRITE "${pharo_ts_gen_dir}/ts_highlights_gen.h.tmp" "${_ts_hl_header}")
execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${pharo_ts_gen_dir}/ts_highlights_gen.h.tmp"
    "${pharo_ts_gen_dir}/ts_highlights_gen.h")
file(REMOVE "${pharo_ts_gen_dir}/ts_highlights_gen.h.tmp")

add_library(pharo_tree_sitter STATIC ${pharo_ts_sources})
target_include_directories(pharo_tree_sitter
    PRIVATE
        ${tree-sitter_SOURCE_DIR}/lib/src
    PUBLIC
        ${tree-sitter_SOURCE_DIR}/lib/include
        ${pharo_ts_gen_dir}
)
target_compile_definitions(pharo_tree_sitter PRIVATE
    NDEBUG
    TREE_SITTER_HIDE_SYMBOLS
    TREE_SITTER_REUSE_ALLOCATOR)
if(NOT WIN32)
    target_compile_definitions(pharo_tree_sitter PRIVATE
        _POSIX_C_SOURCE=200112L
        _DEFAULT_SOURCE
        _BSD_SOURCE
        _DARWIN_C_SOURCE)
endif()
if(EMSCRIPTEN)
    target_compile_options(pharo_tree_sitter PRIVATE -Os -g0)
else()
    target_compile_options(pharo_tree_sitter PRIVATE -O3 -g0)
endif()
set_target_properties(pharo_tree_sitter PROPERTIES
    C_STANDARD 11
    C_EXTENSIONS OFF
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/deps
    C_VISIBILITY_PRESET hidden)

if(NOT EMSCRIPTEN)
    set_target_properties(pharo_tree_sitter PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if(OSX)
        set(PHARO_TS_LICENSE_DIR "${EXECUTABLE_OUTPUT_PATH}/${VM_EXECUTABLE_NAME}.app/Contents/Resources")
    else()
        set(PHARO_TS_LICENSE_DIR "${LIBRARY_OUTPUT_DIRECTORY}")
    endif()
    configure_file(${tree-sitter_SOURCE_DIR}/LICENSE ${PHARO_TS_LICENSE_DIR}/LICENSE.tree-sitter COPYONLY)
    configure_file(${tree-sitter-json_SOURCE_DIR}/LICENSE ${PHARO_TS_LICENSE_DIR}/LICENSE.tree-sitter-json COPYONLY)
    configure_file(${tree-sitter-c_SOURCE_DIR}/LICENSE ${PHARO_TS_LICENSE_DIR}/LICENSE.tree-sitter-c COPYONLY)
    configure_file(${tree-sitter-javascript_SOURCE_DIR}/LICENSE ${PHARO_TS_LICENSE_DIR}/LICENSE.tree-sitter-javascript COPYONLY)
    configure_file(${tree-sitter-python_SOURCE_DIR}/LICENSE ${PHARO_TS_LICENSE_DIR}/LICENSE.tree-sitter-python COPYONLY)
endif()
