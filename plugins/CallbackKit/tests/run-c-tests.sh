#!/bin/sh
# run-c-tests.sh - C-level tests of the callback kit (plugins/CallbackKit)
# and of its test plugin (plugins/CallbackKitTestPlugin), Phase 2 SPEC 4.2
#
# Lanes (each compiles tests/kittest.c with what it needs, as
# cmake/plugins.cmake compiles the kit, and runs it):
#
#   core       part 1 of kittest.c (the op table, ids, numbering, answers,
#              aborts, the clock, the thread check, 64 interleaved ops, a
#              4 MiB stack recursed to 3.5 MiB, a simulated reload, unload)
#              over src/core and src/coro, no VM header; clang -O2, the
#              kit's sources -Wall -Wextra -Werror; run once as is and once
#              with PHARO_CBK_BACKEND=none (the refusals)
#   coro       parts 1 and 2: the glue and the CallbackKitTestPlugin over
#              tests/fakevm.c (every cbk_kind both ways, the protocol, the
#              sink, nesting, depth, wrong thread, the probe, info, and the
#              fake VM's check of every proxy call made on a kit stack),
#              clang -O2, the plugin as a shared library's and as a builtin's
#              (-DSQUEAK_BUILTIN_PLUGIN -DGLUE_BUILTIN); first the glue and
#              the plugin compile with -Wall -Wextra -Werror in both modes
#              against the VM's headers, and
#              cmake/emscripten/genPrimitiveTable.cmake reads the plugin's
#              exports table (needs --vm-build)
#   coro-asan  the same with gcc -O1 -fsanitize=address,undefined and leak
#              detection (the shared-library mode), and the none backend
#   rules      the static rules R below
#   cross-win  compile only: clang --target=x86_64-w64-mingw32 and
#              aarch64-w64-mingw32 with the MSYS2 mingw-w64 headers of
#              --mingw-headers (-nostdlibinc): src/core and src/coro (the
#              Fibers) -Wall -Wextra -Werror, no '-export:' in their objects;
#              tests/kittest.c as the core lane builds it on Windows CI's
#              MSYS2, -Wall -Wextra -Werror;
#              with --vm-build also the glue and the test plugin against the
#              VM's Windows headers, as a DLL's and a builtin's: the DLL's
#              object exports exactly the plugin's module functions,
#              primitives and accessor depths, the kit's objects nothing
#   wasm       emcc -m64 (the web VMs' memory64) of parts 1 and 2 with the
#              plugin as a builtin, run under the SDK's node: no backend
#              (CBK_CORO_SUPPORTED is 0 on Emscripten), every operation
#              refused (PrimErrUnsupported), the nil-op probe step working
#              (needs --emsdk and --vm-build)
#
# Rules (R):
#
#   R1  no VM header in include/cbk.h, src/core nor src/coro
#   R2  between the CBK_KIT_STACK_BEGIN and CBK_KIT_STACK_END markers of
#       src/glue/cbkGlue.c, of the test plugin and of the files of
#       --kit-stack-files (the code that runs on an operation's stack), and
#       in every function of the same file that this code calls,
#       transitively (helpers defined outside the markers), every proxy call
#       is one R-K2 allows and every kit call one of cbk.h's or
#       cbk_destination, cbk_object_of, cbk_abort, cbk_stack_bytes_used,
#       cbk_stack_size; the rule is run once more on copies of the test
#       plugin with a planted interpreterProxy->methodReturnValue, in the
#       region and in a helper defined before it that the region calls,
#       which it must refuse
#   R3  no eden-only allocator in the glue nor the test plugin
#       (signed64BitIntegerFor, positive64BitIntegerFor, clone,
#       stringForCString, methodReturnString, instantiateClassindexableSizeisPinned),
#       and floatObjectOf only in cbkGlue.c's floatObject, after
#       isSmallFloatValue
#   R4  the test plugin's EXPORT(sqInt) primitives, the rows of its builtin
#       table and its *AccessorDepth variables are the same set, with depth
#       2 for the primitives that take an op and 0 for the others, and
#       primitiveCallbackClose / primitiveCallbackInfo / primitiveCallbackResume
#       (CBK_PRIMITIVES; the resume of depth 2) are among them
#   R5  the test plugin's src/common holds exactly CallbackKitTestPlugin.c
#
# Options:
#   --vm-build DIR       a configured native VM tree (its build/include/pharovm
#                        and GENERATED_SOURCE_DIR): lanes coro, coro-asan,
#                        wasm and the glue half of cross-win
#   --emsdk DIR          the Emscripten SDK (lane wasm); default: $EMSDK
#   --mingw-headers DIR  MSYS2's mingw-w64 headers, DIR/clangarm64/include
#                        (lane cross-win); default: $CBK_MINGW_HEADERS
#   --kit-stack-files F  more files for R2 (comma-separated), e.g. a plugin
#                        that uses the kit
#   --build DIR          where to build (kept); default: a temporary directory
#   --only LIST          comma-separated lanes and R; default: R and every lane
#                        that can run here
#
# Nothing is written outside the build directory.  Exits 1 when a lane or a
# rule fails, 2 on a usage error.

