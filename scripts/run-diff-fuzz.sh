#!/usr/bin/env bash
# run-diff-fuzz.sh - Zero-Python, Pharo-native Cross-Tier SistaV1 Differential
#                    Fuzzer driver (`llvm.st` `LLVMDiffFuzzHarness`).
#
# Zero-Python cross-tier differential fuzzer driver (`LLVMDiffFuzzHarness`):
#   - Generates the deterministic 76-case targeted corpus + seeded random AST
#     SistaV1 corpus via `LLVMDiffFuzzHarness` running on a locked per-user
#     `0700` content-addressed cached Pharo image;
#   - Copies the target `--image` into an isolated disposable `/tmp` directory
#     for every VM lane so concurrent VMs never mutate `--image` or contend;
#   - Executes all configured or auto-discovered VMs in parallel (native Cogit,
#     StackVM, Pass 1, Pass 2 JIT, Pass 3 AOT, Hybrid JIT+AOT, DEBUGVM=1, and
#     WebAssembly `wasm:` / Emscripten `node` wrappers via `EMSDK_NODE`/`EMSDK`);
#   - Recovers from mid-batch crashes (up to 8 attempts per lane), verifies
#     intra-VM tier consistency, OpalCompiler bytecode/literal digests,
#     canonical value representations, and `LLVMIR_JIT_STATS` / `LLVMIR_AOT_STATS`
#     tier engagement, and performs automatic delta-debugging statement shrinking
#     on any mismatching random AST case.

set -euo pipefail
CDPATH=""
export LC_ALL=C

CALLER_PWD="$(pwd)"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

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

now_millis() {
  local ms=""
  ms="$(date +%s%3N 2>/dev/null || true)"
  case "$ms" in
    ''|*[!0-9]*)
      if command -v perl >/dev/null 2>&1; then
        ms="$(perl -MTime::HiRes=time -e 'printf "%.0f\n", time()*1000' 2>/dev/null || true)"
      fi
      ;;
  esac
  case "$ms" in
    ''|*[!0-9]*)
      ms="$(( $(date +%s) * 1000 ))"
      ;;
  esac
  printf '%s\n' "$ms"
}

