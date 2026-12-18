#!/usr/bin/env sh
# run-sim-c-diff.sh - Zero-Python C-vs-Smalltalk Simulator Differential Driver
#                     for Option 3 Slang (`src/llvmir/src/bytecodes.c` vs
#                     `LLVMIRBytecodeSimulator`, powered by `llvm.st`
#                     `LLVMSimCDiffCaseBuilder`, `LLVMSimCDiffCMockEmitter`,
#                     and `LLVMSimCDiffHarness`).
#
# Copies VMMaker.image into a disposable /tmp working directory so checked-in
# or build-tree images are never mutated, generates 559 deterministic Spur64
# differential test cases covering all 126 bc_* handlers + standalone 63-intrinsic
# C mock (no LTO), runs LLVMIRBytecodeSimulator + clang -O2 (prod) + clang -O0
# ASan+UBSan (-fsanitize=address,undefined -fno-sanitize-recover=all), and verifies
# 1-for-1 parity + Design Invariant 3.

set -eu
CDPATH=""
export LC_ALL=C

usage() {
  cat <<'EOF'
Usage:
  scripts/run-sim-c-diff.sh [options]

Options:
  --seed <int>             PRNG seed for randomized edge cases (default: 1337)
  --rand-cases <int>       Number of randomized edge cases (default: 150 -> 559 total)
  --random-cases <int>     Alias for --rand-cases
  --bytecodes-c <path>     Path to bytecodes.c (default: src/llvmir/src/bytecodes.c)
  --clang <path>           Clang executable (env: LLVMIR_CLANG)
  --vm <path>              Pharo headless VM executable (env: LLVMIR_PHARO_VM)
  --image <path>           VMMaker.image path (env: LLVMIR_VMMAKER_IMAGE / LLVMIR_PHARO_IMAGE)
  --llvm-st <dir>          llvm.st repository root (env: LLVMIR_LLVM_ST_DIR / LLVM_ST_DIR)
  --no-ubsan               Skip the -O0 -ffp-contract=off -fsanitize=address,undefined C check
  --normalize-nan          Canonicalize NaN bit patterns across different CPU architectures
  --dump-cases <path>      Write generated cases.txt to <path> and exit 0
  --cases-file <path>      Use an existing cases.txt instead of generating
  --st-results <path>      Use pre-computed Smalltalk simulator results file
  --run-tests              Also run LLVMSimCDiffHarnessTest SUnit suite
  -h, --help               Show this help
EOF
}

run_with_timeout() {
  _secs="$1"
  shift
  if command -v timeout >/dev/null 2>&1; then
    timeout -k 10s "${_secs}s" "$@"
  elif command -v gtimeout >/dev/null 2>&1; then
    gtimeout -k 10s "${_secs}s" "$@"
  elif command -v perl >/dev/null 2>&1; then
    perl -MPOSIX=:sys_wait_h -e '
      my $secs = shift @ARGV;
      my $pid = fork();
      die "fork failed: $!" unless defined $pid;
      if ($pid == 0) {
        setpgrp(0, 0);
        exec @ARGV or exit 127;
      }
      my $timed_out = 0;
      my $reaped = 0;
      local $SIG{ALRM} = sub {
        $timed_out = 1;
        kill "TERM", -$pid, $pid;
        for (1..50) {
          if (waitpid($pid, WNOHANG) != 0) { $reaped = 1; last; }
          select(undef, undef, undef, 0.2);
        }
        kill "KILL", -$pid, $pid unless $reaped;
      };
      alarm($secs);
      waitpid($pid, 0) unless $reaped;
      alarm(0);
      exit 124 if $timed_out;
      exit(128 + ($? & 127)) if ($? & 127);
      exit($? >> 8);
    ' "$_secs" "$@"
  else
    "$@"
  fi
}

abs_path() {
  _p="$1"
  _dir="$(cd "$(dirname "$_p")" && pwd)"
  printf '%s/%s\n' "$_dir" "$(basename "$_p")"
}

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

