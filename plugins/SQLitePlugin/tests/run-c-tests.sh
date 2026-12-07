#!/bin/sh
# run-c-tests.sh - C-level tests of the SQLitePlugin: its engine (src/engine,
# with SQLite 3.54.1, the amalgamation's sqlite3.c) and the static rules of
# its sources (SPEC.md 5.1 of the implementation; docs/SQLite.md).
#
#   sh plugins/SQLitePlugin/tests/run-c-tests.sh --sqlite DIR|ARCHIVE
#       [--sqlite-src DIR|ARCHIVE] [--vm-build DIR] [--emsdk DIR]
#       [--mingw-headers DIR] [--build DIR] [--only LIST] [--fuzz-seconds N]
#       [--glue-rounds N]
#
# The script compiles sqlite3.c itself in every lane, exactly as
# cmake/sqlite.cmake does (never a build system of the archives): one
# translation unit with the options of the block set(pharo_sqlite_options
# ...) of cmake/sqlite.cmake, read from that file (rule R6), and
#   -std=c99 -O2 -g0 -fPIC -fvisibility=hidden
# (sanitizer lanes add their flags; the uchar lane -funsigned-char).  The
# strict warning set applies to the plugin's own files only (SQLite warns
# under -Wextra): -Wall -Wextra -pedantic -Werror with -Wshorten-64-to-32
# for clang, -Wconversion for gcc.  Every lane defines -DSL_TESTING for the
# engine (its test hooks); the VM build never does.  An object of sqlite3.c
# is reused from the build directory while its compiler, flags and source
# are the same (a stamp file next to it).
#
# Every lane that links the engine links the callback kit's core too
# (plugins/CallbackKit: src/core, and src/coro natively; its glue with the
# plugin's glue), which slCallback.c's cbk_call needs.
#
# Lanes (one build directory each under --build):
#
#   engine         clang -O2, tests/enginetest.c against the engine + sqlite3.c,
#                  with --measure (work package 4's measurements, printed)
#   engine-gcc     the same with gcc and -Wconversion
#   engine-uchar   engine with -funsigned-char everywhere (AArch64's char)
#   engine-asan    clang -O1 -g, ASan + UBSan (-fno-sanitize-recover=all),
#                  sqlite3.c included, ASAN_OPTIONS=detect_leaks=1
#   engine-wasm    emcc -m64 (the shipped VMs' ABI): sqlite3.c at -Os -g0 as
#                  cmake/sqlite.cmake compiles it on Emscripten, the engine at
#                  -O2 with the strict set, linked with -sMEMORY64=2
#                  -sSTACK_SIZE=8MB -Wl,--stack-first (the VMs' settings) and
#                  run under the SDK's node twice: with NODERAWFS (the node
#                  VM's file system, files under --build) and with MEMFS (the
#                  web VM's, files under /tmp); the wasm defaults and clamps
#                  apply; the answers must equal the native lanes'; the
#                  NODERAWFS run adds --measure (lane 88's slice query);
#                  needs --emsdk
#   stack-native   tests/stacktest.c (clang -O2, sqlite3.c as the engine
#                  lane): the deep SQL shapes of SPEC 5.1 at the native
#                  clamps, each on a thread with a 2 MiB stack under a guard
#                  page (peaks printed); every case answers or fails cleanly;
#                  then the control (a LIKE of 24,999 '%a' pairs at SQLite's
#                  own defaults) must kill the process with a signal
#   stack-wasm     the same, built as engine-wasm (sqlite3.c at -Os) and run
#                  under the SDK's node --liftoff-only --stack-size=900 (the
#                  browsers' worker model): the cases at the wasm clamps,
#                  then the control (6,000 pairs) must trap with a
#                  RangeError; needs --emsdk
#   fuzzcheck      (--sqlite-src) SQLite's test/fuzzcheck.c over
#                  test/fuzzdata1.db .. fuzzdata8.db (46,391 cases plus query
#                  invariants), the harness files listed by main.mk's
#                  FUZZCHECK_SRC, test/fuzzcheck.c and fuzzinvariants.c
#                  copied and patched with tests/fixtures/fuzzcheck-casts.patch
#                  (U1 3.8), built twice: with upstream's FUZZCHECK_OPT (read
#                  from main.mk, sqlite3.c compiled with them) and with the
#                  plugin's options (the engine lanes' sqlite3.o; the harness
#                  gets SQLITE_OSS_FUZZ, SQLITE_STATIC_RANDOMJSON and
#                  SQLITE_DECIMAL_MAX_DIGIT=1000, which only it reads);
#                  natively (clang -O2) and, with --emsdk, in wasm (NODERAWFS):
#                  each run must print "0 errors out of 46391 tests"
#   sessionfuzz    (--sqlite-src) test/sessionfuzz.c (it includes sqlite3.c
#                  and turns SQLITE_DEBUG on) with the plugin's options and
#                  -DOMIT_ZLIB (the corpus is stored uncompressed), run over
#                  test/sessionfuzz-data1.db (339 changesets) natively and
#                  in wasm: "0 crashes", exit 0
#   speedtest1     (--sqlite-src) test/speedtest1.c with the engine lanes'
#                  sqlite3.o and tests/fixtures/speedtest1-shim.c (a stub of
#                  the deprecated sqlite3_trace, which --trace alone calls):
#                  --testset main,cte,rtree/20,orm,fp,json,star,app --verify
#                  --nosync on a file database, natively and in wasm; exit 0,
#                  and the verification hashes of the two must be equal;
#                  times printed, never compared (rtree at 20 %: its two
#                  verification queries take 64 s each at 100 %)
#   cross-win      compile only: clang --target=x86_64-w64-mingw32 and
#                  --target=aarch64-w64-mingw32 with the MSYS2 clangarm64
#                  headers of --mingw-headers (-nostdlibinc), -std=c99
#                  -fdeclspec -mms-bitfields -D_MT -DWIN32_LEAN_AND_MEAN
#                  -D_WIN32_WINNT=0x0600, tests/fixtures/pthread_time.h for
#                  winpthreads' missing header: sqlite3.c and the engine
#                  (the strict set on the engine); no object may carry an
#                  '-export:' directive in .drectve (llvm-readobj
#                  --coff-directives): SQLITE_API stays empty, so nothing of
#                  SQLite is dllexported.  With --vm-build, also the glue
#                  against the VM's Windows headers (sqPlatformSpecific.h
#                  includes windows.h), as a DLL (its object must export
#                  exactly the 86 names: 4 module functions, 41 primitives,
#                  41 accessor depths) and builtin (no '-export:'), with
#                  -Wall -Wextra -Werror
#   glue           (needs --vm-build) the glue against the VM's headers:
#                  clang -Wall -Werror, -std=gnu99 and gnu11, shared and
#                  builtin, each also after tests/windowsNames.h (windows.h's
#                  type names); cmake/emscripten/genPrimitiveTable.cmake must
#                  parse its table (41 trampolines); with --emsdk the glue is
#                  also compiled by emcc -m64 -std=gnu99 for the builtin
#                  plugin; then tests/gluetest.c + tests/fakevm.c with the
#                  glue, the engine and sqlite3.c under ASan + UBSan, as a
#                  shared plugin and as a builtin one
#                  (-DSQUEAK_BUILTIN_PLUGIN), --glue-rounds random calls
#   symbols        (needs --vm-build) libSQLitePlugin.so linked as cmake links
#                  it (sqlite3.c hidden, the engine hidden by SL_API, the glue
#                  with the default visibility): nm -D --defined-only shows
#                  exactly the 86 names and nothing of sqlite3_,
#                  sqlite3session_, sqlite3changeset_, sqlite3changegroup_ or
#                  sl_; nm -D --undefined-only no sqlite3 and no pthread_
#                  name but the callback kit's pthread_self and pthread_equal
#                  (its thread check, R-K8); the highest GLIBC_ version it needs is at most 2.38;
#                  the same checks on the --vm-build tree's own
#                  build/vm/libSQLitePlugin.so when it has one
#   fuzz           tests/fuzz_engine.c with clang -fsanitize=fuzzer,address,
#                  undefined (sqlite3.c and the engine instrumented with
#                  fuzzer-no-link): first every input of tests/fixtures/fuzz
#                  (regressions, when the directory exists), then
#                  --fuzz-seconds of fuzzing; any crash, leak, sanitizer
#                  report or broken invariant fails
#
# Every engine lane prints "answers <name> <digest> <count>" lines: digests
# of every answer that must not depend on the platform.  They must be equal
# in every lane of a run.
#
# The static rules (R), checked first:
#
#   R1  the glue (src/common/SQLitePlugin.c) calls only the proxy functions
#       of SPEC 3.2 (methodArgumentCount stackValue primitiveFailFor
#       methodReturnValue isIntegerObject integerValueOf integerObjectOf
#       isBytes isWords byteSizeOf firstIndexableField fetchClassOf
#       isOopImmutable instantiateClassindexableSize
#       storePointerofObjectwithValue classArray classString classByteArray
#       nilObject trueObject falseObject getThisSessionID majorVersion
#       minorVersion failed classLargePositiveInteger
#       classLargeNegativeInteger classFloat isFloatObject floatValueOf
#       slotSizeOf fetchPointerofObject floatObjectOf, and isMemberOf for
#       the exact classes the proxy has no accessor for: WordArray,
#       ByteSymbol, WideString, WideSymbol), floatObjectOf exactly
#       once and on the line of the isSmallFloatValue test (it allocates in
#       eden otherwise); never malloc, calloc, realloc, free, alloca, getenv,
#       printf, fprintf, nor the eden-only allocators
#       signed64BitIntegerFor, positive64BitIntegerFor, stringForCString,
#       methodReturnString, clone, pushRemappableOop
#   R2  sqlite3.h is included only by src/engine/slPrivate.h among the
#       plugin's sources (src/, include/), and sqlite3ext.h by none
#   R3  no VM header in src/engine nor include/common
#   R5  the 41 primitives (SPEC 3.10's 34, the four registrations and the
#       callback kit's three of Phase 2 SPEC 4.5 and 4.6) are declared, defined (the
#       kit's by CBK_PRIMITIVES), in the
#       builtin table (45 rows with the module functions) and have an
#       accessor depth variable; the depth in the table equals the
#       variable's: 1 for primitiveBind, primitiveChangesetCombine and
#       primitiveChangesetApply, 2 for primitivePrepare, primitiveStep and
#       primitiveCallbackResume
#       (their op argument), 0 for the others
#   R4  none of sqlite3_column_text16 sqlite3_column_bytes16
#       sqlite3_bind_text16 SQLITE_STATIC printf fprintf puts abort exit
#       _exit sqlite3_load_extension sqlite3_interrupt sqlite3_busy_timeout
#       sqlite3_close_v2 in the code of the plugin's sources (comments and
#       strings removed), except one sqlite3_interrupt in
#       src/engine/slCallback.c on a line marked "R4:" (a failed collation
#       in the sorter, Phase 2 SPEC 4.4) and one sqlite3_close_v2 on a line marked
#       "R4:" (the close fallback of SPEC 3.5)
#   R6  the option list (read from cmake/sqlite.cmake: the lanes use it)
#       holds every always-defined option of SPEC 2.2 and none of the
#       never-defined ones; no plugin source defines an SQLITE_ option and
#       cmake/plugins.cmake passes none
#   R7  src/common holds exactly one .c file, SQLitePlugin.c
#   R10 sqlite3_db_config, sqlite3_config and sqlite3session_object_config
#       are named only in src/engine/slEngine.c (typed wrappers)
#   R14 sqlite3_create_function(_v2), sqlite3_create_window_function and
#       sqlite3_create_collation(_v2) are named only in src/engine/slFunc.c
#       (the plugin's C functions) and src/engine/slCallback.c (the image's)
#   R13 no function that holds the marker "R13: owned by SQLite" calls
#       sqlite3_free (a buffer given to SQLite is SQLite's, whatever it
#       answers)
#   V   the --sqlite tree is the pin: the SHA256 of sqlite3.c, sqlite3.h
#       and sqlite3ext.h equal tests/fixtures/sqlite-sources.sha256; with
#       --sqlite-src, so do those of every file of that tree the lanes
#       compile or read (the lines "src/...")
#
# Options:
#   --sqlite DIR|ARCHIVE  an SQLite 3.54.1 amalgamation directory, or the
#                  pinned archive (sqlite-amalgamation-3540100.zip, its SHA256
#                  checked against cmake/sqlite.cmake, unpacked under --build);
#                  default: the tree the --vm-build tree fetched
#   --sqlite-src DIR|ARCHIVE  the full source tree, or its archive
#                  sqlite-src-3540100.zip (SHA256 pinned below, unpacked once
#                  under --build): the lanes fuzzcheck, sessionfuzz and
#                  speedtest1, which are skipped without it
#   --vm-build DIR a configured native VM tree
#   --emsdk DIR    the Emscripten SDK (engine-wasm); default: $EMSDK; without
#                  it engine-wasm is skipped unless --only names it
#   --mingw-headers DIR  MSYS2's mingw-w64 headers, DIR/clangarm64/include
#                  (cross-win); default: $SQLITE_MINGW_HEADERS; without it
#                  cross-win is skipped unless --only names it
#   --build DIR    where to build (kept and reused); default: a temporary
#                  directory, removed at the end
#   --only LIST    comma-separated lanes and R, without blanks or empty
#                  names; default: R and every lane that can run here
#   --fuzz-seconds N  seconds of fuzzing (lane fuzz); default 60
#   --glue-rounds N  random calls of gluetest (lane glue); default 100000
#
# Nothing is written outside the build directory.  Exits 1 when a lane or a
# rule fails, 2 on a usage error.

