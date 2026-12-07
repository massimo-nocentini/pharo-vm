#!/bin/sh
# 88-sqlite - the SQLitePlugin (SQLite 3.54.1), built in, and its Smalltalk package
#
# build-wasm/node/pharo, then build-wasm/web/pharo-web.js, on copies of the
# stock image (plugins/SQLitePlugin, docs/SQLite.md):
#
#   builtin  Smalltalk vm listBuiltinModules has 'SQLitePlugin (i)';
#   symbols  every builtin plugin shares one module, and a clean link proves
#            no two of them define the same name (wasm-ld pulls an archive
#            member only for an undefined symbol, so a second definition can
#            shadow the first in silence): llvm-nm --defined-only
#            --extern-only over every archive and object of the link
#            commands of pharo.wasm and pharo-web.wasm in the build tree
#            finds no strong name defined twice, as in lane 75; and SQLite
#            is there once: sqlite3_initialize is defined by one input (no
#            other SQLite is linked into the VMs);
#   probe    plugins/SQLitePlugin/tests/ci-load.st, the probe of the CI jobs,
#            on the stock image: primitiveInfo, a file database in the
#            check's directory (NODERAWFS: the host's file system), text in
#            and out, WAL, FTS5, sqrt, ATTACH refused, a time-sliced endless
#            CTE, a released handle, and
#            'SQLitePlugin emscripten 3.54.1 1 ok';
#   load     plugins/SQLitePlugin/tests/load-sqlite.st loads the groups Core
#            and Tests of BaselineOfSQLite with Metacello from the submodule
#            plugins/SQLitePlugin/sqlite.st, finds the plugin, and the image
#            is saved: the checks below run on copies of it;
#   info     what primitiveInfo and the image answer on node: protocol 1,
#            'emscripten', host 'node' (Module.pharoNodeRawFS, set by the
#            node VM's pre-js only), persistence 'noFsync', the default time
#            slice of 20 ms, the heap limit cap and current value of 64 MiB,
#            the limit caps of WebAssembly (LENGTH 32 MiB, SQL_LENGTH 4 MiB,
#            EXPR_DEPTH 250, LIKE_PATTERN_LENGTH 100, COLUMN 300,
#            TRIGGER_DEPTH 200, ...), SQLite host #node
#            and persistence #noFsync, and no default timeout (nil);
#   suite    tests/wasm/st/sqlite-lane.st runs the package SQLite-Tests: no
#            failure and no error, the plugin 'emscripten' #node #noFsync;
#            then a file database of at least 40 MiB in the check's
#            directory goes through exportBytes and SQLite fromBytes: and
#            back, its rows the same and the imported file deleted at close
#            (a serialize could not: SQLite's heap is 64 MiB); and Smalltalk
#            growMemoryByAtLeast: 64 MiB must still succeed after all that
#            (the C heap, which never shrinks, did not take the window of old
#            space);
#   stack    sqlite-lane.st's deep shapes of the stack-wasm lane of
#            plugins/SQLitePlugin/tests/run-c-tests.sh (stacktest.c: LIKE and
#            GLOB at the pattern cap of 100 and above it, the view chain at
#            EXPR_DEPTH - 2 and above, the parser's depths, JSON 1000 levels,
#            compound SELECTs of 500 terms, CTE chains and subquery nesting of
#            250, 1000 and 4000, abs() nested, a recursive trigger at
#            TRIGGER_DEPTH and above it, chains of triggers, of foreign-key
#            actions and of generated columns at the caps of 200 and 300 and
#            above them, the three nested, FTS5 parentheses and expressions)
#            through SQLite in the VM
#            itself, under node --liftoff-only --stack-size=900
#            (NODE_OPTIONS_WASM, the browsers' worker model of lane 30): each
#            answers or fails with an SQLiteError, the expected answers as in
#            stacktest.c, and no trap;
#   slice    sqlite-lane.st's scan: a file database in the check's directory
#            (not :memory:, which with the sorter would reach the 64 MiB heap
#            cap) with a table of 1,000,000 rows built by one recursive CTE,
#            read by SELECT x, r FROM t ORDER BY r through primitiveStep, 256
#            rows a call, with the default slice of 20 ms: every call after
#            the first (which runs the whole sort, about 0.4 s) ends within
#            $threshold ms, a process of priority 50 waiting on 2 ms Delays
#            ran meanwhile, the rows came in order; then SELECT
#            count(DISTINCT r) FROM t (about 3 s uncut) on a connection with
#            a timeout of 100 ms signals SQLiteTimeout within 100 +
#            $threshold ms.  SQLite's temporary files go to the check's
#            directory (SQLITE_TMPDIR);
#   web      the suite again in pharo-web (the MEMORY64=2 module of the
#            pages), through packaging/emscripten/web/vm-driver.js and the
#            REPL of the Console page, as lanes 69, 79 and 87 run theirs: host
#            #web (no pharoNodeRawFS: MEMFS), persistence #onImageSave, and
#            the 40 MiB round trip in /tmp of MEMFS;
#   callbacks  tests/wasm/st/sqlite-callbacks-lane.st loads the group
#            Callbacks of plugins/UtilsPlugin/vm-plugins-primitives.st (the
#            image's half of the callback kit) and the groups Callbacks and
#            CallbacksTests of the submodule sqlite.st into the loaded image:
#            WebAssembly has no backend of the kit (docs/CallbackKit.md), so
#            CallbackKit answers the backend #none, each of the six
#            registrations (createFunction:, the aggregate and the window
#            function, createCollation:, authorizer:, progressEvery:do:)
#            signals CallbackKitUnavailable, the connection answers its
#            query as without the group (42), and SQLiteCallbackTest has no
#            failure and no error, its testUnavailable passing (the others
#            skip themselves without a backend).
#
# The threshold of slice: SQLite steps on the VM thread and the plugin ends a
# batch between rows when its slice is over, so a call can outlast its slice
# by one row's step.  Measured on 2026-12-03 on the engine-wasm lane of
# plugins/SQLitePlugin/tests/run-c-tests.sh (enginetest --measure, node of
# the emsdk, emcc -m64, sqlite3.c at -Os, NODERAWFS): on this table the first
# call takes 414 ms (the sort), every later call at most 2.0 ms over 3,908
# calls (256 rows each; the slice never triggers).  The threshold is
# max(200 ms, 1.5 x 2.0 ms) = 200 ms (docs/SQLite.md, Blocking, time slices
# and timeouts).  The cut of the aggregate overshot its timeout by at most
# 0.5 ms there.  A run over either bound runs again, up to WASM_CHECK_TRIES
# runs (lib/common.sh).
#
# Skipped when the CMake cache of the build turns FEATURE_PLUGIN_SQLITE off.
# Fails when the submodule is not checked out (git submodule update --init
# plugins/SQLitePlugin/sqlite.st).  sqlite.st is written for Pharo 12 to 15:
# every stock image runs the lane.  The probe, the load, the suite, the
# stack, the slice and the web run are each stopped after 600 s; the lane
# prints its time.  On node the exports and imports of the suite go through
# a temporary file of /tmp (SQLite temporaryDatabaseFile), which they delete.
#
# Environment (from make wasm-check): NODE, WASM_DIR, SRCDIR, TEST_DIR, and
# WASM_CHECK_TIMEOUT (see lib/common.sh); LLVM_NM, the llvm-nm of the
# symbols check (by default the one next to the emcc of the build).