SEED="1337"
RAND_CASES="150"
BYTECODES_C="${REPO_ROOT}/src/llvmir/src/bytecodes.c"
CLANG_BIN="${LLVMIR_CLANG:-}"
PHARO_VM="${LLVMIR_PHARO_VM:-}"
PHARO_IMAGE="${LLVMIR_VMMAKER_IMAGE:-${LLVMIR_PHARO_IMAGE:-}}"
LLVM_ST="${LLVMIR_LLVM_ST_DIR:-${LLVM_ST_DIR:-}}"
NO_UBSAN=0
NORMALIZE_NAN=0
DUMP_CASES=""
CASES_FILE=""
ST_RESULTS=""
RUN_TESTS=0
PHARO_TIMEOUT="${LLVMIR_TIMEOUT:-300}"

while [ $# -gt 0 ]; do
  case "$1" in
    --*=*)
      _opt="${1%%=*}"
      _val="${1#*=}"
      shift
      set -- "$_opt" "$_val" "$@"
      ;;
    --seed)
      [ $# -ge 2 ] || { echo "ERROR: --seed requires an integer argument" >&2; exit 2; }
      SEED="$2"
      shift 2
      ;;
    --rand-cases|--random-cases)
      [ $# -ge 2 ] || { echo "ERROR: $1 requires an integer argument" >&2; exit 2; }
      RAND_CASES="$2"
      shift 2
      ;;
    --bytecodes-c)
      [ $# -ge 2 ] || { echo "ERROR: --bytecodes-c requires a file path" >&2; exit 2; }
      BYTECODES_C="$2"
      shift 2
      ;;
    --clang)
      [ $# -ge 2 ] || { echo "ERROR: --clang requires a path" >&2; exit 2; }
      CLANG_BIN="$2"
      shift 2
      ;;
    --vm)
      [ $# -ge 2 ] || { echo "ERROR: --vm requires a path" >&2; exit 2; }
      PHARO_VM="$2"
      shift 2
      ;;
    --image)
      [ $# -ge 2 ] || { echo "ERROR: --image requires a path" >&2; exit 2; }
      PHARO_IMAGE="$2"
      shift 2
      ;;
    --llvm-st)
      [ $# -ge 2 ] || { echo "ERROR: --llvm-st requires a directory path" >&2; exit 2; }
      LLVM_ST="$2"
      shift 2
      ;;
    --no-ubsan)
      NO_UBSAN=1
      shift
      ;;
    --normalize-nan)
      NORMALIZE_NAN=1
      shift
      ;;
    --dump-cases)
      [ $# -ge 2 ] || { echo "ERROR: --dump-cases requires an output path" >&2; exit 2; }
      DUMP_CASES="$2"
      shift 2
      ;;
    --cases-file)
      [ $# -ge 2 ] || { echo "ERROR: --cases-file requires an input path" >&2; exit 2; }
      CASES_FILE="$2"
      shift 2
      ;;
    --st-results)
      [ $# -ge 2 ] || { echo "ERROR: --st-results requires an input path" >&2; exit 2; }
      ST_RESULTS="$2"
      shift 2
      ;;
    --run-tests)
      RUN_TESTS=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "ERROR: unknown argument: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

case "$SEED" in
  ''|*[!0-9-]*)
    echo "ERROR: --seed must be an integer, got '$SEED'" >&2
    exit 2
    ;;
esac
case "$RAND_CASES" in
  ''|*[!0-9]*)
    echo "ERROR: --rand-cases must be a non-negative integer, got '$RAND_CASES'" >&2
    exit 2
    ;;
esac

# Auto-discover llvm.st repository (submodule first, then sibling ../llvm.st working copy)
if [ -z "$LLVM_ST" ]; then
  for _cand in \
    "${REPO_ROOT}/plugins/LLVMOrcPlugin/llvm.st" \
    "${REPO_ROOT}/../llvm.st"; do
    if [ -f "${_cand}/src/LLVM-VMBackend/LLVMSimCDiffHarness.class.st" ]; then
      LLVM_ST="$_cand"
      break
    fi
  done
fi
if [ -z "$LLVM_ST" ] || [ ! -f "${LLVM_ST}/src/LLVM-VMBackend/LLVMSimCDiffHarness.class.st" ]; then
  echo "ERROR: llvm.st repository (with src/LLVM-VMBackend/LLVMSimCDiffHarness.class.st) not found; pass --llvm-st DIR or set LLVMIR_LLVM_ST_DIR" >&2
  exit 1
fi
LLVM_ST_ABS="$(cd "$LLVM_ST" && pwd)"