set -e

SQLITE_VERSION=3.54.1
SQLITE_DIGITS=3540100
# sqlite-src-3540100.zip (14,899,528 bytes), the archive whose SHA3-256
# sqlite.org publishes (verified when it was downloaded, SPEC DEFAULT-24)
SQLITE_SRC_SHA256=387e7f6cad4797b17848c07d453dc6606917bb356a6cfe5a3abafd38c240c71b

SRCDIR=$(cd "$(dirname "$0")/.." && pwd)
REPO=$(cd "$SRCDIR/../.." && pwd)
sqlite= sqlitesrc= vmbuild= emsdk=${EMSDK:-} mingw=${SQLITE_MINGW_HEADERS:-} build= only= fuzzseconds=60
glerounds=100000
while test $# -gt 0; do
    case $1 in
    --sqlite|--sqlite-src|--vm-build|--emsdk|--mingw-headers|--build|--only|--fuzz-seconds|--glue-rounds)
        if test $# -lt 2; then
            echo "run-c-tests: $1 needs a value" >&2
            exit 2
        fi ;;
    esac
    case $1 in
    --sqlite) sqlite=$2; shift ;;
    --sqlite-src) sqlitesrc=$2; shift ;;
    --vm-build) vmbuild=$2; shift ;;
    --emsdk) emsdk=$2; shift ;;
    --mingw-headers) mingw=$2; shift ;;
    --build) build=$2; shift ;;
    --only) only=$2; shift ;;
    --fuzz-seconds) fuzzseconds=$2; shift ;;
    --glue-rounds) glerounds=$2; shift ;;
    *) echo "run-c-tests: unknown option $1" >&2; exit 2 ;;
    esac
    shift
done
case $fuzzseconds in
''|*[!0-9]*) echo "run-c-tests: --fuzz-seconds takes a number, not '$fuzzseconds'" >&2; exit 2 ;;
esac
case $glerounds in
''|*[!0-9]*) echo "run-c-tests: --glue-rounds takes a number, not '$glerounds'" >&2; exit 2 ;;
esac

all_lanes="engine engine-gcc engine-uchar engine-asan engine-wasm stack-native stack-wasm"
all_lanes="$all_lanes fuzzcheck sessionfuzz speedtest1 cross-win glue symbols fuzz"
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

# The options of cmake/sqlite.cmake, one per line (rule R6)
cmake_options() {
    awk '/^set\(pharo_sqlite_options$/ { on = 1; next } on && /^\)/ { exit } on { print $1 }' "$REPO/cmake/sqlite.cmake"
}
always_options="SQLITE_THREADSAFE=0 SQLITE_DEFAULT_MEMSTATUS=1 SQLITE_MAX_EXPR_DEPTH=1000 SQLITE_MAX_MMAP_SIZE=0
 SQLITE_OMIT_LOAD_EXTENSION"
never_options="SQLITE_DEFAULT_MEMSTATUS=0 SQLITE_MAX_EXPR_DEPTH=0 SQLITE_OMIT_PROGRESS_CALLBACK SQLITE_OMIT_UTF16
 SQLITE_OMIT_JSON SQLITE_OMIT_DECLTYPE SQLITE_ENABLE_STMT_SCANSTATUS SQLITE_DEBUG SQLITE_DEFAULT_UNIX_VFS"

# The primitives (SPEC 3.10) and the module functions
primitives="primitiveBackupInit primitiveBackupStep primitiveBind primitiveBlobInfo primitiveBlobOpen
 primitiveBlobRead primitiveBlobWrite primitiveChangesetApply primitiveChangesetCombine primitiveChangesetDecode
 primitiveChangesetInvert primitiveConnectionInfo primitiveDbConfig primitiveDeserialize primitiveErrorString
 primitiveInfo primitiveLastError primitiveOpen primitivePrepare primitiveRelease primitiveReleaseAll
 primitiveReset primitiveSerialize primitiveSessionAttach primitiveSessionChangeset primitiveSessionConfig
 primitiveSessionCreate primitiveSetHeapLimit primitiveSetLimit primitiveStatementInfo primitiveStatistics
 primitiveStep primitiveUtf8Count primitiveUtf8Encode
 primitiveCreateFunction primitiveCreateCollation primitiveSetAuthorizer primitiveSetProgress
 primitiveCallbackClose primitiveCallbackInfo primitiveCallbackResume"
# the primitives that read objects one level down (accessor depth 1)
deep_primitives="primitiveBind primitiveChangesetApply primitiveChangesetCombine"
# the callback-capable ones (accessor depth 2: op, its slots, op.buffers' slots)
kit_primitives="primitivePrepare primitiveStep primitiveCallbackResume"
module_functions="getModuleName initialiseModule setInterpreter shutdownModule"

# The names a shared libSQLitePlugin exports, one per line
exported_names() {
    for n in $module_functions $primitives; do
        echo "$n"
    done
    for n in $primitives; do
        echo "${n}AccessorDepth"
    done
}

