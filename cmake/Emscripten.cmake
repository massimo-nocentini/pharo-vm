# Emscripten (WebAssembly)
#
# Configure with the initial cache of this platform, which selects the
# StackVM, 64-bit pointers and no threads:
#
#     emcmake cmake -C cmake/Emscripten.cache.cmake -S . -B <dir>
#           -DGENERATED_SOURCE_DIR=<dir holding generated/64>
#
# `make wasm' (GNUmakefile) generates the sources and does this in
# build-wasm/cmake; see docs/WebAssembly.md.  The sources must be generated
# from this tree's smalltalksrc, which has the Emscripten memory map and the
# heartbeat poll of the synchronous heartbeat.
#
# The VM runs in slices on the thread of its host, node or a Web Worker of a
# browser, and returns to it between slices (src/emscripten/emscriptenMain.c).
# There is no dlopen: the VM core and every plugin are static libraries, the
# plugins built in and listed in pharoBuiltinPlugins.h, and so are the
# libraries the FFI calls (cmake/emscripten/deps), which it finds in a
# registry (cmake/emscripten/ffiLibraries.cmake).  WebAssembly checks
# the type of every indirect call, so the named primitives are called through
# trampolines (cmake/emscripten/primitiveTables.cmake).  Two executables are
# linked from the same objects:
#
#     pharo      - build/vm/pharo.js and pharo.wasm: the command line VM for
#                  node, on the host file system
#     pharo-web  - build/vm/pharo-web.js and pharo-web.wasm: the factory
#                  createPharoVM, for a Web Worker (and node)
#
# each with a 32-bit memory by default (WASM_NODE_MEMORY64 and
# WASM_WEB_MEMORY64), and staged in WASM_STAGE_DIR: node/, and the static site web/
# (cmake/emscripten/stage.cmake).

set(WASM_SJLJ "wasm" CACHE STRING "setjmp/longjmp of the VM: wasm (WebAssembly exception handling), wasm-legacy (its legacy instructions) or emscripten (JavaScript)")
set(WASM_WEB_MEMORY64 "2" CACHE STRING "Memory of pharo-web: 2 (32-bit memory, 64-bit pointers) or 1 (memory64)")
set(WASM_NODE_MEMORY64 "2" CACHE STRING "Memory of the node VM: 2 (32-bit memory, 64-bit pointers) or 1 (memory64)")
option(WASM_STOCK_INTERP "With LLVM_IR_INTERP, also a web VM with the generated (upstream) interpreter: pharo-web-stock, which the pages load when the user chooses it" ON)
option(WASM_SIMD128 "Compile LLVM-IR Stage 3 SIMD primitive kernels with WebAssembly SIMD128 (-msimd128)" ON)
option(WASM_LLVM_IR_NAMES "Keep WebAssembly function name section (--profiling-funcs) in pharo-web.wasm for DevTools profiling" OFF)
set(WASM_TUNE "NARROW" CACHE STRING "Tune the modules that have a 32-bit memory after the link: NARROW (32-bit address arithmetic, packaging/emscripten/tools/wasm-narrow.mjs) or OFF")
set(WASM_STACK_SIZE "8MB" CACHE STRING "Size of the C stack")
set(WASM_INITIAL_MEMORY "48MB" CACHE STRING "Initial size of the memory; it must hold the stack and the data")
set(WASM_MAXIMUM_MEMORY "4GB" CACHE STRING "Maximum size of the memory")
set(WASM_OLD_SPACE_BASE "0x20000000" CACHE STRING "Address of old space, a power of two above new space (PHARO_WASM_OLD_SPACE_BASE overrides it)")
set(WASM_SLICE_MS "20" CACHE STRING "Length of a slice of the VM in milliseconds (PHARO_WASM_SLICE_MS overrides it)")
option(WASM_WORLD "Prepare the image of the Pharo world for web/ (needs WASM_HOST_PHARO)" ON)
set(WASM_IMAGE_ZIP "" CACHE FILEPATH "The Pharo 12 image zip, instead of downloading it")
set(WASM_HOST_PHARO "" CACHE FILEPATH "A native Pharo VM, which prepares the image of the world")
set(WASM_HOST_IMAGE "" CACHE FILEPATH "A Pharo image (e.g. VMMaker.image) used by build-time Pass 3 AOT compilation")
set(LLVMIR_LLVM_ST_DIR "" CACHE PATH "Path to llvm.st repository root containing src/BaselineOfLLVM (Pass 3 AOT compiler)")
set(LLVMIR_PHARO_VM "" CACHE FILEPATH "Optional Pharo headless VM executable override for build-time Pass 3 AOT compilation")
set(LLVMIR_PHARO_IMAGE "" CACHE FILEPATH "Optional Pharo .image file override for build-time Pass 3 AOT compilation")
set(WASM_STAGE_DIR "${CMAKE_CURRENT_BINARY_DIR}" CACHE PATH "Where node/ and web/ are staged")

if(NOT NODE_JS_EXECUTABLE)
    find_program(NODE_JS_EXECUTABLE NAMES node nodejs)
endif()
if(NOT NODE_JS_EXECUTABLE)
    message(FATAL_ERROR "node is needed to stage web/: set NODE_JS_EXECUTABLE")
endif()

# What the initial cache sets, and what comes of it
if(NOT FLAVOUR STREQUAL "StackVM" OR NOT SIZEOF_VOID_P EQUAL 8 OR FEATURE_THREADED_FFI OR PHARO_VM_IN_WORKER_THREAD)
    message(FATAL_ERROR "The Emscripten VM is a 64-bit StackVM without threads (and without the threaded FFI): "
        "configure it with -C ${CMAKE_CURRENT_SOURCE_DIR}/cmake/Emscripten.cache.cmake")
endif()
if(NOT WASM_WEB_MEMORY64 MATCHES "^[12]$")
    message(FATAL_ERROR "WASM_WEB_MEMORY64 must be 1 or 2, not '${WASM_WEB_MEMORY64}'")
endif()
if(NOT WASM_TUNE MATCHES "^(OFF|NARROW)$")
    message(FATAL_ERROR "WASM_TUNE must be NARROW or OFF, not '${WASM_TUNE}'")
endif()
if(NOT WASM_NODE_MEMORY64 MATCHES "^[12]$")
    message(FATAL_ERROR "WASM_NODE_MEMORY64 must be 1 or 2, not '${WASM_NODE_MEMORY64}'")
endif()

# setjmp/longjmp, the same for the objects and the links: wasm uses the
# exception handling of WebAssembly (try_table and exnref), wasm-legacy its
# legacy instructions (try, delegate and rethrow, which Firefox reports as
# deprecated, for engines without exnref) and emscripten calls out to
# JavaScript.  The flags go in this directory's CMAKE_C_FLAGS, so that a later
# `cmake -DWASM_SJLJ=<mode> <dir>' changes them, and in PHARO_WASM_LINK_FLAGS:
# a link takes CMAKE_C_FLAGS only while every source of the executable is C
# (the C++ of the C++ plugins, SimdJSONPlugin and SimdUTFPlugin, makes it take
# CMAKE_CXX_FLAGS instead).  C++ sources take them from their targets
# (cmake/simdjson.cmake, cmake/simdutf.cmake).
if(WASM_SJLJ STREQUAL "wasm")
    set(PHARO_WASM_SJLJ_FLAGS -sSUPPORT_LONGJMP=wasm -sWASM_LEGACY_EXCEPTIONS=0)
elseif(WASM_SJLJ STREQUAL "wasm-legacy")
    set(PHARO_WASM_SJLJ_FLAGS -sSUPPORT_LONGJMP=wasm -sWASM_LEGACY_EXCEPTIONS=1)
elseif(WASM_SJLJ STREQUAL "emscripten")
    set(PHARO_WASM_SJLJ_FLAGS -sSUPPORT_LONGJMP=emscripten)
else()
    message(FATAL_ERROR "WASM_SJLJ must be wasm, wasm-legacy or emscripten, not '${WASM_SJLJ}'")
endif()
string(REPLACE ";" " " PHARO_WASM_SJLJ_C_FLAGS "${PHARO_WASM_SJLJ_FLAGS}")
string(APPEND CMAKE_C_FLAGS " ${PHARO_WASM_SJLJ_C_FLAGS}")

# CMakeLists.txt adds -g for every build type: keep the DWARF out of the
# release objects, and so out of the modules.
if(NOT CMAKE_BUILD_TYPE MATCHES "Debug")
    string(REGEX REPLACE "(^| )-g( |$)" " " CMAKE_C_FLAGS "${CMAKE_C_FLAGS}")
    string(REGEX REPLACE "(^| )-g( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()

#
# The libraries: their settings (WASM_FFI, WASM_DEPS_DIR...) and what comes
# of them (PHARO_WASM_HAS_FFI...), then their directory, which builds them
# from their pinned archives, with flags of its own (libffi for
# cmake/importLibFFI.cmake)
#
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/deps/options.cmake)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/deps)

