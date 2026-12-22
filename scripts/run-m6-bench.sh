#!/usr/bin/env bash
# run-m6-bench.sh - Zero-Python, Pharo-native Milestone M6/M7/M8 real-world
#                   benchmark, SHA-256 output-parity gate, bailout/guard edge
#                   verification, and Pass 2 JIT / Pass 3 AOT telemetry driver
#                   (`LLVMM6BenchmarkSuite` in `llvm.st`).
#
# Runs every cell on an isolated disposable copy of its `.image`/`.changes` so
# input images are never mutated, enforces strict SHA-256 deterministic output
# parity across all cells (exiting non-zero on any mismatch), and emits Markdown
# and optional JSON reports.
#
# Usage:
#   scripts/run-m6-bench.sh \
#     --cell "NAME=VM_PATH::IMAGE_PATH[::wasm][::env=K=V,K2=V2]" \
#     [--cell ...] \
#     [--corpus-vm <native_vm>] \
#     [--corpus-image <image>] \
#     [--corpus-size 33000] \
#     [--warmup 1] \
#     [--iterations 5] \
#     [--skip-apps] \
#     [--skip-kernels] \
#     [--skip-edges] \
#     [--stats] \
#     [--keep-going] \
#     [--json-out <report.json>] \
#     [--markdown-out <report.md>] \
#     [--timeout 600] \
#     [--host-vm <pharo_vm>] \
#     [--host-image <pharo_image>] \
#     [--llvm-st <llvm.st_repo_dir>]

set -euo pipefail
CDPATH=""
export LC_ALL=C

run_with_timeout() {
  local secs="$1"
  shift
  if command -v timeout >/dev/null 2>&1; then
    timeout -k 10s "${secs}s" "$@"
  elif command -v gtimeout >/dev/null 2>&1; then
    gtimeout -k 10s "${secs}s" "$@"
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
    ' "$secs" "$@"
  else
    "$@"
  fi
}

abs_path() {
  local p="$1"
  local dir
  dir="$(cd "$(dirname "$p")" && pwd)"
  printf '%s/%s\n' "$dir" "$(basename "$p")"
}

hash_stdin() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum | awk '{print $1}'
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 | awk '{print $1}'
  elif command -v openssl >/dev/null 2>&1; then
    openssl dgst -sha256 | awk '{print $NF}'
  else
    cksum | awk '{print $1 "-" $2}'
  fi
}

hash_file() {
  local f="$1"
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$f" | awk '{print $1}'
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$f" | awk '{print $1}'
  elif command -v openssl >/dev/null 2>&1; then
    openssl dgst -sha256 "$f" | awk '{print $NF}'
  else
    cksum "$f" | awk '{print $1 "-" $2}'
  fi
}

