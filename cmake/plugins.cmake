include(cmake/plugins.macros.cmake)

add_vm_plugin(FilePlugin TRUE TRUE)
if(OSX)
    target_link_libraries(FilePlugin PRIVATE "-framework CoreFoundation")
endif()
if(WIN)
    target_compile_definitions(FilePlugin PRIVATE "-DWIN32_FILE_SUPPORT")
endif()

add_vm_plugin(NewFilePlugin TRUE TRUE)


add_vm_plugin(FileAttributesPlugin FALSE TRUE)
target_link_libraries(FileAttributesPlugin PRIVATE FilePlugin)


# UUIDPlugin

if(FEATURE_PLUGIN_UUID AND NOT OPENBSD)
    message(STATUS "Adding plugin: UUIDPlugin")

    file(GLOB UUIDPlugin_SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/UUIDPlugin/common/*.c
    )

    addLibraryWithRPATH(UUIDPlugin ${UUIDPlugin_SOURCES})
    if(WIN)
        target_link_libraries(UUIDPlugin PRIVATE "-lole32")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD" OR EMSCRIPTEN)
        # FreeBSD provides uuidgen(2) in libc, and Emscripten uuid_generate in
        # its JavaScript library: no separate libuuid is needed.
    elseif(UNIX AND NOT OSX)
       #find_path(LIB_UUID_INCLUDE_DIR uuid.h PATH_SUFFIXES uuid)
        find_library(LIB_UUID_LIBRARY uuid)
        message(STATUS "Using uuid library:" ${LIB_UUID_LIBRARY})
        target_link_libraries(UUIDPlugin PRIVATE ${LIB_UUID_LIBRARY})
    endif()
endif()

# Socket Plugin
if (${FEATURE_NETWORK})
    add_vm_plugin(SocketPlugin FALSE FALSE)
  if(WIN)
    target_link_libraries(SocketPlugin PRIVATE "-lws2_32")
  elseif(NOT EMSCRIPTEN)
    # The resolver's lookup threads (ASYNC_RESOLVER in SocketPluginImpl.c):
    # link pthreads explicitly rather than through the VM, which a glibc
    # before 2.34 does not export them from
    find_package(Threads REQUIRED)
    target_link_libraries(SocketPlugin PRIVATE Threads::Threads)
  endif()
endif()

# The Emscripten VM has no SurfacePlugin: what blits through its manual
# surfaces is OSWindow-SDL2, and the Emscripten VM has no SDL2 (its world
# goes through OSWebDriver, and Athens draws through the AthensCairoSurface
# extension of OSWindow-Web, which needs no SurfacePlugin); the Athens of a
# stock image fails cleanly without it, as lane 65 checks.  (Its
# sqManualSurface.c, which calls the surface functions of SurfacePlugin.c
# directly, would not do as a builtin plugin of Emscripten, where those are
# static and WebAssembly checks the type of an indirect call)
if(NOT EMSCRIPTEN)
    add_vm_plugin(SurfacePlugin TRUE FALSE)
endif()
add_vm_plugin(FloatArrayPlugin TRUE FALSE)
add_vm_plugin(LargeIntegers FALSE FALSE)
add_vm_plugin(JPEGReaderPlugin FALSE FALSE)
add_vm_plugin(JPEGReadWriter2Plugin FALSE FALSE)
add_vm_plugin(MiscPrimitivePlugin FALSE FALSE)
add_vm_plugin(DSAPrims FALSE FALSE)
add_vm_plugin(BitBltPlugin FALSE FALSE)
add_vm_plugin(B2DPlugin FALSE FALSE)

# Matrix2x3Plugin and BMPReadWriterPlugin: the primitives of
# MatrixTransform2x3 (the transforms of Morphic's canvases, balloon drawing
# and rotated morphs: localPointToGlobal:, globalPointToLocal:, their
# rectangle forms, composedWithLocal:into:, isIdentity, isPureTranslation)
# and of BMPReadWriter's 24-bit lines, which the stock image calls and runs
# in Smalltalk without them.  Their C is translated from
# smalltalksrc/VMMaker by scripts/plugins/regen.sh; it computes in doubles,
# in the order of the Smalltalk code, and rounds as Float>>#rounded, so that
# the answers are those of that code.  ON on Emscripten, whose interpreter
# has no JIT to make that code fast; OFF elsewhere, where they are not
# built by the release and have not been tested (docs/WebAssembly.md).
if(EMSCRIPTEN)
    set(pharo_classic_plugins_default ON)
else()
    set(pharo_classic_plugins_default OFF)
endif()
option(FEATURE_PLUGIN_MATRIX2X3 "Build the Matrix2x3Plugin (MatrixTransform2x3)" ${pharo_classic_plugins_default})
option(FEATURE_PLUGIN_BMPREADWRITER "Build the BMPReadWriterPlugin (24-bit lines of BMPReadWriter)" ${pharo_classic_plugins_default})
if(FEATURE_PLUGIN_MATRIX2X3)
    add_vm_plugin(Matrix2x3Plugin FALSE FALSE)          # globs src/common/*.c; a builtin STATIC lib on Emscripten
    # the arithmetic must stay that of the Smalltalk code: no fused multiply-add
    target_compile_options(Matrix2x3Plugin PRIVATE -ffp-contract=off)
    if(UNIX AND NOT EMSCRIPTEN)
        target_link_libraries(Matrix2x3Plugin PRIVATE m)    # round
    endif()
endif()
if(FEATURE_PLUGIN_BMPREADWRITER)
    add_vm_plugin(BMPReadWriterPlugin FALSE FALSE)      # globs src/common/*.c; a builtin STATIC lib on Emscripten
endif()

# ZipPlugin (VMMaker's InflatePlugin and DeflatePlugin): inflate and deflate
# of FastInflateStream and ZipWriteStream, the block encoder of ZipEncoder
# and the CRC-32 and Adler-32 of CRC and Adler32: gzip, zlib, zip archives,
# mcz files and PNG images.  Pharo 12 to 14 call it from the stock image;
# Pharo 15 took its pragmas out, which the methods of
# VM-Plugins-Primitives-Overrides put back.  The C is translated from
# smalltalksrc/VMMaker by scripts/plugins/regen.sh.  It reads only inside its
# objects whatever the data (inflate reads HTTP bodies and zip files), and
# fails where the Smalltalk code would not answer the same, which then runs
# instead.  ON everywhere: a builtin on Emscripten (docs/WebAssembly.md),
# natively an external plugin, libZipPlugin in the zip, without which gzip
# runs in Smalltalk (the 46.8 MB .sources of Pharo 15 on Linux x86_64: gzip
# 19.6 s, gunzip 2.8 s; with the plugin 2.0 s and 1.5 s).
option(FEATURE_PLUGIN_ZIP "Build the ZipPlugin (inflate, deflate, CRC-32 and Adler-32 of the Compression package)" ON)
if(FEATURE_PLUGIN_ZIP)
    add_vm_plugin(ZipPlugin FALSE FALSE)                # globs src/common/*.c; a builtin STATIC lib on Emscripten
endif()

# MD5Plugin: the block transform of MD5 (plugins/MD5Plugin, written for this
# tree; the C of 2019 was taken out in 7c96a0c4b, "The MD5 plugin only works
# in 32-bits").  OFF everywhere: with it, MD5 class>>#new answers an MD5
# instead of an MD5NonPrimitive, and the MD5 of Pharo 15 keeps its state in
# a literal ByteArray (MD5>>#initialize), read-only and shared by every
# instance, which the plugin refuses to change: MD5 hashMessage: then fails
# (instead of changing the literal, which would make every later hash
# wrong).  Turn it on only for an image whose MD5>>#initialize copies its
# literal (docs/WebAssembly.md).
option(FEATURE_PLUGIN_MD5 "Build the MD5Plugin (needs an image whose MD5>>#initialize copies its literal state)" OFF)
if(FEATURE_PLUGIN_MD5)
    add_vm_plugin(MD5Plugin FALSE FALSE)                # globs src/common/*.c; a builtin STATIC lib on Emscripten
endif()

add_vm_plugin(LocalePlugin FALSE TRUE)
if(OSX)
	target_link_libraries(LocalePlugin PRIVATE "-framework CoreFoundation")
endif()

if(FEATURE_PLUGIN_SSL)
    add_vm_plugin(SqueakSSL FALSE FALSE)
    if(OSX)
        target_link_libraries(SqueakSSL PRIVATE "-framework CoreFoundation")
        target_link_libraries(SqueakSSL PRIVATE "-framework Security")
    elseif(WIN)
        target_link_libraries(SqueakSSL PRIVATE crypt32 secur32)
    else()
        # The system's OpenSSL (libssl-dev): the plugin NEEDs the libssl.so.3
        # and libcrypto.so.3 of the user's distribution, with its CA store and
        # crypto policy.  The bundle ships no OpenSSL for it (it used to ship
        # an OpenSSL 1.0.2q, EOL since 2019, that nothing linked)
        find_package(OpenSSL REQUIRED)
        target_link_libraries(SqueakSSL PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    endif()
endif()

# SimdJSONPlugin: JSON reading with simdjson 5.0.5 (C++17), the plugin of
# the package SimdJSON (the submodule plugins/SimdJSONPlugin/simdjson.st).
# Declared here, with the plugin, rather than next to FEATURE_PLUGIN_UUID in
# CMakeLists.txt.  ON everywhere; verified on Linux and Emscripten only:
# macOS (a .dylib with the libc++ of the system) and Windows (MSYS2, whose
# C++ runtime DLLs the install step of cmake/Windows.cmake bundles) have
# never built it
option(FEATURE_PLUGIN_SIMDJSON "Build the SimdJSONPlugin (simdjson JSON reader, C++17)" ON)
if(FEATURE_PLUGIN_SIMDJSON)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/simdjson.cmake)
    add_vm_plugin(SimdJSONPlugin FALSE FALSE)            # globs src/common/*.c; a builtin STATIC lib on Emscripten
    target_sources(SimdJSONPlugin PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/SimdJSONPlugin/src/cxx/sjEngine.cpp)
    target_link_libraries(SimdJSONPlugin PRIVATE pharo_simdjson)
    # primitiveInfo answers this version (SimdJSONPlugin.c has no simdjson.h)
    target_compile_definitions(SimdJSONPlugin PRIVATE SJ_SIMDJSON_VERSION="${PHARO_SIMDJSON_VERSION}")
    target_compile_options(SimdJSONPlugin PRIVATE -O3 -g0)
    foreach(option IN LISTS PHARO_SIMDJSON_CXX_OPTIONS)
        target_compile_options(SimdJSONPlugin PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${option}>)
    endforeach()
    set_target_properties(SimdJSONPlugin PROPERTIES
        CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

    # libSimdJSONFFI: optional FFI companion for a VM without the plugin
    # (the package SimdJSON-FFI). OFF by default: VMs compile and ship only
    # SimdJSONPlugin unless -DFEATURE_SIMDJSON_FFI=ON is requested.
    if(NOT EMSCRIPTEN)
        option(FEATURE_SIMDJSON_FFI "Build libSimdJSONFFI, simdjson for the FFI of the package SimdJSON-FFI" OFF)
    endif()
    if(FEATURE_SIMDJSON_FFI AND NOT EMSCRIPTEN)
        set(sj_dir ${CMAKE_CURRENT_SOURCE_DIR}/plugins/SimdJSONPlugin)
        addIndependentLibraryWithRPATH(SimdJSONFFI
            ${sj_dir}/src/ffi/sjFFI.c
            ${sj_dir}/src/common/sjText.c
            ${sj_dir}/src/cxx/sjEngine.cpp)
        add_dependencies(${VM_EXECUTABLE_NAME} SimdJSONFFI)
        target_include_directories(SimdJSONFFI PRIVATE ${sj_dir}/include/common ${sj_dir}/include/ffi)
        target_link_libraries(SimdJSONFFI PRIVATE pharo_simdjson)
        target_compile_definitions(SimdJSONFFI PRIVATE SJ_SIMDJSON_VERSION="${PHARO_SIMDJSON_VERSION}")
        target_compile_options(SimdJSONFFI PRIVATE -O3 -g0)
        foreach(option IN LISTS PHARO_SIMDJSON_CXX_OPTIONS)
            target_compile_options(SimdJSONFFI PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${option}>)
        endforeach()
        set_target_properties(SimdJSONFFI PROPERTIES
            CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
            C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    endif()
endif()

# SimdUTFPlugin: transcoding between UTF-8, UTF-16LE/BE, Latin-1 and UTF-32,
# validation and base64 with simdutf 9.4.0 (C++17), the plugin of the package
# SimdUTF (the submodule plugins/SimdUTFPlugin/simdutf.st); docs/SimdUTF.md.
# ON on every 64-bit target, OFF on 32-bit ones (Linux armv7l,
# cmake/vmmaker.cmake), where turning it on is refused: the status word that
# its primitives answer needs the 61-bit SmallIntegers of a 64-bit VM.
# simdutf has never run upstream on Windows arm64 (MinGW clang) nor on macOS
# x86_64: the CI steps of those jobs are its first test there
if(SIZEOF_VOID_P EQUAL 8)
    set(pharo_simdutf_default ON)
else()
    set(pharo_simdutf_default OFF)
endif()
option(FEATURE_PLUGIN_SIMDUTF "Build the SimdUTFPlugin (simdutf transcoding and base64, C++17)" ${pharo_simdutf_default})
if(FEATURE_PLUGIN_SIMDUTF AND NOT SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "FEATURE_PLUGIN_SIMDUTF needs a 64-bit VM (void* is ${SIZEOF_VOID_P} bytes)")
endif()
if(FEATURE_PLUGIN_SIMDUTF)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/simdutf.cmake)
    set(su_dir ${CMAKE_CURRENT_SOURCE_DIR}/plugins/SimdUTFPlugin)
    # pharo_su_engine: the engine (suEngine.cpp, the only file that includes
    # simdutf.h) as a static library of its own, which the SimdUTFPlugin,
    # libSimdUTFFFI and the CairoPlugin (the UTF-8 of its text primitive)
    # link: on Emscripten, whose plugins are static libraries of one module,
    # there is then one copy of it; natively each shared library gets a
    # private copy, hidden (no su_ nor simdutf symbol is exported)
    add_library(pharo_su_engine STATIC ${su_dir}/src/cxx/suEngine.cpp)
    target_include_directories(pharo_su_engine PUBLIC ${su_dir}/include/common)
    target_link_libraries(pharo_su_engine PUBLIC pharo_simdutf)
    # (no version definition: the engine answers SIMDUTF_VERSION of simdutf.h)
    target_compile_options(pharo_su_engine PRIVATE ${PHARO_SIMDUTF_CXX_OPTIONS})
    set_target_properties(pharo_su_engine PROPERTIES
        ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/deps
        CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    if(NOT EMSCRIPTEN)
        set_target_properties(pharo_su_engine PROPERTIES POSITION_INDEPENDENT_CODE ON)
    endif()

    add_vm_plugin(SimdUTFPlugin FALSE FALSE)            # globs src/common/*.c; a builtin STATIC lib on Emscripten
    target_link_libraries(SimdUTFPlugin PRIVATE pharo_su_engine)
    target_compile_options(SimdUTFPlugin PRIVATE -O3 -g0)
    # (C keeps the default visibility: the VM looks up the entry points; the
    # engine is C++, so the plugin is linked as C++)

    # libSimdUTFFFI: optional FFI companion for a VM without the plugin
    # (the package SimdUTF-FFI). OFF by default: VMs compile and ship only
    # SimdUTFPlugin unless -DFEATURE_SIMDUTF_FFI=ON is requested.
    if(NOT EMSCRIPTEN)
        option(FEATURE_SIMDUTF_FFI "Build libSimdUTFFFI, simdutf for the FFI of the package SimdUTF-FFI" OFF)
    endif()
    if(FEATURE_SIMDUTF_FFI AND NOT EMSCRIPTEN)
        addIndependentLibraryWithRPATH(SimdUTFFFI ${su_dir}/src/ffi/suFFI.c)
        add_dependencies(${VM_EXECUTABLE_NAME} SimdUTFFFI)
        target_include_directories(SimdUTFFFI PRIVATE ${su_dir}/include/common ${su_dir}/include/ffi)
        target_link_libraries(SimdUTFFFI PRIVATE pharo_su_engine)
        target_compile_options(SimdUTFFFI PRIVATE -O3 -g0)
        set_target_properties(SimdUTFFFI PROPERTIES C_VISIBILITY_PRESET hidden)
    endif()
endif()

# TimSortPlugin: stable sorts of Arrays of numbers or strings, of numeric
# buffers and of permutations by keys with timsort.c (C, the sort of
# CPython's lists), and the resumable sort by any sortBlock, whose
# comparisons the image answers, on a C stack of its own; the plugin of the
# package TimSort (the submodule plugins/TimSortPlugin/timsort.st);
# docs/TimSort.md.  ON on every 64-bit target, OFF on 32-bit ones, where
# turning it on is refused: the requests of the resumable sort are 61-bit
# SmallIntegers.  The resumable sort (src/coro) is compiled natively only:
# WebAssembly cannot switch C stacks, and its primitives report it
# unsupported there.  No HOST_PLUGIN_FLAGS entry in the GNUmakefile: the host
# tree of make wasm builds no plugin (only the VMMaker VM and image and the
# generated sources), but it configures this one, and so fetches the archive
# of timsort.c (WASM_DEPS_DIR, else GitHub) at its configure
if(SIZEOF_VOID_P EQUAL 8)
    set(pharo_timsort_default ON)
else()
    set(pharo_timsort_default OFF)
endif()
option(FEATURE_PLUGIN_TIMSORT "Build the TimSortPlugin (timsort.c stable sorts, C)" ${pharo_timsort_default})
if(FEATURE_PLUGIN_TIMSORT AND NOT SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "FEATURE_PLUGIN_TIMSORT needs a 64-bit VM (void* is ${SIZEOF_VOID_P} bytes)")
endif()
if(FEATURE_PLUGIN_TIMSORT)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/timsort.cmake)
    set(ts_dir ${CMAKE_CURRENT_SOURCE_DIR}/plugins/TimSortPlugin)
    # the engine (the one file that includes timsort.h) and, natively, the
    # resumable sort: every .c of src/coro (CONFIGURE_DEPENDS: a new one
    # configures again), each compiling only for its own targets
    set(ts_sources ${ts_dir}/src/engine/tsEngine.c)
    if(NOT EMSCRIPTEN)
        file(GLOB ts_coro_sources CONFIGURE_DEPENDS ${ts_dir}/src/coro/*.c)
        list(APPEND ts_sources ${ts_coro_sources})
    endif()
    add_vm_plugin(TimSortPlugin FALSE FALSE)            # globs src/common/*.c; a builtin STATIC lib on Emscripten
    target_sources(TimSortPlugin PRIVATE ${ts_sources})
    target_link_libraries(TimSortPlugin PRIVATE pharo_timsort)
    # primitiveInfo answers 'timsort.c <this>' (the glue has no timsort.h)
    target_compile_definitions(TimSortPlugin PRIVATE TS_TIMSORT_VERSION="${PHARO_TIMSORT_VERSION}")
    target_compile_options(TimSortPlugin PRIVATE -O3 -g0)
    # (C keeps the default visibility: the VM looks up the entry points)

    # libTimSortFFI: the same engine and resumable sort for the FFI of the
    # image (the package TimSort-FFI) on a VM without the plugin: not a
    # plugin, it has no VM header, and only its ts_ffi_* functions are
    # exported (tsFFI.h).  Natively only: the web VMs have the plugin built in
    if(NOT EMSCRIPTEN)
        option(FEATURE_TIMSORT_FFI "Build libTimSortFFI, timsort.c for the FFI of the package TimSort-FFI" ON)
    endif()
    if(FEATURE_TIMSORT_FFI AND NOT EMSCRIPTEN)
        addIndependentLibraryWithRPATH(TimSortFFI ${ts_dir}/src/ffi/tsFFI.c ${ts_sources})
        add_dependencies(${VM_EXECUTABLE_NAME} TimSortFFI)
        target_include_directories(TimSortFFI PRIVATE ${ts_dir}/include/common ${ts_dir}/include/ffi)
        target_link_libraries(TimSortFFI PRIVATE pharo_timsort)
        target_compile_definitions(TimSortFFI PRIVATE TS_TIMSORT_VERSION="${PHARO_TIMSORT_VERSION}")
        target_compile_options(TimSortFFI PRIVATE -O3 -g0)
        set_target_properties(TimSortFFI PROPERTIES C_VISIBILITY_PRESET hidden)
    endif()
endif()

# The callback kit (plugins/CallbackKit; Phase 2 SPEC 4.2): lets a plugin's
# C code ask the image in the middle of a primitive (a SQL function, a
# collation, a regex callout) by running the library call on a C stack of its
# own (the coroutine backend: the hand-written switch of x86-64 System V and
# AArch64, Fibers on Windows; none on Emscripten and 32-bit targets, where
# every operation is refused).  One static library, position-independent and
# with hidden visibility (DC-4), that each plugin using it links:
# pharo_add_callback_kit(<plugin>).  Natively every plugin gets its own copy
# of the kit's tables and stacks; on Emscripten the builtin plugins share one
# (the kit has no backend there), and each plugin keeps the kinds its
# primCallbackInfo lists in its own file (cbk_declare_kinds, cbkGlue.h).  The library goes to build/callbackkit,
# outside build/vm, which the packages copy whole.  Tests:
# plugins/CallbackKit/tests/run-c-tests.sh
set(PHARO_CALLBACK_KIT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/plugins/CallbackKit)
function(pharo_add_callback_kit TARGET)
    if(NOT TARGET PharoCallbackKit)
        set(cbk_sources ${PHARO_CALLBACK_KIT_DIR}/src/core/cbkCore.c ${PHARO_CALLBACK_KIT_DIR}/src/glue/cbkGlue.c)
        if(NOT EMSCRIPTEN)
            # every .c of src/coro, each compiling only for its own targets
            file(GLOB cbk_coro_sources CONFIGURE_DEPENDS ${PHARO_CALLBACK_KIT_DIR}/src/coro/*.c)
            list(APPEND cbk_sources ${cbk_coro_sources})
        endif()
        add_library(PharoCallbackKit STATIC ${cbk_sources})
        set_target_properties(PharoCallbackKit PROPERTIES
            POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden C_STANDARD 99
            ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/build/callbackkit)
        target_include_directories(PharoCallbackKit PUBLIC ${PHARO_CALLBACK_KIT_DIR}/include)
        target_compile_options(PharoCallbackKit PRIVATE -O2 -g0)
        # the glue includes the VM's headers
        if(BUILD_VM_CORE_STATIC AND NOT EMSCRIPTEN)
            target_include_directories(PharoCallbackKit PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/include/pharovm
                ${CMAKE_CURRENT_SOURCE_DIR}/include/pharovm/common ${CMAKE_CURRENT_SOURCE_DIR}/include/pharovm/unix
                ${CMAKE_CURRENT_BINARY_DIR}/build/include/pharovm/ ${PHARO_CURRENT_GENERATED}/vm/include)
        else()
            target_link_libraries(PharoCallbackKit PRIVATE ${VM_LIBRARY_NAME})
        endif()
        if(UNIX AND NOT EMSCRIPTEN)
            find_package(Threads REQUIRED)              # pthread_self, pthread_equal (R-K8)
            target_link_libraries(PharoCallbackKit PUBLIC Threads::Threads)
        endif()
    endif()
    target_link_libraries(${TARGET} PRIVATE PharoCallbackKit)
endfunction()

# CallbackKitTestPlugin: the test vehicle of the callback kit (SPEC 4.2,
# DC-15): bodies that call back (callN, callArgs, nest, depth, sink, wrong
# thread) and WP-D0's cost probe; the image's CallbackKit-Tests run on it.
# ON on every 64-bit target: an external plugin natively, a builtin on
# Emscripten, whose operations all fail with PrimErrUnsupported (no backend
# there), so that the wasm lanes prove the refusal.  Refused on 32-bit
# targets (its answers hold SmallIntegers above 2^30)
if(SIZEOF_VOID_P EQUAL 8)
    set(pharo_cbkit_test_default ON)
else()
    set(pharo_cbkit_test_default OFF)
endif()
option(FEATURE_PLUGIN_CALLBACKKIT_TEST "Build the CallbackKitTestPlugin (the callback kit's test vehicle)" ${pharo_cbkit_test_default})
if(FEATURE_PLUGIN_CALLBACKKIT_TEST AND NOT SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "FEATURE_PLUGIN_CALLBACKKIT_TEST needs a 64-bit VM (void* is ${SIZEOF_VOID_P} bytes)")
endif()
if(FEATURE_PLUGIN_CALLBACKKIT_TEST)
    add_vm_plugin(CallbackKitTestPlugin FALSE FALSE)    # globs src/common/*.c; a builtin STATIC lib on Emscripten
    pharo_add_callback_kit(CallbackKitTestPlugin)
    target_compile_options(CallbackKitTestPlugin PRIVATE -O2 -g0)
    set_target_properties(CallbackKitTestPlugin PROPERTIES C_STANDARD 99)
endif()

# UtilsPlugin: the fused multiply-add of Floats, the splitting of byte
# strings (strtok_r), the points of Bezier curves (de Casteljau) and Knuth's
# lagged Fibonacci generator of fractions (his rng-double.c, unchanged in
# src/knuth), ported from the UtilsPlugin of the pharo-10 branch, and
# Vigna's SplitMix64 (his splitmix64.c, unchanged in src/vigna; both files
# are included by src/engine/upEngine.c, which renames their globals); the
# printing of SmallIntegers; the shortest digits of Floats (Ryu's tables,
# unchanged in src/ryu, Apache-2.0 or Boost, and its d2d adapted to Pharo's
# ties in src/engine/upRyu.c) and the reading of decimal numbers (128-bit
# powers of ten, src/engine/upPow10.h of tools/pow10table.py); the plugin
# of the packages VM-Plugins-Primitives and -Overrides (the submodule
# plugins/UtilsPlugin/vm-plugins-primitives.st); docs/UtilsPlugin.md.  ON
# everywhere: C99 and no dependency.  -ffp-contract=off: the engine rounds
# as written, so that the Smalltalk twins of the image answer the same bits
option(FEATURE_PLUGIN_UTILS "Build the UtilsPlugin (fma, strtok_r, de Casteljau, Knuth's generator, SplitMix64, printing and reading numbers)" ON)
if(FEATURE_PLUGIN_UTILS)
    set(up_dir ${CMAKE_CURRENT_SOURCE_DIR}/plugins/UtilsPlugin)
    add_vm_plugin(UtilsPlugin FALSE FALSE)               # globs src/common/*.c; a builtin STATIC lib on Emscripten
    target_sources(UtilsPlugin PRIVATE ${up_dir}/src/engine/upEngine.c)
    target_include_directories(UtilsPlugin PRIVATE ${up_dir}/src)   # "ryu/common.h", ...
    # Ryu's licences (Apache-2.0, or Boost): next to the plugin on Linux and
    # Windows, in Contents/Resources of the bundle on macOS, as timsort's;
    # on Emscripten in wasm/THIRD-PARTY-NOTICES.txt
    # (cmake/emscripten/stage.cmake).  The files are vendored (src/ryu, ulfjack/ryu
    # at 4c0618b, their SHA256 checked by tests/run-c-tests.sh)
    if(EMSCRIPTEN)
        set_property(GLOBAL APPEND PROPERTY PHARO_WASM_NOTICES
            "ryu|4c0618b|https://github.com/ulfjack/ryu (plugins/UtilsPlugin/src/ryu, the UtilsPlugin's printing of Floats)|vendored, see plugins/UtilsPlugin/tests/run-c-tests.sh|${up_dir}/src/ryu/LICENSE-Apache2|${up_dir}/src/ryu/LICENSE-Boost")
    else()
        if(OSX)
            set(PHARO_RYU_LICENSE_DIR "${EXECUTABLE_OUTPUT_PATH}/${VM_EXECUTABLE_NAME}.app/Contents/Resources")
        else()
            set(PHARO_RYU_LICENSE_DIR "${LIBRARY_OUTPUT_DIRECTORY}")
        endif()
        configure_file(${up_dir}/src/ryu/LICENSE-Apache2 ${PHARO_RYU_LICENSE_DIR}/LICENSE.ryu-Apache2 COPYONLY)
        configure_file(${up_dir}/src/ryu/LICENSE-Boost ${PHARO_RYU_LICENSE_DIR}/LICENSE.ryu-Boost COPYONLY)
    endif()
    target_compile_options(UtilsPlugin PRIVATE -O2 -ffp-contract=off)
    if(UNIX AND NOT EMSCRIPTEN)
        target_link_libraries(UtilsPlugin PRIVATE m)    # fma
    endif()
endif()

# CMarkPlugin: Markdown parsed by cmark-gfm 0.29.0.gfm.14 (GitHub's
# CommonMark parser with its table, strikethrough, autolink, tagfilter and
# tasklist extensions, C, cmake/cmark.cmake) into a flat tape of node records
# that the image decodes into a tree, and rendered by cmark-gfm to HTML, XML,
# CommonMark, plain text, LaTeX or man; every C allocation of a call is
# tracked and limited, so that no input aborts the VM.  The plugin of the
# package CMark (the submodule plugins/CMarkPlugin/cmark-gfm.st, whose
# CMark-Roassal draws a document as one Roassal shape); docs/CMark.md.  ON on
# every 64-bit target, OFF on 32-bit ones, where turning it on is refused:
# its answers carry SmallIntegers above 2^30.  No HOST_PLUGIN_FLAGS entry in
# the GNUmakefile (as for the TimSortPlugin): the host tree of make wasm
# builds no plugin, but it configures this one, and so takes the archive of
# cmark-gfm (300 KB, WASM_DEPS_DIR, else GitHub) at its configure
if(SIZEOF_VOID_P EQUAL 8)
    set(pharo_cmark_default ON)
else()
    set(pharo_cmark_default OFF)
endif()
option(FEATURE_PLUGIN_CMARK "Build the CMarkPlugin (cmark-gfm Markdown parser, C)" ${pharo_cmark_default})
if(FEATURE_PLUGIN_CMARK AND NOT SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "FEATURE_PLUGIN_CMARK needs a 64-bit VM (void* is ${SIZEOF_VOID_P} bytes)")
endif()
if(FEATURE_PLUGIN_CMARK)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/cmark.cmake)
    set(cm_dir ${CMAKE_CURRENT_SOURCE_DIR}/plugins/CMarkPlugin)
    add_vm_plugin(CMarkPlugin FALSE FALSE)               # globs src/common/*.c; a builtin STATIC lib on Emscripten
    # the engine: the one file that includes cmark-gfm's headers, the text
    # (UTF-8, lines, indices) and the tracking allocator with its setjmp
    target_sources(CMarkPlugin PRIVATE
        ${cm_dir}/src/engine/cmEngine.c ${cm_dir}/src/engine/cmText.c ${cm_dir}/src/engine/cmTrack.c)
    # (pharo_cmark's include directories come with it: cmark-config/public,
    # src/ and extensions/ of cmark-gfm, never its private config.h)
    target_link_libraries(CMarkPlugin PRIVATE pharo_cmark)
    target_compile_options(CMarkPlugin PRIVATE -O2)
    # C99 for the engine (C_EXTENSIONS stays on: the glue includes the VM's
    # headers); the primitiveInfo version comes from cmark_version_string(),
    # and CM_TESTING is for the C tests only.  (C keeps the default
    # visibility: the VM looks up the entry points; the engine's functions
    # are hidden by CM_API, include/common/cmEngine.h)
    set_target_properties(CMarkPlugin PROPERTIES C_STANDARD 99)
endif()

# SimdCSVPlugin: CSV indexed as simdcsv does (the positions of the separators
# and of the line ends, outside of quotes, 64 bytes at a time) into a word
# array of the image, and rows built from such an index.  The AVX2 and NEON
# kernels are simdcsv's (Geoff Langdale, cmake/simdcsv.cmake), chosen at run
# time among them, SSE2 and a portable one, the only one on Emscripten; the
# plugin of the package SimdCSV (github.com/massimo-nocentini/simdcsv.st);
# docs/SimdCSV.md.  ON on every 64-bit target, OFF on 32-bit ones, where
# turning it on is refused: its answers carry SmallIntegers above 2^30.  No
# HOST_PLUGIN_FLAGS entry in the GNUmakefile (as for the TimSortPlugin): the
# host tree of make wasm builds no plugin, but it configures this one, and so
# takes the archive of simdcsv (340 KB, WASM_DEPS_DIR, else GitHub) at its
# configure; the Emscripten tree takes none
if(SIZEOF_VOID_P EQUAL 8)
    set(pharo_simdcsv_default ON)
else()
    set(pharo_simdcsv_default OFF)
endif()
option(FEATURE_PLUGIN_SIMDCSV "Build the SimdCSVPlugin (simdcsv CSV indexing and row building, C++17)" ${pharo_simdcsv_default})
if(FEATURE_PLUGIN_SIMDCSV AND NOT SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "FEATURE_PLUGIN_SIMDCSV needs a 64-bit VM (void* is ${SIZEOF_VOID_P} bytes)")
endif()
if(FEATURE_PLUGIN_SIMDCSV)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/simdcsv.cmake)
    add_vm_plugin(SimdCSVPlugin FALSE FALSE)            # globs src/common/*.c; a builtin STATIC lib on Emscripten
    # The engine by its file and not by its target: CMake links a library that
    # depends on a C++ target with the C++ driver (even with LINKER_LANGUAGE
    # C, its implicit libraries), and the plugin would need libstdc++ and
    # libm; the engine uses neither.  The file is relinked when the engine
    # changes, and on Emscripten it follows the static plugin into the links
    # of the VM, which this plugin does not make C++.
    target_link_libraries(SimdCSVPlugin PRIVATE $<TARGET_FILE:pharo_sc_engine>)
    add_dependencies(SimdCSVPlugin pharo_sc_engine)
    # primitiveInfo answers it (the glue includes nothing of simdcsv)
    target_compile_definitions(SimdCSVPlugin PRIVATE PHARO_SIMDCSV_VERSION="${PHARO_SIMDCSV_VERSION}")
    target_compile_options(SimdCSVPlugin PRIVATE -O2)
    # C99 (C_EXTENSIONS stays on: the glue includes the VM's headers).  (C
    # keeps the default visibility: the VM looks up the entry points; the
    # engine's functions are hidden by SC_API, include/common/scEngine.h)
    set_target_properties(SimdCSVPlugin PROPERTIES C_STANDARD 99)
endif()

# PCRE2Plugin: regular expressions with PCRE2 10.49 (cmake/pcre2.cmake), the 8-bit library for
# ByteStrings (Latin-1) and the 32-bit library for WideStrings, both matched in place; JIT natively,
# the interpreter on Emscripten.  The Smalltalk side is pcre2.st (plugins/PCRE2Plugin/pcre2.st),
# docs/PCRE2.md.  On by default on 64-bit targets, refused on 32-bit (answers hold SmallIntegers
# above 2^30).  The native tree of make wasm configures it too (it builds only the VMMaker targets,
# not the plugin) and takes the archive from WASM_DEPS_DIR, else GitHub, as cmark's and simdcsv's.
# C keeps the default visibility: the VM looks up the entry points; PCRE2 is hidden by its static
# libraries' preset and the engine by PC_API.
if(SIZEOF_VOID_P EQUAL 8)
    set(pharo_pcre2_default ON)
else()
    set(pharo_pcre2_default OFF)
endif()
option(FEATURE_PLUGIN_PCRE2 "Build the PCRE2Plugin (PCRE2 regular expressions, C)" ${pharo_pcre2_default})
if(FEATURE_PLUGIN_PCRE2 AND NOT SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "FEATURE_PLUGIN_PCRE2 needs a 64-bit VM (void* is ${SIZEOF_VOID_P} bytes)")
endif()
if(FEATURE_PLUGIN_PCRE2)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/pcre2.cmake)
    set(pc_dir ${CMAKE_CURRENT_SOURCE_DIR}/plugins/PCRE2Plugin)
    add_vm_plugin(PCRE2Plugin FALSE FALSE)              # globs src/common/*.c; a builtin STATIC lib on Emscripten
    # the engine (src/engine): pcEngine.c, pcWidth8.c and pcWidth32.c include pcre2.h (never PCRE2's
    # config.h nor pcre2_internal.h); pcWidth.inc is the width-generic part they include
    target_sources(PCRE2Plugin PRIVATE ${pc_dir}/src/engine/pcEngine.c ${pc_dir}/src/engine/pcWidth8.c
        ${pc_dir}/src/engine/pcWidth32.c ${pc_dir}/src/engine/pcTrack.c ${pc_dir}/src/engine/pcTable.c
        ${pc_dir}/src/engine/pcClock.c)
    target_include_directories(PCRE2Plugin BEFORE PRIVATE ${pharo_pcre2_gen})      # pcre2.h only
    target_compile_definitions(PCRE2Plugin PRIVATE PCRE2_STATIC PHARO_PCRE2_VERSION="${PHARO_PCRE2_VERSION}")
    target_link_libraries(PCRE2Plugin PRIVATE pharo_pcre2_8 pharo_pcre2_32)
    pharo_add_callback_kit(PCRE2Plugin)                  # the scans with callouts (Phase 2 SPEC 4.5)
    if(PCRE2_PLUGIN_JIT AND NOT WIN32 AND NOT EMSCRIPTEN)
        find_package(Threads REQUIRED)                  # sljit's allocator lock
        target_link_libraries(PCRE2Plugin PRIVATE Threads::Threads)
    endif()
    target_compile_options(PCRE2Plugin PRIVATE -O2)
    set_target_properties(PCRE2Plugin PROPERTIES C_STANDARD 99)        # no C_VISIBILITY_PRESET here
endif()

# SQLitePlugin: SQLite 3.54.1 (cmake/sqlite.cmake), the amalgamation with FTS5, R*Tree, the math
# functions and the session extension, single-threaded (THREADSAFE=0): statements step in batches of
# rows on the VM thread, a progress handler enforces a timeout.  The Smalltalk side is sqlite.st
# (plugins/SQLitePlugin/sqlite.st), docs/SQLite.md.  On by default on 64-bit targets, refused on
# 32-bit (handles are SmallIntegers above 2^56).  The native tree of make wasm configures it too (it
# builds only the VMMaker targets, not the plugin) and takes the archive from WASM_DEPS_DIR, else
# sqlite.org.  C keeps the default visibility: the VM looks up the entry points; SQLite is hidden by
# its static library's preset and the engine by SL_API.  The nine engine files exist from WP1 on (stubs
# until their package fills them), so the list stays explicit.  slCallback.c (Phase 2 SPEC 4.5): the
# image's functions, aggregates, collations, authorizer and progress block, through the callback kit
# (pharo_add_callback_kit above; no backend on Emscripten, where they are refused).
if(SIZEOF_VOID_P EQUAL 8)
    set(pharo_sqlite_default ON)
else()
    set(pharo_sqlite_default OFF)
endif()
option(FEATURE_PLUGIN_SQLITE "Build the SQLitePlugin (SQLite, C)" ${pharo_sqlite_default})
if(FEATURE_PLUGIN_SQLITE AND NOT SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "FEATURE_PLUGIN_SQLITE needs a 64-bit VM (void* is ${SIZEOF_VOID_P} bytes)")
endif()
if(FEATURE_PLUGIN_SQLITE)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/sqlite.cmake)
    set(sl_dir ${CMAKE_CURRENT_SOURCE_DIR}/plugins/SQLitePlugin)
    add_vm_plugin(SQLitePlugin FALSE FALSE)              # globs src/common/*.c; a builtin STATIC lib on Emscripten
    target_sources(SQLitePlugin PRIVATE ${sl_dir}/src/engine/slEngine.c ${sl_dir}/src/engine/slTable.c
        ${sl_dir}/src/engine/slConn.c ${sl_dir}/src/engine/slStmt.c ${sl_dir}/src/engine/slText.c
        ${sl_dir}/src/engine/slBlob.c ${sl_dir}/src/engine/slSession.c ${sl_dir}/src/engine/slFunc.c
        ${sl_dir}/src/engine/slClock.c ${sl_dir}/src/engine/slCallback.c)
    pharo_add_callback_kit(SQLitePlugin)
    target_compile_definitions(SQLitePlugin PRIVATE PHARO_SQLITE_VERSION="${PHARO_SQLITE_VERSION}")
    target_link_libraries(SQLitePlugin PRIVATE pharo_sqlite)            # brings sqlite3.h and the options
    target_include_directories(SQLitePlugin BEFORE PRIVATE ${sqlite_SOURCE_DIR})   # before any VM or system sqlite3.h
    if(UNIX AND NOT APPLE AND NOT EMSCRIPTEN)
        target_link_libraries(SQLitePlugin PRIVATE m)
    endif()
    target_compile_options(SQLitePlugin PRIVATE -O2)
    set_target_properties(SQLitePlugin PROPERTIES C_STANDARD 99)        # no C_VISIBILITY_PRESET here (P-M1)
endif()

# CairoPlugin: Athens drawing through cairo without the FFI's callout, for the
# package VM-Plugins-Primitives-Cairo of the submodule
# plugins/UtilsPlugin/vm-plugins-primitives.st (docs/CairoPlugin.md).
# Natively it never links cairo: it resolves cairo at run time through the
# VM's module loader, with the path the image's FFI uses.  With the cairo
# stack (cmake/cairoStack.cmake, built by the configure or PHARO_CAIRO_STACK_DIR)
# it is compiled with the stack's cairo.h, cairo's types and a compile-time
# check of its prototypes against cairo.h (CP_CHECK_PROTOTYPES), so it depends
# on the stack's headers (pharo_cairo_stack_bundle builds them first); without
# it (BUILD_BUNDLE=OFF, FEATURE_LIB_CAIRO=OFF, FreeBSD, OpenBSD, MSVC,
# Cygwin) it declares its own types and prototypes (include/common/cpCairo.h)
# and binds whatever cairo the image loads.  Emscripten: a
# builtin plugin linked to pharo_cairo (cmake/emscripten/deps/cairo.cmake),
# compiled with cairo.h, so only with PHARO_WASM_HAS_CAIRO.  Its text
# primitive encodes UTF-8 with the SimdUTF engine (pharo_su_engine, above),
# so it needs FEATURE_PLUGIN_SIMDUTF, and is linked as C++.  A dependent
# option: ON by default, and available only on 64-bit targets with
# FEATURE_PLUGIN_SIMDUTF and, on Emscripten, PHARO_WASM_HAS_CAIRO; the
# prerequisites are evaluated again at every configure, so turning
# FEATURE_PLUGIN_SIMDUTF or WASM_CAIRO off turns the plugin off in an
# existing tree, and turning them on again turns it back on (an explicit
# -DFEATURE_PLUGIN_CAIRO=OFF stays off).  Turning it on is refused on 32-bit
# targets.  No HOST_PLUGIN_FLAGS entry in the GNUmakefile: the host tree of
# make wasm configures it harmlessly (no dependency to fetch)
if(NOT SIZEOF_VOID_P EQUAL 8 AND FEATURE_PLUGIN_CAIRO)
    message(FATAL_ERROR "FEATURE_PLUGIN_CAIRO needs a 64-bit VM (void* is ${SIZEOF_VOID_P} bytes)")
endif()
include(CMakeDependentOption)
# (CMake < 3.22 splits each condition on spaces and evaluates it with if():
# enough for these three)
cmake_dependent_option(FEATURE_PLUGIN_CAIRO "Build the CairoPlugin (Athens drawing through cairo, C)" ON
    "SIZEOF_VOID_P EQUAL 8;FEATURE_PLUGIN_SIMDUTF;NOT EMSCRIPTEN OR PHARO_WASM_HAS_CAIRO" OFF)
if(NOT FEATURE_PLUGIN_CAIRO AND SIZEOF_VOID_P EQUAL 8)
    if(NOT FEATURE_PLUGIN_SIMDUTF)
        message(STATUS "FEATURE_PLUGIN_CAIRO: OFF (its text primitive needs the SimdUTF engine, FEATURE_PLUGIN_SIMDUTF=OFF)")
    elseif(EMSCRIPTEN AND NOT PHARO_WASM_HAS_CAIRO)
        message(STATUS "FEATURE_PLUGIN_CAIRO: OFF (the Emscripten build has no pharo_cairo, WASM_CAIRO=OFF)")
    endif()
endif()
# what this configure built, for tests/wasm/prim-audit.mjs and wasm-smoke.sh
# (the cache entry FEATURE_PLUGIN_CAIRO may be ON while the plugin is not)
set(PHARO_CAIRO_PLUGIN_BUILT ${FEATURE_PLUGIN_CAIRO} CACHE INTERNAL "Whether the CairoPlugin is built")
if(FEATURE_PLUGIN_CAIRO)
    set(cp_dir ${CMAKE_CURRENT_SOURCE_DIR}/plugins/CairoPlugin)
    add_vm_plugin(CairoPlugin FALSE FALSE)          # globs src/common/*.c; a builtin STATIC lib on Emscripten
    target_sources(CairoPlugin PRIVATE ${cp_dir}/src/binding/cpCairo.c)
    target_link_libraries(CairoPlugin PRIVATE pharo_su_engine)
    target_compile_options(CairoPlugin PRIVATE -O2)
    # (C keeps the default visibility: the VM looks up the entry points; the
    # binding layer's globals are CP_HIDDEN, the engine is hidden)
    if(EMSCRIPTEN)
        target_link_libraries(CairoPlugin PRIVATE pharo_cairo)
        target_compile_definitions(CairoPlugin PRIVATE CP_HAVE_CAIRO_H CP_CAIRO_TYPES CP_STATIC_CAIRO)
        target_compile_options(CairoPlugin PRIVATE
            -Werror=incompatible-function-pointer-types -Werror=incompatible-pointer-types)
    elseif(PHARO_CAIRO_STACK_INCLUDE_DIRS AND FEATURE_LIB_CAIRO)
        # (PHARO_CAIRO_STACK_INCLUDE_DIRS is empty without the stack; a
        # FreeType-only stack, FEATURE_LIB_CAIRO=OFF, has no cairo.h)
        target_include_directories(CairoPlugin PRIVATE ${PHARO_CAIRO_STACK_INCLUDE_DIRS})
        target_compile_definitions(CairoPlugin PRIVATE CP_HAVE_CAIRO_H CP_CAIRO_TYPES CP_CHECK_PROTOTYPES)
        if(MINGW)
            # cairo_public without __declspec(dllimport): nothing is linked
            target_compile_definitions(CairoPlugin PRIVATE CAIRO_WIN32_STATIC_BUILD)
        endif()
        # (the static assertions of CP_CHECK_PROTOTYPES are the check; these
        # make any other pointer mismatch an error too; gcc has no
        # -Wincompatible-function-pointer-types)
        target_compile_options(CairoPlugin PRIVATE -Werror=incompatible-pointer-types)
        if(CMAKE_C_COMPILER_ID MATCHES "Clang")
            target_compile_options(CairoPlugin PRIVATE -Werror=incompatible-function-pointer-types)
        endif()
        add_dependencies(CairoPlugin pharo_cairo_stack_bundle)
    endif()
endif()

# AsyncJobsPlugin: the generic primitives of the asynchronous jobs of the
# VM core (include/pharovm/asyncJobs.h, src/common/sqAsyncJobs.c): the pool's
# configuration and statistics, the completion ring, the states, cancels and
# discards of every plugin's jobs, the slice runner of threads: 0, and probe
# jobs (noop, spin, sleep, fail) for the tests, the benchmarks and the CI
# probe (tests/async/ci-load.st).  Hand-written C; natively an external
# plugin that links libPharoVMCore for the async_* functions, a builtin on
# Emscripten, where vm_resume() runs the steps between the slices.  Built
# whenever the core has the jobs (FEATURE_ASYNC_JOBS, ON by default)
if(FEATURE_ASYNC_JOBS)
    add_vm_plugin(AsyncJobsPlugin FALSE FALSE)          # globs src/common/*.c; a builtin STATIC lib on Emscripten
    set_target_properties(AsyncJobsPlugin PROPERTIES C_STANDARD 99)
endif()

# ZstdPlugin: zstd 1.6.0 (cmake/zstd.cmake, the cairo stack's pin, compiled
# in hidden), compression and decompression in one call up to 256 KiB and
# as asynchronous jobs of the VM core above (natively on its pool, with
# zstd's own workers on request; on Emscripten in vm_resume, single-threaded).
# Hand-written C, the Smalltalk side is zstd.st; natively an external plugin
# that links libPharoVMCore for the async_* functions, a builtin on
# Emscripten.  On by default on 64-bit targets with the asynchronous jobs,
# refused on 32-bit (handles are SmallIntegers above 2^56).  The native tree
# of make wasm configures it too (it builds only the VMMaker targets, not the
# plugin) and takes the archive from WASM_DEPS_DIR, else GitHub, as PCRE2's.
# C keeps the default visibility: the VM looks up the entry points; zstd is
# hidden by its static library's preset and definitions.
if(SIZEOF_VOID_P EQUAL 8 AND FEATURE_ASYNC_JOBS)
    set(pharo_zstd_default ON)
else()
    set(pharo_zstd_default OFF)
endif()
option(FEATURE_PLUGIN_ZSTD "Build the ZstdPlugin (zstd compression on the asynchronous jobs, C)" ${pharo_zstd_default})
if(FEATURE_PLUGIN_ZSTD AND NOT SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "FEATURE_PLUGIN_ZSTD needs a 64-bit VM (void* is ${SIZEOF_VOID_P} bytes)")
endif()
if(FEATURE_PLUGIN_ZSTD AND NOT FEATURE_ASYNC_JOBS)
    message(FATAL_ERROR "FEATURE_PLUGIN_ZSTD needs FEATURE_ASYNC_JOBS (the ZstdPlugin's jobs run on the VM core's pool)")
endif()
if(FEATURE_PLUGIN_ZSTD)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/zstd.cmake)
    add_vm_plugin(ZstdPlugin FALSE FALSE)               # globs src/common/*.c; a builtin STATIC lib on Emscripten
    # the engine (src/engine/zsEngine.c, include/common/zsEngine.h): zstd behind calls that know nothing
    # of the VM, its functions hidden by ZS_API; the steps of the streams' jobs
    target_sources(ZstdPlugin PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/plugins/ZstdPlugin/src/engine/zsEngine.c)
    target_compile_definitions(ZstdPlugin PRIVATE PHARO_ZSTD_VERSION="${PHARO_ZSTD_VERSION}")
    target_link_libraries(ZstdPlugin PRIVATE pharo_zstd)    # brings zstd.h and its definitions
    if(NOT EMSCRIPTEN)
        find_package(Threads REQUIRED)                  # the engine's mutex (winpthreads on Windows)
        target_link_libraries(ZstdPlugin PRIVATE Threads::Threads)
    endif()
    target_compile_options(ZstdPlugin PRIVATE -O2)
    set_target_properties(ZstdPlugin PROPERTIES C_STANDARD 99)          # no C_VISIBILITY_PRESET here
endif()

# TreeSitterPlugin: tree-sitter 0.27.3 incremental parser, flat-tape AST
# exporter, and S-expression query/highlight engine (cmake/tree-sitter.cmake)
# with bundled MIT grammars (json, c, javascript, python).  ON by default on
# 64-bit targets (natively an external plugin, on Emscripten a builtin),
# refused on 32-bit targets (handles are 61-bit SmallIntegers >= 2^56).
# C keeps default visibility for VM dlsym; pharo_tree_sitter is hidden and
# the engine functions are hidden by TS_ENG_API.
if(SIZEOF_VOID_P EQUAL 8)
    set(pharo_treesitter_default ON)
else()
    set(pharo_treesitter_default OFF)
endif()
option(FEATURE_PLUGIN_TREESITTER "Build the TreeSitterPlugin (tree-sitter incremental parser and query engine, C)" ${pharo_treesitter_default})
if(FEATURE_PLUGIN_TREESITTER AND NOT SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "FEATURE_PLUGIN_TREESITTER needs a 64-bit VM (void* is ${SIZEOF_VOID_P} bytes)")
endif()
if(FEATURE_PLUGIN_TREESITTER)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/tree-sitter.cmake)
    set(ts_dir ${CMAKE_CURRENT_SOURCE_DIR}/plugins/TreeSitterPlugin)
    add_vm_plugin(TreeSitterPlugin FALSE FALSE)         # globs src/common/*.c; a builtin STATIC lib on Emscripten
    target_sources(TreeSitterPlugin PRIVATE
        ${ts_dir}/src/engine/tsClock.c
        ${ts_dir}/src/engine/tsTrack.c
        ${ts_dir}/src/engine/tsTable.c
        ${ts_dir}/src/engine/tsLang.c
        ${ts_dir}/src/engine/tsRegex.c
        ${ts_dir}/src/engine/tsEngine.c)
    target_compile_definitions(TreeSitterPlugin PRIVATE PHARO_TREESITTER_VERSION="${PHARO_TREESITTER_VERSION}")
    target_link_libraries(TreeSitterPlugin PRIVATE pharo_tree_sitter)
    # On ELF, hide static archive symbols from the dynamic symbol table. On
    # Windows (MinGW), EXPORT(...) marks only the VM entry points dllexport and
    # pharo_tree_sitter defines TREE_SITTER_HIDE_SYMBOLS, so no extra linker
    # flag is needed (and MSYS2 CLANGARM64's lld rejects --exclude-libs).
    if(UNIX AND NOT APPLE AND NOT EMSCRIPTEN)
        target_link_options(TreeSitterPlugin PRIVATE "LINKER:--exclude-libs,ALL")
    elseif(APPLE)
        target_link_options(TreeSitterPlugin PRIVATE
            "LINKER:-unexported_symbol,_ts_*"
            "LINKER:-unexported_symbol,_tree_sitter_*")
    endif()
    target_compile_options(TreeSitterPlugin PRIVATE -O2)
    set_target_properties(TreeSitterPlugin PROPERTIES C_STANDARD 11)   # no C_VISIBILITY_PRESET here
endif()

# UnixOSProcessPlugin (it needs fork(), which Emscripten has not)
if(NOT WIN AND NOT EMSCRIPTEN)
    add_vm_plugin(UnixOSProcessPlugin FALSE FALSE)
    target_link_libraries(UnixOSProcessPlugin PRIVATE FilePlugin)
    target_link_libraries(UnixOSProcessPlugin PRIVATE SocketPlugin)
endif()

# MonocypherPlugin: modern cryptography (BLAKE2b, XChaCha20-Poly1305 AEAD, X25519,
# Ed25519, SHA-512, Argon2i/d/id) in pure C99 (native shared plugin + Wasm builtin).
option(FEATURE_PLUGIN_MONOCYPHER "Build MonocypherPlugin (Monocypher 4.0.3 crypto, C99, Wasm-compatible)" ON)
if(FEATURE_PLUGIN_MONOCYPHER)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/monocypher.cmake)
    add_vm_plugin(MonocypherPlugin FALSE FALSE)
    target_link_libraries(MonocypherPlugin PRIVATE pharo_monocypher)
    target_compile_definitions(MonocypherPlugin PRIVATE PHARO_MONOCYPHER_VERSION_STR="MonocypherPlugin ${PHARO_MONOCYPHER_VERSION}")
    target_compile_options(MonocypherPlugin PRIVATE -O3 -g0)
    set_target_properties(MonocypherPlugin PROPERTIES C_STANDARD 99)
    if(UNIX AND NOT APPLE AND NOT EMSCRIPTEN)
        target_link_options(MonocypherPlugin PRIVATE "LINKER:--exclude-libs,ALL")
    endif()
endif()

# Utf8ProcPlugin: Unicode normalization (NFC/NFD/NFKC/NFKD), casefolding, UAX #29
# grapheme cluster breaks, display width & properties complementing SimdUTF (native + Wasm builtin).
option(FEATURE_PLUGIN_UTF8PROC "Build Utf8ProcPlugin (utf8proc 2.12.0 Unicode normalization/graphemes, C99, Wasm-compatible)" ON)
if(FEATURE_PLUGIN_UTF8PROC)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/utf8proc.cmake)
    add_vm_plugin(Utf8ProcPlugin FALSE FALSE)
    target_link_libraries(Utf8ProcPlugin PRIVATE pharo_utf8proc)
    target_compile_options(Utf8ProcPlugin PRIVATE -O3 -g0)
    set_target_properties(Utf8ProcPlugin PROPERTIES C_STANDARD 99)
    if(UNIX AND NOT APPLE AND NOT EMSCRIPTEN)
        target_link_options(Utf8ProcPlugin PRIVATE "LINKER:--exclude-libs,ALL")
    endif()
endif()

# LibUVPlugin: isolated libuv 1.53.0 event-loop plugin (dedicated uv_run thread +
# completion ring + 1 external semaphore; does NOT replace core aioPoll).
# Unlocks cross-platform uv_spawn, uv_fs_event, async FS/DNS, and Unix/named pipes.
if(NOT EMSCRIPTEN)
    option(FEATURE_PLUGIN_LIBUV "Build isolated LibUVPlugin (libuv 1.53.0 subprocesses, fs_event, async FS/DNS, pipes)" ON)
    if(FEATURE_PLUGIN_LIBUV)
        include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/libuv.cmake)
        add_vm_plugin(LibUVPlugin FALSE FALSE)
        target_link_libraries(LibUVPlugin PRIVATE uv_a)
        target_compile_options(LibUVPlugin PRIVATE -O2)
        set_target_properties(LibUVPlugin PROPERTIES C_STANDARD 99)
        if(UNIX AND NOT APPLE)
            target_link_options(LibUVPlugin PRIVATE "LINKER:--exclude-libs,ALL")
        endif()
    endif()
endif()

# GhosttyPlugin: a terminal, the core of Ghostty (libghostty-vt 1.1.0, cmake/ghostty.cmake: Zig
# compiles it from its pinned release) linked in statically, whose bytes, frames, keys and pastes the
# image exchanges with it in buffers of its own (ghostty.st).  docs/Ghostty.md.  The pseudo-terminal
# and its program need a Unix: refused on Windows and Emscripten, and on 32 bits (the handles are
# SmallIntegers above 2^56).  OFF by default for now: Zig is a new tool of 70 MB, and the library
# compiles in about 3 minutes; nothing is fetched while it is OFF.  C keeps the default visibility:
# the VM looks up the entry points; the engine is hidden by GV_API, the 211 ghostty_* of the archive
# by the linker.
set(pharo_ghostty_default OFF)
option(FEATURE_PLUGIN_GHOSTTY "Build the GhosttyPlugin (libghostty-vt terminal, its PTY and painter, C; Zig builds the library)" ${pharo_ghostty_default})
if(FEATURE_PLUGIN_GHOSTTY AND (WIN OR EMSCRIPTEN OR NOT SIZEOF_VOID_P EQUAL 8))
    message(FATAL_ERROR "FEATURE_PLUGIN_GHOSTTY needs a 64-bit Linux or macOS")
endif()
if(FEATURE_PLUGIN_GHOSTTY AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # how the programs start (glibc 2.34; musl has none)
    include(CMakePushCheckState)
    cmake_push_check_state()
    list(APPEND CMAKE_REQUIRED_DEFINITIONS -D_GNU_SOURCE)
    check_symbol_exists(posix_spawn_file_actions_addclosefrom_np spawn.h HAVE_POSIX_SPAWN_CLOSEFROM)
    cmake_pop_check_state()
    if(NOT HAVE_POSIX_SPAWN_CLOSEFROM)
        message(FATAL_ERROR "FEATURE_PLUGIN_GHOSTTY needs posix_spawn_file_actions_addclosefrom_np (glibc 2.34)")
    endif()
endif()
if(FEATURE_PLUGIN_GHOSTTY)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ghostty.cmake)
    set(gv_dir ${CMAKE_CURRENT_SOURCE_DIR}/plugins/GhosttyPlugin)
    add_vm_plugin(GhosttyPlugin FALSE FALSE)
    target_sources(GhosttyPlugin PRIVATE ${gv_dir}/src/engine/gvTable.c ${gv_dir}/src/engine/gvTerm.c
        ${gv_dir}/src/engine/gvPty.c ${gv_dir}/src/engine/gvSpawn.c
        ${gv_dir}/src/engine/gvCairo.c ${gv_dir}/src/engine/gvPaint.c)
    target_link_libraries(GhosttyPlugin PRIVATE pharo_ghostty_vt)
    # The painter finds cairo at run time, as the CairoPlugin does.  With the headers of the cairo
    # stack its prototypes are compared with cairo's (include/common/gvCairo.h)
    if(PHARO_CAIRO_STACK_INCLUDE_DIRS AND FEATURE_LIB_CAIRO)
        target_include_directories(GhosttyPlugin PRIVATE ${PHARO_CAIRO_STACK_INCLUDE_DIRS})
        target_compile_definitions(GhosttyPlugin PRIVATE GV_CAIRO_H)
        add_dependencies(GhosttyPlugin pharo_cairo_stack_bundle)
    endif()
    if(APPLE)
        target_link_options(GhosttyPlugin PRIVATE "LINKER:-unexported_symbol,_ghostty_*")
    else()
        target_link_options(GhosttyPlugin PRIVATE "LINKER:--exclude-libs,ALL")
    endif()
    target_compile_options(GhosttyPlugin PRIVATE -O2)
    set_target_properties(GhosttyPlugin PROPERTIES C_STANDARD 99)       # no C_VISIBILITY_PRESET
endif()
