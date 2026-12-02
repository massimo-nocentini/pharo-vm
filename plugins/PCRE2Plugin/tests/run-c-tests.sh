#!/bin/sh
# run-c-tests.sh - C-level tests of the PCRE2Plugin: its engine (src/engine,
# with PCRE2 10.49 compiled for both code unit widths) and the static rules
# of its sources (SPEC.md 5.1 of the implementation; docs/PCRE2.md).
#
#   sh plugins/PCRE2Plugin/tests/run-c-tests.sh [--pcre2 DIR|ARCHIVE] [--vm-build DIR]
#       [--emsdk DIR] [--mingw-headers DIR] [--build DIR] [--only LIST] [--fuzz-seconds N]
#
# The script compiles PCRE2 itself in every lane, exactly as cmake/pcre2.cmake
# does (never upstream's CMake or scripts): the 25 library files plus a copy
# of src/pcre2_chartables.c.dist, once per width, with
# pcre2-config/private/config.h and
#   -std=c99 -O3 -g0 -fPIC -fvisibility=hidden -DHAVE_CONFIG_H -DPCRE2_STATIC
#   -DNDEBUG -DPCRE2_CODE_UNIT_WIDTH=<w>  (-D_DEFAULT_SOURCE on Linux)
# and the shared Unicode tables of cmake/pcre2.cmake (Q7): the 8-bit library
# WITHOUT src/pcre2_ucd.c, the 32-bit one WITH it and with the eleven
# -D_pcre2_<name>_32=_pcre2_<name>_8 aliases on every 32-bit file (the list
# is read from cmake/pcre2.cmake).  The strict warning set applies to the
# plugin's own files only (PCRE2 itself warns under it).  Every lane defines
# -DPC_TESTING for the engine (its test hooks); the VM build never does.
#
# Lanes (one build directory each under --build):
#
#   engine         clang -O2 -std=c99 -Wall -Wextra -pedantic -Werror
#                  -Wshorten-64-to-32 on the plugin files, tests/enginetest.c
#                  against the engine and both widths with the JIT; also
#                  measures the C stack of compiling and JIT-compiling
#                  patterns nested to the parentheses cap (SPEC 3.7)
#   engine-gcc     the same with gcc and -Wconversion (gcc has no
#                  -Wshorten-64-to-32); measures the stack too
#   engine-uchar   engine with -funsigned-char everywhere (AArch64's char)
#   engine-asan    clang -O1 -g, ASan + UBSan (-fno-sanitize-recover=all),
#                  PCRE2 included, ASAN_OPTIONS=detect_leaks=1
#   engine-nojit   -DPCRE2_PLUGIN_NO_JIT: JIT state 2 (not built)
#   engine-jitrefused  engine linked with tests/jitrefuse.c and
#                  -Wl,--wrap=mmap (every PROT_EXEC mapping refused): JIT
#                  state 1, codes compile with info[6] = 3 (Linux only)
#   engine-wasm    emcc -O2 -m64, linked with -sMEMORY64=2 -sSTACK_SIZE=8MB
#                  (the shipped wasm VMs' settings) and run under the SDK's
#                  node: JIT state 2, the Emscripten defaults; measures the
#                  shadow stack of the nested compiles; needs --emsdk
#   cross-win      compile only: clang --target=x86_64-w64-mingw32 and
#                  --target=aarch64-w64-mingw32 with the MSYS2 clangarm64
#                  headers of --mingw-headers (-nostdlibinc), -std=c99
#                  -fdeclspec -mms-bitfields -D_MT -DWIN32_LEAN_AND_MEAN
#                  -D_WIN32_WINNT=0x0600: PCRE2 both widths with the JIT and
#                  the engine (-Wall -Wextra -pedantic -Werror); no object may
#                  carry an '-export:' directive in .drectve (llvm-readobj
#                  --coff-directives; clang 18 puts
#                  '-exclude-symbols:' there for every hidden symbol, which is
#                  fine: the rule greps for '-export:', not for the section)
#   upstream       PCRE2's own tests against libraries built as the plugin's
#                  (both widths, JIT, the shared Unicode tables of Q7) plus
#                  the DFA, convert, serialize and maketables files the test
#                  programs need: src/pcre2test.c and src/pcre2_jit_test.c,
#                  with src/pcre2posix.c (8-bit), run by this script from a
#                  copy of testdata/ (never RunTest): tests 1 2 4 5 15 21 22
#                  26 27 with -8 and -32, 9 10 with -8, 11 12 with -32, 8
#                  (testoutput8-<w>-4), 17 (JIT), and the -jit runs that
#                  RunTest makes of 1 2 4 5 9 10 11 12 21 22 26 27; every
#                  output byte-identical to its expected file; pcre2_jit_test
#                  passes; nm of pcre2test shows each shared table once (_8)
#                  and no 32-bit copy, and so does nm of the plugin of
#                  --vm-build when given.  Test 23 is not run: it expects a
#                  library built without \C, and this build keeps \C (the
#                  plugin refuses it per compile with NEVER_BACKSLASH_C)
#
# Every engine lane prints "answers <name> <digest> <count>" lines: digests
# of every answer that must not depend on the JIT (statuses, offsets, info
# words but the JIT ones).  They must be equal in every lane of a run.
#
# The static rules (R), checked first:
#
#   R2  pcre2.h is included only by src/engine/pcEngine.c, pcWidth8.c and
#       pcWidth32.c among the plugin's sources (src/, include/)
#   R3  no VM header in src/engine nor include/common
#   R4  no printf, abort, exit, pcre2_jit_match, pcre2_serialize*,
#       pcre2_dfa_match, pcre2_set_callout nor pcre2_substring_* in the code
#       of the plugin's sources (comments and strings removed)
#   R6  PCRE2_DEBUG and SLJIT_DEBUG are never defined (config.h,
#       cmake/pcre2.cmake, the plugin's sources, this script's flags)
#   R10 no file of the plugin (src/, include/, tests/) includes
#       pcre2_internal.h (SPEC section 10: no pre-advance mirror)
#   V   the --pcre2 tree is the pin: the SHA256 of every file the lanes
#       compile or read (the library and test sources, the headers,
#       pcre2.h.generic, pcre2_chartables.c.dist, every file of
#       deps/sljit/sljit_src, both licences, the testdata) equal
#       tests/fixtures/pcre2-sources.sha256
#
# Options:
#   --pcre2 DIR|ARCHIVE  a PCRE2 10.49 tree, or the pinned archive
#                  (pcre2-10.49.tar.bz2, its SHA256 checked against
#                  cmake/pcre2.cmake, unpacked under --build); default: the
#                  tree the --vm-build tree fetched
#                  (<vm-build>/deps/pcre2/pcre2-10.49)
#   --vm-build DIR a configured native VM tree
#   --emsdk DIR    the Emscripten SDK (engine-wasm); default: $EMSDK;
#                  without it engine-wasm is skipped unless --only names it
#   --mingw-headers DIR  MSYS2's mingw-w64 headers, DIR/clangarm64/include
#                  (cross-win); default: $PCRE2_MINGW_HEADERS; without it
#                  cross-win is skipped unless --only names it
#   --build DIR    where to build (kept and reused); default: a temporary
#                  directory, removed at the end
#   --only LIST    comma-separated lanes and R, without blanks or empty
#                  names; default: R and every lane that can run here
#   --fuzz-seconds N  (the fuzz lane, later)
#
# Nothing is written outside the build directory.  Exits 1 when a lane or a
# rule fails, 2 on a usage error.