discover_node_binary() {
  if [ -n "${NODE:-}" ] && [ -x "${NODE}" ]; then
    printf '%s\n' "${NODE}"
    return 0
  fi
  if command -v node >/dev/null 2>&1; then
    command -v node
    return 0
  fi
  local nvm_root="${NVM_DIR:-${HOME:-/.nonexistent}/.nvm}"
  local best=""
  if [ -d "${nvm_root}/versions/node" ]; then
    local cand
    for cand in "${nvm_root}"/versions/node/*/bin/node; do
      if [ -f "$cand" ] && [ -x "$cand" ]; then
        best="$cand"
      fi
    done
  fi
  if [ -n "$best" ]; then
    printf '%s\n' "$best"
    return 0
  fi
  return 1
}

usage() {
  cat <<'EOF'
Usage: run-m6-bench.sh --cell "NAME=VM::IMAGE[::wasm][::env=K=V,...]" [options]

Options:
  --cell <spec>                 Benchmark cell spec (repeatable, required):
                                NAME=VM_PATH::IMAGE_PATH[::wasm][::env=K=V,K2=V2]
  --corpus-vm <path>            Native Pharo VM to extract shared symbol corpus
  --corpus-image <path>         Pharo .image to extract shared symbol corpus
  --corpus-size <n>             Number of Pharo symbols in fzf corpus (default: 33000)
  --warmup <n>                  Warmup iterations per workload (default: 1)
  --iterations <n>              Timed iterations per workload (default: 5)
  --skip-apps                   Skip 4 end-to-end real-world app workloads
  --skip-kernels                Skip 17 per-method isolated kernel benchmarks
  --skip-edges                  Skip 4 bailout/guard edge tests
  --stats                       Capture LLVMIR_AOT_STATS=1 / LLVMIR_JIT_STATS=1 per cell
  --keep-going                  When the VM of a cell fails, run the other cells and report
                                them without it; the exit status is still 1
  --json-out <path>             Write full JSON report to this path
  --markdown-out <path>         Write Markdown summary tables to this path
  --timeout <seconds>           Per-cell execution timeout in seconds (default: 600)
  --host-vm <path>              Host Pharo VM used to load llvm.st driver
  --host-image <path>           Host Pharo .image used to load llvm.st driver
  --llvm-st <dir>               llvm.st repository root containing src/BaselineOfLLVM (env: LLVMIR_LLVM_ST_DIR / LLVM_ST_DIR)
  -h, --help                    Show this help
EOF
}

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

CELL_SPECS=()
CORPUS_VM=""
CORPUS_IMAGE=""
CORPUS_SIZE="33000"
WARMUP="1"
ITERATIONS="5"
SKIP_APPS=0
SKIP_KERNELS=0
SKIP_EDGES=0
WITH_STATS=0
KEEP_GOING=0
JSON_OUT=""
MARKDOWN_OUT=""
CELL_TIMEOUT="600"
HOST_VM="${LLVMIR_HOST_PHARO_VM:-${LLVMIR_PHARO_VM:-}}"
HOST_IMAGE="${LLVMIR_HOST_PHARO_IMAGE:-${LLVMIR_PHARO_IMAGE:-${LLVMIR_VMMAKER_IMAGE:-}}}"
LLVM_ST="${LLVMIR_LLVM_ST_DIR:-${LLVM_ST_DIR:-}}"
DRIVER_TIMEOUT="${LLVMIR_TIMEOUT:-900}"

while [ $# -gt 0 ]; do
  case "$1" in
    --*=*)
      _opt="${1%%=*}"
      _val="${1#*=}"
      shift
      set -- "$_opt" "$_val" "$@"
      ;;
    --cell)
      [ $# -ge 2 ] || { echo "ERROR: --cell requires an argument" >&2; exit 2; }
      CELL_SPECS+=("$2")
      shift 2
      ;;
    --corpus-vm)
      [ $# -ge 2 ] || { echo "ERROR: --corpus-vm requires an argument" >&2; exit 2; }
      CORPUS_VM="$2"
      shift 2
      ;;
    --corpus-image)
      [ $# -ge 2 ] || { echo "ERROR: --corpus-image requires an argument" >&2; exit 2; }
      CORPUS_IMAGE="$2"
      shift 2
      ;;
    --corpus-size)
      [ $# -ge 2 ] || { echo "ERROR: --corpus-size requires an argument" >&2; exit 2; }
      CORPUS_SIZE="$2"
      shift 2
      ;;
    --warmup)
      [ $# -ge 2 ] || { echo "ERROR: --warmup requires an argument" >&2; exit 2; }
      WARMUP="$2"
      shift 2
      ;;
    --iterations)
      [ $# -ge 2 ] || { echo "ERROR: --iterations requires an argument" >&2; exit 2; }
      ITERATIONS="$2"
      shift 2
      ;;
    --skip-apps)
      SKIP_APPS=1
      shift
      ;;
    --skip-kernels)
      SKIP_KERNELS=1
      shift
      ;;
    --skip-edges)
      SKIP_EDGES=1
      shift
      ;;
    --stats)
      WITH_STATS=1
      shift
      ;;
    --keep-going)
      KEEP_GOING=1
      shift
      ;;
    --json-out)
      [ $# -ge 2 ] || { echo "ERROR: --json-out requires an argument" >&2; exit 2; }
      JSON_OUT="$2"
      shift 2
      ;;
    --markdown-out)
      [ $# -ge 2 ] || { echo "ERROR: --markdown-out requires an argument" >&2; exit 2; }
      MARKDOWN_OUT="$2"
      shift 2
      ;;
    --timeout)
      [ $# -ge 2 ] || { echo "ERROR: --timeout requires an argument" >&2; exit 2; }
      CELL_TIMEOUT="$2"
      shift 2
      ;;
    --host-vm)
      [ $# -ge 2 ] || { echo "ERROR: --host-vm requires an argument" >&2; exit 2; }
      HOST_VM="$2"
      shift 2
      ;;
    --host-image)
      [ $# -ge 2 ] || { echo "ERROR: --host-image requires an argument" >&2; exit 2; }
      HOST_IMAGE="$2"
      shift 2
      ;;
    --llvm-st)
      [ $# -ge 2 ] || { echo "ERROR: --llvm-st requires an argument" >&2; exit 2; }
      LLVM_ST="$2"
      shift 2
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

if [ "${#CELL_SPECS[@]}" -eq 0 ]; then
  echo "ERROR: at least one --cell specification is required" >&2
  usage >&2
  exit 2
fi

if ! printf '%s\n' "$CORPUS_SIZE" | grep -Eq '^[1-9][0-9]*$'; then
  echo "ERROR: --corpus-size must be a positive integer, got: $CORPUS_SIZE" >&2
  exit 2
fi
if ! printf '%s\n' "$WARMUP" | grep -Eq '^[0-9]+$'; then
  echo "ERROR: --warmup must be a non-negative integer, got: $WARMUP" >&2
  exit 2
fi
if ! printf '%s\n' "$ITERATIONS" | grep -Eq '^[1-9][0-9]*$'; then
  echo "ERROR: --iterations must be a positive integer, got: $ITERATIONS" >&2
  exit 2
fi
if ! printf '%s\n' "$CELL_TIMEOUT" | grep -Eq '^[1-9][0-9]*$'; then
  echo "ERROR: --timeout must be a positive integer, got: $CELL_TIMEOUT" >&2
  exit 2
fi

if [ -n "$JSON_OUT" ]; then
  mkdir -p "$(dirname "$JSON_OUT")"
  JSON_OUT="$(abs_path "$JSON_OUT")"
fi
if [ -n "$MARKDOWN_OUT" ]; then
  mkdir -p "$(dirname "$MARKDOWN_OUT")"
  MARKDOWN_OUT="$(abs_path "$MARKDOWN_OUT")"
fi

find_vm_in_tree() {
  local tree_dir="$1"
  local cand
  for cand in \
    "${tree_dir}/vm/pharo" \
    "${tree_dir}/vm/Contents/MacOS/Pharo" \
    "${tree_dir}/vm/Pharo.app/Contents/MacOS/Pharo" \
    "${tree_dir}/vm/Debug/Pharo.app/Contents/MacOS/Pharo"; do
    if [ -f "$cand" ] && [ -x "$cand" ]; then
      printf '%s\n' "$cand"
      return 0
    fi
  done
  return 1
}

find_image_in_tree() {
  local tree_dir="$1"
  local cand
  for cand in \
    "${tree_dir}/image/VMMaker.image" \
    "${tree_dir}/image/Pharo.image"; do
    if [ -f "$cand" ] && [ -r "$cand" ]; then
      printf '%s\n' "$cand"
      return 0
    fi
  done
  return 1
}

# Discover host VM + host image for loading llvm.st driver:
# 1. Prefer an existing matched VMMaker pair if neither --host-vm nor --host-image was set.
if [ -z "$HOST_VM" ] && [ -z "$HOST_IMAGE" ]; then
  for tree in \
    "${REPO_ROOT}/build-llvmir-stock/build/vmmaker" \
    "${REPO_ROOT}/build-wasm/host/build/vmmaker" \
    "${REPO_ROOT}/build-stackvm/build/vmmaker" \
    "${REPO_ROOT}/build/build/vmmaker"; do
    vm_cand="$(find_vm_in_tree "$tree" || true)"
    img_cand="$(find_image_in_tree "$tree" || true)"
    if [ -n "$vm_cand" ] && [ -n "$img_cand" ]; then
      HOST_VM="$vm_cand"
      HOST_IMAGE="$img_cand"
      break
    fi
  done
fi

# 2. Fall back to --corpus-vm / --corpus-image or first non-wasm --cell
if [ -z "$HOST_VM" ] && [ -n "$CORPUS_VM" ]; then
  HOST_VM="$CORPUS_VM"
fi
if [ -z "$HOST_IMAGE" ] && [ -n "$CORPUS_IMAGE" ]; then
  HOST_IMAGE="$CORPUS_IMAGE"
fi
if [ -z "$HOST_VM" ] || [ -z "$HOST_IMAGE" ]; then
  for _spec in ${CELL_SPECS[@]+"${CELL_SPECS[@]}"}; do
    _name="${_spec%%=*}"
    _rest="${_spec#*=}"
    case "$_name" in
      wasm*) continue ;;
    esac
    case "::${_rest}::" in
      *::wasm::*|*::WASM::*) continue ;;
    esac
    _c_vm="${_rest%%::*}"
    _after_vm="${_rest#*::}"
    _c_img="${_after_vm%%::*}"
    if [ -z "$HOST_VM" ] && [ -f "$_c_vm" ] && [ -x "$_c_vm" ]; then
      HOST_VM="$_c_vm"
    fi
    if [ -z "$HOST_IMAGE" ] && [ -f "$_c_img" ] && [ -r "$_c_img" ]; then
      HOST_IMAGE="$_c_img"
    fi
    [ -n "$HOST_VM" ] && [ -n "$HOST_IMAGE" ] && break
  done
fi

if [ -z "$HOST_VM" ] || [ ! -f "$HOST_VM" ] || [ ! -x "$HOST_VM" ]; then
  echo "ERROR: host Pharo VM not found; pass --host-vm or --corpus-vm" >&2
  exit 2
fi
if [ -z "$HOST_IMAGE" ] || [ ! -f "$HOST_IMAGE" ] || [ ! -r "$HOST_IMAGE" ]; then
  echo "ERROR: host Pharo .image not found; pass --host-image or --corpus-image" >&2
  exit 2
fi
HOST_VM_ABS="$(abs_path "$HOST_VM")"
HOST_IMAGE_ABS="$(abs_path "$HOST_IMAGE")"
HOST_IMG_DIR="$(cd "$(dirname "$HOST_IMAGE_ABS")" && pwd)"
HOST_IMG_BASE="$(basename "$HOST_IMAGE_ABS")"
HOST_IMG_STEM="${HOST_IMG_BASE%.image}"

if [ -z "$LLVM_ST" ]; then
  for cand in \
    "${REPO_ROOT}/plugins/LLVMOrcPlugin/llvm.st" \
    "${REPO_ROOT}/../llvm.st"; do
    if [ -d "${cand}/src/BaselineOfLLVM" ] && \
       [ -f "${cand}/src/LLVM-VMBackend/LLVMM6BenchmarkSuite.class.st" ]; then
      LLVM_ST="$cand"
      break
    fi
  done
fi
if [ -z "$LLVM_ST" ] || [ ! -d "${LLVM_ST}/src/BaselineOfLLVM" ]; then
  echo "ERROR: llvm.st repository (with src/BaselineOfLLVM and LLVMM6BenchmarkSuite) not found; pass --llvm-st DIR or set LLVMIR_LLVM_ST_DIR" >&2
  exit 1
fi
LLVM_ST_ABS="$(cd "$LLVM_ST" && pwd)"

TMP_BASE="${TMPDIR:-/tmp}"
while [ "$TMP_BASE" != "/" ] && [ "${TMP_BASE%/}" != "$TMP_BASE" ]; do
  TMP_BASE="${TMP_BASE%/}"
done

WORK_DIR=""
CACHE_STAGE_DIR=""
CACHE_LOCK_HELD=""

cleanup() {
  local rc=$?
  if [ -n "$WORK_DIR" ] && [ -d "$WORK_DIR" ]; then
    rm -rf "$WORK_DIR" 2>/dev/null || true
  fi
  if [ -n "$CACHE_STAGE_DIR" ] && [ -d "$CACHE_STAGE_DIR" ]; then
    rm -rf "$CACHE_STAGE_DIR" 2>/dev/null || true
  fi
  if [ -n "$CACHE_LOCK_HELD" ] && [ -d "$CACHE_LOCK_HELD" ]; then
    rm -rf "$CACHE_LOCK_HELD" 2>/dev/null || true
  fi
  return "$rc"
}
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM
trap 'cleanup' EXIT

umask 077

if [ "$TMP_BASE" = "/" ]; then
  WORK_DIR="$(mktemp -d "/pharo-m6-work.XXXXXX")"
else
  WORK_DIR="$(mktemp -d "$TMP_BASE/pharo-m6-work.XXXXXX")"
fi

file_owner_uid() {
  local p="$1"
  local uid=""
  if uid="$(stat -c '%u' "$p" 2>/dev/null)" && [ -n "$uid" ]; then
    case "$uid" in *[!0-9]*) uid="" ;; esac
  fi
  if [ -z "$uid" ]; then
    if uid="$(stat -f '%u' "$p" 2>/dev/null)" && [ -n "$uid" ]; then
      case "$uid" in *[!0-9]*) uid="" ;; esac
    fi
  fi
  [ -n "$uid" ] || return 1
  printf '%s\n' "$uid"
}

verify_owned_non_symlink() {
  local path="$1"
  local label="$2"
  local expected_uid="$3"
  local actual_uid=""
  if [ -L "$path" ]; then
    echo "ERROR: ${label} must not be a symlink: $path" >&2
    exit 1
  fi
  actual_uid="$(file_owner_uid "$path" || true)"
  if [ -z "$actual_uid" ] || [ "$actual_uid" != "$expected_uid" ]; then
    echo "ERROR: ${label} owner UID (${actual_uid:-unknown}) does not match current UID (${expected_uid}): $path" >&2
    exit 1
  fi
}

resolve_default_cache_root() {
  local xdg="${XDG_CACHE_HOME:-}"
  local home_dir="${HOME:-}"
  if [ -n "$xdg" ]; then
    while [ "$xdg" != "/" ] && [ "${xdg%/}" != "$xdg" ]; do xdg="${xdg%/}"; done
    printf '%s/pharo-llvm-aot-cache\n' "${xdg%/}"
  elif [ -n "$home_dir" ] && [ -d "$home_dir" ] && [ -w "$home_dir" ]; then
    while [ "$home_dir" != "/" ] && [ "${home_dir%/}" != "$home_dir" ]; do home_dir="${home_dir%/}"; done
    printf '%s/.cache/pharo-llvm-aot-cache\n' "${home_dir%/}"
  else
    printf '%s/pharo-llvm-aot-cache-%s\n' "$TMP_BASE" "$(id -u)"
  fi
}

copy_image_bundle() {
  local src_img_abs="$1"
  local src_dir="$2"
  local src_stem="$3"
  local dest_dir="$4"
  local dest_stem="$5"
  mkdir -p "$dest_dir"
  cp "$src_img_abs" "${dest_dir}/${dest_stem}.image"
  chmod u+w "${dest_dir}/${dest_stem}.image" 2>/dev/null || true
  if [ -f "${src_dir}/${src_stem}.changes" ]; then
    cp "${src_dir}/${src_stem}.changes" "${dest_dir}/${dest_stem}.changes"
    chmod u+w "${dest_dir}/${dest_stem}.changes" 2>/dev/null || true
  fi
  if [ -f "${src_dir}/pharo.version" ]; then
    cp "${src_dir}/pharo.version" "${dest_dir}/pharo.version"
  fi
  for src_file in "${src_dir}"/*.sources; do
    if [ -f "$src_file" ]; then
      ln -sf "$src_file" "${dest_dir}/$(basename "$src_file")"
    fi
  done
}

build_prepared_driver_image_in() {
  local target_dir="$1"
  local stem="$2"
  local load_st="${target_dir}/load_llvm_st.st"
  local load_log="${target_dir}/load_llvm_st.log"

  copy_image_bundle "$HOST_IMAGE_ABS" "$HOST_IMG_DIR" "$HOST_IMG_STEM" "$target_dir" "$stem"

  cat > "$load_st" <<'SMALLTALK_LOAD'
| env llvmStDir |
env := OSEnvironment current.
llvmStDir := env at: 'AOT_LLVM_ST_DIR'.
[
  MCCacheRepository uniqueInstance directory: (FileLocator imageDirectory / 'package-cache') ensureCreateDirectory.
  TonelRepository allInstances do: [ :r | (r respondsTo: #flushCache) ifTrue: [ r flushCache ] ].
  (Smalltalk globals at: #Iceberg ifAbsent: [ nil ]) ifNotNil: [ :ice |
    ice remoteTypeSelector: #httpsUrl ].
  MCWorkingCopy allWorkingCopies do: [ :wc | wc modified: false ].
  [
    [
      Metacello new
        baseline: 'LLVM';
        repository: 'tonel://' , llvmStDir , '/src';
        onConflictUseIncoming;
        onUpgrade: [ :ex | ex useIncoming ];
        onDowngrade: [ :ex | ex useIncoming ];
        load: #( 'default' ) ]
      on: ProvideAnswerNotification
      do: [ :n | n resume: true ] ]
    on: Warning
    do: [ :w | w resume ].
  #( #LLVMTargetLayout #LLVMAOTMethodSpec #LLVMAOTProfileCompiler
     #LLVMInterpPreparer #LLVMPass1NativeCompiler #LLVMPass1WasmCompiler
     #LLVMPass2StencilCompiler #LLVMElf64StencilExtractor
     #LLVMIRVerifier #LLVMSimCDiffHarness #LLVMDiffFuzzHarness
     #LLVMRuntimeStressSuite #LLVMM6BenchmarkSuite ) do: [ :reqSym |
    (Smalltalk globals includesKey: reqSym) ifFalse: [
      self error: 'BaselineOfLLVM load missing required class ' , reqSym asString ] ].
  (Undeclared keys select: [ :k | k asString beginsWith: 'LLVM' ]) ifNotEmpty: [ :undecl |
    self error: 'Undeclared LLVM globals after load: ' , undecl asArray printString ].
  Smalltalk snapshot: true andQuit: true
] on: Error do: [ :ex |
  | stack |
  Stdio stderr nextPutAll: 'METACELLO LOAD ERROR: ' , ex description asString; lf.
  stack := ex signalerContext stack.
  (stack first: (25 min: stack size)) do: [ :ctx |
    Stdio stderr nextPutAll: '  '; nextPutAll: ctx printString; lf ].
  Stdio stderr flush.
  Smalltalk exit: 1 ].
SMALLTALK_LOAD

  local rc=0
  (
    cd "$target_dir"
    AOT_LLVM_ST_DIR="$LLVM_ST_ABS" \
      run_with_timeout "$DRIVER_TIMEOUT" \
        "$HOST_VM_ABS" --headless "${target_dir}/${stem}.image" --no-default-preferences \
        st "$load_st" >"$load_log" 2>&1
  ) || rc=$?
  if [ "$rc" -ne 0 ]; then
    echo "ERROR: failed to load BaselineOfLLVM from ${LLVM_ST_ABS}/src (rc=${rc})" >&2
    cat "$load_log" >&2 || true
    exit "$rc"
  fi
  rm -rf "$load_st" "$load_log" "${target_dir}/package-cache"
}

prepare_driver_image() {
  local driver_dir="${WORK_DIR}/driver"
  mkdir -p "$driver_dir"
  local cache_root="${LLVMIR_COMPILER_CACHE_DIR:-}"
  if [ -z "$cache_root" ]; then
    cache_root="$(resolve_default_cache_root)"
  fi
  if [ "$cache_root" = "none" ] || [ "$cache_root" = "off" ] || [ "$cache_root" = "0" ]; then
    build_prepared_driver_image_in "$driver_dir" "$HOST_IMG_STEM"
    return 0
  fi

  local cur_uid
  cur_uid="$(id -u)"
  if [ -L "$cache_root" ]; then
    echo "ERROR: compiler cache root must not be a symlink: $cache_root" >&2
    exit 1
  fi
  mkdir -p -m 700 "$cache_root"
  verify_owned_non_symlink "$cache_root" "compiler cache root" "$cur_uid"
  chmod 700 "$cache_root"

  local img_hash src_hash cache_key
  img_hash="$(hash_file "$HOST_IMAGE_ABS")"
  src_hash="$(
    cd "${LLVM_ST_ABS}/src" && \
    find . -type f \( -name '*.st' -o -name '.properties' -o -name '*.properties' \) | LC_ALL=C sort | while IFS= read -r rel; do
      printf '%s\n' "$rel"
      wc -c < "$rel"
      cat "$rel"
    done | hash_stdin
  )"
  cache_key="$(printf 'm9e-v1\n%s\n%s\n%s\n' "$HOST_IMAGE_ABS" "$img_hash" "$src_hash" | hash_stdin)"

  local cache_entry="${cache_root}/${cache_key}"
  local ready_marker="${cache_entry}/.ready"
  local cached_img="${cache_entry}/${HOST_IMG_STEM}.image"
  local lock_dir="${cache_root}/.lock-${cache_key}"

  if [ ! -f "$ready_marker" ] || [ ! -f "$cached_img" ]; then
    local lock_acquired=0
    local lock_start_sec=$SECONDS
    local max_wait_sec=$((DRIVER_TIMEOUT + 60))
    while [ "$lock_acquired" -eq 0 ]; do
      if mkdir "$lock_dir" 2>/dev/null; then
        printf '%s\n' "$$" > "${lock_dir}/pid" 2>/dev/null || true
        CACHE_LOCK_HELD="$lock_dir"
        lock_acquired=1
      else
        if [ -f "$ready_marker" ] && [ -f "$cached_img" ]; then
          break
        fi
        if [ -f "${lock_dir}/pid" ]; then
          local holder_pid
          holder_pid="$(cat "${lock_dir}/pid" 2>/dev/null || true)"
          if [ -n "$holder_pid" ] && ! kill -0 "$holder_pid" 2>/dev/null; then
            sleep 1
            if [ -f "${lock_dir}/pid" ] && [ "$(cat "${lock_dir}/pid" 2>/dev/null || true)" = "$holder_pid" ] && ! kill -0 "$holder_pid" 2>/dev/null; then
              rm -rf "$lock_dir" 2>/dev/null || true
              continue
            fi
          fi
        fi
        sleep 0.2 2>/dev/null || sleep 1
        if [ $((SECONDS - lock_start_sec)) -ge "$max_wait_sec" ]; then
          echo "ERROR: timed out waiting for cached llvm.st image lock: $lock_dir" >&2
          exit 1
        fi
      fi
    done

    if [ "$lock_acquired" -eq 1 ]; then
      if [ ! -f "$ready_marker" ] || [ ! -f "$cached_img" ]; then
        CACHE_STAGE_DIR="${cache_root}/.stage-${cache_key}-$$"
        rm -rf "$CACHE_STAGE_DIR"
        mkdir -p -m 700 "$CACHE_STAGE_DIR"
        build_prepared_driver_image_in "$CACHE_STAGE_DIR" "$HOST_IMG_STEM"
        touch "${CACHE_STAGE_DIR}/.ready"
        rm -rf "$cache_entry" 2>/dev/null || true
        mv "$CACHE_STAGE_DIR" "$cache_entry"
        CACHE_STAGE_DIR=""
      fi
      rm -rf "$lock_dir" 2>/dev/null || true
      CACHE_LOCK_HELD=""
    fi
  fi

  verify_owned_non_symlink "$cache_entry" "cached llvm.st image directory" "$cur_uid"
  verify_owned_non_symlink "$ready_marker" "cached llvm.st ready marker" "$cur_uid"
  verify_owned_non_symlink "$cached_img" "cached Pharo image" "$cur_uid"

  cp "$cached_img" "${driver_dir}/${HOST_IMG_STEM}.image"
  chmod u+w "${driver_dir}/${HOST_IMG_STEM}.image" 2>/dev/null || true
  if [ -e "${cache_entry}/${HOST_IMG_STEM}.changes" ]; then
    cp "${cache_entry}/${HOST_IMG_STEM}.changes" "${driver_dir}/${HOST_IMG_STEM}.changes"
    chmod u+w "${driver_dir}/${HOST_IMG_STEM}.changes" 2>/dev/null || true
  fi
  if [ -e "${cache_entry}/pharo.version" ]; then
    cp "${cache_entry}/pharo.version" "${driver_dir}/pharo.version"
  fi
  for src_file in "${HOST_IMG_DIR}"/*.sources; do
    if [ -f "$src_file" ]; then
      ln -sf "$src_file" "${driver_dir}/$(basename "$src_file")"
    fi
  done
}

prepare_driver_image
DRIVER_IMAGE="${WORK_DIR}/driver/${HOST_IMG_STEM}.image"
M6_DIR="${WORK_DIR}/m6"
mkdir -p "$M6_DIR"

CELL_SPECS_FILE="${WORK_DIR}/cell_specs.txt"
: > "$CELL_SPECS_FILE"
for cs in ${CELL_SPECS[@]+"${CELL_SPECS[@]}"}; do
  printf '%s\n' "$cs" >> "$CELL_SPECS_FILE"
done

CORPUS_FILE="${M6_DIR}/symbols_33k.txt"
RUN_APPS=$((1 - SKIP_APPS))
RUN_KERNELS=$((1 - SKIP_KERNELS))
RUN_EDGES=$((1 - SKIP_EDGES))

cat > "${WORK_DIR}/emit_m6.st" <<'SMALLTALK_EMIT_M6'
[
  | env suite specs m6Dir corpusPath corpusSize warmup iters runApps runKernels runEdges withStats |
  env := OSEnvironment current.
  suite := LLVMM6BenchmarkSuite new.
  specs := ((env at: 'M6_CELL_SPECS_FILE') asFileReference contents lines)
    reject: [ :ln | ln trimBoth isEmpty ].
  m6Dir := env at: 'M6_DIR'.
  corpusPath := env at: 'M6_CORPUS_FILE'.
  corpusSize := (env at: 'M6_CORPUS_SIZE') asInteger.
  warmup := (env at: 'M6_WARMUP') asInteger.
  iters := (env at: 'M6_ITERATIONS') asInteger.
  runApps := (env at: 'M6_RUN_APPS') = '1'.
  runKernels := (env at: 'M6_RUN_KERNELS') = '1'.
  runEdges := (env at: 'M6_RUN_EDGES') = '1'.
  withStats := (env at: 'M6_WITH_STATS') = '1'.
  suite
    emitDriverFilesInto: m6Dir
    cellSpecs: specs
    corpusPath: corpusPath
    corpusSize: corpusSize
    warmup: warmup
    iterations: iters
    runApps: runApps
    runKernels: runKernels
    runEdges: runEdges.
  withStats ifTrue: [
    (m6Dir asFileReference / 'bench_stats.st') ensureDelete;
      binaryWriteStreamDo: [ :bs |
        bs nextPutAll: (suite
          benchmarkScriptForCorpusPath: corpusPath
          warmup: 0
          iterations: 1
          runApps: runApps
          runKernels: runKernels
          runEdges: runEdges) utf8Encoded ] ]
] on: Error do: [ :ex |
  Stdio stderr nextPutAll: 'M6 EMIT ERROR: ' , ex description asString; lf; flush.
  Smalltalk exit: 2 ].
'EMIT_M6_OK'
SMALLTALK_EMIT_M6

M6_CELL_SPECS_FILE="$CELL_SPECS_FILE" \
M6_DIR="$M6_DIR" \
M6_CORPUS_FILE="$CORPUS_FILE" \
M6_CORPUS_SIZE="$CORPUS_SIZE" \
M6_WARMUP="$WARMUP" \
M6_ITERATIONS="$ITERATIONS" \
M6_RUN_APPS="$RUN_APPS" \
M6_RUN_KERNELS="$RUN_KERNELS" \
M6_RUN_EDGES="$RUN_EDGES" \
M6_WITH_STATS="$WITH_STATS" \
  run_with_timeout "$DRIVER_TIMEOUT" \
    "$HOST_VM_ABS" --headless "$DRIVER_IMAGE" --no-default-preferences \
    eval "$(cat "${WORK_DIR}/emit_m6.st")" >/dev/null

# Resolve --corpus-vm and --corpus-image from first non-wasm cell if not explicitly set
if [ -z "$CORPUS_VM" ] || [ -z "$CORPUS_IMAGE" ]; then
  while IFS=$'\t' read -r _idx _cname _cvm _cimg _cwasm _cenv; do
    [ -n "$_cname" ] || continue
    if [ "$_cwasm" = "0" ]; then
      [ -z "$CORPUS_VM" ] && CORPUS_VM="$_cvm"
      [ -z "$CORPUS_IMAGE" ] && CORPUS_IMAGE="$_cimg"
      break
    fi
  done < "${M6_DIR}/cells_manifest.tsv"
fi

if [ -z "$CORPUS_VM" ] || [ -z "$CORPUS_IMAGE" ]; then
  echo "ERROR: --corpus-vm and --corpus-image required when only wasm cells are given" >&2
  exit 2
fi
if [ ! -f "$CORPUS_VM" ] || [ ! -x "$CORPUS_VM" ]; then
  echo "ERROR: --corpus-vm binary not an executable file: $CORPUS_VM" >&2
  exit 2
fi
if [ ! -f "$CORPUS_IMAGE" ] || [ ! -r "$CORPUS_IMAGE" ]; then
  echo "ERROR: --corpus-image not a readable file: $CORPUS_IMAGE" >&2
  exit 2
fi

CORPUS_VM_ABS="$(abs_path "$CORPUS_VM")"
CORPUS_IMAGE_ABS="$(abs_path "$CORPUS_IMAGE")"
CORPUS_IMG_DIR="$(cd "$(dirname "$CORPUS_IMAGE_ABS")" && pwd)"
CORPUS_IMG_BASE="$(basename "$CORPUS_IMAGE_ABS")"
CORPUS_IMG_STEM="${CORPUS_IMG_BASE%.image}"

CORPUS_WORK="${WORK_DIR}/corpus_run"
corpus_rc=0
copy_image_bundle "$CORPUS_IMAGE_ABS" "$CORPUS_IMG_DIR" "$CORPUS_IMG_STEM" "$CORPUS_WORK" "$CORPUS_IMG_STEM"
(
  cd "$CORPUS_WORK"
  run_with_timeout "$CELL_TIMEOUT" \
    "$CORPUS_VM_ABS" --headless "${CORPUS_WORK}/${CORPUS_IMG_STEM}.image" --no-default-preferences \
    eval "$(cat "${M6_DIR}/extract_corpus.st")" >/dev/null
) || corpus_rc=$?
rm -rf "$CORPUS_WORK"
if [ "$corpus_rc" -ne 0 ]; then
  echo "ERROR: symbol corpus extraction with ${CORPUS_VM_ABS} failed (rc=${corpus_rc})" >&2
  exit "$corpus_rc"
fi

if [ ! -f "$CORPUS_FILE" ]; then
  echo "ERROR: symbol corpus extraction did not create $CORPUS_FILE" >&2
  exit 1
fi
N_SYMS="$(awk 'NF > 0 { c++ } END { print c + 0 }' "$CORPUS_FILE")"
echo "[corpus] extracted ${N_SYMS} real Pharo 15 symbols -> ${CORPUS_FILE}" >&2

FAILED_CELLS=0
: > "${WORK_DIR}/failed_cells.txt"
# With --keep-going, notes that cell <idx> failed; without, ends the run
cell_failed() {
  [ "$KEEP_GOING" -eq 1 ] || exit 1
  printf '%s\n' "$1" >> "${WORK_DIR}/failed_cells.txt"
  FAILED_CELLS=$((FAILED_CELLS + 1))
}

while IFS=$'\t' read -r idx cell_name cell_vm cell_img is_wasm env_file; do
  [ -n "$cell_name" ] || continue
  if [ ! -f "$cell_vm" ] || [ ! -x "$cell_vm" ]; then
    echo "ERROR: cell '${cell_name}' VM not an executable file: $cell_vm" >&2
    exit 2
  fi
  if [ ! -f "$cell_img" ] || [ ! -r "$cell_img" ]; then
    echo "ERROR: cell '${cell_name}' image not a readable file: $cell_img" >&2
    exit 2
  fi
  cell_vm_abs="$(abs_path "$cell_vm")"
  cell_img_abs="$(abs_path "$cell_img")"
  cell_img_dir="$(cd "$(dirname "$cell_img_abs")" && pwd)"
  cell_img_base="$(basename "$cell_img_abs")"
  cell_img_stem="${cell_img_base%.image}"

  cell_env_args=()
  env_desc=""
  if [ "$is_wasm" = "1" ]; then
    node_bin="$(discover_node_binary || true)"
    if [ -z "$node_bin" ]; then
      echo "ERROR: Node.js binary not found for wasm cell '${cell_name}'; set NODE=/path/to/node" >&2
      exit 2
    fi
    cell_env_args+=("NODE=${node_bin}")
  fi
  if [ -f "${M6_DIR}/${env_file}" ] && [ -s "${M6_DIR}/${env_file}" ]; then
    env_items=()
    while IFS= read -r kv; do
      if [ -n "$kv" ]; then
        cell_env_args+=("$kv")
        env_items+=("$kv")
      fi
    done < "${M6_DIR}/${env_file}"
    if [ "${#env_items[@]}" -gt 0 ]; then
      env_desc=" env=$(IFS=','; printf '%s' ${env_items[*]+"${env_items[*]}"})"
    fi
  fi

  kind_label="native"
  [ "$is_wasm" = "1" ] && kind_label="wasm"
  echo "[run] cell=${cell_name} (${kind_label}${env_desc}) warmup=${WARMUP} iters=${ITERATIONS}..." >&2

  cell_work="${WORK_DIR}/cell_run_${idx}"
  copy_image_bundle "$cell_img_abs" "$cell_img_dir" "$cell_img_stem" "$cell_work" "$cell_img_stem"
  cell_rc=0
  (
    cd "$cell_work"
    run_with_timeout "$CELL_TIMEOUT" \
      env ${cell_env_args[@]+"${cell_env_args[@]}"} \
        "$cell_vm_abs" --headless "${cell_work}/${cell_img_stem}.image" --no-default-preferences \
        eval "$(cat "${M6_DIR}/bench_workload.st")" \
        >"${M6_DIR}/cell_${idx}.out" \
        2>"${M6_DIR}/cell_${idx}.err"
  ) || cell_rc=$?
  rm -rf "$cell_work"

  if [ "$cell_rc" -ne 0 ]; then
    echo "ERROR: Cell '${cell_name}' failed (rc=${cell_rc}):" >&2
    echo "STDOUT:" >&2
    tail -c 2000 "${M6_DIR}/cell_${idx}.out" >&2 || true
    echo "" >&2
    echo "STDERR:" >&2
    tail -c 2000 "${M6_DIR}/cell_${idx}.err" >&2 || true
    echo "" >&2
    cell_failed "$idx"
    continue
  fi

  if [ "$WITH_STATS" -eq 1 ]; then
    echo "[stats] capturing LLVMIR_AOT_STATS/JIT_STATS for ${cell_name}..." >&2
    stats_env_args=(${cell_env_args[@]+"${cell_env_args[@]}"} "LLVMIR_AOT_STATS=1")
    if [ "$is_wasm" = "0" ]; then
      stats_env_args+=("LLVMIR_JIT_STATS=1")
    fi
    stats_work="${WORK_DIR}/cell_stats_${idx}"
    copy_image_bundle "$cell_img_abs" "$cell_img_dir" "$cell_img_stem" "$stats_work" "$cell_img_stem"
    stats_rc=0
    (
      cd "$stats_work"
      run_with_timeout "$CELL_TIMEOUT" \
        env ${stats_env_args[@]+"${stats_env_args[@]}"} \
          "$cell_vm_abs" --headless "${stats_work}/${cell_img_stem}.image" --no-default-preferences \
          eval "$(cat "${M6_DIR}/bench_stats.st")" \
          >"${M6_DIR}/cell_${idx}_stats.out" \
          2>"${M6_DIR}/cell_${idx}_stats.err"
    ) || stats_rc=$?
    rm -rf "$stats_work"
    if [ "$stats_rc" -ne 0 ]; then
      echo "ERROR: Stats capture for cell '${cell_name}' failed (rc=${stats_rc})" >&2
      tail -c 2000 "${M6_DIR}/cell_${idx}_stats.err" >&2 || true
      echo "" >&2
      cell_failed "$idx"
      continue
    fi
  fi
done < "${M6_DIR}/cells_manifest.tsv"

if [ "$FAILED_CELLS" -gt 0 ]; then
  # the report is about the other cells
  awk -F '\t' 'NR == FNR { failed[$1] = 1; next } !($1 in failed)' \
    "${WORK_DIR}/failed_cells.txt" "${M6_DIR}/cells_manifest.tsv" > "${WORK_DIR}/cells_left.tsv"
  mv "${WORK_DIR}/cells_left.tsv" "${M6_DIR}/cells_manifest.tsv"
  if ! grep -q '[^[:space:]]' "${M6_DIR}/cells_manifest.tsv"; then
    echo "ERROR: every cell failed: no report" >&2
    exit 1
  fi
fi

cat > "${WORK_DIR}/finalize_m6.st" <<'SMALLTALK_FINALIZE_M6'
[
  | env suite m6Dir report errors errOut |
  env := OSEnvironment current.
  suite := LLVMM6BenchmarkSuite new.
  m6Dir := env at: 'M6_DIR'.
  report := suite
    finalizeRunDirectory: m6Dir
    corpusSize: (env at: 'M6_N_SYMS') asInteger
    warmup: (env at: 'M6_WARMUP') asInteger
    iterations: (env at: 'M6_ITERATIONS') asInteger
    runApps: (env at: 'M6_RUN_APPS') = '1'
    runKernels: (env at: 'M6_RUN_KERNELS') = '1'
    runEdges: (env at: 'M6_RUN_EDGES') = '1'
    withStats: (env at: 'M6_WITH_STATS') = '1'
    jsonOut: (env at: 'M6_JSON_OUT' ifAbsent: [ '' ])
    markdownOut: (env at: 'M6_MARKDOWN_OUT' ifAbsent: [ '' ]).
  errors := report at: 'parity_errors'.
  errOut := ZnCharacterWriteStream on: Stdio stderr encoding: 'utf8'.
  errors notEmpty ifTrue: [
    errOut lf; nextPutAll: '!!! PARITY ERRORS DETECTED !!!'; lf.
    errors do: [ :e | errOut nextPutAll: '  - '; nextPutAll: e; lf ].
    errOut flush.
    Smalltalk exit: 1 ].
  errOut
    nextPutAll: '[parity] OK across all '
      , ((report at: 'cells') size printString) , ' cells!';
    lf;
    flush
] on: Error do: [ :ex |
  Stdio stderr nextPutAll: 'M6 FINALIZE ERROR: ' , ex description asString; lf; flush.
  Smalltalk exit: 1 ].
''
SMALLTALK_FINALIZE_M6

fin_rc=0
M6_DIR="$M6_DIR" \
M6_N_SYMS="$N_SYMS" \
M6_WARMUP="$WARMUP" \
M6_ITERATIONS="$ITERATIONS" \
M6_RUN_APPS="$RUN_APPS" \
M6_RUN_KERNELS="$RUN_KERNELS" \
M6_RUN_EDGES="$RUN_EDGES" \
M6_WITH_STATS="$WITH_STATS" \
M6_JSON_OUT="$JSON_OUT" \
M6_MARKDOWN_OUT="$MARKDOWN_OUT" \
  run_with_timeout "$DRIVER_TIMEOUT" \
    "$HOST_VM_ABS" --headless "$DRIVER_IMAGE" --no-default-preferences \
    eval "$(cat "${WORK_DIR}/finalize_m6.st")" >/dev/null || fin_rc=$?

if [ -f "${M6_DIR}/report.md" ]; then
  cat "${M6_DIR}/report.md"
  printf '\n'
fi

if [ "$fin_rc" -eq 0 ] && [ "$FAILED_CELLS" -gt 0 ]; then fin_rc=1; fi
exit "$fin_rc"
