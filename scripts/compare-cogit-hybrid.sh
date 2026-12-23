#!/usr/bin/env bash
# compare-cogit-hybrid.sh - build Cogit and the hybrid LLVM VM of the current
#                           commit alike, run both on the same benchmarks, and
#                           print one Markdown table with the ratio to Cogit.
#
# In one command, all of it in --work-dir (the source tree is only read):
#   1. generates the C sources of CoInterpreter and StackVM from this tree's
#      smalltalksrc, with a refreshed copy of a VMMaker image;
#   2. builds with one clang and one set of FEATURE_* options:
#        cog     CoInterpreter (Cogit)
#        hyb     StackVM + Pass 1 + Pass 2 JIT + Pass 3 AOT (core profile) + ORC
#        hybbat  hyb with the AOT profile of a Batteries image, exported by
#                scripts/export-batteries-aot-profile.sh (only when asked for);
#   3. runs the 12 microbenchmarks of plugins/LLVMOrcPlugin/bench/run-bench.st
#      and the applications of scripts/run-m6-bench.sh, every run on a copy of
#      the image, the VMs interleaved and in the opposite order every other
#      round;
#   4. checks that every VM and round gave the same results, and prints the
#      table (plugins/LLVMOrcPlugin/bench/report.st).
# VMs given with --vm are compared as they are: the report quotes what each one
# says of itself (--version), and its settings are not checked.
#
# Usage:
#   scripts/compare-cogit-hybrid.sh --work-dir <new dir> --image <Batteries image>
#   scripts/compare-cogit-hybrid.sh --work-dir <new dir> --image <image> \
#     --vm cog=<pharo> --vm hyb=<pharo> [--parts micro] [--orc-modes none,kernel]
#
# Exit status: 0 every run ended well and the results are identical; 1 a step or
# a run failed (a crash while it quits included) or two results differ; 2 wrong
# arguments, or something it needs is missing.

set -euo pipefail
export LC_ALL=C
export GIT_OPTIONAL_LOCKS=0
CDPATH=""

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd -P)"
BENCH_DIR="$REPO_ROOT/plugins/LLVMOrcPlugin/bench"

WORK=""
IMAGE=""
BATTERIES_IMAGE=""
VM_SPECS=()
BUILD=""
BUILD_SET=0
BASELINE=""
PARTS="micro,apps"
ORC_MODES="none"
BENCHMARKS=""
ROUNDS="4"
SAMPLES="9"
ITERATIONS="11"
WARMUP="2"
LANES="4"
CPUS=""
VMMAKER_DIR=""
LLVM_PREFIX="${LLVMIR_LLVM_PREFIX:-}"
LLVM_ST="${LLVMIR_LLVM_ST_DIR:-${LLVM_ST_DIR:-}}"
DOWNLOADS=""
HOST_VM=""
HOST_IMAGE=""
CMAKE_FLAGS=()
BUILD_JOBS=""
RUN_TIMEOUT="600"
BUILD_TIMEOUT="3600"
BUILD_ONLY=0

usage() {
  cat <<'USAGE'
Usage: compare-cogit-hybrid.sh --work-dir <dir> --image <path> [options]

Required:
  --work-dir <dir>        New or empty directory, outside the source tree, for all outputs
                          (about 2 GB with three builds)
  --image <path>          Pharo image to run (not needed with --build-only). The applications
                          need a Batteries image; the microbenchmarks run in any Pharo 14+
                          image, the ORC modes in one with llvm.st

Which VMs:
  --build <list>          VMs to build from this tree: cog,hyb,hybbat (default: cog,hyb, or
                          none when --vm is given; "none" builds nothing)
  --vm <name>=<path>      Existing VM executable to compare (repeatable)
  --baseline <name>       VM the ratios refer to (default: cog, else the first one)
  --batteries-image <p>   Image whose AOT profile hybbat gets (default: --image)
  --build-only            Stop after the builds

What to run:
  --parts <list>          micro,apps,kernels,edges (default: micro,apps). micro: the 12
                          microbenchmarks; apps, kernels, edges: of run-m6-bench.sh
  --benchmarks <list>     Only these microbenchmarks (default: all 12)
  --orc-modes <list>      ORC modes for the VMs with the LLVMOrcPlugin (default: none).
                          The baseline always runs in mode none:
                            none      PHARO_LLVM_ORC=0
                            shipped   as the image starts it
                            idle      shipped, with the background worker (PHARO_LLVM_ORC_IDLE=1)
                            kernel    the benchmark's method compiled at -O3 (micro only)
                            adaptive  rounds of adaptive promotion before timing (micro only)
  --rounds <n>            Rounds; the even ones run the VMs in the opposite order (default: 4)
  --samples <n>           Timed runs of a microbenchmark in a round (default: 9)
  --iterations <n>        Timed iterations of run-m6-bench.sh in a round (default: 11)
  --warmup <n>            Warm-up iterations of run-m6-bench.sh (default: 2)
  --lanes <n>             Microbenchmarks to run at the same time, each on its own CPUs; all
                          the runs of one benchmark share a lane (default: 4; 1 is quietest)
  --cpus <list>           CPUs to pin to, shared out among the lanes, e.g. 8-23 or 0-30:2
                          (default: 4 cores a lane, all on one socket; "none": no pinning)
  --timeout <secs>        Timeout of one run (default: 600)

What the builds need:
  --vmmaker-dir <dir>     Directory with image/VMMaker.image and vm/pharo, as the VMMaker of a
                          build tree (<build>/build/vmmaker) or of make wasm
                          (build-wasm/host/build/vmmaker); copied, never changed
                          (default: the first one found in this tree)
  --llvm-prefix <dir>     LLVM with clang, opt, llc and, for the LLVMOrcPlugin, its CMake
                          package (scripts/fetch-llvm.sh --with-orc); default:
                          LLVMIR_LLVM_PREFIX, else the clang on the PATH
  --llvm-st <dir>         llvm.st repository (default: LLVMIR_LLVM_ST_DIR, LLVM_ST_DIR, the
                          submodule plugins/LLVMOrcPlugin/llvm.st, ../llvm.st)
  --downloads <dir>       Archives of the plugins' libraries (WASM_DEPS_DIR), as
                          <build>/downloads; the missing ones are downloaded
  --host-vm <path>        VM for the Smalltalk tools of the build and of run-m6-bench.sh;
                          it needs the UUIDPlugin (default: the one of --vmmaker-dir)
  --host-image <path>     Image for the same tools, without llvm.st (default: the VMMaker image)
  --cmake-flag <flag>     One more CMake argument for every build (repeatable)
  --build-jobs <n>        Parallel compile jobs in all (default: the CPUs, at most 24)

  -h, --help              Show this help
USAGE
}

say() { echo "[compare] $*" >&2; }
die() { echo "ERROR: $*" >&2; exit 1; }
bad_usage() { echo "ERROR: $*" >&2; echo "(see --help)" >&2; exit 2; }