set -e

PCRE2_VERSION=10.49

SRCDIR=$(cd "$(dirname "$0")/.." && pwd)
REPO=$(cd "$SRCDIR/../.." && pwd)
pcre2= vmbuild= emsdk=${EMSDK:-} mingw=${PCRE2_MINGW_HEADERS:-} build= only= fuzzseconds=60
while test $# -gt 0; do
    case $1 in
    --pcre2|--vm-build|--emsdk|--mingw-headers|--build|--only|--fuzz-seconds)
        if test $# -lt 2; then
            echo "run-c-tests: $1 needs a value" >&2
            exit 2
        fi ;;
    esac
    case $1 in
    --pcre2) pcre2=$2; shift ;;
    --vm-build) vmbuild=$2; shift ;;
    --emsdk) emsdk=$2; shift ;;
    --mingw-headers) mingw=$2; shift ;;
    --build) build=$2; shift ;;
    --only) only=$2; shift ;;
    --fuzz-seconds) fuzzseconds=$2; shift ;;
    *) echo "run-c-tests: unknown option $1" >&2; exit 2 ;;
    esac
    shift
done
case $fuzzseconds in
''|*[!0-9]*) echo "run-c-tests: --fuzz-seconds takes a number, not '$fuzzseconds'" >&2; exit 2 ;;
esac