abs_path() {
  local p="$1"
  local dir
  case "$p" in
    /*) ;;
    *) p="${CALLER_PWD}/${p}" ;;
  esac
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

is_signed_int() {
  local v="$1"
  case "$v" in
    -*) v="${v#-}" ;;
  esac
  case "$v" in
    ''|*[!0-9]*) return 1 ;;
    *) return 0 ;;
  esac
}

usage() {
  cat <<'EOF'
Usage:
  scripts/run-diff-fuzz.sh [options]

Options:
  --seed <int>                  RNG seed for random AST fuzzer (default: 1337)
  --cases <int>                 Number of seeded random AST cases (default: 200)
  --iters <int>                 Iterations per case to cross JIT/AOT thresholds (default: 40)
  --debug-cases <int>           Total cases for DEBUGVM lanes (default: 90; <=0 means all)
  --image <path>                Target Pharo .image file executed across all VMs under test
  --vms <name1,name2,...>       Comma-separated VM names to run from discovered/configured lanes
  --vm <NAME=SPEC>              Explicit VM lane (repeatable; disables auto-discovery):
                                  NAME=PATH[:ref,wasm,jit,aot,debug]
                                  NAME=wasm:PATH[:flags]
                                  NAME=node:PATH[:flags]
  --ref <name>                  Reference oracle VM name (default: cogit, then stack-stock, then first :ref)
  --timeout <seconds>           Per-VM batch timeout in seconds (default: 180)
  --no-shrink                   Disable delta-debugging statement shrinking on random AST mismatch
  --host-vm <path>              Host Pharo VM used to run LLVMDiffFuzzHarness (env: LLVMIR_PHARO_VM)
  --host-image <path>           Host base Pharo image for cached llvm.st harness (env: LLVMIR_PHARO_IMAGE)
  --llvm-st <dir>               llvm.st repository root containing src/BaselineOfLLVM (env: LLVMIR_LLVM_ST_DIR / LLVM_ST_DIR)
  -h, --help                    Show this help
EOF
}

SEED="1337"
CASES="200"
ITERS="40"
DEBUG_CASES="90"
TARGET_IMAGE=""
TARGET_IMAGE_EXPLICIT=0
VMS_FILTER=""
VM_SPECS=()
REF_NAME=""
TIMEOUT_SECS="180"
NO_SHRINK=0
HOST_PHARO_VM="${LLVMIR_PHARO_VM:-}"
HOST_PHARO_IMAGE="${LLVMIR_PHARO_IMAGE:-${LLVMIR_VMMAKER_IMAGE:-}}"
LLVM_ST="${LLVMIR_LLVM_ST_DIR:-${LLVM_ST_DIR:-}}"
HOST_LOAD_TIMEOUT="${LLVMIR_TIMEOUT:-900}"
HOST_TIMEOUT="${DIFF_FUZZ_HOST_TIMEOUT:-300}"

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
    --cases)
      [ $# -ge 2 ] || { echo "ERROR: --cases requires an integer argument" >&2; exit 2; }
      CASES="$2"
      shift 2
      ;;
    --iters)
      [ $# -ge 2 ] || { echo "ERROR: --iters requires an integer argument" >&2; exit 2; }
      ITERS="$2"
      shift 2
      ;;
    --debug-cases)
      [ $# -ge 2 ] || { echo "ERROR: --debug-cases requires an integer argument" >&2; exit 2; }
      DEBUG_CASES="$2"
      shift 2
      ;;
    --image)
      [ $# -ge 2 ] || { echo "ERROR: --image requires a path argument" >&2; exit 2; }
      TARGET_IMAGE="$2"
      TARGET_IMAGE_EXPLICIT=1
      shift 2
      ;;
    --vms)
      [ $# -ge 2 ] || { echo "ERROR: --vms requires an argument" >&2; exit 2; }
      VMS_FILTER="$2"
      shift 2
      ;;
    --vm)
      [ $# -ge 2 ] || { echo "ERROR: --vm requires a NAME=SPEC argument" >&2; exit 2; }
      VM_SPECS+=("$2")
      shift 2
      ;;
    --ref)
      [ $# -ge 2 ] || { echo "ERROR: --ref requires a VM name argument" >&2; exit 2; }
      REF_NAME="$2"
      shift 2
      ;;
    --timeout)
      [ $# -ge 2 ] || { echo "ERROR: --timeout requires an integer argument" >&2; exit 2; }
      TIMEOUT_SECS="$2"
      shift 2
      ;;
    --no-shrink)
      NO_SHRINK=1
      shift
      ;;
    --host-vm)
      [ $# -ge 2 ] || { echo "ERROR: --host-vm requires a path argument" >&2; exit 2; }
      HOST_PHARO_VM="$2"
      shift 2
      ;;
    --host-image)
      [ $# -ge 2 ] || { echo "ERROR: --host-image requires a path argument" >&2; exit 2; }
      HOST_PHARO_IMAGE="$2"
      shift 2
      ;;
    --llvm-st)
      [ $# -ge 2 ] || { echo "ERROR: --llvm-st requires a directory argument" >&2; exit 2; }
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

for _pair in "seed:${SEED}" "cases:${CASES}" "iters:${ITERS}" "debug-cases:${DEBUG_CASES}" "timeout:${TIMEOUT_SECS}"; do
  _lbl="${_pair%%:*}"
  _val="${_pair#*:}"
  if ! is_signed_int "$_val"; then
    echo "ERROR: --${_lbl} requires an integer, got: ${_val}" >&2
    exit 2
  fi
done
if [ "$CASES" -lt 0 ]; then
  echo "ERROR: --cases must be >= 0, got: ${CASES}" >&2
  exit 2
fi
if [ "$ITERS" -lt 1 ]; then
  echo "ERROR: --iters must be >= 1, got: ${ITERS}" >&2
  exit 2
fi
if [ "$TIMEOUT_SECS" -lt 1 ]; then
  echo "ERROR: --timeout must be >= 1, got: ${TIMEOUT_SECS}" >&2
  exit 2
fi
if ! is_signed_int "$HOST_TIMEOUT" || [ "$HOST_TIMEOUT" -lt 1 ]; then
  echo "ERROR: DIFF_FUZZ_HOST_TIMEOUT must be a positive integer, got: ${HOST_TIMEOUT}" >&2
  exit 2
fi

# Resolve target --image
if [ "$TARGET_IMAGE_EXPLICIT" -eq 1 ]; then
  case "$TARGET_IMAGE" in
    /*) _tprobe="$TARGET_IMAGE" ;;
    *) _tprobe="${CALLER_PWD}/${TARGET_IMAGE}" ;;
  esac
  if [ ! -f "$_tprobe" ]; then
    echo "ERROR: Pharo image not found: ${TARGET_IMAGE}" >&2
    exit 2
  fi
  TARGET_IMAGE_ABS="$(abs_path "$TARGET_IMAGE")"
  TARGET_IMAGE_DISPLAY="$TARGET_IMAGE"
else
  for cand in \
    "${REPO_ROOT}/build-wasm/image/stock-p13/Pharo.image" \
    "${REPO_ROOT}/build-wasm/image/stock/Pharo.image" \
    "${REPO_ROOT}/build-wasm/host/build/vmmaker/image/VMMaker.image" \
    "${REPO_ROOT}/build/build/vmmaker/image/VMMaker.image"; do
    if [ -f "$cand" ] && [ -r "$cand" ]; then
      TARGET_IMAGE_ABS="$(abs_path "$cand")"
      TARGET_IMAGE_DISPLAY="$TARGET_IMAGE_ABS"
      break
    fi
  done
  if [ -z "${TARGET_IMAGE_ABS:-}" ]; then
    echo "ERROR: Pharo image not found: ${REPO_ROOT}/build-wasm/image/stock-p13/Pharo.image" >&2
    exit 2
  fi
fi

TARGET_IMG_DIR="$(cd "$(dirname "$TARGET_IMAGE_ABS")" && pwd)"
TARGET_IMG_BASE="$(basename "$TARGET_IMAGE_ABS")"
TARGET_IMG_STEM="${TARGET_IMG_BASE%.image}"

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

# Resolve host Pharo VM & base image for the cached llvm.st harness image
# (shares the exact content-addressed 0700 cache key with compile-aot-profile.sh).
if [ -z "$HOST_PHARO_VM" ] && [ -z "$HOST_PHARO_IMAGE" ]; then
  best_ver=-1
  for tree in \
    "${REPO_ROOT}/build-llvmir-stock/build/vmmaker" \
    "${REPO_ROOT}/build-wasm/host/build/vmmaker" \
    "${REPO_ROOT}/build-stackvm/build/vmmaker" \
    "${REPO_ROOT}/build/build/vmmaker"; do
    vm_cand="$(find_vm_in_tree "$tree" || true)"
    img_cand="$(find_image_in_tree "$tree" || true)"
    if [ -n "$vm_cand" ] && [ -n "$img_cand" ]; then
      ver=0
      if [ -f "${tree}/image/pharo.version" ]; then
        ver="$(tr -dc '0-9' < "${tree}/image/pharo.version" 2>/dev/null || printf '0')"
        [ -z "$ver" ] && ver=0
      fi
      if [ "$ver" -gt "$best_ver" ]; then
        best_ver="$ver"
        HOST_PHARO_VM="$vm_cand"
        HOST_PHARO_IMAGE="$img_cand"
      fi
    fi
  done
fi

if [ -z "$HOST_PHARO_IMAGE" ]; then
  for cand in \
    "${REPO_ROOT}/build-wasm/host/build/vmmaker/image/VMMaker.image" \
    "${REPO_ROOT}/build-stackvm/build/vmmaker/image/VMMaker.image" \
    "${REPO_ROOT}/build/build/vmmaker/image/VMMaker.image" \
    "${REPO_ROOT}/build-wasm/host/vmmaker-image/VMMaker.image"; do
    if [ -f "$cand" ] && [ -r "$cand" ]; then
      HOST_PHARO_IMAGE="$cand"
      break
    fi
  done
fi
if [ -z "$HOST_PHARO_IMAGE" ]; then
  HOST_PHARO_IMAGE="$TARGET_IMAGE_ABS"
fi

if [ -z "$HOST_PHARO_VM" ] && [ -f "$HOST_PHARO_IMAGE" ]; then
  _himg_abs="$(abs_path "$HOST_PHARO_IMAGE")"
  _himg_tree="$(dirname "$(dirname "$_himg_abs")")"
  HOST_PHARO_VM="$(find_vm_in_tree "$_himg_tree" || true)"
fi

if [ -z "$HOST_PHARO_VM" ]; then
  for cand in \
    "${REPO_ROOT}/build-llvmir-stock/build/vm/pharo" \
    "${REPO_ROOT}/build-llvmir-stock/build/vm/Debug/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build-llvmir-stock/build/vm/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build-wasm/host/build/vmmaker/vm/pharo" \
    "${REPO_ROOT}/build-wasm/host/build/vmmaker/vm/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build-wasm/host/build/vmmaker/vm/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build-stackvm/build/vmmaker/vm/pharo" \
    "${REPO_ROOT}/build/build/vmmaker/vm/pharo" \
    "${REPO_ROOT}/build/build/vmmaker/vm/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build/build/vmmaker/vm/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build/build/vm/pharo" \
    "${REPO_ROOT}/build/build/vm/Debug/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build/build/vm/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build/stack-llvm-jit-aot/build/vm/pharo"; do
    if [ -f "$cand" ] && [ -x "$cand" ]; then
      HOST_PHARO_VM="$cand"
      break
    fi
  done
fi

# Fallback: extract a non-Wasm executable VM from explicit --vm specs if needed
if [ -z "$HOST_PHARO_VM" ] && [ "${#VM_SPECS[@]}" -gt 0 ]; then
  for _spec in ${VM_SPECS[@]+"${VM_SPECS[@]}"}; do
    case "$_spec" in
      *=*)
        _sname="${_spec%%=*}"
        _srest="${_spec#*=}"
        case "$_srest" in
          wasm:*|WASM:*|node:*|NODE:*) continue ;;
        esac
        case "$_sname" in
          *wasm*|*WASM*) continue ;;
        esac
        _spath="$_srest"
        case "$_spath" in
          *:*)
            _sflags="${_spath##*:}"
            case ",$_sflags," in
              *,wasm,*|*,WASM,*) continue ;;
            esac
            _scand="${_spath%:*}"
            if [ -f "$_scand" ] || [ -f "${CALLER_PWD}/${_scand}" ]; then
              _spath="$_scand"
            fi
            ;;
        esac
        case "$_spath" in
          /*) ;;
          *) _spath="${CALLER_PWD}/${_spath}" ;;
        esac
        if [ -f "$_spath" ] && [ -x "$_spath" ]; then
          HOST_PHARO_VM="$_spath"
          break
        fi
        ;;
    esac
  done
fi

if [ -z "$HOST_PHARO_VM" ] || [ ! -f "$HOST_PHARO_VM" ] || [ ! -x "$HOST_PHARO_VM" ]; then
  echo "ERROR: Host Pharo VM executable not found; pass --host-vm PATH or set LLVMIR_PHARO_VM" >&2
  exit 1
fi
if [ -z "$HOST_PHARO_IMAGE" ] || [ ! -f "$HOST_PHARO_IMAGE" ] || [ ! -r "$HOST_PHARO_IMAGE" ]; then
  echo "ERROR: Host Pharo base image not found; pass --host-image PATH or set LLVMIR_PHARO_IMAGE" >&2
  exit 1
fi
HOST_PHARO_VM_ABS="$(abs_path "$HOST_PHARO_VM")"
HOST_PHARO_IMAGE_ABS="$(abs_path "$HOST_PHARO_IMAGE")"
HOST_IMG_DIR="$(cd "$(dirname "$HOST_PHARO_IMAGE_ABS")" && pwd)"
HOST_IMG_BASE="$(basename "$HOST_PHARO_IMAGE_ABS")"
HOST_IMG_STEM="${HOST_IMG_BASE%.image}"

# Auto-discover llvm.st repository (require LLVMDiffFuzzHarness.class.st)
if [ -z "$LLVM_ST" ]; then
  for cand in \
    "${REPO_ROOT}/plugins/LLVMOrcPlugin/llvm.st" \
    "${REPO_ROOT}/../llvm.st"; do
    if [ -d "${cand}/src/BaselineOfLLVM" ] && [ -f "${cand}/src/LLVM-VMBackend/LLVMDiffFuzzHarness.class.st" ]; then
      LLVM_ST="$cand"
      break
    fi
  done
fi
if [ -z "$LLVM_ST" ] || [ ! -d "${LLVM_ST}/src/BaselineOfLLVM" ] || [ ! -f "${LLVM_ST}/src/LLVM-VMBackend/LLVMDiffFuzzHarness.class.st" ]; then
  echo "ERROR: llvm.st repository (with src/LLVM-VMBackend/LLVMDiffFuzzHarness.class.st) not found; pass --llvm-st DIR or set LLVMIR_LLVM_ST_DIR" >&2
  exit 1
fi
LLVM_ST_ABS="$(cd "$LLVM_ST" && pwd)"

find_emsdk_node_bin() {
  if [ -n "${EMSDK_NODE:-}" ] && [ -f "${EMSDK_NODE}" ]; then
    abs_path "${EMSDK_NODE}"
    return 0
  fi
  if [ -n "${EMSDK:-}" ] && [ -d "${EMSDK}/node" ]; then
    local entry cand
    while IFS= read -r entry; do
      [ -n "$entry" ] || continue
      cand="${EMSDK}/node/${entry}/bin/node"
      if [ -f "$cand" ]; then
        abs_path "$cand"
        return 0
      fi
    done < <(ls -1 "${EMSDK}/node" 2>/dev/null | LC_ALL=C sort -r)
  fi
  if command -v node >/dev/null 2>&1; then
    command -v node
    return 0
  fi
  return 1
}

EMSDK_NODE_BIN="$(find_emsdk_node_bin || true)"
EMSDK_NODE_DIR=""
if [ -n "$EMSDK_NODE_BIN" ]; then
  EMSDK_NODE_DIR="$(dirname "$EMSDK_NODE_BIN")"
fi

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
  WORK_DIR="$(mktemp -d "/pharo-diff-fuzz.XXXXXX")"
else
  WORK_DIR="$(mktemp -d "${TMP_BASE}/pharo-diff-fuzz.XXXXXX")"
fi
mkdir -p -m 700 "${WORK_DIR}/host"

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

file_mtime_epoch() {
  local p="$1"
  local ts=""
  if ts="$(stat -c '%Y' "$p" 2>/dev/null)" && [ -n "$ts" ]; then
    case "$ts" in *[!0-9]*) ts="" ;; esac
  fi
  if [ -z "$ts" ]; then
    if ts="$(stat -f '%m' "$p" 2>/dev/null)" && [ -n "$ts" ]; then
      case "$ts" in *[!0-9]*) ts="" ;; esac
    fi
  fi
  [ -n "$ts" ] || return 1
  printf '%s\n' "$ts"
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

prune_cache_root() {
  local root="$1"
  local current_key="$2"
  local keep_max="${3:-4}"
  local kept=0
  local ready_path entry_dir entry_name trash_prune

  if [ -n "$current_key" ] && [ -f "${root}/${current_key}/.ready" ]; then
    kept=1
  fi

  while IFS= read -r ready_path; do
    [ -n "$ready_path" ] || continue
    entry_dir="$(dirname "$ready_path")"
    entry_name="$(basename "$entry_dir")"
    case "$entry_name" in
      .*|"") continue ;;
    esac
    [ "$entry_name" = "$current_key" ] && continue
    [ ! -L "$entry_dir" ] || continue
    kept=$((kept + 1))
    if [ "$kept" -le "$keep_max" ]; then
      continue
    fi
    if [ -d "${root}/.lock-${entry_name}" ]; then
      continue
    fi
    trash_prune="${root}/.trash-${entry_name}-$$"
    rm -rf "$trash_prune" 2>/dev/null || true
    if mv "$entry_dir" "$trash_prune" 2>/dev/null; then
      rm -rf "$trash_prune" 2>/dev/null || true
    fi
  done < <(ls -1dt "${root}"/*/.ready 2>/dev/null || true)
}

