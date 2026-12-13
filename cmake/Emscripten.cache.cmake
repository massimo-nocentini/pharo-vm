# Initial cache of the Emscripten (WebAssembly) build
#
#     emcmake cmake -C cmake/Emscripten.cache.cmake -S . -B <dir>
#           -DGENERATED_SOURCE_DIR=<dir holding generated/64>
#     cmake --build <dir>
#
# `make wasm' (GNUmakefile) does the same in build-wasm/cmake, and generates
# the sources first; see docs/WebAssembly.md.  The settings below are read
# before cmake/Emscripten.cmake is included, so they cannot be made there:
# the flavour and the generated sources select the interpreter, config.h
# records PHARO_VM_IN_WORKER_THREAD, and the Emscripten toolchain file makes
# pointers 8 bytes wide only when CMAKE_C_FLAGS has -m64.  Other settings
# given with -D before -C are seen here, and kept.

# A StackVM from sources generated elsewhere (the JIT needs executable memory)
set(FLAVOUR "StackVM" CACHE STRING "The kind of VM to generate. Possible values: StackVM, CoInterpreter" FORCE)
set(GENERATE_SOURCES OFF CACHE BOOL "If it generates the C sources" FORCE)

# The interpreter as Slang writes it (interp.c, a switch), not the "gnuified"
# gcc3x-interp.c (goto *jumpTable[bytecode]): WebAssembly has no indirect
# jump, so LLVM turns every goto * into one shared br_table plus a dispatcher
# for the irreducible control flow, 2.1 to 2.4 times slower on tinyBenchmarks
# (docs/WebAssembly.md, "Performance")
set(FEATURE_COMPILE_GNUISATION OFF CACHE BOOL "Use gcc gnu extensions to compile the VM" FORCE)

# One thread, and the same-thread FFI, on upstream libffi
# (cmake/emscripten/deps/libffi.cmake), unless WASM_FFI is OFF
# (cmake/emscripten/deps/options.cmake declares WASM_FFI too)
set(WASM_FFI ON CACHE BOOL "Build the FFI (libffi, the same-thread runner and the library registry)")
set(PHARO_VM_IN_WORKER_THREAD OFF CACHE BOOL "Run the VM in a thread different that the main" FORCE)
set(FEATURE_FFI ${WASM_FFI} CACHE BOOL "Enable FFI" FORCE)
set(FEATURE_THREADED_FFI OFF CACHE BOOL "Enable Threaded (running in another thread) FFI" FORCE)
set(FEATURE_JIT_SIMD OFF CACHE BOOL "Use SIMD support in JIT compilation when available" FORCE)

# UUIDPlugin uses the uuid_generate of Emscripten's JavaScript library
# (crypto.getRandomValues): Pharo 15 makes UUIDs with it only.  There is no
# OpenSSL, and the libraries of the FFI are not the native ones of
# FEATURE_LIB_*: cmake/emscripten/deps builds them
set(FEATURE_PLUGIN_UUID ON CACHE BOOL "Build UUID plugin" FORCE)
set(FEATURE_PLUGIN_SSL OFF CACHE BOOL "Build SqueakSSL plugin" FORCE)
set(FEATURE_LIB_SDL2 OFF CACHE BOOL "Build SDL2 support" FORCE)
set(FEATURE_LIB_SDL3 OFF CACHE BOOL "Bundle SDL3 (cairo stack)" FORCE)
set(FEATURE_LIB_CAIRO OFF CACHE BOOL "Build Cairo support" FORCE)
set(FEATURE_LIB_FREETYPE2 OFF CACHE BOOL "Build freetype2 support" FORCE)
set(FEATURE_LIB_PANGO OFF CACHE BOOL "Bundle Pango and PangoCairo (cairo stack)" FORCE)
set(FEATURE_LIB_POPPLER OFF CACHE BOOL "Bundle Poppler and poppler-glib, GPL (cairo stack)" FORCE)
set(FEATURE_LIB_GIT2 OFF CACHE BOOL "Build LibGit2 support" FORCE)
set(FEATURE_LIB_ARCHIVE OFF CACHE BOOL "Bundle libarchive (cairo stack)" FORCE)
set(BUILD_BUNDLE OFF CACHE BOOL "Builds a bundle with all dependencies" FORCE)
set(BUILD_WITH_GRAPHVIZ OFF CACHE BOOL "Generate dependency graphs" FORCE)

set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose the type of build.")

# Attribute 1003 (Smalltalk vm architectureName)
set(EMSCRIPTEN_SYSTEM_PROCESSOR "wasm64" CACHE STRING "CMAKE_SYSTEM_PROCESSOR of the Emscripten toolchain" FORCE)

# Unified LLVM-IR Pass 1 (br_table + TOS=0/1) + Pass 3 Offline Whole-Method AOT
# are enabled by default for WebAssembly builds (pass -DLLVM_IR_INTERP=OFF before
# -C to build the stock generated interp.c alone).
set(LLVM_IR_INTERP ON CACHE BOOL "Use the build-time LLVM-IR Pass 1 threaded interpreter for StackVM")
set(LLVM_IR_AOT ${LLVM_IR_INTERP} CACHE BOOL "Use the build-time LLVM-IR Pass 3 Offline Whole-Method AOT compiler")

# Every object is compiled for 64-bit pointers once, and serves both links,
# each with -sMEMORY64=2 (a 32-bit memory) or memory64 (WASM_NODE_MEMORY64,
# WASM_WEB_MEMORY64); in mixed memory mode (web=2, node=1) with LLVM_IR_INTERP,
# the Pass 1/3 LLVM-IR objects are compiled a second time with --address32 for
# pharo-web (PHARO_WASM_LLVMIR_WEB_OBJ).  (The flags of setjmp/longjmp,
# WASM_SJLJ, are added by cmake/Emscripten.cmake.)
set(CMAKE_C_FLAGS "-m64" CACHE STRING "Flags used by the C compiler" FORCE)
