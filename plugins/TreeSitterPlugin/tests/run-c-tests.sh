#!/usr/bin/env bash
# Build and run the TreeSitterPlugin standalone C test suite (strict warnings + ASan/UBSan).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
PLUGIN="$ROOT/plugins/TreeSitterPlugin"
BUILD_DIR="${1:-$ROOT/build/stack-llvm-jit-aot}"
CC="${CC:-$(command -v /home/mnocentini/.local/opt/llvm/bin/clang || command -v clang || command -v cc)}"

TS_INC="$BUILD_DIR/deps/tree-sitter/tree-sitter-0.27.3/lib/include"
if [ ! -d "$TS_INC" ]; then
    TS_INC="$(find "$BUILD_DIR/deps/tree-sitter" -maxdepth 3 -type d -name include | head -n 1)"
fi
GEN_INC="$BUILD_DIR/deps/treesitter-gen"
LIB_TS="$BUILD_DIR/deps/libpharo_tree_sitter.a"

if [ ! -f "$LIB_TS" ]; then
    echo "ERROR: $LIB_TS not found. Build target TreeSitterPlugin in $BUILD_DIR first." >&2
    exit 1
fi

OUT_DIR="$(mktemp -d "${TMPDIR:-/tmp}/pharo-ts-ctests.XXXXXX")"
trap 'rm -rf "$OUT_DIR"' EXIT

ENGINE_SRCS=(
    "$PLUGIN/src/engine/tsClock.c"
    "$PLUGIN/src/engine/tsTrack.c"
    "$PLUGIN/src/engine/tsTable.c"
    "$PLUGIN/src/engine/tsLang.c"
    "$PLUGIN/src/engine/tsRegex.c"
    "$PLUGIN/src/engine/tsEngine.c"
    "$PLUGIN/tests/test_ts_engine.c"
)

echo "=== Lane 1: -O2 -Wall -Wextra -Werror ==="
"$CC" -std=c11 -O2 -Wall -Wextra -Werror -Wshadow \
    -I"$PLUGIN/include/common" -I"$TS_INC" -I"$GEN_INC" \
    "${ENGINE_SRCS[@]}" "$LIB_TS" -o "$OUT_DIR/test_ts_o2"
"$OUT_DIR/test_ts_o2"

echo "=== Lane 2: ASan + UBSan ==="
"$CC" -std=c11 -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -Wall -Wextra -Werror \
    -I"$PLUGIN/include/common" -I"$TS_INC" -I"$GEN_INC" \
    "${ENGINE_SRCS[@]}" "$LIB_TS" -o "$OUT_DIR/test_ts_asan"
if [ "$(uname -s)" = "Darwin" ]; then
    ASAN_OPTS="halt_on_error=1"
else
    ASAN_OPTS="detect_leaks=1:halt_on_error=1"
fi
ASAN_OPTIONS="$ASAN_OPTS" UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1" \
    "$OUT_DIR/test_ts_asan"

echo "=== Lane 3: Symbol hygiene check on TreeSitterPlugin ==="
SO="$BUILD_DIR/build/vm/libTreeSitterPlugin.so"
DYLIB="$(find "$BUILD_DIR/build/vm" -maxdepth 5 -name libTreeSitterPlugin.dylib 2>/dev/null | head -n 1 || true)"
if [ -f "$SO" ]; then
    LEAKED="$(nm -D --defined-only "$SO" | awk '$2 ~ /^[TDBR]$/ {print $3}' | grep -vE '^(getModuleName|initialiseModule|shutdownModule|setInterpreter|primitive[A-Za-z0-9_]+|_fini|_init|__bss_start|_edata|_end)$' || true)"
    if [ -n "$LEAKED" ]; then
        echo "ERROR: unexpected exported symbols in $SO:" >&2
        echo "$LEAKED" >&2
        exit 1
    fi
    echo "Symbol hygiene OK: only module functions & primitives exported ($SO)."
elif [ -n "$DYLIB" ] && [ -f "$DYLIB" ]; then
    LEAKED="$(nm -gU "$DYLIB" | awk '$2 ~ /^[TDBS]$/ {sub(/^_/, "", $3); print $3}' | grep -E '^(ts_|tree_sitter_)' || true)"
    if [ -n "$LEAKED" ]; then
        echo "ERROR: leaked tree-sitter symbols in $DYLIB:" >&2
        echo "$LEAKED" >&2
        exit 1
    fi
    echo "Symbol hygiene OK: no ts_*/tree_sitter_* symbols leaked ($DYLIB)."
fi

echo "TreeSitterPlugin C tests: ALL LANES PASSED"