set -e

SRCDIR=$(cd "$(dirname "$0")/.." && pwd)
REPO=$(cd "$SRCDIR/../.." && pwd)
PLUGIN=$REPO/plugins/CallbackKitTestPlugin
vmbuild= emsdk=${EMSDK:-} mingw=${CBK_MINGW_HEADERS:-} build= only= extra=
while test $# -gt 0; do
    case $1 in
    --vm-build|--emsdk|--mingw-headers|--build|--only|--kit-stack-files)
        if test $# -lt 2; then
            echo "run-c-tests: $1 needs a value" >&2
            exit 2
        fi ;;
    esac
    case $1 in
    --vm-build) vmbuild=$2; shift ;;
    --emsdk) emsdk=$2; shift ;;
    --mingw-headers) mingw=$2; shift ;;
    --kit-stack-files) extra=$2; shift ;;
    --build) build=$2; shift ;;
    --only) only=$2; shift ;;
    *) echo "run-c-tests: unknown option $1" >&2; exit 2 ;;
    esac
    shift
done

# the lanes compile in their own directories: the VM tree as an absolute path
if test -n "$vmbuild"; then
    vmbuild=$(cd "$vmbuild" && pwd) || { echo "run-c-tests: no directory $vmbuild" >&2; exit 2; }
fi

all_lanes="core coro coro-asan cross-win wasm"
for name in $(echo "$only" | tr ',' ' '); do
    case " R rules $all_lanes " in
    *" $name "*) ;;
    *) echo "run-c-tests: unknown lane $name (R $all_lanes)" >&2; exit 2 ;;
    esac
done
selected() {
    test -z "$only" || case ",$only," in *",$1,"*) true ;; *) false ;; esac
}

failed=0
cc=${CC:-clang}
strict="-Wall -Wextra -Werror"
asan="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
core_sources="$SRCDIR/src/core/cbkCore.c $(ls "$SRCDIR"/src/coro/*.c | tr '\n' ' ')"
glue_sources="$SRCDIR/src/glue/cbkGlue.c $PLUGIN/src/common/CallbackKitTestPlugin.c"
kitinc="-I$SRCDIR/include"


# The lines of the files that are code: comments (/* */ and //) and
# preprocessor lines removed, as FILE:LINE: TEXT; with regions=1 only the
# lines between the CBK_KIT_STACK_BEGIN and CBK_KIT_STACK_END markers
code_lines() {
    awk -v regions="${regions:-0}" '
        { raw = $0 }
        raw ~ /CBK_KIT_STACK_BEGIN/ { inregion = 1 }
        raw ~ /CBK_KIT_STACK_END/ { inregion = 0 }
        { line = $0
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
           if (regions == 1 && !inregion) next
           print FILENAME ":" FNR ": " line }' "$@"
}

# R-K2: the proxy functions code on a kit stack may call
kit_proxy_allowed="instantiateClassindexableSize storePointerofObjectwithValue fetchPointerofObject slotSizeOf
 byteSizeOf firstIndexableField fetchClassOf isPointers isBytes isWords isIntegerObject integerObjectOf
 integerValueOf floatObjectOf nilObject trueObject falseObject classArray classString classByteArray classFloat
 classLargePositiveInteger classLargeNegativeInteger failed primitiveFailFor"
