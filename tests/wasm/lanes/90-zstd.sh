#!/bin/sh
# 90-zstd - the ZstdPlugin (zstd 1.6.0), built in, on the asynchronous jobs
# that vm_resume() runs, and its Smalltalk package
#
# build-wasm/node/pharo, then build-wasm/web/pharo-web.js, on copies of the
# stock image (plugins/ZstdPlugin, docs/Zstd.md):
#
#   builtin   Smalltalk vm listBuiltinModules has 'ZstdPlugin (i)';
#   probe     plugins/ZstdPlugin/tests/ci-load.st, the probe of the CI jobs,
#             on the stock image (its own primitive methods: primitiveInfo, a
#             synchronous round trip, a streamed one through jobs polled with
#             primitiveState, a cap one byte too small): 'ZstdPlugin 1.0 zstd
#             10600 workers 0 ok';
#   load      plugins/ZstdPlugin/tests/load-zstd.st loads the groups Core and
#             Tests of BaselineOfZstd with Metacello from the submodule
#             plugins/ZstdPlugin/zstd.st (and the group Async of the submodule
#             plugins/UtilsPlugin/vm-plugins-primitives.st), finds the plugin,
#             and the image is saved: the checks below run on copies of it;
#   info      Zstd is available, AsyncJobs in mode #wasm with 0 threads, no
#             zstd workers (maxWorkers 0), the budget of held C memory 256 MiB
#             (2 GiB natively), 'ZstdPlugin 1.0', zstd 10600, protocol 1;
#   suite     tests/wasm/st/zstd-lane.st runs the package Zstd-Tests: at
#             least 28 tests run (zstd.st's tests at the gitlink, so that one
#             dropped from the suite, neither run nor skipped, fails), no
#             failure, no error, and only the tests of slice mode (threads: 0
#             has no meaning here: the VM runs the steps),
#             testBudgetRefusesWorkersWithItsCode (no zstd workers) and
#             testUnavailableWithoutPlugin skipped; then Smalltalk
#             growMemoryByAtLeast: 64 MiB must still succeed (the C heap of
#             zstd's contexts, which never shrinks, did not take the window of
#             old space);
#   roundtrip zstd-lane.st's round trips: the synchronous path (levels 1, 3
#             and 19, the declared content size, empty and one byte) and the
#             jobs (1 MiB + 7 at levels 1, 3 and 9, the async forms, the write
#             and read streams on 3 MiB, two frames), no job or stream left;
#   cap       zstd-lane.st's caps: one byte short signals ZstdLimitExceeded,
#             64 MiB of zeros stop at a cap of 1 MiB within 5 s (one-shot, the
#             read stream, the async form), no C memory held after, a bad
#             level and a negative cap refused, the budget, no job left;
#   streamed  zstd-lane.st's streamed step: 8 MiB of text, a collection of old
#             space (so that the calls start from the same heap), then the
#             text compressed at level
#             3 by the jobs, decompressed by Zstd decompress:maxSize: and read
#             again by a ZstdReadStream 1 MiB at a time into one buffer, while
#             a ticker one priority above the caller waits on 1 ms Delays:
#             both round trips right, and the longest time between two ticks
#             during the compression and during the read at most $gap_max ms
#             (2 slices and 10 ms: the runner takes a whole slice while the
#             image waits, docs/AsyncJobs.md); the decompression's longest gap
#             is printed, not checked: its answer of 8 MiB is allocated on the
#             VM thread at the end, which can start a collection of old space
#             (gate G-A's M5, accepted: docs/Zstd.md);
#   web       the suite again in pharo-web (the MEMORY64=2 module of the
#             pages), through packaging/emscripten/web/vm-driver.js and the
#             REPL of the Console page, as lanes 79, 87, 88 and 89 run theirs:
#             the same counts, mode #wasm.
#
# The bound of streamed: measured on 2026-12-06 on the node VM of this lane
# (Linux x86_64, node 24.19, slice 20 ms, one core by taskset; 10 runs):
# compression 92 to 134 ms, its longest gap 26 to 45 ms; read 34 to 59 ms,
# its longest gap 8 to 21 ms; the one-shot decompression 225 to 365 ms, its
# longest gap 177 to 288 ms.  A run out of the bound runs again, up to
# WASM_CHECK_TRIES runs (lib/common.sh).  On 2026-12-07, with the GC policy of
# docs/GC.md (old space grows by the ratio + 16 MB before a global GC), the one
# global GC of these calls (about 250 ms on node) moved from the decompression
# into the read, whose gap then was 175 to 279 ms (every run of 2 lanes and 2
# probes); since the step collects first, no call collects (full GCs 0/0/0 in
# 3 lanes and 3 probes), the gaps 29 to 41, 20 to 32 and 11 to 15 ms.
#
# Skipped when the CMake cache of the build turns FEATURE_PLUGIN_ZSTD off.
# Fails when a submodule is not checked out (git submodule update --init
# plugins/ZstdPlugin/zstd.st plugins/UtilsPlugin/vm-plugins-primitives.st).
# Each VM run is stopped after 600 s; the lane prints its time.
#
# Environment (from make wasm-check): NODE, WASM_DIR, SRCDIR, TEST_DIR, and
# WASM_CHECK_TIMEOUT, WASM_CHECK_TRIES (see lib/common.sh).