copy_image_bundle_into() {
  local src_image_abs="$1"
  local src_dir="$2"
  local src_stem="$3"
  local dest_dir="$4"
  local dest_stem="$5"
  local src_file
  cp "$src_image_abs" "${dest_dir}/${dest_stem}.image"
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

build_prepared_host_image_in() {
  local target_dir="$1"
  local stem="$2"
  local load_st="${target_dir}/load_llvm_st.st"
  local load_log="${target_dir}/load_llvm_st.log"

  copy_image_bundle_into "$HOST_PHARO_IMAGE_ABS" "$HOST_IMG_DIR" "$HOST_IMG_STEM" "$target_dir" "$stem"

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
     #LLVMIRVerifier #LLVMSimCDiffHarness
     #LLVMDiffFuzzTargetedCorpus #LLVMDiffFuzzRandomASTGenerator #LLVMDiffFuzzHarness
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
      run_with_timeout "$HOST_LOAD_TIMEOUT" \
        "$HOST_PHARO_VM_ABS" --headless "${target_dir}/${stem}.image" --no-default-preferences \
        st "$load_st" >"$load_log" 2>&1
  ) || rc=$?
  if [ "$rc" -ne 0 ]; then
    echo "ERROR: failed to load BaselineOfLLVM from ${LLVM_ST_ABS}/src (rc=${rc})" >&2
    cat "$load_log" >&2 || true
    exit "$rc"
  fi
  rm -rf "$load_st" "$load_log" "${target_dir}/package-cache"
}

