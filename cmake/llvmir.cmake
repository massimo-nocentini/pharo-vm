# llvmir.cmake - Opt-in build-time Unified LLVM IR Instruction Representation
#                Pass 1: native x86-64 (ghccc) / AArch64 (preserve_nonecc) + musttail threaded interpreter,
#                        or WebAssembly single-loop br_table + TOS=0/1 interpreter (in cmake/Emscripten.cmake) (-DLLVM_IR_INTERP=ON)
#                Pass 2: native build-time Copy-and-Patch Baseline JIT (-DLLVM_IR_JIT=ON with -DLLVM_IR_INTERP=ON)
#                Pass 3: Offline Whole-Method AOT (-DLLVM_IR_AOT=ON with -DLLVM_IR_INTERP=ON; works with or without Pass 2)
#
# Stock StackVM and CoInterpreter (Cogit) builds remain completely untouched when OFF.

if(LLVM_IR_JIT AND NOT LLVM_IR_INTERP)
    message(FATAL_ERROR "LLVM_IR_JIT=ON requires LLVM_IR_INTERP=ON (Pass 2 builds on top of Pass 1)")
endif()

if(LLVM_IR_AOT AND NOT LLVM_IR_INTERP)
    message(FATAL_ERROR "LLVM_IR_AOT=ON requires LLVM_IR_INTERP=ON (Pass 3 builds on top of Pass 1)")
endif()

if(LLVM_IR_PGO_GEN AND LLVM_IR_PGO_USE)
    message(FATAL_ERROR "LLVM_IR_PGO_GEN=ON and LLVM_IR_PGO_USE are mutually exclusive")
endif()

if((LLVM_IR_PGO_GEN OR LLVM_IR_PGO_USE) AND NOT LLVM_IR_INTERP)
    message(FATAL_ERROR "LLVM_IR_PGO_GEN / LLVM_IR_PGO_USE require LLVM_IR_INTERP=ON")
endif()

if(LLVM_IR_THINLTO AND NOT LLVM_IR_INTERP)
    message(FATAL_ERROR "LLVM_IR_THINLTO=ON requires LLVM_IR_INTERP=ON")
endif()

if(LLVM_IR_BOLT AND NOT LLVM_IR_INTERP)
    message(FATAL_ERROR "LLVM_IR_BOLT=ON requires LLVM_IR_INTERP=ON")
endif()

if(NOT LLVM_IR_INTERP)
    return()
endif()

if(EMSCRIPTEN)
    if(LLVM_IR_JIT)
        message(FATAL_ERROR "LLVM_IR_JIT=ON is not supported on Emscripten (WebAssembly has no W^X runtime code generation); use LLVM_IR_INTERP=ON alone")
    endif()
    if(LLVM_IR_PGO_GEN OR LLVM_IR_PGO_USE)
        message(FATAL_ERROR "LLVM_IR_PGO_GEN / LLVM_IR_PGO_USE are native-only (not supported on Emscripten)")
    endif()
    if(LLVM_IR_THINLTO)
        message(FATAL_ERROR "LLVM_IR_THINLTO=ON is native-only (not supported on Emscripten)")
    endif()
    if(LLVM_IR_BOLT)
        message(FATAL_ERROR "LLVM_IR_BOLT=ON is Linux native ELF-only (not supported on Emscripten)")
    endif()
    # Emscripten Pass 1 WebAssembly lowering is wired directly inside cmake/Emscripten.cmake
    # before pharo_wasm_primitive_table wraps interp_llvmir.c.
    return()
endif()

if(NOT FLAVOUR STREQUAL "StackVM")
    message(FATAL_ERROR "LLVM_IR_INTERP=ON is currently supported only for FLAVOUR=StackVM (got FLAVOUR=${FLAVOUR})")
endif()

if(NOT SIZEOF_VOID_P STREQUAL "8")
    message(FATAL_ERROR "LLVM_IR_INTERP=ON requires a 64-bit target (got SIZEOF_VOID_P=${SIZEOF_VOID_P}, arch=${CMAKE_SYSTEM_PROCESSOR})")
endif()

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    set(LLVMIR_ARCH "aarch64")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    set(LLVMIR_ARCH "x86_64")
else()
    message(FATAL_ERROR "LLVM_IR_INTERP=ON requires 64-bit x86_64 or aarch64 (got arch=${CMAKE_SYSTEM_PROCESSOR})")
endif()

if(APPLE)
    set(LLVMIR_OS "darwin")
    set(_osx_min "${CMAKE_OSX_DEPLOYMENT_TARGET}")
    if(NOT _osx_min)
        set(_osx_min "11.0")
    endif()
    if(LLVMIR_ARCH STREQUAL "aarch64")
        set(LLVMIR_TRIPLE "arm64-apple-macos${_osx_min}")
    else()
        set(LLVMIR_TRIPLE "x86_64-apple-macos${_osx_min}")
    endif()
elseif(UNIX)
    set(LLVMIR_OS "linux")
    if(LLVMIR_ARCH STREQUAL "aarch64")
        set(LLVMIR_TRIPLE "aarch64-unknown-linux-gnu")
    else()
        set(LLVMIR_TRIPLE "x86_64-unknown-linux-gnu")
    endif()
else()
    message(FATAL_ERROR "LLVM_IR_INTERP=ON requires Linux or macOS (got ${CMAKE_SYSTEM_NAME})")
endif()
# Pass 2 stencil extraction parses ELF64 .o (identical PIC machine code on Linux & macOS; zero x18 use on AArch64)
set(LLVMIR_STENCIL_TRIPLE "${LLVMIR_ARCH}-unknown-linux-gnu")