SRCDIR=$(cd "${SRCDIR:-$(dirname "$0")/../../..}" && pwd)
TEST_DIR=${TEST_DIR:+$TEST_DIR/90-zstd}
# (the defaults of WASM_DIR, TEST_DIR and NODE, and the checks)
. "$SRCDIR/tests/wasm/lib/common.sh"
lane=zstd
started=$(date +%s)
PLUGIN=$SRCDIR/plugins/ZstdPlugin
LANE_ST=$SRCDIR/tests/wasm/st/zstd-lane.st
cache=$WASM_DIR/cmake/CMakeCache.txt
# (milliseconds: the slice of the VM, its default, which the lane sets)
slice=20
gap_max=$((2 * slice + 10))
unset ZSTD_LANE_STEP ZSTD_PLUGIN_DIR ZSTD_ST_DIR ZSTD_VPP_DIR ZSTD_GROUPS ZSTD_EXPECT_PLUGIN ZSTD_LOADER \
    PHARO_WASM_SLICE_MS PHARO_WASM_OLD_SPACE_BASE NODE_OPTIONS_WASM

if ! grep -Eiq '^FEATURE_PLUGIN_ZSTD:BOOL=(ON|TRUE|YES|Y|1)$' "$cache" 2>/dev/null; then
    skip "the build has no ZstdPlugin (FEATURE_PLUGIN_ZSTD is off)"
fi
for f in "$WASM_DIR/node/pharo" "$WASM_DIR/web/pharo-web.js" "$WASM_DIR/web/pharo-web.wasm" \
    "$PLUGIN/tests/ci-load.st" "$PLUGIN/tests/load-zstd.st" "$LANE_ST"; do
    if ! test -f "$f"; then
	echo "FAIL 90-zstd: no $f"
	exit 1
    fi
done
if ! test -d "$PLUGIN/zstd.st/src/BaselineOfZstd"; then
    echo "FAIL 90-zstd: no $PLUGIN/zstd.st/src (git submodule update --init plugins/ZstdPlugin/zstd.st)"
    exit 1
fi
if ! test -d "$SRCDIR/plugins/UtilsPlugin/vm-plugins-primitives.st/src/AsyncJobs"; then
    echo "FAIL 90-zstd: no $SRCDIR/plugins/UtilsPlugin/vm-plugins-primitives.st/src/AsyncJobs (git submodule update --init plugins/UtilsPlugin/vm-plugins-primitives.st)"
    exit 1
fi
version=$(cat "$WASM_DIR/image/stock/pharo.version" 2>/dev/null)
echo "90-zstd: $WASM_DIR/node/pharo, Pharo $version"

pharo_run() { limit "$timeout" "$WASM_DIR/node/pharo" "$@"; }
P="pharo_run --headless Pharo.image --no-default-preferences"
# (the image with Zstd and its tests, which load saves)
loaded=$TEST_DIR/zstd-image

