# Tree-sitter runtime and bundled grammars for TreeSitterPlugin.
#
# Runtime (MIT, ABI 15 / min ABI 13):
#   tree-sitter 0.27.3 (lib/src/lib.c)
#
# Bundled MIT grammars (17 languages from 14 pinned tarballs, all pure C11,
# zero C++, ABI 13-15, zero symbol clashes, per-source include isolation so
# ABI 14 and ABI 15 tree_sitter/parser.h headers never shadow each other):
#   json            tree-sitter/tree-sitter-json 0.24.8
#   c               tree-sitter/tree-sitter-c 0.24.2
#   javascript      tree-sitter/tree-sitter-javascript 0.25.0
#   python          tree-sitter/tree-sitter-python 0.25.0
#   smalltalk       tom95/tree-sitter-smalltalk f5d63d37
#   tonel           exercism/tree-sitter-pharo-smalltalk 53722ebc
#   html            tree-sitter/tree-sitter-html 0.23.2
#   css             tree-sitter/tree-sitter-css 0.25.0
#   rust            tree-sitter/tree-sitter-rust 0.24.2
#   sql             DerekStride/tree-sitter-sql 0.3.13 (gh-pages 2d088525)
#   toml            tree-sitter-grammars/tree-sitter-toml 0.7.0
#   yaml            tree-sitter-grammars/tree-sitter-yaml 0.7.2
#   bash            tree-sitter/tree-sitter-bash 0.25.1
#   markdown        tree-sitter-grammars/tree-sitter-markdown 0.5.4 (block)
#   markdown_inline tree-sitter-grammars/tree-sitter-markdown 0.5.4 (inline)
#   typescript      tree-sitter/tree-sitter-typescript 0.23.2 (typescript)
#   tsx             tree-sitter/tree-sitter-typescript 0.23.2 (tsx)

include_guard(GLOBAL)

set(PHARO_TREESITTER_VERSION 0.27.3)
set(PHARO_TREESITTER_SHA256 4aa0c32f52ea3088a26e96caded6c663ff8f10069a0e11011f15f320c0e0e0d7)
set(PHARO_TREESITTER_URL "https://github.com/tree-sitter/tree-sitter/archive/refs/tags/v${PHARO_TREESITTER_VERSION}.tar.gz")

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

# Fetch all 14 pinned MIT grammar archives
pharo_wasm_dep_fetch(tree-sitter-json
    VERSION 0.24.8
    URL "https://github.com/tree-sitter/tree-sitter-json/archive/refs/tags/v0.24.8.tar.gz"
    SHA256 acf6e8362457e819ed8b613f2ad9a0e1b621a77556c296f3abea58f7880a9213
    FILE tree-sitter-json-0.24.8.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-c
    VERSION 0.24.2
    URL "https://github.com/tree-sitter/tree-sitter-c/archive/refs/tags/v0.24.2.tar.gz"
    SHA256 2eeb4db31f8fa0865e45488503d13403923bcb485a1bdb637abff8c42dd97364
    FILE tree-sitter-c-0.24.2.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-javascript
    VERSION 0.25.0
    URL "https://github.com/tree-sitter/tree-sitter-javascript/archive/refs/tags/v0.25.0.tar.gz"
    SHA256 9712fc283d3dc01d996d20b6392143445d05867a7aad76fdd723824468428b86
    FILE tree-sitter-javascript-0.25.0.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-python
    VERSION 0.25.0
    URL "https://github.com/tree-sitter/tree-sitter-python/archive/refs/tags/v0.25.0.tar.gz"
    SHA256 4609a3665a620e117acf795ff01b9e965880f81745f287a16336f4ca86cf270c
    FILE tree-sitter-python-0.25.0.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-smalltalk
    VERSION f5d63d37
    URL "https://github.com/tom95/tree-sitter-smalltalk/archive/f5d63d37ebb135fd0eb0441a51d5ccdf933c6537.tar.gz"
    SHA256 3e79c523a7b2fe036f5e0f09a31788fa09a12af4057edcfeacbe2690d10562f6
    FILE tree-sitter-smalltalk-f5d63d37.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-pharo-smalltalk
    VERSION 53722ebc
    URL "https://github.com/exercism/tree-sitter-pharo-smalltalk/archive/53722ebc287e37d402f97716671a70635f1eb805.tar.gz"
    SHA256 60ffec398049c7db64d6a3ab59f68d25e82f9422eb45d484c928c61099999c8d
    FILE tree-sitter-pharo-smalltalk-53722ebc.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-html
    VERSION 0.23.2
    URL "https://github.com/tree-sitter/tree-sitter-html/archive/refs/tags/v0.23.2.tar.gz"
    SHA256 21fa4f2d4dcb890ef12d09f4979a0007814f67f1c7294a9b17b0108a09e45ef7
    FILE tree-sitter-html-0.23.2.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-css
    VERSION 0.25.0
    URL "https://github.com/tree-sitter/tree-sitter-css/archive/refs/tags/v0.25.0.tar.gz"
    SHA256 03965344d8c0435dc54fb45b281578420bb7db8b99df4d34e7e74105a274cb79
    FILE tree-sitter-css-0.25.0.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-rust
    VERSION 0.24.2
    URL "https://github.com/tree-sitter/tree-sitter-rust/archive/refs/tags/v0.24.2.tar.gz"
    SHA256 061e90a539a55a6aa65dceb0ad6425c50ab1a6e3e6d4ba430e2795ed4550f10e
    FILE tree-sitter-rust-0.24.2.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-sql
    VERSION 0.3.13-2d088525
    URL "https://github.com/DerekStride/tree-sitter-sql/archive/2d088525f3f986108d969dab526a0d7129281e24.tar.gz"
    SHA256 83eda1513d7568d6ea301af98150646b80eca47f79811cef6c4b909c80ddec66
    FILE tree-sitter-sql-0.3.13-2d088525.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-toml
    VERSION 0.7.0
    URL "https://github.com/tree-sitter-grammars/tree-sitter-toml/archive/refs/tags/v0.7.0.tar.gz"
    SHA256 7d52a7d4884f307aabc872867c69084d94456d8afcdc63b0a73031a8b29036dc
    FILE tree-sitter-toml-0.7.0.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-yaml
    VERSION 0.7.2
    URL "https://github.com/tree-sitter-grammars/tree-sitter-yaml/archive/refs/tags/v0.7.2.tar.gz"
    SHA256 aeaff5731bb8b66c7054c8aed33cd5edea5f4cd2ac71654f3f6c2ba2073d8fac
    FILE tree-sitter-yaml-0.7.2.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-bash
    VERSION 0.25.1
    URL "https://github.com/tree-sitter/tree-sitter-bash/archive/refs/tags/v0.25.1.tar.gz"
    SHA256 2e785a761225b6c433410ef9c7b63cfb0a4e83a35a19e0f2aec140b42c06b52d
    FILE tree-sitter-bash-0.25.1.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-markdown
    VERSION 0.5.4
    URL "https://github.com/tree-sitter-grammars/tree-sitter-markdown/archive/refs/tags/v0.5.4.tar.gz"
    SHA256 481ce2c1cce7b1130bc8455c186052bd0fa461f1ff488666994c6a3da7fca2ac
    FILE tree-sitter-markdown-0.5.4.tar.gz
    LICENSES LICENSE)