set(LLVMIR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/src/llvmir")
set(LLVMIR_BUILD_DIR "${CMAKE_CURRENT_BINARY_DIR}/llvmir")
file(MAKE_DIRECTORY "${LLVMIR_BUILD_DIR}")

# Locate required build-time LLVM tools (zero LLVM dependency at runtime!)
# Prefer the active toolchain / PATH first and always pair opt & llc from the
# exact same LLVM installation as clang (avoiding version mismatches like Clang 23 + opt-18).
set(_llvm_upstream_paths
    /opt/homebrew/opt/llvm/bin
    /usr/local/opt/llvm/bin
    /usr/local/bin
    /usr/lib/llvm-23/bin
    /usr/lib/llvm-22/bin
    /usr/lib/llvm-21/bin
    /usr/lib/llvm-20/bin
    /usr/lib/llvm-19/bin
    /usr/lib/llvm-18/bin
    /usr/lib/llvm-17/bin
)
set(_llvm_fallback_paths
    ${_llvm_upstream_paths}
    /usr/bin
)

if(NOT LLVMIR_CLANG)
    if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
        set(LLVMIR_CLANG "${CMAKE_C_COMPILER}" CACHE FILEPATH "Clang executable for canonical LLVM IR emission" FORCE)
    else()
        # 1. Prefer upstream clang on PATH first (e.g. scripts/fetch-llvm.sh or ~/.local/opt/llvm/bin),
        #    skipping AppleClang (/usr/bin/clang on macOS) so Homebrew/upstream LLVM wins automatically.
        unset(_llvmir_path_clang CACHE)
        find_program(_llvmir_path_clang
            NAMES clang clang-23 clang-22 clang-21 clang-20 clang-19 clang-18 clang-17
        )
        set(_llvmir_rejected_apple_clang "")
        if(_llvmir_path_clang)
            execute_process(
                COMMAND "${_llvmir_path_clang}" --version
                OUTPUT_VARIABLE _path_clang_ver
                ERROR_QUIET
            )
            if(_path_clang_ver MATCHES "Apple clang")
                set(_llvmir_rejected_apple_clang "${_llvmir_path_clang}")
            else()
                set(LLVMIR_CLANG "${_llvmir_path_clang}" CACHE FILEPATH "Clang executable for canonical LLVM IR emission" FORCE)
            endif()
        endif()
        unset(_llvmir_path_clang CACHE)
        # 2. Fall back to upstream/Homebrew/versioned LLVM prefixes (excluding /usr/bin).
        if(NOT LLVMIR_CLANG)
            find_program(LLVMIR_CLANG
                NAMES clang-23 clang-22 clang-21 clang-20 clang-19 clang-18 clang-17 clang
                PATHS ${_llvm_upstream_paths}
                NAMES_PER_DIR
                NO_DEFAULT_PATH
            )
        endif()
        # 3. If only AppleClang was found, propagate it (uncached) so the clear error below fires.
        if(NOT LLVMIR_CLANG AND _llvmir_rejected_apple_clang)
            set(LLVMIR_CLANG "${_llvmir_rejected_apple_clang}")
        endif()
    endif()
endif()
if(NOT LLVMIR_CLANG)
    message(FATAL_ERROR "LLVM_IR_INTERP=ON requires clang (upstream LLVM 23.1.7 recommended)")
endif()

get_filename_component(_clang_dir "${LLVMIR_CLANG}" DIRECTORY)
get_filename_component(_clang_real "${LLVMIR_CLANG}" REALPATH)
get_filename_component(_clang_real_dir "${_clang_real}" DIRECTORY)
execute_process(
    COMMAND "${LLVMIR_CLANG}" --version
    OUTPUT_VARIABLE _clang_ver_out
    ERROR_QUIET
)
if(_clang_ver_out MATCHES "Apple clang")
    message(FATAL_ERROR
        "LLVM_IR_INTERP=ON requires upstream LLVM clang+opt+llc (got AppleClang at ${LLVMIR_CLANG}). "
        "Install Homebrew LLVM (`brew install llvm`) and pass -DLLVMIR_CLANG=/opt/homebrew/opt/llvm/bin/clang.")
endif()
string(REGEX MATCH "version ([0-9]+)" _ "${_clang_ver_out}")
set(_clang_major "${CMAKE_MATCH_1}")

if(LLVMIR_ARCH STREQUAL "aarch64" AND _clang_major AND _clang_major LESS 19)
    message(FATAL_ERROR "LLVM_IR_INTERP=ON on AArch64 requires LLVM >= 19 for preserve_nonecc (got Clang ${_clang_major}; LLVM 23.1.7 recommended)")
endif()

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
    )
endif()
if(NOT LLVMIR_OPT)
    message(FATAL_ERROR "LLVM_IR_INTERP=ON requires LLVM opt matching ${LLVMIR_CLANG}")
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
    )
endif()
if(NOT LLVMIR_LLC)
    message(FATAL_ERROR "LLVM_IR_INTERP=ON requires LLVM llc matching ${LLVMIR_CLANG}")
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

if(LLVM_IR_JIT AND NOT LLVMIR_OBJDUMP)
    message(FATAL_ERROR "LLVM_IR_JIT=ON requires llvm-objdump for build-time RSB/JCC stencil verification")
endif()

set(LLVMIR_THINLTO_COMPILE_OPTIONS)
set(LLVMIR_THINLTO_LINK_OPTIONS)
set(LLVMIR_BOLT_LINK_OPTIONS)
if(LLVM_IR_THINLTO)
    if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR
            "LLVM_IR_THINLTO=ON requires upstream Clang as CMAKE_C_COMPILER "
            "(got CMAKE_C_COMPILER_ID=${CMAKE_C_COMPILER_ID}; pass -DCMAKE_C_COMPILER=${LLVMIR_CLANG})")
    endif()
    set(_llvmir_thinlto_cache "${LLVMIR_BUILD_DIR}/thinlto-cache")
    file(MAKE_DIRECTORY "${_llvmir_thinlto_cache}")
    set(LLVMIR_THINLTO_COMPILE_OPTIONS -flto=thin)
    if(APPLE)
        set(LLVMIR_THINLTO_LINK_OPTIONS
            -flto=thin
            "-Wl,-cache_path_lto,${_llvmir_thinlto_cache}"
        )
        # Pair Apple ld64 with upstream LLVM's libLTO.dylib when present so bitcode versions match.
        get_filename_component(_clang_prefix "${_clang_real_dir}/.." ABSOLUTE)
        if(EXISTS "${_clang_prefix}/lib/libLTO.dylib")
            list(APPEND LLVMIR_THINLTO_LINK_OPTIONS "-Wl,-lto_library,${_clang_prefix}/lib/libLTO.dylib")
        endif()
    else()
        if(_clang_major)
            set(_llvm_lld_names "ld.lld-${_clang_major}" "ld.lld")
        else()
            set(_llvm_lld_names "ld.lld")
        endif()
        find_program(LLVMIR_LLD
            NAMES ${_llvm_lld_names}
            HINTS ${_llvm_tool_hints}
            NAMES_PER_DIR
            NO_DEFAULT_PATH
        )
        if(NOT LLVMIR_LLD)
            find_program(LLVMIR_LLD
                NAMES ${_llvm_lld_names} ld.lld-23 ld.lld-22 ld.lld-21 ld.lld-20 ld.lld-19 ld.lld-18 ld.lld
                PATHS ${_llvm_fallback_paths}
                NAMES_PER_DIR
            )
        endif()
        if(NOT LLVMIR_LLD)
            message(FATAL_ERROR "LLVM_IR_THINLTO=ON on Linux requires ld.lld matching ${LLVMIR_CLANG}")
        endif()
        set(LLVMIR_THINLTO_LINK_OPTIONS
            -flto=thin
            "--ld-path=${LLVMIR_LLD}"
            "-Wl,--lto-O3"
            "-Wl,-mllvm,-fp-contract=off"
            "-Wl,--thinlto-cache-dir=${_llvmir_thinlto_cache}"
        )
    endif()
endif()

if(LLVM_IR_BOLT)
    if(NOT LLVMIR_OS STREQUAL "linux")
        message(FATAL_ERROR "LLVM_IR_BOLT=ON is only supported on Linux ELF targets (got ${CMAKE_SYSTEM_NAME})")
    endif()
    set(LLVMIR_BOLT_LINK_OPTIONS "-Wl,--emit-relocs")
    if(LLVM_IR_THINLTO)
        # ld.lld preserves .text.hot/.text.unlikely prefixes for llvm-bolt
        list(APPEND LLVMIR_BOLT_LINK_OPTIONS "-Wl,-z,keep-text-section-prefix")
    endif()
    if(LLVMIR_LLD)
        set(LLVMIR_BOLT_EXE_LINK_OPTIONS "--ld-path=${LLVMIR_LLD}" ${LLVMIR_BOLT_LINK_OPTIONS})
    else()
        set(LLVMIR_BOLT_EXE_LINK_OPTIONS ${LLVMIR_BOLT_LINK_OPTIONS})
    endif()