rules() {
    sources=$(plugin_sources)
    bad=0
    glue=$SRCDIR/src/common/SQLitePlugin.c
    # R1: the proxy functions of the glue
    allowed="methodArgumentCount stackValue primitiveFailFor methodReturnValue isIntegerObject integerValueOf
 integerObjectOf isBytes isWords byteSizeOf firstIndexableField fetchClassOf isOopImmutable
 instantiateClassindexableSize storePointerofObjectwithValue classArray classString classByteArray nilObject
 trueObject falseObject getThisSessionID majorVersion minorVersion failed classLargePositiveInteger
 classLargeNegativeInteger classFloat isFloatObject floatValueOf slotSizeOf fetchPointerofObject floatObjectOf
 isMemberOf"
    for f in $(code_lines "$glue" | no_strings | grep -o 'interpreterProxy->[A-Za-z0-9_]*' | sed 's/.*->//' | sort -u); do
        case " $(echo $allowed) " in
        *" $f "*) ;;
        *) echo "R1: the glue calls interpreterProxy->$f"; bad=1 ;;
        esac
    done
    if code_lines "$glue" | no_strings | grep -E '(^|[^A-Za-z0-9_])(signed64BitIntegerFor|positive64BitIntegerFor|stringForCString|methodReturnString|clone|pushRemappableOop|malloc|calloc|realloc|free|alloca|getenv|printf|fprintf)[ 	]*\('; then
        echo "R1: the glue calls a forbidden function"
        bad=1
    fi
    floats=$(code_lines "$glue" | no_strings | grep 'floatObjectOf' || true)
    if test "$(echo "$floats" | grep -c 'floatObjectOf')" != 1 || ! echo "$floats" | grep -q 'isSmallFloatValue('; then
        echo "R1: floatObjectOf not exactly once behind the isSmallFloatValue test:"
        echo "$floats"
        bad=1
    fi
    # R5: primitives = table rows = accessor depths, with the depths of SPEC 3.2
    names=$(echo $primitives | tr ' ' '\n' | sort)
    # (the kit's three primitives come from its CBK_PRIMITIVES macro: declared, not defined, here)
    declared=$(sed -n 's/^EXPORT(sqInt) \(primitive[A-Za-z0-9]*\)(void);$/\1/p' "$glue" | sort)
    defined=$( { awk '/^EXPORT\(sqInt\)$/ { getline; if (match($0, /^primitive[A-Za-z0-9]*\(void\)$/)) { sub(/\(.*/, ""); print } }' "$glue"
        grep -q '^CBK_PRIMITIVES$' "$glue" && printf 'primitiveCallbackClose\nprimitiveCallbackInfo\nprimitiveCallbackResume\n'; } | sort)
    rows=$(sed -n 's/^	{(void\*)_m, "\(primitive[A-Za-z0-9]*\)\\000\\00\([012]\)", (void\*)\(primitive[A-Za-z0-9]*\)},$/\1 \2 \3/p' "$glue" \
        | awk '{ print ($1 == $3 ? $1 " " $2 : "mismatch:" $1) }' | sort)
    depths=$(sed -n 's/^EXPORT(signed char) \(primitive[A-Za-z0-9]*\)AccessorDepth = \([012]\);$/\1 \2/p' "$glue" | sort)
    want=$(for n in $names; do
        case " $(echo $deep_primitives) " in
        *" $n "*) echo "$n 1" ;;
        *) case " $(echo $kit_primitives) " in *" $n "*) echo "$n 2" ;; *) echo "$n 0" ;; esac ;;
        esac
    done)
    total=$(grep -c '^	{(void\*)_m, ".*", (void\*)[A-Za-z0-9]*},$' "$glue" || true)
    test "$declared" = "$names" || { echo "R5: declared:" $declared; bad=1; }
    test "$defined" = "$names" || { echo "R5: defined:" $defined; bad=1; }
    test "$rows" = "$want" || { echo "R5: table rows and depths:" $rows; bad=1; }
    test "$depths" = "$want" || { echo "R5: accessor depth variables:" $depths; bad=1; }
    test "$total" = 45 || { echo "R5: $total rows in SQLitePlugin_exports, not 45"; bad=1; }
    test "$(echo "$names" | wc -l)" = 41 || { echo "R5: not 41 primitives"; bad=1; }
    # R7 (the glue's includes)
    includes=$(sed -n 's/^#[ \t]*include[ \t]*[<"]\([^>"]*\)[>"].*/\1/p' "$glue" | sort | tr '\n' ' ')
    test "$includes" = "cbkGlue.h emscripten.h slEngine.h sqConfig.h sqPlatformSpecific.h stdint.h string.h time.h virtualMachine.h " \
        || { echo "R7: the glue includes $includes"; bad=1; }
    # R2: sqlite3.h in slPrivate.h only, sqlite3ext.h nowhere
    for f in $sources; do
        case ${f#"$SRCDIR"/} in
        src/engine/slPrivate.h)
            grep -q '^#include "sqlite3\.h"$' "$f" || { echo "R2: $f does not include sqlite3.h"; bad=1; }
            continue ;;
        esac
        if grep -n '#include *[<"]sqlite3\(ext\)\?\.h[>"]' "$f"; then
            echo "R2: $f includes sqlite3.h"
            bad=1
        fi
    done
    if grep -n '#include *[<"]sqlite3ext\.h[>"]' $sources; then
        echo "R2: sqlite3ext.h included"
        bad=1
    fi
    # R3: no VM header in the engine
    for f in $(find "$SRCDIR/src/engine" "$SRCDIR/include" -type f | sort); do
        if grep -n '#include *[<"]\(sq[A-Za-z]*\|virtualMachine\|interp\|pharovm/[A-Za-z]*\|vmCallback\|cointerp\|pharo\|exportDefinition\)\.h[>"]' "$f"; then
            echo "R3: $f includes a VM header"
            bad=1
        fi
    done
    # R4: forbidden names, one marked close_v2
    hits=$(code_lines $sources | no_strings \
        | grep -E '(^|[^A-Za-z0-9_])(sqlite3_column_text16|sqlite3_column_bytes16|sqlite3_bind_text16|SQLITE_STATIC|printf|fprintf|puts|abort|exit|_exit|sqlite3_load_extension|sqlite3_interrupt|sqlite3_busy_timeout|sqlite3_close_v2)([^A-Za-z0-9_]|$)' || true)
    marked=0
    if test -n "$hits"; then
        echo "$hits" | while IFS= read -r hit; do
            file=${hit%%:*}
            rest=${hit#*:}
            line=${rest%%:*}
            raw=$(sed -n "${line}p" "$file")
            case $hit in
            *sqlite3_close_v2*)
                case $raw in *"R4:"*) continue ;; esac ;;
            "$SRCDIR/src/engine/slCallback.c:"*sqlite3_interrupt*)
                case $raw in *"R4:"*) continue ;; esac ;;
            esac
            echo "R4: $hit"
        done > "$build/r4.txt"
        if test -s "$build/r4.txt"; then
            cat "$build/r4.txt"
            bad=1
        fi
        marked=$(echo "$hits" | grep -c 'sqlite3_close_v2' || true)
        interrupts=$(echo "$hits" | grep -c 'sqlite3_interrupt' || true)
        test "$interrupts" -le 1 || { echo "R4: $interrupts sqlite3_interrupt calls (one marked, slCallback.c's)"; bad=1; }
    fi
    test "$marked" -le 1 || { echo "R4: $marked sqlite3_close_v2 calls (one marked fallback allowed)"; bad=1; }
    # R6: the option list
    options=$(cmake_options)
    test -n "$options" || { echo "R6: no set(pharo_sqlite_options ...) block in cmake/sqlite.cmake"; bad=1; }
    for o in $always_options; do
        echo "$options" | grep -qx "$o" || { echo "R6: $o is not in cmake/sqlite.cmake's options"; bad=1; }
    done
    for o in $never_options; do
        if echo "$options" | grep -qx "$o"; then
            echo "R6: $o is in cmake/sqlite.cmake's options"
            bad=1
        fi
    done
    if grep -n -E '#[ \t]*define[ \t]+SQLITE_[A-Z_]+' $sources; then
        echo "R6: a plugin source defines an SQLITE_ option"
        bad=1
    fi
    if awk '/^if\(FEATURE_PLUGIN_SQLITE\)$/ { on = 1 } on { print } on && /^endif\(\)$/ { exit }' "$REPO/cmake/plugins.cmake" \
            | grep -n -E -- '-DSQLITE_|[( ]SQLITE_[A-Z_]+='; then
        echo "R6: cmake/plugins.cmake passes an SQLITE_ option"
        bad=1
    fi
    # R7: one .c in src/common
    test "$(cd "$SRCDIR/src/common" && echo *.c)" = SQLitePlugin.c || { echo "R7: src/common:" $(ls "$SRCDIR/src/common"); bad=1; }
    # R14: the image's functions and collations are registered in slFunc.c
    # (the plugin's own C functions) and slCallback.c (the image's) only
    if code_lines $sources | no_strings | grep -v -e "^$SRCDIR/src/engine/slFunc.c:" -e "^$SRCDIR/src/engine/slCallback.c:" \
            | grep -E '(^|[^A-Za-z0-9_])(sqlite3_create_function|sqlite3_create_function_v2|sqlite3_create_window_function|sqlite3_create_collation|sqlite3_create_collation_v2)([^A-Za-z0-9_]|$)'; then
        echo "R14: a function or collation registered outside slFunc.c and slCallback.c"
        bad=1
    fi
    # R10: the variadic configuration functions in slEngine.c only
    if code_lines $sources | no_strings | grep -v "^$SRCDIR/src/engine/slEngine.c:" \
            | grep -E '(^|[^A-Za-z0-9_])(sqlite3_db_config|sqlite3_config|sqlite3session_object_config)([^A-Za-z0-9_]|$)'; then
        echo "R10: a variadic configuration call outside slEngine.c"
        bad=1
    fi
    # R13: no sqlite3_free in a function that gives a buffer to SQLite
    r13=$(for f in $sources; do
        awk -v file="$f" '
            /^\{/ { body = 1; marked = 0; frees = ""; next }
            body && /^\}/ { if (marked && frees != "") print file ": a function with the R13 marker frees at line(s)" frees; body = 0; next }
            body { if (index($0, "R13: owned by SQLite")) marked++
                   line = $0; sub(/\/\*.*\*\//, "", line)
                   if (line ~ /sqlite3_free[ \t]*\(/) frees = frees " " FNR }
            END { }' "$f"
    done)
    if test -n "$r13"; then
        echo "$r13" | sed 's/^/R13: /'
        bad=1
    fi
    nr13=$(grep -c 'R13: owned by SQLite' $sources /dev/null | awk -F: '{ n += $NF } END { print n + 0 }')
    # V: the pin
    if test -n "$sqlite"; then
        if ! grep -v '  src/' "$SRCDIR/tests/fixtures/sqlite-sources.sha256" | (cd "$sqlite" && sha256sum -c --quiet -); then
            echo "V: $sqlite differs from the pinned sources"
            bad=1
        fi
    fi
    if test -n "$sqlitesrc"; then
        if ! grep '  src/' "$SRCDIR/tests/fixtures/sqlite-sources.sha256" | sed 's|  src/|  |' \
                | (cd "$sqlitesrc" && sha256sum -c --quiet -); then
            echo "V: $sqlitesrc differs from the pinned sources"
            bad=1
        fi
    fi
    if test $bad = 0; then
        echo "R1 R2 R3 R4 R5 R6 R7 R10 R13 ($nr13 marked calls) R14${sqlite:+ V}${sqlitesrc:+ (with the source tree)} ok"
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
    build=$(mktemp -d "${TMPDIR:-/tmp}/sltest.XXXXXX")
    trap 'rm -rf "$build"' EXIT
fi

# the SQLite tree: a directory, the pinned archive, or the VM tree's
if test -z "$sqlite" && test -n "$vmbuild"; then
    sqlite=$vmbuild/deps/sqlite/sqlite-amalgamation-$SQLITE_DIGITS
fi
if test -n "$sqlite" && test -f "$sqlite"; then
    want=$(sed -n 's/^set(PHARO_SQLITE_SHA256 \([0-9a-f]*\))$/\1/p' "$REPO/cmake/sqlite.cmake")
    have=$(sha256sum "$sqlite" | cut -d' ' -f1)
    if test -z "$want" || test "$have" != "$want"; then
        echo "run-c-tests: $sqlite is not the pinned archive (SHA256 $have, cmake/sqlite.cmake pins $want)" >&2
        exit 2
    fi
    archive=$(cd "$(dirname "$sqlite")" && pwd)/$(basename "$sqlite")
    rm -rf "$build/sqlite-src"
    mkdir -p "$build/sqlite-src"
    (cd "$build/sqlite-src" && cmake -E tar xf "$archive")
    sqlite=$build/sqlite-src/sqlite-amalgamation-$SQLITE_DIGITS
fi
if test -n "$sqlite"; then
    if ! test -f "$sqlite/sqlite3.c" || ! test -f "$sqlite/sqlite3.h"; then
        echo "run-c-tests: $sqlite is not an SQLite amalgamation (no sqlite3.c and sqlite3.h)" >&2
        exit 2
    fi
    sqlite=$(cd "$sqlite" && pwd)
    if ! grep -q "^#define SQLITE_VERSION  *\"$SQLITE_VERSION\"" "$sqlite/sqlite3.h"; then
        echo "run-c-tests: $sqlite is not SQLite $SQLITE_VERSION" >&2
        exit 2
    fi
fi

# the full source tree: a directory, or the pinned archive unpacked once
if test -n "$sqlitesrc" && test -f "$sqlitesrc"; then
    have=$(sha256sum "$sqlitesrc" | cut -d' ' -f1)
    if test "$have" != "$SQLITE_SRC_SHA256"; then
        echo "run-c-tests: $sqlitesrc is not the pinned source archive (SHA256 $have, pinned $SQLITE_SRC_SHA256)" >&2
        exit 2
    fi
    archive=$(cd "$(dirname "$sqlitesrc")" && pwd)/$(basename "$sqlitesrc")
    if test "$(cat "$build/sqlite-src-full/stamp" 2>/dev/null)" != "$have"; then
        rm -rf "$build/sqlite-src-full"
        mkdir -p "$build/sqlite-src-full"
        (cd "$build/sqlite-src-full" && cmake -E tar xf "$archive")
        echo "$have" > "$build/sqlite-src-full/stamp"
    fi
    sqlitesrc=$build/sqlite-src-full/sqlite-src-$SQLITE_DIGITS
fi
if test -n "$sqlitesrc"; then
    if ! test -f "$sqlitesrc/test/fuzzcheck.c" || ! test -f "$sqlitesrc/main.mk"; then
        echo "run-c-tests: $sqlitesrc is not SQLite's source tree (no test/fuzzcheck.c, main.mk)" >&2
        exit 2
    fi
    sqlitesrc=$(cd "$sqlitesrc" && pwd)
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
        glue|symbols) test -n "$vmbuild" || { echo "== $lane skipped: no --vm-build"; continue; } ;;
        engine-wasm|stack-wasm) test -n "$emsdk" || { echo "== $lane skipped: no --emsdk"; continue; } ;;
        fuzzcheck|sessionfuzz|speedtest1)
            test -n "$sqlitesrc" || { echo "== $lane skipped: no --sqlite-src"; continue; } ;;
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
if test -z "$sqlite"; then
    echo "run-c-tests: --sqlite DIR|ARCHIVE (or --vm-build) is required" >&2
    exit 2