while [ $# -gt 0 ]; do
  case "$1" in
    --*=*)
      _opt="${1%%=*}"
      _val="${1#*=}"
      shift
      set -- "$_opt" "$_val" "$@"
      ;;
  esac
  case "$1" in
    -h|--help) usage; exit 0 ;;
    --build-only) BUILD_ONLY=1; shift; continue ;;
    --work-dir|--image|--batteries-image|--vm|--build|--baseline|--parts|--benchmarks|--orc-modes|\
    --rounds|--samples|--iterations|--warmup|--lanes|--cpus|--timeout|--vmmaker-dir|--llvm-prefix|\
    --llvm-st|--downloads|--host-vm|--host-image|--cmake-flag|--build-jobs)
      [ $# -ge 2 ] || bad_usage "$1 requires an argument"
      ;;
    *) bad_usage "unknown argument: $1" ;;
  esac
  case "$1" in
    --work-dir) WORK="$2" ;;
    --image) IMAGE="$2" ;;
    --batteries-image) BATTERIES_IMAGE="$2" ;;
    --vm) VM_SPECS+=("$2") ;;
    --build) BUILD="$2"; BUILD_SET=1 ;;
    --baseline) BASELINE="$2" ;;
    --parts) PARTS="$2" ;;
    --benchmarks) BENCHMARKS="$2" ;;
    --orc-modes) ORC_MODES="$2" ;;
    --rounds) ROUNDS="$2" ;;
    --samples) SAMPLES="$2" ;;
    --iterations) ITERATIONS="$2" ;;
    --warmup) WARMUP="$2" ;;
    --lanes) LANES="$2" ;;
    --cpus) CPUS="$2" ;;
    --timeout) RUN_TIMEOUT="$2" ;;
    --vmmaker-dir) VMMAKER_DIR="$2" ;;
    --llvm-prefix) LLVM_PREFIX="$2" ;;
    --llvm-st) LLVM_ST="$2" ;;
    --downloads) DOWNLOADS="$2" ;;
    --host-vm) HOST_VM="$2" ;;
    --host-image) HOST_IMAGE="$2" ;;
    --cmake-flag) CMAKE_FLAGS+=("$2") ;;
    --build-jobs) BUILD_JOBS="$2" ;;
  esac
  shift 2
done

# ---------------------------------------------------------------- helpers

has_word() { case ",$1," in *",$2,"*) return 0 ;; *) return 1 ;; esac; }
split_list() { printf '%s\n' "$1" | tr ',' '\n' | sed '/^$/d'; }

abs_file() { printf '%s/%s\n' "$(cd "$(dirname "$1")" && pwd -P)" "$(basename "$1")"; }

run_with_timeout() {
  local secs="$1"
  shift
  if command -v timeout >/dev/null 2>&1; then
    timeout -k 10s "${secs}s" "$@"
  elif command -v gtimeout >/dev/null 2>&1; then
    gtimeout -k 10s "${secs}s" "$@"
  elif command -v perl >/dev/null 2>&1; then
    perl -e 'alarm shift; exec @ARGV' "$secs" "$@"
  else
    "$@"
  fi
}

# The executable of a VM directory or build tree
find_vm() {
  local cand
  for cand in "$1/pharo" "$1/build/vm/pharo" "$1/Contents/MacOS/Pharo" \
    "$1/build/vm/Pharo.app/Contents/MacOS/Pharo" "$1/build/vm/Contents/MacOS/Pharo"; do
    if [ -f "$cand" ] && [ -x "$cand" ]; then
      printf '%s\n' "$cand"
      return 0
    fi
  done
  return 1
}

# The plugin <name> of the VM <executable>: beside it, or where the launcher
# scripts of the released VMs have it
find_plugin() {
  local dir cand
  dir="$(dirname "$1")"
  for cand in "$dir/lib$2.so" "$dir/lib/lib$2.so" "$dir/../lib/lib$2.so" \
    "$dir/lib$2.dylib" "$dir/Plugins/lib$2.dylib" "$dir/../Resources/lib/lib$2.dylib"; do
    if [ -f "$cand" ]; then
      printf '%s\n' "$cand"
      return 0
    fi
  done
  return 1
}