function(add_platform_headers)
target_include_directories(${VM_LIBRARY_NAME}
PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include/pharovm/emscripten
    ${CMAKE_CURRENT_SOURCE_DIR}/include/pharovm/unix
    ${CMAKE_CURRENT_SOURCE_DIR}/include/pharovm/common
)
endfunction() #add_platform_headers

set(EXTRACTED_SOURCES
#Platform sources
    ${CMAKE_CURRENT_SOURCE_DIR}/src/unix/aio.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/unix/debugUnix.c

#Virtual Memory functions
    ${CMAKE_CURRENT_SOURCE_DIR}/src/emscripten/memoryEmscripten.c

# Support sources
    ${CMAKE_CURRENT_SOURCE_DIR}/src/unix/fileDialogUnix.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/emscripten/emscriptenSupport.c
)

#
# The FFI: the same-thread runner of src/ffi (CMakeLists.txt adds its
# sources with FEATURE_FFI), on upstream libffi
#
# The support primitives of src/ffi have no module, and natively are found
# by a global dlsym: genSupportTable.cmake lists them in vmsupport_exports.
# The libraries of the FFI are linked in, and src/externalPrimitives.c looks
# their symbols up in their registry (include/pharovm/emscripten/
# ffiRegistry.h, made by cmake/emscripten/ffiRegistry.cmake from
# ffiLibraries.cmake).  src/emscripten/ffiAdapt.c adapts the callouts whose
# declaration differs from the function in width, by the signatures of the
# registry.
if(FEATURE_FFI)
    set(PHARO_WASM_FFI_PRIMITIVE_SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/src/ffi/functionDefinitionPrimitives.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/ffi/primitiveCalls.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/ffi/primitiveUtils.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/ffi/typesPrimitives.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/ffi/sameThread/sameThread.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/ffi/callbacks/callbackPrimitives.c)
    set(PHARO_WASM_SUPPORT_TABLE "${CMAKE_BINARY_DIR}/wasm/prims/vmsupport_exports.c")
    add_custom_command(
        OUTPUT "${PHARO_WASM_SUPPORT_TABLE}"
        COMMAND ${CMAKE_COMMAND} "-DOUTPUT=${PHARO_WASM_SUPPORT_TABLE}"
                "-DSOURCES=${PHARO_WASM_FFI_PRIMITIVE_SOURCES}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/genSupportTable.cmake"
        COMMAND ${CMAKE_COMMAND} -E touch_nocreate "${PHARO_WASM_SUPPORT_TABLE}"
        DEPENDS ${PHARO_WASM_FFI_PRIMITIVE_SOURCES} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/genSupportTable.cmake"
        COMMENT "Generating the table of the FFI support primitives"
        VERBATIM)
    list(APPEND EXTRACTED_SOURCES "${PHARO_WASM_SUPPORT_TABLE}"
        ${CMAKE_CURRENT_SOURCE_DIR}/src/emscripten/ffiAdapt.c)
endif()

# libgit2 (WASM_LIBGIT2): src/emscripten/gitSupport.c has the function the
# registry calls when the image loads it (pharoWasmGitInit, the ON_LOAD of
# ffiLibraries.cmake), its smart-HTTP transport (WASM_LIBGIT2_HTTP), and
# the getaddrinfo that the links give it (-Wl,--wrap=getaddrinfo, below).
# It is compiled with the headers of pharo_git2 (cmake/emscripten/deps/
# libgit2.cmake).
if(PHARO_WASM_HAS_LIBGIT2)
    set(PHARO_WASM_GIT_SUPPORT ${CMAKE_CURRENT_SOURCE_DIR}/src/emscripten/gitSupport.c)
    list(APPEND EXTRACTED_SOURCES ${PHARO_WASM_GIT_SUPPORT})
    if(PHARO_WASM_HAS_LIBGIT2_HTTP)
        set(PHARO_WASM_GIT_HTTP 1)
    else()
        set(PHARO_WASM_GIT_HTTP 0)
    endif()
    set_source_files_properties(${PHARO_WASM_GIT_SUPPORT} PROPERTIES
        INCLUDE_DIRECTORIES "$<TARGET_PROPERTY:pharo_git2,INTERFACE_INCLUDE_DIRECTORIES>"
        COMPILE_DEFINITIONS PHARO_WASM_GIT_HTTP=${PHARO_WASM_GIT_HTTP})
endif()

# Pango and Poppler (WASM_PANGO, WASM_POPPLER): src/emscripten/textSupport.c
# has the function the registry calls when the image loads them
# (pharoWasmTextInit, the ON_LOAD of ffiLibraries.cmake), which gives
# fontconfig the fonts.conf of the VM.  The web VM carries the fonts in its
# file system, at /usr/share/fonts/pharo (the node VM next to it, in
# node/fonts: stage.cmake): PHARO_WASM_FONTS_DIR, which
# cmake/emscripten/deps/pango.cmake fills.
if(PHARO_WASM_HAS_PANGO)
    list(APPEND EXTRACTED_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/emscripten/textSupport.c)
endif()

set(VM_FRONTEND_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/emscripten/emscriptenMain.c)

#
# The interpreter, and its primitive trampolines
#
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/primitiveTables.cmake)

list(LENGTH VMSOURCEFILES PHARO_WASM_VM_SOURCE_COUNT)
if(NOT PHARO_WASM_VM_SOURCE_COUNT EQUAL 1 OR NOT EXISTS "${VMSOURCEFILES}")
    message(FATAL_ERROR "No generated StackVM in ${PHARO_CURRENT_GENERATED} (${VMSOURCEFILES}): "
        "set GENERATED_SOURCE_DIR to the directory holding generated/64")
endif()
pharo_wasm_check_markers(${VMSOURCEFILES})
# The generated interpreter as it is, for pharo-web-stock (WASM_STOCK_INTERP)
set(PHARO_WASM_STOCK_INTERP_SOURCE ${VMSOURCEFILES})
# LLVM_IR_INTERP:
#   - LLVM_IR_INTERP=ON (default): lowers the single-source-of-truth canonical
#     Spur64 SistaV1 instruction IR (src/llvmir/src/bytecodes.c -> canonical.ll)
#     into a single-loop WebAssembly br_table + TOS=0/1 interpreter (interp_pass1_wasm.o)
#     and optional Pass 3 Whole-Method AOT (interp_aot_wasm.o) in front of
#     interpretGeneric() (interp_llvmir.c).
#   - LLVM_IR_INTERP=OFF: builds the stock generated Slang interpreter (interp.c) alone.
# WASM_FAST_INTERP is gone (src/emscripten/fastinterp was retired): refuse only
# when explicitly asking for it without LLVM_IR_INTERP (otherwise unset stale
# cache entries from older build trees so incremental cmake --build keeps working).
if(DEFINED WASM_FAST_INTERP)
    if(WASM_FAST_INTERP AND NOT LLVM_IR_INTERP)
        message(FATAL_ERROR "WASM_FAST_INTERP is gone (src/emscripten/fastinterp was retired): "
            "use LLVM_IR_INTERP=ON (the default), or drop -DWASM_FAST_INTERP (and run cmake -U WASM_FAST_INTERP <build dir>) for the stock generated interpreter")
    endif()
    unset(WASM_FAST_INTERP CACHE)
    unset(WASM_FAST_INTERP)
endif()
if(LLVM_IR_JIT)
    message(FATAL_ERROR "LLVM_IR_JIT=ON is not supported on Emscripten (WebAssembly has no W^X runtime code generation); use LLVM_IR_INTERP=ON (optionally with LLVM_IR_AOT=ON)")
endif()
if(LLVM_IR_DEBUG_INFO)
    message(FATAL_ERROR "LLVM_IR_DEBUG_INFO=ON is native-only (use -DWASM_LLVM_IR_NAMES=ON for WebAssembly DevTools function names)")
endif()
if(LLVM_IR_AOT AND NOT LLVM_IR_INTERP)
    message(FATAL_ERROR "LLVM_IR_AOT=ON requires LLVM_IR_INTERP=ON (Pass 3 AOT builds on top of Pass 1)")