fi

options=$(cmake_options | sed 's/^/-D/' | tr '\n' ' ')
engine_files="slEngine slTable slConn slStmt slText slBlob slSession slFunc slClock slCallback"
# cmake/sqlite.cmake: -O2 -g0 and PIC natively, -Os -g0 on Emscripten
sqliteflags="-std=c99 -O2 -g0 -fPIC -fvisibility=hidden $options"
sqliteflags_wasm="-std=c99 -Os -g0 -fvisibility=hidden $options"
KIT=$REPO/plugins/CallbackKit
enginc="-I$SRCDIR/include/common -I$sqlite -I$KIT/include"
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

# sqlite_object DIR CC "EXTRA FLAGS" [BASE FLAGS]: DIR/sqlite3.o, compiled
# with cmake/sqlite.cmake's options and flags ($sqliteflags unless given),
# reused while the compiler, the flags and sqlite3.c are the same; the
# object in $sqlite_object
sqlite_object() {
    sdir=$1 scc=$2 sextra=$3 sbase=${4:-$sqliteflags}
    mkdir -p "$sdir"
    stamp="$($scc --version 2>&1 | head -n 1) | $sbase $sextra | $(sha256sum "$sqlite/sqlite3.c" | cut -d' ' -f1)"
    sqlite_object=$sdir/sqlite3.o
    if test -f "$sqlite_object" && test -f "$sdir/sqlite3.stamp" && test "$(cat "$sdir/sqlite3.stamp")" = "$stamp"; then
        return 0
    fi
    rm -f "$sqlite_object" "$sdir/sqlite3.stamp"
    $scc $sbase $sextra -I"$sqlite" -c "$sqlite/sqlite3.c" -o "$sqlite_object" || return 1
    echo "$stamp" > "$sdir/sqlite3.stamp"
}

engine_sources() {
    for f in $engine_files; do
        echo "$SRCDIR/src/engine/$f.c"
    done
}

# kit_compile DIR CC "FLAGS" native|wasm [glue]: the callback kit's core
# (slCallback.c's cbk_call) and, natively, its switch (src/coro: each file
# compiles only for its own targets), with -Wall -Wextra -Werror as the
# kit's own lanes; with glue also src/glue (the VM side: FLAGS then carry
# the VM's headers); the objects in $kitobjects
kit_compile() {
    kdir=$1 kcc=$2 kflags=$3 kwhere=$4 kglue=${5:-}
    ksources=$KIT/src/core/cbkCore.c
    test "$kwhere" = native && ksources="$ksources $(ls "$KIT"/src/coro/*.c)"
    test -n "$kglue" && ksources="$ksources $KIT/src/glue/cbkGlue.c"
    compile "$kdir" "$kcc" "-std=gnu99 -Wall -Wextra -Werror $kflags -I$KIT/include" $ksources || return 1
    kitobjects=$objects
}

# lane_build NAME CC "OPT" "STRICT" "SQLITE EXTRA" "LINK" OUTPUT
lane_build() {
    name=$1 ccc=$2 opt=$3 strictness=$4 sextra=$5 link=$6 output=$7
    dir=$build/$name
    sqlite_object "$dir/sqlite" "$ccc" "$sextra" || return 1
    all=$sqlite_object
    compile "$dir/engine" "$ccc" "-std=c99 $opt $strictness -DSL_TESTING $options $enginc" $(engine_sources) || return 1
    all="$all $objects"
    kit_compile "$dir/kit" "$ccc" "$opt" native || return 1
    all="$all $kitobjects"
    compile "$dir" "$ccc" "-std=c99 $opt $strictness -DSL_TESTING $options $enginc" "$SRCDIR/tests/enginetest.c" || return 1
    $ccc $opt -o "$dir/$output" $objects $all $link -lpthread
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
    engine) set -- clang -O2 "$strict -Wshorten-64-to-32" "" -lm ;;
    engine-gcc) set -- gcc -O2 "$strict -Wconversion" "" -lm ;;
    engine-uchar) set -- clang "-O2 -funsigned-char" "$strict -Wshorten-64-to-32" -funsigned-char -lm ;;
    engine-asan) set -- clang "-O1 -g $asan" "$strict" "-O1 -g $asan" "$asan -lm" ;;
    esac
    lcc=$1 lopt=$2 lstrict=$3 lsextra=$4 llink=$5
    output=enginetest
    mkdir -p "$build/$name"
    t0=$(date +%s)
    if ! lane_build "$name" "$lcc" "$lopt" "$lstrict" "$lsextra" "$llink" $output > "$build/$name/build.log" 2>&1; then
        echo "== $name"
        cat "$build/$name/build.log"
        echo "== $name: FAILED (build)"
        failed=1
        return 0
    fi
    echo "-- $name: built in $(( $(date +%s) - t0 )) s"
    rm -rf "$build/$name/files"
    if test $name = engine; then
        lane_run "$name" "$build/$name/$output" --dir "$build/$name/files" --measure
    else
        lane_run "$name" "$build/$name/$output" --dir "$build/$name/files"
    fi
}