copy_image() { # <image> <dir> <stem>
  local dir stem src
  dir="$(cd "$(dirname "$1")" && pwd)"
  stem="$(basename "$1" .image)"
  mkdir -p "$2"
  cp "$1" "$2/$3.image"
  chmod u+w "$2/$3.image"
  if [ -f "$dir/$stem.changes" ]; then
    cp "$dir/$stem.changes" "$2/$3.changes"
    chmod u+w "$2/$3.changes"
  fi
  if [ -f "$dir/pharo.version" ]; then cp "$dir/pharo.version" "$2/"; fi
  for src in "$dir"/*.sources; do
    if [ -f "$src" ]; then ln -sf "$src" "$2/"; fi
  done
}

# Runs a step with its output in a log, whose end a failure shows
logged() { # <what> <log> <command...>
  local what="$1" log="$2" rc=0
  shift 2
  "$@" >"$log" 2>&1 || rc=$?
  if [ "$rc" -ne 0 ]; then
    echo "ERROR: $what failed (exit status $rc); the end of $log:" >&2
    tail -n 25 "$log" >&2 || true
    return "$rc"
  fi
}

PIDS=()
kill_tree() {
  local child
  for child in $(pgrep -P "$1" 2>/dev/null || true); do kill_tree "$child"; done
  kill "$1" 2>/dev/null || true
}
interrupted() {
  local pid
  trap - INT TERM
  for pid in ${PIDS[@]+"${PIDS[@]}"}; do kill_tree "$pid"; done
  exit "$1"
}
trap 'interrupted 130' INT
trap 'interrupted 143' TERM

# Waits for all of PIDS; fails when one of them failed
wait_all() {
  local pid failed=0
  for pid in ${PIDS[@]+"${PIDS[@]}"}; do wait "$pid" || failed=1; done
  PIDS=()
  return "$failed"
}

# ---------------------------------------------------------------- arguments

[ -n "$WORK" ] || bad_usage "--work-dir is required"
for _pair in "--rounds:$ROUNDS" "--samples:$SAMPLES" "--iterations:$ITERATIONS" "--lanes:$LANES" \
  "--timeout:$RUN_TIMEOUT" "--build-jobs:${BUILD_JOBS:-1}"; do
  printf '%s\n' "${_pair#*:}" | grep -Eq '^[1-9][0-9]*$' ||
    bad_usage "${_pair%%:*} must be a positive integer, got: ${_pair#*:}"
done
printf '%s\n' "$WARMUP" | grep -Eq '^[0-9]+$' || bad_usage "--warmup must be a non-negative integer, got: $WARMUP"
[ -n "$PARTS" ] || bad_usage "--parts is empty"
for _part in $(split_list "$PARTS"); do
  has_word micro,apps,kernels,edges "$_part" || bad_usage "--parts: unknown part '$_part' (micro, apps, kernels, edges)"
done
[ -n "$ORC_MODES" ] || bad_usage "--orc-modes is empty"
for _mode in $(split_list "$ORC_MODES"); do
  has_word none,shipped,idle,kernel,adaptive "$_mode" ||
    bad_usage "--orc-modes: unknown mode '$_mode' (none, shipped, idle, kernel, adaptive)"
done

if [ "$BUILD_SET" -eq 0 ] && [ "${#VM_SPECS[@]}" -eq 0 ]; then BUILD="cog,hyb"; fi
if [ "$BUILD" = none ]; then BUILD=""; fi
for _name in $(split_list "$BUILD"); do
  has_word cog,hyb,hybbat "$_name" || bad_usage "--build: unknown VM '$_name' (cog, hyb, hybbat)"
done

# The names of the VMs to compare, in order, and the executables given for them
VM_NAMES=()
VM_PATHS=()
for _name in cog hyb hybbat; do
  if has_word "$BUILD" "$_name"; then
    VM_NAMES+=("$_name")
    VM_PATHS+=("")
  fi
done
for _spec in ${VM_SPECS[@]+"${VM_SPECS[@]}"}; do
  _name="${_spec%%=*}"
  case "$_spec" in *=?*) ;; *) bad_usage "--vm must be <name>=<path>, got: $_spec" ;; esac
  printf '%s\n' "$_name" | grep -Eq '^[A-Za-z][A-Za-z0-9_-]*$' ||
    bad_usage "--vm: the name must be letters, digits, _ and -, got: $_name"
  case "$_name" in wasm*) bad_usage "--vm: run-m6-bench.sh takes the name $_name for a WebAssembly VM; choose another" ;; esac
  for _other in ${VM_NAMES[@]+"${VM_NAMES[@]}"}; do
    [ "$_other" != "$_name" ] || bad_usage "two VMs are named $_name (--build $BUILD, --vm $_spec)"
  done
  VM_NAMES+=("$_name")
  VM_PATHS+=("${_spec#*=}")
done
[ "${#VM_NAMES[@]}" -gt 0 ] || bad_usage "nothing to compare: give --build or --vm"
if [ "$BUILD_ONLY" -eq 1 ] && [ -z "$BUILD" ]; then bad_usage "--build-only with nothing to build"; fi

if [ -z "$BASELINE" ]; then
  BASELINE="${VM_NAMES[0]}"
  for _name in "${VM_NAMES[@]}"; do [ "$_name" != cog ] || BASELINE=cog; done
fi
_found=0
for _name in "${VM_NAMES[@]}"; do [ "$_name" != "$BASELINE" ] || _found=1; done
[ "$_found" -eq 1 ] || bad_usage "--baseline $BASELINE is none of the VMs: ${VM_NAMES[*]}"

# ---------------------------------------------------------------- what is needed

# All that is missing is reported at once
MISSING=()
missing() { MISSING+=("$1"); }

if [ -d "$WORK" ] && [ -n "$(ls -A "$WORK" 2>/dev/null)" ]; then
  bad_usage "--work-dir must be new or empty: $WORK
       (to run its VMs again: --vm cog=$WORK/build/cog/build/vm/pharo ... with another --work-dir)"
fi
_dir="$WORK"
while [ ! -d "$_dir" ]; do _dir="$(dirname "$_dir")"; done
case "$(cd "$_dir" && pwd -P)/" in
  "$REPO_ROOT"/*) bad_usage "--work-dir must be outside the source tree $REPO_ROOT: $WORK" ;;
esac

if [ "$BUILD_ONLY" -eq 0 ]; then
  if [ -z "$IMAGE" ]; then
    missing "--image: a Pharo image to run the benchmarks in (a Batteries image for the applications)"
  elif [ ! -r "$IMAGE" ]; then
    missing "--image: not a readable file: $IMAGE"
  fi
fi
_i=0
for _name in "${VM_NAMES[@]}"; do
  _path="${VM_PATHS[$_i]}"
  if [ -n "$_path" ]; then
    if [ -d "$_path" ]; then _path="$(find_vm "$_path" || printf '%s' "$_path")"; fi
    if [ -f "$_path" ] && [ -x "$_path" ]; then
      VM_PATHS[_i]="$(abs_file "$_path")"
    else
      missing "--vm $_name: not an executable file: $_path"
    fi
  fi
  _i=$((_i + 1))
done
if [ "$ORC_MODES" != none ] && [ "$BUILD_ONLY" -eq 0 ]; then
  _orc=0
  _i=0
  for _name in "${VM_NAMES[@]}"; do
    # of the VMs built here, the hybrids have it
    if [ "$_name" != "$BASELINE" ]; then
      if [ -n "${VM_PATHS[$_i]}" ]; then
        if find_plugin "${VM_PATHS[$_i]}" LLVMOrcPlugin >/dev/null; then _orc=1; fi
      elif [ "$_name" != cog ]; then
        _orc=1
      fi
    fi
    _i=$((_i + 1))
  done
  [ "$_orc" -eq 1 ] || missing "--orc-modes $ORC_MODES: a VM besides the baseline $BASELINE with an LLVMOrcPlugin beside it"
fi
for _file in "$BENCH_DIR/run-bench.st" "$BENCH_DIR/report.st" "$SCRIPT_DIR/run-m6-bench.sh"; do
  [ -r "$_file" ] || missing "$_file: a part of this script"
done

if [ -z "$LLVM_ST" ]; then
  for _cand in "$REPO_ROOT/plugins/LLVMOrcPlugin/llvm.st" "$REPO_ROOT/../llvm.st"; do
    if [ -d "$_cand/src/BaselineOfLLVM" ]; then LLVM_ST="$_cand"; break; fi
  done
fi
NEEDS_LLVM_ST=0
if has_word "$BUILD" hyb || has_word "$BUILD" hybbat; then NEEDS_LLVM_ST=1; fi
if [ "$BUILD_ONLY" -eq 0 ]; then
  for _part in apps kernels edges; do if has_word "$PARTS" "$_part"; then NEEDS_LLVM_ST=1; fi; done
fi
if [ "$NEEDS_LLVM_ST" -eq 1 ] && [ ! -d "$LLVM_ST/src/BaselineOfLLVM" ]; then
  missing "llvm.st (src/BaselineOfLLVM), which compiles the hybrid's LLVM IR and holds the applications:
      git submodule update --init plugins/LLVMOrcPlugin/llvm.st, or --llvm-st <dir>"
fi

if [ -z "$VMMAKER_DIR" ]; then
  for _cand in "$REPO_ROOT/build-llvmir-stock/build/vmmaker" "$REPO_ROOT/build-wasm/host/build/vmmaker" \
    "$REPO_ROOT/build-stackvm/build/vmmaker" "$REPO_ROOT/build/build/vmmaker"; do
    if [ -f "$_cand/image/VMMaker.image" ] && find_vm "$_cand/vm" >/dev/null; then VMMAKER_DIR="$_cand"; break; fi
  done
fi
CLANG=""
if [ -n "$BUILD" ]; then
  if [ -z "$VMMAKER_DIR" ]; then
    missing "a VMMaker image and its VM, which generate the C sources: --vmmaker-dir <dir> with
      image/VMMaker.image and vm/pharo. A build with -DGENERATE_SOURCES=ON leaves them in
      <build>/build/vmmaker (cmake --build <build> --target vmmaker makes only them)"
  else
    [ -r "$VMMAKER_DIR/image/VMMaker.image" ] || missing "--vmmaker-dir: no image/VMMaker.image in $VMMAKER_DIR"
    find_vm "$VMMAKER_DIR/vm" >/dev/null || missing "--vmmaker-dir: no vm/pharo in $VMMAKER_DIR"
  fi
  command -v cmake >/dev/null 2>&1 || missing "cmake, on the PATH"
  if [ -z "$LLVM_PREFIX" ]; then
    _clang="$(command -v clang || true)"
    if [ -n "$_clang" ]; then LLVM_PREFIX="$(cd "$(dirname "$_clang")/.." && pwd)"; fi
  fi
  if [ -z "$LLVM_PREFIX" ]; then
    missing "clang: put LLVM's bin on the PATH or give --llvm-prefix (scripts/fetch-llvm.sh --with-orc --prefix <dir> installs one)"
  else
    [ ! -d "$LLVM_PREFIX" ] || LLVM_PREFIX="$(cd "$LLVM_PREFIX" && pwd)"
    CLANG="$LLVM_PREFIX/bin/clang"
    _tools="clang clang++"
    if [ "$BUILD" != cog ]; then _tools="$_tools opt llc llvm-objdump"; fi
    for _tool in $_tools; do
      [ -x "$LLVM_PREFIX/bin/$_tool" ] || missing "$LLVM_PREFIX/bin/$_tool (--llvm-prefix)"
    done
    if [ "$BUILD" != cog ] && [ ! -f "$LLVM_PREFIX/lib/cmake/llvm/LLVMConfig.cmake" ]; then
      missing "$LLVM_PREFIX/lib/cmake/llvm/LLVMConfig.cmake, for the LLVMOrcPlugin of the hybrid:
      scripts/fetch-llvm.sh --with-orc --prefix <dir>, then --llvm-prefix <dir>"
    fi
  fi
  if [ -n "$DOWNLOADS" ] && [ ! -d "$DOWNLOADS" ]; then missing "--downloads: no directory $DOWNLOADS"; fi
  _host="$HOST_VM"
  if [ -z "$_host" ] && [ -n "$VMMAKER_DIR" ]; then _host="$(find_vm "$VMMAKER_DIR/vm" || true)"; fi
  if [ -n "$_host" ] && [ -x "$_host" ] && [ "$BUILD" != cog ] && ! find_plugin "$_host" UUIDPlugin >/dev/null; then
    missing "the UUIDPlugin beside the host VM $_host, with which Metacello loads llvm.st:
      copy a libUUIDPlugin there, or give another --host-vm"
  fi
fi
if [ -z "$BUILD" ] && [ "$NEEDS_LLVM_ST" -eq 1 ] && [ -z "$HOST_IMAGE" ]; then
  # not the image under test: it may hold llvm.st already, tracked by an
  # Iceberg that needs libgit2, and then does not load it again
  if [ -n "$VMMAKER_DIR" ] && [ -r "$VMMAKER_DIR/image/VMMaker.image" ]; then
    HOST_IMAGE="$VMMAKER_DIR/image/VMMaker.image"
    if [ -z "$HOST_VM" ]; then HOST_VM="$(find_vm "$VMMAKER_DIR/vm" || true)"; fi
  else
    missing "--host-image (and --host-vm, else the baseline VM), or --vmmaker-dir: a Pharo 14+ image without
      llvm.st, in which run-m6-bench.sh loads it for the parts apps, kernels and edges"
  fi
fi
if [ -n "$HOST_VM" ] && [ ! -x "$HOST_VM" ]; then missing "--host-vm: not an executable file: $HOST_VM"; fi
if [ -n "$HOST_IMAGE" ] && [ ! -r "$HOST_IMAGE" ]; then missing "--host-image: not a readable file: $HOST_IMAGE"; fi
if has_word "$BUILD" hybbat; then
  if [ -z "$BATTERIES_IMAGE" ]; then BATTERIES_IMAGE="$IMAGE"; fi
  if [ -z "$BATTERIES_IMAGE" ]; then
    missing "--batteries-image (or --image): the image whose AOT profile hybbat is built with"
  elif [ ! -r "$BATTERIES_IMAGE" ]; then
    missing "--batteries-image: not a readable file: $BATTERIES_IMAGE"
  fi
fi

if [ "${#MISSING[@]}" -gt 0 ]; then
  echo "ERROR: compare-cogit-hybrid.sh needs:" >&2
  for _item in "${MISSING[@]}"; do echo "  - $_item" >&2; done
  exit 2
fi

# The CPUs of the runs, and those of each lane: LANE_CPUS
LANE_CPUS=()
CPU_NOTE="not pinned"
expand_cpus() { # N, A-B, A-B:STEP, comma-separated
  split_list "$1" | awk -F'[-:]' '
    !/^[0-9]+(-[0-9]+(:[1-9][0-9]*)?)?$/ { exit 1 }
    { last = NF > 1 ? $2 : $1; step = NF > 2 ? $3 : 1; for (c = $1 + 0; c <= last + 0; c += step) print c }'
}
if [ "$CPUS" != none ]; then
  if ! command -v taskset >/dev/null 2>&1; then
    [ -z "$CPUS" ] || bad_usage "--cpus needs taskset"
  else
    if [ -n "$CPUS" ]; then
      _cpus="$(expand_cpus "$CPUS")" || bad_usage "--cpus: not a list of CPUs: $CPUS"
    else
      # one CPU of each core of one socket, among those this process may use
      _allowed="$(expand_cpus "$(taskset -cp $$ | sed 's/.*: //')")" || _allowed=""
      _cpus="$({ printf '%s\n' "$_allowed"; echo --; lscpu -p=CPU,CORE,SOCKET 2>/dev/null; } | awk -F, '
        $0 == "--" { topology = 1; next }
        !topology { allowed[$1] = 1; next }
        /^#/ || !($1 in allowed) || ($2 in seen) { next }
        { seen[$2] = 1; cpus[$3] = cpus[$3] $1 "\n"; n[$3]++; if (n[$3] >= n[best]) best = $3 }
        END { printf "%s", cpus[best] }' | sort -n | tail -n $((4 * LANES)))"
    fi
    _count="$(printf '%s\n' "$_cpus" | sed '/^$/d' | wc -l | tr -d ' ')"
    if [ "$_count" -lt "$LANES" ]; then
      [ -z "$CPUS" ] || bad_usage "--cpus $CPUS: $_count CPUs for $LANES lanes (--lanes)"
      say "fewer free cores ($_count) than lanes ($LANES): not pinning"
    else
      _each=$((_count / LANES))
      _lane=0
      while [ "$_lane" -lt "$LANES" ]; do
        LANE_CPUS+=("$(printf '%s\n' "$_cpus" | sed -n "$((_lane * _each + 1)),$(((_lane + 1) * _each))p" | paste -sd, -)")
        _lane=$((_lane + 1))
      done
      taskset -c "${LANE_CPUS[$((LANES - 1))]}" true 2>/dev/null || bad_usage "--cpus $CPUS: taskset cannot use them"
      CPU_NOTE="CPUs $(printf '%s ' "${LANE_CPUS[@]}")"
      CPU_NOTE="${CPU_NOTE% }, a list for each lane"
    fi
  fi
fi

if [ -z "$BUILD_JOBS" ]; then
  BUILD_JOBS="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
  if [ "$BUILD_JOBS" -gt 24 ]; then BUILD_JOBS=24; fi
fi

# The commit of the repository at <dir>, and whether what is there differs from
# it.  Untracked files count in the directories given, or everywhere.  A <dir>
# without a repository of its own is not described by the one around it
commit_of() { # <dir> [directories...]
  local dir="$1" top changes
  shift
  top="$(git -C "$dir" rev-parse --show-toplevel 2>/dev/null || true)"
  if [ -z "$top" ] || [ "$(cd "$top" && pwd -P)" != "$(cd "$dir" && pwd -P)" ] ||
    ! git -C "$dir" rev-parse --verify -q HEAD >/dev/null; then
    echo "unknown (no git repository)"
    return 0
  fi
  changes="$(git -C "$dir" status --porcelain --untracked-files=no --ignore-submodules=all
    git -C "$dir" ls-files --others --exclude-standard -- "$@")"
  echo "$(git -C "$dir" rev-parse --short HEAD)${changes:+ with local changes}"
}

COMMIT="$(commit_of "$REPO_ROOT" smalltalksrc src include plugins cmake scripts extracted ffi)"
if [ -n "$BUILD" ]; then
  case "$COMMIT" in *' with local changes') say "the tree has local changes: they are built and compared too" ;; esac
fi

# What a VM that was not built here says of itself, in one line
version_of() { # <executable>
  local text
  text="$(cd "$WORK/tmp" && run_with_timeout 20 "$1" --version </dev/null 2>/dev/null |
    tr -d '\r`' | sed '/^[[:space:]]*$/d' | head -n 4 | paste -sd ' ' - || true)"
  printf '%s\n' "${text:-no answer to --version}"
}

mkdir -p "$WORK"
WORK="$(cd "$WORK" && pwd -P)"
[ -z "$IMAGE" ] || IMAGE="$(abs_file "$IMAGE")"
[ -z "$BATTERIES_IMAGE" ] || BATTERIES_IMAGE="$(abs_file "$BATTERIES_IMAGE")"
[ -z "$HOST_VM" ] || HOST_VM="$(abs_file "$HOST_VM")"
[ -z "$HOST_IMAGE" ] || HOST_IMAGE="$(abs_file "$HOST_IMAGE")"
[ -z "$DOWNLOADS" ] || DOWNLOADS="$(cd "$DOWNLOADS" && pwd)"
LLVM_ST_COMMIT=""
if [ -d "$LLVM_ST" ]; then
  LLVM_ST="$(cd "$LLVM_ST" && pwd)"
  LLVM_ST_COMMIT="$(commit_of "$LLVM_ST")"
fi
mkdir -p "$WORK/logs" "$WORK/tmp" "$WORK/cache"
# Nothing of these goes to /tmp or to the caches in the home directory
export TMPDIR="$WORK/tmp"
export LLVMIR_COMPILER_CACHE_DIR="$WORK/cache/llvm-st"
# What a caller's environment may set would change some of the VMs only
for _var in $(env | sed -n 's/^\(PHARO_LLVM_ORC[A-Z_]*\)=.*/\1/p') \
  LLVMIR_AOT_STATS LLVMIR_JIT_STATS LLVMIR_AOT_PIN LLVMIR_PERF_MAP \
  LLVMIR_JIT_ARENA_KB; do unset "$_var"; done

# ---------------------------------------------------------------- the builds

generate_sources() { # <flavour>
  local dir="$WORK/vmmaker/$1"
  mkdir -p "$dir" "$WORK/gen/$1"
  copy_image "$WORK/vmmaker/image/VMMaker.image" "$dir" VMMaker
  (cd "$dir" && run_with_timeout "$BUILD_TIMEOUT" "$VMMAKER_VM" --headless VMMaker.image --no-default-preferences \
    perform PharoVMMaker generate:outputDirectory: "$1" "$WORK/gen/$1") </dev/null
  rm -rf "$dir"
}

configure_and_build() { # <name> <flavour> <jobs> [cmake arguments...]
  local name="$1" flavour="$2" jobs="$3"
  shift 3
  # in $WORK: packaging.cmake makes build/packages in the current directory
  (cd "$WORK" && cmake -S "$REPO_ROOT" -B "$WORK/build/$name" -DFLAVOUR="$flavour" \
    -DGENERATED_SOURCE_DIR="$WORK/gen/$flavour" "${COMMON_FLAGS[@]}" "$@" &&
    cmake --build "$WORK/build/$name" --parallel "$jobs")
}

build_vm() { # <name> <jobs>
  local name="$1" vm start
  start=$SECONDS
  say "building $name..."
  if [ "$name" = cog ]; then
    logged "the build of cog" "$WORK/logs/build-cog.log" configure_and_build cog CoInterpreter "$2" || return 1
  else
    logged "the build of $name" "$WORK/logs/build-$name.log" configure_and_build "$name" StackVM "$2" \
      -DLLVM_IR_INTERP=ON -DLLVM_IR_JIT=ON -DLLVM_IR_AOT=ON -DLLVMIR_RUNTIME_ORC=ON \
      -DLLVMIR_LLVM_PREFIX="$LLVM_PREFIX" -DLLVMIR_CLANG="$CLANG" -DLLVMIR_LLVM_ST_DIR="$LLVM_ST" \
      -DLLVMIR_PHARO_VM="$HOST_VM" -DLLVMIR_PHARO_IMAGE="$HOST_IMAGE" \
      -DLLVM_IR_AOT_PROFILE="$(aot_profile "$name")" || return 1
  fi
  if ! vm="$(find_vm "$WORK/build/$name")"; then
    echo "ERROR: the build of $name left no VM in $WORK/build/$name/build/vm" >&2
    return 1
  fi
  if [ -n "$UUID_PLUGIN" ]; then cp "$UUID_PLUGIN" "$(dirname "$vm")/"; fi
  say "built $name in $((SECONDS - start)) s: $vm"
}

aot_profile() {
  if [ "$1" = hybbat ]; then
    printf '%s\n' "$WORK/batteries_aot_profile.json"
  else
    printf '%s\n' "$REPO_ROOT/src/llvmir/profiles/aot_core_profile.json"
  fi
}

# The options that must be the same in every build: the features, the build
# type and the compilers
settings_of() {
  grep -E '^(FEATURE_[A-Z0-9_]+|CMAKE_BUILD_TYPE|CMAKE_C(XX)?_COMPILER|CMAKE_C(XX)?_FLAGS(_RELEASE)?|PHARO_VM_IN_WORKER_THREAD):' \
    "$WORK/build/$1/CMakeCache.txt" | sed 's/:[A-Z]*=/=/' | sort
}

if [ -n "$BUILD" ]; then
  if [ "$NEEDS_LLVM_ST" -eq 1 ]; then say "llvm.st: $LLVM_ST, commit $LLVM_ST_COMMIT"; fi
  say "commit $COMMIT, $("$CLANG" --version | sed -n 1p)"
  say "copying the VMMaker of $VMMAKER_DIR"
  mkdir -p "$WORK/vmmaker"
  cp -R "$VMMAKER_DIR/vm" "$WORK/vmmaker/vm"
  copy_image "$VMMAKER_DIR/image/VMMaker.image" "$WORK/vmmaker/image" VMMaker
  # the clones of the packages that smalltalksrc's baseline names, to load offline
  if [ -d "$VMMAKER_DIR/image/pharo-local" ]; then
    cp -R "$VMMAKER_DIR/image/pharo-local" "$WORK/vmmaker/image/"
  fi
  VMMAKER_VM="$(find_vm "$WORK/vmmaker/vm")"
  say "loading $REPO_ROOT/smalltalksrc into it..."
  (cd "$WORK/vmmaker/image" && logged "refreshVMMaker.st" "$WORK/logs/refresh.log" \
    run_with_timeout "$BUILD_TIMEOUT" "$VMMAKER_VM" --headless VMMaker.image --no-default-preferences \
    st --save --quit "$SCRIPT_DIR/refreshVMMaker.st" "$REPO_ROOT") </dev/null || exit 1
  grep -q 'finished to load the baseline' "$WORK/logs/refresh.log" ||
    die "refreshVMMaker.st did not finish the load (log: $WORK/logs/refresh.log)"

  FLAVOURS=""
  if has_word "$BUILD" cog; then FLAVOURS="CoInterpreter"; fi
  if has_word "$BUILD" hyb || has_word "$BUILD" hybbat; then FLAVOURS="$FLAVOURS StackVM"; fi
  for _flavour in $FLAVOURS; do
    say "generating the sources of $_flavour..."
    logged "the generation of $_flavour" "$WORK/logs/generate-$_flavour.log" generate_sources "$_flavour" &
    PIDS+=("$!")
  done
  wait_all || exit 1
  for _flavour in $FLAVOURS; do
    _file=interp.c
    if [ "$_flavour" = CoInterpreter ]; then _file=cogit.c; fi
    [ -s "$WORK/gen/$_flavour/generated/64/vm/src/$_file" ] ||
      die "the generation of $_flavour left no $_file (log: $WORK/logs/generate-$_flavour.log)"
  done

  [ -n "$HOST_VM" ] || HOST_VM="$VMMAKER_VM"
  [ -n "$HOST_IMAGE" ] || HOST_IMAGE="$WORK/vmmaker/image/VMMaker.image"

  # The UUIDPlugin needs the headers of libuuid.  Without them, every VM gets
  # the one of the host VM: images make UUIDs when they load code
  UUID_PLUGIN=""
  _uuid=ON
  if [ "$(uname -s)" = Linux ] &&
    ! printf '#include <uuid/uuid.h>\nint main(void) { uuid_t u; uuid_generate(u); return 0; }\n' |
      "$CLANG" -x c - -luuid -o "$WORK/tmp/uuid-probe" 2>/dev/null; then
    _uuid=OFF
    UUID_PLUGIN="$(find_plugin "$HOST_VM" UUIDPlugin || true)"
    if [ -n "$UUID_PLUGIN" ]; then
      say "no headers of libuuid: every VM gets a copy of $UUID_PLUGIN"
    else
      say "no headers of libuuid and no UUIDPlugin in the host VM: the VMs have none"
    fi
  fi
  rm -f "$WORK/tmp/uuid-probe"

  COMMON_FLAGS=(
    -DCMAKE_BUILD_TYPE=Release
    "-DCMAKE_C_COMPILER=$CLANG" "-DCMAKE_CXX_COMPILER=$LLVM_PREFIX/bin/clang++"
    -DGENERATE_SOURCES=OFF -DBUILD_BUNDLE=OFF -DBUILD_WITH_GRAPHVIZ=OFF
    -DFEATURE_LIB_SDL2=OFF -DFEATURE_LIB_SDL3=OFF -DFEATURE_LIB_CAIRO=OFF -DFEATURE_LIB_FREETYPE2=OFF
    -DFEATURE_LIB_PANGO=OFF -DFEATURE_LIB_POPPLER=OFF -DFEATURE_LIB_GIT2=OFF -DFEATURE_LIB_ARCHIVE=OFF
    -DFEATURE_PLUGIN_SSL=OFF "-DFEATURE_PLUGIN_UUID=$_uuid"
  )
  if [ -n "$DOWNLOADS" ]; then COMMON_FLAGS+=("-DWASM_DEPS_DIR=$DOWNLOADS"); fi
  COMMON_FLAGS+=(${CMAKE_FLAGS[@]+"${CMAKE_FLAGS[@]}"})

  # hybbat needs a VM that runs the Batteries image, so it is built last
  FIRST=()
  for _name in cog hyb; do if has_word "$BUILD" "$_name"; then FIRST+=("$_name"); fi; done
  for _name in ${FIRST[@]+"${FIRST[@]}"}; do
    build_vm "$_name" $(((BUILD_JOBS + ${#FIRST[@]} - 1) / ${#FIRST[@]})) &
    PIDS+=("$!")
  done
  wait_all || exit 1
  _i=0
  for _name in "${VM_NAMES[@]}"; do
    if [ -z "${VM_PATHS[$_i]}" ] && [ "$_name" != hybbat ]; then VM_PATHS[_i]="$(find_vm "$WORK/build/$_name")"; fi
    _i=$((_i + 1))
  done
  if has_word "$BUILD" hybbat; then
    _exporter="$HOST_VM"
    for _path in "${VM_PATHS[@]}"; do if [ -n "$_path" ]; then _exporter="$_path"; break; fi; done
    say "exporting the AOT profile of $BATTERIES_IMAGE..."
    PHARO_LLVM_ORC=0 logged "export-batteries-aot-profile.sh" "$WORK/logs/export-aot-profile.log" \
      bash "$SCRIPT_DIR/export-batteries-aot-profile.sh" --vm "$_exporter" --image "$BATTERIES_IMAGE" \
      -o "$WORK/batteries_aot_profile.json" || exit 1
    say "$(sed -n 's/^EXPORT_AOT_PROFILE OK: /its profile: /p' "$WORK/logs/export-aot-profile.log")"
    build_vm hybbat "$BUILD_JOBS" &
    PIDS+=("$!")
    wait_all || exit 1
    _i=0
    for _name in "${VM_NAMES[@]}"; do
      if [ "$_name" = hybbat ]; then VM_PATHS[_i]="$(find_vm "$WORK/build/hybbat")"; fi
      _i=$((_i + 1))
    done
  fi

  _first=""
  for _name in $(split_list "$BUILD"); do
    settings_of "$_name" >"$WORK/build/$_name.settings"
    if [ -z "$_first" ]; then
      _first="$_name"
    elif ! diff "$WORK/build/$_first.settings" "$WORK/build/$_name.settings" >&2; then
      die "$_first and $_name were not built with the same compiler and features (above)"
    fi
  done
  say "same compiler, flags and features in: $BUILD"
fi

if [ "$BUILD_ONLY" -eq 1 ]; then
  _i=0
  for _name in "${VM_NAMES[@]}"; do
    echo "$_name=${VM_PATHS[$_i]}"
    _i=$((_i + 1))
  done
  exit 0
fi

# ---------------------------------------------------------------- the cells: a VM in an ORC mode

CELL_NAMES=()
CELL_VMS=()
CELL_MODES=()
BUILT_HERE=0
VM_ORIGINS=()
add_cell() {
  CELL_NAMES+=("$1")
  CELL_VMS+=("$2")
  CELL_MODES+=("$3")
}
_i=0
for _name in "${VM_NAMES[@]}"; do
  if has_word "$BUILD" "$_name"; then
    BUILT_HERE=$((BUILT_HERE + 1))
    VM_ORIGINS+=("built here, commit $COMMIT")
  else
    VM_ORIGINS+=("not built here, settings not checked; it says: $(version_of "${VM_PATHS[$_i]}")")
  fi
  if [ "$_name" = "$BASELINE" ]; then add_cell "$_name" "${VM_PATHS[$_i]}" none; BASELINE_VM="${VM_PATHS[$_i]}"; fi
  _i=$((_i + 1))
done
_i=0
for _name in "${VM_NAMES[@]}"; do
  if [ "$_name" != "$BASELINE" ]; then
    if find_plugin "${VM_PATHS[$_i]}" LLVMOrcPlugin >/dev/null; then
      for _mode in $(split_list "$ORC_MODES"); do
        if [ "$_mode" = none ]; then
          add_cell "$_name" "${VM_PATHS[$_i]}" none
        else
          add_cell "$_name+$_mode" "${VM_PATHS[$_i]}" "$_mode"
        fi
      done
    else
      add_cell "$_name" "${VM_PATHS[$_i]}" none
    fi
  fi
  _i=$((_i + 1))
done

RUNS="$WORK/runs"
mkdir -p "$RUNS/micro" "$RUNS/apps"
_i=0
while [ "$_i" -lt "${#CELL_NAMES[@]}" ]; do
  printf '%s\t%s\t%s\n' "${CELL_NAMES[$_i]}" "${CELL_VMS[$_i]}" "${CELL_MODES[$_i]}"
  _i=$((_i + 1))
done >"$RUNS/cells.tsv"
split_list "$PARTS" >"$RUNS/parts"

# The indices of the cells in a round: the even rounds go backwards
cells_of_round() {
  if [ $(($1 % 2)) -eq 1 ]; then
    awk '{ print NR - 1 }' "$RUNS/cells.tsv"
  else
    awk '{ print NR - 1 }' "$RUNS/cells.tsv" | sort -rn
  fi
}

# The variables of an ORC mode, comma-separated
mode_env() {
  case "$1" in
    none) echo PHARO_LLVM_ORC=0 ;;
    idle) echo PHARO_LLVM_ORC_IDLE=1 ;;
  esac
}

# ---------------------------------------------------------------- the microbenchmarks

run_micro() { # <benchmark> <cell index> <round> <cpus>
  local name="${CELL_NAMES[$2]}" mode="${CELL_MODES[$2]}" vm="${CELL_VMS[$2]}" out dir rc=0 vars pin=()
  out="$RUNS/micro/r$3.$1.$name"
  dir="$WORK/tmp/r$3.$1.$name"
  vars="$(mode_env "$mode")"
  if [ -n "$4" ]; then pin=(taskset -c "$4"); fi
  copy_image "$IMAGE" "$dir" bench
  mkdir -p "$dir/tmp"
  (cd "$dir" && run_with_timeout "$RUN_TIMEOUT" \
    env ${vars:+"$vars"} TMPDIR="$dir/tmp" PHARO_LLVM_ORC_CACHE_DIR="$dir/orc-cache" \
      BENCH="$1" BENCH_MODE="$mode" BENCH_SAMPLES="$SAMPLES" ${pin[@]+"${pin[@]}"} \
      "$vm" --headless bench.image --no-default-preferences st "$BENCH_DIR/run-bench.st" --quit
  ) </dev/null >"$out.out" 2>"$out.err" || rc=$?
  rm -rf "$dir"
  if [ "$rc" -ne 0 ] || ! grep -q '^RESULT' "$out.out"; then
    say "FAILED: $1 on $name, round $3 (exit status $rc): $out.err"
    tail -n 5 "$out.err" >&2 || true
    # a VM may crash after its result, as it quits: that is a failure too
    echo "$1, $name, round $3: exit status $rc ($out.err)" >>"$RUNS/failures"
  fi
}

# A lane: every VM and round of its benchmarks, one after the other
micro_lane() { # <lane>
  local round cell benchmark cpus="${LANE_CPUS[$1]:-}"
  for round in $(seq 1 "$ROUNDS"); do
    for benchmark in $(awk -v lane="$1" -v lanes="$LANES" '(NR - 1) % lanes == lane' "$RUNS/benchmarks"); do
      for cell in $(cells_of_round "$round"); do
        run_micro "$benchmark" "$cell" "$round" "$cpus"
      done
    done
  done
}

if has_word "$PARTS" micro; then
  copy_image "$IMAGE" "$WORK/tmp/list" bench
  (cd "$WORK/tmp/list" && BENCH=list PHARO_LLVM_ORC=0 logged "the list of the microbenchmarks" "$WORK/logs/list.log" \
    run_with_timeout "$RUN_TIMEOUT" "$BASELINE_VM" --headless bench.image --no-default-preferences \
    st "$BENCH_DIR/run-bench.st" --quit) </dev/null || exit 1
  rm -rf "$WORK/tmp/list"
  tr -d '\r' <"$WORK/logs/list.log" | sed -n 's/^LIST //p' >"$RUNS/benchmarks"
  [ -s "$RUNS/benchmarks" ] || die "run-bench.st listed no benchmark (log: $WORK/logs/list.log)"
  if [ -n "$BENCHMARKS" ]; then
    for _name in $(split_list "$BENCHMARKS"); do
      grep -qx "$_name" "$RUNS/benchmarks" ||
        bad_usage "--benchmarks: no '$_name' among: $(paste -sd, - <"$RUNS/benchmarks")"
    done
    split_list "$BENCHMARKS" >"$RUNS/benchmarks"
  fi
  say "$(wc -l <"$RUNS/benchmarks" | tr -d ' ') microbenchmarks x ${#CELL_NAMES[@]} cells x $ROUNDS rounds in $LANES lanes ($CPU_NOTE)..."
  _start=$SECONDS
  _lane=0
  while [ "$_lane" -lt "$LANES" ]; do
    micro_lane "$_lane" &
    PIDS+=("$!")
    _lane=$((_lane + 1))
  done
  wait_all || die "a lane of the microbenchmarks stopped"
  say "microbenchmarks done in $((SECONDS - _start)) s"
fi

# ---------------------------------------------------------------- the applications

SKIP=()
for _part in apps kernels edges; do has_word "$PARTS" "$_part" || SKIP+=("--skip-$_part"); done
if [ "${#SKIP[@]}" -lt 3 ]; then
  HOST_ARGS=()
  if [ -n "$HOST_VM" ]; then HOST_ARGS+=(--host-vm "$HOST_VM"); fi
  if [ -n "$HOST_IMAGE" ]; then HOST_ARGS+=(--host-image "$HOST_IMAGE"); fi
  PIN=()
  if [ "${#LANE_CPUS[@]}" -gt 0 ]; then PIN=(taskset -c "${LANE_CPUS[0]}"); fi
  for _round in $(seq 1 "$ROUNDS"); do
    CELL_ARGS=()
    for _cell in $(cells_of_round "$_round"); do
      case "${CELL_MODES[$_cell]}" in kernel|adaptive) continue ;; esac
      _vars="$(mode_env "${CELL_MODES[$_cell]}")"
      _cache="$WORK/tmp/orc-cache.r$_round.${CELL_NAMES[$_cell]}"
      CELL_ARGS+=(--cell "${CELL_NAMES[$_cell]}=${CELL_VMS[$_cell]}::$IMAGE::env=${_vars:+$_vars,}PHARO_LLVM_ORC_CACHE_DIR=$_cache")
    done
    say "run-m6-bench.sh, round $_round of $ROUNDS..."
    logged "run-m6-bench.sh, round $_round," "$WORK/logs/m6-r$_round.log" \
      ${PIN[@]+"${PIN[@]}"} bash "$SCRIPT_DIR/run-m6-bench.sh" "${CELL_ARGS[@]}" ${SKIP[@]+"${SKIP[@]}"} \
      --keep-going --corpus-vm "$BASELINE_VM" --corpus-image "$IMAGE" \
      --iterations "$ITERATIONS" --warmup "$WARMUP" --timeout "$RUN_TIMEOUT" \
      --llvm-st "$LLVM_ST" ${HOST_ARGS[@]+"${HOST_ARGS[@]}"} \
      --json-out "$RUNS/apps/r$_round.json" --markdown-out "$RUNS/apps/r$_round.md" </dev/null &
    PIDS+=("$!")
    # the report says what is missing or different, and this which VM failed
    wait_all || { grep -E '^(ERROR|M6 [A-Z]+ ERROR|METACELLO LOAD ERROR): ' "$WORK/logs/m6-r$_round.log" || true; } |
      while IFS= read -r _line; do
        _line="${_line#ERROR: }"
        echo "run-m6-bench.sh, round $_round: ${_line%:} ($WORK/logs/m6-r$_round.log)"
      done >>"$RUNS/failures"
  done
fi

# ---------------------------------------------------------------- the table

{
  # the commit of this tree is that of the VMs built here only
  case "$BUILT_HERE" in
    0) echo "### $BASELINE and the hybrid LLVM VM, not built here" ;;
    "${#VM_NAMES[@]}") echo "### $BASELINE and the hybrid LLVM VM, commit $COMMIT" ;;
    *) echo "### $BASELINE and the hybrid LLVM VM, commit $COMMIT ($BUILD) and VMs not built here" ;;
  esac
  echo
  echo "- $(date '+%Y-%m-%d'), $(sed -n 's/^model name[[:space:]]*: //p' /proc/cpuinfo 2>/dev/null | sed -n 1p || true) $(uname -sm)"
  if [ -n "$BUILD" ]; then
    echo "- built here: $BUILD, all with $("$CLANG" --version | sed -n 1p) and the same features"
  fi
  if [ "$NEEDS_LLVM_ST" -eq 1 ]; then
    _what=""
    if [ "$BUILT_HERE" -gt 0 ] && [ "$BUILD" != cog ]; then _what="the AOT code of the hybrids built here"; fi
    if [ "${#SKIP[@]}" -lt 3 ]; then _what="${_what:+$_what and }the workloads of run-m6-bench.sh"; fi
    echo "- llvm.st: \`$LLVM_ST\`, commit $LLVM_ST_COMMIT, for $_what"
  fi
  echo "- image: \`$IMAGE\`"
  _i=0
  for _name in "${VM_NAMES[@]}"; do
    echo "- VM $_name: ${VM_ORIGINS[$_i]}"
    _i=$((_i + 1))
  done
  while IFS="$(printf '\t')" read -r _name _vm _mode; do
    echo "- $_name: \`$_vm\`, ORC mode $_mode"
  done <"$RUNS/cells.tsv"
  _what="$ROUNDS rounds, the even ones in the opposite order"
  if has_word "$PARTS" micro; then
    _what="$_what; $SAMPLES samples of a microbenchmark a round, $LANES at the same time"
  fi
  if [ "${#SKIP[@]}" -lt 3 ]; then _what="$_what; $ITERATIONS iterations of run-m6-bench.sh a round"; fi
  echo "- $_what; $CPU_NOTE"
} >"$RUNS/header.md"

