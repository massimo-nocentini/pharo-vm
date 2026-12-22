#!/usr/bin/env bash
# run-stress-runtime.sh - Zero-Python, Pharo-native adversarial runtime hardening
#                         stress suite driver (`LLVMRuntimeStressSuite` in `llvm.st`).
#
# Emits all 12 adversarial runtime stress `.st` snippets (`s1`..`s12`) via
# `LLVMRuntimeStressSuite`, executes each selected case in an isolated disposable
# copy of `--image` under timeout (never mutating original `.image`/`.changes`
# files), verifies exact `STRESS_OK:PASS_S*` sentinel outputs via
# `LLVMRuntimeStressSuite`, and exits non-zero on any failure.
#
# Usage:
#   scripts/run-stress-runtime.sh \
#     --vm <pharo_vm_path> \
#     --image <pharo_image_path> \
#     [--timeout <seconds>] \
#     [--case|--only|--filter <substring>]... \
#     [--env <KEY=VAL>]... \
#     [--host-vm <pharo_vm_path>] \
#     [--host-image <pharo_image_path>] \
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

now_seconds_2dp() {
  if command -v perl >/dev/null 2>&1; then
    perl -MTime::HiRes=time -e 'printf "%.6f\n", time' 2>/dev/null || printf '%s\n' "$SECONDS"
  else
    printf '%s\n' "$SECONDS"
  fi
}

elapsed_2dp() {
  local t0="$1"
  local t1="$2"
  awk -v a="$t0" -v b="$t1" 'BEGIN { d = b - a; if (d < 0) d = 0; printf "%5.2f", d }'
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

usage() {
  cat <<'EOF'
Usage: run-stress-runtime.sh --vm <path> --image <path> [options]

Options:
  --vm <path>                   Target Pharo VM executable under test (required)
  --image <path>                Target Pharo .image file (copied per case; required)
  --timeout <seconds>           Per-case timeout in seconds (default: 120)
  --case <substr>               Filter case names by substring (repeatable)
  --only <substr>               Alias for --case (repeatable; comma-separated supported)
  --filter <substr>             Alias for --case (repeatable; comma-separated supported)
  --env <KEY=VAL>               Extra per-case environment variable override (repeatable), such as
                                LLVMIR_JIT_ARENA_KB=1024 for a small JIT code arena, flushed often
  --host-vm <path>              Host Pharo VM used to load llvm.st driver (default: --vm)
  --host-image <path>           Host Pharo .image used to load llvm.st driver (default: --image)
  --llvm-st <dir>               llvm.st repository root containing src/BaselineOfLLVM (env: LLVMIR_LLVM_ST_DIR / LLVM_ST_DIR)
  -h, --help                    Show this help
EOF
}

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

TARGET_VM=""
TARGET_IMAGE=""
CASE_TIMEOUT="120"
HOST_VM="${LLVMIR_HOST_PHARO_VM:-}"
HOST_IMAGE="${LLVMIR_HOST_PHARO_IMAGE:-}"
LLVM_ST="${LLVMIR_LLVM_ST_DIR:-${LLVM_ST_DIR:-}}"
DRIVER_TIMEOUT="${LLVMIR_TIMEOUT:-900}"

FILTERS=()
EXTRA_ENVS=()

while [ $# -gt 0 ]; do
  case "$1" in
    --*=*)
      _opt="${1%%=*}"
      _val="${1#*=}"
      shift
      set -- "$_opt" "$_val" "$@"
      ;;
    --vm)
      [ $# -ge 2 ] || { echo "ERROR: --vm requires an argument" >&2; exit 2; }
      TARGET_VM="$2"
      shift 2
      ;;
    --image)
      [ $# -ge 2 ] || { echo "ERROR: --image requires an argument" >&2; exit 2; }
      TARGET_IMAGE="$2"
      shift 2
      ;;
    --timeout)
      [ $# -ge 2 ] || { echo "ERROR: --timeout requires an argument" >&2; exit 2; }
      CASE_TIMEOUT="$2"
      shift 2
      ;;
    --case|--only|--filter)
      [ $# -ge 2 ] || { echo "ERROR: $1 requires an argument" >&2; exit 2; }
      IFS=',' read -r -a _parts <<< "$2"
      for _p in ${_parts[@]+"${_parts[@]}"}; do
        [ -n "$_p" ] && FILTERS+=("$_p")
      done
      shift 2
      ;;
    --env)
      [ $# -ge 2 ] || { echo "ERROR: --env requires KEY=VAL" >&2; exit 2; }
      case "$2" in
        *=*) EXTRA_ENVS+=("$2") ;;
        *) echo "ERROR: --env argument must be KEY=VAL, got: $2" >&2; exit 2 ;;
      esac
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