kit_calls_allowed="cbk_call cbk_aborting cbk_epoch cbk_image_us cbk_set_timed cbk_state cbk_handle cbk_set_lifo_group cbk_destination cbk_object_of
 cbk_abort cbk_abort_no_room cbk_stack_bytes_used cbk_stack_size cbk_core_request cbk_core_seq cbk_core_abort cbk_core_need_bytes"

# kit_stack_helpers FILE OUT: appends to OUT (code lines) the code of every
# function of FILE that the lines of OUT call, transitively: a region's
# helpers defined outside it run on the kit stack too.  A definition is a
# line that starts with its name and "(" (the K&R layout of these files),
# up to the next "}" at column 0
kit_stack_helpers() {
    hfile=$1
    hout=$2
    awk '/^[A-Za-z_][A-Za-z0-9_]*\(/ && !/;[ \t]*$/ { name = $0; sub(/\(.*/, "", name); start = FNR }
         /^}/ && name != "" { print name, start, FNR; name = "" }' "$hfile" > "$hout.defs"
    : > "$hout.seen"
    while :; do
        hnew=0
        for hname in $(grep -o -E '(^|[^A-Za-z0-9_>.])[A-Za-z_][A-Za-z0-9_]*[[:blank:]]*\(' "$hout" | sed -E 's/^[^A-Za-z_]//; s/[[:blank:]]*\($//' | sort -u); do
            grep -q -x -- "$hname" "$hout.seen" && continue
            hrange=$(awk -v n="$hname" '$1 == n { print $2 " " $3; exit }' "$hout.defs")
            test -n "$hrange" || continue
            echo "$hname" >> "$hout.seen"
            awk -v a="${hrange% *}" -v b="${hrange#* }" 'FNR >= a && FNR <= b' "$hfile" > "$hout.body"
            regions=0 code_lines "$hout.body" | sed "s|^[^:]*:|$(basename "$hfile") ($hname, called from a kit stack):|" >> "$hout"
            hnew=1
        done
        test "$hnew" = 1 || break
    done
    rm -f "$hout.defs" "$hout.seen" "$hout.body"
}

# kit_stack_rule FILE...: the R2 check; prints the offending lines
kit_stack_rule() {
    kbad=0
    regions=1 code_lines "$@" > "$1.regions.tmp" 2>/dev/null || true
    regionlines=$(wc -l < "$1.regions.tmp")
    if test "$regionlines" -eq 0; then
        echo "R2: no CBK_KIT_STACK region in $*"
        kbad=1
    fi
    for kfile in "$@"; do
        kit_stack_helpers "$kfile" "$1.regions.tmp"
    done
    # proxy calls: interpreterProxy->name or vm->name
    grep -o -E '(interpreterProxy|[^A-Za-z0-9_]vm)->[A-Za-z0-9_]+' "$1.regions.tmp" | sed 's/.*->//' | sort -u > "$1.calls.tmp"
    for kcall in $(cat "$1.calls.tmp"); do
        case " $(echo $kit_proxy_allowed) " in
        *" $kcall "*) ;;
        *) echo "R2: a kit stack calls the proxy's $kcall:"; grep -E -- "->$kcall[^A-Za-z0-9_]" "$1.regions.tmp" | head -3; kbad=1 ;;
        esac
    done
    grep -o -E '(^|[^A-Za-z0-9_])cbk_[a-z_]+[[:blank:]]*\(' "$1.regions.tmp" | sed 's/^[^c]*//; s/[[:blank:]]*(//' | sort -u > "$1.kit.tmp"
    for kcall in $(cat "$1.kit.tmp"); do
        case " $(echo $kit_calls_allowed) " in
        *" $kcall "*) ;;
        *) echo "R2: a kit stack calls $kcall:"; grep -E "$kcall[[:blank:]]*\(" "$1.regions.tmp" | head -3; kbad=1 ;;
        esac
    done
    rm -f "$1.regions.tmp" "$1.calls.tmp" "$1.kit.tmp"
    return $kbad
}