all_lanes="engine engine-gcc engine-uchar engine-asan engine-nojit engine-jitrefused engine-wasm cross-win upstream"
# selected() matches whole comma-separated names: a blank or an empty name
# would select nothing, and the run would pass with nothing run
case $only in
*[[:space:]]*|,*|*,|*,,*)
    echo "run-c-tests: --only takes names separated by commas, without blanks or empty names, not '$only'" >&2
    exit 2 ;;
esac
for name in $(echo "$only" | tr ',' ' '); do
    case " R $all_lanes " in
    *" $name "*) ;;
    *) echo "run-c-tests: unknown lane $name (R $all_lanes)" >&2; exit 2 ;;
    esac
done

selected() {
    test -z "$only" || case ",$only," in *",$1,"*) true ;; *) false ;; esac
}

failed=0

# Prints the lines of the files that are code: comments (/* */ and //) and
# preprocessor lines removed, as FILE:LINE: TEXT
code_lines() {
    awk '{ line = $0
           while (1) {
               if (incomment) { e = index(line, "*/"); if (!e) { line = ""; break }
                                line = substr(line, e + 2); incomment = 0 }
               s = index(line, "/*"); d = index(line, "//")
               if (d && (!s || d < s)) { line = substr(line, 1, d - 1); break }
               if (!s) break
               rest = substr(line, s + 2); line = substr(line, 1, s - 1); incomment = 1
               e = index(rest, "*/"); if (e) { line = line " " substr(rest, e + 2); incomment = 0 } else break
           }
           if (line ~ /^[ \t]*#/) next
           print FILENAME ":" FNR ": " line }' "$@"
}

# Strips the string and character literals of code_lines' output
no_strings() {
    sed -e 's/"\([^"\\]\|\\.\)*"/""/g' -e "s/'\\([^'\\\\]\\|\\\\.\\)*'/''/g"
}

plugin_sources() {
    find "$SRCDIR/src" "$SRCDIR/include" -type f \( -name '*.c' -o -name '*.h' -o -name '*.inc' \) | sort
}

rules() {
    sources=$(plugin_sources)
    bad=0
    # R2: pcre2.h in the three engine files only
    for f in $sources; do
        case ${f#"$SRCDIR"/} in
        src/engine/pcEngine.c|src/engine/pcWidth8.c|src/engine/pcWidth32.c)
            if ! grep -q '^#include "pcre2\.h"$' "$f"; then
                echo "R2: $f does not include pcre2.h"
                bad=1
            fi
            continue ;;
        esac
        if grep -n '#include *[<"]pcre2\(posix\)\?\.h[>"]' "$f"; then
            echo "R2: $f includes pcre2.h"
            bad=1
        fi
    done
    # R3: no VM header in the engine
    for f in $(find "$SRCDIR/src/engine" "$SRCDIR/include" -type f | sort); do
        if grep -n '#include *[<"]\(sq[A-Za-z]*\|virtualMachine\|interp\|pharovm/[A-Za-z]*\|vmCallback\|cointerp\|pharo\|exportDefinition\)\.h[>"]' "$f"; then
            echo "R3: $f includes a VM header"
            bad=1
        fi
    done
    # R4: forbidden calls and PCRE2 functions
    if code_lines $sources | no_strings \
        | grep -E '(^|[^A-Za-z0-9_])(printf|fprintf|puts|abort|exit|_exit|pcre2_jit_match[A-Za-z0-9_]*|pcre2_serialize[A-Za-z0-9_]*|pcre2_dfa_match[A-Za-z0-9_]*|pcre2_set_callout[A-Za-z0-9_]*|pcre2_substring_[A-Za-z0-9_]*)([^A-Za-z0-9_]|$)'; then
        echo "R4: a forbidden function"
        bad=1
    fi
    # R6: no PCRE2_DEBUG, no SLJIT_DEBUG
    if grep -n -E '#[ \t]*define[ \t]+(PCRE2_DEBUG|SLJIT_DEBUG)|-D(PCRE2_DEBUG|SLJIT_DEBUG)' \
            $sources "$SRCDIR/pcre2-config/private/config.h" "$REPO/cmake/pcre2.cmake" "$REPO/cmake/plugins.cmake"; then
        echo "R6: PCRE2_DEBUG or SLJIT_DEBUG is defined"
        bad=1
    fi
    if grep -n -E '^[^#]*-D(PCRE2_DEBUG|SLJIT_DEBUG)' "$SRCDIR/tests/run-c-tests.sh"; then
        echo "R6: this script defines PCRE2_DEBUG or SLJIT_DEBUG"
        bad=1
    fi
    # R10: no pcre2_internal.h in the plugin
    for f in $sources $(find "$SRCDIR/tests" -type f \( -name '*.c' -o -name '*.h' -o -name '*.inc' \) | sort); do
        if grep -n '#include *[<"][^">]*pcre2_internal\.h[>"]' "$f"; then
            echo "R10: $f includes pcre2_internal.h"
            bad=1
        fi
    done
    # V: the pin
    if test -n "$pcre2"; then
        if ! (cd "$pcre2" && sha256sum -c --quiet "$SRCDIR/tests/fixtures/pcre2-sources.sha256"); then
            echo "V: $pcre2 differs from the pinned sources"
            bad=1
        fi
        missing=$(cd "$pcre2" && find src deps/sljit/sljit_src -type f \( -name '*.c' -o -name '*.h' \) | sort \
            | while read -r f; do grep -q "  $f\$" "$SRCDIR/tests/fixtures/pcre2-sources.sha256" || echo "$f"; done)
        if test -n "$missing"; then
            echo "V: files of $pcre2 that tests/fixtures/pcre2-sources.sha256 does not pin:" $missing
            bad=1
        fi
    fi
    if test $bad = 0; then
        echo "R2 R3 R4 R6 R10${pcre2:+ V} ok"
    else
        echo "R FAILED"
        failed=1
    fi
}