load() (
    ZSTD_PLUGIN_DIR=$PLUGIN ZSTD_GROUPS='Core Tests' ZSTD_EXPECT_PLUGIN=yes
    export ZSTD_PLUGIN_DIR ZSTD_GROUPS ZSTD_EXPECT_PLUGIN
    limit 600 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences \
	st --save --quit "$PLUGIN/tests/load-zstd.st"
)
# step STEP: zstd-lane.st's STEP
step() (
    ZSTD_LANE_STEP=$1; export ZSTD_LANE_STEP
    limit 600 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences st --quit "$LANE_ST"
)

# web: zstd-lane.st evaluated in the REPL of the Console page (its step:
# suite), whose output from there to the next prompt it prints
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
      { path: "/pharo/zstd-lane.st", data: fs.readFileSync(script) },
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
  drv.feed("Smalltalk compiler evaluate: \x27/pharo/zstd-lane.st\x27 asFileReference contents\n");
  await prompt(at);
  process.stdout.write(out.slice(at));
  process.exit(0);
})().catch(e => { process.stdout.write(out.slice(-2000)); console.error("web: " + e.message); process.exit(1); });
' "$SRCDIR" "$WASM_DIR/web" "$loaded" "$LANE_ST"
}

# suite_passed NAME: the line of zstd-lane.st in smoke.out, 'Zstd-Tests:
# <run> run, <failures> failures, <errors> errors, <skipped> skipped, mode
# <mode> budget <bytes>', at least 28 tests run, no failure, no error, mode
# #wasm, the budget of WebAssembly, the skipped tests exactly those of slice
# mode, testBudgetRefusesWorkersWithItsCode and testUnavailableWithoutPlugin
# (without the plugin most tests would skip themselves, and pass), and
# 'Zstd: grow 64 MiB ok' follows
suite_passed() {
    summary=$(grep '^Zstd-Tests: ' smoke.out | head -n 1)
    # shellcheck disable=SC2086
    set -- $summary
    skipped_tests=$(grep '^skipped ' smoke.out | sed 's/^skipped //' | sort | tr '\n' ' ' | sed 's/ $//')
    if test "$status" -ne 0; then
	fail "$name" "exit status $status"
    elif test -z "$summary"; then
	fail "$name" "no 'Zstd-Tests:' line"
    elif ! is_number "$2" || test "$2" -eq 0; then
	fail "$name" "no test ran: '$summary'"
    elif test "$2" -lt 28; then
	fail "$name" "fewer than 28 tests ran: '$summary'"
    elif test "x$4" != x0 || test "x$6" != x0; then
	fail "$name" "$summary: $(grep '>>#' smoke.out | grep -v '^skipped ' | head -n 5 | tr '\n' ' ')"
    elif test "x${11}" != 'x#wasm' || test "x${13}" != x268435456; then
	fail "$name" "not mode #wasm with the budget 268435456: $summary"
    elif test "x$skipped_tests" != 'xZstdTest>>#testBudgetRefusesWorkersWithItsCode ZstdTest>>#testCloseInSlicesRunsWithoutKick ZstdTest>>#testRoundTripsInSlices ZstdTest>>#testSliceModeRunsTheNextJobOfALane ZstdTest>>#testUnavailableWithoutPlugin'; then
	fail "$name" "skipped: '$skipped_tests', not the three tests of slice mode, testBudgetRefusesWorkersWithItsCode and testUnavailableWithoutPlugin"
    elif ! grep '^Zstd: grow 64 MiB ok' smoke.out >/dev/null; then
	fail "$name" "$(grep '^Zstd: grow' smoke.out | head -n 1)"
    else
	ok "$name" "$2 tests, $8 skipped ($skipped_tests); grow 64 MiB ok"
    fi
}

# steps_passed NAME: 'Zstd <step>: <n> passed, 0 failed', and no 'not ok'
steps_passed() {
    line=$(grep '^Zstd [a-z]*: [0-9]* passed' smoke.out | head -n 1)
    if test "$status" -ne 0 || test -z "$line"; then
	fail "$name" "exit status $status: ${line:-no 'Zstd $name:' line} $(grep '^not ok' smoke.out | head -n 3 | tr '\n' ' ')"
    elif grep '^not ok' smoke.out >/dev/null || ! echo "$line" | grep ' 0 failed$' >/dev/null; then
	fail "$name" "$line: $(grep '^not ok' smoke.out | head -n 3 | tr '\n' ' ')"
    else
	ok "$name" "${line#Zstd *: }"
    fi
}