if [ -z "$TARGET_VM" ] || [ -z "$TARGET_IMAGE" ]; then
  echo "ERROR: --vm and --image are required" >&2
  usage >&2
  exit 2
fi

if [ ! -f "$TARGET_VM" ] || [ ! -x "$TARGET_VM" ]; then
  echo "ERROR: --vm binary not an executable file: $TARGET_VM" >&2
  exit 2
fi
if [ ! -f "$TARGET_IMAGE" ] || [ ! -r "$TARGET_IMAGE" ]; then
  echo "ERROR: --image not a readable file: $TARGET_IMAGE" >&2
  exit 2
fi
if ! printf '%s\n' "$CASE_TIMEOUT" | grep -Eq '^[1-9][0-9]*$'; then
  echo "ERROR: --timeout must be a positive integer, got: $CASE_TIMEOUT" >&2
  exit 2
fi

TARGET_VM_ABS="$(abs_path "$TARGET_VM")"
TARGET_IMAGE_ABS="$(abs_path "$TARGET_IMAGE")"
TARGET_IMG_DIR="$(cd "$(dirname "$TARGET_IMAGE_ABS")" && pwd)"
TARGET_IMG_BASE="$(basename "$TARGET_IMAGE_ABS")"
TARGET_IMG_STEM="${TARGET_IMG_BASE%.image}"

if [ -z "$HOST_VM" ]; then
  HOST_VM="$TARGET_VM_ABS"
fi
if [ -z "$HOST_IMAGE" ]; then
  HOST_IMAGE="$TARGET_IMAGE_ABS"
fi
if [ ! -f "$HOST_VM" ] || [ ! -x "$HOST_VM" ]; then
  echo "ERROR: --host-vm binary not an executable file: $HOST_VM" >&2
  exit 2
fi
if [ ! -f "$HOST_IMAGE" ] || [ ! -r "$HOST_IMAGE" ]; then
  echo "ERROR: --host-image not a readable file: $HOST_IMAGE" >&2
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
       [ -f "${cand}/src/LLVM-VMBackend/LLVMRuntimeStressSuite.class.st" ]; then
      LLVM_ST="$cand"
      break
    fi
  done
fi
if [ -z "$LLVM_ST" ] || [ ! -d "${LLVM_ST}/src/BaselineOfLLVM" ]; then
  echo "ERROR: llvm.st repository (with src/BaselineOfLLVM and LLVMRuntimeStressSuite) not found; pass --llvm-st DIR or set LLVMIR_LLVM_ST_DIR" >&2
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
  WORK_DIR="$(mktemp -d "/pharo-stress-work.XXXXXX")"
else
  WORK_DIR="$(mktemp -d "$TMP_BASE/pharo-stress-work.XXXXXX")"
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
    local lock_wait=0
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
        lock_wait=$((lock_wait + 1))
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
CASES_DIR="${WORK_DIR}/cases"
mkdir -p "$CASES_DIR"

FILTERS_FILE="${WORK_DIR}/filters.txt"
: > "$FILTERS_FILE"
for f in ${FILTERS[@]+"${FILTERS[@]}"}; do
  printf '%s\n' "$f" >> "$FILTERS_FILE"
done