endif()
if(LLVM_IR_INTERP)
    # (the python of emcc, which needs one: EMSDK_PYTHON, or python3, looked up
    # at each configure, since the one of an emsdk goes with its version)
    set(PHARO_WASM_PYTHON3 "" CACHE STRING "The python3 that runs the LLVM-IR interpreter lowering tools, when not EMSDK_PYTHON or the python3 of the PATH")
    if(PHARO_WASM_PYTHON3)
        set(PHARO_WASM_LLVMIR_PYTHON "${PHARO_WASM_PYTHON3}")
    elseif(DEFINED ENV{EMSDK_PYTHON} AND EXISTS "$ENV{EMSDK_PYTHON}")
        set(PHARO_WASM_LLVMIR_PYTHON "$ENV{EMSDK_PYTHON}")
    else()
        unset(PHARO_WASM_FOUND_PYTHON3 CACHE)
        find_program(PHARO_WASM_FOUND_PYTHON3 NAMES python3 python DOC "The python3 of the PATH")
        set(PHARO_WASM_LLVMIR_PYTHON "${PHARO_WASM_FOUND_PYTHON3}")
    endif()
    execute_process(COMMAND "${PHARO_WASM_LLVMIR_PYTHON}" -I -c "import sys; sys.exit(sys.version_info < (3, 7))"
        RESULT_VARIABLE PHARO_WASM_PYTHON3_STATUS OUTPUT_QUIET ERROR_QUIET)
    if(NOT PHARO_WASM_PYTHON3_STATUS STREQUAL "0")
        message(FATAL_ERROR "LLVM_IR_INTERP=ON needs python3 (3.7 or later), and ${PHARO_WASM_LLVMIR_PYTHON} is none: "
            "give it in the environment as EMSDK_PYTHON, or to CMake as PHARO_WASM_PYTHON3, or set LLVM_IR_INTERP=OFF")
    endif()