fresh builtin
expect builtin true $P eval "Smalltalk vm listBuiltinModules includes: 'ZstdPlugin (i)'"

fresh probe
if run probe $P st "$PLUGIN/tests/ci-load.st"; then
    if test "$status" -ne 0; then
	fail probe "exit status $status: $(grep '^ZstdPlugin' smoke.out | head -n 1)"
    elif test "x$(grep '^ZstdPlugin' smoke.out)" != 'xZstdPlugin 1.0 zstd 10600 workers 0 ok'; then
	fail probe "expected 'ZstdPlugin 1.0 zstd 10600 workers 0 ok', got '$(grep '^ZstdPlugin' smoke.out | head -n 1)'"
    else
	ok probe
    fi
fi

fresh load
if run load load; then
    if test "$status" -ne 0; then
	fail load "exit status $status: $(head -n 1 smoke.err)"
    elif ! grep '^Zstd: loaded, protocol 1, plugin ZstdPlugin 1\.0 zstd 1\.6\.0 workers 0 threads 0$' smoke.out >/dev/null; then
	fail load "no 'Zstd: loaded, protocol 1, plugin ZstdPlugin 1.0 zstd 1.6.0 workers 0 threads 0'"
    elif ! rm -rf "$loaded" || ! mkdir -p "$loaded" || ! cp -P Pharo.image Pharo.changes ./*.sources "$loaded/"; then
	fail load "cannot keep the image in $loaded"
    else
	ok load
    fi
fi
if ! test -f "$loaded/Pharo.image"; then
    finish 90-zstd
fi

fresh info "$loaded"
expect info "#(true #wasm 0 0 268435456 'ZstdPlugin 1.0' 10600 1)" \
    $P eval "{ Zstd isAvailable. AsyncJobs info at: #mode. AsyncJobs threads. Zstd maxWorkers. Zstd info at: #budget. Zstd info at: #version. Zstd info at: #zstdVersion. Zstd info at: #protocol }"

fresh suite "$loaded"
if run suite step suite; then
    suite_passed
fi

fresh roundtrip "$loaded"
if run roundtrip step roundtrip; then
    steps_passed
fi

fresh cap "$loaded"
if run cap step cap; then
    steps_passed
fi

# streamed: 'Zstd streamed: 8388608 bytes, <n> ticks per s idle, compress
# <ms> ms ticks <per mille> gap <ms>, decompress ..., read ..., round trips
# <ok> <ok>'
fresh streamed "$loaded"
while run streamed step streamed; do
    line=$(grep '^Zstd streamed: ' smoke.out | head -n 1)
    # shellcheck disable=SC2086
    set -- $line
    compress_gap=${16%,} decompress_gap=${23%,} read_gap=${30%,}
    if test "$status" -ne 0 || test -z "$line"; then
	fail streamed "exit status $status: ${line:-no 'Zstd streamed:' line}"
    elif ! is_number "$compress_gap" || ! is_number "$decompress_gap" || ! is_number "$read_gap"; then
	fail streamed "cannot read '$line'"
    elif test "x${33} ${34}" != 'xok ok'; then
	fail streamed "a round trip failed: $line"
    elif test "$compress_gap" -gt "$gap_max" || test "$read_gap" -gt "$gap_max"; then
	again streamed "the ticker waited $compress_gap ms (compression) or $read_gap ms (read)" && continue
	fail streamed "the ticker waited $compress_gap ms during the compression or $read_gap ms during the read, more than $gap_max ms (run $try of $tries): $line"
    else
	ok streamed "${line#Zstd streamed: }; gaps at most $gap_max ms but the one-shot decompression's$(tried)"
    fi
    break
done

fresh web "$loaded"
if run web web; then
    suite_passed
fi

rm -rf "$loaded"
echo "90-zstd: $(( $(date +%s) - started )) s"
finish 90-zstd
