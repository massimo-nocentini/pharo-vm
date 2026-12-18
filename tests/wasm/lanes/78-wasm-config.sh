#!/bin/sh
# 78-wasm-config - WebAssembly build tuning, link shape, CMake guards and python lookup
#
#   verify-ir  src/llvmir/tools/verify_ir.py --self-test: verifies the
#              build-time LLVM-IR static verifier self-tests pass;
#   narrow     tests/wasm/narrow.test.mjs, the unit tests of
#              packaging/emscripten/tools/wasm-narrow.mjs;
#   links      the links of the build (WASM_DIR/cmake) are what its settings
#              say: the memories of WASM_NODE_MEMORY64 and WASM_WEB_MEMORY64
#              (in the modules too), and the passes and wasm-narrow.mjs of
#              WASM_TUNE=NARROW only for a 32-bit memory;
#   off        with LLVM_IR_INTERP=OFF, WASM_TUNE=OFF and
#              WASM_NODE_MEMORY64=1 (and PHARO_WASM_PYTHON3=/bin/false, proving
#              the stock interpreter needs no python), a tree configured here
#              (without the libraries) compiles the generated interp.c,
#              unchanged (but for the trampolines of genPrimitiveTable.cmake,
#              which includes it), and nothing of LLVM-IR; the node VM is
#              linked with memory64, and neither VM is tuned.  Bad values of
#              settings, legacy WASM_FAST_INTERP=ON without LLVM_IR_INTERP,
#              and a missing python3 with LLVM_IR_INTERP=ON stop CMake;
#              stale WASM_FAST_INTERP=OFF is unset from the cache;
#   python     the python3 that runs the LLVM-IR lowering tools is
#              EMSDK_PYTHON, or the one of the PATH, as it is at each
#              configure, or the one of PHARO_WASM_PYTHON3.
#
# Environment (from make wasm-check): NODE, WASM_DIR, GEN, SRCDIR, TEST_DIR.
# off/python need GEN (holding generated/64) and the emcmake/cmake of
# WASM_DIR/config.make; narrow and verify-ir run independently.

SRCDIR=$(cd "${SRCDIR:-$(dirname "$0")/../../..}" && pwd)
TEST_DIR=${TEST_DIR:+$TEST_DIR/78-wasm-config}
# (the defaults of WASM_DIR, TEST_DIR and NODE, and the checks)
. "$SRCDIR/tests/wasm/lib/common.sh"
lane=wasm-config

python=${PYTHON:-${EMSDK_PYTHON:-python3}}
setting() { sed -n "s/^$1:[A-Z]*=//p" "$WASM_DIR/cmake/CMakeCache.txt" 2>/dev/null; }
echo "78-wasm-config: LLVM_IR_INTERP=$(setting LLVM_IR_INTERP) LLVM_IR_AOT=$(setting LLVM_IR_AOT) WASM_TUNE=$(setting WASM_TUNE) WASM_NODE_MEMORY64=$(setting WASM_NODE_MEMORY64) WASM_WEB_MEMORY64=$(setting WASM_WEB_MEMORY64)"
cd "$TEST_DIR" || exit 1

# ---- verify-ir
if ! "$python" -I -c 'import sys; sys.exit(sys.version_info < (3, 7))' 2>/dev/null; then
    skip_check verify-ir "no python3 >= 3.7 ($python)"
elif run verify-ir limit "$timeout" "$python" -I "$SRCDIR/src/llvmir/tools/verify_ir.py" --self-test; then
    if test "$status" -ne 0; then
	fail verify-ir "exit status $status"
    else
	ok verify-ir "$(tail -n 1 smoke.out)"
    fi
fi

# ---- narrow
if run narrow limit "$timeout" "$NODE" "$SRCDIR/tests/wasm/narrow.test.mjs"; then
    if test "$status" -ne 0; then fail narrow "exit status $status"; else ok narrow "$(sed 's/^ok *//' smoke.out)"; fi
fi