find_vm_in_tree() {
  _tree="$1"
  for _c in \
    "${_tree}/vm/pharo" \
    "${_tree}/vm/Contents/MacOS/Pharo" \
    "${_tree}/vm/Pharo.app/Contents/MacOS/Pharo" \
    "${_tree}/vm/Debug/Pharo.app/Contents/MacOS/Pharo"; do
    if [ -f "$_c" ] && [ -x "$_c" ]; then
      printf '%s\n' "$_c"
      return 0
    fi
  done
  return 1
}

find_image_in_tree() {
  _tree="$1"
  for _c in \
    "${_tree}/image/VMMaker.image" \
    "${_tree}/image/Pharo.image"; do
    if [ -f "$_c" ] && [ -r "$_c" ]; then
      printf '%s\n' "$_c"
      return 0
    fi
  done
  return 1
}

# 1. Prefer a matched (VM, VMMaker.image) pair when neither was explicitly passed
if [ -z "$PHARO_VM" ] && [ -z "$PHARO_IMAGE" ]; then
  _best_ver=-1
  for _tree in \
    "${REPO_ROOT}/build-llvmir-stock/build/vmmaker" \
    "${REPO_ROOT}/build-wasm/host/build/vmmaker" \
    "${REPO_ROOT}/build-stackvm/build/vmmaker" \
    "${REPO_ROOT}/build/build/vmmaker"; do
    _vm_c="$(find_vm_in_tree "$_tree" || true)"
    _img_c="$(find_image_in_tree "$_tree" || true)"
    if [ -n "$_vm_c" ] && [ -n "$_img_c" ]; then
      _ver=0
      if [ -f "${_tree}/image/pharo.version" ]; then
        _ver="$(tr -dc '0-9' < "${_tree}/image/pharo.version" 2>/dev/null || printf '0')"
        [ -z "$_ver" ] && _ver=0
      fi
      if [ "$_ver" -gt "$_best_ver" ]; then
        _best_ver="$_ver"
        PHARO_VM="$_vm_c"
        PHARO_IMAGE="$_img_c"
      fi
    fi
  done
fi

# 2. If --image was passed without --vm, check sibling vm/ in the same tree first
if [ -z "$PHARO_VM" ] && [ -n "$PHARO_IMAGE" ] && [ -f "$PHARO_IMAGE" ]; then
  _img_abs="$(abs_path "$PHARO_IMAGE")"
  _parent_tree="$(dirname "$(dirname "$_img_abs")")"
  PHARO_VM="$(find_vm_in_tree "$_parent_tree" || true)"
fi

# 3. If --vm was passed without --image, walk up to locate sibling image/VMMaker.image
if [ -n "$PHARO_VM" ] && [ -x "$PHARO_VM" ] && [ -z "$PHARO_IMAGE" ]; then
  _vm_abs="$(abs_path "$PHARO_VM")"
  _probe="$(dirname "$_vm_abs")"
  for _s in 1 2 3 4 5 6; do
    _probe="$(dirname "$_probe")"
    if [ "$_probe" = "$REPO_ROOT" ] || [ "$_probe" = "/" ]; then
      break
    fi
    _img_c="$(find_image_in_tree "$_probe" || true)"
    if [ -n "$_img_c" ]; then
      PHARO_IMAGE="$_img_c"
      break
    fi
  done
fi

# 4. Fallback Pharo VM auto-discovery
if [ -z "$PHARO_VM" ]; then
  for _c in \
    "${REPO_ROOT}/build-llvmir-stock/build/vm/pharo" \
    "${REPO_ROOT}/build-llvmir-stock/build/vm/Debug/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build-llvmir-stock/build/vm/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build-wasm/host/build/vmmaker/vm/pharo" \
    "${REPO_ROOT}/build-stackvm/build/vmmaker/vm/pharo" \
    "${REPO_ROOT}/build/build/vmmaker/vm/pharo" \
    "${REPO_ROOT}/build/build/vmmaker/vm/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build/build/vmmaker/vm/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build/build/vm/pharo" \
    "${REPO_ROOT}/build/build/vm/Debug/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build/build/vm/Pharo.app/Contents/MacOS/Pharo"; do
    if [ -f "$_c" ] && [ -x "$_c" ]; then
      PHARO_VM="$_c"
      break
    fi
  done
fi
if [ -z "$PHARO_VM" ] || [ ! -f "$PHARO_VM" ] || [ ! -x "$PHARO_VM" ]; then
  echo "ERROR: Pharo VM executable not found; pass --vm PATH or set LLVMIR_PHARO_VM" >&2
  exit 1