pharo_wasm_dep_fetch(tree-sitter-typescript
    VERSION 0.23.2
    URL "https://github.com/tree-sitter/tree-sitter-typescript/archive/refs/tags/v0.23.2.tar.gz"
    SHA256 2c4ce711ae8d1218a3b2f899189298159d672870b5b34dff5d937bed2f3e8983
    FILE tree-sitter-typescript-0.23.2.tar.gz
    LICENSES LICENSE)

set(pharo_ts_sources "${tree-sitter_SOURCE_DIR}/lib/src/lib.c")
set(pharo_ts_hl_decls "")

# Helper: register a grammar's C files (with isolated per-file include dir) and
# embed its upstream queries/highlights.scm as a static byte array.
function(pharo_ts_add_grammar c_ident src_dir has_scanner hl_file)
    set(_p "${src_dir}/parser.c")
    if(NOT EXISTS "${_p}")
        message(FATAL_ERROR "TreeSitterPlugin: missing ${_p}")
    endif()
    set(_files "${_p}")
    if(has_scanner)
        set(_s "${src_dir}/scanner.c")
        if(NOT EXISTS "${_s}")
            message(FATAL_ERROR "TreeSitterPlugin: missing ${_s}")
        endif()
        list(APPEND _files "${_s}")
    endif()
    set_source_files_properties(${_files} PROPERTIES INCLUDE_DIRECTORIES "${src_dir}")
    set(pharo_ts_sources "${pharo_ts_sources};${_files}" PARENT_SCOPE)

    if(NOT EXISTS "${hl_file}")
        message(FATAL_ERROR "TreeSitterPlugin: missing highlights query ${hl_file}")
    endif()
    file(READ "${hl_file}" _hex HEX)
    string(LENGTH "${_hex}" _hex_len)
    math(EXPR _byte_len "${_hex_len} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")
    string(CONCAT _decl
        "${pharo_ts_hl_decls}"
        "static const unsigned char ts_highlights_${c_ident}[] = {\n${_bytes}0x00\n};\n"
        "static const size_t ts_highlights_${c_ident}_len = ${_byte_len}u;\n")
    set(pharo_ts_hl_decls "${_decl}" PARENT_SCOPE)
endfunction()

