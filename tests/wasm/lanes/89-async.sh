#!/bin/sh
# 89-async - the asynchronous jobs of plugins on WebAssembly: the
# AsyncJobsPlugin, built in, the runner of vm_resume, and the package
# AsyncJobs
#
# On WebAssembly the VM has no thread for the jobs: vm_resume()
# (src/emscripten/emscriptenMain.c) runs their steps after each slice, for a
# whole slice when the image sleeps and a quarter of one after a busy slice,
# and answers VM_BUSY while steps are left (docs/AsyncJobs.md).
# build-wasm/node/pharo, then build-wasm/web/pharo-web.js, on copies of the
# stock image:
#
#   builtin   Smalltalk vm listBuiltinModules has 'AsyncJobsPlugin (i)';
#   probe     tests/async/ci-load.st, the probe of the CI jobs, on the stock
#             image (its own primitive methods: noop, spin, fail, a
#             cancelled spin, discards, threads: 0), run by vm_resume:
#             'AsyncJobsPlugin 1.0 threads 0 ok';
#   load      plugins/UtilsPlugin/tests/load-utils.st loads the groups Core,
#             Services, Async and AsyncTests of BaselineOfVMPluginsPrimitives
#             with Metacello from the submodule
#             plugins/UtilsPlugin/vm-plugins-primitives.st, and the image is
#             saved: the checks below run on copies of it;
#   info      AsyncJobs is available, mode #wasm, 0 threads (0 at most),
#             protocol 1, 'AsyncJobsPlugin 1.0', and VMServices mayWait is
#             true outside a callback; no method of the packages AsyncJobs
#             and VM-Plugins-Services uses an undeclared variable;
#   suite     tests/wasm/st/async-lane.st runs the package AsyncJobs-Tests:
#             no failure, no error, and only testSliceMode,
#             testSuspendedStepperReplaced and testTerminatedStepperRestarted
#             (threads: 0 and its stepper process have no meaning here: the VM
#             runs the steps) and testUnavailable (it runs without the plugin)
#             skipped;
#   probes    async-lane.st's probes through the package, on the runner: the
#             kinds (#sleep refused), a cancel, waitTimeout:, three waiters
#             and whenDone:, 1000 pipelined jobs and the tables empty after
#             them, primRunSlice: answering 0 and running nothing, an
#             unloadModule: of a loaded plugin without a moduleUnloaded of
#             its own (it trapped before: src/common/sqNamedPrims.c) and of
#             the AsyncJobsPlugin while a job runs (the waiter gets
#             AsyncJobCancelled, the value -4, the id is not found, the next
#             job loads the plugin again), and the pool empty at the end;
#   callback  async-lane.st inside an FFI callback (qsort of the C library):
#             VMServices mayWait is false, AsyncJob>>#wait signals
#             VMWaitInCallback, waitTimeout: answers false at once, a running
#             spin does not progress at all in 100 ms of the callback (no
#             slice ends while a callback runs, so no step runs), a submit is
#             accepted and stays queued; after the callback the waits work
#             and both jobs end;
#   runner    async-lane.st's runner step, through a wrapper of the node VM
#             that times every vm_resume() (Module._vm_resume) between the
#             lines '@@window <name>' and '@@window off' the step prints:
#             - idle: a 2 s spin job (steps of at most 1 ms) while the image
#               sleeps waiting for it: no vm_resume longer than the slice and
#               the share (a whole slice) and 5 ms, 2 x $slice + 5 ms, and
#               the vm_resumes take at least $idle_fill per mille of the
#               window (the runner works all the time the image sleeps, not
#               only at its wake-ups);
#             - busy: a CPU-bound loop at the caller's priority and a ticker
#               one priority above it (1 ms Delays) during a 2 s spin job:
#               no vm_resume longer than the slice, the share (a quarter of
#               the slice) and 5 ms, 1.25 x $slice + 5 ms; the loop does
#               $work_low to $work_high per mille of its work without a job
#               (the runner takes about a fifth of the CPU, 5 ms after each
#               slice of 20: 800 expected; above $work_high it took none) and
#               the ticker gets at least $ticks_low per mille of its ticks
#               without a job;
#   web       the suite again in pharo-web (the MEMORY64=2 module of the
#             pages), through packaging/emscripten/web/vm-driver.js and the
#             REPL of the Console page, as lanes 69, 79, 87 and 88 run
#             theirs: the same counts, mode #wasm.
#
# The bounds of runner: measured on 2026-12-05 on the node VM of this lane
# (Linux x86_64, node 24.19, slice 20 ms; 4 runs on one idle core, taskset
# -c 53, and 2 without taskset): 99 to 100 vm_resumes in the idle window,
# the longest 20.3 to 23.5 ms (bound 45), filling 1991 to 1994 ms of its
# 2001; 81 in the busy window, the longest 25.1 to 25.2 ms (bound 30); work
# 792 to 807 (once 883), ticks 773 to 786.  A run out of any bound runs
# again, up to WASM_CHECK_TRIES runs (lib/common.sh).
#
# Skipped when the CMake cache of the build turns FEATURE_ASYNC_JOBS off.
# Fails when the submodule is not checked out (git submodule update --init
# plugins/UtilsPlugin/vm-plugins-primitives.st).  The package AsyncJobs is
# written for Pharo 12 to 15: every stock image runs the lane.  Each VM run
# is stopped after 600 s; the lane prints its time.
#
# Environment (from make wasm-check): NODE, WASM_DIR, SRCDIR, TEST_DIR, and
# WASM_CHECK_TIMEOUT, WASM_CHECK_TRIES (see lib/common.sh).