SRCDIR=$(cd "${SRCDIR:-$(dirname "$0")/../../..}" && pwd)
TEST_DIR=${TEST_DIR:+$TEST_DIR/88-sqlite}
# (the defaults of WASM_DIR, TEST_DIR and NODE, and the checks)
. "$SRCDIR/tests/wasm/lib/common.sh"
lane=sqlite
started=$(date +%s)
PLUGIN=$SRCDIR/plugins/SQLitePlugin
LANE_ST=$SRCDIR/tests/wasm/st/sqlite-lane.st
CALLBACKS_ST=$SRCDIR/tests/wasm/st/sqlite-callbacks-lane.st
VPP=$SRCDIR/plugins/UtilsPlugin/vm-plugins-primitives.st
cache=$WASM_DIR/cmake/CMakeCache.txt
# (milliseconds: see the threshold above)
threshold=200
# (the VM of node reads the environment of the host: the lane's own
# variables and SQLite's temporary directories are this lane's choice)
unset SQLITE_LANE_STEP SQLITE_LANE_DIR SQLITE_PROBE_DIR SQLITE_ST_DIR SQLITE_GROUPS SQLITE_EXPECT_PLUGIN \
    SQLITE_PLUGIN_DIR SQLITE_TMPDIR NODE_OPTIONS_WASM VPP_DIR

if ! grep -Eiq '^FEATURE_PLUGIN_SQLITE:BOOL=(ON|TRUE|YES|Y|1)$' "$cache" 2>/dev/null; then
    skip "the build has no SQLitePlugin (FEATURE_PLUGIN_SQLITE is off)"