pharo_ts_add_grammar(json            "${tree-sitter-json_SOURCE_DIR}/src"                                 FALSE "${tree-sitter-json_SOURCE_DIR}/queries/highlights.scm")
pharo_ts_add_grammar(c               "${tree-sitter-c_SOURCE_DIR}/src"                                    FALSE "${tree-sitter-c_SOURCE_DIR}/queries/highlights.scm")
pharo_ts_add_grammar(javascript      "${tree-sitter-javascript_SOURCE_DIR}/src"                           TRUE  "${tree-sitter-javascript_SOURCE_DIR}/queries/highlights.scm")
pharo_ts_add_grammar(python          "${tree-sitter-python_SOURCE_DIR}/src"                               TRUE  "${tree-sitter-python_SOURCE_DIR}/queries/highlights.scm")
pharo_ts_add_grammar(smalltalk       "${tree-sitter-smalltalk_SOURCE_DIR}/src"                            FALSE "${tree-sitter-smalltalk_SOURCE_DIR}/queries/highlights.scm")
pharo_ts_add_grammar(tonel           "${tree-sitter-pharo-smalltalk_SOURCE_DIR}/src"                      FALSE "${tree-sitter-pharo-smalltalk_SOURCE_DIR}/queries/highlights.scm")
pharo_ts_add_grammar(html            "${tree-sitter-html_SOURCE_DIR}/src"                                 TRUE  "${tree-sitter-html_SOURCE_DIR}/queries/highlights.scm")
pharo_ts_add_grammar(css             "${tree-sitter-css_SOURCE_DIR}/src"                                  TRUE  "${tree-sitter-css_SOURCE_DIR}/queries/highlights.scm")
pharo_ts_add_grammar(rust            "${tree-sitter-rust_SOURCE_DIR}/src"                                 TRUE  "${tree-sitter-rust_SOURCE_DIR}/queries/highlights.scm")
pharo_ts_add_grammar(sql             "${tree-sitter-sql_SOURCE_DIR}/src"                                  TRUE  "${tree-sitter-sql_SOURCE_DIR}/queries/highlights.scm")
pharo_ts_add_grammar(toml            "${tree-sitter-toml_SOURCE_DIR}/src"                                 TRUE  "${tree-sitter-toml_SOURCE_DIR}/queries/highlights.scm")
pharo_ts_add_grammar(yaml            "${tree-sitter-yaml_SOURCE_DIR}/src"                                 TRUE  "${tree-sitter-yaml_SOURCE_DIR}/queries/highlights.scm")
pharo_ts_add_grammar(bash            "${tree-sitter-bash_SOURCE_DIR}/src"                                 TRUE  "${tree-sitter-bash_SOURCE_DIR}/queries/highlights.scm")
pharo_ts_add_grammar(markdown        "${tree-sitter-markdown_SOURCE_DIR}/tree-sitter-markdown/src"        TRUE  "${tree-sitter-markdown_SOURCE_DIR}/tree-sitter-markdown/queries/highlights.scm")
pharo_ts_add_grammar(markdown_inline "${tree-sitter-markdown_SOURCE_DIR}/tree-sitter-markdown-inline/src" TRUE  "${tree-sitter-markdown_SOURCE_DIR}/tree-sitter-markdown-inline/queries/highlights.scm")
pharo_ts_add_grammar(typescript      "${tree-sitter-typescript_SOURCE_DIR}/typescript/src"                TRUE  "${tree-sitter-typescript_SOURCE_DIR}/queries/highlights.scm")
pharo_ts_add_grammar(tsx             "${tree-sitter-typescript_SOURCE_DIR}/tsx/src"                       TRUE  "${tree-sitter-typescript_SOURCE_DIR}/queries/highlights.scm")

# Generate deps/treesitter-gen/ts_highlights_gen.h
set(pharo_ts_gen_dir "${CMAKE_CURRENT_BINARY_DIR}/deps/treesitter-gen")
file(MAKE_DIRECTORY "${pharo_ts_gen_dir}")
string(CONCAT _ts_hl_header
    "/* Generated by cmake/tree-sitter.cmake from pinned upstream highlights.scm files. */\n"
    "#ifndef PHARO_TS_HIGHLIGHTS_GEN_H\n"
    "#define PHARO_TS_HIGHLIGHTS_GEN_H\n"
    "#include <stddef.h>\n"
    "${pharo_ts_hl_decls}"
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
    foreach(_lic IN ITEMS
            tree-sitter
            tree-sitter-json
            tree-sitter-c
            tree-sitter-javascript
            tree-sitter-python
            tree-sitter-smalltalk
            tree-sitter-pharo-smalltalk
            tree-sitter-html
            tree-sitter-css
            tree-sitter-rust
            tree-sitter-sql
            tree-sitter-toml
            tree-sitter-yaml
            tree-sitter-bash
            tree-sitter-markdown
            tree-sitter-typescript)
        configure_file(${${_lic}_SOURCE_DIR}/LICENSE ${PHARO_TS_LICENSE_DIR}/LICENSE.${_lic} COPYONLY)
    endforeach()
endif()