# ---- links and off
# linked TREE TARGET: the link command of TARGET, and what runs after it
linked() {
    for f in "$1/CMakeFiles/$2.dir/link.txt" "$1/CMakeFiles/$2.dir/build.make"; do
	if test -f "$f"; then cat "$f"; fi
    done
    for f in "$1"/build*.ninja; do
	if test -f "$f"; then
	    awk -v rule="^C(XX)?_EXECUTABLE_LINKER__$2(_[A-Za-z]*)?\$" '
		/^build / { found = 0; for (i = 2; i <= NF; i++) if ($i ~ rule) found = 1 }
		/^build / || /^  / { if (found) print; next }
		{ found = 0 }' "$f"
	fi
    done
}
# links_are TREE NAME TARGET MEMORY64 TUNED: the links of TARGET are those
links_are() {
    linked "$1" "$3" >links.txt
    case $4 in
	2) wanted='-sMEMORY64=2' ;;
	*) wanted='-m64' ;;
    esac
    if ! test -s links.txt; then
	fail "$2" "no link command of $3 in $1"
    elif test "$4" != 2 && grep -q -e '-sMEMORY64=2' links.txt; then
	fail "$2" "$3 is linked with -sMEMORY64=2, and not with memory64"
    elif ! grep -q -e "$wanted" links.txt; then
	fail "$2" "$3 is linked without $wanted"
    elif test "$5" = yes && ! { grep -q -e '--low-memory-unused' links.txt && grep -q 'wasm-narrow\.mjs.* .*\.wasm' links.txt; }; then
	fail "$2" "$3 is linked without the passes of WASM_TUNE=NARROW, or is not narrowed"
    elif test "$5" = no && grep -q -e '--low-memory-unused' -e 'wasm-narrow\.mjs.* .*\.wasm' links.txt; then
	fail "$2" "$3 is tuned"
    else
	return 0
    fi
    return 1
}
# memory_of MODULE: 32 or 64, the index type of its memory
memory_of() {
    "$NODE" -e '
const b = require("fs").readFileSync(process.argv[1]); let p = 8;
const u = () => { let n = 0, k = 1, x; do { x = b[p++]; n += (x & 127) * k; k *= 128; } while (x & 128); return n; };
while (p < b.length) { const id = b[p++], n = u(), q = p; if (id === 5) { u(); console.log(b[p] & 4 ? 64 : 32); } p = q + n; }' "$1"
}
if ! test -f "$WASM_DIR/cmake/CMakeCache.txt"; then
    skip_check links "no wasm CMake tree in $WASM_DIR/cmake"