# the shipped VMs' link settings (cmake/Emscripten.cmake): wasm64, an 8 MB
# shadow stack placed first, so that an overflow traps
wasm_link="-m64 -sMEMORY64=2 -sSTACK_SIZE=8MB -Wl,--stack-first -sINITIAL_MEMORY=32MB -sALLOW_MEMORY_GROWTH=1
 -sMAXIMUM_MEMORY=4GB -sENVIRONMENT=node -sEXIT_RUNTIME=1"

# wasm_tools LANE: $emcc and $node of --emsdk, or the lane fails
wasm_tools() {
    emcc=$emsdk/upstream/emscripten/emcc
    if test -z "$emsdk" || ! test -x "$emcc"; then
        echo "== $1: FAILED: --emsdk DIR with upstream/emscripten/emcc is required"
        failed=1
        return 1
    fi
    node=$(ls -d "$emsdk"/node/*/bin/node 2>/dev/null | sort -V | tail -n 1)
    if ! test -x "$node"; then
        echo "== $1: FAILED: no node in $emsdk/node"
        failed=1
        return 1
    fi
}

# wasm_optional: $emcc and $node of --emsdk when it has them, else emcc=
# (the lanes of SQLite's corpora then skip their wasm half and say so)
wasm_optional() {
    emcc= node=
    if test -n "$emsdk" && test -x "$emsdk/upstream/emscripten/emcc"; then
        n=$(ls -d "$emsdk"/node/*/bin/node 2>/dev/null | sort -V | tail -n 1)
        if test -x "$n"; then
            emcc=$emsdk/upstream/emscripten/emcc
            node=$n
        fi
    fi
}

# engine-wasm: one build, two links (NODERAWFS and MEMFS), two runs
engine_wasm_lane() {
    wasm_tools engine-wasm || return 0
    dir=$build/engine-wasm
    mkdir -p "$dir"
    t0=$(date +%s)
    link=$wasm_link
    if ! { sqlite_object "$dir/sqlite" "$emcc" -m64 "$sqliteflags_wasm" && all=$sqlite_object &&
        compile "$dir/engine" "$emcc" "-std=c99 -O2 -m64 $strict -Wshorten-64-to-32 -DSL_TESTING $options $enginc" \
            $(engine_sources) && all="$all $objects" &&
        kit_compile "$dir/kit" "$emcc" "-O2 -m64" wasm && all="$all $kitobjects" &&
        compile "$dir" "$emcc" "-std=c99 -O2 -m64 $strict -Wshorten-64-to-32 -DSL_TESTING $options $enginc" \
            "$SRCDIR/tests/enginetest.c" && all="$all $objects" &&
        "$emcc" -O2 $link -sNODERAWFS=1 -o "$dir/enginetest-noderawfs.js" $all &&
        "$emcc" -O2 $link -o "$dir/enginetest-memfs.js" $all; } > "$dir/build.log" 2>&1; then
        echo "== engine-wasm"
        cat "$dir/build.log"
        echo "== engine-wasm: FAILED (build)"
        failed=1
        return 0
    fi
    echo "-- engine-wasm: built in $(( $(date +%s) - t0 )) s ($(grep -c 'warning:' "$dir/build.log" || true) compiler warnings)"
    mkdir -p "$build/engine-wasm-noderawfs" "$build/engine-wasm-memfs"
    rm -rf "$build/engine-wasm-noderawfs/files"
    lane_run engine-wasm-noderawfs "$node" "$dir/enginetest-noderawfs.js" --dir "$build/engine-wasm-noderawfs/files" \
        --measure
    lane_run engine-wasm-memfs "$node" "$dir/enginetest-memfs.js" --dir /tmp/sltest
}

# stack_report NAME STATUS: the lines of a stacktest log worth showing
stack_report() {
    grep -E '^(--|FAILED|[0-9]+ cases)' "$build/$1/run.log" || true
}

# stack_lane NAME RUN...: runs stacktest and its control (RUN is the command
# before the program's arguments); the control must die (a signal natively,
# a RangeError trap in node)
stack_lane() {
    name=$1
    shift
    echo "== $name"
    start=$(date +%s)
    sstatus=0
    "$@" > "$build/$name/run.log" 2>&1 || sstatus=$?
    stack_report "$name"
    cstatus=0
    "$@" --control > "$build/$name/control.log" 2>&1 || cstatus=$?
    case $name in
    stack-native)
        if test $cstatus -ge 128; then
            echo "-- control: the LIKE of 24,999 pairs at SQLite's defaults died with signal $((cstatus - 128)) (an overflow is seen)"
        else
            echo "-- control: FAILED: exit $cstatus, no signal: $(tail -n 1 "$build/$name/control.log")"
            sstatus=1
        fi ;;
    stack-wasm)
        if test $cstatus != 0 && grep -q 'RangeError: Maximum call stack size exceeded' "$build/$name/control.log"; then
            echo "-- control: the LIKE of 6,000 pairs at SQLite's defaults trapped (RangeError, exit $cstatus)"
        else
            echo "-- control: FAILED: exit $cstatus without a RangeError: $(tail -n 1 "$build/$name/control.log")"
            sstatus=1
        fi ;;
    esac
    if test $sstatus = 0; then
        echo "== $name: ok ($(( $(date +%s) - start )) s; log $build/$name/run.log)"
    else
        tail -n 20 "$build/$name/run.log"
        echo "== $name: FAILED (log $build/$name/run.log)"
        failed=1
    fi
}

stack_native_lane() {
    dir=$build/stack-native
    mkdir -p "$dir"
    t0=$(date +%s)
    # the engine lane's object of sqlite3.c (same compiler and flags)
    if ! { sqlite_object "$build/engine/sqlite" clang "" && all=$sqlite_object &&
        compile "$dir/engine" clang "-std=c99 -O2 $strict -Wshorten-64-to-32 -DSL_TESTING $options $enginc" \
            $(engine_sources) && all="$all $objects" &&
        kit_compile "$dir/kit" clang -O2 native && all="$all $kitobjects" &&
        compile "$dir" clang "-std=c99 -O2 $strict -Wshorten-64-to-32 -DSL_TESTING $options $enginc" \
            "$SRCDIR/tests/stacktest.c" && all="$all $objects" &&
        clang -O2 -o "$dir/stacktest" $all -lm -lpthread; } > "$dir/build.log" 2>&1; then
        echo "== stack-native"
        cat "$dir/build.log"
        echo "== stack-native: FAILED (build)"
        failed=1
        return 0
    fi
    echo "-- stack-native: built in $(( $(date +%s) - t0 )) s"
    stack_lane stack-native "$dir/stacktest"
}

stack_wasm_lane() {
    wasm_tools stack-wasm || return 0
    dir=$build/stack-wasm
    mkdir -p "$dir"
    t0=$(date +%s)
    # the engine-wasm lane's object of sqlite3.c (-Os, as the VMs)
    if ! { sqlite_object "$build/engine-wasm/sqlite" "$emcc" -m64 "$sqliteflags_wasm" && all=$sqlite_object &&
        compile "$dir/engine" "$emcc" "-std=c99 -O2 -m64 $strict -Wshorten-64-to-32 -DSL_TESTING $options $enginc" \
            $(engine_sources) && all="$all $objects" &&
        kit_compile "$dir/kit" "$emcc" "-O2 -m64" wasm && all="$all $kitobjects" &&
        compile "$dir" "$emcc" "-std=c99 -O2 -m64 $strict -Wshorten-64-to-32 -DSL_TESTING $options $enginc" \
            "$SRCDIR/tests/stacktest.c" && all="$all $objects" &&
        "$emcc" -O2 $wasm_link -o "$dir/stacktest.js" $all; } > "$dir/build.log" 2>&1; then
        echo "== stack-wasm"
        cat "$dir/build.log"
        echo "== stack-wasm: FAILED (build)"
        failed=1
        return 0
    fi
    echo "-- stack-wasm: built in $(( $(date +%s) - t0 )) s"
    stack_lane stack-wasm "$node" --liftoff-only --stack-size=900 "$dir/stacktest.js"
}

# upstream_list VARIABLE: the words of main.mk's "VARIABLE += \" or
# "VARIABLE = \" blocks, $(TOP) replaced by the source tree, -DX="" by -DX=
upstream_list() {
    awk -v name="$1" -v top="$sqlitesrc" '
        $1 == name && ($2 == "+=" || $2 == "=") { on = 1; $1 = ""; $2 = "" }
        on { line = $0; more = sub(/\\[ \t]*$/, "", line)
             gsub(/\$\(TOP\)/, top, line); gsub(/=""/, "=", line)
             n = split(line, w, /[ \t]+/); for (i = 1; i <= n; i++) if (w[i] != "") print w[i]
             if (!more) on = 0 }' "$sqlitesrc/main.mk"
}

# the engine lanes' objects of sqlite3.c with the plugin's options:
# $native_sqlite and, with --emsdk, $wasm_sqlite
plugin_sqlite_objects() {
    sqlite_object "$build/engine/sqlite" clang "" || return 1
    native_sqlite=$sqlite_object
    wasm_sqlite=
    if test -n "$emsdk" && test -x "$emsdk/upstream/emscripten/emcc"; then
        sqlite_object "$build/engine-wasm/sqlite" "$emsdk/upstream/emscripten/emcc" -m64 "$sqliteflags_wasm" || return 1
        wasm_sqlite=$sqlite_object
    fi
}