endif()

message(STATUS "LLVM_IR_INTERP=ON: build-time canonical LLVM IR Pass 1 enabled (${LLVMIR_ARCH}/${LLVMIR_OS}, triple=${LLVMIR_TRIPLE})")
message(STATUS "  LLVMIR_CLANG   = ${LLVMIR_CLANG}")
message(STATUS "  LLVMIR_OPT     = ${LLVMIR_OPT}")
message(STATUS "  LLVMIR_LLC     = ${LLVMIR_LLC}")
if(LLVMIR_OBJDUMP)
    message(STATUS "  LLVMIR_OBJDUMP = ${LLVMIR_OBJDUMP}")
endif()
if(LLVM_IR_THINLTO)
    if(LLVMIR_LLD)
        message(STATUS "  LLVM_IR_THINLTO = ON (lld=${LLVMIR_LLD})")
    else()
        message(STATUS "  LLVM_IR_THINLTO = ON (Apple ld64)")
    endif()
endif()
if(LLVM_IR_BOLT)
    message(STATUS "  LLVM_IR_BOLT    = ON (${LLVMIR_BOLT_LINK_OPTIONS})")
endif()

set(LLVMIR_ORIG_INTERP "${VMSOURCEFILES}")
set(LLVMIR_INTERP_C    "${LLVMIR_BUILD_DIR}/interp_llvmir.c")
set(LLVMIR_CANONICAL_LL "${LLVMIR_BUILD_DIR}/canonical.ll")
set(LLVMIR_PASS1_LL    "${LLVMIR_BUILD_DIR}/interp_pass1.ll")
set(LLVMIR_PASS1_VERIFY_STAMP "${LLVMIR_BUILD_DIR}/verify_pass1.stamp")
set(LLVMIR_PASS1_BC    "${LLVMIR_BUILD_DIR}/interp_pass1.bc")
set(LLVMIR_PASS1_OBJ   "${LLVMIR_BUILD_DIR}/interp_pass1.o")
set(LLVMIR_SIMD_LL     "${LLVMIR_BUILD_DIR}/simd_prims_${LLVMIR_ARCH}.ll")
set(LLVMIR_SIMD_OBJ    "${LLVMIR_BUILD_DIR}/simd_prims_${LLVMIR_ARCH}.o")
set(LLVMIR_SIMD_VERIFY_STAMP "${LLVMIR_BUILD_DIR}/verify_simd_prims_${LLVMIR_ARCH}.stamp")
set(LLVMIR_VERIFY_STAMPS "${LLVMIR_PASS1_VERIFY_STAMP}" "${LLVMIR_SIMD_VERIFY_STAMP}")

set(_llvmir_jit_flag)
set(_llvmir_aot_flag)
set(_llvmir_prep_jit_flag)
set(_llvmir_prep_aot_flag)
set(_llvmir_aot_with_jit_flag)
set(_llvmir_extra_interp_deps
    "${LLVMIR_ROOT}/src/generic_dispatch.inc"
)
set(_llvmir_interp_defs)
set(_llvmir_extra_objs)
if(LLVM_IR_JIT)
    message(STATUS "LLVM_IR_JIT=ON: build-time Copy-and-Patch Baseline JIT (Pass 2, ${LLVMIR_ARCH}) enabled")
    set(_llvmir_jit_flag "--with-jit")
    set(_llvmir_prep_jit_flag "--with-jit")
    set(_llvmir_aot_with_jit_flag "--with-jit")
    list(APPEND _llvmir_interp_defs "LLVM_IR_JIT=1")
    set(LLVMIR_STENCILS_LL  "${LLVMIR_BUILD_DIR}/stencils_${LLVMIR_ARCH}.ll")
    set(LLVMIR_STENCILS_BC  "${LLVMIR_BUILD_DIR}/stencils_${LLVMIR_ARCH}.bc")
    set(LLVMIR_STENCILS_OBJ "${LLVMIR_BUILD_DIR}/stencils_${LLVMIR_ARCH}.o")
    set(LLVMIR_STENCILS_H   "${LLVMIR_BUILD_DIR}/stencils_${LLVMIR_ARCH}.h")
    set(LLVMIR_STENCILS_VERIFY_STAMP "${LLVMIR_BUILD_DIR}/verify_stencils_${LLVMIR_ARCH}.stamp")
    list(APPEND LLVMIR_VERIFY_STAMPS "${LLVMIR_STENCILS_VERIFY_STAMP}")
    list(APPEND _llvmir_extra_interp_deps
        "${LLVMIR_ROOT}/src/jit_pass2.inc"
        "${LLVMIR_STENCILS_H}"
    )