SRCDIR=$(cd "${SRCDIR:-$(dirname "$0")/../../..}" && pwd)
TEST_DIR=${TEST_DIR:+$TEST_DIR/89-async}
# (the defaults of WASM_DIR, TEST_DIR and NODE, and the checks)
. "$SRCDIR/tests/wasm/lib/common.sh"
lane=async
started=$(date +%s)
PLUGIN=$SRCDIR/plugins/UtilsPlugin
LANE_ST=$SRCDIR/tests/wasm/st/async-lane.st
CI_LOAD=$SRCDIR/tests/async/ci-load.st
cache=$WASM_DIR/cmake/CMakeCache.txt
# (milliseconds: the slice of the VM, its default, which the lane sets)
slice=20
# (per mille: see runner above)
idle_fill=800
work_low=700
work_high=920
ticks_low=650
# (the VM of node reads the environment of the host: the lane's own
# variables and the slice are this lane's choice)
unset ASYNC_LANE_STEP PHARO_WASM_SLICE_MS NODE_OPTIONS_WASM UP_PLUGIN_DIR UP_GROUPS

if ! grep -Eiq '^FEATURE_ASYNC_JOBS:BOOL=(ON|TRUE|YES|Y|1)$' "$cache" 2>/dev/null; then
    skip "the build has no asynchronous jobs (FEATURE_ASYNC_JOBS is off)"
fi
for f in "$WASM_DIR/node/pharo" "$WASM_DIR/node/pharo.js" "$WASM_DIR/web/pharo-web.js" "$WASM_DIR/web/pharo-web.wasm" \
    "$CI_LOAD" "$PLUGIN/tests/load-utils.st" "$LANE_ST"; do
    if ! test -f "$f"; then
	echo "FAIL 89-async: no $f"
	exit 1
    fi
done
if ! test -d "$PLUGIN/vm-plugins-primitives.st/src/AsyncJobs"; then
    echo "FAIL 89-async: no $PLUGIN/vm-plugins-primitives.st/src/AsyncJobs (git submodule update --init plugins/UtilsPlugin/vm-plugins-primitives.st)"
    exit 1
fi
version=$(cat "$WASM_DIR/image/stock/pharo.version" 2>/dev/null)
echo "89-async: $WASM_DIR/node/pharo, Pharo $version"

pharo_run() { limit "$timeout" "$WASM_DIR/node/pharo" "$@"; }
P="pharo_run --headless Pharo.image --no-default-preferences"
# (the image with AsyncJobs and its tests, which load saves)
loaded=$TEST_DIR/async-image

load() (
    UP_PLUGIN_DIR=$PLUGIN UP_GROUPS='Core Services Async AsyncTests'; export UP_PLUGIN_DIR UP_GROUPS
    limit 600 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences st --save --quit "$PLUGIN/tests/load-utils.st"
)
# step STEP: async-lane.st's STEP
step() (
    ASYNC_LANE_STEP=$1; export ASYNC_LANE_STEP
    limit 600 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences st --quit "$LANE_ST"
)