# upstream_run NAME EXPECT COMMAND...: runs a test program, its log under
# $build/<lane>/NAME.log; the lane fails unless the log holds EXPECT and the
# exit status is 0
upstream_run() {
    uname=$1 uexpect=$2
    shift 2
    ulog=$dir/$uname.log
    ustart=$(date +%s)
    ustatus=0
    "$@" > "$ulog" 2>&1 || ustatus=$?
    if test $ustatus = 0 && grep -q -- "$uexpect" "$ulog"; then
        echo "-- $uname: $(grep -- "$uexpect" "$ulog" | tail -n 1 | tr -s ' ') ($(( $(date +%s) - ustart )) s)"
    else
        tail -n 5 "$ulog"
        echo "-- $uname: FAILED (exit $ustatus; log $ulog)"
        lstatus=1
    fi
}

fuzzcheck_lane() {
    echo "== fuzzcheck"
    dir=$build/fuzzcheck
    mkdir -p "$dir"
    t0=$(date +%s)
    lstatus=0
    wasm_optional
    # the two harness files, patched (U1 3.8)
    rm -rf "$dir/patched"
    mkdir -p "$dir/patched/test"
    cp "$sqlitesrc/test/fuzzcheck.c" "$sqlitesrc/test/fuzzinvariants.c" "$dir/patched/test/"
    if ! (cd "$dir/patched" && patch -s -p1 --no-backup-if-mismatch < "$SRCDIR/tests/fixtures/fuzzcheck-casts.patch"); then
        echo "== fuzzcheck: FAILED: tests/fixtures/fuzzcheck-casts.patch does not apply"
        failed=1
        return 0
    fi
    fuzzopt=$(upstream_list FUZZCHECK_OPT | tr '\n' ' ')
    harness=$(upstream_list FUZZCHECK_SRC | grep -v '^sqlite3\.c$' \
        | sed -e "s|^$sqlitesrc/test/fuzzcheck\.c\$|$dir/patched/test/fuzzcheck.c|" \
              -e "s|^$sqlitesrc/test/fuzzinvariants\.c\$|$dir/patched/test/fuzzinvariants.c|")
    case " $fuzzopt " in *" -DSQLITE_OSS_FUZZ "*) ;; *) echo "== fuzzcheck: FAILED: main.mk gives no FUZZCHECK_OPT"; failed=1; return 0 ;; esac
    test "$(echo "$harness" | grep -c 'patched/test/')" = 2 || { echo "== fuzzcheck: FAILED: FUZZCHECK_SRC"; failed=1; return 0; }
    harnessopt="-DSQLITE_OSS_FUZZ -DSQLITE_STATIC_RANDOMJSON -DSQLITE_DECIMAL_MAX_DIGIT=1000"
    inc="-I$sqlite -I$sqlitesrc/test -I$sqlitesrc/ext/recover"
    {
        plugin_sqlite_objects &&
        sqlite_object "$dir/native-upstream" clang "" "-O2 -g0 $fuzzopt" && up_native=$sqlite_object &&
        compile "$dir/native-upstream/harness" clang "-O2 -g0 $fuzzopt $inc" $harness &&
        clang -O2 -o "$dir/native-upstream/fuzzcheck" $up_native $objects -lm -lpthread &&
        compile "$dir/native-plugin/harness" clang "-O2 -g0 $options $harnessopt $inc" $harness &&
        clang -O2 -o "$dir/native-plugin/fuzzcheck" $native_sqlite $objects -lm &&
        if test -n "$emcc" && test -n "$wasm_sqlite"; then
            sqlite_object "$dir/wasm-upstream" "$emcc" -m64 "-O2 -g0 $fuzzopt" && up_wasm=$sqlite_object &&
            compile "$dir/wasm-upstream/harness" "$emcc" "-O2 -g0 -m64 $fuzzopt $inc" $harness &&
            "$emcc" -O2 $wasm_link -sNODERAWFS=1 -o "$dir/wasm-upstream/fuzzcheck.js" $up_wasm $objects &&
            compile "$dir/wasm-plugin/harness" "$emcc" "-O2 -g0 -m64 $options $harnessopt $inc" $harness &&
            "$emcc" -O2 $wasm_link -sNODERAWFS=1 -o "$dir/wasm-plugin/fuzzcheck.js" $wasm_sqlite $objects
        fi
    } > "$dir/build.log" 2>&1 || {
        tail -n 30 "$dir/build.log"
        echo "== fuzzcheck: FAILED (build)"
        failed=1
        return 0
    }
    echo "-- fuzzcheck: built in $(( $(date +%s) - t0 )) s"
    expect="0 errors out of 46391 tests"
    upstream_run native-upstream "$expect" "$dir/native-upstream/fuzzcheck" "$sqlitesrc"/test/fuzzdata[1-8].db
    upstream_run native-plugin "$expect" "$dir/native-plugin/fuzzcheck" "$sqlitesrc"/test/fuzzdata[1-8].db
    if test -n "$emcc"; then
        upstream_run wasm-upstream "$expect" "$node" "$dir/wasm-upstream/fuzzcheck.js" "$sqlitesrc"/test/fuzzdata[1-8].db
        upstream_run wasm-plugin "$expect" "$node" "$dir/wasm-plugin/fuzzcheck.js" "$sqlitesrc"/test/fuzzdata[1-8].db
    else
        echo "-- fuzzcheck: wasm skipped (no --emsdk)"
    fi
    for f in "$dir"/*.log; do
        test "$f" = "$dir/build.log" || grep -h 'invariants checked' "$f" | sed "s|^|-- $(basename "$f" .log): |"
    done
    if test $lstatus = 0; then
        echo "== fuzzcheck: ok ($(( $(date +%s) - t0 )) s)"
    else
        echo "== fuzzcheck: FAILED"
        failed=1
    fi
}

sessionfuzz_lane() {
    echo "== sessionfuzz"
    dir=$build/sessionfuzz
    mkdir -p "$dir"
    t0=$(date +%s)
    lstatus=0
    wasm_optional
    pids=
    clang -O2 -g0 $options -DOMIT_ZLIB -I"$sqlite" -o "$dir/sessionfuzz" "$sqlitesrc/test/sessionfuzz.c" -lm \
        > "$dir/build-native.log" 2>&1 &
    pids=$!
    if test -n "$emcc"; then
        "$emcc" -O2 -g0 -m64 $options -DOMIT_ZLIB -I"$sqlite" $wasm_link -sNODERAWFS=1 -o "$dir/sessionfuzz.js" \
            "$sqlitesrc/test/sessionfuzz.c" > "$dir/build-wasm.log" 2>&1 &
        pids="$pids $!"
    fi
    for pid in $pids; do
        wait $pid || lstatus=1
    done
    if test $lstatus != 0; then
        cat "$dir"/build-*.log | tail -n 30
        echo "== sessionfuzz: FAILED (build)"
        failed=1
        return 0
    fi
    echo "-- sessionfuzz: built in $(( $(date +%s) - t0 )) s"
    upstream_run native " 0 crashes" "$dir/sessionfuzz" run "$sqlitesrc/test/sessionfuzz-data1.db"
    if test -n "$emcc"; then
        upstream_run wasm " 0 crashes" "$node" "$dir/sessionfuzz.js" run "$sqlitesrc/test/sessionfuzz-data1.db"
    else
        echo "-- sessionfuzz: wasm skipped (no --emsdk)"
    fi
    if test $lstatus = 0; then
        echo "== sessionfuzz: ok ($(( $(date +%s) - t0 )) s)"
    else
        echo "== sessionfuzz: FAILED"
        failed=1
    fi
}

speedtest1_lane() {
    echo "== speedtest1"
    dir=$build/speedtest1
    mkdir -p "$dir"
    t0=$(date +%s)
    lstatus=0
    wasm_optional
    {
        plugin_sqlite_objects &&
        compile "$dir/native" clang "-O2 -g0 $options -DSQLITE_OS_KV_OPTIONAL -I$sqlite" "$sqlitesrc/test/speedtest1.c" \
            "$SRCDIR/tests/fixtures/speedtest1-shim.c" &&
        clang -O2 -o "$dir/speedtest1" $native_sqlite $objects -lm &&
        if test -n "$emcc" && test -n "$wasm_sqlite"; then
            compile "$dir/wasm" "$emcc" "-O2 -g0 -m64 $options -DSQLITE_OS_KV_OPTIONAL -I$sqlite" \
                "$sqlitesrc/test/speedtest1.c" "$SRCDIR/tests/fixtures/speedtest1-shim.c" &&
            "$emcc" -O2 $wasm_link -sNODERAWFS=1 -o "$dir/speedtest1.js" $wasm_sqlite $objects
        fi
    } > "$dir/build.log" 2>&1 || {
        tail -n 30 "$dir/build.log"
        echo "== speedtest1: FAILED (build)"
        failed=1
        return 0
    }
    echo "-- speedtest1: built in $(( $(date +%s) - t0 )) s"
    sets="--testset main,cte,rtree/20,orm,fp,json,star,app --verify --nosync"
    rm -f "$dir"/speedtest1-*.db*
    upstream_run native "TOTAL" "$dir/speedtest1" $sets "$dir/speedtest1-native.db"
    if test -n "$emcc"; then
        upstream_run wasm "TOTAL" "$node" "$dir/speedtest1.js" $sets "$dir/speedtest1-wasm.db"
        hn=$(grep '^Verification Hash:' "$dir/native.log" || true)
        hw=$(grep '^Verification Hash:' "$dir/wasm.log" || true)
        if test -n "$hn" && test "$hn" = "$hw"; then
            echo "-- speedtest1: $hn (native and wasm)"
        else
            echo "-- speedtest1: FAILED: the verification hashes differ: native '$hn', wasm '$hw'"
            lstatus=1
        fi
    else
        echo "-- speedtest1: wasm skipped (no --emsdk)"
    fi
    rm -f "$dir"/speedtest1-*.db*
    if test $lstatus = 0; then
        echo "== speedtest1: ok ($(( $(date +%s) - t0 )) s)"
    else
        echo "== speedtest1: FAILED"
        failed=1
    fi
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
        win="--target=$target -nostdlibinc -isystem $SRCDIR/tests/fixtures -isystem $mingw/clangarm64/include -fdeclspec
 -mms-bitfields -D_MT -DWIN32_LEAN_AND_MEAN -D_WIN32_WINNT=0x0600"
        mkdir -p "$dir"
        if ! { sqlite_object "$dir/sqlite" clang "$win" && all=$sqlite_object &&
            compile "$dir/engine" clang "-std=c99 -O2 $win $strict $options $enginc" $(engine_sources) &&
            all="$all $objects" && kit_compile "$dir/kit" clang "-O2 $win" native && all="$all $kitobjects"; } \
            > "$dir/build.log" 2>&1; then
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
            echo "-- $target: $nobj objects (sqlite3.c, the engine, the kit's core and Fibers), $warnings warnings, no -export:"
        fi
        if ! vm_headers; then
            echo "-- $target: the glue skipped (no --vm-build)"
            continue
        fi
        # the glue against the VM's Windows headers (see the header)
        stubs=$build/cross-win/stubs
        mkdir -p "$stubs"
        printf '/* run-c-tests.sh: the VM headers need pthread_self only */\n#include <stdint.h>\ntypedef uintptr_t pthread_t;\npthread_t pthread_self(void);\n' > "$stubs/pthread.h"
        sed 's/^#define SIZEOF_LONG 8$/#define SIZEOF_LONG 4/' "$vmconfig/config.h" > "$stubs/config.h"
        wvm="-isystem $stubs -isystem $vminterp -isystem $REPO/include -isystem $REPO/include/pharovm
 -isystem $REPO/include/pharovm/common -isystem $REPO/include/pharovm/win"
        gok=1
        for mode in "" -DSQUEAK_BUILTIN_PLUGIN; do
            o=$dir/glue${mode:+-builtin}.o
            if ! clang $win -isystem "$stubs" -std=gnu99 -O2 -Wall -Wextra -Werror $mode -DLSB_FIRST=1 -DIMMUTABILITY=1 \
                    -DCOGMTVM=0 -DDEBUGVM=0 -I"$SRCDIR/include/common" -I"$KIT/include" $wvm -c "$SRCDIR/src/common/SQLitePlugin.c" -o "$o" \
                    > "$dir/glue.log" 2>&1; then
                cat "$dir/glue.log"
                echo "-- $target: the glue ${mode:-(DLL)}: FAILED"
                gok=0
            fi
        done
        if test $gok = 1; then
            dexports=$("$readobj" --coff-directives "$dir/glue.o" | tr ' ' '\n' | sed -n 's/^-export:\([^,]*\).*/\1/p' | sort)
            bexports=$("$readobj" --coff-directives "$dir/glue-builtin.o" | grep -c -- '-export:' || true)
            if test "$dexports" = "$(exported_names | sort)" && test "$bexports" = 0; then
                echo "-- $target: the glue (DLL and builtin) against windows.h, 0 warnings; the DLL's object exports" \
                    "exactly the $(echo "$dexports" | wc -l) names, the builtin one none"
            else
                echo "-- $target: the glue exports:" $dexports "(builtin: $bexports directives)"
                gok=0
            fi
        fi
        test $gok = 1 || ok=0
    done
    if test $ok = 1; then
        echo "== cross-win: ok"
    else
        echo "== cross-win: FAILED"
        failed=1
    fi
}