endif()
set(PHARO_WASM_LLVMIR_OBJ "")
set(PHARO_WASM_LLVMIR_WEB_OBJ "")
if(LLVM_IR_INTERP)
    set(LLVMIR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/src/llvmir")
    set(LLVMIR_BUILD_DIR "${CMAKE_BINARY_DIR}/llvmir")
    file(MAKE_DIRECTORY "${LLVMIR_BUILD_DIR}")
    set(LLVMIR_INTERP_C      "${LLVMIR_BUILD_DIR}/interp_llvmir.c")
    set(LLVMIR_CANONICAL_LL  "${LLVMIR_BUILD_DIR}/canonical.ll")
    set(LLVMIR_PASS1_WASM_LL "${LLVMIR_BUILD_DIR}/interp_pass1_wasm.ll")
    set(LLVMIR_PASS1_WASM_VERIFY_STAMP "${LLVMIR_BUILD_DIR}/verify_pass1_wasm.stamp")
    set(LLVMIR_PASS1_WASM_OBJ "${LLVMIR_BUILD_DIR}/interp_pass1_wasm.o")
    set(LLVMIR_SIMD_WASM_LL  "${LLVMIR_BUILD_DIR}/simd_prims_wasm.ll")
    set(LLVMIR_SIMD_WASM_VERIFY_STAMP "${LLVMIR_BUILD_DIR}/verify_simd_prims_wasm.stamp")
    set(LLVMIR_SIMD_WASM_OBJ "${LLVMIR_BUILD_DIR}/simd_prims_wasm.o")
    set(LLVMIR_VERIFY_STAMPS "${LLVMIR_PASS1_WASM_VERIFY_STAMP}" "${LLVMIR_SIMD_WASM_VERIFY_STAMP}")
    set(_llvmir_wasm_simd_enabled "${WASM_SIMD128}")
    if(_llvmir_wasm_simd_enabled AND WASM_SJLJ STREQUAL "wasm-legacy")
        message(STATUS "LLVM-IR Wasm Stage 3: disabling WASM_SIMD128 under WASM_SJLJ=wasm-legacy for older engine compatibility")
        set(_llvmir_wasm_simd_enabled OFF)
    endif()
    set(_llvmir_wasm_simd_flag)
    set(_llvmir_wasm_simd_verify_flag)
    if(_llvmir_wasm_simd_enabled)
        set(_llvmir_wasm_simd_flag "-msimd128")
    else()
        set(_llvmir_wasm_simd_verify_flag "--no-simd")
    endif()
    get_filename_component(_emcc_dir "${CMAKE_C_COMPILER}" DIRECTORY)
    find_program(_llvmir_wasm_objdump NAMES llvm-objdump HINTS "${_emcc_dir}/../bin" "${_emcc_dir}" NO_DEFAULT_PATH)
    set(_llvmir_wasm_simd_obj_verify_args)
    if(_llvmir_wasm_objdump AND _llvmir_wasm_simd_enabled)
        set(_llvmir_wasm_simd_obj_verify_args --obj "${LLVMIR_SIMD_WASM_OBJ}" --objdump "${_llvmir_wasm_objdump}")
    endif()
    set(LLVMIR_WASM_WEB_VERIFY_STAMPS "")
    set(_llvmir_wasm_addr_flag)
    if(WASM_WEB_MEMORY64 STREQUAL "2" AND WASM_NODE_MEMORY64 STREQUAL "2")
        set(_llvmir_wasm_addr_flag "--address32")
    endif()
    set(_llvmir_wasm_aot_flag)
    set(_llvmir_wasm_prep_aot_flag)
    set(_llvmir_wasm_aot_vm_args)
    set(_llvmir_wasm_aot_st_deps)
    set(LLVMIR_AOT_COMPILE_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/scripts/compile-aot-profile.sh")
    if(NOT EXISTS "${LLVMIR_AOT_COMPILE_SCRIPT}")
        message(FATAL_ERROR "LLVM_IR_INTERP=ON (Emscripten): LLVM-IR Smalltalk compiler driver not found: ${LLVMIR_AOT_COMPILE_SCRIPT}")
    endif()
    set(_llvmir_wasm_llvm_st_resolved "${LLVMIR_LLVM_ST_DIR}")
    if(NOT _llvmir_wasm_llvm_st_resolved AND DEFINED ENV{LLVM_ST_DIR} AND NOT "$ENV{LLVM_ST_DIR}" STREQUAL "")
        set(_llvmir_wasm_llvm_st_resolved "$ENV{LLVM_ST_DIR}")
    endif()
    if(_llvmir_wasm_llvm_st_resolved)
        get_filename_component(_llvmir_wasm_llvm_st_resolved "${_llvmir_wasm_llvm_st_resolved}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    else()
        foreach(_llvmir_wasm_st_cand
            "${CMAKE_CURRENT_SOURCE_DIR}/plugins/LLVMOrcPlugin/llvm.st"
            "${CMAKE_CURRENT_SOURCE_DIR}/../llvm.st"
        )
            get_filename_component(_llvmir_wasm_st_cand_abs "${_llvmir_wasm_st_cand}" ABSOLUTE)
            if(IS_DIRECTORY "${_llvmir_wasm_st_cand_abs}/src/BaselineOfLLVM")
                set(_llvmir_wasm_llvm_st_resolved "${_llvmir_wasm_st_cand_abs}")
                break()
            endif()
        endforeach()
    endif()
    if(NOT _llvmir_wasm_llvm_st_resolved OR NOT IS_DIRECTORY "${_llvmir_wasm_llvm_st_resolved}/src/BaselineOfLLVM")
        message(FATAL_ERROR
            "LLVM_IR_INTERP=ON (Emscripten): llvm.st repository (containing src/BaselineOfLLVM) not found. "
            "Initialize the submodule (`git submodule update --init -- plugins/LLVMOrcPlugin/llvm.st`) "
            "or pass -DLLVMIR_LLVM_ST_DIR=<path/to/llvm.st>.")
    endif()
    set(LLVMIR_LLVM_ST_DIR "${_llvmir_wasm_llvm_st_resolved}")
    if(NOT CMAKE_VERSION VERSION_LESS "3.12")
        file(GLOB_RECURSE _llvmir_wasm_aot_st_deps CONFIGURE_DEPENDS
            "${LLVMIR_LLVM_ST_DIR}/src/*.st"
            "${LLVMIR_LLVM_ST_DIR}/src/*.properties"
        )
    else()
        file(GLOB_RECURSE _llvmir_wasm_aot_st_deps
            "${LLVMIR_LLVM_ST_DIR}/src/*.st"
            "${LLVMIR_LLVM_ST_DIR}/src/*.properties"
        )
    endif()
    if(LLVMIR_PHARO_VM)
        get_filename_component(_llvmir_wasm_vm_abs "${LLVMIR_PHARO_VM}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
        list(APPEND _llvmir_wasm_aot_vm_args --vm "${_llvmir_wasm_vm_abs}")
    elseif(WASM_HOST_PHARO AND EXISTS "${WASM_HOST_PHARO}")
        list(APPEND _llvmir_wasm_aot_vm_args --vm "${WASM_HOST_PHARO}")
    elseif(EXISTS "${WASM_STAGE_DIR}/host/build/vmmaker/vm/pharo")
        list(APPEND _llvmir_wasm_aot_vm_args --vm "${WASM_STAGE_DIR}/host/build/vmmaker/vm/pharo")
    elseif(GENERATED_SOURCE_DIR AND EXISTS "${GENERATED_SOURCE_DIR}/build/vmmaker/vm/pharo")
        list(APPEND _llvmir_wasm_aot_vm_args --vm "${GENERATED_SOURCE_DIR}/build/vmmaker/vm/pharo")
    endif()
    if(LLVMIR_PHARO_IMAGE)
        get_filename_component(_llvmir_wasm_img_abs "${LLVMIR_PHARO_IMAGE}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
        list(APPEND _llvmir_wasm_aot_vm_args --image "${_llvmir_wasm_img_abs}")
    elseif(WASM_HOST_IMAGE AND EXISTS "${WASM_HOST_IMAGE}")
        list(APPEND _llvmir_wasm_aot_vm_args --image "${WASM_HOST_IMAGE}")
    elseif(EXISTS "${WASM_STAGE_DIR}/host/build/vmmaker/image/VMMaker.image")
        list(APPEND _llvmir_wasm_aot_vm_args --image "${WASM_STAGE_DIR}/host/build/vmmaker/image/VMMaker.image")
    elseif(EXISTS "${WASM_STAGE_DIR}/host/vmmaker-image/VMMaker.image")
        list(APPEND _llvmir_wasm_aot_vm_args --image "${WASM_STAGE_DIR}/host/vmmaker-image/VMMaker.image")
    elseif(GENERATED_SOURCE_DIR AND EXISTS "${GENERATED_SOURCE_DIR}/build/vmmaker/image/VMMaker.image")
        list(APPEND _llvmir_wasm_aot_vm_args --image "${GENERATED_SOURCE_DIR}/build/vmmaker/image/VMMaker.image")
    elseif(GENERATED_SOURCE_DIR AND EXISTS "${GENERATED_SOURCE_DIR}/vmmaker-image/VMMaker.image")
        list(APPEND _llvmir_wasm_aot_vm_args --image "${GENERATED_SOURCE_DIR}/vmmaker-image/VMMaker.image")
    endif()
    if(LLVM_IR_AOT)
        if(NOT EXISTS "${LLVM_IR_AOT_PROFILE}")
            message(FATAL_ERROR "LLVM_IR_AOT=ON: profile file not found: ${LLVM_IR_AOT_PROFILE}")
        endif()
        set(_llvmir_wasm_aot_flag "--with-aot")
        set(_llvmir_wasm_prep_aot_flag "--with-aot")
        set(LLVMIR_AOT_WASM_LL  "${LLVMIR_BUILD_DIR}/aot_pass3_wasm.ll")
        set(LLVMIR_AOT_WASM_VERIFY_STAMP "${LLVMIR_BUILD_DIR}/verify_aot_pass3_wasm.stamp")
        list(APPEND LLVMIR_VERIFY_STAMPS "${LLVMIR_AOT_WASM_VERIFY_STAMP}")
        set(LLVMIR_AOT_WASM_OBJ "${LLVMIR_BUILD_DIR}/aot_pass3_wasm.o")
        message(STATUS "LLVM_IR_AOT=ON (Emscripten): build-time Pass 3 Offline Whole-Method AOT enabled (profile=${LLVM_IR_AOT_PROFILE}, llvm.st=${LLVMIR_LLVM_ST_DIR})")
    endif()
    set(_llvmir_wasm_opt_flag -O3)
    if(CMAKE_BUILD_TYPE MATCHES "Debug")
        set(_llvmir_wasm_opt_flag -O2)
    endif()
    set(_llvmir_wasm_aot_unroll_flags)
    if(LLVM_IR_AOT)
        # Probe -mllvm -unroll-runtime-multi-exit so explicit !llvm.loop.unroll.count hints can
        # unroll multi-exit loops without enabling global -unroll-allow-partial on unannotated loops.
        set(_llvmir_wasm_probe_ll "${LLVMIR_BUILD_DIR}/_wasm_unroll_probe.ll")
        set(_llvmir_wasm_probe_o "${LLVMIR_BUILD_DIR}/_wasm_unroll_probe.o")
        file(WRITE "${_llvmir_wasm_probe_ll}" "target triple = \"wasm64-unknown-emscripten\"\n")
        execute_process(
            COMMAND "${CMAKE_C_COMPILER}" -m64 ${_llvmir_wasm_opt_flag}
                    -mllvm -unroll-runtime-multi-exit
                    -c "${_llvmir_wasm_probe_ll}" -o "${_llvmir_wasm_probe_o}"
            RESULT_VARIABLE _llvmir_wasm_unroll_rc
            OUTPUT_QUIET
            ERROR_QUIET
        )
        file(REMOVE "${_llvmir_wasm_probe_ll}" "${_llvmir_wasm_probe_o}")
        if(_llvmir_wasm_unroll_rc EQUAL 0)
            set(_llvmir_wasm_aot_unroll_flags -mllvm -unroll-runtime-multi-exit)
        else()
            message(STATUS "LLVM-IR Wasm Pass 3: compiler does not accept -mllvm -unroll-runtime-multi-exit; omitting flag")
        endif()
    endif()
    # Configure-time stamp capturing all variant/toolchain knobs so toggling WASM_LLVM_IR_AOT,
    # MEMORY64, SJLJ, or compiler in-place regenerates all custom outputs under Unix Makefiles.
    set(_llvmir_wasm_cfg_tmp "${LLVMIR_BUILD_DIR}/llvmir_wasm_config.stamp.tmp")
    set(LLVMIR_WASM_CONFIG_STAMP "${LLVMIR_BUILD_DIR}/llvmir_wasm_config.stamp")
    file(WRITE "${_llvmir_wasm_cfg_tmp}"
        "INTERP=${LLVM_IR_INTERP}\nAOT=${LLVM_IR_AOT}\nAOT_FLAG=${_llvmir_wasm_aot_flag}\n"
        "AOT_PROFILE=${LLVM_IR_AOT_PROFILE}\nADDR_FLAG=${_llvmir_wasm_addr_flag}\n"
        "AOT_LLVM_ST=${LLVMIR_LLVM_ST_DIR}\nAOT_VM_ARGS=${_llvmir_wasm_aot_vm_args}\n"
        "AOT_UNROLL_FLAGS=${_llvmir_wasm_aot_unroll_flags}\n"
        "WEB_M64=${WASM_WEB_MEMORY64}\nNODE_M64=${WASM_NODE_MEMORY64}\n"
        "SJLJ=${PHARO_WASM_SJLJ_FLAGS}\nOPT=${_llvmir_wasm_opt_flag}\n"
        "SIMD128=${_llvmir_wasm_simd_enabled}\n"
        "CC=${CMAKE_C_COMPILER}\nBUILD_TYPE=${CMAKE_BUILD_TYPE}\n"
    )
    configure_file("${_llvmir_wasm_cfg_tmp}" "${LLVMIR_WASM_CONFIG_STAMP}" COPYONLY)
    message(STATUS "LLVM_IR_INTERP=ON (Emscripten): build-time canonical LLVM IR Pass 1 WebAssembly br_table interpreter enabled")
    add_custom_command(
        OUTPUT "${LLVMIR_INTERP_C}"
        COMMAND "${LLVMIR_AOT_COMPILE_SCRIPT}"
                --mode prepare-interp
                --interp "${VMSOURCEFILES}"
                --bridge-dir "${LLVMIR_ROOT}/src"
                --llvm-st "${LLVMIR_LLVM_ST_DIR}"
                ${_llvmir_wasm_aot_vm_args}
                ${_llvmir_wasm_prep_aot_flag}
                -o "${LLVMIR_INTERP_C}"
        COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${LLVMIR_INTERP_C}"
        DEPENDS "${VMSOURCEFILES}"
                "${LLVMIR_WASM_CONFIG_STAMP}"
                "${LLVMIR_AOT_COMPILE_SCRIPT}"
                ${_llvmir_wasm_aot_st_deps}
                "${LLVMIR_ROOT}/src/runtime_bridge.inc"
                "${LLVMIR_ROOT}/include/spur64_types.h"
                "${LLVMIR_ROOT}/include/simd_prims.h"
        COMMENT "LLVM-IR Wasm: preparing StackInterpreter bridge (${LLVMIR_INTERP_C})"
        VERBATIM)
    add_custom_command(
        OUTPUT "${LLVMIR_CANONICAL_LL}"
        COMMAND "${CMAKE_C_COMPILER}" -m64 -O2 -fno-inline-functions -emit-llvm -S
                -I "${LLVMIR_ROOT}/include"
                "${LLVMIR_ROOT}/src/bytecodes.c"
                -o "${LLVMIR_CANONICAL_LL}"
        DEPENDS "${LLVMIR_WASM_CONFIG_STAMP}"
                "${LLVMIR_ROOT}/src/bytecodes.c"
                "${LLVMIR_ROOT}/include/spur64_types.h"
                "${LLVMIR_ROOT}/include/vm_intrinsics.h"
        COMMENT "LLVM-IR Wasm Phase 1: compiling canonical Spur64 SistaV1 instruction IR"
        VERBATIM)
    add_custom_command(
        OUTPUT "${LLVMIR_PASS1_WASM_LL}"
        COMMAND "${LLVMIR_AOT_COMPILE_SCRIPT}"
                --mode lower-pass1-wasm
                --canonical "${LLVMIR_CANONICAL_LL}"
                --llvm-st "${LLVMIR_LLVM_ST_DIR}"
                ${_llvmir_wasm_aot_vm_args}
                ${_llvmir_wasm_addr_flag} ${_llvmir_wasm_aot_flag}
                -o "${LLVMIR_PASS1_WASM_LL}"
        COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${LLVMIR_PASS1_WASM_LL}"
        DEPENDS "${LLVMIR_CANONICAL_LL}"
                "${LLVMIR_WASM_CONFIG_STAMP}"
                "${LLVMIR_AOT_COMPILE_SCRIPT}"
                ${_llvmir_wasm_aot_st_deps}
        COMMENT "LLVM-IR Wasm Pass 1: lowering canonical IR to WebAssembly br_table + TOS=0/1 interpreter"
        VERBATIM)
    add_custom_command(
        OUTPUT "${LLVMIR_PASS1_WASM_VERIFY_STAMP}"
        COMMAND "${PHARO_WASM_LLVMIR_PYTHON}" -I "${LLVMIR_ROOT}/tools/verify_ir.py"
                --mode pass1-wasm
                --canonical "${LLVMIR_CANONICAL_LL}"
                --stamp "${LLVMIR_PASS1_WASM_VERIFY_STAMP}"
                "${LLVMIR_PASS1_WASM_LL}"
        DEPENDS "${LLVMIR_PASS1_WASM_LL}"
                "${LLVMIR_CANONICAL_LL}"
                "${LLVMIR_WASM_CONFIG_STAMP}"
                "${LLVMIR_ROOT}/tools/verify_ir.py"
        COMMENT "LLVM-IR Wasm Verify: checking Pass 1 WebAssembly IR invariants"
        VERBATIM)
    add_custom_command(
        OUTPUT "${LLVMIR_PASS1_WASM_OBJ}"
        COMMAND "${CMAKE_C_COMPILER}" -m64 ${PHARO_WASM_SJLJ_FLAGS} ${_llvmir_wasm_opt_flag}
                -c "${LLVMIR_PASS1_WASM_LL}" -o "${LLVMIR_PASS1_WASM_OBJ}"
        DEPENDS "${LLVMIR_PASS1_WASM_LL}"
                "${LLVMIR_WASM_CONFIG_STAMP}"
        COMMENT "LLVM-IR Wasm Pass 1: compiling WebAssembly threaded interpreter object"
        VERBATIM)
    set_source_files_properties("${LLVMIR_PASS1_WASM_OBJ}" PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
    add_custom_command(
        OUTPUT "${LLVMIR_SIMD_WASM_LL}"
        COMMAND "${CMAKE_C_COMPILER}" -m64 -O3 ${_llvmir_wasm_simd_flag} -fno-strict-aliasing -ffp-contract=off -fno-fast-math
                -emit-llvm -S -I "${LLVMIR_ROOT}/include"
                "${LLVMIR_ROOT}/src/simd_prims.c" -o "${LLVMIR_SIMD_WASM_LL}"
        DEPENDS "${LLVMIR_WASM_CONFIG_STAMP}"
                "${LLVMIR_ROOT}/src/simd_prims.c"
                "${LLVMIR_ROOT}/include/simd_prims.h"
        COMMENT "LLVM-IR Wasm Stage 3: compiling single-source SIMD primitives IR (WASM_SIMD128=${_llvmir_wasm_simd_enabled})"
        VERBATIM)
    add_custom_command(
        OUTPUT "${LLVMIR_SIMD_WASM_OBJ}"
        COMMAND "${CMAKE_C_COMPILER}" -m64 ${PHARO_WASM_SJLJ_FLAGS} ${_llvmir_wasm_opt_flag} ${_llvmir_wasm_simd_flag}
                -fno-strict-aliasing -ffp-contract=off -fno-fast-math -c "${LLVMIR_SIMD_WASM_LL}" -o "${LLVMIR_SIMD_WASM_OBJ}"
        DEPENDS "${LLVMIR_SIMD_WASM_LL}"
                "${LLVMIR_WASM_CONFIG_STAMP}"
        COMMENT "LLVM-IR Wasm Stage 3: compiling WebAssembly SIMD primitives object"
        VERBATIM)
    add_custom_command(
        OUTPUT "${LLVMIR_SIMD_WASM_VERIFY_STAMP}"
        COMMAND "${PHARO_WASM_LLVMIR_PYTHON}" -I "${LLVMIR_ROOT}/tools/verify_ir.py"
                --mode simd-prims --target wasm64 ${_llvmir_wasm_simd_verify_flag}
                ${_llvmir_wasm_simd_obj_verify_args}
                --stamp "${LLVMIR_SIMD_WASM_VERIFY_STAMP}"
                "${LLVMIR_SIMD_WASM_LL}"
        DEPENDS "${LLVMIR_SIMD_WASM_LL}"
                "${LLVMIR_SIMD_WASM_OBJ}"
                "${LLVMIR_WASM_CONFIG_STAMP}"
                "${LLVMIR_ROOT}/tools/verify_ir.py"
        COMMENT "LLVM-IR Wasm Verify: checking Stage 3 SIMD primitives IR & disassembly invariants"
        VERBATIM)
    set_source_files_properties("${LLVMIR_SIMD_WASM_OBJ}" PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
    set(PHARO_WASM_LLVMIR_OBJ "${LLVMIR_PASS1_WASM_OBJ}" "${LLVMIR_SIMD_WASM_OBJ}")
    if(LLVM_IR_AOT)
        add_custom_command(
            OUTPUT "${LLVMIR_AOT_WASM_LL}"
            COMMAND "${LLVMIR_AOT_COMPILE_SCRIPT}"
                    --canonical "${LLVMIR_CANONICAL_LL}"
                    --profile "${LLVM_IR_AOT_PROFILE}"
                    --target wasm64 --os emscripten ${_llvmir_wasm_addr_flag}
                    --llvm-st "${LLVMIR_LLVM_ST_DIR}"
                    ${_llvmir_wasm_aot_vm_args}
                    -o "${LLVMIR_AOT_WASM_LL}"
            COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${LLVMIR_AOT_WASM_LL}"
            DEPENDS "${LLVMIR_CANONICAL_LL}"
                    "${LLVMIR_WASM_CONFIG_STAMP}"
                    "${LLVM_IR_AOT_PROFILE}"
                    "${LLVMIR_AOT_COMPILE_SCRIPT}"
                    ${_llvmir_wasm_aot_st_deps}
            COMMENT "LLVM-IR Wasm Pass 3: lowering canonical IR + profile to WebAssembly Whole-Method AOT IR"
            VERBATIM)
        add_custom_command(
            OUTPUT "${LLVMIR_AOT_WASM_VERIFY_STAMP}"
            COMMAND "${PHARO_WASM_LLVMIR_PYTHON}" -I "${LLVMIR_ROOT}/tools/verify_ir.py"
                    --mode pass3-aot --target wasm64
                    --canonical "${LLVMIR_CANONICAL_LL}"
                    --stamp "${LLVMIR_AOT_WASM_VERIFY_STAMP}"
                    "${LLVMIR_AOT_WASM_LL}"
            DEPENDS "${LLVMIR_AOT_WASM_LL}"
                    "${LLVMIR_CANONICAL_LL}"
                    "${LLVMIR_WASM_CONFIG_STAMP}"
                    "${LLVMIR_ROOT}/tools/verify_ir.py"
            COMMENT "LLVM-IR Wasm Verify: checking Pass 3 WebAssembly AOT IR invariants"
            VERBATIM)
        add_custom_command(
            OUTPUT "${LLVMIR_AOT_WASM_OBJ}"
            COMMAND "${CMAKE_C_COMPILER}" -m64 ${PHARO_WASM_SJLJ_FLAGS} ${_llvmir_wasm_opt_flag}
                    ${_llvmir_wasm_simd_flag} -ffp-contract=off -fno-fast-math ${_llvmir_wasm_aot_unroll_flags}
                    -c "${LLVMIR_AOT_WASM_LL}" -o "${LLVMIR_AOT_WASM_OBJ}"
            DEPENDS "${LLVMIR_AOT_WASM_LL}"
                    "${LLVMIR_WASM_CONFIG_STAMP}"
            COMMENT "LLVM-IR Wasm Pass 3: compiling WebAssembly Whole-Method AOT object"
            VERBATIM)
        set_source_files_properties("${LLVMIR_AOT_WASM_OBJ}" PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
        list(APPEND PHARO_WASM_LLVMIR_OBJ "${LLVMIR_AOT_WASM_OBJ}")
    endif()
    if(WASM_WEB_MEMORY64 STREQUAL "2" AND NOT WASM_NODE_MEMORY64 STREQUAL "2")
        # Mixed mode (web 32-bit memory, node memory64): give pharo-web its own --address32 object(s)
        set(LLVMIR_PASS1_WASM_WEB_LL  "${LLVMIR_BUILD_DIR}/interp_pass1_wasm_a32.ll")
        set(LLVMIR_PASS1_WASM_WEB_VERIFY_STAMP "${LLVMIR_BUILD_DIR}/verify_pass1_wasm_a32.stamp")
        list(APPEND LLVMIR_WASM_WEB_VERIFY_STAMPS "${LLVMIR_PASS1_WASM_WEB_VERIFY_STAMP}")
        set(LLVMIR_PASS1_WASM_WEB_OBJ "${LLVMIR_BUILD_DIR}/interp_pass1_wasm_a32.o")
        add_custom_command(
            OUTPUT "${LLVMIR_PASS1_WASM_WEB_LL}"
            COMMAND "${LLVMIR_AOT_COMPILE_SCRIPT}"
                    --mode lower-pass1-wasm
                    --canonical "${LLVMIR_CANONICAL_LL}"
                    --address32 ${_llvmir_wasm_aot_flag}
                    --llvm-st "${LLVMIR_LLVM_ST_DIR}"
                    ${_llvmir_wasm_aot_vm_args}
                    -o "${LLVMIR_PASS1_WASM_WEB_LL}"
            COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${LLVMIR_PASS1_WASM_WEB_LL}"
            DEPENDS "${LLVMIR_CANONICAL_LL}"
                    "${LLVMIR_WASM_CONFIG_STAMP}"
                    "${LLVMIR_AOT_COMPILE_SCRIPT}"
                    ${_llvmir_wasm_aot_st_deps}
            COMMENT "LLVM-IR Wasm Pass 1 (web --address32): lowering canonical IR to WebAssembly br_table + TOS=0/1 interpreter"
            VERBATIM)
        add_custom_command(
            OUTPUT "${LLVMIR_PASS1_WASM_WEB_VERIFY_STAMP}"
            COMMAND "${PHARO_WASM_LLVMIR_PYTHON}" -I "${LLVMIR_ROOT}/tools/verify_ir.py"
                    --mode pass1-wasm
                    --canonical "${LLVMIR_CANONICAL_LL}"
                    --stamp "${LLVMIR_PASS1_WASM_WEB_VERIFY_STAMP}"
                    "${LLVMIR_PASS1_WASM_WEB_LL}"
            DEPENDS "${LLVMIR_PASS1_WASM_WEB_LL}"
                    "${LLVMIR_CANONICAL_LL}"
                    "${LLVMIR_WASM_CONFIG_STAMP}"
                    "${LLVMIR_ROOT}/tools/verify_ir.py"
            COMMENT "LLVM-IR Wasm Verify (web --address32): checking Pass 1 WebAssembly IR invariants"
            VERBATIM)
        add_custom_command(
            OUTPUT "${LLVMIR_PASS1_WASM_WEB_OBJ}"
            COMMAND "${CMAKE_C_COMPILER}" -m64 ${PHARO_WASM_SJLJ_FLAGS} ${_llvmir_wasm_opt_flag}
                    -c "${LLVMIR_PASS1_WASM_WEB_LL}" -o "${LLVMIR_PASS1_WASM_WEB_OBJ}"
            DEPENDS "${LLVMIR_PASS1_WASM_WEB_LL}"
                    "${LLVMIR_WASM_CONFIG_STAMP}"
            COMMENT "LLVM-IR Wasm Pass 1 (web --address32): compiling WebAssembly threaded interpreter object"
            VERBATIM)
        set_source_files_properties("${LLVMIR_PASS1_WASM_WEB_OBJ}" PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
        set(PHARO_WASM_LLVMIR_WEB_OBJ "${LLVMIR_PASS1_WASM_WEB_OBJ}")
        if(LLVM_IR_AOT)
            set(LLVMIR_AOT_WASM_WEB_LL  "${LLVMIR_BUILD_DIR}/aot_pass3_wasm_a32.ll")
            set(LLVMIR_AOT_WASM_WEB_VERIFY_STAMP "${LLVMIR_BUILD_DIR}/verify_aot_pass3_wasm_a32.stamp")
            list(APPEND LLVMIR_WASM_WEB_VERIFY_STAMPS "${LLVMIR_AOT_WASM_WEB_VERIFY_STAMP}")
            set(LLVMIR_AOT_WASM_WEB_OBJ "${LLVMIR_BUILD_DIR}/aot_pass3_wasm_a32.o")
            add_custom_command(
                OUTPUT "${LLVMIR_AOT_WASM_WEB_LL}"
                COMMAND "${LLVMIR_AOT_COMPILE_SCRIPT}"
                        --canonical "${LLVMIR_CANONICAL_LL}"
                        --profile "${LLVM_IR_AOT_PROFILE}"
                        --target wasm64 --os emscripten --address32
                        --llvm-st "${LLVMIR_LLVM_ST_DIR}"
                        ${_llvmir_wasm_aot_vm_args}
                        -o "${LLVMIR_AOT_WASM_WEB_LL}"
                COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${LLVMIR_AOT_WASM_WEB_LL}"
                DEPENDS "${LLVMIR_CANONICAL_LL}"
                        "${LLVMIR_WASM_CONFIG_STAMP}"
                        "${LLVM_IR_AOT_PROFILE}"
                        "${LLVMIR_AOT_COMPILE_SCRIPT}"
                        ${_llvmir_wasm_aot_st_deps}
                COMMENT "LLVM-IR Wasm Pass 3 (web --address32): lowering canonical IR + profile to WebAssembly Whole-Method AOT IR"
                VERBATIM)
            add_custom_command(
                OUTPUT "${LLVMIR_AOT_WASM_WEB_VERIFY_STAMP}"
                COMMAND "${PHARO_WASM_LLVMIR_PYTHON}" -I "${LLVMIR_ROOT}/tools/verify_ir.py"
                        --mode pass3-aot --target wasm64
                        --canonical "${LLVMIR_CANONICAL_LL}"
                        --stamp "${LLVMIR_AOT_WASM_WEB_VERIFY_STAMP}"
                        "${LLVMIR_AOT_WASM_WEB_LL}"
                DEPENDS "${LLVMIR_AOT_WASM_WEB_LL}"
                        "${LLVMIR_CANONICAL_LL}"
                        "${LLVMIR_WASM_CONFIG_STAMP}"
                        "${LLVMIR_ROOT}/tools/verify_ir.py"
                COMMENT "LLVM-IR Wasm Verify (web --address32): checking Pass 3 WebAssembly AOT IR invariants"
                VERBATIM)
            add_custom_command(
                OUTPUT "${LLVMIR_AOT_WASM_WEB_OBJ}"
                COMMAND "${CMAKE_C_COMPILER}" -m64 ${PHARO_WASM_SJLJ_FLAGS} ${_llvmir_wasm_opt_flag}
                        ${_llvmir_wasm_simd_flag} -ffp-contract=off -fno-fast-math ${_llvmir_wasm_aot_unroll_flags}
                        -c "${LLVMIR_AOT_WASM_WEB_LL}" -o "${LLVMIR_AOT_WASM_WEB_OBJ}"
                DEPENDS "${LLVMIR_AOT_WASM_WEB_LL}"
                        "${LLVMIR_WASM_CONFIG_STAMP}"
                COMMENT "LLVM-IR Wasm Pass 3 (web --address32): compiling WebAssembly Whole-Method AOT object"
                VERBATIM)
            set_source_files_properties("${LLVMIR_AOT_WASM_WEB_OBJ}" PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
            list(APPEND PHARO_WASM_LLVMIR_WEB_OBJ "${LLVMIR_AOT_WASM_WEB_OBJ}")
        endif()
    endif()
    set(VMSOURCEFILES "${LLVMIR_INTERP_C}")
endif()
pharo_wasm_primitive_table(PHARO_WASM_VM_PRIMITIVES SOURCE ${VMSOURCEFILES} TABLE vm_exports MARKERS)
# WASM_STOCK_INTERP: pharo-web-stock links the generated interpreter in front
# of the library (whose object of the LLVM-IR interpreter is then not needed).
# Only when the web VM has the LLVM-IR interpreter.
set(PHARO_WASM_HAS_STOCK_WEB OFF)
if(LLVM_IR_INTERP AND WASM_STOCK_INTERP)
    set(PHARO_WASM_HAS_STOCK_WEB ON)
    pharo_wasm_primitive_table(PHARO_WASM_STOCK_VM_PRIMITIVES SOURCE ${PHARO_WASM_STOCK_INTERP_SOURCE}
        TABLE vm_exports MARKERS NAME vm_primitives_stock)
endif()
set(VMSOURCEFILES ${PHARO_WASM_VM_PRIMITIVES} ${PHARO_WASM_LLVMIR_OBJ})
if(LLVM_IR_INTERP)
    set_property(SOURCE ${PHARO_WASM_VM_PRIMITIVES} APPEND PROPERTY OBJECT_DEPENDS "${LLVMIR_INTERP_C};${LLVMIR_ROOT}/src/runtime_bridge.inc;${LLVMIR_ROOT}/include/spur64_types.h;${LLVMIR_ROOT}/include/simd_prims.h")
    if(LLVM_IR_AOT)
        set_property(SOURCE ${PHARO_WASM_VM_PRIMITIVES} APPEND PROPERTY COMPILE_DEFINITIONS LLVM_IR_AOT=1)
    endif()
endif()
# The callouts of the interpreter go through emscriptenFFICall()
# (emscriptenSupport.c), which turns what ffi_call throws in JavaScript (a
# declaration that does not match the function) into a primitive failure.
if(FEATURE_FFI)
    set_property(SOURCE ${PHARO_WASM_VM_PRIMITIVES} APPEND PROPERTY COMPILE_DEFINITIONS "ffi_call=emscriptenFFICall")
endif()

#
# Libraries and builtin plugins
#
# Every plugin of cmake/plugins.cmake (which leaves out UnixOSProcessPlugin
# and SurfacePlugin here) is compiled as builtin, and its
# <NAME>.c is replaced by the translation unit that includes it and adds its
# trampolines.
function(pharo_wasm_add_builtin_plugin NAME)
    set(sources ${ARGN})
    set(main "")
    foreach(source IN LISTS sources)
        get_filename_component(base "${source}" NAME_WE)
        if(base STREQUAL NAME)
            set(main "${source}")
        endif()
    endforeach()
    if(NOT main)
        message(FATAL_ERROR "The sources of the plugin ${NAME} have no ${NAME}.c, whose exports table would be built in")
    endif()
    pharo_wasm_primitive_table(wrapper SOURCE "${main}" TABLE ${NAME}_exports)
    list(REMOVE_ITEM sources "${main}")

    add_library(${NAME} STATIC ${wrapper} ${sources})
    target_compile_definitions(${NAME} PRIVATE SQUEAK_BUILTIN_PLUGIN)
    target_link_libraries(${NAME} PRIVATE ${VM_LIBRARY_NAME})
    set_property(GLOBAL APPEND PROPERTY PHARO_WASM_BUILTIN_PLUGINS ${NAME})
endfunction()

# Include a library in the project, linking it to the main library
macro(addLibraryWithRPATH NAME)
    if("${NAME}" STREQUAL "${VM_LIBRARY_NAME}")
        add_library(${NAME} STATIC ${ARGN})
    else()
        pharo_wasm_add_builtin_plugin(${NAME} ${ARGN})
    endif()
endmacro()

# Include a loose-dependency library in the project, but do not link it to the main library
macro(addIndependentLibraryWithRPATH NAME)
    add_library(${NAME} STATIC ${ARGN})
endmacro()

#
# Links
#
# Function pointers start at 1024, above the quick primitive indices that
# share the primitive function slot (up to 519).  A 'function signature
# mismatch' of wasm-ld is an error: the call would trap.
set(PHARO_WASM_LINK_FLAGS
    ${PHARO_WASM_SJLJ_FLAGS}
    -sTABLE_BASE=1024
    -sINITIAL_MEMORY=${WASM_INITIAL_MEMORY}
    -sALLOW_MEMORY_GROWTH=1
    -sMAXIMUM_MEMORY=${WASM_MAXIMUM_MEMORY}
    -sSTACK_SIZE=${WASM_STACK_SIZE}
    -Wl,--stack-first
    -Wl,--fatal-warnings
    -sFORCE_FILESYSTEM=1)
# The JavaScript of the host services, in both VMs (packaging/emscripten/host):
# the events that signal the image, then fetch and the WebSockets, which
# signal through them.
set(PHARO_WASM_HOST_SCRIPTS
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/emscripten/host/host-events.js
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/emscripten/host/web-fetch.js
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/emscripten/host/web-socket.js
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/emscripten/host/web-channel.js)
foreach(script IN LISTS PHARO_WASM_HOST_SCRIPTS)
    list(APPEND PHARO_WASM_LINK_FLAGS --pre-js ${script})
endforeach()
# libffi's closures grow the table, and call _malloc and _free from
# JavaScript; its $stackSave and friends need the stack exports, which the
# links do not add by themselves with SUPPORT_LONGJMP=wasm.
if(FEATURE_FFI)
    list(APPEND PHARO_WASM_LINK_FLAGS
        -sALLOW_TABLE_GROWTH=1
        -sEXPORTED_FUNCTIONS=_main,_malloc,_free,_emscripten_stack_get_current,__emscripten_stack_restore,__emscripten_stack_alloc)
else()
    list(APPEND PHARO_WASM_LINK_FLAGS -sEXPORTED_FUNCTIONS=_main)
endif()
# libgit2 resolves the hosts of its git:// (and, without its HTTP transport,
# http://) remotes with getaddrinfo, which aborts a memory64 runtime here:
# it calls __wrap_getaddrinfo of src/emscripten/gitSupport.c instead, which
# fails.  libgit2 is its only caller (the SocketPlugin calls none here).
if(PHARO_WASM_HAS_LIBGIT2)
    list(APPEND PHARO_WASM_LINK_FLAGS -Wl,--wrap=getaddrinfo)
endif()
# Debug: assertions in the JavaScript and the system libraries, and a checked
# stack.  The stack cookies sit at the end of the stack, at the bottom of
# memory with --stack-first, and the glue writes one at address 0 too: a read
# through a null pointer finds them rather than zeros.
if(CMAKE_BUILD_TYPE MATCHES "Debug")
    list(INSERT PHARO_WASM_LINK_FLAGS 0 -O0 -g -sASSERTIONS=2 -sSTACK_OVERFLOW_CHECK=2)
else()
    list(INSERT PHARO_WASM_LINK_FLAGS 0 -O2 -g0)
endif()

# The node command line VM: its memory, the host file system and environment,
# and node-pump.js running the slices from node's event loop.  The name
# section (--profiling-funcs) names the frames of a trap.
if(WASM_NODE_MEMORY64 STREQUAL "2")
    set(PHARO_WASM_NODE_LINK_FLAGS -sMEMORY64=2)
else()
    set(PHARO_WASM_NODE_LINK_FLAGS -m64)
endif()
list(APPEND PHARO_WASM_NODE_LINK_FLAGS
    -sENVIRONMENT=node
    -sNODERAWFS=1
    -sNODE_HOST_ENV=1
    -sEXIT_RUNTIME=1
    --profiling-funcs
    --pre-js ${CMAKE_CURRENT_SOURCE_DIR}/packaging/emscripten/node/node-pre.js
    --post-js ${CMAKE_CURRENT_SOURCE_DIR}/packaging/emscripten/node/node-pump.js)
set(PHARO_WASM_NODE_LINK_DEPENDS
    ${PHARO_WASM_HOST_SCRIPTS}
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/emscripten/node/node-pre.js
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/emscripten/node/node-pump.js)

# The web factory: its host (packaging/emscripten/web/vm-driver.js) gives the
# devices and runs the slices.  -sMEMORY64=2 wins over the -m64 of
# CMAKE_C_FLAGS, which CMake also passes to the link when it links only C
# (with the C++ plugins, SimdJSONPlugin and SimdUTFPlugin, it links C++, with
# CMAKE_CXX_FLAGS, which have no -m64).
if(WASM_WEB_MEMORY64 STREQUAL "2")
    set(PHARO_WASM_WEB_LINK_FLAGS -sMEMORY64=2)
else()
    set(PHARO_WASM_WEB_LINK_FLAGS -m64)
endif()
list(APPEND PHARO_WASM_WEB_LINK_FLAGS
    -sENVIRONMENT=web,worker,node
    -sMODULARIZE=1
    -sEXPORT_NAME=createPharoVM
    -sEXIT_RUNTIME=0
    -sEXPORTED_RUNTIME_METHODS=FS,ENV,HEAPU8,HEAP32,HEAPU32,UTF8ToString,stringToUTF8,lengthBytesUTF8)
if(WASM_LLVM_IR_NAMES)
    list(APPEND PHARO_WASM_WEB_LINK_FLAGS --profiling-funcs)
    message(STATUS "WASM_LLVM_IR_NAMES=ON: keeping WebAssembly function name section (--profiling-funcs) in pharo-web.wasm")
endif()
if(PHARO_WASM_HAS_PANGO)
    list(APPEND PHARO_WASM_WEB_LINK_FLAGS "--embed-file=${PHARO_WASM_FONTS_DIR}@/usr/share/fonts/pharo")
endif()

# WASM_TUNE=NARROW: the link folds small constants into the offsets of the
# loads and stores (nothing is at an address under 1024: the end of the stack
# is there, -Wl,--stack-first) and allocates the locals better, and
# wasm-narrow.mjs then narrows the address arithmetic to 32 bits.  Only for a
# 32-bit memory, and not in a Debug build.
set(PHARO_WASM_NARROW_TOOL ${CMAKE_CURRENT_SOURCE_DIR}/packaging/emscripten/tools/wasm-narrow.mjs)
function(pharo_wasm_tune TARGET)
    if(NOT WASM_TUNE STREQUAL "NARROW" OR CMAKE_BUILD_TYPE MATCHES "Debug")
        return()
    endif()
    set_property(TARGET ${TARGET} APPEND_STRING PROPERTY LINK_FLAGS " -sBINARYEN_EXTRA_PASSES=--low-memory-unused,--coalesce-locals-learning,--vacuum")
    set_property(TARGET ${TARGET} APPEND PROPERTY LINK_DEPENDS ${PHARO_WASM_NARROW_TOOL})
    set(wasm "$<TARGET_FILE_DIR:${TARGET}>/$<TARGET_FILE_BASE_NAME:${TARGET}>.wasm")
    add_custom_command(TARGET ${TARGET} POST_BUILD
        COMMAND "${NODE_JS_EXECUTABLE}" "${PHARO_WASM_NARROW_TOOL}" "${wasm}" "${wasm}"
        COMMENT "Narrowing the addresses of ${TARGET}.wasm" VERBATIM)
endfunction()

function(pharo_wasm_link_executable TARGET)
    target_compile_definitions(${TARGET} PRIVATE PHARO_WASM_SLICE_MS=${WASM_SLICE_MS})
    string(REPLACE ";" " " flags "${PHARO_WASM_LINK_FLAGS};${ARGN}")
    set_target_properties(${TARGET} PROPERTIES LINK_FLAGS "${flags}")
endfunction()

macro(add_required_libs_per_platform)
    target_link_libraries(${VM_LIBRARY_NAME} m)
    # sqNamedPrims.h takes the builtin tables from there
    target_compile_definitions(${VM_LIBRARY_NAME} PRIVATE [[PHARO_BUILTIN_PLUGINS_HEADER="pharoBuiltinPlugins.h"]])
    set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/emscripten/memoryEmscripten.c
        PROPERTIES COMPILE_DEFINITIONS PHARO_WASM_OLD_SPACE_BASE=${WASM_OLD_SPACE_BASE})
    pharo_wasm_link_executable(${VM_EXECUTABLE_NAME} ${PHARO_WASM_NODE_LINK_FLAGS} ${_llvmir_wasm_simd_flag})
    set_target_properties(${VM_EXECUTABLE_NAME} PROPERTIES LINK_DEPENDS "${PHARO_WASM_NODE_LINK_DEPENDS}")
    if(WASM_NODE_MEMORY64 STREQUAL "2")
        pharo_wasm_tune(${VM_EXECUTABLE_NAME})
    endif()
endmacro()

# Called once every plugin of cmake/plugins.cmake is defined
macro(add_third_party_dependencies_per_platform)
    # Plugins written for this platform, in the table format of Slang.  The
    # directory changes when one comes or goes, which configures again.
    file(GLOB PHARO_WASM_PLATFORM_PLUGINS ${CMAKE_CURRENT_SOURCE_DIR}/src/emscripten/plugins/*.c)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/emscripten/plugins)
    foreach(PHARO_WASM_PLUGIN_SOURCE IN LISTS PHARO_WASM_PLATFORM_PLUGINS)
        get_filename_component(PHARO_WASM_PLUGIN "${PHARO_WASM_PLUGIN_SOURCE}" NAME_WE)
        addLibraryWithRPATH(${PHARO_WASM_PLUGIN} ${PHARO_WASM_PLUGIN_SOURCE})
    endforeach()

    get_property(PHARO_WASM_BUILTIN_PLUGINS GLOBAL PROPERTY PHARO_WASM_BUILTIN_PLUGINS)
    string(REPLACE ";" " " PHARO_WASM_PLUGIN_NAMES "${PHARO_WASM_BUILTIN_PLUGINS}")
    message(STATUS "Builtin plugins: ${PHARO_WASM_PLUGIN_NAMES}")
    pharo_wasm_write_builtin_header(${CMAKE_CURRENT_BINARY_DIR}/build/include/pharovm/pharoBuiltinPlugins.h
        TABLES ${PHARO_WASM_BUILTIN_PLUGINS})
    target_link_libraries(${VM_EXECUTABLE_NAME} ${PHARO_WASM_BUILTIN_PLUGINS})

    add_executable(pharo-web ${VM_FRONTEND_SOURCES})
    if(LLVMIR_WASM_WEB_VERIFY_STAMPS)
        add_custom_target(llvmir_verify_web DEPENDS ${LLVMIR_WASM_WEB_VERIFY_STAMPS})
        add_dependencies(pharo-web llvmir_verify_web)
    endif()
    if(PHARO_WASM_LLVMIR_WEB_OBJ)
        # Mixed mode: link --address32 Pass 1/3 objects before libPharoVMCore.a so pharo-web uses 32-bit locals
        target_sources(pharo-web PRIVATE ${PHARO_WASM_LLVMIR_WEB_OBJ})
    endif()
    target_link_libraries(pharo-web ${VM_LIBRARY_NAME} ${PHARO_WASM_BUILTIN_PLUGINS})

    # The libraries of the FFI and their registry, one per VM: the node VM
    # also has those of the tests (NODE_ONLY)
    if(FEATURE_FFI)
        include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/ffiLibraries.cmake)
        target_link_libraries(${VM_EXECUTABLE_NAME} pharo_ffi_registry_node)
        target_link_libraries(pharo-web pharo_ffi_registry_web)
    endif()
    pharo_wasm_link_executable(pharo-web ${PHARO_WASM_WEB_LINK_FLAGS} ${_llvmir_wasm_simd_flag})
    set(PHARO_WASM_FONT_FILES "")
    if(PHARO_WASM_HAS_PANGO)
        file(GLOB PHARO_WASM_FONT_FILES "${PHARO_WASM_FONTS_DIR}/*")
    endif()
    set_target_properties(pharo-web PROPERTIES LINK_DEPENDS "${PHARO_WASM_HOST_SCRIPTS};${PHARO_WASM_FONT_FILES}")
    if(WASM_WEB_MEMORY64 STREQUAL "2")
        pharo_wasm_tune(pharo-web)
    endif()

    # pharo-web-stock: pharo-web with the generated interpreter (WASM_STOCK_INTERP)
    if(PHARO_WASM_HAS_STOCK_WEB)
        add_executable(pharo-web-stock ${VM_FRONTEND_SOURCES})
        add_library(pharo_web_stock_interpreter OBJECT ${PHARO_WASM_STOCK_VM_PRIMITIVES})
        target_compile_definitions(pharo_web_stock_interpreter PRIVATE
            $<TARGET_PROPERTY:${VM_LIBRARY_NAME},COMPILE_DEFINITIONS>)
        if(FEATURE_FFI)
            target_compile_definitions(pharo_web_stock_interpreter PRIVATE "ffi_call=emscriptenFFICall")
        endif()
        target_include_directories(pharo_web_stock_interpreter PRIVATE $<TARGET_PROPERTY:${VM_LIBRARY_NAME},INCLUDE_DIRECTORIES>)
        target_compile_options(pharo_web_stock_interpreter PRIVATE $<TARGET_PROPERTY:${VM_LIBRARY_NAME},COMPILE_OPTIONS>)
        target_sources(pharo-web-stock PRIVATE $<TARGET_OBJECTS:pharo_web_stock_interpreter>)
        target_link_libraries(pharo-web-stock ${VM_LIBRARY_NAME} ${PHARO_WASM_BUILTIN_PLUGINS})
        if(FEATURE_FFI)
            target_link_libraries(pharo-web-stock pharo_ffi_registry_web)
        endif()
        pharo_wasm_link_executable(pharo-web-stock ${PHARO_WASM_WEB_LINK_FLAGS})
        set_target_properties(pharo-web-stock PROPERTIES LINK_DEPENDS "${PHARO_WASM_HOST_SCRIPTS};${PHARO_WASM_FONT_FILES}")
        if(WASM_WEB_MEMORY64 STREQUAL "2")
            pharo_wasm_tune(pharo-web-stock)
        endif()
    endif()

    # The stock image, the image of the world (needs WASM_HOST_PHARO), then
    # node/ and web/
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/download.cmake)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/webimage.cmake)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/stage.cmake)
endmacro()

macro(configure_installables INSTALL_COMPONENT)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_CURRENT_BINARY_DIR}/build/dist")
    install(
      DIRECTORY "${WASM_STAGE_DIR}/node" "${WASM_STAGE_DIR}/web"
      DESTINATION "."
      USE_SOURCE_PERMISSIONS
      COMPONENT ${INSTALL_COMPONENT})
endmacro()