# timed FILE ARG ...: pharo.js in this node with ARG ... as its command line,
# each vm_resume() timed; at the exit FILE gets, for each window that the
# VM's stdout opened with '@@window <name>' and closed with '@@window off',
# 'resume <name> <count> <longest ms> <median ms> <sum ms> <window ms>'
# (a vm_resume counts in the window in which it started)
timed() {
    timed_file=$1; shift
    limit 600 "$NODE" -e '
const fs = require("fs"), path = require("path"), vm = require("vm");
const { createRequire } = require("module");
const [file, js, ...args] = process.argv.slice(1);
const windows = new Map();              // name -> { times: [], opened, closed }
let current = null, pending = "";
// the window lines on the VM'"'"'s stdout (fd 1 of NODERAWFS)
const lines = (text) => {
  pending += text;
  let at;
  while ((at = pending.indexOf("\n")) >= 0) {
    const m = /^@@window (\S+)/.exec(pending.slice(0, at));
    pending = pending.slice(at + 1);
    if (!m) continue;
    const now = performance.now();
    if (current) current.closed = now;
    current = null;
    if (m[1] !== "off") {
      current = { times: [], opened: now, closed: null };
      windows.set(m[1], current);
    }
  }
  if (pending.length > 4096) pending = pending.slice(-256);
};
const write = fs.writeSync;
fs.writeSync = function (fd, data, ...rest) {
  if (fd === 1) {
    if (typeof data === "string") lines(data);
    else {
      const offset = rest[0] ?? 0, length = rest[1] ?? data.byteLength - offset;
      lines(Buffer.from(data.buffer, data.byteOffset + offset, length).toString("latin1"));
    }
  }
  return write.call(this, fd, data, ...rest);
};
// Module._vm_resume, which node-pump.js calls for every slice, timed
const Module = {};
let resume = null;
const timedResume = () => {
  const into = current, t0 = performance.now();
  try {
    return resume();
  } finally {
    if (into) into.times.push(performance.now() - t0);
  }
};
Object.defineProperty(Module, "_vm_resume", {
  configurable: true, enumerable: true, get: () => timedResume, set: (f) => { resume = f; } });
process.on("exit", () => {
  const ms = (x) => x.toFixed(1);
  let text = "";
  for (const [name, w] of windows) {
    const times = [...w.times].sort((a, b) => a - b);
    const sum = times.reduce((s, t) => s + t, 0);
    text += `resume ${name} ${times.length} ${ms(times.at(-1) ?? 0)} ${ms(times[times.length >> 1] ?? 0)} ${ms(sum)} ${ms((w.closed ?? performance.now()) - w.opened)}\n`;
  }
  fs.appendFileSync(file, text);
});
process.argv = [process.execPath, js, ...args];
// the glue picks up the Module given to it (var Module = typeof Module ...)
const glue = vm.runInThisContext("(function (require, module, exports, __filename, __dirname, Module) {"
  + fs.readFileSync(js, "utf8") + "\n})", { filename: js });
const module = { exports: {} };
glue(createRequire(js), module, module.exports, js, path.dirname(js), Module);
' "$timed_file" "$WASM_DIR/node/pharo.js" "$@"
}
runner() (
    ASYNC_LANE_STEP=runner; export ASYNC_LANE_STEP
    rm -f "$check_dir/resumes.txt"
    timed "$check_dir/resumes.txt" --headless Pharo.image --no-default-preferences st --quit "$LANE_ST"
)

# web: async-lane.st evaluated in the REPL of the Console page (its step:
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
      { path: "/pharo/async-lane.st", data: fs.readFileSync(script) },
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
  drv.feed("Smalltalk compiler evaluate: \x27/pharo/async-lane.st\x27 asFileReference contents\n");
  await prompt(at);
  process.stdout.write(out.slice(at));
  process.exit(0);
})().catch(e => { process.stdout.write(out.slice(-2000)); console.error("web: " + e.message); process.exit(1); });
' "$SRCDIR" "$WASM_DIR/web" "$loaded" "$LANE_ST"
}