# the build directory
if test -n "$build"; then
    mkdir -p "$build"
    build=$(cd "$build" && pwd)
else
    build=$(mktemp -d "${TMPDIR:-/tmp}/pctest.XXXXXX")
    trap 'rm -rf "$build"' EXIT
fi

# the PCRE2 tree: a directory, the pinned archive, or the VM tree's
if test -z "$pcre2" && test -n "$vmbuild"; then
    pcre2=$vmbuild/deps/pcre2/pcre2-$PCRE2_VERSION
fi
if test -n "$pcre2" && test -f "$pcre2"; then
    want=$(sed -n 's/^set(PHARO_PCRE2_SHA256 \([0-9a-f]*\))$/\1/p' "$REPO/cmake/pcre2.cmake")
    have=$(sha256sum "$pcre2" | cut -d' ' -f1)
    if test -z "$want" || test "$have" != "$want"; then
        echo "run-c-tests: $pcre2 is not the pinned archive (SHA256 $have, cmake/pcre2.cmake pins $want)" >&2
        exit 2
    fi
    rm -rf "$build/pcre2-src"
    mkdir -p "$build/pcre2-src"
    tar -xjf "$pcre2" -C "$build/pcre2-src"
    pcre2=$build/pcre2-src/pcre2-$PCRE2_VERSION
fi
if test -n "$pcre2"; then
    if ! test -f "$pcre2/src/pcre2_compile.c" || ! test -f "$pcre2/src/pcre2.h.generic"; then
        echo "run-c-tests: $pcre2 is not a PCRE2 source tree (no src/pcre2_compile.c)" >&2
        exit 2
    fi
    pcre2=$(cd "$pcre2" && pwd)
fi

rules_failed=0
if selected R; then
    rules
    rules_failed=$failed
fi

# the lanes to run
lanes=
for lane in $all_lanes; do
    if test -n "$only"; then
        selected $lane || continue
    else
        case $lane in
        cross-win) test -n "$mingw" || { echo "== cross-win skipped: no --mingw-headers"; continue; } ;;
        engine-wasm) test -n "$emsdk" || { echo "== engine-wasm skipped: no --emsdk"; continue; } ;;
        engine-jitrefused) test "$(uname -s)" = Linux || { echo "== engine-jitrefused skipped: Linux only"; continue; } ;;
        esac
    fi
    lanes="$lanes $lane"
done
if test -z "$lanes"; then
    if ! selected R; then
        echo "run-c-tests: --only $only selects no lane and no rule" >&2
        exit 2
    fi
    test $failed = 0 && echo "run-c-tests: all lanes passed" || echo "run-c-tests: FAILED"
    exit $failed
fi
if test $rules_failed != 0; then
    echo "run-c-tests: FAILED (the rules)"
    exit 1
fi
if test -z "$pcre2"; then
    echo "run-c-tests: --pcre2 DIR|ARCHIVE (or --vm-build) is required" >&2
    exit 2
fi

