#!/bin/sh
# 94-treesitter - TreeSitterPlugin (tree-sitter 0.27.3 + bundled json/c/js/python
# grammars), built in on Emscripten, and its Smalltalk package TreeSitter.
#
# Checks on build-wasm/node/pharo and build-wasm/web/pharo-web.wasm:
#   builtin   Smalltalk vm listBuiltinModules has 'TreeSitterPlugin (i)'
#   notices   THIRD-PARTY-NOTICES.txt lists tree-sitter and all 4 grammars
#   symbols   llvm-nm finds 0 strong duplicate globals across all archives/objects
#             linked into pharo.wasm and pharo-web.wasm
#   probe     plugins/TreeSitterPlugin/tests/ci-load.st prints
#             'TreeSitterPlugin emscripten 0.27.3 1 ok'
#   suite     loads BaselineOfTreeSitter from plugins/TreeSitterPlugin/treesitter.st/src
#             and runs TreeSitter-Tests with 0 failures, 0 errors, 0 skipped

SRCDIR=$(cd "${SRCDIR:-$(dirname "$0")/../../..}" && pwd)
TEST_DIR=${TEST_DIR:+$TEST_DIR/94-treesitter}
. "$SRCDIR/tests/wasm/lib/common.sh"
lane=treesitter
started=$(date +%s)
PLUGIN=$SRCDIR/plugins/TreeSitterPlugin
cache=$WASM_DIR/cmake/CMakeCache.txt

if ! grep -Eiq '^FEATURE_PLUGIN_TREESITTER:BOOL=(ON|TRUE|YES|Y|1)$' "$cache" 2>/dev/null; then
    skip "the build has no TreeSitterPlugin (FEATURE_PLUGIN_TREESITTER is off)"
fi
for f in "$WASM_DIR/node/pharo" "$WASM_DIR/web/pharo-web.js" "$WASM_DIR/web/pharo-web.wasm" \
    "$PLUGIN/tests/ci-load.st" "$PLUGIN/tests/load-treesitter.st"; do
    if ! test -f "$f"; then
        echo "FAIL 94-treesitter: no $f"
        exit 1
    fi
done

version=$(cat "$WASM_DIR/image/stock/pharo.version" 2>/dev/null)
echo "94-treesitter: $WASM_DIR/node/pharo, Pharo $version"

pharo_run() { limit "$timeout" "$WASM_DIR/node/pharo" "$@"; }
P="pharo_run --headless Pharo.image --no-default-preferences"

# Check 1: builtin module registration
fresh builtin
expect builtin true $P eval "Smalltalk vm listBuiltinModules includes: 'TreeSitterPlugin (i)'"

# Check 2: THIRD-PARTY-NOTICES.txt includes tree-sitter + all 14 grammar archives
notices_check() {
    notices=$WASM_DIR/node/THIRD-PARTY-NOTICES.txt
    test -f "$notices" || { echo "missing $notices"; return 1; }
    for pkg in tree-sitter tree-sitter-json tree-sitter-c tree-sitter-javascript tree-sitter-python \
               tree-sitter-smalltalk tree-sitter-pharo-smalltalk tree-sitter-html tree-sitter-css \
               tree-sitter-rust tree-sitter-sql tree-sitter-toml tree-sitter-yaml tree-sitter-bash \
               tree-sitter-markdown tree-sitter-typescript; do
        grep -q "$pkg" "$notices" || { echo "missing notice for $pkg"; return 1; }
    done
    echo "notices ok (16 packages)"
}
fresh notices
expect_match notices 'notices ok' notices_check

# Check 3: zero duplicate strong global symbols across all builtin archives
nm=${LLVM_NM:-}
if test -z "$nm"; then
    emcc=$(sed -n 's/^set(CMAKE_C_COMPILER "\(.*\)")$/\1/p' "$WASM_DIR"/cmake/CMakeFiles/*/CMakeCCompiler.cmake 2>/dev/null | head -n 1)
    if test -n "$emcc" && test -x "$(dirname "$(dirname "$emcc")")/bin/llvm-nm"; then
        nm=$(dirname "$(dirname "$emcc")")/bin/llvm-nm
    elif test -n "${EMSDK:-}" && test -x "$EMSDK/upstream/bin/llvm-nm"; then
        nm=$EMSDK/upstream/bin/llvm-nm
    else
        nm=$(command -v llvm-nm 2>/dev/null)
    fi
fi

duplicates() (
    cd "$WASM_DIR/cmake" || exit 1
    inputs=$(tr ' ' '\n' <"$1" | grep '\.[ao]$' | awk '!seen[$0]++')
    test -n "$inputs" || { echo "no archive or object in $1" >&2; exit 1; }
    # shellcheck disable=SC2086
    "$nm" -A --defined-only --extern-only $inputs >nm-ts.out 2>nm-ts.err || { cat nm-ts.err >&2; exit 1; }
    awk '{ type = $(NF - 1); if (type ~ /^[WVwv]$/) next;
           input = $1; sub(/:$/, "", input); print $NF, input }' nm-ts.out \
        | sort | awk '{ count[$1]++; where[$1] = where[$1] " " $2 }
        END { for (name in count) if (count[name] > 1) print name where[name] }' | sort
    rm -f nm-ts.out nm-ts.err
)

symbols_check() {
    for target in pharo pharo-web; do
        link=$WASM_DIR/cmake/CMakeFiles/$target.dir/link.txt
        test -f "$link" || { echo "no $link" >&2; return 1; }
        found=$(duplicates "$link") || return 1
        count=$(printf '%s' "$found" | grep -c .)
        echo "$target: $count duplicate names"
        if test "$count" -ne 0; then
            printf '%s\n' "$found" | head -20
            return 1
        fi
    done
    echo "symbols ok"
}
if test -n "$nm"; then
    fresh symbols
    expect_match symbols '^symbols ok$' symbols_check
else
    skip_check symbols "llvm-nm not found"
fi

# Check 4: standalone CI probe (ci-load.st)
fresh probe
expect_match probe '^TreeSitterPlugin emscripten 0\.27\.3 1 ok$' $P st --quit "$PLUGIN/tests/ci-load.st"

# Check 5: load BaselineOfTreeSitter and run full TreeSitter-Tests SUnit suite in Wasm
run_suite() (
    TREESITTER_ST_DIR=$PLUGIN/treesitter.st/src
    export TREESITTER_ST_DIR
    limit 600 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences st --quit "$PLUGIN/tests/load-treesitter.st"
)
fresh suite
expect_match suite '^TreeSitter-Tests: 8 passed, 0 failed, 0 errors, 0 skipped$' run_suite

elapsed=$(($(date +%s) - started))
echo "94-treesitter: ${elapsed}s"
finish 94-treesitter