fi
for f in "$WASM_DIR/node/pharo" "$WASM_DIR/web/pharo-web.js" "$WASM_DIR/web/pharo-web.wasm" \
    "$PLUGIN/tests/ci-load.st" "$PLUGIN/tests/load-sqlite.st" "$LANE_ST" "$CALLBACKS_ST"; do
    if ! test -f "$f"; then
	echo "FAIL 88-sqlite: no $f"
	exit 1
    fi
done
if ! test -d "$PLUGIN/sqlite.st/src/BaselineOfSQLite"; then
    echo "FAIL 88-sqlite: no $PLUGIN/sqlite.st/src (git submodule update --init plugins/SQLitePlugin/sqlite.st)"
    exit 1
fi
version=$(cat "$WASM_DIR/image/stock/pharo.version" 2>/dev/null)
echo "88-sqlite: $WASM_DIR/node/pharo, Pharo $version"

pharo_run() { limit "$timeout" "$WASM_DIR/node/pharo" "$@"; }
P="pharo_run --headless Pharo.image --no-default-preferences"
# (the image with SQLite and SQLite-Tests, which load saves)
loaded=$TEST_DIR/sqlite-image

# symbols: the strong names (not W or V) that two inputs of the link command
# in link.txt of the build tree define, as 'name input input...'; the inputs
# are its .a and .o operands, each once (CMake repeats some archives); and
# the inputs that define sqlite3_initialize, in init.out
duplicates() (
    cd "$WASM_DIR/cmake" || exit 1
    inputs=$(tr ' ' '\n' <"$1" | grep '\.[ao]$' | awk '!seen[$0]++')
    test -n "$inputs" || { echo "no archive or object in $1" >&2; exit 1; }
    # -A: '<archive>:<member>: <address> <type> <name>', or '<object>: ...'
    # shellcheck disable=SC2086
    "$nm" -A --defined-only --extern-only $inputs >nm.out 2>nm.err || { cat nm.err >&2; exit 1; }
    awk '$NF == "sqlite3_initialize" { input = $1; sub(/:$/, "", input); print input }' nm.out | sort >"$2"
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
	found=$(duplicates "$link" "$check_dir/init-$target.out") || return 1
	count=$(printf '%s' "$found" | grep -c .)
	echo "$target: $count duplicate names"
	if test -n "$found"; then printf '%s\n' "$found" | head -20; fi
	echo "$target: sqlite3_initialize defined $(grep -c . "$check_dir/init-$target.out") times: $(tr '\n' ' ' <"$check_dir/init-$target.out" | sed 's/ $//')"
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

probe() (
    SQLITE_PROBE_DIR=$check_dir/probe; export SQLITE_PROBE_DIR
    limit 600 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences st "$PLUGIN/tests/ci-load.st"
)
load() (
    SQLITE_PLUGIN_DIR=$PLUGIN SQLITE_GROUPS='Core Tests' SQLITE_EXPECT_PLUGIN=yes
    export SQLITE_PLUGIN_DIR SQLITE_GROUPS SQLITE_EXPECT_PLUGIN
    limit 600 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences \
	st --save --quit "$PLUGIN/tests/load-sqlite.st"
)
# step STEP [NODE_OPTIONS_WASM]: sqlite-lane.st's STEP, its databases and
# SQLite's temporary files in the check's directory
callbacks() (
    SQLITE_PLUGIN_DIR=$PLUGIN VPP_DIR=$VPP
    export SQLITE_PLUGIN_DIR VPP_DIR
    limit 900 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences st --quit "$CALLBACKS_ST"
)
step() (
    SQLITE_LANE_STEP=$1 SQLITE_LANE_DIR=$check_dir/db SQLITE_TMPDIR=$check_dir/db
    export SQLITE_LANE_STEP SQLITE_LANE_DIR SQLITE_TMPDIR
    if test -n "${2:-}"; then NODE_OPTIONS_WASM=$2; export NODE_OPTIONS_WASM; fi
    mkdir -p "$check_dir/db" || exit 1
    limit 600 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences st --quit "$LANE_ST"
)

# web: sqlite-lane.st evaluated in the REPL of the Console page, whose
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
      { path: "/pharo/sqlite-lane.st", data: fs.readFileSync(script) },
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
  drv.feed("Smalltalk compiler evaluate: \x27/pharo/sqlite-lane.st\x27 asFileReference contents\n");
  await prompt(at);
  process.stdout.write(out.slice(at));
  process.exit(0);
})().catch(e => { process.stdout.write(out.slice(-2000)); console.error("web: " + e.message); process.exit(1); });
' "$SRCDIR" "$WASM_DIR/web" "$loaded" "$LANE_ST"
}