# PCRE2's sources, as cmake/pcre2.cmake lists them
pcre2_files="pcre2_auto_possess pcre2_chkdint pcre2_compile pcre2_compile_cgroup pcre2_compile_class
 pcre2_config pcre2_context pcre2_error pcre2_extuni pcre2_find_bracket pcre2_jit_compile pcre2_match
 pcre2_match_data pcre2_match_next pcre2_newline pcre2_ord2utf pcre2_pattern_info pcre2_script_run
 pcre2_string_utils pcre2_study pcre2_substitute pcre2_substring pcre2_tables pcre2_valid_utf pcre2_xclass"
listed=$(echo $pcre2_files | tr ' ' '\n' | sed 's/$/.c/' | sort | tr '\n' ' ')
cmake_listed=$(awk '/^foreach\(pharo_pcre2_file IN ITEMS$/ { on = 1; next } on && /\)$/ { sub(/\)$/, ""); print; on = 0 } on' \
    "$REPO/cmake/pcre2.cmake" | tr ' ' '\n' | grep '\.c$' | sort | tr '\n' ' ')
if test "$listed" != "$cmake_listed"; then
    echo "run-c-tests: the PCRE2 files of this script and of cmake/pcre2.cmake differ:" >&2
    echo "  here:  $listed" >&2
    echo "  cmake: $cmake_listed" >&2
    exit 1
fi
# the shared Unicode tables (Q7): the aliases of cmake/pcre2.cmake
ucd_names=$(awk '/^set\(pharo_pcre2_ucd_shared$/ { on = 1; next } on { if (sub(/\)$/, "")) { print; exit } print }' \
    "$REPO/cmake/pcre2.cmake" | tr -s ' \n' '  ')
aliases=
for n in $ucd_names; do
    aliases="$aliases -D_pcre2_${n}_32=_pcre2_${n}_8"
done
if test "$(echo $ucd_names | wc -w)" != 11; then
    echo "run-c-tests: cmake/pcre2.cmake's pharo_pcre2_ucd_shared does not list 11 names: $ucd_names" >&2
    exit 1
fi

gen=$build/pcre2-gen
mkdir -p "$gen"
cp "$pcre2/src/pcre2.h.generic" "$gen/pcre2.h"
cp "$pcre2/src/pcre2_chartables.c.dist" "$gen/pcre2_chartables.c"

engine_files="pcEngine pcWidth8 pcWidth32 pcTrack pcTable pcClock"
case $(uname -s) in
Linux) linuxdefs=-D_DEFAULT_SOURCE ;;
*) linuxdefs= ;;
esac
pcre2flags="-std=c99 -O3 -g0 -fvisibility=hidden -DHAVE_CONFIG_H -DPCRE2_STATIC -DNDEBUG"
pcre2inc="-I$SRCDIR/pcre2-config/private -I$gen -I$pcre2/src"
enginc="-I$SRCDIR/include/common -I$gen"
strict="-Wall -Wextra -pedantic -Werror"
asan="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

# compile DIR CC "FLAGS" SOURCE...: each source into DIR/<name>.o, in
# parallel; the objects in $objects
compile() {
    cdir=$1 ccompiler=$2 cflags=$3
    shift 3
    objects=
    pids=
    mkdir -p "$cdir"
    for source in "$@"; do
        object=$cdir/$(basename "$source" .c).o
        $ccompiler $cflags -c "$source" -o "$object" &
        pids="$pids $!"
        objects="$objects $object"
    done
    cstatus=0
    for pid in $pids; do
        wait $pid || cstatus=1
    done
    return $cstatus
}

# pcre2_build DIR CC "EXTRA FLAGS" [FILES]: both libraries into DIR/8 and
# DIR/32, the objects in $pcre2_objects; FILES defaults to the 25 files
pcre2_build() {
    pdir=$1 pcc=$2 pextra=$3 pfiles=${4:-$pcre2_files}
    psources=
    for f in $pfiles; do
        psources="$psources $pcre2/src/$f.c"
    done
    compile "$pdir/8" "$pcc" "$pcre2flags $pextra $pcre2inc -DPCRE2_CODE_UNIT_WIDTH=8" \
        $psources "$gen/pcre2_chartables.c" || return 1
    pcre2_objects=$objects
    compile "$pdir/32" "$pcc" "$pcre2flags $pextra $pcre2inc -DPCRE2_CODE_UNIT_WIDTH=32 $aliases" \
        $psources "$pcre2/src/pcre2_ucd.c" "$gen/pcre2_chartables.c" || return 1
    pcre2_objects="$pcre2_objects $objects"
}

engine_sources() {
    for f in $engine_files; do
        echo "$SRCDIR/src/engine/$f.c"
    done
}

