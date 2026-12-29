#!/bin/sh
# run-c-tests.sh - C-level tests of the GhosttyPlugin (docs/Ghostty.md).
#
#   sh plugins/GhosttyPlugin/tests/run-c-tests.sh --vt LIBRARY --vt-include DIR
#       [--vm-build DIR] [--cairo LIBRARY] [--cairo-include DIR] [--font NAME]
#       [--zig PATH] [--build DIR] [--only LIST] [--fuzz-seconds N]
#       [--glue-rounds N]
#
# Lanes, each with -Wall -Wextra -Werror for the plugin's files.  What misses a
# time limit runs again, up to three times in all, and fails when every run
# missed it; each miss is printed (tests/limit.h):
#
#   engine       tests/enginetest.c with the engine and libghostty-vt, without
#                a VM: at -O2, where a call that feeds a terminal fails when it
#                takes over 25 ms of CPU (the floods; the figures are printed),
#                then under ASan and UBSan, which only print; and
#                tests/streamtest.c: random streams, fed by the engine and to
#                the library directly, must give the same screen
#   pty          tests/ptytest.c: real programs on pseudo-terminals of the
#                engine, again without a VM and at -O2 (a pump over 25 ms of
#                CPU fails), then under ASan and UBSan; at the end no child, no
#                descriptor and no memory may be left
#   paint        tests/painttest.c: random pictures, and what a terminal shows
#                after random output, with the stand-in for cairo of
#                tests/fakecairo.c and with a real one; at -O2, where a row over
#                25 ms of CPU fails (100 with glyphs that cairo has not drawn
#                before; the figures are printed), then under ASan and UBSan.
#                With --cairo-include also the plugin's declarations of cairo
#                against cairo.h
#   glue         tests/gluetest.c: the primitives against the stand-in for the
#                VM of tests/fakevm.c, under ASan and UBSan
#   fuzz         tests/fuzz_engine.c, libFuzzer with ASan (needs clang)
#   symbols      (with --vm-build) the plugin of that tree exports the module
#                functions and the primitives, and nothing of the library; it
#                has no thread of its own (no pthread_create)
#   licences     (with --vm-build) LICENSE.ghostty-vt of that tree has a
#                section for each part that the plugin holds
#   cross-macos  (with --zig) every source of the plugin compiles for
#                aarch64 and x86_64 macOS 11
#
# The engine is compiled without the VM's headers and the glue without the
# library's: neither may include them.
#
# Options:
#   --vt LIBRARY    libghostty-vt.a; default: that of the --vm-build tree
#   --vt-include DIR  its headers (the directory of ghostty/vt.h); same default
#   --vm-build DIR  a built VM tree with -DFEATURE_PLUGIN_GHOSTTY=ON
#   --cairo LIBRARY  the real cairo of the lane paint (1.16 or later), which finds
#                   the libraries it needs next to itself; default: that of the
#                   --vm-build tree, if it has one, else the lane does without
#   --cairo-include DIR  the directory of its cairo.h
#   --font NAME     a monospaced font with accents; default: DejaVu Sans Mono
#   --zig PATH      a zig, for its C compiler and its macOS headers
#   --build DIR     where to build; default: a temporary directory, removed
#   --only LIST     comma-separated lanes; default: all that can run here
#   --fuzz-seconds N  default 30
#   --glue-rounds N   random calls of the glue; default 20000
#
# CC is the compiler, by default clang, or cc without it.  Exits 1 when a lane
# fails, 2 on a usage error.

set -e

plugin=$(cd "$(dirname "$0")/.." && pwd)
repository=$(cd "$plugin/../.." && pwd)
vt= include= vmbuild= zig= build= only= seconds=30 rounds=20000
cairo= cairoinclude= font="DejaVu Sans Mono"
all="engine pty paint glue fuzz symbols licences cross-macos"

usage() {
    echo "run-c-tests: $1" >&2
    exit 2
}

while test $# -gt 0; do
    test $# -ge 2 || usage "$1 needs a value, or is unknown"
    case $1 in
    --vt) vt=$2 ;;
    --vt-include) include=$2 ;;
    --vm-build) vmbuild=$2 ;;
    --cairo) cairo=$2 ;;
    --cairo-include) cairoinclude=$2 ;;
    --font) font=$2 ;;
    --zig) zig=$2 ;;
    --build) build=$2 ;;
    --only) only=$2 ;;
    --fuzz-seconds) seconds=$2 ;;
    --glue-rounds) rounds=$2 ;;
    *) usage "unknown option $1" ;;
    esac
    shift 2