prepare_cached_host_image() {
  local host_work_dir="${WORK_DIR}/host"
  local cache_root="${LLVMIR_COMPILER_CACHE_DIR:-}"
  if [ -z "$cache_root" ]; then
    cache_root="$(resolve_default_cache_root)"
  fi
  if [ "$cache_root" = "none" ] || [ "$cache_root" = "off" ] || [ "$cache_root" = "0" ]; then
    build_prepared_host_image_in "$host_work_dir" "$HOST_IMG_STEM"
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
  img_hash="$(hash_file "$HOST_PHARO_IMAGE_ABS")"
  src_hash="$(
    cd "${LLVM_ST_ABS}/src" && \
    find . -type f \( -name '*.st' -o -name '.properties' -o -name '*.properties' \) | LC_ALL=C sort | while IFS= read -r rel; do
      printf '%s\n' "$rel"
      wc -c < "$rel"
      cat "$rel"
    done | hash_stdin
  )"
  cache_key="$(printf 'm9e-v1\n%s\n%s\n%s\n' "$HOST_PHARO_IMAGE_ABS" "$img_hash" "$src_hash" | hash_stdin)"

  local cache_entry="${cache_root}/${cache_key}"
  local ready_marker="${cache_entry}/.ready"
  local cached_img="${cache_entry}/${HOST_IMG_STEM}.image"
  local lock_dir="${cache_root}/.lock-${cache_key}"

  if [ ! -f "$ready_marker" ] || [ ! -f "$cached_img" ]; then
    local lock_acquired=0
    local lock_wait=0
    local lock_start_sec=$SECONDS
    local max_wait_sec=$((HOST_LOAD_TIMEOUT + 60))
    local max_wait_ticks=$(( (HOST_LOAD_TIMEOUT + 60) * 5 ))
    local no_pid_ticks=0
    local no_pid_start_sec=$SECONDS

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
          no_pid_ticks=0
          no_pid_start_sec=$SECONDS
          local holder_pid
          holder_pid="$(cat "${lock_dir}/pid" 2>/dev/null || true)"
          if [ -n "$holder_pid" ] && ! kill -0 "$holder_pid" 2>/dev/null; then
            sleep 1
            if [ -f "${lock_dir}/pid" ] && [ "$(cat "${lock_dir}/pid" 2>/dev/null || true)" = "$holder_pid" ] && ! kill -0 "$holder_pid" 2>/dev/null; then
              rm -rf "$lock_dir" 2>/dev/null || true
              continue
            fi
          fi
        elif [ -d "$lock_dir" ]; then
          no_pid_ticks=$((no_pid_ticks + 1))
          local reclaim_pidless=0
          if [ $((SECONDS - no_pid_start_sec)) -gt 30 ] || [ "$no_pid_ticks" -gt 150 ]; then
            reclaim_pidless=1
          else
            local lock_mtime now_ep
            lock_mtime="$(file_mtime_epoch "$lock_dir" || true)"
            now_ep="$(date +%s 2>/dev/null || true)"
            if [ -n "$lock_mtime" ] && [ -n "$now_ep" ] && [ $((now_ep - lock_mtime)) -gt 30 ]; then
              reclaim_pidless=1
            fi
          fi
          if [ "$reclaim_pidless" -eq 1 ] && [ -d "$lock_dir" ] && [ ! -f "${lock_dir}/pid" ]; then
            rm -rf "$lock_dir" 2>/dev/null || true
            no_pid_ticks=0
            no_pid_start_sec=$SECONDS
            continue
          fi
        fi
        sleep 0.2 2>/dev/null || sleep 1
        lock_wait=$((lock_wait + 1))
        if [ $((SECONDS - lock_start_sec)) -ge "$max_wait_sec" ] || [ "$lock_wait" -gt "$max_wait_ticks" ]; then
          echo "ERROR: timed out waiting for cached image lock after ${max_wait_sec}s: $lock_dir" >&2
          exit 1
        fi
      fi
    done

    if [ "$lock_acquired" -eq 1 ]; then
      if [ ! -f "$ready_marker" ] || [ ! -f "$cached_img" ]; then
        CACHE_STAGE_DIR="${cache_root}/.stage-${cache_key}-$$"
        rm -rf "$CACHE_STAGE_DIR"
        mkdir -p -m 700 "$CACHE_STAGE_DIR"
        build_prepared_host_image_in "$CACHE_STAGE_DIR" "$HOST_IMG_STEM"
        touch "${CACHE_STAGE_DIR}/.ready"
        if [ -e "$cache_entry" ]; then
          local trash_dir="${cache_root}/.trash-${cache_key}-$$"
          rm -rf "$trash_dir" 2>/dev/null || true
          mv "$cache_entry" "$trash_dir" 2>/dev/null || rm -rf "$cache_entry"
          rm -rf "$trash_dir" 2>/dev/null || true
        fi
        mv "$CACHE_STAGE_DIR" "$cache_entry"
        CACHE_STAGE_DIR=""
        prune_cache_root "$cache_root" "$cache_key" 4
      fi
      rm -rf "$lock_dir" 2>/dev/null || true
      CACHE_LOCK_HELD=""
    fi
  fi

  verify_owned_non_symlink "$cache_entry" "cached image directory" "$cur_uid"
  verify_owned_non_symlink "$ready_marker" "cached ready marker" "$cur_uid"
  verify_owned_non_symlink "$cached_img" "cached Pharo image" "$cur_uid"

  cp "$cached_img" "${host_work_dir}/${HOST_IMG_STEM}.image"
  chmod u+w "${host_work_dir}/${HOST_IMG_STEM}.image" 2>/dev/null || true
  if [ -e "${cache_entry}/${HOST_IMG_STEM}.changes" ]; then
    verify_owned_non_symlink "${cache_entry}/${HOST_IMG_STEM}.changes" "cached Pharo changes" "$cur_uid"
    cp "${cache_entry}/${HOST_IMG_STEM}.changes" "${host_work_dir}/${HOST_IMG_STEM}.changes"
    chmod u+w "${host_work_dir}/${HOST_IMG_STEM}.changes" 2>/dev/null || true
  fi
  if [ -e "${cache_entry}/pharo.version" ]; then
    verify_owned_non_symlink "${cache_entry}/pharo.version" "cached pharo.version" "$cur_uid"
    cp "${cache_entry}/pharo.version" "${host_work_dir}/pharo.version"
  fi
  for src_file in "${HOST_IMG_DIR}"/*.sources; do
    if [ -f "$src_file" ]; then
      ln -sf "$src_file" "${host_work_dir}/$(basename "$src_file")"
    fi
  done
}

prepare_cached_host_image
HOST_RUN_IMAGE="${WORK_DIR}/host/${HOST_IMG_STEM}.image"

run_harness_selector() {
  local selector="$1"
  local driver_st="${WORK_DIR}/host/driver_${selector}.st"
  cat > "$driver_st" <<EOF
LLVMDiffFuzzHarness ${selector}.
Smalltalk exit: 0.
EOF
  (
    cd "${WORK_DIR}/host"
    DIFF_FUZZ_WORK_DIR="$WORK_DIR" \
    DIFF_FUZZ_REPO_ROOT="$REPO_ROOT" \
    DIFF_FUZZ_CALLER_PWD="$CALLER_PWD" \
    DIFF_FUZZ_IMAGE="$TARGET_IMAGE_DISPLAY" \
    DIFF_FUZZ_SEED="$SEED" \
    DIFF_FUZZ_CASES="$CASES" \
    DIFF_FUZZ_ITERS="$ITERS" \
    DIFF_FUZZ_DEBUG_CASES="$DEBUG_CASES" \
    DIFF_FUZZ_VMS_FILTER="$VMS_FILTER" \
    DIFF_FUZZ_REF="$REF_NAME" \
    DIFF_FUZZ_NO_SHRINK="$NO_SHRINK" \
      run_with_timeout "$HOST_TIMEOUT" \
        "$HOST_PHARO_VM_ABS" --headless "$HOST_RUN_IMAGE" --no-default-preferences st "$driver_st"
  )
}

# Write explicit --vm specs (if any) for LLVMDiffFuzzHarness>>cliPrepareFromEnv
: > "${WORK_DIR}/vm_specs.txt"
for _spec in ${VM_SPECS[@]+"${VM_SPECS[@]}"}; do
  printf '%s\n' "$_spec" >> "${WORK_DIR}/vm_specs.txt"
done

# Step 1: Validate flags/oracles, print header, and emit deterministic batch .st script(s)
run_harness_selector "cliPrepareFromEnv"

# Verify executable bit in bash for any non-.js VM binary
while IFS=$'\t' read -r _idx _vname _vpath _is_wasm _is_dbg _is_ref _exp_jit _exp_aot _exp_cnt _script_path; do
  [ -n "$_idx" ] || continue
  case "$_vpath" in
    *.js|*.JS)
      if [ ! -f "$_vpath" ] || [ ! -r "$_vpath" ]; then
        echo "ERROR: Explicit VM script not found or not readable: ${_vname} -> ${_vpath}" >&2
        exit 2
      fi
      if [ -z "$EMSDK_NODE_BIN" ]; then
        echo "ERROR: node runtime not found (set EMSDK_NODE, EMSDK, or add node to PATH) for Wasm lane ${_vname}" >&2
        exit 2
      fi
      ;;
    *)
      if [ ! -f "$_vpath" ] || [ ! -x "$_vpath" ]; then
        echo "ERROR: Explicit VM binary not found or not executable: ${_vname} -> ${_vpath}" >&2
        exit 2
      fi
      ;;
  esac
done < "${WORK_DIR}/lanes.tsv"

exec_target_vm_script() {
  local vm_path="$1"
  local is_wasm="$2"
  local exp_jit="$3"
  local exp_aot="$4"
  local image_file="$5"
  local script_file="$6"
  local timeout_s="$7"
  local log_file="$8"
  local rc_file="$9"
  local lane_dir
  lane_dir="$(dirname "$image_file")"

  local rc=0
  (
    cd "$lane_dir"
    if [ "$exp_jit" = "1" ]; then
      export LLVMIR_JIT_STATS=1
    fi
    if [ "$exp_aot" = "1" ]; then
      export LLVMIR_AOT_STATS=1
    fi
    if [ "$is_wasm" = "1" ] && [ -n "$EMSDK_NODE_DIR" ]; then
      export PATH="${EMSDK_NODE_DIR}:${PATH}"
      export NODE="${EMSDK_NODE_BIN}"
    fi
    case "$vm_path" in
      *.js|*.JS)
        # shellcheck disable=SC2086
        run_with_timeout "$timeout_s" \
          "$EMSDK_NODE_BIN" ${NODE_OPTIONS_WASM:-} "$vm_path" \
          --headless "$image_file" --no-default-preferences st --quit "$script_file" \
          >"$log_file" 2>&1
        ;;
      *)
        run_with_timeout "$timeout_s" \
          "$vm_path" --headless "$image_file" --no-default-preferences st --quit "$script_file" \
          >"$log_file" 2>&1
        ;;
    esac
  ) || rc=$?
  if [ "$rc" -eq 124 ] || [ "$rc" -eq 142 ]; then
    printf '\n<TIMEOUT>\n' >> "$log_file"
  fi
  printf '%s\n' "$rc" > "$rc_file"
}

run_lane_worker() {
  local idx="$1"
  local vname="$2"
  local vpath="$3"
  local is_wasm="$4"
  local is_dbg="$5"
  local exp_jit="$6"
  local exp_aot="$7"
  local expected_cnt="$8"
  local cur_script="$9"

  local lane_dir="${WORK_DIR}/lane-${idx}"
  mkdir -p -m 700 "$lane_dir"
  copy_image_bundle_into "$TARGET_IMAGE_ABS" "$TARGET_IMG_DIR" "$TARGET_IMG_STEM" "$lane_dir" "target"
  local lane_img="${lane_dir}/target.image"

  local t0 t1
  t0="$(now_millis)"

  local attempt=1
  local rem_cnt="$expected_cnt"
  while [ "$rem_cnt" -gt 0 ] && [ "$attempt" -le 8 ]; do
    local log_file="${lane_dir}/attempt-${attempt}.log"
    local rc_file="${lane_dir}/attempt-${attempt}.rc"
    exec_target_vm_script "$vpath" "$is_wasm" "$exp_jit" "$exp_aot" "$lane_img" "$cur_script" "$TIMEOUT_SECS" "$log_file" "$rc_file"

    local done_cnt=0
    done_cnt="$(grep -c '^CASE[[:space:]]' "$log_file" 2>/dev/null || true)"
    case "$done_cnt" in ''|*[!0-9]*) done_cnt=0 ;; esac
    if [ "$done_cnt" -ge "$rem_cnt" ]; then
      break
    fi

    # Mid-batch crash or timeout: find last BEGIN <cid> without a matching CASE <cid>
    local last_began=""
    last_began="$(awk '
      /^BEGIN[[:space:]]+[^[:space:]]+[[:space:]]*$/ { began = $2 }
      /^CASE[[:space:]]+[^[:space:]]+[[:space:]]/ { if ($2 == began) began = "" }
      END { if (began != "") print began }
    ' "$log_file" 2>/dev/null || true)"
    if [ -z "$last_began" ] || [ "$attempt" -ge 8 ]; then
      break
    fi

    local next_script="${lane_dir}/remaining-$((attempt + 1)).st"
    local emit_st="${lane_dir}/emit_rem_${attempt}.st"
    cat > "$emit_st" <<'EOF'
LLVMDiffFuzzHarness cliEmitRemainingFromEnv.
Smalltalk exit: 0.
EOF
    (
      cd "${WORK_DIR}/host"
      DIFF_FUZZ_SEED="$SEED" \
      DIFF_FUZZ_CASES="$CASES" \
      DIFF_FUZZ_ITERS="$ITERS" \
      DIFF_FUZZ_DEBUG_CASES="$DEBUG_CASES" \
      DIFF_FUZZ_LANE_IS_DEBUG="$is_dbg" \
      DIFF_FUZZ_AFTER_CASE_ID="$last_began" \
      DIFF_FUZZ_OUT_SCRIPT="$next_script" \
        run_with_timeout "$HOST_TIMEOUT" \
          "$HOST_PHARO_VM_ABS" --headless "$HOST_RUN_IMAGE" --no-default-preferences st "$emit_st"
    )
    if [ ! -s "$next_script" ]; then
      break
    fi
    rem_cnt="$(grep -c '^runOne value: ' "$next_script" 2>/dev/null || true)"
    case "$rem_cnt" in ''|*[!0-9]*) rem_cnt=0 ;; esac
    if [ "$rem_cnt" -le 0 ]; then
      break
    fi
    copy_image_bundle_into "$TARGET_IMAGE_ABS" "$TARGET_IMG_DIR" "$TARGET_IMG_STEM" "$lane_dir" "target"
    cur_script="$next_script"
    attempt=$((attempt + 1))
  done

  t1="$(now_millis)"
  printf '%s\n' "$((t1 - t0))" > "${lane_dir}/elapsed_ms.txt"
}

# Step 2: Execute all VM lanes in parallel on isolated disposable target image copies
WALL_T0="$(now_millis)"
WORKER_PIDS=()
while IFS=$'\t' read -r _idx _vname _vpath _is_wasm _is_dbg _is_ref _exp_jit _exp_aot _exp_cnt _script_path; do
  [ -n "$_idx" ] || continue
  run_lane_worker "$_idx" "$_vname" "$_vpath" "$_is_wasm" "$_is_dbg" "$_exp_jit" "$_exp_aot" "$_exp_cnt" "$_script_path" &
  WORKER_PIDS+=("$!")
done < "${WORK_DIR}/lanes.tsv"

for _pid in ${WORKER_PIDS[@]+"${WORKER_PIDS[@]}"}; do
  wait "$_pid"
done
WALL_T1="$(now_millis)"
WALL_MS="$((WALL_T1 - WALL_T0))"

lookup_lane_field() {
  local target_idx="$1"
  local col="$2"
  awk -F'\t' -v idx="$target_idx" -v c="$col" '$1 == idx { print $c; exit }' "${WORK_DIR}/lanes.tsv"
}

run_solo_for_shrink() {
  local lane_idx="$1"
  local script_file="$2"
  local log_file="$3"
  local rc_file="$4"
  local vpath is_wasm is_dbg exp_jit exp_aot solo_timeout solo_dir
  vpath="$(lookup_lane_field "$lane_idx" 3)"
  is_wasm="$(lookup_lane_field "$lane_idx" 4)"
  is_dbg="$(lookup_lane_field "$lane_idx" 5)"
  exp_jit="$(lookup_lane_field "$lane_idx" 7)"
  exp_aot="$(lookup_lane_field "$lane_idx" 8)"
  solo_timeout=25
  if [ "$is_wasm" = "1" ] || [ "$is_dbg" = "1" ]; then
    solo_timeout=45
  fi
  solo_dir="${WORK_DIR}/solo-${lane_idx}"
  rm -rf "$solo_dir"
  mkdir -p -m 700 "$solo_dir"
  copy_image_bundle_into "$TARGET_IMAGE_ABS" "$TARGET_IMG_DIR" "$TARGET_IMG_STEM" "$solo_dir" "target"
  exec_target_vm_script "$vpath" "$is_wasm" "$exp_jit" "$exp_aot" "${solo_dir}/target.image" "$script_file" "$solo_timeout" "$log_file" "$rc_file"
}

# Step 3: Verify outputs across all lanes (and shrink any failing random AST case)
VERIFY_OUT_LOG="${WORK_DIR}/verify_out.log"
VERIFY_RC=0
DIFF_FUZZ_WALL_MS="$WALL_MS" DIFF_FUZZ_SKIP_SUMMARY="0" run_harness_selector "cliVerifyFromEnv" >"$VERIFY_OUT_LOG" || VERIFY_RC=$?
cat "$VERIFY_OUT_LOG"

if [ "$VERIFY_RC" -eq 3 ] && [ -f "${WORK_DIR}/shrink_plan.tsv" ]; then
  while IFS=$'\t' read -r _scid _soracle_idx _sbad_idx _sorig_status; do
    [ -n "$_scid" ] || continue
    _sdir="${WORK_DIR}/shrink-${_scid}"
    rm -rf "$_sdir"
    mkdir -p -m 700 "$_sdir"
    while true; do
      _step_rc=0
      DIFF_FUZZ_SHRINK_CID="$_scid" \
      DIFF_FUZZ_SHRINK_ORIG_STATUS="$_sorig_status" \
      DIFF_FUZZ_SHRINK_DIR="$_sdir" \
        run_harness_selector "cliShrinkStepFromEnv" || _step_rc=$?
      if [ "$_step_rc" -eq 0 ]; then
        break
      elif [ "$_step_rc" -eq 10 ]; then
        run_solo_for_shrink "$_soracle_idx" "${_sdir}/cand.st" "${_sdir}/oracle.log" "${_sdir}/oracle.rc"
        run_solo_for_shrink "$_sbad_idx" "${_sdir}/cand.st" "${_sdir}/bad.log" "${_sdir}/bad.rc"
      else
        break
      fi
    done
  done < "${WORK_DIR}/shrink_plan.tsv"

  VERIFY_RC=0
  DIFF_FUZZ_WALL_MS="$WALL_MS" DIFF_FUZZ_SKIP_SUMMARY="1" run_harness_selector "cliVerifyFromEnv" >"$VERIFY_OUT_LOG" || VERIFY_RC=$?
  cat "$VERIFY_OUT_LOG"
fi

if [ "$VERIFY_RC" -ne 0 ]; then
  exit "$VERIFY_RC"
fi
if ! grep -Eq "diff_fuzz: ALL [0-9]+/[0-9]+ compared cases PASSED" "$VERIFY_OUT_LOG"; then
  echo "ERROR: run-diff-fuzz.sh verify phase exited 0 without mandatory 'diff_fuzz: ALL N/M compared cases PASSED' marker" >&2
  exit 1
fi