fi
PHARO_VM_ABS="$(abs_path "$PHARO_VM")"

# 5. Fallback VMMaker.image auto-discovery
if [ -z "$PHARO_IMAGE" ]; then
  for _c in \
    "${REPO_ROOT}/build-wasm/host/build/vmmaker/image/VMMaker.image" \
    "${REPO_ROOT}/build-stackvm/build/vmmaker/image/VMMaker.image" \
    "${REPO_ROOT}/build/build/vmmaker/image/VMMaker.image" \
    "${REPO_ROOT}/build-wasm/host/vmmaker-image/VMMaker.image"; do
    if [ -f "$_c" ] && [ -r "$_c" ]; then
      PHARO_IMAGE="$_c"
      break
    fi
  done
fi
if [ -z "$PHARO_IMAGE" ] || [ ! -f "$PHARO_IMAGE" ] || [ ! -r "$PHARO_IMAGE" ]; then
  echo "ERROR: VMMaker.image not found; pass --image PATH or set LLVMIR_VMMAKER_IMAGE" >&2
  exit 1
fi
PHARO_IMAGE_ABS="$(abs_path "$PHARO_IMAGE")"

# Discover clang (required unless --dump-cases only)
discover_clang() {
  for _cand in clang clang-23 clang-22 clang-21 clang-20 clang-19 clang-18; do
    if command -v "$_cand" >/dev/null 2>&1; then
      _r="$(command -v "$_cand")"
      if [ -f "$_r" ] && [ -x "$_r" ]; then
        abs_path "$_r"
        return 0
      fi
    fi
  done
  for _dir in \
    "${HOME:-/.nonexistent}/.local/opt/llvm-23.1.7/bin" \
    "${HOME:-/.nonexistent}/.local/opt/llvm/bin" \
    "/opt/homebrew/opt/llvm/bin" \
    "/usr/local/opt/llvm/bin" \
    "/usr/lib/llvm-23/bin" \
    "/usr/lib/llvm-22/bin" \
    "/usr/lib/llvm-21/bin" \
    "/usr/lib/llvm-20/bin" \
    "/usr/lib/llvm-19/bin" \
    "/usr/lib/llvm-18/bin"; do
    [ -d "$_dir" ] || continue
    for _cand in clang clang-23 clang-22 clang-21 clang-20 clang-19 clang-18; do
      if [ -f "${_dir}/${_cand}" ] && [ -x "${_dir}/${_cand}" ]; then
        abs_path "${_dir}/${_cand}"
        return 0
      fi
    done
  done
  return 1
}