# suite_passed NAME: the line of async-lane.st in smoke.out, 'AsyncJobs-Tests:
# <run> run, <failures> failures, <errors> errors, <skipped> skipped, mode
# <mode> threads <threads>', at least 40 tests run (vm-plugins-primitives.st's
# tests at the gitlink: one dropped from the suite, neither run nor skipped,
# fails), no failure, no error, mode #wasm and 0 threads, and the skipped
# tests are exactly testSliceMode,
# testSuspendedStepperReplaced, testTerminatedStepperRestarted and
# testUnavailable (without the plugin every test but one would skip itself,
# and pass)
suite_passed() {
    summary=$(grep '^AsyncJobs-Tests: ' smoke.out | head -n 1)
    # shellcheck disable=SC2086
    set -- $summary
    skipped_tests=$(grep '^skipped ' smoke.out | sed 's/^skipped //' | sort | tr '\n' ' ' | sed 's/ $//')
    if test "$status" -ne 0; then
	fail "$name" "exit status $status"
    elif test -z "$summary"; then
	fail "$name" "no 'AsyncJobs-Tests:' line"
    elif ! is_number "$2" || test "$2" -eq 0; then
	fail "$name" "no test ran: '$summary'"
    elif test "$2" -lt 40; then
	fail "$name" "fewer than 40 tests ran: '$summary'"
    elif test "x$4" != x0 || test "x$6" != x0; then
	fail "$name" "$summary: $(grep '>>#' smoke.out | grep -v '^skipped ' | head -n 5 | tr '\n' ' ')"
    elif test "x${11}" != 'x#wasm' || test "x${13}" != x0; then
	fail "$name" "not mode #wasm with 0 threads: $summary"
    elif test "x$skipped_tests" != 'xAsyncJobsTest>>#testSliceMode AsyncJobsTest>>#testSuspendedStepperReplaced AsyncJobsTest>>#testTerminatedStepperRestarted AsyncJobsTest>>#testUnavailable'; then
	fail "$name" "skipped: '$skipped_tests', not testSliceMode, testSuspendedStepperReplaced, testTerminatedStepperRestarted and testUnavailable"
    else
	ok "$name" "$2 tests, $8 skipped ($skipped_tests)"
    fi
}

# steps_passed NAME: 'AsyncJobs <step>: <n> passed, 0 failed', and no 'not ok'
steps_passed() {
    line=$(grep '^AsyncJobs [a-z]*: [0-9]* passed' smoke.out | head -n 1)
    if test "$status" -ne 0 || test -z "$line"; then
	fail "$name" "exit status $status: ${line:-no 'AsyncJobs $name:' line} $(grep '^not ok' smoke.out | head -n 3 | tr '\n' ' ')"
    elif grep '^not ok' smoke.out >/dev/null || ! echo "$line" | grep ' 0 failed$' >/dev/null; then
	fail "$name" "$line: $(grep '^not ok' smoke.out | head -n 3 | tr '\n' ' ')"
    else
	ok "$name" "${line#AsyncJobs *: }"
    fi
}

fresh builtin
expect builtin true $P eval "Smalltalk vm listBuiltinModules includes: 'AsyncJobsPlugin (i)'"

fresh probe
if run probe $P st "$CI_LOAD"; then
    if test "$status" -ne 0; then
	fail probe "exit status $status: $(grep '^AsyncJobsPlugin' smoke.out | head -n 1)"
    elif test "x$(grep '^AsyncJobsPlugin' smoke.out)" != 'xAsyncJobsPlugin 1.0 threads 0 ok'; then
	fail probe "expected 'AsyncJobsPlugin 1.0 threads 0 ok', got '$(grep '^AsyncJobsPlugin' smoke.out | head -n 1)'"
    else
	ok probe
    fi
fi