# The VM's headers (glue, symbols, cross-win): those of the --vm-build tree
# (its config.h) and of its generated sources (interp.h)
vm_headers() {
    if test -z "$vmbuild" || ! test -f "$vmbuild/CMakeCache.txt"; then
        return 1
    fi
    vmgen=$(sed -n 's/^GENERATED_SOURCE_DIR:[A-Z]*=//p' "$vmbuild/CMakeCache.txt")
    test -n "$vmgen" || vmgen=$vmbuild
    vmconfig=$vmbuild/build/include/pharovm
    vminterp=$vmgen/generated/64/vm/include
    test -f "$vmconfig/config.h" && test -f "$vminterp/interp.h"
}
case $(uname -s) in
Darwin) vmplatform=osx ;;
*) vmplatform=unix ;;
esac
# the definitions every VM source gets (CMakeLists.txt)
vmdefs="-DLSB_FIRST=1 -DIMMUTABILITY=1 -DCOGMTVM=0 -DDEBUGVM=0 -D_FILE_OFFSET_BITS=64"

# The glue against the VM's headers and against a fake VM (see the header)
glue_lane() {
    echo "== glue"
    if ! vm_headers; then
        echo "== glue: FAILED: --vm-build DIR, a configured VM tree with its generated sources, is required"
        failed=1
        return 0
    fi
    dir=$build/glue
    mkdir -p "$dir"
    t0=$(date +%s)
    ok=1
    glue=$SRCDIR/src/common/SQLitePlugin.c
    vminc="-I$vmconfig -I$vminterp -I$REPO/include -I$REPO/include/pharovm -I$REPO/include/pharovm/common
 -I$REPO/include/pharovm/$vmplatform"
    for std in gnu99 gnu11; do
        for mode in "" -DSQUEAK_BUILTIN_PLUGIN; do
            for names in "" "-include $SRCDIR/tests/windowsNames.h"; do
                if ! clang -std=$std -fsyntax-only -Wall -Werror $vmdefs $mode $names -I"$SRCDIR/include/common" -I"$KIT/include" $vminc \
                        "$glue" > "$dir/syntax.log" 2>&1; then
                    cat "$dir/syntax.log"
                    echo "-- clang -std=$std -Wall -Werror ${mode:-(shared)}${names:+ after windowsNames.h}: FAILED"
                    ok=0
                fi
            done
        done
    done
    test $ok = 1 && echo "-- -Wall -Werror against the VM's headers: gnu99 and gnu11, shared and builtin, each also after windowsNames.h: ok"
    if cmake -DSOURCE="$glue" -DTABLE=SQLitePlugin_exports -DOUTPUT="$dir/SQLitePlugin_primitives.c" \
            -P "$REPO/cmake/emscripten/genPrimitiveTable.cmake" > "$dir/table.log" 2>&1 \
        && clang -std=gnu11 -fsyntax-only -Wall -Werror $vmdefs -DSQUEAK_BUILTIN_PLUGIN -I"$SRCDIR/include/common" -I"$KIT/include" $vminc \
            "$dir/SQLitePlugin_primitives.c" >> "$dir/table.log" 2>&1 \
        && test "$(grep -c '^static void w_' "$dir/SQLitePlugin_primitives.c")" = 41; then
        echo "-- genPrimitiveTable.cmake: 41 trampolines, ok"
    else
        cat "$dir/table.log"
        echo "-- genPrimitiveTable.cmake: FAILED"
        ok=0
    fi
    # the builtin plugin as the Emscripten VMs compile it (EM_ASM needs gnu99;
    # the include order of cmake/Emscripten.cmake: emscripten, then unix)
    wasm_optional
    if test -n "$emcc"; then
        if "$emcc" -m64 -std=gnu99 -fsyntax-only -Wall -Werror $vmdefs -DSQUEAK_BUILTIN_PLUGIN -I"$SRCDIR/include/common" -I"$KIT/include" \
                -I"$vmconfig" -I"$vminterp" -I"$REPO/include" -I"$REPO/include/pharovm" -I"$REPO/include/pharovm/common" \
                -I"$REPO/include/pharovm/emscripten" -I"$REPO/include/pharovm/unix" "$glue" > "$dir/emcc.log" 2>&1; then
            echo "-- emcc -m64 -std=gnu99 -Wall -Werror, builtin: ok"
        else
            cat "$dir/emcc.log"
            echo "-- emcc -m64 -std=gnu99, builtin: FAILED"
            ok=0
        fi
    else
        echo "-- emcc: skipped (no --emsdk)"
    fi
    # gluetest: the glue, the fake VM, the engine and sqlite3.c under ASan + UBSan
    gasan="-O1 -g $asan"
    if ! { sqlite_object "$dir/sqlite" clang "$gasan" && all=$sqlite_object &&
        compile "$dir/engine" clang "-std=c99 $gasan $strict -DSL_TESTING $options $enginc" $(engine_sources) &&
        all="$all $objects" &&
        kit_compile "$dir/kit" clang "$gasan -Wno-ignored-qualifiers $vmdefs $vminc" native glue &&
        all="$all $kitobjects"; } > "$dir/build.log" 2>&1; then
        cat "$dir/build.log"
        echo "== glue: FAILED (build)"
        failed=1
        return 0
    fi
    for mode in shared builtin; do
        modedefs=
        test $mode = builtin && modedefs="-DSQUEAK_BUILTIN_PLUGIN -DGLUE_BUILTIN"
        if ! { compile "$dir/$mode" clang "-std=gnu11 $gasan -Wall -Wextra -Werror -Wno-unused-parameter
 -Wno-ignored-qualifiers $vmdefs $modedefs -DSL_TESTING -I$SRCDIR/include/common -I$KIT/include -I$KIT/src -I$SRCDIR/tests $vminc" \
                "$glue" "$SRCDIR/tests/fakevm.c" "$SRCDIR/tests/gluetest.c" &&
            clang $gasan -o "$dir/gluetest-$mode" $objects $all -lm -lpthread; } > "$dir/build-$mode.log" 2>&1; then
            cat "$dir/build-$mode.log"
            echo "-- gluetest ($mode): FAILED (build)"
            ok=0
            continue
        fi
        gt0=$(date +%s)
        rm -rf "$dir/files-$mode"
        mkdir -p "$dir/files-$mode"
        if "$dir/gluetest-$mode" "$glerounds" "$dir/files-$mode" > "$dir/run-$mode.log" 2>&1; then
            echo "-- the glue as a $mode plugin: $(tail -n 1 "$dir/run-$mode.log") ($(( $(date +%s) - gt0 )) s, $glerounds random calls;" \
                "$(grep -o '[0-9]* answered ([0-9]* handles made)' "$dir/run-$mode.log"))"
        else
            tail -n 30 "$dir/run-$mode.log"
            echo "-- gluetest ($mode): FAILED (log $dir/run-$mode.log)"
            ok=0
        fi
    done
    if test $ok = 1; then
        echo "== glue: ok ($(( $(date +%s) - t0 )) s)"
    else
        echo "== glue: FAILED"
        failed=1
    fi
}

