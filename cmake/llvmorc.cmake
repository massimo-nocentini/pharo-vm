# llvmorc.cmake - Optional external LLVMOrcPlugin (in-process LLVM 23.1.7 ORC LLJIT
#                 for Pass 3 AOT dynamic registration, opt-in via -DLLVMIR_RUNTIME_ORC=ON).
#
# Built strictly as an isolated external shared plugin (libLLVMOrcPlugin.so / .dylib)
# with hidden LLVM symbols and zero link-time dependency on libPharoVMCore or pharo.

if(NOT LLVMIR_RUNTIME_ORC)
    return()
endif()

if(EMSCRIPTEN)
    message(FATAL_ERROR "LLVMIR_RUNTIME_ORC=ON is not supported on Emscripten")
endif()

if(NOT LLVM_IR_AOT)
    message(FATAL_ERROR "LLVMIR_RUNTIME_ORC=ON requires LLVM_IR_AOT=ON (Pass 3 AOT runtime registry)")
endif()

if(NOT SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "LLVMIR_RUNTIME_ORC=ON requires a 64-bit target (got SIZEOF_VOID_P=${SIZEOF_VOID_P})")
endif()

# Locate LLVM 23.1.7 CMake config (respects LLVM_DIR / CMAKE_PREFIX_PATH first).
set(_llvmorc_search_paths)
if(LLVMIR_LLVM_PREFIX)
    list(APPEND _llvmorc_search_paths "${LLVMIR_LLVM_PREFIX}/lib/cmake/llvm")
endif()
if(LLVMIR_CLANG)
    get_filename_component(_llvmorc_clang_dir "${LLVMIR_CLANG}" DIRECTORY)
    get_filename_component(_llvmorc_clang_prefix "${_llvmorc_clang_dir}" DIRECTORY)
    list(APPEND _llvmorc_search_paths "${_llvmorc_clang_prefix}/lib/cmake/llvm")
endif()
list(APPEND _llvmorc_search_paths
    "$ENV{HOME}/.local/opt/llvm/lib/cmake/llvm"
    "/opt/homebrew/opt/llvm/lib/cmake/llvm"
    "/usr/local/opt/llvm/lib/cmake/llvm"
)
list(REMOVE_DUPLICATES _llvmorc_search_paths)

find_package(LLVM 23.1.7 EXACT CONFIG REQUIRED
    PATHS ${_llvmorc_search_paths}
)

# Prebuilt LLVM 23.1.7 tarballs record zstd::libzstd_static on LLVMSupport,
# which may be absent on hosts without libzstd-dev (libzstd.a). Satisfy it
# cleanly from pharo_zstd (built by cmake/zstd.cmake with hidden visibility
# and PIC), zstd::libzstd_shared, or the host's runtime libzstd.
if(LLVM_ENABLE_ZSTD AND NOT TARGET zstd::libzstd_static)
    if(TARGET pharo_zstd)
        add_library(zstd::libzstd_static INTERFACE IMPORTED)
        target_link_libraries(zstd::libzstd_static INTERFACE pharo_zstd)
    elseif(TARGET zstd::libzstd_shared)
        add_library(zstd::libzstd_static INTERFACE IMPORTED)
        target_link_libraries(zstd::libzstd_static INTERFACE zstd::libzstd_shared)
    else()
        find_library(_llvmorc_zstd_lib NAMES zstd libzstd.so.1)
        if(_llvmorc_zstd_lib)
            add_library(zstd::libzstd_static UNKNOWN IMPORTED)
            set_target_properties(zstd::libzstd_static PROPERTIES
                IMPORTED_LOCATION "${_llvmorc_zstd_lib}"
            )
        else()
            message(WARNING "LLVMOrcPlugin: LLVM_ENABLE_ZSTD is ON but no zstd library was found; linking may fail")
        endif()
    endif()
endif()

if(NOT LLVM_ENABLE_EH)
    message(WARNING "LLVMOrcPlugin: linked LLVM was built without C++ EH (LLVM_ENABLE_EH=OFF); fatal-error poisoning will disable the plugin if an LLVM fatal error occurs")
endif()