# lane_build NAME CC "OPT" "STRICT" "PCRE2 EXTRA" "LINK" OUTPUT
lane_build() {
    name=$1 ccc=$2 opt=$3 strictness=$4 pextra=$5 link=$6 output=$7
    dir=$build/$name
    pcre2_build "$dir/pcre2" "$ccc" "$pextra" || return 1
    all=$pcre2_objects
    compile "$dir/engine" "$ccc" "-std=c99 $opt $strictness -DPC_TESTING -DPCRE2_STATIC $enginc" \
        $(engine_sources) || return 1
    all="$all $objects"
    compile "$dir" "$ccc" "-std=c99 $opt $strictness -DPC_TESTING -DPCRE2_STATIC $enginc" \
        "$SRCDIR/tests/enginetest.c" $extra_test_sources || return 1
    $ccc $opt $link -o "$dir/$output" $objects $all
}

answers=
answers_lane=
# lane_run NAME COMMAND...: runs a lane's test and compares its answers
lane_run() {
    name=$1
    shift
    echo "== $name"
    log=$build/$name/run.log
    start=$(date +%s)
    rstatus=0
    "$@" > "$log" 2>&1 || rstatus=$?
    grep -v '^answers ' "$log" | grep -E '^(--|FAILED|[0-9]+ checks)' || true
    mine=$(grep '^answers ' "$log" || true)
    if test -z "$mine"; then
        echo "-- no answers printed"
        rstatus=1
    elif test -z "$answers"; then
        answers=$mine
        answers_lane=$name
        echo "-- $(echo "$mine" | tr '\n' ' ')"
    elif test "$mine" != "$answers"; then
        echo "-- the answers differ from $answers_lane's:"
        echo "   $answers_lane: $answers"
        echo "   $name: $mine"
        rstatus=1
    else
        echo "-- answers equal to $answers_lane's"
    fi
    if test $rstatus = 0; then
        echo "== $name: ok ($(( $(date +%s) - start )) s; log $log)"
    else
        tail -n 20 "$log"
        echo "== $name: FAILED (log $log)"
        failed=1
    fi
}