# check_exports WHAT "NM OUTPUT": exactly the exported names, nothing of SQLite
# or of the engine
check_exports() {
    what=$1 syms=$2
    want=$(exported_names | sort)
    have=$(echo "$syms" | awk 'NF >= 3 { print $3 }' | sed 's/@.*//' | grep -v '^_\(init\|fini\)$' | sort)
    leaked=$(echo "$have" | grep -E '^_*(sqlite3|sqlite3session|sqlite3changeset|sqlite3changegroup|sl)_' || true)
    if test -n "$leaked"; then
        echo "-- $what exports SQLite or engine symbols:" $leaked
        return 1
    fi
    if test "$have" != "$want"; then
        echo "-- $what exports:" $have
        echo "   and not exactly:" $want
        return 1
    fi
    echo "-- $what: exactly the $(echo "$want" | wc -l) names (4 module functions, 41 primitives, 41 accessor depths)," \
        "no sqlite3_, sqlite3session_, sqlite3changeset_, sqlite3changegroup_ or sl_"
}

# check_imports WHAT LIB: no sqlite3 import, no pthread_ import but the
# callback kit's thread check (pthread_self, pthread_equal: R-K8; SQLite
# itself is single-threaded), the newest GLIBC_ at most 2.38 (SPEC 2.8)
check_imports() {
    what=$1 lib=$2
    imported=$(nm -D --undefined-only "$lib" | grep -v -E ' pthread_(self|equal)(@|$)')
    if echo "$imported" | grep -Eq ' (sqlite3|pthread_)'; then
        echo "-- $what imports:" $(echo "$imported" | grep -E ' (sqlite3|pthread_)' | awk '{ print $2 }')
        return 1
    fi
    newest=$(objdump -T "$lib" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -n 1)
    if test -z "$newest" || test "$(printf '%s\nGLIBC_2.38\n' "$newest" | sort -V | tail -n 1)" != GLIBC_2.38; then
        echo "-- $what needs $newest, above GLIBC_2.38"
        return 1
    fi
    echo "-- $what: no sqlite3 import, no pthread_ but the kit's pthread_self and pthread_equal; the newest glibc version it needs: $newest"
}

# A shared libSQLitePlugin linked as cmake links it, and the VM tree's own
symbols_lane() {
    echo "== symbols"
    if ! vm_headers; then
        echo "== symbols: FAILED: --vm-build DIR, a configured VM tree with its generated sources, is required"
        failed=1
        return 0
    fi
    dir=$build/symbols
    mkdir -p "$dir"
    t0=$(date +%s)
    ok=1
    vminc="-I$vmconfig -I$vminterp -I$REPO/include -I$REPO/include/pharovm -I$REPO/include/pharovm/common
 -I$REPO/include/pharovm/$vmplatform"
    if ! { sqlite_object "$dir/sqlite" clang "" && all=$sqlite_object &&
        compile "$dir/engine" clang "-std=c99 -O2 -fPIC $options $enginc" $(engine_sources) &&
        all="$all $objects" &&
        kit_compile "$dir/kit" clang "-O2 -fPIC -fvisibility=hidden -Wno-ignored-qualifiers $vmdefs $vminc" native glue &&
        all="$all $kitobjects" &&
        compile "$dir/glue" clang "-std=gnu99 -O2 -fPIC $vmdefs -I$SRCDIR/include/common -I$KIT/include $vminc" \
            "$SRCDIR/src/common/SQLitePlugin.c" &&
        clang -shared -o "$dir/libSQLitePlugin.so" $objects $all -lm -lpthread; } > "$dir/build.log" 2>&1; then
        cat "$dir/build.log"
        echo "== symbols: FAILED (build)"
        failed=1
        return 0
    fi
    check_exports "libSQLitePlugin.so built here" "$(nm -D --defined-only "$dir/libSQLitePlugin.so")" || ok=0
    check_imports "libSQLitePlugin.so built here" "$dir/libSQLitePlugin.so" || ok=0
    if test -f "$vmbuild/build/vm/libSQLitePlugin.so"; then
        check_exports "$vmbuild/build/vm/libSQLitePlugin.so" \
            "$(nm -D --defined-only "$vmbuild/build/vm/libSQLitePlugin.so")" || ok=0
        check_imports "$vmbuild/build/vm/libSQLitePlugin.so" "$vmbuild/build/vm/libSQLitePlugin.so" || ok=0
    else
        echo "-- no $vmbuild/build/vm/libSQLitePlugin.so (the tree has not built the plugin)"
    fi
    if test $ok = 1; then
        echo "== symbols: ok ($(( $(date +%s) - t0 )) s)"
    else
        echo "== symbols: FAILED"
        failed=1
    fi
}

# libFuzzer over the engine (see the header)
fuzz_lane() {
    echo "== fuzz"
    dir=$build/fuzz
    mkdir -p "$dir"
    t0=$(date +%s)
    ok=1
    fsan="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"
    if ! { sqlite_object "$dir/sqlite" clang "-O1 -g -fsanitize=fuzzer-no-link $fsan" && all=$sqlite_object &&
        compile "$dir/engine" clang "-std=c99 -O1 -g -fsanitize=fuzzer-no-link $fsan $strict -DSL_TESTING $options
 $enginc" $(engine_sources) && all="$all $objects" &&
        kit_compile "$dir/kit" clang "-O1 -g -fsanitize=fuzzer-no-link $fsan" native && all="$all $kitobjects" &&
        clang -std=c99 -O1 -g -fsanitize=fuzzer $fsan $strict -DSL_TESTING -I"$SRCDIR/include/common" \
            "$SRCDIR/tests/fuzz_engine.c" $all -lm -lpthread -o "$dir/fuzz"; } > "$dir/build.log" 2>&1; then
        cat "$dir/build.log"
        echo "== fuzz: FAILED (build)"
        failed=1
        return 0
    fi
    echo "-- fuzz: built in $(( $(date +%s) - t0 )) s"
    if test -d "$SRCDIR/tests/fixtures/fuzz"; then
        if "$dir/fuzz" "$SRCDIR/tests/fixtures/fuzz"/* > "$dir/seeds.log" 2>&1; then
            echo "-- fuzz: the $(ls "$SRCDIR/tests/fixtures/fuzz" | wc -l) regression inputs of tests/fixtures/fuzz: ok"
        else
            tail -n 30 "$dir/seeds.log"
            echo "-- fuzz: a regression input FAILED (log $dir/seeds.log)"
            ok=0
        fi
    fi
    mkdir -p "$dir/corpus" "$dir/artifacts"
    if test $ok = 1 && "$dir/fuzz" -max_total_time="$fuzzseconds" -max_len=4096 -timeout=20 -rss_limit_mb=4096 \
            -artifact_prefix="$dir/artifacts/" "$dir/corpus" > "$dir/run.log" 2>&1; then
        echo "-- fuzz: $(grep -o 'Done [0-9]* runs in [0-9]* second(s)' "$dir/run.log" | tail -n 1), corpus" \
            "$(ls "$dir/corpus" | wc -l) inputs, $(grep -o 'cov: [0-9]*' "$dir/run.log" | tail -n 1)"
    elif test $ok = 1; then
        grep -E 'ERROR|SUMMARY|Test unit written|fuzz_engine:' "$dir/run.log" | head -n 5
        echo "-- fuzz: FAILED (log $dir/run.log; reproduce with $dir/fuzz <artifact>, -DFUZZ_TRACE for the calls)"
        ok=0
    fi
    if test $ok = 1; then
        echo "== fuzz: ok ($(( $(date +%s) - t0 )) s)"
    else
        echo "== fuzz: FAILED"
        failed=1
    fi
}

export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=1} UBSAN_OPTIONS=${UBSAN_OPTIONS:-print_stacktrace=1}
for name in $lanes; do
    case $name in
    cross-win) cross_win_lane ;;
    engine-wasm) engine_wasm_lane ;;
    stack-native) stack_native_lane ;;
    stack-wasm) stack_wasm_lane ;;
    fuzzcheck) fuzzcheck_lane ;;
    sessionfuzz) sessionfuzz_lane ;;
    speedtest1) speedtest1_lane ;;
    glue) glue_lane ;;
    symbols) symbols_lane ;;
    fuzz) fuzz_lane ;;
    *) engine_lane $name ;;
    esac
done

if test $failed = 0; then
    echo "run-c-tests: all lanes passed"
else
    echo "run-c-tests: FAILED"
fi
exit $failed