copy_image "${HOST_IMAGE:-$IMAGE}" "$WORK/tmp/report" report
_rc=0
(cd "$WORK/tmp/report" && CMP_DIR="$RUNS" CMP_ROUNDS="$ROUNDS" PHARO_LLVM_ORC=0 run_with_timeout "$RUN_TIMEOUT" \
  "${HOST_VM:-$BASELINE_VM}" --headless report.image --no-default-preferences \
  st "$BENCH_DIR/report.st" --quit) </dev/null >"$WORK/logs/report.log" 2>&1 || _rc=$?
rm -rf "$WORK/tmp/report"
if [ ! -s "$RUNS/report.md" ] || { [ "$_rc" -ne 0 ] && [ "$_rc" -ne 3 ]; }; then
  tail -n 25 "$WORK/logs/report.log" >&2 || true
  die "report.st failed (exit status $_rc); the results are in $RUNS"
fi
cp "$RUNS/report.md" "$RUNS/samples.tsv" "$WORK/"
cat "$WORK/report.md"
say "table: $WORK/report.md, every sample: $WORK/samples.tsv, logs: $WORK/logs"
if [ "$_rc" -ne 0 ]; then
  echo "ERROR: runs failed, or results are missing or different: see the problems under the table" >&2
  exit 1
fi