endif()
set(LLVMIR_LLVM_ST_DIR "" CACHE PATH "Path to llvm.st repository root containing src/BaselineOfLLVM (LLVM-IR Smalltalk VM backend)")
set(LLVMIR_PHARO_VM "" CACHE FILEPATH "Optional Pharo headless VM executable for build-time LLVM-IR Smalltalk backend compilation")
set(LLVMIR_PHARO_IMAGE "" CACHE FILEPATH "Optional Pharo .image file for build-time LLVM-IR Smalltalk backend compilation")
set(LLVMIR_AOT_COMPILE_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/scripts/compile-aot-profile.sh")
if(NOT EXISTS "${LLVMIR_AOT_COMPILE_SCRIPT}")
    message(FATAL_ERROR "LLVM_IR_INTERP=ON: LLVM-IR Smalltalk compiler driver not found: ${LLVMIR_AOT_COMPILE_SCRIPT}")
endif()
set(_llvmir_llvm_st_resolved "${LLVMIR_LLVM_ST_DIR}")
if(NOT _llvmir_llvm_st_resolved AND DEFINED ENV{LLVM_ST_DIR} AND NOT "$ENV{LLVM_ST_DIR}" STREQUAL "")
    set(_llvmir_llvm_st_resolved "$ENV{LLVM_ST_DIR}")
endif()
if(_llvmir_llvm_st_resolved)
    get_filename_component(_llvmir_llvm_st_resolved "${_llvmir_llvm_st_resolved}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
else()
    foreach(_llvmir_st_cand
        "${CMAKE_CURRENT_SOURCE_DIR}/plugins/LLVMOrcPlugin/llvm.st"
        "${CMAKE_CURRENT_SOURCE_DIR}/../llvm.st"
    )
        get_filename_component(_llvmir_st_cand_abs "${_llvmir_st_cand}" ABSOLUTE)
        if(IS_DIRECTORY "${_llvmir_st_cand_abs}/src/BaselineOfLLVM")
            set(_llvmir_llvm_st_resolved "${_llvmir_st_cand_abs}")
            break()
        endif()
    endforeach()
endif()
if(NOT _llvmir_llvm_st_resolved OR NOT IS_DIRECTORY "${_llvmir_llvm_st_resolved}/src/BaselineOfLLVM")
    message(FATAL_ERROR
        "LLVM_IR_INTERP=ON: llvm.st repository (containing src/BaselineOfLLVM) not found. "
        "Initialize the submodule (`git submodule update --init -- plugins/LLVMOrcPlugin/llvm.st`) "
        "or pass -DLLVMIR_LLVM_ST_DIR=<path/to/llvm.st>.")
endif()
set(LLVMIR_LLVM_ST_DIR "${_llvmir_llvm_st_resolved}")
if(NOT CMAKE_VERSION VERSION_LESS "3.12")
    file(GLOB_RECURSE _llvmir_aot_st_deps CONFIGURE_DEPENDS
        "${LLVMIR_LLVM_ST_DIR}/src/*.st"
        "${LLVMIR_LLVM_ST_DIR}/src/*.properties"
    )
else()
    file(GLOB_RECURSE _llvmir_aot_st_deps
        "${LLVMIR_LLVM_ST_DIR}/src/*.st"
        "${LLVMIR_LLVM_ST_DIR}/src/*.properties"
    )
endif()
set(_llvmir_aot_vm_args)
set(_llvmir_aot_vmmaker_deps)
if(GENERATE_SOURCES)
    if(LLVMIR_PHARO_VM)
        get_filename_component(_llvmir_aot_vm_abs "${LLVMIR_PHARO_VM}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
        list(APPEND _llvmir_aot_vm_args --vm "${_llvmir_aot_vm_abs}")
    else()
        list(APPEND _llvmir_aot_vm_args --vm "${VMMAKER_VM}")
        list(APPEND _llvmir_aot_vmmaker_deps vmmaker_vm "${VMMAKER_VM}")
    endif()
    if(LLVMIR_PHARO_IMAGE)
        get_filename_component(_llvmir_aot_img_abs "${LLVMIR_PHARO_IMAGE}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
        list(APPEND _llvmir_aot_vm_args --image "${_llvmir_aot_img_abs}")
    else()
        list(APPEND _llvmir_aot_vm_args --image "${VMMAKER_IMAGE}")
        list(APPEND _llvmir_aot_vmmaker_deps vmmaker "${VMMAKER_IMAGE}")
    endif()
else()
    if(LLVMIR_PHARO_VM)
        get_filename_component(_llvmir_aot_vm_abs "${LLVMIR_PHARO_VM}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
        list(APPEND _llvmir_aot_vm_args --vm "${_llvmir_aot_vm_abs}")
    endif()
    if(LLVMIR_PHARO_IMAGE)
        get_filename_component(_llvmir_aot_img_abs "${LLVMIR_PHARO_IMAGE}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
        list(APPEND _llvmir_aot_vm_args --image "${_llvmir_aot_img_abs}")
    endif()
    if(NOT LLVMIR_PHARO_VM AND NOT LLVMIR_PHARO_IMAGE)
        message(STATUS "LLVM_IR_INTERP=ON: LLVMIR_PHARO_VM/LLVMIR_PHARO_IMAGE not set; scripts/compile-aot-profile.sh will auto-discover a version-paired host VM and image")
    endif()
endif()
if(LLVM_IR_AOT)
    if(NOT EXISTS "${LLVM_IR_AOT_PROFILE}")
        message(FATAL_ERROR "LLVM_IR_AOT=ON: profile file not found: ${LLVM_IR_AOT_PROFILE}")
    endif()
    message(STATUS "LLVM_IR_AOT=ON: build-time Offline Whole-Method AOT (Pass 3, ${LLVMIR_ARCH}) enabled")
    message(STATUS "  LLVM_IR_AOT_PROFILE = ${LLVM_IR_AOT_PROFILE}")
    message(STATUS "  LLVMIR_LLVM_ST_DIR  = ${LLVMIR_LLVM_ST_DIR}")
    set(_llvmir_aot_flag "--with-aot")
    set(_llvmir_prep_aot_flag "--with-aot")
    list(APPEND _llvmir_interp_defs "LLVM_IR_AOT=1")
    set(LLVMIR_AOT_LL  "${LLVMIR_BUILD_DIR}/aot_pass3_${LLVMIR_ARCH}.ll")
    set(LLVMIR_AOT_VERIFY_STAMP "${LLVMIR_BUILD_DIR}/verify_aot_pass3_${LLVMIR_ARCH}.stamp")
    list(APPEND LLVMIR_VERIFY_STAMPS "${LLVMIR_AOT_VERIFY_STAMP}")
    set(LLVMIR_AOT_BC  "${LLVMIR_BUILD_DIR}/aot_pass3_${LLVMIR_ARCH}.bc")
    set(LLVMIR_AOT_OBJ "${LLVMIR_BUILD_DIR}/aot_pass3_${LLVMIR_ARCH}.o")
endif()

# Optional build-time PGO for native Pass 1 & Pass 3 LLVM IR objects (default OFF).
# Zero runtime libLLVM dependency; PGO_USE links zero profile runtime into the final VM.
set(_llvmir_opt_pgo_flags -O3)
set(_llvmir_opt_pgo_thinlto_flags -O3)
set(_llvmir_pgo_extra_deps)
set(_llvmir_pgo_sha256 "none")
set(_llvmir_pgo_use_abs "")
set(LLVMIR_PGO_LINK_OPTIONS)
if(LLVM_IR_PGO_GEN)
    message(STATUS "LLVM_IR_PGO_GEN=ON: instrumenting native Pass 1/3 LLVM IR for profile generation (--disable-vp)")
    set(_llvmir_opt_pgo_flags
        "-passes=default<O3>"
        "--pgo-kind=pgo-instr-gen-pipeline"
        "--disable-vp"
    )
    set(_llvmir_opt_pgo_thinlto_flags ${_llvmir_opt_pgo_flags})
    if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
        set(LLVMIR_PGO_LINK_OPTIONS -fprofile-generate)
    else()
        execute_process(
            COMMAND "${LLVMIR_CLANG}" --print-runtime-dir
            OUTPUT_VARIABLE _llvmir_rt_dir
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        if(APPLE)
            set(_llvmir_pgo_rt "${_llvmir_rt_dir}/libclang_rt.profile_osx.a")
        else()
            set(_llvmir_pgo_rt "${_llvmir_rt_dir}/libclang_rt.profile.a")
        endif()
        if(NOT EXISTS "${_llvmir_pgo_rt}")
            message(FATAL_ERROR "LLVM_IR_PGO_GEN=ON: could not locate LLVM profile runtime at ${_llvmir_pgo_rt}")
        endif()
        set(LLVMIR_PGO_LINK_OPTIONS "-Wl,-u,__llvm_profile_runtime" "${_llvmir_pgo_rt}")
    endif()
elseif(LLVM_IR_PGO_USE)
    get_filename_component(_llvmir_pgo_use_abs "${LLVM_IR_PGO_USE}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    if(NOT EXISTS "${_llvmir_pgo_use_abs}")
        message(FATAL_ERROR "LLVM_IR_PGO_USE: profile data file not found: ${_llvmir_pgo_use_abs}")
    endif()
    # If scripts/generate-llvmir-pgo.sh wrote a sidecar .meta file, validate ARCH/JIT/AOT match
    if(EXISTS "${_llvmir_pgo_use_abs}.meta")
        file(STRINGS "${_llvmir_pgo_use_abs}.meta" _llvmir_pgo_meta_lines)
        set(_pgo_meta_arch "")
        set(_pgo_meta_jit "")
        set(_pgo_meta_aot "")
        foreach(_ml IN LISTS _llvmir_pgo_meta_lines)
            if(_ml MATCHES "^ARCH=(.+)$")
                set(_pgo_meta_arch "${CMAKE_MATCH_1}")
            elseif(_ml MATCHES "^JIT=(.+)$")
                set(_pgo_meta_jit "${CMAKE_MATCH_1}")
            elseif(_ml MATCHES "^AOT=(.+)$")
                set(_pgo_meta_aot "${CMAKE_MATCH_1}")
            endif()
        endforeach()
        if(_pgo_meta_arch AND NOT _pgo_meta_arch STREQUAL "${LLVMIR_ARCH}")
            message(FATAL_ERROR "LLVM_IR_PGO_USE: profile arch '${_pgo_meta_arch}' != build arch '${LLVMIR_ARCH}'")
        endif()
        set(_cur_jit_str "OFF")
        if(LLVM_IR_JIT)
            set(_cur_jit_str "ON")
        endif()
        set(_cur_aot_str "OFF")
        if(LLVM_IR_AOT)
            set(_cur_aot_str "ON")
        endif()
        if((_pgo_meta_jit AND NOT _pgo_meta_jit STREQUAL "${_cur_jit_str}")
           OR (_pgo_meta_aot AND NOT _pgo_meta_aot STREQUAL "${_cur_aot_str}"))
            message(WARNING
                "LLVM_IR_PGO_USE: profile was trained with JIT=${_pgo_meta_jit} AOT=${_pgo_meta_aot}, "
                "current build has JIT=${_cur_jit_str} AOT=${_cur_aot_str}; some IR functions may miss profile counters")
        endif()
    endif()
    file(SHA256 "${_llvmir_pgo_use_abs}" _llvmir_pgo_sha256)
    message(STATUS "LLVM_IR_PGO_USE=${_llvmir_pgo_use_abs} (sha256=${_llvmir_pgo_sha256})")
    set(_llvmir_opt_pgo_flags
        "-passes=default<O3>"
        "--pgo-kind=pgo-instr-use-pipeline"
        "--profile-file=${_llvmir_pgo_use_abs}"
        "--disable-vp"
    )
    if(LLVM_IR_THINLTO)
        set(_llvmir_opt_pgo_thinlto_flags
            "-passes=thinlto-pre-link<O3>"
            "--pgo-kind=pgo-instr-use-pipeline"
            "--profile-file=${_llvmir_pgo_use_abs}"
            "--disable-vp"
        )
    else()
        set(_llvmir_opt_pgo_thinlto_flags ${_llvmir_opt_pgo_flags})
    endif()
    list(APPEND _llvmir_pgo_extra_deps "${_llvmir_pgo_use_abs}")
endif()

# Configure-time stamp capturing all variant/toolchain knobs so toggling LLVM_IR_JIT,
# LLVM_IR_AOT, PGO, profile, or LLVM toolchain in-place regenerates all custom outputs under Make.
set(_llvmir_aot_debug_flag)
if(LLVM_IR_DEBUG_INFO)
    if(NOT LLVM_IR_AOT)
        message(STATUS "LLVM_IR_DEBUG_INFO=ON: ignored because LLVM_IR_AOT=OFF")
    else()
        set(_llvmir_aot_debug_flag "--debug-info")
        message(STATUS "LLVM_IR_DEBUG_INFO=ON: emitting DWARF subprogram metadata for Pass 3 AOT functions")
    endif()
endif()

set(_llvmir_aot_opt_flags)
if(LLVM_IR_AOT)
    # Probe -unroll-runtime-multi-exit so explicit !llvm.loop.unroll.count hints can unroll
    # multi-exit Smalltalk loops (OOB/overflow/event-check exits) without enabling global
    # -unroll-allow-partial on unannotated loops, and without failing if an LLVM version renames it.
    set(_llvmir_opt_probe_ll "${LLVMIR_BUILD_DIR}/_opt_unroll_probe.ll")
    file(WRITE "${_llvmir_opt_probe_ll}" "")
    execute_process(
        COMMAND "${LLVMIR_OPT}" -O3 -unroll-runtime-multi-exit -disable-output "${_llvmir_opt_probe_ll}"
        RESULT_VARIABLE _llvmir_opt_unroll_rc
        OUTPUT_QUIET
        ERROR_QUIET
    )
    file(REMOVE "${_llvmir_opt_probe_ll}")
    if(_llvmir_opt_unroll_rc EQUAL 0)
        set(_llvmir_aot_opt_flags -unroll-runtime-multi-exit)
        if(LLVM_IR_THINLTO)
            list(APPEND LLVMIR_THINLTO_LINK_OPTIONS "-Wl,-mllvm,-unroll-runtime-multi-exit")
        endif()
    else()
        message(STATUS "LLVM-IR Pass 3: ${LLVMIR_OPT} does not accept -unroll-runtime-multi-exit; omitting flag")
    endif()
endif()

set(LLVMIR_AOT_LINK_OPTIONS)
set(LLVMIR_AOT_PRESERVE_MOST 0)
if(CMAKE_C_COMPILER_ID STREQUAL "Clang" AND NOT EMSCRIPTEN AND LLVMIR_ARCH MATCHES "^(x86_64|aarch64)$")
    set(LLVMIR_AOT_PRESERVE_MOST 1)
    if(LLVM_IR_AOT AND NOT APPLE)
        # Disable ELF lazy PLT binding on libPharoVMCore.so when preserve_most
        # cold helpers are active: glibc's _dl_runtime_resolve clobbers caller-
        # saved registers (e.g. %r10 on x86-64) that preserve_most preserves.
        list(APPEND LLVMIR_AOT_LINK_OPTIONS "-Wl,-z,now")
    endif()
endif()

set(_llvmir_cfg_tmp "${LLVMIR_BUILD_DIR}/llvmir_config.stamp.tmp")
set(LLVMIR_CONFIG_STAMP "${LLVMIR_BUILD_DIR}/llvmir_config.stamp")
file(WRITE "${_llvmir_cfg_tmp}"
    "ARCH=${LLVMIR_ARCH}\nOS=${LLVMIR_OS}\nTRIPLE=${LLVMIR_TRIPLE}\n"
    "JIT=${LLVM_IR_JIT}\nAOT=${LLVM_IR_AOT}\nAOT_DEBUG=${LLVM_IR_DEBUG_INFO}\nAOT_PROFILE=${LLVM_IR_AOT_PROFILE}\n"
    "AOT_LLVM_ST=${LLVMIR_LLVM_ST_DIR}\nAOT_VM_ARGS=${_llvmir_aot_vm_args}\n"
    "AOT_OPT_FLAGS=${_llvmir_aot_opt_flags}\nAOT_PRESERVE_MOST=${LLVMIR_AOT_PRESERVE_MOST}\n"
    "PGO_GEN=${LLVM_IR_PGO_GEN}\nPGO_USE=${_llvmir_pgo_use_abs}\nPGO_SHA256=${_llvmir_pgo_sha256}\n"
    "THINLTO=${LLVM_IR_THINLTO}\nBOLT=${LLVM_IR_BOLT}\nLLD=${LLVMIR_LLD}\n"
    "CLANG=${LLVMIR_CLANG}\nOPT=${LLVMIR_OPT}\nLLC=${LLVMIR_LLC}\n"
    "CLANG_MAJOR=${_clang_major}\nBUILD_TYPE=${CMAKE_BUILD_TYPE}\n"
    "CANON_FLAGS=-ffreestanding -fno-stack-protector -ffp-contract=off\n"
    "SIMD_FLAGS=-fenable-matrix\n"
)
configure_file("${_llvmir_cfg_tmp}" "${LLVMIR_CONFIG_STAMP}" COPYONLY)

# Step 1: Rewrite generated interp.c -> interp_llvmir.c (interpretGeneric + caches + bridge)
add_custom_command(
    OUTPUT "${LLVMIR_INTERP_C}"
    COMMAND "${LLVMIR_AOT_COMPILE_SCRIPT}"
            --mode prepare-interp
            --interp "${LLVMIR_ORIG_INTERP}"
            --bridge-dir "${LLVMIR_ROOT}/src"
            --llvm-st "${LLVMIR_LLVM_ST_DIR}"
            ${_llvmir_aot_vm_args}
            ${_llvmir_prep_jit_flag} ${_llvmir_prep_aot_flag}
            -o "${LLVMIR_INTERP_C}"
    COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${LLVMIR_INTERP_C}"
    DEPENDS "${LLVMIR_ORIG_INTERP}"
            "${LLVMIR_CONFIG_STAMP}"
            "${LLVMIR_AOT_COMPILE_SCRIPT}"
            ${_llvmir_aot_st_deps}
            ${_llvmir_aot_vmmaker_deps}
            "${LLVMIR_ROOT}/src/runtime_bridge.inc"
            "${LLVMIR_ROOT}/src/generic_dispatch.inc"
            "${LLVMIR_ROOT}/include/spur64_types.h"
            "${LLVMIR_ROOT}/include/simd_prims.h"
            ${_llvmir_extra_interp_deps}
    COMMENT "LLVM-IR: preparing StackInterpreter bridge (${LLVMIR_INTERP_C})"
    VERBATIM
)

# Step 2: Compile Single-Source-of-Truth Spur64 SistaV1 bytecodes -> canonical.ll
set(_llvmir_clang_extra -ffreestanding -fno-stack-protector)
if(APPLE)
    set(_llvmir_osx_sdk "")
    if(CMAKE_OSX_SYSROOT AND IS_DIRECTORY "${CMAKE_OSX_SYSROOT}")
        set(_llvmir_osx_sdk "${CMAKE_OSX_SYSROOT}")
    elseif(_CMAKE_OSX_SYSROOT_PATH AND IS_DIRECTORY "${_CMAKE_OSX_SYSROOT_PATH}")
        set(_llvmir_osx_sdk "${_CMAKE_OSX_SYSROOT_PATH}")
    elseif(OSX_SDK_PATH AND IS_DIRECTORY "${OSX_SDK_PATH}")
        set(_llvmir_osx_sdk "${OSX_SDK_PATH}")
    endif()
    if(_llvmir_osx_sdk)
        list(APPEND _llvmir_clang_extra -isysroot "${_llvmir_osx_sdk}")
    endif()
endif()
add_custom_command(
    OUTPUT "${LLVMIR_CANONICAL_LL}"
    COMMAND "${LLVMIR_CLANG}" --target=${LLVMIR_TRIPLE} -O2 ${_llvmir_clang_extra}
            -ffp-contract=off -fno-inline-functions -emit-llvm -S
            -I "${LLVMIR_ROOT}/include"
            "${LLVMIR_ROOT}/src/bytecodes.c"
            -o "${LLVMIR_CANONICAL_LL}"
    DEPENDS "${LLVMIR_CONFIG_STAMP}"
            "${LLVMIR_ROOT}/src/bytecodes.c"
            "${LLVMIR_ROOT}/include/spur64_types.h"
            "${LLVMIR_ROOT}/include/vm_intrinsics.h"
    COMMENT "LLVM-IR Phase 1: compiling canonical Spur64 SistaV1 instruction IR"
    VERBATIM
)

# Step 3: Lower canonical.ll -> Pass 1 (ghccc / preserve_nonecc) + musttail + TOS=0/1 interpreter IR
add_custom_command(
    OUTPUT "${LLVMIR_PASS1_LL}"
    COMMAND "${LLVMIR_AOT_COMPILE_SCRIPT}"
            --mode lower-pass1
            --canonical "${LLVMIR_CANONICAL_LL}"
            --arch "${LLVMIR_ARCH}" --os "${LLVMIR_OS}"
            --llvm-st "${LLVMIR_LLVM_ST_DIR}"
            ${_llvmir_aot_vm_args}
            ${_llvmir_jit_flag} ${_llvmir_aot_flag}
            -o "${LLVMIR_PASS1_LL}"
    COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${LLVMIR_PASS1_LL}"
    DEPENDS "${LLVMIR_CANONICAL_LL}"
            "${LLVMIR_CONFIG_STAMP}"
            "${LLVMIR_AOT_COMPILE_SCRIPT}"
            ${_llvmir_aot_st_deps}
            ${_llvmir_aot_vmmaker_deps}
    COMMENT "LLVM-IR Pass 1: lowering canonical IR to ${LLVMIR_ARCH} musttail threaded interpreter"
    VERBATIM
)

# Step 3b: Verify Pass 1 native LLVM IR invariants before compiling object
add_custom_command(
    OUTPUT "${LLVMIR_PASS1_VERIFY_STAMP}"
    COMMAND "${LLVMIR_AOT_COMPILE_SCRIPT}"
            --mode verify-ir
            --verify-mode pass1-native
            --arch "${LLVMIR_ARCH}"
            --canonical "${LLVMIR_CANONICAL_LL}"
            --llvm-st "${LLVMIR_LLVM_ST_DIR}"
            ${_llvmir_aot_vm_args}
            --stamp "${LLVMIR_PASS1_VERIFY_STAMP}"
            "${LLVMIR_PASS1_LL}"
    DEPENDS "${LLVMIR_PASS1_LL}"
            "${LLVMIR_CANONICAL_LL}"
            "${LLVMIR_CONFIG_STAMP}"
            "${LLVMIR_AOT_COMPILE_SCRIPT}"
            ${_llvmir_aot_st_deps}
            ${_llvmir_aot_vmmaker_deps}
    COMMENT "LLVM-IR Verify: checking Pass 1 native (${LLVMIR_ARCH}) IR invariants"
    VERBATIM
)

# Step 4: Optimize & codegen interp_pass1.o (zero LLVM dependency at runtime!)
# Pass 1 always emits a native object via llc (NOT ThinLTO bitcode): x86-64 ghccc
# pins %rbp/%rbx as argument registers, so ThinLTO must never inline C runtime
# helpers (which may use frame pointers, dynamic allocas, or sigsetjmp) into
# Pass 1 handlers/thunks. Pass 3 AOT, interp_llvmir.c, and VM core C sources
# participate fully in ThinLTO cross-TU optimization; Stage 3 SIMD kernels are
# pure leaf array loops and always link the verified native simd_prims_<arch>.o.
add_custom_command(
    OUTPUT "${LLVMIR_PASS1_OBJ}"
    COMMAND "${LLVMIR_OPT}" ${_llvmir_opt_pgo_flags} "${LLVMIR_PASS1_LL}" -o "${LLVMIR_PASS1_BC}"
    COMMAND "${LLVMIR_LLC}" -mtriple=${LLVMIR_TRIPLE} -O3 -relocation-model=pic -filetype=obj "${LLVMIR_PASS1_BC}" -o "${LLVMIR_PASS1_OBJ}"
    DEPENDS "${LLVMIR_PASS1_LL}"
            "${LLVMIR_CONFIG_STAMP}"
            ${_llvmir_pgo_extra_deps}
    COMMENT "LLVM-IR Pass 1: compiling native ${LLVMIR_ARCH} threaded interpreter object"
    VERBATIM
)

# Step 4b: Stage 3 Single-Source Auto-Vectorized Spur64 SIMD Primitives (SSE2 / NEON)
if(LLVMIR_ARCH STREQUAL "aarch64")
    set(_llvmir_simd_arch_flags -march=armv8-a)
else()
    set(_llvmir_simd_arch_flags -march=x86-64 -mtune=generic)
endif()
add_custom_command(
    OUTPUT "${LLVMIR_SIMD_LL}"
    COMMAND "${LLVMIR_CLANG}" --target=${LLVMIR_TRIPLE} -O3 ${_llvmir_clang_extra} ${_llvmir_simd_arch_flags}
            -fenable-matrix -fno-strict-aliasing -ffp-contract=off -fno-fast-math -emit-llvm -S
            -I "${LLVMIR_ROOT}/include"
            "${LLVMIR_ROOT}/src/simd_prims.c"
            -o "${LLVMIR_SIMD_LL}"
    DEPENDS "${LLVMIR_CONFIG_STAMP}"
            "${LLVMIR_ROOT}/src/simd_prims.c"
            "${LLVMIR_ROOT}/include/simd_prims.h"
    COMMENT "LLVM-IR Stage 3: compiling single-source SIMD primitives IR (${LLVMIR_ARCH})"
    VERBATIM
)
add_custom_command(
    OUTPUT "${LLVMIR_SIMD_OBJ}"
    COMMAND "${LLVMIR_LLC}" -mtriple=${LLVMIR_TRIPLE} -O3 -relocation-model=pic -filetype=obj
            "${LLVMIR_SIMD_LL}" -o "${LLVMIR_SIMD_OBJ}"
    DEPENDS "${LLVMIR_SIMD_LL}"
            "${LLVMIR_CONFIG_STAMP}"
    COMMENT "LLVM-IR Stage 3: compiling native ${LLVMIR_ARCH} SIMD primitives object"
    VERBATIM
)
set(_llvmir_simd_verify_obj_args)
if(LLVMIR_OBJDUMP)
    set(_llvmir_simd_verify_obj_args --obj "${LLVMIR_SIMD_OBJ}" --objdump "${LLVMIR_OBJDUMP}")
else()
    message(WARNING "LLVMIR_OBJDUMP not found; Stage 3 SIMD verification will check IR only (disassembly check skipped)")
endif()
add_custom_command(
    OUTPUT "${LLVMIR_SIMD_VERIFY_STAMP}"
    COMMAND "${LLVMIR_AOT_COMPILE_SCRIPT}"
            --mode verify-ir
            --verify-mode simd-prims
            --target "${LLVMIR_ARCH}"
            ${_llvmir_simd_verify_obj_args}
            --llvm-st "${LLVMIR_LLVM_ST_DIR}"
            ${_llvmir_aot_vm_args}
            --stamp "${LLVMIR_SIMD_VERIFY_STAMP}"
            "${LLVMIR_SIMD_LL}"
    DEPENDS "${LLVMIR_SIMD_LL}"
            "${LLVMIR_SIMD_OBJ}"
            "${LLVMIR_CONFIG_STAMP}"
            "${LLVMIR_AOT_COMPILE_SCRIPT}"
            ${_llvmir_aot_st_deps}
            ${_llvmir_aot_vmmaker_deps}
    COMMENT "LLVM-IR Verify: checking Stage 3 SIMD primitives (${LLVMIR_ARCH}) IR & disassembly"
    VERBATIM
)
set_source_files_properties("${LLVMIR_SIMD_OBJ}" PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
list(APPEND _llvmir_extra_objs "${LLVMIR_SIMD_OBJ}")

if(LLVM_IR_JIT)
    # Step 5 (Pass 2): Lower the EXACT SAME canonical.ll -> Copy-and-Patch stencils_${LLVMIR_ARCH}.h
    add_custom_command(
        OUTPUT "${LLVMIR_STENCILS_LL}"
        COMMAND "${LLVMIR_AOT_COMPILE_SCRIPT}"
                --mode lower-pass2
                --canonical "${LLVMIR_CANONICAL_LL}"
                --target "${LLVMIR_ARCH}"
                --llvm-st "${LLVMIR_LLVM_ST_DIR}"
                ${_llvmir_aot_vm_args}
                -o "${LLVMIR_STENCILS_LL}"
        COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${LLVMIR_STENCILS_LL}"
        DEPENDS "${LLVMIR_CANONICAL_LL}"
                "${LLVMIR_CONFIG_STAMP}"
                "${LLVMIR_AOT_COMPILE_SCRIPT}"
                ${_llvmir_aot_st_deps}
                ${_llvmir_aot_vmmaker_deps}
        COMMENT "LLVM-IR Pass 2: lowering canonical IR to ${LLVMIR_ARCH} Copy-and-Patch stencils"
        VERBATIM
    )
    set(_llvmir_stencil_llc_extra)
    if(LLVMIR_ARCH STREQUAL "aarch64")
        list(APPEND _llvmir_stencil_llc_extra "-mattr=+reserve-x18")
    endif()
    add_custom_command(
        OUTPUT "${LLVMIR_STENCILS_OBJ}"
        COMMAND "${LLVMIR_OPT}" -O3 "${LLVMIR_STENCILS_LL}" -o "${LLVMIR_STENCILS_BC}"
        COMMAND "${LLVMIR_LLC}" -mtriple=${LLVMIR_STENCIL_TRIPLE} -relocation-model=pic
                -code-model=small -function-sections -O3 ${_llvmir_stencil_llc_extra} -filetype=obj
                "${LLVMIR_STENCILS_BC}" -o "${LLVMIR_STENCILS_OBJ}"
        DEPENDS "${LLVMIR_STENCILS_LL}"
                "${LLVMIR_CONFIG_STAMP}"
        COMMENT "LLVM-IR Pass 2: compiling ${LLVMIR_ARCH} Copy-and-Patch stencil ELF object"
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${LLVMIR_STENCILS_H}"
        COMMAND "${LLVMIR_AOT_COMPILE_SCRIPT}"
                --mode extract-stencils
                --object "${LLVMIR_STENCILS_OBJ}"
                --arch "${LLVMIR_ARCH}"
                --annotate-machine-code
                --llvm-st "${LLVMIR_LLVM_ST_DIR}"
                ${_llvmir_aot_vm_args}
                -o "${LLVMIR_STENCILS_H}"
        COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${LLVMIR_STENCILS_H}"
        DEPENDS "${LLVMIR_STENCILS_OBJ}"
                "${LLVMIR_CONFIG_STAMP}"
                "${LLVMIR_AOT_COMPILE_SCRIPT}"
                ${_llvmir_aot_st_deps}
                ${_llvmir_aot_vmmaker_deps}
        COMMENT "LLVM-IR Pass 2: extracting ${LLVMIR_ARCH} Copy-and-Patch stencils header"
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${LLVMIR_STENCILS_VERIFY_STAMP}"
        COMMAND "${LLVMIR_AOT_COMPILE_SCRIPT}"
                --mode verify-ir
                --verify-mode pass2-stencils
                --arch "${LLVMIR_ARCH}"
                --header "${LLVMIR_STENCILS_H}"
                --jit-inc "${LLVMIR_ROOT}/src/jit_pass2.inc"
                --llvm-st "${LLVMIR_LLVM_ST_DIR}"
                ${_llvmir_aot_vm_args}
                --stamp "${LLVMIR_STENCILS_VERIFY_STAMP}"
                "${LLVMIR_STENCILS_LL}"
        DEPENDS "${LLVMIR_STENCILS_LL}"
                "${LLVMIR_STENCILS_H}"
                "${LLVMIR_ROOT}/src/jit_pass2.inc"
                "${LLVMIR_CONFIG_STAMP}"
                "${LLVMIR_AOT_COMPILE_SCRIPT}"
                ${_llvmir_aot_st_deps}
                ${_llvmir_aot_vmmaker_deps}
        COMMENT "LLVM-IR Verify: checking Pass 2 (${LLVMIR_ARCH}) stencil IR & header invariants"
        VERBATIM
    )

    include_directories("${LLVMIR_BUILD_DIR}")
endif()

if(LLVM_IR_AOT)
    # Step 6 (Pass 3): Lower the EXACT SAME canonical.ll + profile -> native Offline Whole-Method AOT object
    add_custom_command(
        OUTPUT "${LLVMIR_AOT_LL}"
        COMMAND "${CMAKE_COMMAND}" -E env "AOT_PRESERVE_MOST=${LLVMIR_AOT_PRESERVE_MOST}"
                "${LLVMIR_AOT_COMPILE_SCRIPT}"
                --canonical "${LLVMIR_CANONICAL_LL}"
                --profile "${LLVM_IR_AOT_PROFILE}"
                --target "${LLVMIR_ARCH}" --os "${LLVMIR_OS}"
                --llvm-st "${LLVMIR_LLVM_ST_DIR}"
                ${_llvmir_aot_vm_args}
                ${_llvmir_aot_with_jit_flag}
                ${_llvmir_aot_debug_flag}
                -o "${LLVMIR_AOT_LL}"
        COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${LLVMIR_AOT_LL}"
        DEPENDS "${LLVMIR_CANONICAL_LL}"
                "${LLVMIR_CONFIG_STAMP}"
                "${LLVM_IR_AOT_PROFILE}"
                "${LLVMIR_AOT_COMPILE_SCRIPT}"
                ${_llvmir_aot_st_deps}
                ${_llvmir_aot_vmmaker_deps}
        COMMENT "LLVM-IR Pass 3: lowering canonical IR + profile to native ${LLVMIR_ARCH} Whole-Method AOT IR"
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${LLVMIR_AOT_VERIFY_STAMP}"
        COMMAND "${CMAKE_COMMAND}" -E env "AOT_PRESERVE_MOST=${LLVMIR_AOT_PRESERVE_MOST}"
                "${LLVMIR_AOT_COMPILE_SCRIPT}"
                --mode verify-ir
                --verify-mode pass3-aot
                --target "${LLVMIR_ARCH}"
                --canonical "${LLVMIR_CANONICAL_LL}"
                --llvm-st "${LLVMIR_LLVM_ST_DIR}"
                ${_llvmir_aot_vm_args}
                --stamp "${LLVMIR_AOT_VERIFY_STAMP}"
                "${LLVMIR_AOT_LL}"
        DEPENDS "${LLVMIR_AOT_LL}"
                "${LLVMIR_CANONICAL_LL}"
                "${LLVMIR_CONFIG_STAMP}"
                "${LLVMIR_AOT_COMPILE_SCRIPT}"
                ${_llvmir_aot_st_deps}
                ${_llvmir_aot_vmmaker_deps}
        COMMENT "LLVM-IR Verify: checking Pass 3 AOT (${LLVMIR_ARCH}) IR invariants"
        VERBATIM
    )
    if(LLVM_IR_THINLTO)
        add_custom_command(
            OUTPUT "${LLVMIR_AOT_OBJ}"
            COMMAND "${LLVMIR_OPT}" ${_llvmir_opt_pgo_thinlto_flags} ${_llvmir_aot_opt_flags} --thinlto-bc "${LLVMIR_AOT_LL}" -o "${LLVMIR_AOT_OBJ}"
            DEPENDS "${LLVMIR_AOT_LL}"
                    "${LLVMIR_CONFIG_STAMP}"
                    ${_llvmir_pgo_extra_deps}
            COMMENT "LLVM-IR Pass 3: emitting ThinLTO bitcode Whole-Method AOT object (${LLVMIR_ARCH})"
            VERBATIM
        )
    else()
        add_custom_command(
            OUTPUT "${LLVMIR_AOT_OBJ}"
            COMMAND "${LLVMIR_OPT}" ${_llvmir_opt_pgo_flags} ${_llvmir_aot_opt_flags} "${LLVMIR_AOT_LL}" -o "${LLVMIR_AOT_BC}"
            COMMAND "${LLVMIR_LLC}" -mtriple=${LLVMIR_TRIPLE} -O3 -fp-contract=off -relocation-model=pic -filetype=obj
                    "${LLVMIR_AOT_BC}" -o "${LLVMIR_AOT_OBJ}"
            DEPENDS "${LLVMIR_AOT_LL}"
                    "${LLVMIR_CONFIG_STAMP}"
                    ${_llvmir_pgo_extra_deps}
            COMMENT "LLVM-IR Pass 3: compiling native ${LLVMIR_ARCH} Whole-Method AOT object"
            VERBATIM
        )
    endif()
    set_source_files_properties("${LLVMIR_AOT_OBJ}" PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
    list(APPEND _llvmir_extra_objs "${LLVMIR_AOT_OBJ}")
endif()

if(_llvmir_interp_defs)
    set_source_files_properties("${LLVMIR_INTERP_C}" PROPERTIES
        GENERATED TRUE
        COMPILE_DEFINITIONS "${_llvmir_interp_defs}"
        OBJECT_DEPENDS "${_llvmir_extra_interp_deps}"
    )
else()
    set_source_files_properties("${LLVMIR_INTERP_C}" PROPERTIES
        GENERATED TRUE
        OBJECT_DEPENDS "${_llvmir_extra_interp_deps}"
    )
endif()

set_source_files_properties("${LLVMIR_PASS1_OBJ}" PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)

set(VMSOURCEFILES "${LLVMIR_INTERP_C}" "${LLVMIR_PASS1_OBJ}" ${_llvmir_extra_objs})
