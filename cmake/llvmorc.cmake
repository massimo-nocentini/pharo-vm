# llvmorc.cmake - Optional external LLVMOrcPlugin (in-process LLVM ORC LLJIT
#                 for Pass 3 AOT dynamic registration, opt-in via -DLLVMIR_RUNTIME_ORC=ON).
#                 Requires exact LLVM 23.1.7 on Linux and upstream LLVM >= 23 on macOS.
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

# On Linux, locate LLVM 23.1.7 CMake config first (respects LLVM_DIR /
# CMAKE_PREFIX_PATH), falling back to llvm-config for selective `--with-orc`
# prefixes that omit lib/cmake/llvm.
#
# On macOS (APPLE), skip find_package(LLVM) and always resolve via
# `llvm-config --link-static`: Homebrew's `llvm` ships both libLLVM.dylib and
# static libLLVM*.a archives, and its LLVMConfig.cmake (LLVM_LINK_LLVM_DYLIB=ON)
# maps llvm_map_components_to_libnames to the shared LLVM dylib, violating the
# sidecar's static-only / zero-Homebrew-dylib requirement.
set(_llvmorc_clang_dir)
if(LLVMIR_CLANG)
    get_filename_component(_llvmorc_clang_dir "${LLVMIR_CLANG}" DIRECTORY)
endif()

if(APPLE)
    set(LLVM_FOUND FALSE)
else()
    # If LLVMIR_LLVM_PREFIX changed since the last configure, or if a cached
    # LLVM_DIR points outside an explicit LLVMIR_LLVM_PREFIX, drop the stale cached
    # LLVM_DIR so find_package(LLVM ...) re-probes the requested prefix instead of
    # silently reusing a previously cached LLVM_DIR.
    if(DEFINED _LLVMORC_LAST_LLVM_PREFIX AND NOT _LLVMORC_LAST_LLVM_PREFIX STREQUAL "${LLVMIR_LLVM_PREFIX}")
        unset(LLVM_DIR CACHE)
    endif()
    if(LLVMIR_LLVM_PREFIX AND DEFINED LLVM_DIR AND LLVM_DIR)
        file(TO_CMAKE_PATH "${LLVMIR_LLVM_PREFIX}" _llvmorc_prefix_norm)
        file(TO_CMAKE_PATH "${LLVM_DIR}" _llvmorc_dir_norm)
        string(REGEX REPLACE "/+$" "" _llvmorc_prefix_norm "${_llvmorc_prefix_norm}")
        string(FIND "${_llvmorc_dir_norm}/" "${_llvmorc_prefix_norm}/" _llvmorc_prefix_pos)
        if(NOT _llvmorc_prefix_pos EQUAL 0)
            unset(LLVM_DIR CACHE)
        endif()
    endif()
    set(_LLVMORC_LAST_LLVM_PREFIX "${LLVMIR_LLVM_PREFIX}" CACHE INTERNAL
        "Last LLVMIR_LLVM_PREFIX used to resolve LLVM for LLVMOrcPlugin")

    set(_llvmorc_search_paths)
    set(_llvmorc_find_extra_args)
    if(LLVMIR_LLVM_PREFIX)
        list(APPEND _llvmorc_search_paths "${LLVMIR_LLVM_PREFIX}/lib/cmake/llvm")
        set(_llvmorc_find_extra_args NO_DEFAULT_PATH)
    else()
        if(_llvmorc_clang_dir)
            get_filename_component(_llvmorc_clang_prefix "${_llvmorc_clang_dir}" DIRECTORY)
            list(APPEND _llvmorc_search_paths "${_llvmorc_clang_prefix}/lib/cmake/llvm")
        endif()
        list(APPEND _llvmorc_search_paths
            "$ENV{HOME}/.local/opt/llvm/lib/cmake/llvm"
            "/opt/homebrew/opt/llvm/lib/cmake/llvm"
            "/usr/local/opt/llvm/lib/cmake/llvm"
        )
        list(REMOVE_DUPLICATES _llvmorc_search_paths)
    endif()

    find_package(LLVM 23.1.7 EXACT CONFIG QUIET
        PATHS ${_llvmorc_search_paths}
        ${_llvmorc_find_extra_args}
    )