done
for lane in $(echo "$only" | tr , ' '); do
    case " $all " in *" $lane "*) ;; *) usage "unknown lane $lane ($all)" ;; esac
done
if test -n "$vmbuild"; then
    vt=${vt:-$vmbuild/deps/ghostty-vt-out/lib/libghostty-vt.a}
    include=${include:-$(echo "$vmbuild"/deps/ghostty-vt/*/include)}
fi
test -f "$vt" || usage "no library '$vt' (--vt or --vm-build)"
test -f "$include/ghostty/vt.h" || usage "no headers in '$include' (--vt-include or --vm-build)"
if test -z "$cairo" -a -n "$vmbuild"; then
    cairo=$(find "$vmbuild/build" -name libcairo.so.2 -o -name libcairo.2.dylib | head -1)
fi
test -z "$cairo" -o -f "$cairo" || usage "no cairo '$cairo' (--cairo)"
test -z "$cairoinclude" -o -f "$cairoinclude/cairo.h" || usage "no cairo.h in '$cairoinclude' (--cairo-include)"
if test -z "$CC"; then
    if command -v clang > /dev/null; then CC=clang; else CC=cc; fi
fi
if test -z "$build"; then
    build=$(mktemp -d)
    trap 'rm -rf "$build"' EXIT
fi
mkdir -p "$build"
build=$(cd "$build" && pwd)

strict="-std=gnu99 -Wall -Wextra -Werror"
# (macOS calls sprintf deprecated)
if test $(uname) = Darwin; then strict="$strict -Wno-deprecated-declarations"; fi
sanitize="-g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all"
failing_memory="-Dmalloc=gvTestMalloc -Dcalloc=gvTestCalloc -Drealloc=gvTestRealloc"
engine_sources=$(ls "$plugin"/src/engine/*.c)
# (macOS has no LeakSanitizer: asked for, it stops the program)
test $(uname) = Darwin || export ASAN_OPTIONS=detect_leaks=1

# What the VM's headers take from its build tree
mkdir -p "$build/vm"
cat > "$build/vm/config.h" <<'EOF'
#define LSB_FIRST 1
#define SIZEOF_INT 4
#define SIZEOF_LONG 8
#define SIZEOF_LONG_LONG 8
#define SIZEOF_VOID_P 8
EOF
cat > "$build/vm/interp.h" <<'EOF'
#define VM_PROXY_MAJOR 1
#define VM_PROXY_MINOR 15
#define SQ_VI_BYTES_PER_WORD 8
#define BaseHeaderSize 8
#define BytesPerOop 8
#define BytesPerWord 8
#define IMMUTABILITY 1
#define STACKVM 1
EOF

# vm_flags unix|osx: (system directories: the VM's headers have warnings of their own)
vm_flags() {
    echo "-isystem $build/vm -isystem $repository/include -isystem $repository/include/pharovm" \
        "-isystem $repository/include/pharovm/common -isystem $repository/include/pharovm/$1 -I$plugin/include/common"
}
case $(uname) in Darwin) host=osx ;; *) host=unix ;; esac

# compile COMPILER DIRECTORY FLAGS FILE...: each FILE to an object in DIRECTORY
# (in a subshell: its variables are not those of the lanes)
compile() (
    compiler=$1 directory=$2 options=$3
    shift 3
    mkdir -p "$directory"
    for file in "$@"; do
        $compiler $options -c "$file" -o "$directory/$(basename "$file" .c).o" || exit 1
    done
)

# engine_objects DIRECTORY FLAGS [COMPILER]
engine_objects() {
    compile "${3:-$CC}" "$1" "$strict $2 -DGHOSTTY_STATIC -isystem $include -I$plugin/include/common" $engine_sources
}

lane_engine() {
    for variant in plain sanitized; do
        d=$build/engine-$variant
        if test $variant = plain; then flags=-O2 argument=limit; else flags=$sanitize argument=; fi
        engine_objects "$d" "$flags $failing_memory" &&
        compile "$CC" "$d" "$strict $flags -I$plugin/include/common" "$plugin/tests/enginetest.c" &&
        $CC $flags "$d"/*.o "$vt" -lm -o "$d/enginetest" &&
        echo "engine, $variant" &&
        "$d/enginetest" $argument || return 1
        # (without the memory that fails)
        if test $variant = plain; then streams=20000; else streams=3000; fi
        engine_objects "$d/streams" "$flags" &&
        compile "$CC" "$d/streams" "$strict $flags -DGHOSTTY_STATIC -isystem $include -I$plugin/include/common" "$plugin/tests/streamtest.c" &&
        $CC $flags "$d/streams"/*.o "$vt" -lm -o "$d/streamtest" &&
        "$d/streamtest" $streams $argument || return 1
    done
}

lane_pty() {
    for variant in plain sanitized; do
        d=$build/pty-$variant
        if test $variant = plain; then flags=-O2 argument=limit; else flags=$sanitize argument=; fi
        engine_objects "$d" "$flags $failing_memory" &&
        compile "$CC" "$d" "$strict $flags -I$plugin/include/common" "$plugin/tests/ptytest.c" "$plugin/tests/pollhost.c" &&
        $CC $flags "$d"/*.o "$vt" -lm -o "$d/ptytest" &&
        $CC $strict -O2 "$plugin/tests/ptychild.c" -o "$d/ptychild" &&
        echo "pty, $variant" &&
        "$d/ptytest" "$d/ptychild" $argument || return 1
    done
}

lane_paint() {
    if test -n "$cairoinclude"; then
        compile "$CC" "$build/paint-prototypes" "$strict -DGV_CAIRO_H -isystem $cairoinclude -I$plugin/include/common" \
            "$plugin/src/engine/gvCairo.c" "$plugin/src/engine/gvPaint.c" || return 1
        echo "paint: the declarations are those of $cairoinclude/cairo.h"
    fi
    if test -n "$cairo"; then
        cairo=$(cd "$(dirname "$cairo")" && pwd)/$(basename "$cairo")
        export LD_LIBRARY_PATH="$(dirname "$cairo")${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
        # (a fontconfig that is not the system's does not know where that has its configuration)
        if test -z "$FONTCONFIG_FILE" -a -f /etc/fonts/fonts.conf; then export FONTCONFIG_FILE=/etc/fonts/fonts.conf; fi
    else
        echo "paint: no --cairo, so only the stand-in is tried"
    fi
    # fontconfig loses some 1.5 KB once, when it reads its configuration
    mkdir -p "$build"
    echo "leak:libfontconfig" > "$build/lsan-paint"
    for variant in plain sanitized; do
        d=$build/paint-$variant
        if test $variant = plain; then flags=-O2 argument=limit; else flags=$sanitize argument=; fi
        engine_objects "$d" "$flags $failing_memory" &&
        compile "$CC" "$d" "$strict $flags -I$plugin/include/common" "$plugin/tests/painttest.c" "$plugin/tests/fakecairo.c" &&
        $CC $flags "$d"/*.o "$vt" -lm -ldl -o "$d/painttest" &&
        echo "paint, $variant" &&
        LSAN_OPTIONS="suppressions=$build/lsan-paint:print_suppressions=0" "$d/painttest" "$font" "$cairo" $argument || return 1
    done
}

lane_glue() {
    d=$build/glue
    engine_objects "$d" "$sanitize" &&
    compile "$CC" "$d" "$strict $sanitize $(vm_flags $host)" "$plugin/src/common/GhosttyPlugin.c" \
        "$plugin/tests/gluetest.c" "$plugin/tests/fakevm.c" "$plugin/tests/pollhost.c" "$plugin/tests/fakecairo.c" &&
    $CC $sanitize "$d"/*.o "$vt" -lm -o "$d/gluetest" &&
    "$d/gluetest" "$rounds"
}

lane_fuzz() {
    d=$build/fuzz
    flags=$sanitize
    # (fuzz_engine.c says why)
    if test $(uname) = Linux; then wrap="-Wl,--wrap=mmap64,--wrap=munmap"; else wrap=; fi
    engine_objects "$d" "$flags -fsanitize=fuzzer-no-link" &&
    compile "$CC" "$d" "$strict $flags -fsanitize=fuzzer-no-link -I$plugin/include/common" "$plugin/tests/fuzz_engine.c" &&
    $CC $flags -fsanitize=fuzzer $wrap "$d"/*.o "$vt" -lm -o "$d/fuzz" &&
    mkdir -p "$d/corpus" &&
    if "$d/fuzz" -max_total_time="$seconds" -max_len=4096 -timeout=20 -rss_limit_mb=2048 \
        -dict="$plugin/tests/fuzz.dict" -artifact_prefix="$d/" "$d/corpus" > "$d/log" 2>&1; then
        grep '^fuzz: \|^Done' "$d/log"
    else
        tail -60 "$d/log"
        return 1
    fi
}

lane_symbols() {
    d=$build/symbols
    mkdir -p "$d"
    library=$(find "$vmbuild/build" -name 'libGhosttyPlugin.so' -o -name 'libGhosttyPlugin.dylib' | head -1)
    test -n "$library" || { echo "no libGhosttyPlugin in $vmbuild/build"; return 1; }
    if test $host = osx; then nm -gU "$library" | awk '{ sub(/^_/, "", $3); print $3 }'
    else nm -D --defined-only "$library" | awk '{ sub(/@.*/, "", $3); print $3 }'; fi | sort > "$d/exported"
    sed -n 's/^EXPORT([^)]*) \([A-Za-z]*\)(.*);$/\1/p; s/^EXPORT(signed char) \([A-Za-z]*\) = 0;$/\1/p' \
        "$plugin/src/common/GhosttyPlugin.c" | sort > "$d/expected"
    diff "$d/expected" "$d/exported" || { echo "$library: < missing, > not expected"; return 1; }
    if { nm "$library"; nm -D "$library"; } 2> /dev/null | grep pthread_create; then echo "$library starts threads"; return 1; fi
    echo "$library exports $(wc -l < "$d/exported") names: the module functions and the primitives with their depths"
}