message(STATUS "LLVMOrcPlugin: Found LLVM ${LLVM_PACKAGE_VERSION} in ${LLVM_CMAKE_DIR}")

# Host target ONLY (never WebAssembly/AMDGPU/etc.).
llvm_map_components_to_libnames(LLVMORC_LIBS
    core
    irreader
    asmparser
    bitreader
    passes
    orcjit
    native
)

# Build one standalone external shared plugin in ${LIBRARY_OUTPUT_DIRECTORY}.
# Neither pharo nor libPharoVMCore ever links LLVMOrcPlugin or any LLVM library.
addIndependentLibraryWithRPATH(LLVMOrcPlugin
    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/LLVMOrcPlugin/LLVMOrcPlugin.cpp
)

if(TARGET generate-sources)
    add_dependencies(LLVMOrcPlugin generate-sources)
endif()
if(TARGET ${VM_EXECUTABLE_NAME})
    add_dependencies(${VM_EXECUTABLE_NAME} LLVMOrcPlugin)
endif()

target_include_directories(LLVMOrcPlugin
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/include/pharovm
        ${CMAKE_CURRENT_BINARY_DIR}/build/include/pharovm
        ${PHARO_CURRENT_GENERATED}/vm/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/llvmir/include
)
if(OSX)
    target_include_directories(LLVMOrcPlugin PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include/pharovm/osx
        ${CMAKE_CURRENT_SOURCE_DIR}/include/pharovm/unix
    )
elseif(UNIX)
    target_include_directories(LLVMOrcPlugin PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include/pharovm/unix
    )
endif()
target_include_directories(LLVMOrcPlugin SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})

separate_arguments(_llvmorc_llvm_defs NATIVE_COMMAND "${LLVM_DEFINITIONS}")
# Pass include/pharovm/common via -iquote (not -I) so Pharo's common/assert.h
# never shadows system <assert.h> inside LLVM headers when LLVM_ENABLE_ASSERTIONS=ON.
target_compile_options(LLVMOrcPlugin PRIVATE
    -iquote "${CMAKE_CURRENT_SOURCE_DIR}/include/pharovm/common"
    ${_llvmorc_llvm_defs}
    -fexceptions
    -fno-rtti
    -fvisibility=hidden
    -fvisibility-inlines-hidden
    -ffunction-sections
    -fdata-sections
)

target_compile_definitions(LLVMOrcPlugin PRIVATE
    LLVMORC_LLVM_VERSION="${LLVM_PACKAGE_VERSION}"
)
# Match the linked LLVM static libraries' assertion ABI instead of forcing
# NDEBUG unconditionally (which causes ABI mismatches when LLVM is built with
# LLVM_ENABLE_ASSERTIONS=ON).
if(NOT LLVM_ENABLE_ASSERTIONS)
    target_compile_definitions(LLVMOrcPlugin PRIVATE NDEBUG)
endif()

set_target_properties(LLVMOrcPlugin PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

target_link_libraries(LLVMOrcPlugin PRIVATE ${LLVMORC_LIBS})

if(APPLE)
    set(_llvmorc_exports "${CMAKE_CURRENT_SOURCE_DIR}/plugins/LLVMOrcPlugin/llvmorc.exports")
    target_link_options(LLVMOrcPlugin PRIVATE
        "-Wl,-exported_symbols_list,${_llvmorc_exports}"
        -Wl,-dead_strip
    )
    set_property(TARGET LLVMOrcPlugin APPEND PROPERTY LINK_DEPENDS "${_llvmorc_exports}")
elseif(UNIX)
    set(_llvmorc_map "${CMAKE_CURRENT_SOURCE_DIR}/plugins/LLVMOrcPlugin/llvmorc.map")
    target_link_libraries(LLVMOrcPlugin PRIVATE dl pthread m)
    target_link_options(LLVMOrcPlugin PRIVATE
        -static-libstdc++
        -static-libgcc
        -Wl,--exclude-libs,ALL
        "-Wl,--version-script,${_llvmorc_map}"
        -Wl,--gc-sections
        -Wl,-Bsymbolic
    )
    set_property(TARGET LLVMOrcPlugin APPEND PROPERTY LINK_DEPENDS "${_llvmorc_map}")
endif()
