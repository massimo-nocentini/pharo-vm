# llvmir.cmake - Opt-in build-time Unified LLVM IR Instruction Representation
#                Pass 1: native x86-64 ghccc + musttail threaded interpreter (-DLLVM_IR_INTERP=ON)
#                Pass 2: build-time Copy-and-Patch Baseline JIT (-DLLVM_IR_JIT=ON with -DLLVM_IR_INTERP=ON)
#
# Stock StackVM and CoInterpreter (Cogit) builds remain completely untouched when OFF.

if(LLVM_IR_JIT AND NOT LLVM_IR_INTERP)
    message(FATAL_ERROR "LLVM_IR_JIT=ON requires LLVM_IR_INTERP=ON (Pass 2 builds on top of Pass 1)")
endif()

if(NOT LLVM_IR_INTERP)
    return()
endif()

if(NOT FLAVOUR STREQUAL "StackVM")
    message(FATAL_ERROR "LLVM_IR_INTERP=ON is currently supported only for FLAVOUR=StackVM (got FLAVOUR=${FLAVOUR})")
endif()

if(NOT SIZEOF_VOID_P STREQUAL "8" OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    message(FATAL_ERROR "LLVM_IR_INTERP=ON currently requires 64-bit x86_64 (got SIZEOF_VOID_P=${SIZEOF_VOID_P}, arch=${CMAKE_SYSTEM_PROCESSOR})")
endif()

if(EMSCRIPTEN)
    message(FATAL_ERROR "LLVM_IR_INTERP=ON is for native StackVM builds; use WASM_FAST_INTERP for Emscripten")
endif()

set(LLVMIR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/src/llvmir")
set(LLVMIR_BUILD_DIR "${CMAKE_CURRENT_BINARY_DIR}/llvmir")
file(MAKE_DIRECTORY "${LLVMIR_BUILD_DIR}")

# Locate required build-time LLVM tools (zero LLVM dependency at runtime!)
# Prefer the active toolchain / PATH first and always pair opt & llc from the
# exact same LLVM installation as clang (avoiding version mismatches like Clang 23 + opt-18).
set(_llvm_fallback_paths
    /usr/local/bin
    /usr/lib/llvm-23/bin
    /usr/lib/llvm-22/bin
    /usr/lib/llvm-21/bin
    /usr/lib/llvm-20/bin
    /usr/lib/llvm-19/bin
    /usr/lib/llvm-18/bin
    /usr/lib/llvm-17/bin
    /usr/bin
)

find_program(LLVMIR_PYTHON3 NAMES python3 python REQUIRED)

if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    set(LLVMIR_CLANG "${CMAKE_C_COMPILER}" CACHE FILEPATH "Clang executable for canonical LLVM IR emission")
else()
    find_program(LLVMIR_CLANG
        NAMES clang clang-23 clang-22 clang-21 clang-20 clang-19 clang-18 clang-17
        PATHS ${_llvm_fallback_paths}
        NAMES_PER_DIR
        REQUIRED
    )
endif()

get_filename_component(_clang_dir "${LLVMIR_CLANG}" DIRECTORY)
get_filename_component(_clang_real "${LLVMIR_CLANG}" REALPATH)
get_filename_component(_clang_real_dir "${_clang_real}" DIRECTORY)
execute_process(
    COMMAND "${LLVMIR_CLANG}" --version
    OUTPUT_VARIABLE _clang_ver_out
    ERROR_QUIET
)
string(REGEX MATCH "version ([0-9]+)" _ "${_clang_ver_out}")
set(_clang_major "${CMAKE_MATCH_1}")

set(_llvm_tool_hints "${_clang_dir}" "${_clang_real_dir}")
list(REMOVE_DUPLICATES _llvm_tool_hints)
if(_clang_major)
    list(APPEND _llvm_tool_hints "/usr/lib/llvm-${_clang_major}/bin")
    set(_llvm_opt_names "opt-${_clang_major}" "opt")
    set(_llvm_llc_names "llc-${_clang_major}" "llc")
    set(_llvm_objdump_names "llvm-objdump-${_clang_major}" "llvm-objdump")
else()
    set(_llvm_opt_names opt)
    set(_llvm_llc_names llc)
    set(_llvm_objdump_names llvm-objdump)
endif()

find_program(LLVMIR_OPT
    NAMES ${_llvm_opt_names}
    HINTS ${_llvm_tool_hints}
    NAMES_PER_DIR
    NO_DEFAULT_PATH
)
if(NOT LLVMIR_OPT)
    find_program(LLVMIR_OPT
        NAMES ${_llvm_opt_names} opt-23 opt-22 opt-21 opt-20 opt-19 opt-18 opt
        PATHS ${_llvm_fallback_paths}
        NAMES_PER_DIR
        REQUIRED
    )
endif()

find_program(LLVMIR_LLC
    NAMES ${_llvm_llc_names}
    HINTS ${_llvm_tool_hints}
    NAMES_PER_DIR
    NO_DEFAULT_PATH
)
if(NOT LLVMIR_LLC)
    find_program(LLVMIR_LLC
        NAMES ${_llvm_llc_names} llc-23 llc-22 llc-21 llc-20 llc-19 llc-18 llc
        PATHS ${_llvm_fallback_paths}
        NAMES_PER_DIR
        REQUIRED
    )
endif()

find_program(LLVMIR_OBJDUMP
    NAMES ${_llvm_objdump_names}
    HINTS ${_llvm_tool_hints}
    NAMES_PER_DIR
    NO_DEFAULT_PATH
)
if(NOT LLVMIR_OBJDUMP)
    find_program(LLVMIR_OBJDUMP
        NAMES ${_llvm_objdump_names} llvm-objdump-23 llvm-objdump-22 llvm-objdump-21 llvm-objdump-20 llvm-objdump-19 llvm-objdump-18 llvm-objdump
        PATHS ${_llvm_fallback_paths}
        NAMES_PER_DIR
    )
endif()

message(STATUS "LLVM_IR_INTERP=ON: build-time canonical LLVM IR Pass 1 enabled")
message(STATUS "  LLVMIR_CLANG   = ${LLVMIR_CLANG}")
message(STATUS "  LLVMIR_OPT     = ${LLVMIR_OPT}")
message(STATUS "  LLVMIR_LLC     = ${LLVMIR_LLC}")
if(LLVMIR_OBJDUMP)
    message(STATUS "  LLVMIR_OBJDUMP = ${LLVMIR_OBJDUMP}")
endif()

set(LLVMIR_ORIG_INTERP "${VMSOURCEFILES}")
set(LLVMIR_INTERP_C    "${LLVMIR_BUILD_DIR}/interp_llvmir.c")
set(LLVMIR_CANONICAL_LL "${LLVMIR_BUILD_DIR}/canonical.ll")
set(LLVMIR_PASS1_LL    "${LLVMIR_BUILD_DIR}/interp_pass1.ll")
set(LLVMIR_PASS1_BC    "${LLVMIR_BUILD_DIR}/interp_pass1.bc")
set(LLVMIR_PASS1_OBJ   "${LLVMIR_BUILD_DIR}/interp_pass1.o")

set(_llvmir_jit_flag)
set(_llvmir_extra_interp_deps)
if(LLVM_IR_JIT)
    message(STATUS "LLVM_IR_JIT=ON: build-time Copy-and-Patch Baseline JIT (Pass 2) enabled")
    set(_llvmir_jit_flag "--jit")
    set(LLVMIR_STENCILS_X64_LL  "${LLVMIR_BUILD_DIR}/stencils_x86_64.ll")
    set(LLVMIR_STENCILS_X64_BC  "${LLVMIR_BUILD_DIR}/stencils_x86_64.bc")
    set(LLVMIR_STENCILS_X64_OBJ "${LLVMIR_BUILD_DIR}/stencils_x86_64.o")
    set(LLVMIR_STENCILS_X64_H   "${LLVMIR_BUILD_DIR}/stencils_x86_64.h")
    set(_llvmir_extra_interp_deps
        "${LLVMIR_ROOT}/src/jit_pass2.inc"
        "${LLVMIR_STENCILS_X64_H}"
    )
endif()

# Step 1: Rewrite generated interp.c -> interp_llvmir.c (interpretGeneric + caches + bridge)
add_custom_command(
    OUTPUT "${LLVMIR_INTERP_C}"
    COMMAND "${LLVMIR_PYTHON3}" -I "${LLVMIR_ROOT}/tools/prepare_interp.py"
            ${_llvmir_jit_flag}
            "${LLVMIR_ORIG_INTERP}" "${LLVMIR_INTERP_C}" "${LLVMIR_ROOT}/src"
    COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${LLVMIR_INTERP_C}"
    DEPENDS "${LLVMIR_ORIG_INTERP}"
            "${LLVMIR_ROOT}/tools/prepare_interp.py"
            "${LLVMIR_ROOT}/src/runtime_bridge.inc"
            "${LLVMIR_ROOT}/include/spur64_types.h"
            ${_llvmir_extra_interp_deps}
    COMMENT "LLVM-IR: preparing StackInterpreter bridge (${LLVMIR_INTERP_C})"
    VERBATIM
)

# Step 2: Compile Single-Source-of-Truth Spur64 SistaV1 bytecodes -> canonical.ll
add_custom_command(
    OUTPUT "${LLVMIR_CANONICAL_LL}"
    COMMAND "${LLVMIR_CLANG}" -O2 -fno-inline-functions -emit-llvm -S
            -I "${LLVMIR_ROOT}/include"
            "${LLVMIR_ROOT}/src/bytecodes.c"
            -o "${LLVMIR_CANONICAL_LL}"
    DEPENDS "${LLVMIR_ROOT}/src/bytecodes.c"
            "${LLVMIR_ROOT}/include/spur64_types.h"
            "${LLVMIR_ROOT}/include/vm_intrinsics.h"
    COMMENT "LLVM-IR Phase 1: compiling canonical Spur64 SistaV1 instruction IR"
    VERBATIM
)

# Step 3: Lower canonical.ll -> Pass 1 ghccc + musttail + TOS=0/1 interpreter IR
add_custom_command(
    OUTPUT "${LLVMIR_PASS1_LL}"
    COMMAND "${LLVMIR_PYTHON3}" -I "${LLVMIR_ROOT}/tools/lower_pass1.py"
            ${_llvmir_jit_flag}
            "${LLVMIR_CANONICAL_LL}" -o "${LLVMIR_PASS1_LL}"
    DEPENDS "${LLVMIR_CANONICAL_LL}"
            "${LLVMIR_ROOT}/tools/lower_pass1.py"
    COMMENT "LLVM-IR Pass 1: lowering canonical IR to ghccc+musttail threaded interpreter"
    VERBATIM
)

# Step 4: Optimize & codegen interp_pass1.o (zero LLVM dependency at runtime!)
add_custom_command(
    OUTPUT "${LLVMIR_PASS1_OBJ}"
    COMMAND "${LLVMIR_OPT}" -O3 "${LLVMIR_PASS1_LL}" -o "${LLVMIR_PASS1_BC}"
    COMMAND "${LLVMIR_LLC}" -O3 -relocation-model=pic -filetype=obj "${LLVMIR_PASS1_BC}" -o "${LLVMIR_PASS1_OBJ}"
    DEPENDS "${LLVMIR_PASS1_LL}"
    COMMENT "LLVM-IR Pass 1: compiling native x86-64 threaded interpreter object"
    VERBATIM
)

if(LLVM_IR_JIT)
    # Step 5 (Pass 2): Lower the EXACT SAME canonical.ll -> Copy-and-Patch stencils_x86_64.h
    add_custom_command(
        OUTPUT "${LLVMIR_STENCILS_X64_LL}"
        COMMAND "${LLVMIR_PYTHON3}" -I "${LLVMIR_ROOT}/tools/lower_pass2.py"
                "${LLVMIR_CANONICAL_LL}" --target x86_64 -o "${LLVMIR_STENCILS_X64_LL}"
        DEPENDS "${LLVMIR_CANONICAL_LL}"
                "${LLVMIR_ROOT}/tools/lower_pass2.py"
                "${LLVMIR_ROOT}/tools/lower_pass1.py"
        COMMENT "LLVM-IR Pass 2: lowering canonical IR to x86-64 Copy-and-Patch stencils"
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${LLVMIR_STENCILS_X64_OBJ}"
        COMMAND "${LLVMIR_OPT}" -O3 "${LLVMIR_STENCILS_X64_LL}" -o "${LLVMIR_STENCILS_X64_BC}"
        COMMAND "${LLVMIR_LLC}" -mtriple=x86_64-unknown-linux-gnu -relocation-model=pic
                -code-model=small -function-sections -O3 -filetype=obj
                "${LLVMIR_STENCILS_X64_BC}" -o "${LLVMIR_STENCILS_X64_OBJ}"
        DEPENDS "${LLVMIR_STENCILS_X64_LL}"
        COMMENT "LLVM-IR Pass 2: compiling x86-64 Copy-and-Patch stencil ELF object"
        VERBATIM
    )
    set(_extract_objdump_args "")
    if(LLVMIR_OBJDUMP)
        set(_extract_objdump_args --objdump "${LLVMIR_OBJDUMP}")
    endif()
    add_custom_command(
        OUTPUT "${LLVMIR_STENCILS_X64_H}"
        COMMAND "${LLVMIR_PYTHON3}" -I "${LLVMIR_ROOT}/tools/extract_stencils.py"
                "${LLVMIR_STENCILS_X64_OBJ}" --arch x86_64 ${_extract_objdump_args} -o "${LLVMIR_STENCILS_X64_H}"
        DEPENDS "${LLVMIR_STENCILS_X64_OBJ}"
                "${LLVMIR_ROOT}/tools/extract_stencils.py"
        COMMENT "LLVM-IR Pass 2: extracting x86-64 Copy-and-Patch stencils header"
        VERBATIM
    )

    include_directories("${LLVMIR_BUILD_DIR}")
    set_source_files_properties("${LLVMIR_INTERP_C}" PROPERTIES
        GENERATED TRUE
        COMPILE_DEFINITIONS "LLVM_IR_JIT=1"
        OBJECT_DEPENDS "${LLVMIR_STENCILS_X64_H};${LLVMIR_ROOT}/src/jit_pass2.inc"
    )
else()
    set_source_files_properties("${LLVMIR_INTERP_C}" PROPERTIES GENERATED TRUE)
endif()

set_source_files_properties("${LLVMIR_PASS1_OBJ}" PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)

set(VMSOURCEFILES "${LLVMIR_INTERP_C}" "${LLVMIR_PASS1_OBJ}")