cat > "${WORK_DIR}/emit_cases.st" <<'SMALLTALK_EMIT'
[
  | env filtersFile casesDir filters |
  env := OSEnvironment current.
  filtersFile := (env at: 'STRESS_FILTERS_FILE') asFileReference.
  casesDir := env at: 'STRESS_CASES_DIR'.
  filters := filtersFile exists
    ifTrue: [ filtersFile contents lines reject: [ :ln | ln trimBoth isEmpty ] ]
    ifFalse: [ #() ].
  LLVMRuntimeStressSuite new
    emitCasesMatching: filters
    intoDirectory: casesDir
] on: Error do: [ :ex |
  Stdio stderr nextPutAll: 'STRESS EMIT ERROR: ' , ex description asString; lf; flush.
  Smalltalk exit: 2 ].
'EMIT_OK'
SMALLTALK_EMIT

STRESS_FILTERS_FILE="$FILTERS_FILE" \
STRESS_CASES_DIR="$CASES_DIR" \
  run_with_timeout "$DRIVER_TIMEOUT" \
    "$HOST_VM_ABS" --headless "$DRIVER_IMAGE" --no-default-preferences \
    eval "$(cat "${WORK_DIR}/emit_cases.st")" >/dev/null

while IFS=$'\t' read -r idx case_name st_file env_file _sentinel; do
  [ -n "$case_name" ] || continue
  case_work="${WORK_DIR}/run_${idx}_${case_name}"
  copy_image_bundle "$TARGET_IMAGE_ABS" "$TARGET_IMG_DIR" "$TARGET_IMG_STEM" "$case_work" "$TARGET_IMG_STEM"
  case_img="${case_work}/${TARGET_IMG_STEM}.image"
  case_st="${CASES_DIR}/${st_file}"
  case_env_path="${CASES_DIR}/${env_file}"

  env_args=()
  if [ -f "$case_env_path" ]; then
    while IFS= read -r kv; do
      [ -n "$kv" ] && env_args+=("$kv")
    done < "$case_env_path"
  fi
  for extra_kv in ${EXTRA_ENVS[@]+"${EXTRA_ENVS[@]}"}; do
    env_args+=("$extra_kv")
  done

  t0="$(now_seconds_2dp)"
  rc=0
  (
    cd "$case_work"
    run_with_timeout "$CASE_TIMEOUT" \
      env ${env_args[@]+"${env_args[@]}"} \
        "$TARGET_VM_ABS" --headless "$case_img" --no-default-preferences \
        eval "$(cat "$case_st")" \
        >"${CASES_DIR}/${case_name}.out" \
        2>"${CASES_DIR}/${case_name}.err"
  ) || rc=$?
  t1="$(now_seconds_2dp)"

  if [ "$rc" -eq 124 ] || [ "$rc" -eq 142 ]; then
    rc=-9
    printf '\nTIMEOUT\n' >> "${CASES_DIR}/${case_name}.err"
  fi
  printf '%s\n' "$rc" > "${CASES_DIR}/${case_name}.rc"
  elapsed_2dp "$t0" "$t1" > "${CASES_DIR}/${case_name}.time"
  rm -rf "$case_work"
done < "${CASES_DIR}/manifest.tsv"

cat > "${WORK_DIR}/verify_cases.st" <<'SMALLTALK_VERIFY'
[
  | env summary |
  env := OSEnvironment current.
  summary := LLVMRuntimeStressSuite new
    verifyRunDirectory: (env at: 'STRESS_CASES_DIR')
    vmPath: (env at: 'STRESS_TARGET_VM')
    imagePath: (env at: 'STRESS_TARGET_IMAGE').
  (ZnCharacterWriteStream on: Stdio stdout encoding: 'utf8')
    nextPutAll: (summary at: 'reportText');
    lf;
    flush.
  (summary at: 'allPassed') ifFalse: [ Smalltalk exit: 1 ]
] on: Error do: [ :ex |
  Stdio stderr nextPutAll: 'STRESS VERIFY ERROR: ' , ex description asString; lf; flush.
  Smalltalk exit: 1 ].
''
SMALLTALK_VERIFY

verify_rc=0
STRESS_CASES_DIR="$CASES_DIR" \
STRESS_TARGET_VM="$TARGET_VM_ABS" \
STRESS_TARGET_IMAGE="$TARGET_IMAGE_ABS" \
  run_with_timeout "$DRIVER_TIMEOUT" \
    "$HOST_VM_ABS" --headless "$DRIVER_IMAGE" --no-default-preferences \
    eval "$(cat "${WORK_DIR}/verify_cases.st")" > "${WORK_DIR}/verify_report.txt" || verify_rc=$?

sed '/^'\'''\''$/d' "${WORK_DIR}/verify_report.txt"
exit "$verify_rc"