if [ -z "$DUMP_CASES" ]; then
  if [ -n "$CLANG_BIN" ]; then
    case "$CLANG_BIN" in
      */*) ;;
      *)
        if command -v "$CLANG_BIN" >/dev/null 2>&1; then
          CLANG_BIN="$(command -v "$CLANG_BIN")"
        fi
        ;;
    esac
  else
    CLANG_BIN="$(discover_clang || true)"
  fi
  if [ -z "$CLANG_BIN" ] || [ ! -f "$CLANG_BIN" ] || [ ! -x "$CLANG_BIN" ]; then
    echo "ERROR: clang not found; pass --clang PATH or set LLVMIR_CLANG" >&2
    exit 1
  fi
  CLANG_BIN="$(abs_path "$CLANG_BIN")"

  if [ ! -f "$BYTECODES_C" ] || [ ! -r "$BYTECODES_C" ]; then
    echo "ERROR: bytecodes.c not found or unreadable: $BYTECODES_C" >&2
    exit 1
  fi
  BYTECODES_C="$(abs_path "$BYTECODES_C")"
fi

if [ -n "$CASES_FILE" ]; then
  if [ ! -f "$CASES_FILE" ] || [ ! -r "$CASES_FILE" ]; then
    echo "ERROR: --cases-file not found or unreadable: $CASES_FILE" >&2
    exit 2
  fi
  CASES_FILE="$(abs_path "$CASES_FILE")"
fi

if [ -n "$ST_RESULTS" ]; then
  if [ ! -f "$ST_RESULTS" ] || [ ! -r "$ST_RESULTS" ]; then
    echo "ERROR: --st-results not found or unreadable: $ST_RESULTS" >&2
    exit 2
  fi
  ST_RESULTS="$(abs_path "$ST_RESULTS")"
fi

TMP_BASE="${TMPDIR:-/tmp}"
while [ "$TMP_BASE" != "/" ] && [ "${TMP_BASE%/}" != "$TMP_BASE" ]; do
  TMP_BASE="${TMP_BASE%/}"
done

WORK_DIR=""
cleanup() {
  _rc=$?
  if [ -n "$WORK_DIR" ] && [ -d "$WORK_DIR" ]; then
    rm -rf "$WORK_DIR" 2>/dev/null || true
  fi
  return "$_rc"
}
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM
trap 'cleanup' EXIT

if [ "$TMP_BASE" = "/" ]; then
  WORK_DIR="$(mktemp -d "/llvmir-sim-c-diff.XXXXXX")"
else
  WORK_DIR="$(mktemp -d "${TMP_BASE}/llvmir-sim-c-diff.XXXXXX")"
fi

ST_IMG_DIR="${WORK_DIR}/st_img"
mkdir -p "$ST_IMG_DIR"
IMG_DIR="$(cd "$(dirname "$PHARO_IMAGE_ABS")" && pwd)"
IMG_BASE="$(basename "$PHARO_IMAGE_ABS")"
IMG_STEM="${IMG_BASE%.image}"
cp "$PHARO_IMAGE_ABS" "${ST_IMG_DIR}/VMMaker.image"
chmod u+w "${ST_IMG_DIR}/VMMaker.image" 2>/dev/null || true
if [ -f "${IMG_DIR}/${IMG_STEM}.changes" ]; then
  cp "${IMG_DIR}/${IMG_STEM}.changes" "${ST_IMG_DIR}/VMMaker.changes"
  chmod u+w "${ST_IMG_DIR}/VMMaker.changes" 2>/dev/null || true
fi
if [ -f "${IMG_DIR}/pharo.version" ]; then
  cp "${IMG_DIR}/pharo.version" "${ST_IMG_DIR}/pharo.version"
fi
for _src in "${IMG_DIR}"/*.sources; do
  if [ -f "$_src" ]; then
    ln -sf "$_src" "${ST_IMG_DIR}/$(basename "$_src")"
  fi
done

if [ -n "$DUMP_CASES" ]; then
  mkdir -p "$(dirname "$DUMP_CASES")"
  CASES_OUT_PATH="$(abs_path "$DUMP_CASES")"
else
  CASES_OUT_PATH="${WORK_DIR}/cases.txt"
fi
MOCK_C_PATH="${WORK_DIR}/c_mock.c"
ST_OUT_PATH="${WORK_DIR}/st_results.txt"

PREPARE_ST="${WORK_DIR}/prepare_and_sim.st"
cat > "$PREPARE_ST" <<'SMALLTALK_PREPARE'
| env llvmStDir loadTonel harness opts skipSt dumpOnly runTests count |
env := OSEnvironment current.
[
  MCCacheRepository uniqueInstance directory:
    (FileLocator imageDirectory / 'package-cache') ensureCreateDirectory.
  loadTonel := [ :fileRef |
    | defs loader |
    fileRef exists ifFalse: [ self error: 'Missing Tonel file: ' , fileRef fullName ].
    defs := fileRef readStreamDo: [ :rs | TonelParser parseStream: rs ].
    loader := MCPackageLoader new.
    defs do: [ :d | loader addDefinition: d ].
    loader load.
    defs do: [ :d |
      d isClassDefinition ifTrue: [
        | cls |
        cls := Smalltalk globals at: d className ifAbsent: [ nil ].
        (cls notNil and: [ cls class includesSelector: #initialize ]) ifTrue: [
          cls initialize ] ] ] ].

  llvmStDir := (env at: 'SIM_DIFF_LLVM_ST') asFileReference.
  (Smalltalk globals includesKey: #LLVMSimCDiffHarness) ifFalse: [
    #(
      'LLVMSimCDiffCaseBuilder.class.st'
      'LLVMSimCDiffCMockEmitter.class.st'
      'LLVMSimCDiffHarness.class.st'
    ) do: [ :fn | loadTonel value: (llvmStDir / 'src' / 'LLVM-VMBackend' / fn) ] ].

  harness := Smalltalk globals at: #LLVMSimCDiffHarness.
  dumpOnly := (env at: 'SIM_DIFF_DUMP_ONLY' ifAbsent: [ '0' ]) = '1'.
  skipSt := (env at: 'SIM_DIFF_SKIP_ST' ifAbsent: [ '0' ]) = '1'.
  runTests := (env at: 'SIM_DIFF_RUN_TESTS' ifAbsent: [ '0' ]) = '1'.

  runTests ifTrue: [
    | testCls testRes |
    (Smalltalk globals includesKey: #LLVMSimCDiffHarnessTest) ifFalse: [
      loadTonel value: (llvmStDir / 'src' / 'LLVM-VMBackend-Tests' / 'LLVMSimCDiffHarnessTest.class.st') ].
    testCls := Smalltalk globals at: #LLVMSimCDiffHarnessTest.
    testRes := testCls buildSuite run.
    Stdio stdout
      nextPutAll: 'LLVMSimCDiffHarnessTest: ' , testRes runCount asString , ' run, '
        , testRes passedCount asString , ' passed, '
        , testRes failureCount asString , ' failures, '
        , testRes errorCount asString , ' errors';
      lf; flush.
    testRes hasPassed ifFalse: [
      testRes failures do: [ :f | Stdio stderr nextPutAll: '  FAIL: ' , f printString; lf ].
      testRes errors do: [ :e | Stdio stderr nextPutAll: '  ERROR: ' , e printString; lf ].
      Stdio stderr flush.
      Smalltalk exit: 1 ] ].

  opts := Dictionary new
    at: #repoRoot put: (env at: 'SIM_DIFF_REPO_ROOT');
    at: #casesOutPath put: (env at: 'SIM_DIFF_CASES_OUT');
    at: #mockOutPath put: (env at: 'SIM_DIFF_MOCK_OUT');
    at: #stResultsOutPath put: (env at: 'SIM_DIFF_ST_OUT');
    at: #seed put: (env at: 'SIM_DIFF_SEED') asInteger;
    at: #randCases put: (env at: 'SIM_DIFF_RAND_CASES') asInteger;
    at: #existingCasesPath put: (env at: 'SIM_DIFF_EXISTING_CASES' ifAbsent: [ '' ]);
    at: #skipStRun put: skipSt;
    at: #dumpCasesOnly put: dumpOnly;
    yourself.

  count := harness runPreparePhaseWithOptions: opts.
  dumpOnly ifTrue: [
    Stdio stdout
      nextPutAll: 'Wrote ' , count asString , ' differential cases (126/126 handlers) -> '
        , (env at: 'SIM_DIFF_CASES_OUT');
      lf; flush.
    Smalltalk snapshot: false andQuit: true ].

  Smalltalk snapshot: true andQuit: true
] on: Error do: [ :ex |
  | stack |
  Stdio stderr nextPutAll: 'SIM_DIFF_PREPARE_ERROR: ' , ex description asString; lf.
  stack := ex signalerContext stack.
  (stack first: (25 min: stack size)) do: [ :ctx |
    Stdio stderr nextPutAll: '  '; nextPutAll: ctx printString; lf ].
  Stdio stderr flush.
  Smalltalk exit: 1 ].
SMALLTALK_PREPARE

SKIP_ST_FLAG=0
[ -n "$ST_RESULTS" ] && SKIP_ST_FLAG=1
DUMP_ONLY_FLAG=0
[ -n "$DUMP_CASES" ] && DUMP_ONLY_FLAG=1

(
  cd "$ST_IMG_DIR"
  PHARO_VM_REPO_ROOT="$REPO_ROOT" \
  SIM_DIFF_REPO_ROOT="$REPO_ROOT" \
  SIM_DIFF_LLVM_ST="$LLVM_ST_ABS" \
  SIM_DIFF_CASES_OUT="$CASES_OUT_PATH" \
  SIM_DIFF_MOCK_OUT="$MOCK_C_PATH" \
  SIM_DIFF_ST_OUT="$ST_OUT_PATH" \
  SIM_DIFF_SEED="$SEED" \
  SIM_DIFF_RAND_CASES="$RAND_CASES" \
  SIM_DIFF_EXISTING_CASES="$CASES_FILE" \
  SIM_DIFF_SKIP_ST="$SKIP_ST_FLAG" \
  SIM_DIFF_DUMP_ONLY="$DUMP_ONLY_FLAG" \
  SIM_DIFF_RUN_TESTS="$RUN_TESTS" \
    run_with_timeout "$PHARO_TIMEOUT" \
      "$PHARO_VM_ABS" --headless "${ST_IMG_DIR}/VMMaker.image" --no-default-preferences \
      st "$PREPARE_ST"
)

if [ "$DUMP_ONLY_FLAG" -eq 1 ]; then
  exit 0
fi

ACTIVE_CASES_PATH="$CASES_OUT_PATH"
[ -n "$CASES_FILE" ] && ACTIVE_CASES_PATH="$CASES_FILE"
ACTIVE_ST_RESULTS="$ST_OUT_PATH"
[ -n "$ST_RESULTS" ] && ACTIVE_ST_RESULTS="$ST_RESULTS"

INC_DIR="${REPO_ROOT}/src/llvmir/include"
C_PROD_RESULTS="${WORK_DIR}/c_prod_results.txt"
C_UBSAN_RESULTS=""

# 1. Production C compilation & execution (-O2, separate TUs, no LTO)
"$CLANG_BIN" -O2 -ffreestanding -ffp-contract=off -fno-inline-functions -fno-stack-protector \
  -Wall -Wextra -Werror -I "$INC_DIR" \
  -c "$BYTECODES_C" -o "${WORK_DIR}/bytecodes_prod.o"
"$CLANG_BIN" -O2 -ffp-contract=off -fno-inline-functions -fno-stack-protector \
  -Wall -Wextra -Werror -I "$INC_DIR" \
  -c "$MOCK_C_PATH" -o "${WORK_DIR}/mock_prod.o"
"$CLANG_BIN" "${WORK_DIR}/bytecodes_prod.o" "${WORK_DIR}/mock_prod.o" \
  -o "${WORK_DIR}/sim_diff_prod"
run_with_timeout 60 "${WORK_DIR}/sim_diff_prod" "$ACTIVE_CASES_PATH" "$C_PROD_RESULTS"

# 2. ASan+UBSan C compilation & execution (-O0 -fsanitize=address,undefined -fno-sanitize-recover=all; fails hard unless --no-ubsan)
if [ "$NO_UBSAN" -eq 0 ]; then
  C_UBSAN_RESULTS="${WORK_DIR}/c_ubsan_results.txt"
  if ! "$CLANG_BIN" -O0 -ffreestanding -ffp-contract=off -fno-inline-functions -fno-stack-protector \
         -fsanitize=address,undefined -fno-sanitize-recover=all \
         -Wall -Wextra -Werror -I "$INC_DIR" \
         -c "$BYTECODES_C" -o "${WORK_DIR}/bytecodes_ubsan.o"; then
    echo "ERROR: ASan+UBSan compilation of bytecodes.c failed with ${CLANG_BIN} (pass --no-ubsan explicitly to skip sanitizer gate)" >&2
    exit 1
  fi
  if ! "$CLANG_BIN" -O0 -ffp-contract=off -fno-inline-functions -fno-stack-protector \
         -fsanitize=address,undefined -fno-sanitize-recover=all \
         -Wall -Wextra -Werror -I "$INC_DIR" \
         -c "$MOCK_C_PATH" -o "${WORK_DIR}/mock_ubsan.o"; then
    echo "ERROR: ASan+UBSan compilation of c_mock.c failed with ${CLANG_BIN} (pass --no-ubsan explicitly to skip sanitizer gate)" >&2
    exit 1
  fi
  if ! "$CLANG_BIN" -fsanitize=address,undefined -fno-sanitize-recover=all \
         "${WORK_DIR}/bytecodes_ubsan.o" "${WORK_DIR}/mock_ubsan.o" \
         -o "${WORK_DIR}/sim_diff_ubsan"; then
    echo "ERROR: ASan+UBSan link failed with ${CLANG_BIN} (pass --no-ubsan explicitly to skip sanitizer gate)" >&2
    exit 1
  fi
  ASAN_OPTIONS="detect_leaks=0:halt_on_error=1" \
  UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1" \
    run_with_timeout 60 "${WORK_DIR}/sim_diff_ubsan" "$ACTIVE_CASES_PATH" "$C_UBSAN_RESULTS"
fi

# 3. 1-for-1 Differential Comparison & Design Invariant 3 Check in Smalltalk
VERIFY_ST="${WORK_DIR}/verify_diff.st"
cat > "$VERIFY_ST" <<'SMALLTALK_VERIFY'
| env harness res errors caseCount covered handlerCount hasUbsan sanMsg randCases seed |
env := OSEnvironment current.
[
  harness := Smalltalk globals at: #LLVMSimCDiffHarness.
  res := harness runVerifyPhaseWithOptions: (Dictionary new
    at: #repoRoot put: (env at: 'SIM_DIFF_REPO_ROOT');
    at: #casesPath put: (env at: 'SIM_DIFF_CASES_PATH');
    at: #cProdResultsPath put: (env at: 'SIM_DIFF_C_PROD');
    at: #cUbsanResultsPath put: (env at: 'SIM_DIFF_C_UBSAN' ifAbsent: [ '' ]);
    at: #stResultsPath put: (env at: 'SIM_DIFF_ST_RES');
    at: #normalizeNan put: ((env at: 'SIM_DIFF_NORM_NAN' ifAbsent: [ '0' ]) = '1');
    yourself).
  errors := res at: #errors.
  caseCount := res at: #caseCount.
  covered := res at: #coveredCount.
  handlerCount := res at: #handlerCount.
  hasUbsan := res at: #hasUbsan.
  errors isEmpty ifFalse: [
    Stdio stderr
      nextPutAll: 'SIM_C_DIFF FAILED: ' , errors size asString , ' mismatch(es) across '
        , caseCount asString , ' cases:';
      lf.
    (errors first: (25 min: errors size)) do: [ :err |
      Stdio stderr nextPutAll: '  ' , err; lf ].
    Stdio stderr flush.
    Smalltalk exit: 1 ].
  sanMsg := hasUbsan ifTrue: [ ' + C-ASan+UBSan(-O0)' ] ifFalse: [ '' ].
  randCases := env at: 'SIM_DIFF_RAND_CASES'.
  seed := env at: 'SIM_DIFF_SEED'.
  Stdio stdout
    nextPutAll: 'SIM_C_DIFF PASS: ' , caseCount asString , '/' , caseCount asString
      , ' cases (' , covered asString , '/' , handlerCount asString , ' handlers + '
      , randCases , ' rand seed=' , seed , ') 1-for-1 identical between C-O2'
      , sanMsg , ' and LLVMIRBytecodeSimulator (0 mismatches, Invariant 3 OK).';
    lf; flush.
  Smalltalk snapshot: false andQuit: true
] on: Error do: [ :ex |
  | stack |
  Stdio stderr nextPutAll: 'SIM_DIFF_VERIFY_ERROR: ' , ex description asString; lf.
  stack := ex signalerContext stack.
  (stack first: (25 min: stack size)) do: [ :ctx |
    Stdio stderr nextPutAll: '  '; nextPutAll: ctx printString; lf ].
  Stdio stderr flush.
  Smalltalk exit: 1 ].
SMALLTALK_VERIFY

VERIFY_OUT_LOG="${WORK_DIR}/verify_out.log"
VERIFY_RC=0
(
  cd "$ST_IMG_DIR"
  SIM_DIFF_REPO_ROOT="$REPO_ROOT" \
  SIM_DIFF_CASES_PATH="$ACTIVE_CASES_PATH" \
  SIM_DIFF_C_PROD="$C_PROD_RESULTS" \
  SIM_DIFF_C_UBSAN="$C_UBSAN_RESULTS" \
  SIM_DIFF_ST_RES="$ACTIVE_ST_RESULTS" \
  SIM_DIFF_NORM_NAN="$NORMALIZE_NAN" \
  SIM_DIFF_RAND_CASES="$RAND_CASES" \
  SIM_DIFF_SEED="$SEED" \
    run_with_timeout "$PHARO_TIMEOUT" \
      "$PHARO_VM_ABS" --headless "${ST_IMG_DIR}/VMMaker.image" --no-default-preferences \
      st "$VERIFY_ST"
) >"$VERIFY_OUT_LOG" || VERIFY_RC=$?

cat "$VERIFY_OUT_LOG"
if [ "$VERIFY_RC" -ne 0 ]; then
  exit "$VERIFY_RC"
fi
if ! grep -Fq "SIM_C_DIFF PASS:" "$VERIFY_OUT_LOG"; then
  echo "ERROR: run-sim-c-diff.sh verify phase exited 0 without mandatory 'SIM_C_DIFF PASS:' marker" >&2
  exit 1
fi
