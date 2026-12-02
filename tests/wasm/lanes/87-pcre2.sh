#!/bin/sh
# 87-pcre2 - the PCRE2Plugin (PCRE2 10.49), built in, and its Smalltalk package
#
# build-wasm/node/pharo, then build-wasm/web/pharo-web.js, on copies of the
# stock image (plugins/PCRE2Plugin, docs/PCRE2.md):
#
#   builtin  Smalltalk vm listBuiltinModules has 'PCRE2Plugin (i)';
#   symbols  every builtin plugin shares one module, and a clean link proves
#            no two of them define the same name (wasm-ld pulls an archive
#            member only for an undefined symbol, so a second definition can
#            shadow the first in silence): llvm-nm --defined-only
#            --extern-only over every archive and object of the link
#            commands of pharo.wasm and pharo-web.wasm in the build tree
#            finds no strong name defined twice, as in lane 75; and the
#            Unicode tables of PCRE2 are there once: the 32-bit library
#            shares the 8-bit one's (cmake/pcre2.cmake), so
#            _pcre2_ucd_records_8 is defined and no _pcre2_ucd_*_32 is;
#   probe    plugins/PCRE2Plugin/tests/ci-load.st, the probe of the CI jobs,
#            on the stock image: the known answers of primitiveInfo,
#            primitiveCompile, primitiveScan and primitiveSubstitute, a
#            time-sliced search, a freed handle, and
#            'PCRE2Plugin emscripten 10.49 1 interp ok' (no JIT here);
#   load     plugins/PCRE2Plugin/tests/load-pcre2.st loads the groups Core
#            and Tests of BaselineOfPCRE2 with Metacello from the submodule
#            plugins/PCRE2Plugin/pcre2.st, finds the plugin, and the image is
#            saved: the checks below run on copies of it;
#   info     PCRE2Primitives pluginInfo is what primitiveInfo answers on the
#            web: protocol 1, 'emscripten', JIT state 2 (not compiled in),
#            the default time slice of 20 ms, the heap limit of 16 MiB, and
#            the parentheses cap of 250;
#   suite    tests/wasm/st/pcre2-lane.st runs the package PCRE2-Tests: no
#            failure and no error (the tests of the engine #jit skip
#            themselves here, and PCRE2TestdataTest runs PCRE2's testdata of
#            the build tree, cmake/deps/pcre2/pcre2-10.49/testdata, when it is
#            there, and skips otherwise; the large inputs scale down on
#            WebAssembly); Smalltalk growMemoryByAtLeast: 64 MiB must still
#            succeed after the suite (the C heap, which never shrinks, did
#            not take the window of old space);
#   slice    pcre2-lane.st's catastrophic search (16 KiB of lines of 14 'a',
#            '!' and LF, '(\w+\s?)*$' with MULTILINE and ANYCRLF, the limits
#            of PCRE2MatchContext strict, the default slice of 20 ms), through
#            primitiveScan, stopped after 3 INCOMPLETE answers: no single call
#            over $threshold ms, and a process of priority 50 waiting on
#            Delays ran while the search went on; then 20 searches that each
#            answer END in one call (no match in 200,000 characters) let it
#            run too when they take 40 ms or more (the glue resets the poll
#            countdown after every call, not only after INCOMPLETE);
#   web      the suite again in pharo-web (the MEMORY64=2 module of the
#            pages), through packaging/emscripten/web/vm-driver.js and the
#            REPL of the Console page, as lanes 69 and 79 run theirs.
#
# The threshold of slice: PCRE2's interpreter, the only engine on
# WebAssembly, cuts a search only between matches, so a call can outlast its
# slice by one match attempt.  Measured on 2026-12-02 on the engine-wasm lane
# of plugins/PCRE2Plugin/tests/run-c-tests.sh (node of the emsdk, the strict
# limits, 20 ms slices): the worst single call of this search took 21.1 ms,
# and T(100,000), one start position at the strict match limit, 3.2 to
# 3.6 ms.  The threshold is max(200 ms, 1.5 x 21.1 ms) = 200 ms
# (docs/PCRE2.md, Blocking and time slices).  A run over it runs again, up to
# WASM_CHECK_TRIES runs (lib/common.sh).
#
# Skipped when the CMake cache of the build turns FEATURE_PLUGIN_PCRE2 off.
# Fails when the submodule is not checked out (git submodule update --init
# plugins/PCRE2Plugin/pcre2.st).  PCRE2 is written for Pharo 12 to 15: every
# stock image runs the lane.  The probe, the load, the suite, the slice and
# the web run are each stopped after 600 s; the lane prints its time.
#
# Environment (from make wasm-check): NODE, WASM_DIR, SRCDIR, TEST_DIR, and
# WASM_CHECK_TIMEOUT (see lib/common.sh); LLVM_NM, the llvm-nm of the
# symbols check (by default the one next to the emcc of the build).