fresh load
if run load load; then
    if test "$status" -ne 0; then
	fail load "exit status $status: $(head -n 1 smoke.err)"
    elif ! grep "^VMPluginsPrimitives: groups #('Core' 'Services' 'Async' 'AsyncTests')" smoke.out >/dev/null; then
	fail load "no 'VMPluginsPrimitives: groups #('Core' 'Services' 'Async' 'AsyncTests')'"
    elif ! rm -rf "$loaded" || ! mkdir -p "$loaded" || ! cp -P Pharo.image Pharo.changes ./*.sources "$loaded/"; then
	fail load "cannot keep the image in $loaded"
    else
	ok load
    fi
fi
if ! test -f "$loaded/Pharo.image"; then
    finish 89-async
fi

fresh info "$loaded"
expect info "#(true #wasm 0 0 1 'AsyncJobsPlugin 1.0' true #())" \
    $P eval "| i | i := AsyncJobs info. { AsyncJobs isAvailable. i at: #mode. AsyncJobs threads. i at: #maxThreads. i at: #protocol. i at: #version. VMServices mayWait. ((#('AsyncJobs' 'VM-Plugins-Services') flatCollect: [ :p | p asPackage methods ]) select: [ :m | m usesUndeclareds ]) asArray }"

fresh suite "$loaded"
if run suite step suite; then
    suite_passed
fi

fresh probes "$loaded"
if run probes step probes; then
    steps_passed
fi

fresh callback "$loaded"
if run callback step callback; then
    steps_passed
fi

# runner: 'AsyncJobs runner: idle <ms> ms, busy <ms> ms, work <per mille>,
# ticks <per mille>, <n> ticks per s, job #done' and the resumes of the
# windows idle and busy
fresh runner "$loaded"
while run runner runner; do
    line=$(grep '^AsyncJobs runner: ' smoke.out | head -n 1)
    idle_line=$(grep '^resume idle ' resumes.txt 2>/dev/null | head -n 1)
    busy_line=$(grep '^resume busy ' resumes.txt 2>/dev/null | head -n 1)
    # shellcheck disable=SC2086
    set -- $line
    work=${10%,} ticks=${12%,} state=${18}
    # shellcheck disable=SC2086
    set -- $idle_line
    idle_count=$3 idle_max=$4 idle_sum=$6 idle_window=$7
    # shellcheck disable=SC2086
    set -- $busy_line
    busy_count=$3 busy_max=$4
    # (milliseconds to tenths, for the shell's integers)
    tenths() { echo "$1" | awk '{ printf "%d", $1 * 10 + 0.5 }'; }
    if test "$status" -ne 0 || test -z "$line"; then
	fail runner "exit status $status: ${line:-no 'AsyncJobs runner:' line}"
    elif test -z "$idle_line" || test -z "$busy_line"; then
	fail runner "no vm_resume timed in the windows: '$idle_line' '$busy_line'"
    elif ! is_number "$work" || ! is_number "$ticks" || test "x$state" != 'x#done'; then
	fail runner "cannot read '$line'"
    elif ! is_number "$idle_count" || test "$idle_count" -lt 10 || ! is_number "$busy_count" || test "$busy_count" -lt 10; then
	fail runner "too few vm_resumes: $idle_line; $busy_line"
    elif test "$(tenths "$idle_max")" -gt $(( (2 * slice + 5) * 10 )) \
	|| test "$(tenths "$busy_max")" -gt $(( (slice + slice / 4 + 5) * 10 )) \
	|| test "$(( $(tenths "$idle_sum") * 1000 ))" -lt "$(( $(tenths "$idle_window") * idle_fill ))" \
	|| test "$work" -lt "$work_low" || test "$work" -gt "$work_high" || test "$ticks" -lt "$ticks_low"; then
	again runner "a vm_resume of $idle_max ms idle (at most $((2 * slice + 5))) or $busy_max ms busy (at most $((slice + slice / 4 + 5))), $idle_sum of $idle_window ms idle in vm_resume, work $work, ticks $ticks" && continue
	fail runner "$line; idle: $idle_count vm_resumes, the longest $idle_max ms (at most $((2 * slice + 5))), $idle_sum of $idle_window ms (at least $idle_fill per mille); busy: $busy_count, the longest $busy_max ms (at most $((slice + slice / 4 + 5))); work $work_low to $work_high (above it the runner took no share), ticks at least $ticks_low (run $try of $tries)"
    else
	ok runner "idle: $idle_count vm_resumes, the longest $idle_max ms, $idle_sum of $idle_window ms; busy: $busy_count, the longest $busy_max ms; work $work, ticks $ticks per mille$(tried)"
    fi
    break
done

fresh web "$loaded"
if run web web; then
    suite_passed
fi

rm -rf "$loaded"
echo "89-async: $(( $(date +%s) - started )) s"
finish 89-async
