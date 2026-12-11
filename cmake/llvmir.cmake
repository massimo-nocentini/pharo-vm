# llvmir.cmake - Opt-in build-time Unified LLVM IR Instruction Representation
#                (Pass 1: native x86-64 ghccc + musttail threaded interpreter)
#
# Enabled with -DLLVM_IR_INTERP=ON (default OFF) for 64-bit x86-64 StackVM builds.
# Stock StackVM and CoInterpreter (Cogit) builds remain completely untouched when OFF.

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
set(_llvm_search_paths
    /usr/lib/llvm-18/bin
    /usr/lib/llvm-19/bin
    /usr/lib/llvm-17/bin
    /usr/lib/llvm-20/bin
    /usr/local/bin
    /usr/bin
)

find_program(LLVMIR_PYTHON3 NAMES python3 python REQUIRED)

if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    set(LLVMIR_CLANG "${CMAKE_C_COMPILER}" CACHE FILEPATH "Clang executable for canonical LLVM IR emission")
    get_filename_component(_clang_dir "${CMAKE_C_COMPILER}" DIRECTORY)
    string(REGEX MATCH "^[0-9]+" _clang_major "${CMAKE_C_COMPILER_VERSION}")
    set(_llvm_search_paths "${_clang_dir}" "/usr/lib/llvm-${_clang_major}/bin" ${_llvm_search_paths})
    set(_llvm_opt_names "opt-${_clang_major}" opt-18 opt)
    set(_llvm_llc_names "llc-${_clang_major}" llc-18 llc)
else()
    find_program(LLVMIR_CLANG NAMES clang-18 clang PATHS ${_llvm_search_paths} REQUIRED)
    set(_llvm_opt_names opt-18 opt)
    set(_llvm_llc_names llc-18 llc)
endif()

find_program(LLVMIR_OPT NAMES ${_llvm_opt_names} PATHS ${_llvm_search_paths} REQUIRED)
find_program(LLVMIR_LLC NAMES ${_llvm_llc_names} PATHS ${_llvm_search_paths} REQUIRED)

message(STATUS "LLVM_IR_INTERP=ON: build-time canonical LLVM IR Pass 1 enabled")
message(STATUS "  LLVMIR_CLANG = ${LLVMIR_CLANG}")
message(STATUS "  LLVMIR_OPT   = ${LLVMIR_OPT}")
message(STATUS "  LLVMIR_LLC   = ${LLVMIR_LLC}")

set(LLVMIR_ORIG_INTERP "${VMSOURCEFILES}")
set(LLVMIR_INTERP_C    "${LLVMIR_BUILD_DIR}/interp_llvmir.c")
set(LLVMIR_CANONICAL_LL "${LLVMIR_BUILD_DIR}/canonical.ll")
set(LLVMIR_PASS1_LL    "${LLVMIR_BUILD_DIR}/interp_pass1.ll")
set(LLVMIR_PASS1_BC    "${LLVMIR_BUILD_DIR}/interp_pass1.bc")
set(LLVMIR_PASS1_OBJ   "${LLVMIR_BUILD_DIR}/interp_pass1.o")

# Step 1: Rewrite generated interp.c -> interp_llvmir.c (interpretGeneric + caches + bridge)
add_custom_command(
    OUTPUT "${LLVMIR_INTERP_C}"
    COMMAND "${LLVMIR_PYTHON3}" -I "${LLVMIR_ROOT}/tools/prepare_interp.py"
            "${LLVMIR_ORIG_INTERP}" "${LLVMIR_INTERP_C}" "${LLVMIR_ROOT}/src"
    COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${LLVMIR_INTERP_C}"
    DEPENDS "${LLVMIR_ORIG_INTERP}"
            "${LLVMIR_ROOT}/tools/prepare_interp.py"
            "${LLVMIR_ROOT}/src/runtime_bridge.inc"
            "${LLVMIR_ROOT}/include/spur64_types.h"
    COMMENT "LLVM-IR Pass 1: preparing StackInterpreter bridge (${LLVMIR_INTERP_C})"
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

set_source_files_properties("${LLVMIR_INTERP_C}" PROPERTIES GENERATED TRUE)
set_source_files_properties("${LLVMIR_PASS1_OBJ}" PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)

set(VMSOURCEFILES "${LLVMIR_INTERP_C}" "${LLVMIR_PASS1_OBJ}")