# The primitives of the test plugin with their accessor depths
plugin_primitives="primitiveCallArgs:2 primitiveCallbackClose:0 primitiveCallbackInfo:0 primitiveCallbackResume:2 primitiveCallN:2
 primitiveDepth:2 primitiveNest:2 primitiveProbeClose:0 primitiveProbeOpen:0 primitiveProbeStep:2 primitiveSink:2
 primitiveWrongThread:2"

rules() {
    bad=0
    glue=$SRCDIR/src/glue/cbkGlue.c
    plugin=$PLUGIN/src/common/CallbackKitTestPlugin.c
    # R1
    for f in "$SRCDIR/include/cbk.h" "$SRCDIR"/src/core/*.[ch] "$SRCDIR"/src/coro/*.[ch]; do
        if grep -n '#include *[<"]\(sq[A-Za-z]*\|virtualMachine\|interp\|pharovm/[A-Za-z]*\|vmCallback\|cointerp\|cbkGlue\)\.h[>"]' "$f"; then
            echo "R1: $f includes a VM header"
            bad=1
        fi
    done
    # R2, and the planted call
    tmp=${build:-${TMPDIR:-/tmp}}/rules
    mkdir -p "$tmp"
    cp "$glue" "$tmp/cbkGlue.c"
    cp "$plugin" "$tmp/CallbackKitTestPlugin.c"
    files="$tmp/cbkGlue.c $tmp/CallbackKitTestPlugin.c"
    for f in $(echo "$extra" | tr ',' ' '); do
        cp "$f" "$tmp/$(basename "$f")"
        files="$files $tmp/$(basename "$f")"
    done
    for f in $files; do
        if ! kit_stack_rule "$f"; then
            echo "R2: $(basename "$f") breaks R-K2"
            bad=1
        fi
    done
    awk '{ print } /^callNBody\(cbk_op \*op, void \*s\)$/ { getline; print; print "\tinterpreterProxy->methodReturnValue(0);	/* planted */" }' \
        "$plugin" > "$tmp/planted.c"
    if ! grep -q 'planted' "$tmp/planted.c"; then
        echo "R2: could not plant a call (callNBody moved?)"
        bad=1
    elif kit_stack_rule "$tmp/planted.c" > "$tmp/planted.log"; then
        echo "R2: the planted methodReturnValue on a kit stack was NOT refused"
        bad=1
    else
        echo "R2: the planted call is refused: $(head -n 1 "$tmp/planted.log")"
    fi
    # the same call in a helper defined outside the region, which the region calls
    awk '/^\/\* CBK_KIT_STACK_BEGIN \*\/$/ { print "static void\nplantedHelper(void)\n{\n\tinterpreterProxy->methodReturnValue(0);\n}\n" }
         { print } /^callNBody\(cbk_op \*op, void \*s\)$/ { getline; print; print "\tplantedHelper();	/* planted */" }' \
        "$plugin" > "$tmp/plantedhelper.c"
    if ! grep -q 'plantedHelper();' "$tmp/plantedhelper.c" || ! grep -q '^plantedHelper(void)$' "$tmp/plantedhelper.c"; then
        echo "R2: could not plant a helper (callNBody or the region's marker moved?)"
        bad=1
    elif kit_stack_rule "$tmp/plantedhelper.c" > "$tmp/plantedhelper.log"; then
        echo "R2: the planted helper's methodReturnValue, called from a kit stack, was NOT refused"
        bad=1
    else
        echo "R2: the planted helper's call is refused: $(head -n 1 "$tmp/plantedhelper.log")"
    fi
    # R3
    if code_lines "$glue" "$plugin" | grep -E '(^|[^A-Za-z0-9_])(signed64BitIntegerFor|positive64BitIntegerFor|clone|stringForCString|methodReturnString|instantiateClassindexableSizeisPinned)[[:blank:]]*\('; then
        echo "R3: an eden-only allocator"
        bad=1
    fi
    sites=$(code_lines "$glue" "$plugin" | awk '
        { file = $1; sub(/^[^:]*:[0-9]+: /, "") }
        /^[A-Za-z_][A-Za-z0-9_]*\(/ && !/;[ \t]*$/ { fn = $0; sub(/\(.*/, "", fn) }
        /^}/ { fn = "" }
        /floatObjectOf/ { print (fn == "" ? "?" : fn) }')
    if test "$sites" != floatObject; then
        echo "R3: floatObjectOf is called in:" $sites
        bad=1
    fi
    if ! awk '/^floatObject\(double d\)$/ { on = 1 } on && /isSmallFloatValue\(d\)/ { found = 1 } on && /^}/ { on = 0 } END { exit !found }' "$glue"; then
        echo "R3: floatObject does not test isSmallFloatValue first"
        bad=1
    fi
    # R4
    want=$(echo $plugin_primitives | tr ' ' '\n' | sort)
    names=$(echo "$want" | sed 's/:.*//')
    declared=$(sed -n 's/^EXPORT(sqInt) \(primitive[A-Za-z0-9]*\)(void);$/\1/p' "$plugin" | sort)
    defined=$( { awk '/^EXPORT\(sqInt\)$/ { getline; if (match($0, /^primitive[A-Za-z0-9]*\(void\)$/)) { sub(/\(.*/, ""); print } }' "$plugin"
                 grep -q '^CBK_PRIMITIVES$' "$plugin" && printf 'primitiveCallbackClose\nprimitiveCallbackInfo\nprimitiveCallbackResume\n'; } | sort)
    rows=$(sed -n 's/^	{(void\*)_m, "\(primitive[A-Za-z0-9]*\)\\000\\00\([0-7]\)", (void\*)\(primitive[A-Za-z0-9]*\)},$/\1:\2 \3/p' "$plugin" \
        | awk '{ split($1, p, ":") } p[1] == $2 { print $1 } p[1] != $2 { print "mismatch:" $1 "/" $2 }' | sort)
    depths=$(sed -n 's/^EXPORT(signed char) \(primitive[A-Za-z0-9]*\)AccessorDepth = \([0-9]\);$/\1:\2/p' "$plugin" | sort)
    for set in declared defined; do
        eval "value=\$$set"
        if test "$value" != "$names"; then
            echo "R4: the $set primitives are:" $value
            bad=1
        fi
    done
    for set in rows depths; do
        eval "value=\$$set"
        if test "$value" != "$want"; then
            echo "R4: the $set are:" $value
            bad=1
        fi
    done
    # R5
    commons=$(cd "$PLUGIN/src/common" && ls *.c 2>/dev/null) || true
    if test "$commons" != CallbackKitTestPlugin.c; then
        echo "R5: src/common holds:" $commons
        bad=1
    fi
    if test $bad = 0; then
        echo "R1 R2 R3 R4 R5 ok"
    else
        echo "R FAILED"
        failed=1
    fi
}

if selected R || selected rules; then
    rules
fi

# the VM's headers (--vm-build)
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
vmdefs="-DLSB_FIRST=1 -DIMMUTABILITY=1 -DCOGMTVM=0 -DDEBUGVM=0 -D_FILE_OFFSET_BITS=64"

coro_supported=0
if printf '#include "cbk.h"\n#if !CBK_CORO_SUPPORTED\n#error no switch\n#endif\n' \
        | $cc -E $kitinc -x c - > /dev/null 2>&1; then
    coro_supported=1
fi
if test -n "$emsdk"; then
    em=$emsdk/upstream/emscripten
    node=$(ls -d "$emsdk"/node/*/bin/node 2>/dev/null | sort -V | tail -n 1)
fi
lanes=
for lane in $all_lanes; do
    if test -n "$only"; then
        selected $lane || continue
    else
        case $lane in
        coro|coro-asan) vm_headers || { echo "== $lane skipped: no --vm-build"; continue; } ;;
        cross-win) test -n "$mingw" || { echo "== cross-win skipped: no --mingw-headers"; continue; } ;;
        wasm) { test -n "$emsdk" && vm_headers; } || { echo "== wasm skipped: no --emsdk or no --vm-build"; continue; } ;;
        esac
    fi
    lanes="$lanes $lane"
done
if test -z "$lanes"; then
    test $failed = 0 && echo "run-c-tests: all lanes passed" || echo "run-c-tests: FAILED"
    exit $failed
fi
if test -n "$build"; then
    mkdir -p "$build"
    build=$(cd "$build" && pwd)
else
    build=$(mktemp -d "${TMPDIR:-/tmp}/cbktest.XXXXXX")
    trap 'rm -rf "$build"' EXIT
fi

# run NAME COMMAND...: one run of a lane's test
run() {
    name=$1
    shift
    echo "-- $name"
    if "$@"; then
        return 0
    fi
    echo "-- $name: FAILED"
    return 1
}

core_lane() {
    echo "== core"
    dir=$build/core
    mkdir -p "$dir"
    if test $coro_supported = 0; then
        echo "   (CBK_CORO_SUPPORTED is 0 here: the refusals only)"
    fi
    if ! (cd "$dir" && $cc -std=gnu99 -O2 $strict $kitinc -c $core_sources) > "$dir/build.log" 2>&1 ||
       ! $cc -std=gnu99 -O2 -Wall $kitinc -o "$dir/kittest" "$SRCDIR/tests/kittest.c" "$dir"/*.o -lpthread > "$dir/build.log" 2>&1; then
        cat "$dir/build.log"
        echo "== core: FAILED (build)"
        failed=1
        return 0
    fi
    ok=1
    run "the coroutine backend" "$dir/kittest" || ok=0
    run "PHARO_CBK_BACKEND=none" env PHARO_CBK_BACKEND=none "$dir/kittest" || ok=0
    if test $ok = 1; then echo "== core: ok"; else echo "== core: FAILED"; failed=1; fi
}

# glue_build DIR CC "FLAGS" MODE: kittest with both parts in DIR
glue_build() {
    gdir=$1 gcc_=$2 gflags=$3 gmode=$4
    mkdir -p "$gdir"
    modedefs=
    test "$gmode" = builtin && modedefs="-DSQUEAK_BUILTIN_PLUGIN -DGLUE_BUILTIN"
    (cd "$gdir" && $gcc_ -std=gnu99 $gflags $vmdefs $modedefs $kitinc $vminc -DCBK_TEST_GLUE -c \
        $core_sources $glue_sources "$SRCDIR/tests/fakevm.c" "$SRCDIR/tests/kittest.c" &&
        $gcc_ $gflags -o kittest *.o -lpthread -lm)
}

coro_lane() {
    lane=$1
    echo "== $lane"
    if ! vm_headers; then
        echo "== $lane: FAILED: --vm-build DIR, a configured VM tree with its generated sources, is required"
        failed=1
        return 0
    fi
    vminc="-isystem $vmconfig -isystem $vminterp -isystem $REPO/include -isystem $REPO/include/pharovm
 -isystem $REPO/include/pharovm/common -isystem $REPO/include/pharovm/$vmplatform"
    ok=1
    if test $lane = coro; then
        for mode in "" -DSQUEAK_BUILTIN_PLUGIN; do
            for f in $glue_sources; do
                if ! $cc -std=gnu99 -fsyntax-only $strict $vmdefs $mode $kitinc $vminc "$f"; then
                    echo "-- $(basename "$f") ${mode:-(shared library)}: FAILED (-Wall -Wextra -Werror)"
                    ok=0
                fi
            done
        done
        test $ok = 1 && echo "-- the glue and the plugin compile with $strict, shared and builtin"
        if command -v cmake > /dev/null; then
            mkdir -p "$build/coro"
            if cmake -DSOURCE="$PLUGIN/src/common/CallbackKitTestPlugin.c" -DTABLE=CallbackKitTestPlugin_exports \
                    -DOUTPUT="$build/coro/CallbackKitTestPlugin_primitives.c" -P "$REPO/cmake/emscripten/genPrimitiveTable.cmake" \
                && $cc -std=gnu99 -fsyntax-only -Wall -Werror $vmdefs -DSQUEAK_BUILTIN_PLUGIN $kitinc $vminc \
                    -I"$PLUGIN/src/common" "$build/coro/CallbackKitTestPlugin_primitives.c"; then
                echo "-- genPrimitiveTable.cmake: $(grep -c '^static void w_' "$build/coro/CallbackKitTestPlugin_primitives.c") trampolines, ok"
            else
                echo "-- genPrimitiveTable.cmake: FAILED"
                ok=0
            fi
        fi
        for mode in shared builtin; do
            if ! glue_build "$build/coro/$mode" "$cc" "-O2 -g" $mode > "$build/coro/$mode.log" 2>&1; then
                cat "$build/coro/$mode.log"
                echo "-- $mode: FAILED (build)"
                ok=0
                continue
            fi
            run "the plugin as a $mode plugin" "$build/coro/$mode/kittest" || ok=0
        done
    else
        if ! glue_build "$build/coro-asan" gcc "-O1 -g $asan" shared > "$build/coro-asan.log" 2>&1; then
            cat "$build/coro-asan.log"
            echo "== coro-asan: FAILED (build)"
            failed=1
            return 0
        fi
        run "AddressSanitizer, UndefinedBehaviorSanitizer, leaks" env ASAN_OPTIONS=detect_leaks=1 \
            UBSAN_OPTIONS=print_stacktrace=1 "$build/coro-asan/kittest" || ok=0
        run "PHARO_CBK_BACKEND=none" env PHARO_CBK_BACKEND=none ASAN_OPTIONS=detect_leaks=1 "$build/coro-asan/kittest" || ok=0
    fi
    if test $ok = 1; then echo "== $lane: ok"; else echo "== $lane: FAILED"; failed=1; fi
}

cross_win_lane() {
    echo "== cross-win"
    if test -z "$mingw" || ! test -f "$mingw/clangarm64/include/windows.h"; then
        echo "== cross-win: FAILED: --mingw-headers DIR with DIR/clangarm64/include/windows.h is required"
        failed=1
        return 0
    fi
    readobj=$(command -v llvm-readobj || ls /usr/bin/llvm-readobj-* 2>/dev/null | sort -V | tail -n 1)
    nm=$(command -v llvm-nm || ls /usr/bin/llvm-nm-* 2>/dev/null | sort -V | tail -n 1)
    nm=${nm:-nm}
    # the headers package has no winpthreads: a two-line pthread.h for the
    # VM's headers (pthread_t, pthread_self) and an empty pthread_time.h for
    # time.h
    stubs=$build/cross-win/stubs
    mkdir -p "$stubs"
    printf '/* run-c-tests.sh: the VM headers need pthread_self only */\n#include <stdint.h>\ntypedef uintptr_t pthread_t;\npthread_t pthread_self(void);\n' > "$stubs/pthread.h"
    printf '/* run-c-tests.sh: winpthreads is not in the headers package */\n' > "$stubs/pthread_time.h"
    ok=1
    for target in x86_64-w64-mingw32 aarch64-w64-mingw32; do
        dir=$build/cross-win/$target
        mkdir -p "$dir"
        win="--target=$target -nostdlibinc -isystem $stubs -isystem $mingw/clangarm64/include -fdeclspec -mms-bitfields -D_MT
 -DWIN32_LEAN_AND_MEAN -D_WIN32_WINNT=0x0600"
        if ! (cd "$dir" && clang -std=gnu99 -O2 $win $strict $kitinc -c $core_sources) > "$dir/build.log" 2>&1; then
            cat "$dir/build.log"
            echo "-- $target: the kit: FAILED (compile)"
            ok=0
            continue
        fi
        kitc="; tests/kittest.c compiled"
        if ! (cd "$dir" && clang -std=gnu99 -O2 $win $strict $kitinc -c "$SRCDIR/tests/kittest.c") > "$dir/kittest.log" 2>&1; then
            cat "$dir/kittest.log"
            echo "-- $target: tests/kittest.c: FAILED (compile)"
            ok=0 kitc=
        fi
        rm -f "$dir/kittest.o"
        if ! $nm "$dir/cbkCoroFibers.o" 2>/dev/null | grep -q 'cbk_stack_resume'; then
            echo "-- $target: cbkCoroFibers.o has no cbk_stack_resume (the Fibers were not compiled)"
            ok=0
        fi
        exports=
        if test -n "$readobj"; then
            for o in "$dir"/*.o; do
                if "$readobj" --coff-directives "$o" | grep -q -- '-export:'; then
                    exports="$exports $(basename "$o")"
                fi
            done
        fi
        if test -n "$exports"; then
            echo "-- $target: FAILED: '-export:' in" $exports
            ok=0
        else
            echo "-- $target: src/core and src/coro (Fibers), $strict, no -export:$kitc"
        fi
        if ! vm_headers; then
            echo "-- $target: the glue skipped (no --vm-build)"
            continue
        fi
        sed 's/^#define SIZEOF_LONG 8$/#define SIZEOF_LONG 4/' "$vmconfig/config.h" > "$stubs/config.h"
        wvm="-isystem $stubs -isystem $vminterp -isystem $REPO/include -isystem $REPO/include/pharovm
 -isystem $REPO/include/pharovm/common -isystem $REPO/include/pharovm/win"
        for mode in "" -DSQUEAK_BUILTIN_PLUGIN; do
            sub=$dir/glue${mode:+-builtin}
            mkdir -p "$sub"
            if ! (cd "$sub" && clang $win -std=gnu99 -O2 $strict $mode $vmdefs $kitinc $wvm -c $glue_sources) > "$sub/build.log" 2>&1; then
                cat "$sub/build.log"
                echo "-- $target: the glue and plugin ${mode:-(DLL)}: FAILED"
                ok=0
            fi
        done
        if test -n "$readobj" && test -f "$dir/glue/CallbackKitTestPlugin.o"; then
            have=$("$readobj" --coff-directives "$dir/glue/CallbackKitTestPlugin.o" | tr ' ' '\n' | sed -n 's/^-export:\([^,]*\).*/\1/p' | sort)
            want=$( { echo $plugin_primitives | tr ' ' '\n' | sed 's/:.*//'
                      echo $plugin_primitives | tr ' ' '\n' | sed 's/:.*/AccessorDepth/'
                      printf 'getModuleName\ninitialiseModule\nsetInterpreter\nshutdownModule\n'; } | sort)
            kitex=$("$readobj" --coff-directives "$dir/glue/cbkGlue.o" "$dir/glue-builtin/CallbackKitTestPlugin.o" | grep -c -- '-export:' || true)
            if test "$have" = "$want" && test "$kitex" = 0; then
                echo "-- $target: the glue and the plugin (DLL and builtin) against windows.h; the DLL exports exactly" \
                    "its $(echo "$have" | wc -l) names, the kit's object and the builtin nothing"
            else
                echo "-- $target: exports:" $have "(kit/builtin directives: $kitex)"
                ok=0
            fi
        fi
    done
    if test $ok = 1; then echo "== cross-win: ok"; else echo "== cross-win: FAILED"; failed=1; fi
}

wasm_lane() {
    echo "== wasm"
    if test -z "$em" || ! test -x "$em/emcc" || ! test -x "$node" || ! vm_headers; then
        echo "== wasm: FAILED: --emsdk (emcc and node) and --vm-build are required"
        failed=1
        return 0
    fi
    dir=$build/wasm
    mkdir -p "$dir"
    vminc="-isystem $vmconfig -isystem $vminterp -isystem $REPO/include -isystem $REPO/include/pharovm
 -isystem $REPO/include/pharovm/common -isystem $REPO/include/pharovm/unix"
    if ! "$em/emcc" -std=gnu99 -O2 -m64 $strict -Wno-unused-function $vmdefs -DSQUEAK_BUILTIN_PLUGIN -DGLUE_BUILTIN $kitinc $vminc \
            -DCBK_TEST_GLUE -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=16GB -o "$dir/kittest.js" \
            $core_sources $glue_sources "$SRCDIR/tests/fakevm.c" "$SRCDIR/tests/kittest.c" > "$dir/build.log" 2>&1; then
        cat "$dir/build.log"
        echo "== wasm: FAILED (build)"
        failed=1
        return 0
    fi
    if run "emcc -m64 under node: no backend, every operation refused" "$node" "$dir/kittest.js"; then
        echo "== wasm: ok"
    else
        echo "== wasm: FAILED"
        failed=1
    fi
}

for name in $lanes; do
    case $name in
    core) core_lane ;;
    coro|coro-asan) coro_lane $name ;;
    cross-win) cross_win_lane ;;
    wasm) wasm_lane ;;
    esac
done

if test $failed = 0; then
    echo "run-c-tests: all lanes passed"
else
    echo "run-c-tests: FAILED"
fi
exit $failed