endif()

set(_llvmorc_sys_libs)

if(LLVM_FOUND)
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

    message(STATUS "LLVMOrcPlugin: Found LLVM ${LLVM_PACKAGE_VERSION} in ${LLVM_CMAKE_DIR}")

    # Host target ONLY (never WebAssembly/AMDGPU/etc.).
    llvm_map_components_to_libnames(LLVMORC_LIBS
        core
        irreader
        asmparser
        bitreader
        passes
        orcjit
        orcdebugging
        native
    )
else()
    # Selective `--with-orc` prefixes omit lib/cmake/llvm (whose LLVMExports
    # asserts every bin/llvm-* tool and libLTO.so). Discover LLVM 23.1.7 via
    # llvm-config instead.
    set(_llvmorc_bin_hints)
    set(_llvmorc_cfg_extra_args)
    if(LLVMIR_LLVM_PREFIX)
        list(APPEND _llvmorc_bin_hints "${LLVMIR_LLVM_PREFIX}/bin")
        set(_llvmorc_cfg_extra_args NO_DEFAULT_PATH)
    else()
        if(_llvmorc_clang_dir)
            list(APPEND _llvmorc_bin_hints "${_llvmorc_clang_dir}")
        endif()
        list(APPEND _llvmorc_bin_hints
            "$ENV{HOME}/.local/opt/llvm/bin"
            "/opt/homebrew/opt/llvm/bin"
            "/usr/local/opt/llvm/bin"
        )
        list(REMOVE_DUPLICATES _llvmorc_bin_hints)
    endif()

    unset(_llvmorc_llvm_config CACHE)
    find_program(_llvmorc_llvm_config
        NAMES llvm-config
        HINTS ${_llvmorc_bin_hints}
        ${_llvmorc_cfg_extra_args}
    )
    if(NOT _llvmorc_llvm_config)
        if(APPLE)
            message(FATAL_ERROR
                "LLVMOrcPlugin: Could not find llvm-config for upstream LLVM >= 23 on macOS "
                "(LLVMOrcPlugin and llvm.st require LLVM 23+ IR/ORC APIs). "
                "Install upstream LLVM 23+ via Homebrew (`brew install llvm`) and pass -DLLVMIR_LLVM_PREFIX=\"$(brew --prefix llvm)\"."
            )
        else()
            message(FATAL_ERROR
                "LLVMOrcPlugin: Could not find LLVM 23.1.7 via LLVMConfig.cmake or llvm-config. "
                "Install LLVM 23.1.7 with `scripts/fetch-llvm.sh --with-orc --prefix <dir>` and pass -DLLVMIR_LLVM_PREFIX=<dir>."
            )
        endif()
    endif()

    execute_process(
        COMMAND "${_llvmorc_llvm_config}" --version
        OUTPUT_VARIABLE _llvmorc_cfg_version
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _llvmorc_cfg_rc
    )
    if(APPLE)
        if(NOT _llvmorc_cfg_rc EQUAL 0 OR NOT _llvmorc_cfg_version MATCHES "^([0-9]+)\\.")
            message(FATAL_ERROR
                "LLVMOrcPlugin: ${_llvmorc_llvm_config} reported version '${_llvmorc_cfg_version}' "
                "(exit ${_llvmorc_cfg_rc}); upstream LLVM >= 23.0.0 is required on macOS "
                "(LLVMOrcPlugin and llvm.st require LLVM 23+ IR/ORC APIs)."
            )
        endif()
        set(_llvmorc_cfg_major "${CMAKE_MATCH_1}")
        if(_llvmorc_cfg_major LESS 23)
            message(FATAL_ERROR
                "LLVMOrcPlugin: ${_llvmorc_llvm_config} reported version '${_llvmorc_cfg_version}'; "
                "upstream LLVM >= 23.0.0 is required on macOS "
                "(LLVMOrcPlugin and llvm.st require LLVM 23+ IR/ORC APIs)."
            )
        endif()
    else()
        if(NOT _llvmorc_cfg_rc EQUAL 0 OR NOT _llvmorc_cfg_version STREQUAL "23.1.7")
            message(FATAL_ERROR
                "LLVMOrcPlugin: ${_llvmorc_llvm_config} reported version '${_llvmorc_cfg_version}' "
                "(exit ${_llvmorc_cfg_rc}); exact LLVM 23.1.7 is required."
            )
        endif()
    endif()
    set(LLVM_PACKAGE_VERSION "${_llvmorc_cfg_version}")

    execute_process(
        COMMAND "${_llvmorc_llvm_config}" --includedir
        OUTPUT_VARIABLE LLVM_INCLUDE_DIRS
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _llvmorc_inc_rc
    )
    if(NOT _llvmorc_inc_rc EQUAL 0 OR NOT EXISTS "${LLVM_INCLUDE_DIRS}/llvm-c/Core.h")
        message(FATAL_ERROR "LLVMOrcPlugin: invalid include directory from ${_llvmorc_llvm_config}: '${LLVM_INCLUDE_DIRS}'")
    endif()

    execute_process(
        COMMAND "${_llvmorc_llvm_config}" --cppflags
        OUTPUT_VARIABLE _llvmorc_cppflags_raw
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _llvmorc_cpp_rc
    )
    if(NOT _llvmorc_cpp_rc EQUAL 0)
        message(FATAL_ERROR "LLVMOrcPlugin: ${_llvmorc_llvm_config} --cppflags failed (exit ${_llvmorc_cpp_rc})")
    endif()
    separate_arguments(_llvmorc_cppflags_list NATIVE_COMMAND "${_llvmorc_cppflags_raw}")
    set(_llvmorc_defs_list)
    foreach(_flag IN LISTS _llvmorc_cppflags_list)
        if(_flag MATCHES "^-D")
            list(APPEND _llvmorc_defs_list "${_flag}")
        endif()
    endforeach()
    string(JOIN " " LLVM_DEFINITIONS ${_llvmorc_defs_list})

    execute_process(
        COMMAND "${_llvmorc_llvm_config}" --assertion-mode
        OUTPUT_VARIABLE _llvmorc_assert_mode
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _llvmorc_assert_rc
    )
    if(_llvmorc_assert_rc EQUAL 0 AND _llvmorc_assert_mode STREQUAL "ON")
        set(LLVM_ENABLE_ASSERTIONS ON)
    else()
        set(LLVM_ENABLE_ASSERTIONS OFF)
    endif()

    execute_process(
        COMMAND "${_llvmorc_llvm_config}" --cxxflags
        OUTPUT_VARIABLE _llvmorc_cxxflags_raw
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _llvmorc_cxx_rc
    )
    if(_llvmorc_cxx_rc EQUAL 0 AND _llvmorc_cxxflags_raw MATCHES "-fno-exceptions")
        set(LLVM_ENABLE_EH OFF)
    else()
        set(LLVM_ENABLE_EH ON)
    endif()
    if(_llvmorc_cxx_rc EQUAL 0 AND _llvmorc_cxxflags_raw MATCHES "-fno-rtti")
        set(LLVM_ENABLE_RTTI OFF)
    else()
        set(LLVM_ENABLE_RTTI ON)
    endif()

    set(_llvmorc_link_mode_args)
    if(APPLE)
        set(_llvmorc_link_mode_args --link-static)
    endif()

    # Host target ONLY (never WebAssembly/AMDGPU/etc.).
    execute_process(
        COMMAND "${_llvmorc_llvm_config}" ${_llvmorc_link_mode_args} --libfiles
            core irreader asmparser bitreader passes orcjit orcdebugging native
        OUTPUT_VARIABLE _llvmorc_libfiles_raw
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _llvmorc_libs_rc
    )
    if(NOT _llvmorc_libs_rc EQUAL 0 OR NOT _llvmorc_libfiles_raw)
        message(FATAL_ERROR "LLVMOrcPlugin: ${_llvmorc_llvm_config} ${_llvmorc_link_mode_args} --libfiles failed (exit ${_llvmorc_libs_rc})")
    endif()
    separate_arguments(LLVMORC_LIBS NATIVE_COMMAND "${_llvmorc_libfiles_raw}")
    foreach(_lib IN LISTS LLVMORC_LIBS)
        if(NOT EXISTS "${_lib}")
            message(FATAL_ERROR "LLVMOrcPlugin: required static LLVM library not found: ${_lib}")
        endif()
        if(APPLE AND _lib MATCHES "\\.dylib$")
            message(FATAL_ERROR "LLVMOrcPlugin: refusing dynamic LLVM library on macOS: ${_lib} (static archives required)")
        endif()
    endforeach()

    execute_process(
        COMMAND "${_llvmorc_llvm_config}" ${_llvmorc_link_mode_args} --system-libs
        OUTPUT_VARIABLE _llvmorc_syslibs_raw
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _llvmorc_sys_rc
    )
    if(NOT _llvmorc_sys_rc EQUAL 0)
        message(FATAL_ERROR "LLVMOrcPlugin: ${_llvmorc_llvm_config} ${_llvmorc_link_mode_args} --system-libs failed (exit ${_llvmorc_sys_rc})")
    endif()
    separate_arguments(_llvmorc_syslibs_raw_list NATIVE_COMMAND "${_llvmorc_syslibs_raw}")
    foreach(_syslib IN LISTS _llvmorc_syslibs_raw_list)
        if(_syslib MATCHES "(^|/)libzstd(\\.[0-9]+)*\\.(a|so|dylib|tbd)$"
           OR _syslib MATCHES "(^|/)libzstd\\.(a|so|dylib)"
           OR _syslib STREQUAL "-lzstd")
            if(TARGET pharo_zstd)
                list(APPEND _llvmorc_sys_libs pharo_zstd)
            elseif(APPLE)
                message(FATAL_ERROR
                    "LLVMOrcPlugin: macOS requires static hidden pharo_zstd (enable -DFEATURE_PLUGIN_ZSTD=ON) "
                    "instead of '${_syslib}' to avoid Homebrew dylib dependencies"
                )
            elseif(TARGET zstd::libzstd_shared)
                list(APPEND _llvmorc_sys_libs zstd::libzstd_shared)
            else()
                find_library(_llvmorc_zstd_lib NAMES zstd libzstd.so.1)
                if(_llvmorc_zstd_lib)
                    list(APPEND _llvmorc_sys_libs "${_llvmorc_zstd_lib}")
                else()
                    message(WARNING "LLVMOrcPlugin: llvm-config requires zstd (${_syslib}) but no zstd library was found; linking may fail")
                endif()
            endif()
        elseif(_syslib STREQUAL "-lz"
               OR _syslib MATCHES "(^|/)libz(\\.[0-9]+)*\\.(a|so|dylib|tbd)$"
               OR _syslib MATCHES "(^|/)libz\\.(a|so|dylib)")
            if(TARGET pharo_zlib)
                list(APPEND _llvmorc_sys_libs pharo_zlib)
            elseif(APPLE)
                # Always resolve against the macOS SDK (/usr/lib/libz.1.dylib), never Homebrew.
                list(APPEND _llvmorc_sys_libs z)
            else()
                find_library(_llvmorc_z_lib NAMES z libz.so.1)
                if(_llvmorc_z_lib)
                    list(APPEND _llvmorc_sys_libs "${_llvmorc_z_lib}")
                else()
                    list(APPEND _llvmorc_sys_libs z)
                endif()
            endif()
        elseif(_syslib STREQUAL "-lxml2"
               OR _syslib MATCHES "(^|/)libxml2(\\.[0-9]+)*\\.(a|so|dylib|tbd)$"
               OR _syslib MATCHES "(^|/)libxml2\\.(a|so|dylib)")
            # core/irreader/asmparser/bitreader/passes/orcjit/orcdebugging/native do not
            # pull in LLVMWindowsManifest, so libxml2 is unused. Omit it on macOS (not in
            # the sidecar otool -L allowlist); on Linux keep optional linkage (--as-needed drops it).
            if(NOT APPLE)
                find_library(_llvmorc_xml2_lib NAMES xml2 libxml2.so.2)
                if(_llvmorc_xml2_lib)
                    list(APPEND _llvmorc_sys_libs "${_llvmorc_xml2_lib}")
                endif()
            endif()
        elseif(APPLE AND (
               _syslib MATCHES "^-l(curses|ncurses|tinfo|edit|ffi|z3)$"
               OR _syslib MATCHES "(^|/)lib(curses|ncurses|tinfo|edit|ffi|z3)(\\.[0-9]+)*\\.(a|so|dylib|tbd)$"))
            # Unused by core/irreader/asmparser/bitreader/passes/orcjit/orcdebugging/native;
            # omit on macOS to keep otool -L strictly within the system allowlist.
            # (Homebrew's LLVM has Z3 for Clang's analyzer: only Z3Solver.cpp.o of
            # libLLVMSupport.a calls it, which nothing here needs.  Were that to
            # change, the link would fail.)
        elseif(_syslib MATCHES "^-l(.+)$")
            list(APPEND _llvmorc_sys_libs "${CMAKE_MATCH_1}")
        elseif(EXISTS "${_syslib}")
            if(APPLE AND _syslib MATCHES "\\.dylib$" AND NOT _syslib MATCHES "^/usr/lib/")
                message(FATAL_ERROR
                    "LLVMOrcPlugin: refusing non-system macOS dynamic library from llvm-config --system-libs: ${_syslib}"
                )
            endif()
            list(APPEND _llvmorc_sys_libs "${_syslib}")
        endif()
    endforeach()

    message(STATUS "LLVMOrcPlugin: Found LLVM ${LLVM_PACKAGE_VERSION} via llvm-config (${_llvmorc_llvm_config})")