engine_lane() {
    name=$1
    case $name in
    engine) set -- clang -O2 "$strict -Wshorten-64-to-32" "$linuxdefs -fPIC" -lpthread 0 --measure-stack ;;
    engine-gcc) set -- gcc -O2 "$strict -Wconversion" "$linuxdefs -fPIC" -lpthread 0 --measure-stack ;;
    engine-uchar) set -- clang "-O2 -funsigned-char" "$strict -Wshorten-64-to-32" "$linuxdefs -fPIC -funsigned-char" \
        -lpthread 0 --measure-stack ;;
    engine-asan) set -- clang "-O1 -g $asan" "$strict" "$linuxdefs -fPIC $asan" "$asan -lpthread" 0 "" ;;
    engine-nojit) set -- clang -O2 "$strict -Wshorten-64-to-32" "$linuxdefs -fPIC -DPCRE2_PLUGIN_NO_JIT" -lpthread 2 \
        --measure-stack ;;
    engine-jitrefused) set -- clang -O2 "$strict -Wshorten-64-to-32" "$linuxdefs -fPIC" "-lpthread -Wl,--wrap=mmap" 1 \
        --measure-stack ;;
    engine-wasm)
        if test -z "$emsdk" || ! test -x "$emsdk/upstream/emscripten/emcc"; then
            echo "== engine-wasm: FAILED: --emsdk DIR with upstream/emscripten/emcc is required"
            failed=1
            return 0
        fi
        set -- "$emsdk/upstream/emscripten/emcc" "-O2 -m64" "$strict -Wshorten-64-to-32" -m64 \
            "-sMEMORY64=2 -sSTACK_SIZE=8MB -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=2GB -sENVIRONMENT=node" 2 \
            --measure-stack ;;
    esac
    lcc=$1 lopt=$2 lstrict=$3 lpextra=$4 llink=$5 ljit=$6 lmeasure=$7
    extra_test_sources=
    output=enginetest
    runner=
    case $name in
    engine-jitrefused) extra_test_sources=$SRCDIR/tests/jitrefuse.c ;;
    engine-wasm)
        output=enginetest.js
        runner=$(ls -d "$emsdk"/node/*/bin/node 2>/dev/null | sort -V | tail -n 1)
        if ! test -x "$runner"; then
            echo "== engine-wasm: FAILED: no node in $emsdk/node"
            failed=1
            return 0
        fi ;;
    esac
    mkdir -p "$build/$name"
    t0=$(date +%s)
    if ! lane_build "$name" "$lcc" "$lopt" "$lstrict" "$lpextra" "$llink" $output > "$build/$name/build.log" 2>&1; then
        echo "== $name"
        cat "$build/$name/build.log"
        echo "== $name: FAILED (build)"
        failed=1
        return 0
    fi
    echo "-- $name: built in $(( $(date +%s) - t0 )) s"
    lane_run "$name" $runner "$build/$name/$output" --expect-jit "$ljit" $lmeasure
}

cross_win_lane() {
    echo "== cross-win"
    if test -z "$mingw" || ! test -f "$mingw/clangarm64/include/windows.h"; then
        echo "== cross-win: FAILED: --mingw-headers DIR with DIR/clangarm64/include/windows.h is required"
        failed=1
        return 0
    fi
    readobj=$(command -v llvm-readobj || ls /usr/bin/llvm-readobj-* 2>/dev/null | sort -V | tail -n 1)
    if test -z "$readobj"; then
        echo "== cross-win: FAILED: no llvm-readobj (for --coff-directives)"
        failed=1
        return 0
    fi
    ok=1
    for target in x86_64-w64-mingw32 aarch64-w64-mingw32; do
        dir=$build/cross-win/$target
        win="--target=$target -nostdlibinc -isystem $mingw/clangarm64/include -fdeclspec -mms-bitfields -D_MT
 -DWIN32_LEAN_AND_MEAN -D_WIN32_WINNT=0x0600"
        mkdir -p "$dir"
        if ! { pcre2_build "$dir/pcre2" clang "$win" && all=$pcre2_objects &&
            compile "$dir/engine" clang "-std=c99 -O2 $win $strict -DPCRE2_STATIC $enginc" $(engine_sources) &&
            all="$all $objects"; } > "$dir/build.log" 2>&1; then
            cat "$dir/build.log"
            echo "-- $target: FAILED (compile)"
            ok=0
            continue
        fi
        nobj=$(echo $all | wc -w)
        warnings=$(grep -c 'warning:' "$dir/build.log" || true)
        exports=
        for o in $all; do
            if "$readobj" --coff-directives "$o" | grep -q -- '-export:'; then
                exports="$exports $(basename "$o")"
            fi
        done
        if test -n "$exports"; then
            echo "-- $target: FAILED: '-export:' in .drectve of" $exports
            ok=0
        else
            echo "-- $target: $nobj objects (both widths with the JIT, the engine), $warnings warnings, no -export:"
        fi
    done
    if test $ok = 1; then
        echo "== cross-win: ok"
    else
        echo "== cross-win: FAILED"
        failed=1
    fi
}

# PCRE2's own tests (see the header) against libraries built as the plugin's
upstream_lane() {
    echo "== upstream"
    dir=$build/upstream
    t0=$(date +%s)
    mkdir -p "$dir"
    files31="$pcre2_files pcre2_dfa_match pcre2_convert pcre2_serialize pcre2_maketables"
    # the programs need unistd.h (isatty), which the library itself does not
    progflags="-std=c99 -O2 -g0 -DHAVE_CONFIG_H -DHAVE_UNISTD_H -DPCRE2_STATIC $linuxdefs $pcre2inc"
    if ! { pcre2_build "$dir/pcre2" clang "$linuxdefs -fPIC" "$files31" && libs=$pcre2_objects &&
        compile "$dir/posix" clang "$pcre2flags $linuxdefs $pcre2inc -DPCRE2_CODE_UNIT_WIDTH=8" \
            "$pcre2/src/pcre2posix.c" && libs="$libs $objects" &&
        compile "$dir/prog" clang "$progflags" "$pcre2/src/pcre2test.c" "$pcre2/src/pcre2_jit_test.c" &&
        clang -o "$dir/pcre2test" "$dir/prog/pcre2test.o" $libs -lpthread &&
        clang -o "$dir/pcre2_jit_test" "$dir/prog/pcre2_jit_test.o" $libs -lpthread; } > "$dir/build.log" 2>&1; then
        cat "$dir/build.log"
        echo "== upstream: FAILED (build)"
        failed=1
        return 0
    fi
    echo "-- built in $(( $(date +%s) - t0 )) s: $(echo $libs | wc -w) library objects"
    ok=1
    # the shared Unicode tables (Q7): one definition each, no 32-bit copy
    nmcheck() {
        what=$1 syms=$2
        bad=
        for n in $ucd_names; do
            c8=$(echo "$syms" | grep -c " _pcre2_${n}_8\$" || true)
            c32=$(echo "$syms" | grep -c " _pcre2_${n}_32\$" || true)
            if test "$c8" != 1 || test "$c32" != 0; then
                bad="$bad $n($c8,$c32)"
            fi
        done
        if ! echo "$syms" | grep -q ' _pcre2_dummy_ucd_record_32$'; then
            bad="$bad dummy_ucd_record_32(missing)"
        fi
        if test -n "$bad"; then
            echo "-- nm $what: FAILED:$bad"
            ok=0
        else
            echo "-- nm $what: the $(echo $ucd_names | wc -w) shared tables are defined once (_8), no _32 copy," \
                "_pcre2_dummy_ucd_record_32 kept"
        fi
    }
    nmcheck pcre2test "$(nm "$dir/pcre2test" | grep -E ' [A-Za-z] _pcre2_(ucd|unicode|dummy)')"
    if test -n "$vmbuild" && test -f "$vmbuild/build/vm/libPCRE2Plugin.so"; then
        nmcheck libPCRE2Plugin.so "$(nm "$vmbuild/build/vm/libPCRE2Plugin.so" | grep -E ' [A-Za-z] _pcre2_(ucd|unicode|dummy)')"
    fi
    # pcre2test, from a copy of testdata
    run=$dir/run
    rm -rf "$run"
    mkdir -p "$run/out"
    cp -R "$pcre2/testdata" "$run/testdata"
    cp "$run/testdata/testbtables" "$run/"
    ntests=0
    one() {
        w=$1 t=$2 opt=$3 expected=$4
        out=$run/out/testoutput$t-$w$opt
        rc=0
        (cd "$run" && "$dir/pcre2test" -q -$w $opt "testdata/testinput$t" "$out") > "$out.log" 2>&1 || rc=$?
        if test $rc = 0 && test "$t" = 2; then
            (cd "$run" && "$dir/pcre2test" -q -$w $opt -error -80,-62,-2,-1,0,100,101,191,300 >> "$out") \
                >> "$out.log" 2>&1 || rc=$?
        fi
        ntests=$((ntests + 1))
        if test $rc != 0; then
            echo "-- test $t -$w $opt: FAILED: pcre2test exits $rc ($out.log)"
            ok=0
        elif ! cmp -s "$run/testdata/$expected" "$out"; then
            echo "-- test $t -$w $opt: FAILED: differs from $expected:"
            diff -u "$run/testdata/$expected" "$out" | head -n 20
            ok=0
        fi
    }
    for w in 8 32; do
        linksize=0
        "$dir/pcre2test" -$w -C linksize > /dev/null 2>&1 || linksize=$?
        for t in 1 2 4 5 15 21 22 26 27 9 10 11 12 8 17; do
            case $w:$t in
            32:9|32:10|8:11|8:12) continue ;;
            esac
            expected=testoutput$t
            case $t in
            11|12|22) expected=testoutput$t-$w ;;
            8) expected=testoutput8-$w-$linksize ;;
            esac
            one $w $t "" $expected
            case $t in
            1|2|4|5|9|10|11|12|21|22|26|27) one $w $t -jit $expected ;;
            esac
        done
    done
    echo "-- pcre2test: $ntests runs (LINK_SIZE $linksize for -32, test 8 against testoutput8-8-4 and -32-4)"
    jrc=0
    "$dir/pcre2_jit_test" > "$dir/jit_test.log" 2>&1 || jrc=$?
    if test $jrc = 0 && grep -q 'successfully passed' "$dir/jit_test.log" && ! grep -qi 'fail' "$dir/jit_test.log"; then
        echo "-- pcre2_jit_test: $(grep 'successfully passed' "$dir/jit_test.log" | head -n 1)"
    else
        echo "-- pcre2_jit_test: FAILED (exit $jrc, $dir/jit_test.log)"
        tail -n 10 "$dir/jit_test.log"
        ok=0
    fi
    if test $ok = 1; then
        echo "== upstream: ok ($(( $(date +%s) - t0 )) s)"
    else
        echo "== upstream: FAILED"
        failed=1
    fi
}

export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=1} UBSAN_OPTIONS=${UBSAN_OPTIONS:-print_stacktrace=1}
for name in $lanes; do
    case $name in
    cross-win) cross_win_lane ;;
    upstream) upstream_lane ;;
    *) engine_lane $name ;;
    esac
done

if test $failed = 0; then
    echo "run-c-tests: all lanes passed"
else
    echo "run-c-tests: FAILED"
fi
exit $failed