# suite_passed NAME HOST PERSISTENCE: the line of sqlite-lane.st in
# smoke.out, 'SQLite-Tests: <run> run, <failures> failures, <errors>
# errors, <skipped> skipped, plugin <platform> <host> <persistence>', has
# tests, no failure, no error, and the plugin 'emscripten' on HOST with
# PERSISTENCE (without the plugin most of the tests would skip themselves,
# and pass; the skipped ones are listed in the note); and the lines
# 'SQLite: export 40 MiB ok' and 'SQLite: grow 64 MiB ok' follow it
suite_passed() {
    summary=$(grep '^SQLite-Tests: ' smoke.out | head -n 1)
    set -- "$1" "$2" "$3" $summary
    if test "$status" -ne 0; then
	fail "$1" "exit status $status"
    elif test -z "$summary"; then
	fail "$1" "no 'SQLite-Tests:' line"
    elif ! is_number "$5" || test "$5" -eq 0; then
	fail "$1" "no test ran: '$summary'"
    elif test "x$7" != x0 || test "x$9" != x0; then
	fail "$1" "$summary: $(grep -E '^(failed|error) ' smoke.out | head -n 5 | tr '\n' ' ')"
    elif test "x${14}" != "x'emscripten'" || test "x${15}" != "x$2" || test "x${16}" != "x$3"; then
	fail "$1" "not the plugin 'emscripten' $2 $3: $summary"
    elif ! grep '^SQLite: export 40 MiB ok' smoke.out >/dev/null; then
	fail "$1" "$(grep '^SQLite: export' smoke.out | head -n 1)"
    elif ! grep '^SQLite: grow 64 MiB ok' smoke.out >/dev/null; then
	fail "$1" "$(grep '^SQLite: grow' smoke.out | head -n 1)"
    else
	# (skipped is lib/common.sh's count of skipped checks)
	skipped_tests=$(grep '^skipped ' smoke.out | sed 's/^skipped //' | sort | tr '\n' ' ' | sed 's/ $//')
	round_trip=$(grep '^SQLite: export 40 MiB ok' smoke.out | sed 's/^SQLite: export 40 MiB ok, //')
	ok "$1" "$5 tests, ${11} skipped${skipped_tests:+ ($skipped_tests)}; export $round_trip"
    fi
}

fresh builtin
expect builtin true $P eval "Smalltalk vm listBuiltinModules includes: 'SQLitePlugin (i)'"

fresh symbols
if test -z "$nm" || ! test -x "$nm"; then
    fail symbols "no llvm-nm (set LLVM_NM)"
elif run symbols symbols; then
    if test "$status" -ne 0; then
	fail symbols "exit status $status: $(head -n 1 smoke.err)"
    elif test "$(grep -c '^pharo[a-z-]*: 0 duplicate names$' smoke.out)" -ne 2; then
	fail symbols "$(grep -v ': 0 duplicate names$' smoke.out | head -n 5 | tr '\n' ' ')"
    elif test "$(grep -Ec '^pharo[a-z-]*: sqlite3_initialize defined 1 times: ' smoke.out)" -ne 2; then
	fail symbols "SQLite is not linked exactly once: $(grep 'sqlite3_initialize' smoke.out | tr '\n' ' ')"
    else
	ok symbols "pharo.wasm and pharo-web.wasm; sqlite3_initialize in $(sed -n 's/^pharo: sqlite3_initialize defined 1 times: //p' smoke.out)"
    fi
fi

fresh probe
if run probe probe; then
    if test "$status" -ne 0; then
	fail probe "exit status $status: $(grep '^SQLitePlugin' smoke.out | head -n 1)"
    elif test "x$(grep '^SQLitePlugin' smoke.out)" != 'xSQLitePlugin emscripten 3.54.1 1 ok'; then
	fail probe "expected 'SQLitePlugin emscripten 3.54.1 1 ok', got '$(grep '^SQLitePlugin' smoke.out | head -n 1)'"
    else
	ok probe "$(grep '^  (host' smoke.out | sed 's/^  (//; s/)$//')"
    fi
fi