# What the release says it links, and a line of the text for what these parts
# took from others (the sections are those of cmake/ghostty.cmake)
lane_licences() {
    file=$(find "$vmbuild/build" -name LICENSE.ghostty-vt | head -1)
    test -n "$file" || { echo "no LICENSE.ghostty-vt in $vmbuild/build"; return 1; }
    mkdir -p "$build/licences"
    expected=$build/licences/expected
    awk -F'"' '/"name":/ { name = $4 } /"use": "linked"/ { print "==== " name }' \
        "$include/../deps/libghostty-vt-third-party.json" | tr _ - > "$expected"
    test $(wc -l < "$expected") -ge 5 || { echo "no list of the linked parts in $include/../deps"; return 1; }
    cat >> "$expected" <<'EOF'
==== libghostty-vt
Facebook, Inc            (Adam Paszke)
Unicode, Inc.
(c) 2008-2009 Bjoern Hoehrmann
1998  The Open Group
(c) Zig contributors
2005-2020 Rich Felker
EOF
    absent=0
    while read -r text; do
        grep -qiF "$text" "$file" || { echo "$file: no '$text'"; absent=1; }
    done < "$expected"
    test $absent = 0 && echo "$file: $(grep -c '^==== .* ====$' "$file") sections"
}

lane_cross_macos() {
    for target in aarch64-macos.11.0 x86_64-macos.11.0; do
        engine_objects "$build/$target" "-O2 -target $target" "$zig cc" &&
        compile "$zig cc" "$build/$target" "$strict -O2 -target $target $(vm_flags osx)" "$plugin/src/common/GhosttyPlugin.c" &&
        echo "$target: $(ls "$build/$target" | tr '\n' ' ')" || return 1
    done
}

failed=
for lane in $(echo "${only:-$all}" | tr , ' '); do
    missing=
    case $lane in
    fuzz) $CC --version 2> /dev/null | grep -q clang || missing="a clang as CC" ;;
    symbols | licences) test -n "$vmbuild" || missing=--vm-build ;;
    cross-macos) test -n "$zig" || missing=--zig ;;
    esac
    if test -n "$missing"; then
        echo "---- $lane: skipped, it needs $missing"
        if test -n "$only"; then failed="$failed $lane"; fi
        continue
    fi
    echo "---- $lane"
    if (set +e; "lane_$(echo "$lane" | tr - _)"); then
        echo "---- $lane: ok"
    else
        echo "---- $lane: FAILED"
        failed="$failed $lane"
    fi
done
if test -n "$failed"; then
    echo "run-c-tests: FAILED:$failed"
    exit 1
fi
echo "run-c-tests: ok"