SRCDIR=$(cd "${SRCDIR:-$(dirname "$0")/../../..}" && pwd)
TEST_DIR=${TEST_DIR:+$TEST_DIR/87-pcre2}
# (the defaults of WASM_DIR, TEST_DIR and NODE, and the checks)
. "$SRCDIR/tests/wasm/lib/common.sh"
lane=pcre2
started=$(date +%s)
PLUGIN=$SRCDIR/plugins/PCRE2Plugin
LANE_ST=$SRCDIR/tests/wasm/st/pcre2-lane.st
cache=$WASM_DIR/cmake/CMakeCache.txt
# (milliseconds: see the threshold above)
threshold=200
# (the VM of node reads the environment of the host: the JIT setting and
# the lane's own variables are this lane's choice)
unset PHARO_PCRE2_NO_JIT PCRE2_LANE_STEP PCRE2_TESTDATA_DIR PCRE2_ST_DIR

if ! grep -Eiq '^FEATURE_PLUGIN_PCRE2:BOOL=(ON|TRUE|YES|Y|1)$' "$cache" 2>/dev/null; then
    skip "the build has no PCRE2Plugin (FEATURE_PLUGIN_PCRE2 is off)"
fi
for f in "$WASM_DIR/node/pharo" "$WASM_DIR/web/pharo-web.js" "$WASM_DIR/web/pharo-web.wasm" \
    "$PLUGIN/tests/ci-load.st" "$PLUGIN/tests/load-pcre2.st" "$LANE_ST"; do
    if ! test -f "$f"; then
	echo "FAIL 87-pcre2: no $f"
	exit 1
    fi
done
if ! test -d "$PLUGIN/pcre2.st/src/BaselineOfPCRE2"; then
    echo "FAIL 87-pcre2: no $PLUGIN/pcre2.st/src (git submodule update --init plugins/PCRE2Plugin/pcre2.st)"
    exit 1
fi
version=$(cat "$WASM_DIR/image/stock/pharo.version" 2>/dev/null)
echo "87-pcre2: $WASM_DIR/node/pharo, Pharo $version"

pharo_run() { limit "$timeout" "$WASM_DIR/node/pharo" "$@"; }
P="pharo_run --headless Pharo.image --no-default-preferences"
# (the image with PCRE2 and PCRE2-Tests, which load saves)
loaded=$TEST_DIR/pcre2-image
# (PCRE2's own test data, from the archive the build unpacked)
testdata=$WASM_DIR/cmake/deps/pcre2/pcre2-10.49/testdata