else
    checks=$((checks + 1))
    name=links
    tuned=no
    if test "$(setting WASM_TUNE)" = NARROW && ! setting CMAKE_BUILD_TYPE | grep -q Debug; then tuned=yes; fi
    good=yes
    for t in pharo:WASM_NODE_MEMORY64:node/pharo pharo-web:WASM_WEB_MEMORY64:web/pharo-web; do
	target=${t%%:*} memory=$(setting "$(echo "$t" | cut -d: -f2)") module=$WASM_DIR/${t##*:}.wasm
	if test "$memory" = 2; then links_are "$WASM_DIR/cmake" links $target 2 $tuned || good=no
	else links_are "$WASM_DIR/cmake" links $target 1 no || good=no
	fi
	bits=64
	if test "$memory" = 2; then bits=32; fi
	if test $good = yes && test "$(memory_of "$module")" != $bits; then
	    good=no
	    fail links "$module has not a $bits-bit memory"
	fi
    done
    if test $good = yes; then ok links "node: WASM_NODE_MEMORY64=$(setting WASM_NODE_MEMORY64), web: WASM_WEB_MEMORY64=$(setting WASM_WEB_MEMORY64), tuned: $tuned"; fi
fi

# configure SETTING ...: the CMake tree off, of those settings (made once:
# most of the time goes to the tests of the compiler)
configure() {
    limit 600 $emcmake "$cmake" -S "$SRCDIR" -B off -DWASM_FFI=OFF -DWASM_FREETYPE=OFF -DWASM_WORLD=OFF \
	-DFEATURE_PLUGIN_SIMDJSON=OFF -DFEATURE_PLUGIN_SIMDUTF=OFF -DFEATURE_PLUGIN_TIMSORT=OFF -DFEATURE_PLUGIN_CMARK=OFF \
	-DFEATURE_PLUGIN_PCRE2=OFF -DFEATURE_PLUGIN_SQLITE=OFF \
	"-DWASM_IMAGE_ZIP=$SRCDIR/README.md" "-DGENERATED_SOURCE_DIR=$generated" "-DNODE_JS_EXECUTABLE=$node" "$@" \
	-C "$SRCDIR/cmake/Emscripten.cache.cmake" >configure.out 2>&1 </dev/null
}
recorded() { sed -n "s/^$1 = //p" "$WASM_DIR/config.make" 2>/dev/null; }
emcmake=$(recorded EMCMAKE)
cmake=$(recorded CMAKE)
node=$(command -v "$NODE" || echo "$NODE")
gen_ok=no
if test -n "$GEN" && test -f "$GEN/vm/src/interp.c"; then
    GEN=$(cd "$GEN" && pwd)
    generated=${GEN%/generated/64}
    if test "$generated" != "$GEN"; then gen_ok=yes; fi
fi
if test "$gen_ok" != yes || ! test -x "$emcmake" || ! command -v "$cmake" >/dev/null 2>&1; then
    skip_check off "no generated/64 in GEN, or no emcmake and cmake of $WASM_DIR/config.make"
else
    checks=$((checks + 1))
    name=off
    rm -rf off
    # Prove stock interpreter configures cleanly without python3 (PHARO_WASM_PYTHON3=/bin/false)
    if ! configure -DLLVM_IR_INTERP=OFF -DLLVM_IR_AOT=OFF -DWASM_TUNE=OFF -DWASM_NODE_MEMORY64=1 -DPHARO_WASM_PYTHON3=/bin/false; then
	fail off "the tree of LLVM_IR_INTERP=OFF is not configured: $(tail -n 5 configure.out | tr '\n' ' ' | cut -c 1-300)"
    elif ! { "$cmake" "-DSOURCE=$GEN/vm/src/interp.c" -DTABLE=vm_exports "-DOUTPUT=$TEST_DIR/off.c" -DMARKERS=ON \
	    -P "$SRCDIR/cmake/emscripten/genPrimitiveTable.cmake" >configure.out 2>&1 && grep -q "^#include \".*/vm/src/interp\.c\"" off.c; }; then
	fail off "genPrimitiveTable.cmake does not include interp.c: $(tail -n 3 configure.out | tr '\n' ' ')"
    elif grep -rqE 'prepare_interp|prepare-interp|lower-pass1-wasm|interp_llvmir|interp_pass1_wasm' off/CMakeFiles/PharoVMCore.dir off/build*.ninja 2>/dev/null; then
	fail off "LLVM-IR interpreter is compiled with LLVM_IR_INTERP=OFF"
    elif ! grep -rqs "DSOURCE=$GEN/vm/src/interp\.c" off/CMakeFiles/PharoVMCore.dir off/build.ninja; then
	fail off "the interpreter compiled with LLVM_IR_INTERP=OFF is not $GEN/vm/src/interp.c"
    elif test -d off/CMakeFiles/pharo-web-stock.dir || grep -qs 'pharo-web-stock' off/build.ninja 2>/dev/null; then
	fail off "pharo-web-stock target should not exist when LLVM_IR_INTERP=OFF"
    elif links_are off off pharo 1 no && links_are off off pharo-web 2 no; then
	ok off
    fi

    # refused NAME TEXT SETTING ...: those settings stop CMake, with TEXT
    refused() {
	name=$1 text=$2; shift 2
	checks=$((checks + 1))
	if configure -DLLVM_IR_INTERP=OFF -DLLVM_IR_AOT=OFF -DWASM_TUNE=OFF -DWASM_NODE_MEMORY64=1 "$@"; then
	    fail "$name" "CMake does not stop"
	elif ! tr '\n' ' ' <configure.out | tr -s ' ' | grep -q "$text"; then
	    fail "$name" "CMake does not say '$text': $(tail -n 12 configure.out | tr '\n' ' ' | cut -c 1-400)"
	else
	    ok "$name"
	fi
    }
    refused off-tune "WASM_TUNE must be NARROW or OFF, not 'ON'" -DWASM_TUNE=ON
    refused off-memory "WASM_NODE_MEMORY64 must be 1 or 2, not '3'" -DWASM_NODE_MEMORY64=3
    refused off-fast-interp "WASM_FAST_INTERP is gone" -DWASM_FAST_INTERP=ON

    checks=$((checks + 1))
    name=off-fast-interp-unset
    if ! configure -DLLVM_IR_INTERP=OFF -DLLVM_IR_AOT=OFF -DWASM_TUNE=OFF -DWASM_NODE_MEMORY64=1 -DWASM_FAST_INTERP=OFF; then
	fail off-fast-interp-unset "CMake refused -DWASM_FAST_INTERP=OFF: $(tail -n 5 configure.out | tr '\n' ' ' | cut -c 1-300)"
    elif grep -q '^WASM_FAST_INTERP:' off/CMakeCache.txt; then
	fail off-fast-interp-unset "WASM_FAST_INTERP was left in CMakeCache.txt"
    else
	ok off-fast-interp-unset
    fi

    # a python of EMSDK_PYTHON that is gone at the next configure (an emsdk
    # that was updated), then one by its name, then none; also verify stale
    # WASM_FAST_INTERP=ON with LLVM_IR_INTERP=ON is unset cleanly and
    # pharo-web-stock is configured when LLVM_IR_INTERP=ON
    if "$python" -I -c 'import sys; sys.exit(sys.version_info < (3, 7))' 2>/dev/null; then
	checks=$((checks + 1))
	name=python
	real=$(command -v "$python")
	with_llvmir() { configure -DLLVM_IR_INTERP=ON -DLLVM_IR_AOT=OFF -DWASM_TUNE=OFF -DWASM_NODE_MEMORY64=1 -DPHARO_WASM_PYTHON3= "$@"; }
	made_by() { grep -rqsE "(^|[[:space:]\"'])$1 -I .*verify_ir\.py" off/CMakeFiles/llvmir_verify.dir off/CMakeFiles/PharoVMCore.dir off/build.ninja; }
	# (links: emcmake sets EMSDK_PYTHON to what Python says that it is)
	for d in python-1 python-2; do
	    mkdir -p $d && ln -sf "$real" $d/python3
	done
	if ! ( EMSDK_PYTHON=$TEST_DIR/python-1/python3; export EMSDK_PYTHON; with_llvmir -DWASM_FAST_INTERP=ON ) || ! made_by "$TEST_DIR/python-1/python3"; then
	    fail python "EMSDK_PYTHON does not run LLVM-IR tools: $(tail -n 5 configure.out | tr '\n' ' ' | cut -c 1-300)"
	elif grep -q '^WASM_FAST_INTERP:' off/CMakeCache.txt; then
	    fail python "stale WASM_FAST_INTERP=ON was not unset from CMakeCache.txt when LLVM_IR_INTERP=ON"
	elif ! test -d off/CMakeFiles/pharo-web-stock.dir && ! grep -qs 'pharo-web-stock' off/build.ninja 2>/dev/null; then
	    fail python "pharo-web-stock target is missing when LLVM_IR_INTERP=ON and WASM_STOCK_INTERP=ON"
	elif rm -r python-1; ! ( EMSDK_PYTHON=$TEST_DIR/python-2/python3; export EMSDK_PYTHON; with_llvmir ) || ! made_by "$TEST_DIR/python-2/python3"; then
	    fail python "the python3 of the configure before is gone, and EMSDK_PYTHON not taken: $(tail -n 5 configure.out | tr '\n' ' ' | cut -c 1-300)"
	elif rm -r python-2; ! ( EMSDK_PYTHON=; unset EMSDK_PYTHON; PATH=$(dirname "$real"):$PATH; with_llvmir ) || made_by "$TEST_DIR/python-2/python3" || ! grep -rqsE "verify_ir\.py" off/CMakeFiles/llvmir_verify.dir off/CMakeFiles/PharoVMCore.dir off/build.ninja; then
	    # (emcmake may re-export EMSDK_PYTHON from its own python; either way the deleted python-2 must not be used)
	    fail python "the python3 of the configure before is gone, and fallback python not taken: $(tail -n 5 configure.out | tr '\n' ' ' | cut -c 1-300)"
	elif ! ( PATH=$(dirname "$real"):$PATH; with_llvmir "-DPHARO_WASM_PYTHON3=$(basename "$real")" ) || ! made_by "$(basename "$real")"; then
	    fail python "PHARO_WASM_PYTHON3 is not taken by its name: $(tail -n 5 configure.out | tr '\n' ' ' | cut -c 1-300)"
	else
	    ok python
	fi
    else
	skip_check python "no python3 >= 3.7 ($python)"
    fi
    refused off-python "LLVM_IR_INTERP=ON needs python3 .* /bin/false is none" -DLLVM_IR_INTERP=ON -DPHARO_WASM_PYTHON3=/bin/false
fi
rm -rf off off.c python-1 python-2 links.txt configure.out smoke.out smoke.err
finish 78-wasm-config