endif()

if(NOT LLVM_ENABLE_EH)
    message(WARNING "LLVMOrcPlugin: linked LLVM was built without C++ EH (LLVM_ENABLE_EH=OFF); fatal-error poisoning will disable the plugin if an LLVM fatal error occurs")
endif()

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
    -fvisibility=hidden
    -fvisibility-inlines-hidden
    -ffunction-sections
    -fdata-sections
)
if(NOT LLVM_ENABLE_RTTI)
    target_compile_options(LLVMOrcPlugin PRIVATE -fno-rtti)
endif()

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

target_link_libraries(LLVMOrcPlugin PRIVATE ${LLVMORC_LIBS} ${_llvmorc_sys_libs})

if(APPLE)
    set(_llvmorc_exports "${CMAKE_CURRENT_SOURCE_DIR}/plugins/LLVMOrcPlugin/llvmorc.exports")
    set_target_properties(LLVMOrcPlugin PROPERTIES MACOSX_RPATH ON)
    target_link_options(LLVMOrcPlugin PRIVATE
        "-Wl,-exported_symbols_list,${_llvmorc_exports}"
        -Wl,-dead_strip
        -Wl,-dead_strip_dylibs
    )
    set_property(TARGET LLVMOrcPlugin APPEND PROPERTY LINK_DEPENDS "${_llvmorc_exports}")
elseif(UNIX)
    set(_llvmorc_map "${CMAKE_CURRENT_SOURCE_DIR}/plugins/LLVMOrcPlugin/llvmorc.map")
    target_link_libraries(LLVMOrcPlugin PRIVATE dl pthread m)
    target_link_options(LLVMOrcPlugin PRIVATE
        -static-libstdc++
        -static-libgcc
        -Wl,--as-needed
        -Wl,--exclude-libs,ALL
        "-Wl,--version-script,${_llvmorc_map}"
        -Wl,--gc-sections
        -Wl,-Bsymbolic
    )
    set_property(TARGET LLVMOrcPlugin APPEND PROPERTY LINK_DEPENDS "${_llvmorc_map}")
endif()