fresh load
if run load load; then
    if test "$status" -ne 0; then
	fail load "exit status $status: $(head -n 1 smoke.err)"
    elif ! grep '^SQLite: loaded, protocol 1, plugin SQLitePlugin 1\.0 sqlite 3\.54\.1 emscripten node$' smoke.out >/dev/null; then
	fail load "no 'SQLite: loaded, protocol 1, plugin SQLitePlugin 1.0 sqlite 3.54.1 emscripten node'"
    elif ! rm -rf "$loaded" || ! mkdir -p "$loaded" || ! cp -P Pharo.image Pharo.changes ./*.sources "$loaded/"; then
	fail load "cannot keep the image in $loaded"
    else
	ok load
    fi
fi
if ! test -f "$loaded/Pharo.image"; then
    finish 88-sqlite
fi

fresh info "$loaded"
expect info "#(1 'emscripten' 'node' 'noFsync' 20 67108864 67108864 #(33554432 4194304 300 250 500 250000000 1000 10 100 32766 200 10000000 65000 2500) #node #noFsync nil)" \
    $P eval "| i | i := SQLitePrimitives primInfo. { i first. i at: 5. i at: 6. i at: 7. i at: 14. i at: 15. i at: 16. i at: 17. SQLite host. SQLite persistence. SQLiteLimits default timeout }"

fresh suite "$loaded"
if run suite step suite; then
    suite_passed suite '#node' '#noFsync'
fi

# stack: 'SQLite stack: <cases> cases, <failures> failures,
# LIKE_PATTERN_LENGTH <n>, EXPR_DEPTH <n>'
fresh stack "$loaded"
if run stack step stack '--liftoff-only --stack-size=900'; then
    line=$(grep '^SQLite stack: ' smoke.out | head -n 1)
    if test "$status" -ne 0 || test -z "$line"; then
	fail stack "exit status $status: ${line:-no 'SQLite stack:' line} $(grep -E '^(FAILED|SQLite stack FAILED)' smoke.out | head -n 3 | tr '\n' ' ')"
    elif test "x$line" != 'xSQLite stack: 37 cases, 0 failures, LIKE_PATTERN_LENGTH 100, EXPR_DEPTH 250, COLUMN 300, TRIGGER_DEPTH 200'; then
	fail stack "$line"
    else
	ok stack "${line#SQLite stack: }; --liftoff-only --stack-size=900"
    fi
fi

# slice: 'SQLite slice: <rows> rows, <calls> calls, build <ms> ms, first
# <us> us, slowest <us> us, sliced <n>, ticks <n>, statistics <n>, timeout
# after <ms> ms'
fresh slice "$loaded"
while run slice step slice; do
    line=$(grep '^SQLite slice' smoke.out | head -n 1)
    # shellcheck disable=SC2086
    set -- $line
    rows=$3 slowest=${14} ticks=${19%,} cut=${24}
    if test "$status" -ne 0 || test "x$2" != xslice:; then
	fail slice "exit status $status: ${line:-no 'SQLite slice:' line}"
    elif ! is_number "$rows" || ! is_number "$slowest" || ! is_number "$ticks" || ! is_number "$cut"; then
	fail slice "cannot read '$line'"
    elif test "$rows" -ne 1000000; then
	fail slice "not 1,000,000 rows: $line"
    elif test "$ticks" -eq 0; then
	fail slice "no process ran during the scan: $line"
    elif test "$slowest" -gt $((threshold * 1000)) || test "$cut" -gt $((100 + threshold)); then
	least "$slowest"
	again slice "a call of $slowest us, or a cut after $cut ms" && continue
	fail slice "a call of $best_time us$(best_of) or a cut after $cut ms, more than $threshold ms (or 100 + $threshold ms): $line"
    else
	ok slice "${line#SQLite slice: }; threshold $threshold ms$(tried)"
    fi
    break
done

fresh callbacks "$loaded"
if ! test -d "$VPP/src/CallbackKit" || ! test -d "$PLUGIN/sqlite.st/src/SQLite-Callbacks"; then
    fail callbacks "no $VPP/src/CallbackKit or $PLUGIN/sqlite.st/src/SQLite-Callbacks (the submodules' commits are older than the callback kit)"
elif run callbacks callbacks; then
    line=$(grep '^SQLite callbacks' smoke.out | head -n 1)
    # shellcheck disable=SC2086
    set -- $line
    if test "$status" -ne 0 || test "x$2" != xcallbacks:; then
	fail callbacks "exit status $status: ${line:-no 'SQLite callbacks:' line}"
    elif test "x$4 $6 $8 ${10} ${13} ${15} ${20}" != "x#none, 6 6, 42, 0 0 passed"; then
	fail callbacks "$line $(grep -E '^(failed|error) ' smoke.out | head -n 5 | tr '\n' ' ')"
    else
	ok callbacks "${line#SQLite callbacks: }"
    fi
fi

fresh web "$loaded"
if run web web; then
    suite_passed web '#web' '#onImageSave'
fi

rm -rf "$loaded"
echo "88-sqlite: $(( $(date +%s) - started )) s"
finish 88-sqlite