# symbols: the strong names (not W or V) that two inputs of the link command
# in link.txt of the build tree define, as 'name input input...'; the inputs
# are its .a and .o operands, each once (CMake repeats some archives); and
# the names of PCRE2's Unicode tables the inputs define, in ucd.out
duplicates() (
    cd "$WASM_DIR/cmake" || exit 1
    inputs=$(tr ' ' '\n' <"$1" | grep '\.[ao]$' | awk '!seen[$0]++')
    test -n "$inputs" || { echo "no archive or object in $1" >&2; exit 1; }
    # -A: '<archive>:<member>: <address> <type> <name>', or '<object>: ...'
    # shellcheck disable=SC2086
    "$nm" -A --defined-only --extern-only $inputs >nm.out 2>nm.err || { cat nm.err >&2; exit 1; }
    awk '$NF ~ /^_pcre2_ucd_/ { print $NF }' nm.out | sort >"$2"
    awk '{ type = $(NF - 1); if (type ~ /^[WVwv]$/) next;
	   input = $1; sub(/:$/, "", input); print $NF, input }' nm.out \
	| sort | awk '{ count[$1]++; where[$1] = where[$1] " " $2 }
	END { for (name in count) if (count[name] > 1) print name where[name] }' | sort
    rm -f nm.out nm.err
)
symbols() {
    for target in pharo pharo-web; do
	link=$WASM_DIR/cmake/CMakeFiles/$target.dir/link.txt
	if ! test -f "$link"; then
	    echo "no link command $link" >&2
	    return 1
	fi
	found=$(duplicates "$link" "$check_dir/ucd-$target.out") || return 1
	count=$(printf '%s' "$found" | grep -c .)
	echo "$target: $count duplicate names"
	if test -n "$found"; then printf '%s\n' "$found" | head -20; fi
	ucd=$check_dir/ucd-$target.out
	echo "$target: $(grep -c '_8$' "$ucd") ucd tables of 8 bits, $(grep -c '_32$' "$ucd") of 32 bits"
    done
}
nm=${LLVM_NM:-}
if test -z "$nm"; then
    # (the emcc of the build is <emsdk>/upstream/emscripten/emcc, and llvm-nm
    # is in <emsdk>/upstream/bin)
    emcc=$(sed -n 's/^set(CMAKE_C_COMPILER "\(.*\)")$/\1/p' "$WASM_DIR"/cmake/CMakeFiles/*/CMakeCCompiler.cmake 2>/dev/null | head -n 1)
    if test -n "$emcc" && test -x "$(dirname "$(dirname "$emcc")")/bin/llvm-nm"; then
	nm=$(dirname "$(dirname "$emcc")")/bin/llvm-nm
    elif test -n "${EMSDK:-}" && test -x "$EMSDK/upstream/bin/llvm-nm"; then
	nm=$EMSDK/upstream/bin/llvm-nm
    else
	nm=$(command -v llvm-nm 2>/dev/null)
    fi
fi

probe() { limit 600 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences st "$PLUGIN/tests/ci-load.st"; }
load() (
    PCRE2_PLUGIN_DIR=$PLUGIN PCRE2_GROUPS='Core Tests' PCRE2_EXPECT_PLUGIN=yes
    export PCRE2_PLUGIN_DIR PCRE2_GROUPS PCRE2_EXPECT_PLUGIN
    limit 600 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences \
	st --save --quit "$PLUGIN/tests/load-pcre2.st"
)
suite() (
    PCRE2_LANE_STEP=suite; export PCRE2_LANE_STEP
    if test -d "$testdata"; then PCRE2_TESTDATA_DIR=$testdata; export PCRE2_TESTDATA_DIR; fi
    limit 600 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences st --quit "$LANE_ST"
)
slice() (
    PCRE2_LANE_STEP=slice; export PCRE2_LANE_STEP
    limit 600 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences st --quit "$LANE_ST"
)

# web: pcre2-lane.st evaluated in the REPL of the Console page, whose
# output from there to the next prompt it prints
web() {
    limit 600 "$NODE" -e '
const fs = require("fs"), path = require("path");
const [srcDir, webDir, imageDir, script] = process.argv.slice(1);
const createPharoVM = require(path.join(webDir, "pharo-web.js"));
const Driver = require(path.join(srcDir, "packaging", "emscripten", "web", "vm-driver.js"));
const only = ext => fs.readdirSync(imageDir).filter(f => f.endsWith(ext))[0];
const image = only(".image"), sources = only(".sources");
const dec = { 1: new TextDecoder(), 2: new TextDecoder() };
let out = "", exit = null, crash = null, waiters = [];
const notify = () => { const w = waiters; waiters = []; w.forEach(f => f()); };
const prompt = from => new Promise((resolve, reject) => {
  const check = () => {
    if (crash !== null) return reject(new Error("crash: " + crash));
    if (exit !== null) return reject(new Error("exit " + exit));
    if (out.length > from && out.endsWith("st> ")) return resolve();
    waiters.push(check);
  };
  check();
});
(async () => {
  const drv = await Driver.start(createPharoVM, {
    args: Driver.vmArgs("console"),
    files: [
      { path: "/pharo/Pharo.image", data: fs.readFileSync(path.join(imageDir, image)) },
      { path: "/pharo/Pharo.changes", data: fs.readFileSync(path.join(imageDir, image.replace(/\.image$/, ".changes"))) },
      { path: "/pharo/" + sources, data: fs.readFileSync(path.join(imageDir, sources)) },
      { path: "/pharo/st/web-repl.st", data: fs.readFileSync(path.join(srcDir, "packaging", "emscripten", "st", "web-repl.st")) },
      { path: "/pharo/pcre2-lane.st", data: fs.readFileSync(script) },
    ],
    schedule: f => setImmediate(f),
    later: (f, ms) => setTimeout(f, ms),
    cancel: h => clearTimeout(h),
    canRun: () => true,
    onOutput: (fd, bytes) => {
      const text = dec[fd].decode(bytes, { stream: true });
      out += text;
      if (fd === 2) process.stderr.write(text);
      notify();
    },
    onState: notify,
    onHost: () => {},
    onExit: code => { exit = code; notify(); },
    onCrash: message => { crash = message; notify(); },
    onDiag: () => {},
  });
  drv.begin();
  await prompt(0);
  const at = out.length;
  drv.feed("Smalltalk compiler evaluate: \x27/pharo/pcre2-lane.st\x27 asFileReference contents\n");
  await prompt(at);
  process.stdout.write(out.slice(at));
  process.exit(0);
})().catch(e => { process.stdout.write(out.slice(-2000)); console.error("web: " + e.message); process.exit(1); });
' "$SRCDIR" "$WASM_DIR/web" "$loaded" "$LANE_ST"
}

# suite_passed NAME: the line of pcre2-lane.st in smoke.out, 'PCRE2-Tests:
# <run> run, <failures> failures, <errors> errors, <skipped> skipped, plugin
# <platform> <engine>', has tests, no failure, no error, and the plugin
# 'emscripten' interp (without the plugin most of the tests would skip
# themselves, and pass; the skipped ones are listed in the note); and the
# line 'PCRE2: grow 64 MiB ok' follows it
suite_passed() {
    summary=$(grep '^PCRE2-Tests: ' smoke.out | head -n 1)
    set -- "$1" $summary
    if test "$status" -ne 0; then
	fail "$1" "exit status $status"
    elif test -z "$summary"; then
	fail "$1" "no 'PCRE2-Tests:' line"
    elif ! is_number "$3" || test "$3" -eq 0; then
	fail "$1" "no test ran: '$summary'"
    elif test "x$5" != x0 || test "x$7" != x0; then
	fail "$1" "$summary: $(grep -E '^(failed|error) ' smoke.out | head -n 5 | tr '\n' ' ')"
    elif test "x${12}" != "x'emscripten'" || test "x${13}" != xinterp; then
	fail "$1" "the tests did not find the plugin: $summary"
    elif ! grep '^PCRE2: grow 64 MiB ok' smoke.out >/dev/null; then
	fail "$1" "$(grep '^PCRE2: grow' smoke.out | head -n 1)"
    else
	note="$3 tests, $9 skipped"
	jit=$(grep -c '^skipped .*#jit)$' smoke.out)
	other=$(grep '^skipped ' smoke.out | grep -v '#jit)$' | sed 's/^skipped //' | tr '\n' ' ')
	note="$note ($jit of the engine #jit${other:+; $other})"
	ok "$1" "$note"
    fi
}

fresh builtin
expect builtin true $P eval "Smalltalk vm listBuiltinModules includes: 'PCRE2Plugin (i)'"

fresh symbols
if test -z "$nm" || ! test -x "$nm"; then
    fail symbols "no llvm-nm (set LLVM_NM)"
elif run symbols symbols; then
    if test "$status" -ne 0; then
	fail symbols "exit status $status: $(head -n 1 smoke.err)"
    elif test "$(grep -c '^pharo[a-z-]*: 0 duplicate names$' smoke.out)" -ne 2; then
	fail symbols "$(grep -v ': 0 duplicate names$' smoke.out | head -n 5 | tr '\n' ' ')"
    elif test "$(grep -Ec '^pharo[a-z-]*: [1-9][0-9]* ucd tables of 8 bits, 0 of 32 bits$' smoke.out)" -ne 2 \
	|| ! grep -qx '_pcre2_ucd_records_8' "$check_dir/ucd-pharo.out"; then
	fail symbols "PCRE2's Unicode tables are not shared: $(grep 'ucd tables' smoke.out | tr '\n' ' ')"
    else
	ok symbols "pharo.wasm and pharo-web.wasm; $(grep '^pharo: .*ucd tables' smoke.out | sed 's/^pharo: //')"
    fi
fi

fresh probe
if run probe probe; then
    if test "$status" -ne 0; then
	fail probe "exit status $status: $(grep '^PCRE2Plugin' smoke.out | head -n 1)"
    elif test "x$(grep '^PCRE2Plugin' smoke.out)" != 'xPCRE2Plugin emscripten 10.49 1 interp ok'; then
	fail probe "expected 'PCRE2Plugin emscripten 10.49 1 interp ok', got '$(grep '^PCRE2Plugin' smoke.out | head -n 1)'"
    else
	ok probe "$(grep '^  (sliced search' smoke.out | sed 's/^  (//; s/)$//')"
    fi
fi

fresh load
if run load load; then
    if test "$status" -ne 0; then
	fail load "exit status $status: $(head -n 1 smoke.err)"
    elif ! grep '^PCRE2: loaded, protocol 1, plugin PCRE2Plugin 1\.0 pcre2 10\.49 emscripten interp$' smoke.out >/dev/null; then
	fail load "no 'PCRE2: loaded, protocol 1, plugin PCRE2Plugin 1.0 pcre2 10.49 emscripten interp'"
    elif ! rm -rf "$loaded" || ! mkdir -p "$loaded" || ! cp -P Pharo.image Pharo.changes ./*.sources "$loaded/"; then
	fail load "cannot keep the image in $loaded"
    else
	ok load
    fi
fi
if ! test -f "$loaded/Pharo.image"; then
    finish 87-pcre2
fi

fresh info "$loaded"
expect info "#(1 'emscripten' 2 20 16384 250)" $P eval \
    "| i d | i := PCRE2Primitives primInfo. d := PCRE2 pluginInfo at: #defaults. { i first. i at: 4. i at: 5. d at: #timeSlice. d at: #heapLimit. i at: 18 }"

fresh suite "$loaded"
if run suite suite; then
    suite_passed suite
fi

# slice: 'PCRE2 slice: <calls> calls, <incomplete> INCOMPLETE, <matches>
# matches, <rounds> rounds, slowest <us> us, ticks <n>, statistics <n>,
# END calls 20 in <ms> ms, end ticks <n>'
fresh slice "$loaded"
while run slice slice; do
    line=$(grep '^PCRE2 slice' smoke.out | head -n 1)
    # shellcheck disable=SC2086
    set -- $line
    incomplete=$5 slowest=${12} ticks=${15%,} counted=${17%,} endms=${22} endticks=${26}
    if test "$status" -ne 0 || test "x$2" != xslice:; then
	fail slice "exit status $status: ${line:-no 'PCRE2 slice:' line}"
    elif ! is_number "$incomplete" || ! is_number "$slowest" || ! is_number "$ticks" || ! is_number "$counted" \
	|| ! is_number "$endms" || ! is_number "$endticks"; then
	fail slice "cannot read '$line'"
    elif test "$incomplete" -ne 3 || test "$counted" -lt 3; then
	fail slice "not 3 INCOMPLETE answers: $line"
    elif test "$ticks" -eq 0; then
	fail slice "no process ran during the search: $line"
    elif test "$endms" -ge 40 && test "$endticks" -eq 0; then
	fail slice "no process ran during $endms ms of calls answering END: $line"
    elif test "$slowest" -gt $((threshold * 1000)); then
	least "$slowest"
	again slice "a call of $slowest us, more than $threshold ms" && continue
	fail slice "a call of $best_time us$(best_of), more than $threshold ms: $line"
    else
	ok slice "${line#PCRE2 slice: }; threshold $threshold ms$(tried)"
    fi
    break
done

fresh web "$loaded"
if run web web; then
    suite_passed web
fi

rm -rf "$loaded"
echo "87-pcre2: $(( $(date +%s) - started )) s"
finish 87-pcre2
