#!/usr/bin/env bash
# compile-aot-profile.sh - Zero-Python, Pharo-native LLVM-IR VM backend compiler
#                          & invariant verifier driver (Pass 1 native &
#                          WebAssembly interpreters and interp bridge, Pass 2
#                          stencils & ELF64 extractor, Pass 3 Offline
#                          Whole-Method AOT, build-time IR/stencil/SIMD
#                          verification, and SUnit test runner via `llvm.st`).
#
# Operates on a content-addressed cached Pharo image (built safely under a
# portable mkdir lock) copied into a disposable mktemp directory per invocation
# so original .image/.changes files are never mutated and parallel CMake builds
# never contend.
#
# Usage:
#   scripts/compile-aot-profile.sh \
#     [--canonical <canonical.ll>] \
#     --profile <profile.json> \
#     --target <x86_64|aarch64|wasm64> \
#     [--os <linux|darwin|emscripten>] \
#     [--address32] \
#     [--with-jit] \
#     [--pin-policy <auto|m6|none>] \
#     [--debug-info] \
#     [-o|--output <out.ll>] \
#     [--vm <pharo_vm_path>] \
#     [--image <pharo_image_path>] \
#     [--llvm-st <llvm.st_repo_dir>] \
#     [--opt <opt_path>] \
#     [--llc <llc_path>] \
#     [--no-llvm-tools] \
#     [--run-tests]
#
# Positional compatibility:
#   scripts/compile-aot-profile.sh [canonical.ll] <profile.json> [options]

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

CALLER_PWD="$(pwd)"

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

usage() {
  cat <<'EOF'
Usage:
  compile-aot-profile.sh [--mode aot-profile] [canonical.ll] <profile.json> --target <x86_64|aarch64|wasm64> [options]
  compile-aot-profile.sh --mode prepare-interp --interp <interp.c> --bridge-dir <dir> [--with-jit] [--with-aot] -o <out.c> [options]
  compile-aot-profile.sh --mode lower-pass1 --canonical <canonical.ll> [--arch <x86_64|aarch64>] [--os <linux|darwin>] [--with-jit] [--with-aot] [-o <interp_pass1.ll>] [options]
  compile-aot-profile.sh --mode lower-pass1-wasm --canonical <canonical.ll> [--address32] [--with-aot] [-o <interp_pass1_wasm.ll>] [options]
  compile-aot-profile.sh --mode lower-pass2 --canonical <canonical.ll> --target <x86_64|aarch64> -o <stencils.ll> [options]
  compile-aot-profile.sh --mode extract-stencils --object <stencils.o> [--arch <x86_64|aarch64>] [--annotate-machine-code|--objdump <path>] -o <stencils.h> [options]
  compile-aot-profile.sh --mode verify-ir --self-test [options]
  compile-aot-profile.sh --mode verify-ir --verify-mode <pass1-native|pass1-wasm|pass2-stencils|pass3-aot|simd-prims> [--mutate-real] [verify-options] <input.ll> [...]
  compile-aot-profile.sh --run-tests [options]

Options:
  --mode <mode>                 Subcommand mode: aot-profile (default) | prepare-interp | lower-pass1 | lower-pass1-wasm | lower-pass2 | extract-stencils | verify-ir
  --verify-mode <submode>       Verification submode for --mode verify-ir: pass1-native | pass1-wasm | pass2-stencils | pass3-aot | simd-prims
  --self-test                   Run built-in positive/negative LLVMIRVerifier invariant self-tests (--mode verify-ir)
  --mutate-real                 Mutate real artifact in memory and assert LLVMIRVerifier checks fire (--mode verify-ir)
  --canonical <path>            canonical.ll input (required for lower-pass1, lower-pass1-wasm, lower-pass2; optional for aot-profile, verify-ir & --run-tests)
  --profile <path>              Pass 3 AOT profile JSON path (--mode aot-profile)
  --interp <path>               Generated StackInterpreter interp.c input (--mode prepare-interp)
  --bridge-dir <dir>            src/llvmir/src directory containing runtime_bridge.inc (--mode prepare-interp)
  --object, --obj <path>        Compiled object .o input (--mode extract-stencils or --mode verify-ir --verify-mode simd-prims)
  --header <path>               Extracted stencils_<arch>.h header (--mode verify-ir --verify-mode pass2-stencils)
  --jit-inc <path>              src/llvmir/src/jit_pass2.inc hole/jitOutEntry check input (--mode verify-ir --verify-mode pass2-stencils)
  --no-simd                     Allow scalar-only IR in simd-prims verification (e.g. WASM_SIMD128=OFF)
  --expect-simd <0|1>           Explicitly set whether SIMD vector ops are required in simd-prims verification
  --stamp <path>                Stamp file written on successful --mode verify-ir verification
  --arch <arch>                 Target/expected architecture for lower-pass1, extract-stencils, or verify-ir (pass1-native/pass2-stencils): x86_64 | aarch64
  --annotate-machine-code       Compute pure-Smalltalk x86-64 JCC masks & AArch64 RSB/x18 machine-code checks
  --objdump <path>              llvm-objdump path for verify-ir simd-prims disassembly check (also enables --annotate-machine-code in extract-stencils)
  --target <arch>               Target architecture: x86_64 | aarch64 | wasm64 (x86_64 | aarch64 for lower-pass2)
  --os <os>                     Target OS ABI: linux | darwin | emscripten (linux | darwin for lower-pass1)
  --address32                   Wasm MEMORY64=2 (i32 address locals; lower-pass1-wasm & aot-profile)
  --with-jit, --jit             Enable Pass 2 JIT hooks (prepare-interp, lower-pass1) or Entry-0 wrappers (aot-profile)
  --with-aot, --aot             Enable Pass 3 AOT hooks (prepare-interp, lower-pass1, lower-pass1-wasm)
  --pin-policy <policy>         Native --with-jit pin policy: auto | m6 | none (default: auto)
  --preserve-most <0|1>         Native Pass 3 AOT cold helpers preserve_mostcc toggle (env: AOT_PRESERVE_MOST)
  --debug-info                  Native: emit DWARF subprogram & bytecode-PC line metadata
  -o, --output <path>           Output file path (required for prepare-interp, lower-pass2, extract-stencils; stdout if omitted for lower-pass1, lower-pass1-wasm, aot-profile)
  --vm <path>                   Pharo headless VM executable (env: LLVMIR_PHARO_VM)
  --image <path>                Pharo base .image file (env: LLVMIR_PHARO_IMAGE / LLVMIR_VMMAKER_IMAGE)
  --llvm-st <dir>               llvm.st repository root containing src/BaselineOfLLVM (env: LLVMIR_LLVM_ST_DIR / LLVM_ST_DIR)
  --opt <path>                  Path to LLVM opt binary (exported as LLVMIR_OPT for --run-tests)
  --llc <path>                  Path to LLVM llc binary (exported as LLVMIR_LLC for --run-tests)
  --no-llvm-tools               Skip opt/llc/llvm-dwarfdump verification in --run-tests (offline emergencies)
  --run-tests                   Run all LLVM-Compiler-Tests, LLVM-Orc-Tests & LLVM-VMBackend-Tests SUnit suites + LLVM IR/ISA gates
  -h, --help                    Show this help
EOF
}

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

MODE="aot-profile"
MODE_SET=0
VERIFY_MODE=""
VERIFY_SELF_TEST=0
VERIFY_MUTATE_REAL=0
VERIFY_HEADER=""
VERIFY_JIT_INC=""
VERIFY_STAMP=""
VERIFY_NO_SIMD=0
VERIFY_INPUTS=()
CANONICAL=""
PROFILE=""
INTERP_FILE=""
BRIDGE_DIR=""
OBJECT_FILE=""
OBJDUMP_BIN=""
EXPECTED_ARCH=""
ANNOTATE_MACHINE_CODE=0
TARGET=""
TARGET_OS=""
ADDRESS32=0
WITH_JIT=0
WITH_AOT=0
PIN_POLICY="auto"
PRESERVE_MOST="${AOT_PRESERVE_MOST:-}"
DEBUG_INFO=0
OUT_FILE=""
PHARO_VM="${LLVMIR_PHARO_VM:-}"
PHARO_IMAGE="${LLVMIR_PHARO_IMAGE:-${LLVMIR_VMMAKER_IMAGE:-}}"
LLVM_ST="${LLVMIR_LLVM_ST_DIR:-${LLVM_ST_DIR:-}}"
OPT_BIN="${LLVMIR_OPT:-}"
LLC_BIN="${LLVMIR_LLC:-}"
NO_LLVM_TOOLS=0
RUN_TESTS=0
PHARO_TIMEOUT="${LLVMIR_TIMEOUT:-900}"

POS_ARGS=()

while [ $# -gt 0 ]; do
  case "$1" in
    --*=*)
      _opt="${1%%=*}"
      _val="${1#*=}"
      shift
      set -- "$_opt" "$_val" "$@"
      ;;
    --mode)
      [ $# -ge 2 ] || { echo "ERROR: --mode requires an argument" >&2; exit 2; }
      if [ "$MODE" = "verify-ir" ] && [ "$2" != "verify-ir" ]; then
        VERIFY_MODE="$2"
      else
        case "$2" in
          pass1-native|pass1-wasm|pass2-stencils|pass3-aot|simd-prims)
            MODE="verify-ir"
            MODE_SET=1
            VERIFY_MODE="$2"
            ;;
          *)
            MODE="$2"
            MODE_SET=1
            ;;
        esac
      fi
      shift 2
      ;;
    --verify-mode)
      [ $# -ge 2 ] || { echo "ERROR: --verify-mode requires an argument" >&2; exit 2; }
      VERIFY_MODE="$2"
      if [ "$MODE_SET" -eq 0 ]; then
        MODE="verify-ir"
      fi
      shift 2
      ;;
    --self-test)
      VERIFY_SELF_TEST=1
      if [ "$MODE_SET" -eq 0 ]; then
        MODE="verify-ir"
      fi
      shift
      ;;
    --mutate-real)
      VERIFY_MUTATE_REAL=1
      if [ "$MODE_SET" -eq 0 ]; then
        MODE="verify-ir"
      fi
      shift
      ;;
    --header)
      [ $# -ge 2 ] || { echo "ERROR: --header requires an argument" >&2; exit 2; }
      VERIFY_HEADER="$2"
      shift 2
      ;;
    --jit-inc)
      [ $# -ge 2 ] || { echo "ERROR: --jit-inc requires an argument" >&2; exit 2; }
      VERIFY_JIT_INC="$2"
      shift 2
      ;;
    --no-simd)
      VERIFY_NO_SIMD=1
      shift
      ;;
    --expect-simd)
      [ $# -ge 2 ] || { echo "ERROR: --expect-simd requires 0 or 1" >&2; exit 2; }
      case "$2" in
        1|true|TRUE|on|ON|yes|YES) VERIFY_NO_SIMD=0 ;;
        0|false|FALSE|off|OFF|no|NO) VERIFY_NO_SIMD=1 ;;
        *)
          echo "ERROR: invalid --expect-simd '$2' (expected 0 or 1)" >&2
          exit 2
          ;;
      esac
      shift 2
      ;;
    --stamp)
      [ $# -ge 2 ] || { echo "ERROR: --stamp requires an argument" >&2; exit 2; }
      VERIFY_STAMP="$2"
      shift 2
      ;;
    --input)
      [ $# -ge 2 ] || { echo "ERROR: --input requires an argument" >&2; exit 2; }
      VERIFY_INPUTS+=("$2")
      shift 2
      ;;
    --canonical)
      [ $# -ge 2 ] || { echo "ERROR: --canonical requires an argument" >&2; exit 2; }
      CANONICAL="$2"
      shift 2
      ;;
    --profile)
      [ $# -ge 2 ] || { echo "ERROR: --profile requires an argument" >&2; exit 2; }
      PROFILE="$2"
      shift 2
      ;;
    --interp)
      [ $# -ge 2 ] || { echo "ERROR: --interp requires an argument" >&2; exit 2; }
      INTERP_FILE="$2"
      shift 2
      ;;
    --bridge-dir)
      [ $# -ge 2 ] || { echo "ERROR: --bridge-dir requires an argument" >&2; exit 2; }
      BRIDGE_DIR="$2"
      shift 2
      ;;
    --object|--obj)
      [ $# -ge 2 ] || { echo "ERROR: $1 requires an argument" >&2; exit 2; }
      OBJECT_FILE="$2"
      shift 2
      ;;
    --arch)
      [ $# -ge 2 ] || { echo "ERROR: --arch requires an argument" >&2; exit 2; }
      EXPECTED_ARCH="$2"
      shift 2
      ;;
    --annotate-machine-code)
      ANNOTATE_MACHINE_CODE=1
      shift
      ;;
    --objdump)
      [ $# -ge 2 ] || { echo "ERROR: --objdump requires an argument" >&2; exit 2; }
      OBJDUMP_BIN="$2"
      if [ -n "$2" ]; then
        ANNOTATE_MACHINE_CODE=1
      fi
      shift 2
      ;;
    --target)
      [ $# -ge 2 ] || { echo "ERROR: --target requires an argument" >&2; exit 2; }
      TARGET="$2"
      shift 2
      ;;
    --os)
      [ $# -ge 2 ] || { echo "ERROR: --os requires an argument" >&2; exit 2; }
      TARGET_OS="$2"
      shift 2
      ;;
    --address32)
      ADDRESS32=1
      shift
      ;;
    --with-jit|--jit)
      WITH_JIT=1
      shift
      ;;
    --with-aot|--aot)
      WITH_AOT=1
      shift
      ;;
    --pin-policy)
      [ $# -ge 2 ] || { echo "ERROR: --pin-policy requires an argument" >&2; exit 2; }
      PIN_POLICY="$2"
      shift 2
      ;;
    --preserve-most)
      [ $# -ge 2 ] || { echo "ERROR: --preserve-most requires 0 or 1" >&2; exit 2; }
      case "$2" in
        1|true|TRUE|on|ON|yes|YES) PRESERVE_MOST="1" ;;
        0|false|FALSE|off|OFF|no|NO) PRESERVE_MOST="0" ;;
        *)
          echo "ERROR: invalid --preserve-most '$2' (expected 0 or 1)" >&2
          exit 2
          ;;
      esac
      shift 2
      ;;
    --debug-info)
      DEBUG_INFO=1
      shift
      ;;
    -o|--output)
      [ $# -ge 2 ] || { echo "ERROR: $1 requires an argument" >&2; exit 2; }
      OUT_FILE="$2"
      shift 2
      ;;
    --vm)
      [ $# -ge 2 ] || { echo "ERROR: --vm requires an argument" >&2; exit 2; }
      PHARO_VM="$2"
      shift 2
      ;;
    --image)
      [ $# -ge 2 ] || { echo "ERROR: --image requires an argument" >&2; exit 2; }
      PHARO_IMAGE="$2"
      shift 2
      ;;
    --llvm-st)
      [ $# -ge 2 ] || { echo "ERROR: --llvm-st requires an argument" >&2; exit 2; }
      LLVM_ST="$2"
      shift 2
      ;;
    --opt)
      [ $# -ge 2 ] || { echo "ERROR: --opt requires an argument" >&2; exit 2; }
      OPT_BIN="$2"
      shift 2
      ;;
    --llc)
      [ $# -ge 2 ] || { echo "ERROR: --llc requires an argument" >&2; exit 2; }
      LLC_BIN="$2"
      shift 2
      ;;
    --no-llvm-tools)
      NO_LLVM_TOOLS=1
      shift
      ;;
    --run-tests)
      RUN_TESTS=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    --)
      shift
      while [ $# -gt 0 ]; do
        POS_ARGS+=("$1")
        shift
      done
      ;;
    -*)
      echo "ERROR: unknown argument: $1" >&2
      usage >&2
      exit 2
      ;;
    *)
      POS_ARGS+=("$1")
      shift
      ;;
  esac
done

if [ -n "$PRESERVE_MOST" ]; then
  case "$PRESERVE_MOST" in
    1|true|TRUE|on|ON|yes|YES) PRESERVE_MOST="1" ;;
    0|false|FALSE|off|OFF|no|NO) PRESERVE_MOST="0" ;;
    *)
      echo "ERROR: invalid AOT_PRESERVE_MOST '$PRESERVE_MOST' (expected 0 or 1)" >&2
      exit 2
      ;;
  esac
  export AOT_PRESERVE_MOST="$PRESERVE_MOST"
fi

case "$MODE" in
  aot-profile|prepare-interp|lower-pass1|lower-pass1-wasm|lower-pass2|extract-stencils|verify-ir) ;;
  *)
    echo "ERROR: invalid --mode '$MODE' (expected aot-profile, prepare-interp, lower-pass1, lower-pass1-wasm, lower-pass2, extract-stencils, or verify-ir)" >&2
    usage >&2
    exit 2
    ;;
esac

if [ "$MODE" != "verify-ir" ] && { [ -n "$VERIFY_MODE" ] || [ "$VERIFY_SELF_TEST" -eq 1 ] || [ "$VERIFY_MUTATE_REAL" -eq 1 ]; }; then
  echo "ERROR: --verify-mode/--self-test/--mutate-real require --mode verify-ir (got --mode '$MODE')" >&2
  exit 2
fi

if [ "$MODE" = "aot-profile" ]; then
  if [ "${#POS_ARGS[@]}" -eq 1 ]; then
    if [ -z "$PROFILE" ]; then
      PROFILE="${POS_ARGS[0]}"
    elif [ -z "$CANONICAL" ]; then
      CANONICAL="${POS_ARGS[0]}"
    else
      echo "ERROR: unexpected positional argument: ${POS_ARGS[0]}" >&2
      usage >&2
      exit 2
    fi
  elif [ "${#POS_ARGS[@]}" -eq 2 ]; then
    if [ -n "$CANONICAL" ] || [ -n "$PROFILE" ]; then
      echo "ERROR: cannot mix two positional arguments with --canonical/--profile" >&2
      usage >&2
      exit 2
    fi
    CANONICAL="${POS_ARGS[0]}"
    PROFILE="${POS_ARGS[1]}"
  elif [ "${#POS_ARGS[@]}" -gt 2 ]; then
    echo "ERROR: too many positional arguments" >&2
    usage >&2
    exit 2
  fi

  if [ "$RUN_TESTS" -eq 0 ] && [ -z "$PROFILE" ]; then
    echo "ERROR: --profile <profile.json> is required (unless --run-tests is set)" >&2
    usage >&2
    exit 2
  fi

  if [ -n "$PROFILE" ] && [ -z "$TARGET" ]; then
    echo "ERROR: --target <x86_64|aarch64|wasm64> is required when compiling a profile" >&2
    usage >&2
    exit 2
  fi

  if [ -n "$TARGET" ]; then
    case "$TARGET" in
      x86_64|aarch64|wasm64) ;;
      *)
        echo "ERROR: invalid --target '$TARGET' (expected x86_64, aarch64, or wasm64)" >&2
        exit 2
        ;;
    esac
    if [ -z "$TARGET_OS" ]; then
      if [ "$TARGET" = "wasm64" ]; then
        TARGET_OS="emscripten"
      else
        TARGET_OS="linux"
      fi
    fi
    case "$TARGET_OS" in
      linux|darwin|emscripten) ;;
      *)
        echo "ERROR: invalid --os '$TARGET_OS' (expected linux, darwin, or emscripten)" >&2
        exit 2
        ;;
    esac
  fi

  case "$PIN_POLICY" in
    auto|m6|none) ;;
    *)
      echo "ERROR: invalid --pin-policy '$PIN_POLICY' (expected auto, m6, or none)" >&2
      exit 2
      ;;
  esac
elif [ "$MODE" = "prepare-interp" ]; then
  if [ "${#POS_ARGS[@]}" -eq 3 ] && [ -z "$INTERP_FILE" ] && [ -z "$OUT_FILE" ] && [ -z "$BRIDGE_DIR" ]; then
    INTERP_FILE="${POS_ARGS[0]}"
    OUT_FILE="${POS_ARGS[1]}"
    BRIDGE_DIR="${POS_ARGS[2]}"
  elif [ "${#POS_ARGS[@]}" -gt 0 ]; then
    echo "ERROR: unexpected positional arguments for --mode prepare-interp" >&2
    usage >&2
    exit 2
  fi
  if [ -z "$INTERP_FILE" ] || [ -z "$BRIDGE_DIR" ] || [ -z "$OUT_FILE" ]; then
    echo "ERROR: --mode prepare-interp requires --interp <path>, --bridge-dir <dir>, and -o <out.c>" >&2
    usage >&2
    exit 2
  fi
  if [ ! -f "$INTERP_FILE" ] || [ ! -r "$INTERP_FILE" ]; then
    echo "ERROR: --interp not a readable file: $INTERP_FILE" >&2
    exit 2
  fi
  INTERP_FILE="$(abs_path "$INTERP_FILE")"
  if [ ! -d "$BRIDGE_DIR" ]; then
    echo "ERROR: --bridge-dir not an existing directory: $BRIDGE_DIR" >&2
    exit 2
  fi
  BRIDGE_DIR="$(cd "$BRIDGE_DIR" && pwd)"
elif [ "$MODE" = "lower-pass1" ]; then
  if [ "${#POS_ARGS[@]}" -eq 1 ] && [ -z "$CANONICAL" ]; then
    CANONICAL="${POS_ARGS[0]}"
  elif [ "${#POS_ARGS[@]}" -gt 0 ]; then
    echo "ERROR: unexpected positional arguments for --mode lower-pass1" >&2
    usage >&2
    exit 2
  fi
  if [ -z "$CANONICAL" ]; then
    echo "ERROR: --mode lower-pass1 requires --canonical <canonical.ll>" >&2
    usage >&2
    exit 2
  fi
  if [ -n "$EXPECTED_ARCH" ] && [ -n "$TARGET" ] && [ "$EXPECTED_ARCH" != "$TARGET" ]; then
    echo "ERROR: conflicting --arch '$EXPECTED_ARCH' and --target '$TARGET' for --mode lower-pass1" >&2
    exit 2
  fi
  if [ -z "$EXPECTED_ARCH" ]; then
    EXPECTED_ARCH="${TARGET:-x86_64}"
  fi
  case "$EXPECTED_ARCH" in
    x86_64|aarch64) ;;
    *)
      echo "ERROR: invalid --arch '$EXPECTED_ARCH' for --mode lower-pass1 (expected x86_64 or aarch64)" >&2
      exit 2
      ;;
  esac
  if [ -z "$TARGET_OS" ]; then
    TARGET_OS="linux"
  fi
  case "$TARGET_OS" in
    linux|darwin) ;;
    *)
      echo "ERROR: invalid --os '$TARGET_OS' for --mode lower-pass1 (expected linux or darwin)" >&2
      exit 2
      ;;
  esac
elif [ "$MODE" = "lower-pass1-wasm" ]; then
  if [ "${#POS_ARGS[@]}" -eq 1 ] && [ -z "$CANONICAL" ]; then
    CANONICAL="${POS_ARGS[0]}"
  elif [ "${#POS_ARGS[@]}" -gt 0 ]; then
    echo "ERROR: unexpected positional arguments for --mode lower-pass1-wasm" >&2
    usage >&2
    exit 2
  fi
  if [ -z "$CANONICAL" ]; then
    echo "ERROR: --mode lower-pass1-wasm requires --canonical <canonical.ll>" >&2
    usage >&2
    exit 2
  fi
elif [ "$MODE" = "lower-pass2" ]; then
  if [ "${#POS_ARGS[@]}" -eq 1 ] && [ -z "$CANONICAL" ]; then
    CANONICAL="${POS_ARGS[0]}"
  elif [ "${#POS_ARGS[@]}" -gt 0 ]; then
    echo "ERROR: unexpected positional arguments for --mode lower-pass2" >&2
    usage >&2
    exit 2
  fi
  if [ -z "$CANONICAL" ] || [ -z "$TARGET" ] || [ -z "$OUT_FILE" ]; then
    echo "ERROR: --mode lower-pass2 requires --canonical <canonical.ll>, --target <x86_64|aarch64>, and -o <out.ll>" >&2
    usage >&2
    exit 2
  fi
  case "$TARGET" in
    x86_64|aarch64) ;;
    *)
      echo "ERROR: invalid --target '$TARGET' for --mode lower-pass2 (expected x86_64 or aarch64)" >&2
      exit 2
      ;;
  esac
elif [ "$MODE" = "extract-stencils" ]; then
  if [ "${#POS_ARGS[@]}" -eq 1 ] && [ -z "$OBJECT_FILE" ]; then
    OBJECT_FILE="${POS_ARGS[0]}"
  elif [ "${#POS_ARGS[@]}" -gt 0 ]; then
    echo "ERROR: unexpected positional arguments for --mode extract-stencils" >&2
    usage >&2
    exit 2
  fi
  if [ -z "$OBJECT_FILE" ] || [ -z "$OUT_FILE" ]; then
    echo "ERROR: --mode extract-stencils requires --object <stencils.o> and -o <stencils.h>" >&2
    usage >&2
    exit 2
  fi
  if [ ! -f "$OBJECT_FILE" ] || [ ! -r "$OBJECT_FILE" ]; then
    echo "ERROR: --object not a readable file: $OBJECT_FILE" >&2
    exit 2
  fi
  OBJECT_FILE="$(abs_path "$OBJECT_FILE")"
  if [ -n "$EXPECTED_ARCH" ]; then
    case "$EXPECTED_ARCH" in
      x86_64|aarch64) ;;
      *)
        echo "ERROR: invalid --arch '$EXPECTED_ARCH' for --mode extract-stencils (expected x86_64 or aarch64)" >&2
        exit 2
        ;;
    esac
  fi
elif [ "$MODE" = "verify-ir" ]; then
  if [ "${#POS_ARGS[@]}" -gt 0 ]; then
    VERIFY_INPUTS+=(${POS_ARGS[@]+"${POS_ARGS[@]}"})
  fi
  if [ "$VERIFY_SELF_TEST" -eq 0 ]; then
    case "$VERIFY_MODE" in
      pass1-native|pass1-wasm|pass2-stencils|pass3-aot|simd-prims) ;;
      "")
        echo "ERROR: --mode verify-ir requires --verify-mode <pass1-native|pass1-wasm|pass2-stencils|pass3-aot|simd-prims> (or --self-test)" >&2
        usage >&2
        exit 2
        ;;
      *)
        echo "ERROR: invalid --verify-mode '$VERIFY_MODE' (expected pass1-native, pass1-wasm, pass2-stencils, pass3-aot, or simd-prims)" >&2
        exit 2
        ;;
    esac
    if [ "${#VERIFY_INPUTS[@]}" -eq 0 ]; then
      echo "ERROR: --mode verify-ir --verify-mode $VERIFY_MODE requires at least one input .ll file" >&2
      usage >&2
      exit 2
    fi
    _resolved_inputs=()
    for _vinp in "${VERIFY_INPUTS[@]}"; do
      case "$_vinp" in
        /*) _vprobe="$_vinp" ;;
        *) _vprobe="${CALLER_PWD}/${_vinp}" ;;
      esac
      if [ ! -f "$_vprobe" ] || [ ! -r "$_vprobe" ]; then
        echo "ERROR: input IR not a readable file: $_vinp" >&2
        exit 2
      fi
      _resolved_inputs+=("$(abs_path "$_vinp")")
    done
    VERIFY_INPUTS=("${_resolved_inputs[@]}")

    case "$VERIFY_MODE" in
      pass1-native|pass2-stencils)
        case "$EXPECTED_ARCH" in
          x86_64|aarch64) ;;
          "")
            echo "ERROR: --verify-mode $VERIFY_MODE requires --arch <x86_64|aarch64>" >&2
            exit 2
            ;;
          *)
            echo "ERROR: invalid --arch '$EXPECTED_ARCH' for --verify-mode $VERIFY_MODE (expected x86_64 or aarch64)" >&2
            exit 2
            ;;
        esac
        ;;
      pass3-aot|simd-prims)
        case "$TARGET" in
          x86_64|aarch64|wasm64) ;;
          "")
            echo "ERROR: --verify-mode $VERIFY_MODE requires --target <x86_64|aarch64|wasm64>" >&2
            exit 2
            ;;
          *)
            echo "ERROR: invalid --target '$TARGET' for --verify-mode $VERIFY_MODE (expected x86_64, aarch64, or wasm64)" >&2
            exit 2
            ;;
        esac
        ;;
    esac

    if [ -n "$VERIFY_HEADER" ]; then
      case "$VERIFY_HEADER" in
        /*) _hprobe="$VERIFY_HEADER" ;;
        *) _hprobe="${CALLER_PWD}/${VERIFY_HEADER}" ;;
      esac
      if [ ! -f "$_hprobe" ] || [ ! -r "$_hprobe" ]; then
        echo "ERROR: --header not a readable file: $VERIFY_HEADER" >&2
        exit 2
      fi
      VERIFY_HEADER="$(abs_path "$VERIFY_HEADER")"
    fi
    if [ -n "$VERIFY_JIT_INC" ]; then
      case "$VERIFY_JIT_INC" in
        /*) _jprobe="$VERIFY_JIT_INC" ;;
        *) _jprobe="${CALLER_PWD}/${VERIFY_JIT_INC}" ;;
      esac
      if [ ! -f "$_jprobe" ] || [ ! -r "$_jprobe" ]; then
        echo "ERROR: --jit-inc not a readable file: $VERIFY_JIT_INC" >&2
        exit 2
      fi
      VERIFY_JIT_INC="$(abs_path "$VERIFY_JIT_INC")"
    fi
    if [ -n "$OBJECT_FILE" ]; then
      case "$OBJECT_FILE" in
        /*) _oprobe="$OBJECT_FILE" ;;
        *) _oprobe="${CALLER_PWD}/${OBJECT_FILE}" ;;
      esac
      if [ ! -f "$_oprobe" ] || [ ! -r "$_oprobe" ]; then
        echo "ERROR: --obj not a readable file: $OBJECT_FILE" >&2
        exit 2
      fi
      OBJECT_FILE="$(abs_path "$OBJECT_FILE")"
    fi
    if [ -z "$VERIFY_STAMP" ] && [ -n "$OUT_FILE" ]; then
      VERIFY_STAMP="$OUT_FILE"
    fi
  fi
fi

if [ -n "$CANONICAL" ]; then
  case "$CANONICAL" in
    /*) _cprobe="$CANONICAL" ;;
    *) _cprobe="${CALLER_PWD}/${CANONICAL}" ;;
  esac
  if [ ! -f "$_cprobe" ] || [ ! -r "$_cprobe" ]; then
    echo "ERROR: canonical.ll not a readable file: $CANONICAL" >&2
    exit 2
  fi
  CANONICAL="$(abs_path "$CANONICAL")"
fi

if [ -n "$PROFILE" ]; then
  case "$PROFILE" in
    /*) _pprobe="$PROFILE" ;;
    *) _pprobe="${CALLER_PWD}/${PROFILE}" ;;
  esac
  if [ ! -f "$_pprobe" ] || [ ! -r "$_pprobe" ]; then
    echo "ERROR: profile JSON not a readable file: $PROFILE" >&2
    exit 2
  fi
  PROFILE="$(abs_path "$PROFILE")"
fi

resolve_explicit_tool() {
  local raw="$1"
  local label="$2"
  local resolved="$raw"
  case "$raw" in
    */*) ;;
    *)
      if command -v "$raw" >/dev/null 2>&1; then
        resolved="$(command -v "$raw")"
      fi
      ;;
  esac
  if [ ! -f "$resolved" ] || [ ! -x "$resolved" ]; then
    echo "ERROR: ${label} binary not an executable file: $raw" >&2
    exit 2
  fi
  abs_path "$resolved"
}

discover_llvm_tool() {
  local base="$1"
  local peer_bin="${2:-}"
  local cand ver peer_dir peer_base sfx dir

  if [ -n "$peer_bin" ] && [ -f "$peer_bin" ]; then
    peer_dir="$(dirname "$peer_bin")"
    peer_base="$(basename "$peer_bin")"
    case "$peer_base" in
      *-*)
        sfx="${peer_base#*-}"
        if [ -f "${peer_dir}/${base}-${sfx}" ] && [ -x "${peer_dir}/${base}-${sfx}" ]; then
          abs_path "${peer_dir}/${base}-${sfx}"
          return 0
        fi
        ;;
    esac
    if [ -f "${peer_dir}/${base}" ] && [ -x "${peer_dir}/${base}" ]; then
      abs_path "${peer_dir}/${base}"
      return 0
    fi
  fi

  # 1. Prefer unversioned tool or LLVM >= 19 on PATH first (e.g. CI fetch-llvm.sh / Homebrew LLVM)
  for cand in "$base" "${base}-23" "${base}-22" "${base}-21" "${base}-20" "${base}-19"; do
    if command -v "$cand" >/dev/null 2>&1; then
      ver="$(command -v "$cand")"
      if [ -f "$ver" ] && [ -x "$ver" ]; then
        abs_path "$ver"
        return 0
      fi
    fi
  done

  # 2. Check upstream / local LLVM >= 19 prefixes before falling back to system LLVM 18
  #    (AArch64 preserve_nonecc requires LLVM >= 19).
  for dir in \
    "${HOME:-/.nonexistent}/.local/opt/llvm-23.1.7/bin" \
    "${HOME:-/.nonexistent}/.local/opt/llvm/bin" \
    "/opt/homebrew/opt/llvm/bin" \
    "/usr/local/opt/llvm/bin" \
    "/usr/lib/llvm-23/bin" \
    "/usr/lib/llvm-22/bin" \
    "/usr/lib/llvm-21/bin" \
    "/usr/lib/llvm-20/bin" \
    "/usr/lib/llvm-19/bin"; do
    [ -d "$dir" ] || continue
    for cand in "$base" "${base}-23" "${base}-22" "${base}-21" "${base}-20" "${base}-19"; do
      if [ -f "${dir}/${cand}" ] && [ -x "${dir}/${cand}" ]; then
        abs_path "${dir}/${cand}"
        return 0
      fi
    done
  done

  # 3. Last-resort fallback to LLVM 18 on PATH or /usr/lib/llvm-18/bin
  if command -v "${base}-18" >/dev/null 2>&1; then
    ver="$(command -v "${base}-18")"
    if [ -f "$ver" ] && [ -x "$ver" ]; then
      abs_path "$ver"
      return 0
    fi
  fi
  if [ -f "/usr/lib/llvm-18/bin/${base}" ] && [ -x "/usr/lib/llvm-18/bin/${base}" ]; then
    abs_path "/usr/lib/llvm-18/bin/${base}"
    return 0
  fi
  return 1
}

if [ -n "$OPT_BIN" ]; then
  OPT_BIN="$(resolve_explicit_tool "$OPT_BIN" "opt")"
fi

if [ -n "$LLC_BIN" ]; then
  LLC_BIN="$(resolve_explicit_tool "$LLC_BIN" "llc")"
fi

if [ "$MODE" = "verify-ir" ] && [ "$VERIFY_SELF_TEST" -eq 0 ] && [ "$VERIFY_MUTATE_REAL" -eq 0 ] && [ "$VERIFY_NO_SIMD" -eq 0 ] && [ "$VERIFY_MODE" = "simd-prims" ] && [ -n "$OBJECT_FILE" ] && [ -n "$OBJDUMP_BIN" ]; then
  OBJDUMP_BIN="$(resolve_explicit_tool "$OBJDUMP_BIN" "llvm-objdump")"
fi

if [ "$RUN_TESTS" -eq 1 ] && [ "$NO_LLVM_TOOLS" -eq 0 ]; then
  if [ -z "$OPT_BIN" ]; then
    OPT_BIN="$(discover_llvm_tool opt "$LLC_BIN" || true)"
  fi
  if [ -z "$LLC_BIN" ]; then
    LLC_BIN="$(discover_llvm_tool llc "$OPT_BIN" || true)"
  fi
  if [ -z "$OPT_BIN" ] || [ ! -f "$OPT_BIN" ] || [ ! -x "$OPT_BIN" ]; then
    echo "ERROR: --run-tests requires an executable LLVM opt binary (pass --opt PATH, set LLVMIR_OPT, or pass --no-llvm-tools)" >&2
    exit 2
  fi
  if [ -z "$LLC_BIN" ] || [ ! -f "$LLC_BIN" ] || [ ! -x "$LLC_BIN" ]; then
    echo "ERROR: --run-tests requires an executable LLVM llc binary (pass --llc PATH, set LLVMIR_LLC, or pass --no-llvm-tools)" >&2
    exit 2
  fi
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

# 1. If neither --vm nor --image was specified, prefer a matched (VM, image) VMMaker pair
#    picking the highest pharo.version so VM and image versions never mismatch.
if [ -z "$PHARO_VM" ] && [ -z "$PHARO_IMAGE" ]; then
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
        PHARO_VM="$vm_cand"
        PHARO_IMAGE="$img_cand"
      fi
    fi
  done
fi

# 2. If --image was provided without --vm, prefer the VM from the same vmmaker tree first.
if [ -z "$PHARO_VM" ] && [ -n "$PHARO_IMAGE" ] && [ -f "$PHARO_IMAGE" ]; then
  img_abs_probe="$(abs_path "$PHARO_IMAGE")"
  img_parent_tree="$(dirname "$(dirname "$img_abs_probe")")"
  PHARO_VM="$(find_vm_in_tree "$img_parent_tree" || true)"
fi

# 3. If --vm was provided without --image, prefer the image from the same vmmaker tree first.
if [ -n "$PHARO_VM" ] && [ -x "$PHARO_VM" ] && [ -z "$PHARO_IMAGE" ]; then
  vm_abs_probe="$(abs_path "$PHARO_VM")"
  probe_dir="$(dirname "$vm_abs_probe")"
  for _step in 1 2 3 4 5 6; do
    probe_dir="$(dirname "$probe_dir")"
    if [ "$probe_dir" = "$REPO_ROOT" ] || [ "$probe_dir" = "/" ]; then
      break
    fi
    img_cand="$(find_image_in_tree "$probe_dir" || true)"
    if [ -n "$img_cand" ]; then
      PHARO_IMAGE="$img_cand"
      break
    fi
  done
fi

# 4. Fallback auto-discovery for Pharo VM executable
if [ -z "$PHARO_VM" ]; then
  for cand in \
    "${REPO_ROOT}/build-llvmir-stock/build/vm/pharo" \
    "${REPO_ROOT}/build-llvmir-stock/build/vm/Debug/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build-llvmir-stock/build/vm/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build-wasm/host/build/vmmaker/vm/pharo" \
    "${REPO_ROOT}/build-wasm/host/build/vmmaker/vm/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build-wasm/host/build/vmmaker/vm/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build-stackvm/build/vmmaker/vm/pharo" \
    "${REPO_ROOT}/build-stackvm/build/vmmaker/vm/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build-stackvm/build/vmmaker/vm/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build/build/vmmaker/vm/pharo" \
    "${REPO_ROOT}/build/build/vmmaker/vm/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build/build/vmmaker/vm/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build/stack-llvm-jit-aot/build/vm/pharo" \
    "${REPO_ROOT}/build/build/vm/pharo" \
    "${REPO_ROOT}/build/build/vm/Debug/Pharo.app/Contents/MacOS/Pharo" \
    "${REPO_ROOT}/build/build/vm/Pharo.app/Contents/MacOS/Pharo"; do
    if [ -f "$cand" ] && [ -x "$cand" ]; then
      PHARO_VM="$cand"
      break
    fi
  done
fi
if [ -z "$PHARO_VM" ] || [ ! -f "$PHARO_VM" ] || [ ! -x "$PHARO_VM" ]; then
  echo "ERROR: Pharo VM executable not found; pass --vm PATH or set LLVMIR_PHARO_VM" >&2
  exit 1
fi
PHARO_VM_ABS="$(abs_path "$PHARO_VM")"

# 5. Fallback auto-discovery for Pharo base image
if [ -z "$PHARO_IMAGE" ]; then
  for cand in \
    "${REPO_ROOT}/build-wasm/host/build/vmmaker/image/VMMaker.image" \
    "${REPO_ROOT}/build-stackvm/build/vmmaker/image/VMMaker.image" \
    "${REPO_ROOT}/build/build/vmmaker/image/VMMaker.image" \
    "${REPO_ROOT}/build-wasm/host/vmmaker-image/VMMaker.image" \
    "${REPO_ROOT}/build-wasm/image/stock/Pharo.image" \
    "${REPO_ROOT}/build-wasm/scratch-p15/Pharo.image" \
    "${REPO_ROOT}/build-wasm/images/Pharo.image"; do
    if [ -f "$cand" ] && [ -r "$cand" ]; then
      PHARO_IMAGE="$cand"
      break
    fi
  done
fi
if [ -z "$PHARO_IMAGE" ] || [ ! -f "$PHARO_IMAGE" ] || [ ! -r "$PHARO_IMAGE" ]; then
  echo "ERROR: Pharo base image not found; pass --image PATH or set LLVMIR_PHARO_IMAGE" >&2
  exit 1
fi
PHARO_IMAGE_ABS="$(abs_path "$PHARO_IMAGE")"
IMG_DIR="$(cd "$(dirname "$PHARO_IMAGE_ABS")" && pwd)"
IMG_BASE="$(basename "$PHARO_IMAGE_ABS")"
IMG_STEM="${IMG_BASE%.image}"

# Auto-discover llvm.st repository
if [ -z "$LLVM_ST" ]; then
  for cand in \
    "${REPO_ROOT}/plugins/LLVMOrcPlugin/llvm.st" \
    "${REPO_ROOT}/../llvm.st"; do
    if [ -d "${cand}/src/BaselineOfLLVM" ]; then
      LLVM_ST="$cand"
      break
    fi
  done
fi
if [ -z "$LLVM_ST" ] || [ ! -d "${LLVM_ST}/src/BaselineOfLLVM" ]; then
  echo "ERROR: llvm.st repository (with src/BaselineOfLLVM) not found; pass --llvm-st DIR or set LLVMIR_LLVM_ST_DIR" >&2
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
TMP_OUT=""
ORIG_UMASK="$(umask)"

cleanup() {
  local rc=$?
  if [ -n "${TMP_OUT:-}" ] && [ -e "$TMP_OUT" ]; then
    rm -f "$TMP_OUT" 2>/dev/null || true
  fi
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
  WORK_DIR="$(mktemp -d "/pharo-aot-work.XXXXXX")"
else
  WORK_DIR="$(mktemp -d "$TMP_BASE/pharo-aot-work.XXXXXX")"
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

copy_base_image_into() {
  local dest_dir="$1"
  local dest_stem="$2"
  cp "$PHARO_IMAGE_ABS" "${dest_dir}/${dest_stem}.image"
  chmod u+w "${dest_dir}/${dest_stem}.image" 2>/dev/null || true
  if [ -f "${IMG_DIR}/${IMG_STEM}.changes" ]; then
    cp "${IMG_DIR}/${IMG_STEM}.changes" "${dest_dir}/${dest_stem}.changes"
    chmod u+w "${dest_dir}/${dest_stem}.changes" 2>/dev/null || true
  fi
  if [ -f "${IMG_DIR}/pharo.version" ]; then
    cp "${IMG_DIR}/pharo.version" "${dest_dir}/pharo.version"
  fi
  for src_file in "${IMG_DIR}"/*.sources; do
    if [ -f "$src_file" ]; then
      ln -sf "$src_file" "${dest_dir}/$(basename "$src_file")"
    fi
  done
}

build_prepared_image_in() {
  local target_dir="$1"
  local stem="$2"
  local load_st="${target_dir}/load_llvm_st.st"
  local load_log="${target_dir}/load_llvm_st.log"

  copy_base_image_into "$target_dir" "$stem"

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
      run_with_timeout "$PHARO_TIMEOUT" \
        "$PHARO_VM_ABS" --headless "${target_dir}/${stem}.image" --no-default-preferences \
        st "$load_st" >"$load_log" 2>&1
  ) || rc=$?
  if [ "$rc" -ne 0 ]; then
    if [ "$rc" -eq 124 ] || [ "$rc" -eq 142 ]; then
      echo "ERROR: BaselineOfLLVM load timed out after ${PHARO_TIMEOUT}s" >&2
    fi
    echo "ERROR: failed to load BaselineOfLLVM from ${LLVM_ST_ABS}/src (rc=${rc})" >&2
    cat "$load_log" >&2 || true
    exit "$rc"
  fi
  rm -rf "$load_st" "$load_log" "${target_dir}/package-cache"
}

prepare_cached_image() {
  local cache_root="${LLVMIR_COMPILER_CACHE_DIR:-}"
  if [ -z "$cache_root" ]; then
    cache_root="$(resolve_default_cache_root)"
  fi
  if [ "$cache_root" = "none" ] || [ "$cache_root" = "off" ] || [ "$cache_root" = "0" ]; then
    build_prepared_image_in "$WORK_DIR" "$IMG_STEM"
    return 0
  fi

  local cur_uid
  cur_uid="$(id -u)"
  if [ -L "$cache_root" ]; then
    echo "ERROR: AOT compiler cache root must not be a symlink: $cache_root" >&2
    exit 1
  fi
  mkdir -p -m 700 "$cache_root"
  if [ ! -d "$cache_root" ]; then
    echo "ERROR: AOT compiler cache root is not a directory: $cache_root" >&2
    exit 1
  fi
  verify_owned_non_symlink "$cache_root" "AOT compiler cache root" "$cur_uid"
  chmod 700 "$cache_root"

  local img_hash src_hash cache_key
  img_hash="$(hash_file "$PHARO_IMAGE_ABS")"
  src_hash="$(
    cd "${LLVM_ST_ABS}/src" && \
    find . -type f \( -name '*.st' -o -name '.properties' -o -name '*.properties' \) | LC_ALL=C sort | while IFS= read -r rel; do
      printf '%s\n' "$rel"
      wc -c < "$rel"
      cat "$rel"
    done | hash_stdin
  )"
  cache_key="$(printf 'm9e-v1\n%s\n%s\n%s\n' "$PHARO_IMAGE_ABS" "$img_hash" "$src_hash" | hash_stdin)"

  local cache_entry="${cache_root}/${cache_key}"
  local ready_marker="${cache_entry}/.ready"
  local cached_img="${cache_entry}/${IMG_STEM}.image"
  local lock_dir="${cache_root}/.lock-${cache_key}"

  if [ ! -f "$ready_marker" ] || [ ! -f "$cached_img" ]; then
    local lock_acquired=0
    local lock_wait=0
    local lock_start_sec=$SECONDS
    local max_wait_sec=$((PHARO_TIMEOUT + 60))
    local max_wait_ticks=$(( (PHARO_TIMEOUT + 60) * 5 ))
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
          echo "ERROR: timed out waiting for cached AOT compiler image lock after ${max_wait_sec}s: $lock_dir" >&2
          exit 1
        fi
      fi
    done

    if [ "$lock_acquired" -eq 1 ]; then
      if [ ! -f "$ready_marker" ] || [ ! -f "$cached_img" ]; then
        CACHE_STAGE_DIR="${cache_root}/.stage-${cache_key}-$$"
        rm -rf "$CACHE_STAGE_DIR"
        mkdir -p -m 700 "$CACHE_STAGE_DIR"
        build_prepared_image_in "$CACHE_STAGE_DIR" "$IMG_STEM"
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

  verify_owned_non_symlink "$cache_entry" "cached AOT image directory" "$cur_uid"
  verify_owned_non_symlink "$ready_marker" "cached AOT ready marker" "$cur_uid"
  verify_owned_non_symlink "$cached_img" "cached Pharo image" "$cur_uid"

  cp "$cached_img" "${WORK_DIR}/${IMG_STEM}.image"
  chmod u+w "${WORK_DIR}/${IMG_STEM}.image" 2>/dev/null || true
  if [ -e "${cache_entry}/${IMG_STEM}.changes" ]; then
    verify_owned_non_symlink "${cache_entry}/${IMG_STEM}.changes" "cached Pharo changes" "$cur_uid"
    cp "${cache_entry}/${IMG_STEM}.changes" "${WORK_DIR}/${IMG_STEM}.changes"
    chmod u+w "${WORK_DIR}/${IMG_STEM}.changes" 2>/dev/null || true
  fi
  if [ -e "${cache_entry}/pharo.version" ]; then
    verify_owned_non_symlink "${cache_entry}/pharo.version" "cached pharo.version" "$cur_uid"
    cp "${cache_entry}/pharo.version" "${WORK_DIR}/pharo.version"
  fi
  for src_file in "${IMG_DIR}"/*.sources; do
    if [ -f "$src_file" ]; then
      ln -sf "$src_file" "${WORK_DIR}/$(basename "$src_file")"
    fi
  done
}

RUN_IMAGE="${WORK_DIR}/${IMG_STEM}.image"
prepare_cached_image

verify_dumped_test_ir() {
  local dump_dir="$1"
  local req_ll ll_file verified_count=0
  local expected_dumps=(
    m4_spec_x86_64.ll
    m4_spec_aarch64.ll
    m4_spec_wasm64_a32.ll
    m4_debug_info_x86_64.ll
    m4_unroll4_x86_64.ll
    m5_vec_x86_64.ll
    m5_vec_aarch64.ll
    m5_vec_wasm64_a32.ll
    m7_hilbert_x86_64.ll
    m7_all11_x86_64.ll
    m7_all11_aarch64.ll
    m7_all11_wasm64_a32.ll
  )

  for req_ll in "${expected_dumps[@]}"; do
    if [ ! -s "${dump_dir}/${req_ll}" ]; then
      echo "ERROR: expected SUnit IR dump missing or empty: ${dump_dir}/${req_ll}" >&2
      ls -la "$dump_dir" >&2 || true
      exit 1
    fi
  done

  # 1. Verifier gate: opt -passes=verify on EVERY dumped .ll module
  for ll_file in "${dump_dir}"/*.ll; do
    [ -f "$ll_file" ] || continue
    "$OPT_BIN" -passes=verify -disable-output "$ll_file"
    verified_count=$((verified_count + 1))
  done

  # 2. M4 4x loop-unroll gate (C4)
  local opt_unroll_flags=()
  if "$OPT_BIN" -O3 -unroll-runtime-multi-exit -disable-output /dev/null >/dev/null 2>&1; then
    opt_unroll_flags=(-unroll-runtime-multi-exit)
  fi
  "$OPT_BIN" -O3 ${opt_unroll_flags[@]+"${opt_unroll_flags[@]}"} -S \
    "${dump_dir}/m4_unroll4_x86_64.ll" -o "${WORK_DIR}/unroll4.opt.ll"
  local unroll_ok=0
  if grep -Fq "llvm.loop.unroll.disable" "${WORK_DIR}/unroll4.opt.ll"; then
    unroll_ok=1
  elif awk '
    /^define / && /@llvmir_aot_fn_/ { in_fn = 1; blk_ops = 0; next }
    in_fn && /^\}/ { if (blk_ops >= 4) ok = 1; in_fn = 0; blk_ops = 0; next }
    in_fn && /^[A-Za-z0-9_.$]+:/ { if (blk_ops >= 4) ok = 1; blk_ops = 0; next }
    in_fn && /= (add|sub|mul)( nuw| nsw)* i64 / { blk_ops++ }
    END { exit(ok ? 0 : 1) }
  ' "${WORK_DIR}/unroll4.opt.ll"; then
    unroll_ok=1
  fi
  if [ "$unroll_ok" -ne 1 ]; then
    echo "ERROR: M4 4x loop-unroll gate failed on ${dump_dir}/m4_unroll4_x86_64.ll (loop was not unrolled by opt -O3)" >&2
    exit 1
  fi

  # 3. M4 --debug-info DWARF gate (C3)
  "$OPT_BIN" -O3 "${dump_dir}/m4_debug_info_x86_64.ll" -o "${WORK_DIR}/dbg.bc"
  "$LLC_BIN" -mtriple=x86_64-unknown-linux-gnu -O3 -relocation-model=pic -filetype=obj \
    "${WORK_DIR}/dbg.bc" -o "${WORK_DIR}/dbg.o"
  if [ ! -s "${WORK_DIR}/dbg.o" ]; then
    echo "ERROR: M4 --debug-info DWARF gate produced empty dbg.o" >&2
    exit 1
  fi
  local dwarfdump_bin=""
  dwarfdump_bin="$(discover_llvm_tool llvm-dwarfdump "$OPT_BIN" || true)"
  if [ -n "$dwarfdump_bin" ] && [ -x "$dwarfdump_bin" ]; then
    "$dwarfdump_bin" --verify "${WORK_DIR}/dbg.o" >/dev/null
  else
    echo "NOTE: llvm-dwarfdump not found alongside ${OPT_BIN}; verified non-empty DWARF object ${WORK_DIR}/dbg.o only" >&2
  fi

  # 4. M5 cross-ISA vectorization & SIMD instruction gate (C3)
  local llc_ver_out has_aarch64=0 has_wasm64=0
  llc_ver_out="$("$LLC_BIN" --version 2>/dev/null || true)"
  if printf '%s\n' "$llc_ver_out" | grep -Eq '(^|[[:space:]])aarch64([[:space:]-]|$)'; then
    has_aarch64=1
  fi
  if printf '%s\n' "$llc_ver_out" | grep -Eq '(^|[[:space:]])wasm64([[:space:]-]|$)'; then
    has_wasm64=1
  fi

  "$OPT_BIN" -O3 -pass-remarks=loop-vectorize -disable-output \
    "${dump_dir}/m5_vec_x86_64.ll" 2>"${WORK_DIR}/vec_remarks.txt"
  if ! grep -Fq "vectorized loop" "${WORK_DIR}/vec_remarks.txt"; then
    echo "ERROR: M5 loop-vectorize gate did not report 'vectorized loop' on m5_vec_x86_64.ll" >&2
    cat "${WORK_DIR}/vec_remarks.txt" >&2 || true
    exit 1
  fi

  "$OPT_BIN" -O3 "${dump_dir}/m5_vec_x86_64.ll" -o "${WORK_DIR}/m5_vec_x86_64.bc"
  "$LLC_BIN" -mtriple=x86_64-unknown-linux-gnu -O3 -relocation-model=pic -filetype=asm \
    "${WORK_DIR}/m5_vec_x86_64.bc" -o "${WORK_DIR}/m5_vec_x86_64.s"
  if ! grep -Eq '(^|[^A-Za-z0-9_])(addps|mulps|addpd|mulpd|divpd|paddd)([^A-Za-z0-9_]|$)' "${WORK_DIR}/m5_vec_x86_64.s"; then
    echo "ERROR: M5 x86_64 SIMD gate missing expected SSE2 vector instructions in m5_vec_x86_64.s" >&2
    exit 1
  fi

  if [ "$has_aarch64" -eq 1 ]; then
    "$OPT_BIN" -O3 "${dump_dir}/m5_vec_aarch64.ll" -o "${WORK_DIR}/m5_vec_aarch64.bc"
    "$LLC_BIN" -mtriple=aarch64-unknown-linux-gnu -O3 -relocation-model=pic -filetype=asm \
      "${WORK_DIR}/m5_vec_aarch64.bc" -o "${WORK_DIR}/m5_vec_aarch64.s"
    if ! grep -Eq '(^|[^A-Za-z0-9_])(fadd|fmul|fdiv|add)[[:space:]]+v[0-9]+\.(4s|2d|16b)' "${WORK_DIR}/m5_vec_aarch64.s"; then
      echo "ERROR: M5 aarch64 SIMD gate missing expected NEON vector instructions in m5_vec_aarch64.s" >&2
      exit 1
    fi
  fi

  if [ "$has_wasm64" -eq 1 ]; then
    "$OPT_BIN" -O3 -mattr=+simd128 "${dump_dir}/m5_vec_wasm64_a32.ll" -o "${WORK_DIR}/m5_vec_wasm64_a32.bc"
    "$LLC_BIN" -mtriple=wasm64-unknown-emscripten -mattr=+simd128 -O3 -filetype=asm \
      "${WORK_DIR}/m5_vec_wasm64_a32.bc" -o "${WORK_DIR}/m5_vec_wasm64_a32.s"
    if ! grep -Eq '(f32x4\.|f64x2\.|i32x4\.)(add|mul|div)' "${WORK_DIR}/m5_vec_wasm64_a32.s"; then
      echo "ERROR: M5 wasm64 SIMD gate missing expected SIMD128 vector instructions in m5_vec_wasm64_a32.s" >&2
      exit 1
    fi
  fi

  # 5. M7 Hilbert zero-send hot-loop gate & cross-ISA opt+llc object gate
  "$OPT_BIN" -O2 -S "${dump_dir}/m7_hilbert_x86_64.ll" -o "${WORK_DIR}/hilbert.opt.ll"
  if ! awk '
    /^define / && /@llvmir_aot_fn_/ { in_fn = 1; in_v1 = 0; next }
    in_fn && /^\}/ { in_fn = 0; in_v1 = 0; next }
    in_fn && /^[A-Za-z0-9_.$]+:/ {
      lbl = $0
      sub(/:.*/, "", lbl)
      if (lbl ~ /^v1_/) { in_v1 = 1; v1_count++ } else { in_v1 = 0 }
      next
    }
    in_fn && in_v1 && /@(llvmir_rt_aot_send_miss|orc_send_probe|llvmir_aot_send_)/ {
      bad = 1
    }
    END { exit((v1_count > 0 && !bad) ? 0 : 1) }
  ' "${WORK_DIR}/hilbert.opt.ll"; then
    echo "ERROR: M7 Hilbert zero-send hot-loop gate failed on ${WORK_DIR}/hilbert.opt.ll" >&2
    exit 1
  fi

  local stem
  for stem in m4_spec_x86_64 m7_all11_x86_64 m7_hilbert_x86_64; do
    "$OPT_BIN" -O3 "${dump_dir}/${stem}.ll" -o "${WORK_DIR}/${stem}.bc"
    "$LLC_BIN" -mtriple=x86_64-unknown-linux-gnu -O3 -relocation-model=pic -filetype=obj \
      "${WORK_DIR}/${stem}.bc" -o "${WORK_DIR}/${stem}.o"
    [ -s "${WORK_DIR}/${stem}.o" ] || { echo "ERROR: empty object for ${stem}" >&2; exit 1; }
  done
  if [ "$has_aarch64" -eq 1 ]; then
    for stem in m4_spec_aarch64 m7_all11_aarch64; do
      "$OPT_BIN" -O3 "${dump_dir}/${stem}.ll" -o "${WORK_DIR}/${stem}.bc"
      "$LLC_BIN" -mtriple=aarch64-unknown-linux-gnu -O3 -relocation-model=pic -filetype=obj \
        "${WORK_DIR}/${stem}.bc" -o "${WORK_DIR}/${stem}.o"
      [ -s "${WORK_DIR}/${stem}.o" ] || { echo "ERROR: empty object for ${stem}" >&2; exit 1; }
    done
  fi
  if [ "$has_wasm64" -eq 1 ]; then
    for stem in m4_spec_wasm64_a32 m7_all11_wasm64_a32; do
      "$OPT_BIN" -O3 -mattr=+simd128 "${dump_dir}/${stem}.ll" -o "${WORK_DIR}/${stem}.bc"
      "$LLC_BIN" -mtriple=wasm64-unknown-emscripten -mattr=+simd128 -O3 -filetype=obj \
        "${WORK_DIR}/${stem}.bc" -o "${WORK_DIR}/${stem}.o"
      [ -s "${WORK_DIR}/${stem}.o" ] || { echo "ERROR: empty object for ${stem}" >&2; exit 1; }
    done
  fi

  # 6. M9d.1/M9d.2 Pass 1 (Native & Wasm) and Pass 2 stencil lowering + opt + llc + extract-stencils gates
  local p2_canon="" p2_full_canon=0 clang_bin="" p2_arches=(x86_64) p2_arch
  if [ -n "$CANONICAL" ] && [ -f "$CANONICAL" ]; then
    p2_canon="$CANONICAL"
    p2_full_canon=1
  else
    clang_bin="$(discover_llvm_tool clang "$OPT_BIN" || true)"
    if [ -n "$clang_bin" ] && [ -x "$clang_bin" ] && [ -f "${REPO_ROOT}/src/llvmir/src/bytecodes.c" ]; then
      "$clang_bin" --target=x86_64-unknown-linux-gnu -O2 -ffreestanding -fno-stack-protector \
        -ffp-contract=off -fno-inline-functions -emit-llvm -S \
        -I "${REPO_ROOT}/src/llvmir/include" \
        "${REPO_ROOT}/src/llvmir/src/bytecodes.c" \
        -o "${WORK_DIR}/p2_test_canonical.ll"
      p2_canon="${WORK_DIR}/p2_test_canonical.ll"
      p2_full_canon=1
    else
      cat > "${WORK_DIR}/gen_min_canon.st" <<'SMALLTALK_MIN_CANON'
| outPath names |
outPath := OSEnvironment current at: 'AOT_MIN_CANON_OUT'.
names := Set with: 'bc_jit_cold_fallback'.
LLVMHotStateOffsets opcodeTable valuesDo: [ :spec | names add: spec first ].
outPath asFileReference writeStreamEncoded: 'utf8' do: [ :ws |
  ws
    nextPutAll: 'target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"'; lf;
    nextPutAll: 'target triple = "x86_64-unknown-linux-gnu"'; lf; lf.
  names asArray sorted do: [ :fn |
    ws
      nextPutAll: 'define dso_local i64 @'; nextPutAll: fn; nextPutAll: '() local_unnamed_addr {'; lf;
      nextPutAll: '  %1 = tail call i64 @vm_cold_generic()'; lf;
      nextPutAll: '  ret i64 %1'; lf;
      nextPutAll: '}'; lf; lf ].
  ws nextPutAll: 'declare i64 @vm_cold_generic()'; lf ].
Smalltalk snapshot: false andQuit: true.
SMALLTALK_MIN_CANON
      AOT_MIN_CANON_OUT="${WORK_DIR}/p2_test_canonical.ll" \
        run_with_timeout "$PHARO_TIMEOUT" \
          "$PHARO_VM_ABS" --headless "$RUN_IMAGE" --no-default-preferences \
          st "${WORK_DIR}/gen_min_canon.st"
      p2_canon="${WORK_DIR}/p2_test_canonical.ll"
    fi
  fi
  if [ "$has_aarch64" -eq 1 ]; then
    p2_arches+=(aarch64)
  fi

  for p2_arch in "${p2_arches[@]}"; do
    local p1_ll="${WORK_DIR}/p1_interp_${p2_arch}.ll"
    local p1_obj="${WORK_DIR}/p1_interp_${p2_arch}.o"
    "${SCRIPT_DIR}/compile-aot-profile.sh" \
      --mode lower-pass1 \
      --canonical "$p2_canon" \
      --arch "$p2_arch" \
      --os linux \
      --with-jit \
      --with-aot \
      --vm "$PHARO_VM_ABS" \
      --image "$PHARO_IMAGE_ABS" \
      --llvm-st "$LLVM_ST_ABS" \
      -o "$p1_ll"
    "$OPT_BIN" -passes=verify -disable-output "$p1_ll"
    verified_count=$((verified_count + 1))
    "$LLC_BIN" -mtriple="${p2_arch}-unknown-linux-gnu" -relocation-model=pic \
      -filetype=obj "$p1_ll" -o "$p1_obj"
    [ -s "$p1_obj" ] || { echo "ERROR: Pass 1 llc produced empty object for ${p2_arch}" >&2; exit 1; }
  done

  local p1_wasm_ll="${WORK_DIR}/p1_interp_wasm64_a32.ll"
  local p1_wasm_obj="${WORK_DIR}/p1_interp_wasm64_a32.o"
  "${SCRIPT_DIR}/compile-aot-profile.sh" \
    --mode lower-pass1-wasm \
    --canonical "$p2_canon" \
    --address32 \
    --with-aot \
    --vm "$PHARO_VM_ABS" \
    --image "$PHARO_IMAGE_ABS" \
    --llvm-st "$LLVM_ST_ABS" \
    -o "$p1_wasm_ll"
  "$OPT_BIN" -passes=verify -disable-output "$p1_wasm_ll"
  verified_count=$((verified_count + 1))
  local wasm_sw_cases
  wasm_sw_cases="$(awk '
    /^dispatch:/ { in_disp = 1; next }
    in_disp && /^[A-Za-z0-9_.$]+:/ { in_disp = 0 }
    in_disp && /^[[:space:]]*switch i32 / { in_sw = 1; next }
    in_sw && /^[[:space:]]*\]/ { in_sw = 0; exit }
    in_sw && /^[[:space:]]*i32 [0-9]+, label %/ { c++ }
    END { print c + 0 }
  ' "$p1_wasm_ll")"
  if [ "$wasm_sw_cases" -ne 468 ]; then
    echo "ERROR: Pass 1 Wasm dispatch switch expected 468 cases, got ${wasm_sw_cases}" >&2
    exit 1
  fi
  if [ "$p2_full_canon" -eq 1 ]; then
    "${SCRIPT_DIR}/compile-aot-profile.sh" \
      --mode verify-ir \
      --verify-mode pass1-wasm \
      --canonical "$p2_canon" \
      --vm "$PHARO_VM_ABS" \
      --image "$PHARO_IMAGE_ABS" \
      --llvm-st "$LLVM_ST_ABS" \
      "$p1_wasm_ll" >/dev/null
  fi
  if [ "$has_wasm64" -eq 1 ]; then
    "$LLC_BIN" -mtriple=wasm64-unknown-emscripten -mattr=+simd128 \
      -filetype=obj "$p1_wasm_ll" -o "$p1_wasm_obj"
    [ -s "$p1_wasm_obj" ] || { echo "ERROR: Pass 1 Wasm llc produced empty object" >&2; exit 1; }
  fi

  for p2_arch in "${p2_arches[@]}"; do
    local p2_ll="${WORK_DIR}/p2_stencils_${p2_arch}.ll"
    local p2_bc="${WORK_DIR}/p2_stencils_${p2_arch}.bc"
    local p2_obj="${WORK_DIR}/p2_stencils_${p2_arch}.o"
    local p2_hdr="${WORK_DIR}/p2_stencils_${p2_arch}.h"
    local p2_llc_extra=()
    if [ "$p2_arch" = "aarch64" ]; then
      p2_llc_extra=(-mattr=+reserve-x18)
    fi
    "${SCRIPT_DIR}/compile-aot-profile.sh" \
      --mode lower-pass2 \
      --canonical "$p2_canon" \
      --target "$p2_arch" \
      --vm "$PHARO_VM_ABS" \
      --image "$PHARO_IMAGE_ABS" \
      --llvm-st "$LLVM_ST_ABS" \
      -o "$p2_ll"
    "$OPT_BIN" -passes=verify -disable-output "$p2_ll"
    verified_count=$((verified_count + 1))
    "$OPT_BIN" -O3 "$p2_ll" -o "$p2_bc"
    "$LLC_BIN" -mtriple="${p2_arch}-unknown-linux-gnu" -relocation-model=pic \
      -code-model=small -function-sections -O3 ${p2_llc_extra[@]+"${p2_llc_extra[@]}"} \
      -filetype=obj "$p2_bc" -o "$p2_obj"
    [ -s "$p2_obj" ] || { echo "ERROR: Pass 2 llc produced empty ELF64 object for ${p2_arch}" >&2; exit 1; }
    "${SCRIPT_DIR}/compile-aot-profile.sh" \
      --mode extract-stencils \
      --object "$p2_obj" \
      --arch "$p2_arch" \
      --annotate-machine-code \
      --vm "$PHARO_VM_ABS" \
      --image "$PHARO_IMAGE_ABS" \
      --llvm-st "$LLVM_ST_ABS" \
      -o "$p2_hdr" >/dev/null
    [ -s "$p2_hdr" ] || { echo "ERROR: Pass 2 extract-stencils produced empty header for ${p2_arch}" >&2; exit 1; }
    if [ "$p2_full_canon" -eq 1 ]; then
      if ! grep -Eq "ST_(X86_64|AARCH64)_COUNT = 562" "$p2_hdr"; then
        echo "ERROR: Pass 2 header for ${p2_arch} missing expected 562 stencils" >&2
        exit 1
      fi
      if [ "$p2_arch" = "x86_64" ] && ! grep -Eq "0x[0-9a-f]*[1-9a-f][0-9a-f]*U," "$p2_hdr"; then
        echo "ERROR: Pass 2 x86_64 header missing non-zero Intel JCC-erratum masks under --annotate-machine-code" >&2
        exit 1
      fi
    else
      if ! grep -Eq "ST_(X86_64|AARCH64)_COUNT = [1-9][0-9]*" "$p2_hdr"; then
        echo "ERROR: Pass 2 header for ${p2_arch} missing stencil count enum" >&2
        exit 1
      fi
    fi
  done

  echo "LLVM IR/ISA gates (${verified_count} modules): opt verify, M4 unroll4 + DWARF, M5 SSE2/NEON/SIMD128, M7 Hilbert + cross-ISA codegen, M9d.2 Pass 1 Native/Wasm (${p2_arches[*]} + wasm64), M9d.1 Pass 2 ELF64 stencils (${p2_arches[*]}) OK"
}

if [ "$RUN_TESTS" -eq 1 ]; then
  IR_DUMP_DIR="${WORK_DIR}/ir_dumps"
  mkdir -p "$IR_DUMP_DIR"

  cat > "${WORK_DIR}/run_tests.st" <<'SMALLTALK_TESTS'
| out errOut testClasses suite result vmBackendPassedCount |
out := Stdio stdout.
errOut := Stdio stderr.
[
  testClasses := (TestCase allSubclasses select: [ :cls |
    cls isAbstract not and: [
      cls package
        ifNil: [ false ]
        ifNotNil: [ :pkg | #( 'LLVM-Compiler-Tests' 'LLVM-Orc-Tests' 'LLVM-VMBackend-Tests' ) includes: pkg name asString ] ] ])
    asArray sorted: [ :a :b | a name <= b name ].

  testClasses isEmpty ifTrue: [
    errOut nextPutAll: 'ERROR: no test classes found in LLVM-Compiler-Tests, LLVM-Orc-Tests, or LLVM-VMBackend-Tests'; lf; flush.
    Smalltalk exit: 1 ].

  suite := TestSuite named: 'llvm.st SUnit Suite'.
  testClasses do: [ :cls | suite addTests: cls buildSuite tests ].
  suite tests isEmpty ifTrue: [
    errOut nextPutAll: 'ERROR: SUnit test suite is empty'; lf; flush.
    Smalltalk exit: 1 ].

  result := suite run.
  vmBackendPassedCount := result passed count: [ :tc |
    tc class package
      ifNil: [ false ]
      ifNotNil: [ :pkg | pkg name asString = 'LLVM-VMBackend-Tests' ] ].
  out
    nextPutAll: 'SUnit ('; print: testClasses size; nextPutAll: ' classes): ';
    print: result runCount; nextPutAll: ' run (';
    print: suite tests size; nextPutAll: ' total, LLVM-VMBackend-Tests: ';
    print: vmBackendPassedCount; nextPutAll: ' passed), ';
    print: result passedCount; nextPutAll: ' passed, ';
    print: result skippedCount; nextPutAll: ' skipped, ';
    print: result failureCount; nextPutAll: ' failures, ';
    print: result errorCount; nextPutAll: ' errors';
    lf; flush.

  (result failureCount > 0 or: [ result errorCount > 0 ]) ifTrue: [
    | reportBad |
    reportBad := [ :kind :tests |
      tests do: [ :tc |
        | reproduced |
        reproduced := false.
        errOut nextPutAll: kind; nextPutAll: ': '; nextPutAll: tc printString; lf.
        [ tc runCase ]
          on: TestFailure , Error
          do: [ :ex |
            | stack |
            reproduced := true.
            errOut nextPutAll: '  '; nextPutAll: ex description asString; lf.
            stack := ex signalerContext stack.
            (stack first: (30 min: stack size)) do: [ :ctx |
              errOut nextPutAll: '    '; nextPutAll: ctx printString; lf ] ].
        reproduced ifFalse: [
          errOut
            nextPutAll: '  (did not reproduce on unmanaged re-run; likely TestTookTooMuchTime / defaultTimeLimit exceeded)';
            lf ].
        errOut flush ] ].
    reportBad value: 'FAIL' value: result failures.
    reportBad value: 'ERROR' value: result errors.
    Smalltalk exit: 1 ].

  result runCount >= 290 ifFalse: [
    errOut
      nextPutAll: 'ERROR: expected >= 290 non-skipped tests run, got ';
      print: result runCount; lf; flush.
    Smalltalk exit: 1 ].

  vmBackendPassedCount >= 130 ifFalse: [
    errOut
      nextPutAll: 'ERROR: expected >= 130 non-skipped tests passed in LLVM-VMBackend-Tests, got ';
      print: vmBackendPassedCount; lf; flush.
    Smalltalk exit: 1 ].

  Smalltalk snapshot: false andQuit: true
] on: Error do: [ :ex |
  | stack |
  errOut nextPutAll: 'TEST RUNNER ERROR: ' , ex description asString; lf.
  stack := ex signalerContext stack.
  (stack first: (30 min: stack size)) do: [ :ctx |
    errOut nextPutAll: '  '; nextPutAll: ctx printString; lf ].
  errOut flush.
  Smalltalk exit: 1 ].
SMALLTALK_TESTS

  export PHARO_VM_REPO_ROOT="$REPO_ROOT"
  export AOT_TEST_DUMP_DIR="$IR_DUMP_DIR"
  [ -n "$OPT_BIN" ] && export LLVMIR_OPT="$OPT_BIN"
  [ -n "$LLC_BIN" ] && export LLVMIR_LLC="$LLC_BIN"
  [ -n "$CANONICAL" ] && export LLVMIR_CANONICAL_LL="$CANONICAL"

  rc=0
  (
    cd "$WORK_DIR"
    run_with_timeout "$PHARO_TIMEOUT" \
      "$PHARO_VM_ABS" --headless "$RUN_IMAGE" --no-default-preferences \
      st "${WORK_DIR}/run_tests.st"
  ) || rc=$?
  if [ "$rc" -ne 0 ]; then
    if [ "$rc" -eq 124 ] || [ "$rc" -eq 142 ]; then
      echo "ERROR: SUnit test run timed out after ${PHARO_TIMEOUT}s" >&2
    fi
    exit "$rc"
  fi

  if [ "$NO_LLVM_TOOLS" -eq 0 ]; then
    verify_dumped_test_ir "$IR_DUMP_DIR"
  fi
fi

install_output_preserving_mtime() {
  local src_file="$1"
  local dst_file="$2"
  local out_parent out_dir out_abs
  out_parent="$(dirname "$dst_file")"
  ( umask "$ORIG_UMASK"; mkdir -p "$out_parent" )
  out_dir="$(cd "$out_parent" && pwd)"
  out_abs="${out_dir}/$(basename "$dst_file")"
  if [ -f "$out_abs" ] && cmp -s "$src_file" "$out_abs"; then
    return 0
  fi
  TMP_OUT="${out_dir}/.$(basename "$dst_file").tmp.$$"
  ( umask "$ORIG_UMASK"; cat "$src_file" > "$TMP_OUT" )
  mv "$TMP_OUT" "$out_abs"
  TMP_OUT=""
}

if [ "$MODE" = "prepare-interp" ]; then
  cat > "${WORK_DIR}/prepare_interp.st" <<'SMALLTALK_PREPARE_INTERP'
[
  | env interpPath bridgeDir withJit withAot outPath preparerCls |
  env := OSEnvironment current.
  interpPath := env at: 'AOT_INTERP_PATH'.
  bridgeDir := env at: 'AOT_BRIDGE_DIR'.
  withJit := (env at: 'AOT_WITH_JIT' ifAbsent: [ '0' ]) = '1'.
  withAot := (env at: 'AOT_WITH_AOT' ifAbsent: [ '0' ]) = '1'.
  outPath := env at: 'AOT_OUT_PATH'.

  preparerCls := Smalltalk globals at: #LLVMInterpPreparer.
  preparerCls
    prepareInterpFile: interpPath
    to: outPath
    bridgeDir: bridgeDir
    withJIT: withJit
    withAOT: withAot.
  Smalltalk snapshot: false andQuit: true
] on: Error do: [ :ex |
  | stack |
  Stdio stderr nextPutAll: 'PREPARE INTERP ERROR: ' , ex description asString; lf.
  stack := ex signalerContext stack.
  (stack first: (25 min: stack size)) do: [ :ctx |
    Stdio stderr nextPutAll: '  '; nextPutAll: ctx printString; lf ].
  Stdio stderr flush.
  Smalltalk exit: 1 ].
SMALLTALK_PREPARE_INTERP

  PREP_GEN_OUT="${WORK_DIR}/interp_llvmir.c"
  rc=0
  (
    cd "$WORK_DIR"
    AOT_INTERP_PATH="$INTERP_FILE" \
    AOT_BRIDGE_DIR="$BRIDGE_DIR" \
    AOT_WITH_JIT="$WITH_JIT" \
    AOT_WITH_AOT="$WITH_AOT" \
    AOT_OUT_PATH="$PREP_GEN_OUT" \
      run_with_timeout "$PHARO_TIMEOUT" \
        "$PHARO_VM_ABS" --headless "$RUN_IMAGE" --no-default-preferences \
        st "${WORK_DIR}/prepare_interp.st"
  ) || rc=$?
  if [ "$rc" -ne 0 ]; then
    if [ "$rc" -eq 124 ] || [ "$rc" -eq 142 ]; then
      echo "ERROR: prepare-interp timed out after ${PHARO_TIMEOUT}s" >&2
    fi
    exit "$rc"
  fi
  if [ ! -s "$PREP_GEN_OUT" ]; then
    echo "ERROR: LLVMInterpPreparer produced empty output" >&2
    exit 1
  fi
  install_output_preserving_mtime "$PREP_GEN_OUT" "$OUT_FILE"
elif [ "$MODE" = "lower-pass1" ]; then
  cat > "${WORK_DIR}/lower_pass1.st" <<'SMALLTALK_LOWER_PASS1'
[
  | env canonicalPath archStr osStr withJit withAot outPath compilerCls |
  env := OSEnvironment current.
  canonicalPath := env at: 'AOT_CANONICAL_PATH'.
  archStr := env at: 'AOT_ARCH'.
  osStr := env at: 'AOT_OS'.
  withJit := (env at: 'AOT_WITH_JIT' ifAbsent: [ '0' ]) = '1'.
  withAot := (env at: 'AOT_WITH_AOT' ifAbsent: [ '0' ]) = '1'.
  outPath := env at: 'AOT_OUT_PATH'.

  compilerCls := Smalltalk globals at: #LLVMPass1NativeCompiler.
  compilerCls
    compileCanonicalFile: canonicalPath
    arch: archStr
    os: osStr
    withJIT: withJit
    withAOT: withAot
    to: outPath.
  Smalltalk snapshot: false andQuit: true
] on: Error do: [ :ex |
  | stack |
  Stdio stderr nextPutAll: 'LOWER PASS1 ERROR: ' , ex description asString; lf.
  stack := ex signalerContext stack.
  (stack first: (25 min: stack size)) do: [ :ctx |
    Stdio stderr nextPutAll: '  '; nextPutAll: ctx printString; lf ].
  Stdio stderr flush.
  Smalltalk exit: 1 ].
SMALLTALK_LOWER_PASS1

  PASS1_GEN_OUT="${WORK_DIR}/interp_pass1.ll"
  rc=0
  if [ -n "$OUT_FILE" ]; then
    (
      cd "$WORK_DIR"
      AOT_CANONICAL_PATH="$CANONICAL" \
      AOT_ARCH="$EXPECTED_ARCH" \
      AOT_OS="$TARGET_OS" \
      AOT_WITH_JIT="$WITH_JIT" \
      AOT_WITH_AOT="$WITH_AOT" \
      AOT_OUT_PATH="$PASS1_GEN_OUT" \
        run_with_timeout "$PHARO_TIMEOUT" \
          "$PHARO_VM_ABS" --headless "$RUN_IMAGE" --no-default-preferences \
          st "${WORK_DIR}/lower_pass1.st"
    ) || rc=$?
  else
    (
      cd "$WORK_DIR"
      AOT_CANONICAL_PATH="$CANONICAL" \
      AOT_ARCH="$EXPECTED_ARCH" \
      AOT_OS="$TARGET_OS" \
      AOT_WITH_JIT="$WITH_JIT" \
      AOT_WITH_AOT="$WITH_AOT" \
      AOT_OUT_PATH="$PASS1_GEN_OUT" \
        run_with_timeout "$PHARO_TIMEOUT" \
          "$PHARO_VM_ABS" --headless "$RUN_IMAGE" --no-default-preferences \
          st "${WORK_DIR}/lower_pass1.st" 1>&2
    ) || rc=$?
  fi
  if [ "$rc" -ne 0 ]; then
    if [ "$rc" -eq 124 ] || [ "$rc" -eq 142 ]; then
      echo "ERROR: lower-pass1 timed out after ${PHARO_TIMEOUT}s" >&2
    fi
    exit "$rc"
  fi
  if [ ! -s "$PASS1_GEN_OUT" ]; then
    echo "ERROR: LLVMPass1NativeCompiler produced empty IR output" >&2
    exit 1
  fi
  if [ -n "$OUT_FILE" ]; then
    install_output_preserving_mtime "$PASS1_GEN_OUT" "$OUT_FILE"
  else
    cat "$PASS1_GEN_OUT"
  fi
elif [ "$MODE" = "lower-pass1-wasm" ]; then
  cat > "${WORK_DIR}/lower_pass1_wasm.st" <<'SMALLTALK_LOWER_PASS1_WASM'
[
  | env canonicalPath addr32 withAot outPath compilerCls |
  env := OSEnvironment current.
  canonicalPath := env at: 'AOT_CANONICAL_PATH'.
  addr32 := (env at: 'AOT_ADDRESS32' ifAbsent: [ '0' ]) = '1'.
  withAot := (env at: 'AOT_WITH_AOT' ifAbsent: [ '0' ]) = '1'.
  outPath := env at: 'AOT_OUT_PATH'.

  compilerCls := Smalltalk globals at: #LLVMPass1WasmCompiler.
  compilerCls
    compileCanonicalFile: canonicalPath
    address32: addr32
    withAOT: withAot
    to: outPath.
  Smalltalk snapshot: false andQuit: true
] on: Error do: [ :ex |
  | stack |
  Stdio stderr nextPutAll: 'LOWER PASS1 WASM ERROR: ' , ex description asString; lf.
  stack := ex signalerContext stack.
  (stack first: (25 min: stack size)) do: [ :ctx |
    Stdio stderr nextPutAll: '  '; nextPutAll: ctx printString; lf ].
  Stdio stderr flush.
  Smalltalk exit: 1 ].
SMALLTALK_LOWER_PASS1_WASM

  PASS1_WASM_GEN_OUT="${WORK_DIR}/interp_pass1_wasm.ll"
  rc=0
  if [ -n "$OUT_FILE" ]; then
    (
      cd "$WORK_DIR"
      AOT_CANONICAL_PATH="$CANONICAL" \
      AOT_ADDRESS32="$ADDRESS32" \
      AOT_WITH_AOT="$WITH_AOT" \
      AOT_OUT_PATH="$PASS1_WASM_GEN_OUT" \
        run_with_timeout "$PHARO_TIMEOUT" \
          "$PHARO_VM_ABS" --headless "$RUN_IMAGE" --no-default-preferences \
          st "${WORK_DIR}/lower_pass1_wasm.st"
    ) || rc=$?
  else
    (
      cd "$WORK_DIR"
      AOT_CANONICAL_PATH="$CANONICAL" \
      AOT_ADDRESS32="$ADDRESS32" \
      AOT_WITH_AOT="$WITH_AOT" \
      AOT_OUT_PATH="$PASS1_WASM_GEN_OUT" \
        run_with_timeout "$PHARO_TIMEOUT" \
          "$PHARO_VM_ABS" --headless "$RUN_IMAGE" --no-default-preferences \
          st "${WORK_DIR}/lower_pass1_wasm.st" 1>&2
    ) || rc=$?
  fi
  if [ "$rc" -ne 0 ]; then
    if [ "$rc" -eq 124 ] || [ "$rc" -eq 142 ]; then
      echo "ERROR: lower-pass1-wasm timed out after ${PHARO_TIMEOUT}s" >&2
    fi
    exit "$rc"
  fi
  if [ ! -s "$PASS1_WASM_GEN_OUT" ]; then
    echo "ERROR: LLVMPass1WasmCompiler produced empty IR output" >&2
    exit 1
  fi
  if [ -n "$OUT_FILE" ]; then
    install_output_preserving_mtime "$PASS1_WASM_GEN_OUT" "$OUT_FILE"
  else
    cat "$PASS1_WASM_GEN_OUT"
  fi
elif [ "$MODE" = "lower-pass2" ]; then
  cat > "${WORK_DIR}/lower_pass2.st" <<'SMALLTALK_LOWER_PASS2'
[
  | env canonicalPath targetStr outPath compilerCls |
  env := OSEnvironment current.
  canonicalPath := env at: 'AOT_CANONICAL_PATH'.
  targetStr := env at: 'AOT_TARGET'.
  outPath := env at: 'AOT_OUT_PATH'.

  compilerCls := Smalltalk globals at: #LLVMPass2StencilCompiler.
  compilerCls
    compileCanonicalFile: canonicalPath
    target: targetStr
    to: outPath.
  Smalltalk snapshot: false andQuit: true
] on: Error do: [ :ex |
  | stack |
  Stdio stderr nextPutAll: 'LOWER PASS2 ERROR: ' , ex description asString; lf.
  stack := ex signalerContext stack.
  (stack first: (25 min: stack size)) do: [ :ctx |
    Stdio stderr nextPutAll: '  '; nextPutAll: ctx printString; lf ].
  Stdio stderr flush.
  Smalltalk exit: 1 ].
SMALLTALK_LOWER_PASS2

  PASS2_GEN_OUT="${WORK_DIR}/stencils.ll"
  rc=0
  (
    cd "$WORK_DIR"
    AOT_CANONICAL_PATH="$CANONICAL" \
    AOT_TARGET="$TARGET" \
    AOT_OUT_PATH="$PASS2_GEN_OUT" \
      run_with_timeout "$PHARO_TIMEOUT" \
        "$PHARO_VM_ABS" --headless "$RUN_IMAGE" --no-default-preferences \
        st "${WORK_DIR}/lower_pass2.st"
  ) || rc=$?
  if [ "$rc" -ne 0 ]; then
    if [ "$rc" -eq 124 ] || [ "$rc" -eq 142 ]; then
      echo "ERROR: lower-pass2 timed out after ${PHARO_TIMEOUT}s" >&2
    fi
    exit "$rc"
  fi
  if [ ! -s "$PASS2_GEN_OUT" ]; then
    echo "ERROR: LLVMPass2StencilCompiler produced empty IR output" >&2
    exit 1
  fi
  install_output_preserving_mtime "$PASS2_GEN_OUT" "$OUT_FILE"
elif [ "$MODE" = "extract-stencils" ]; then
  cat > "${WORK_DIR}/extract_stencils.st" <<'SMALLTALK_EXTRACT_STENCILS'
[
  | env objPath expArch annotate outPath dispOut extractorCls extractor elfBytes hdr outFile |
  env := OSEnvironment current.
  objPath := env at: 'AOT_OBJECT_PATH'.
  expArch := env at: 'AOT_EXPECTED_ARCH' ifAbsent: [ '' ].
  expArch isEmpty ifTrue: [ expArch := nil ].
  annotate := (env at: 'AOT_ANNOTATE_MC' ifAbsent: [ '0' ]) = '1'.
  outPath := env at: 'AOT_OUT_PATH'.
  dispOut := env at: 'AOT_DISPLAY_OUT' ifAbsent: [ outPath ].

  extractorCls := Smalltalk globals at: #LLVMElf64StencilExtractor.
  elfBytes := objPath asFileReference binaryReadStreamDo: [ :s | s contents ].
  extractor := extractorCls new
    expectedArch: expArch;
    annotateMachineCode: annotate;
    yourself.
  hdr := extractor extractFromBytes: elfBytes.
  outFile := outPath asFileReference.
  outFile ensureDelete.
  outFile binaryWriteStreamDo: [ :ws | ws nextPutAll: hdr utf8Encoded ].
  Stdio stdout nextPutAll: (extractor formatSummaryForOutput: dispOut); lf; flush.
  Smalltalk snapshot: false andQuit: true
] on: Error do: [ :ex |
  | stack |
  Stdio stderr nextPutAll: 'EXTRACT STENCILS ERROR: ' , ex description asString; lf.
  stack := ex signalerContext stack.
  (stack first: (25 min: stack size)) do: [ :ctx |
    Stdio stderr nextPutAll: '  '; nextPutAll: ctx printString; lf ].
  Stdio stderr flush.
  Smalltalk exit: 1 ].
SMALLTALK_EXTRACT_STENCILS

  STENCILS_GEN_OUT="${WORK_DIR}/stencils.h"
  rc=0
  (
    cd "$WORK_DIR"
    AOT_OBJECT_PATH="$OBJECT_FILE" \
    AOT_EXPECTED_ARCH="$EXPECTED_ARCH" \
    AOT_ANNOTATE_MC="$ANNOTATE_MACHINE_CODE" \
    AOT_OUT_PATH="$STENCILS_GEN_OUT" \
    AOT_DISPLAY_OUT="$OUT_FILE" \
      run_with_timeout "$PHARO_TIMEOUT" \
        "$PHARO_VM_ABS" --headless "$RUN_IMAGE" --no-default-preferences \
        st "${WORK_DIR}/extract_stencils.st"
  ) || rc=$?
  if [ "$rc" -ne 0 ]; then
    if [ "$rc" -eq 124 ] || [ "$rc" -eq 142 ]; then
      echo "ERROR: extract-stencils timed out after ${PHARO_TIMEOUT}s" >&2
    fi
    exit "$rc"
  fi
  if [ ! -s "$STENCILS_GEN_OUT" ]; then
    echo "ERROR: LLVMElf64StencilExtractor produced empty header output" >&2
    exit 1
  fi
  install_output_preserving_mtime "$STENCILS_GEN_OUT" "$OUT_FILE"
elif [ "$MODE" = "verify-ir" ]; then
  VERIFY_DISASM_FILE=""
  if [ "$VERIFY_SELF_TEST" -eq 0 ] && [ "$VERIFY_MUTATE_REAL" -eq 0 ] && [ "$VERIFY_NO_SIMD" -eq 0 ] && [ "$VERIFY_MODE" = "simd-prims" ] && [ -n "$OBJECT_FILE" ] && [ -n "$OBJDUMP_BIN" ]; then
    VERIFY_DISASM_FILE="${WORK_DIR}/simd_disasm.txt"
    if ! "$OBJDUMP_BIN" -d "$OBJECT_FILE" > "$VERIFY_DISASM_FILE" 2>"${WORK_DIR}/simd_objdump.err"; then
      echo "ERROR: llvm-objdump failed on ${OBJECT_FILE}:" >&2
      cat "${WORK_DIR}/simd_objdump.err" >&2 || true
      exit 1
    fi
  fi

  if [ -n "$VERIFY_STAMP" ]; then
    case "$VERIFY_STAMP" in
      /*) _stamp_target="$VERIFY_STAMP" ;;
      *) _stamp_target="${CALLER_PWD}/${VERIFY_STAMP}" ;;
    esac
    ( umask "$ORIG_UMASK"; mkdir -p "$(dirname "$_stamp_target")" )
    VERIFY_STAMP="$(abs_path "$_stamp_target")"
  fi

  VERIFY_INPUTS_FILE="${WORK_DIR}/verify_inputs.txt"
  : > "$VERIFY_INPUTS_FILE"
  for _vinp in ${VERIFY_INPUTS[@]+"${VERIFY_INPUTS[@]}"}; do
    printf '%s\n' "$_vinp" >> "$VERIFY_INPUTS_FILE"
  done

  cat > "${WORK_DIR}/verify_ir.st" <<'SMALLTALK_VERIFY_IR'
[
  (Smalltalk globals at: #LLVMIRVerifier) runCliWithEnv: OSEnvironment current.
  Smalltalk snapshot: false andQuit: true
] on: Error do: [ :ex |
  Stdio stderr nextPutAll: 'VERIFY IR ERROR: ' , ex description asString; lf; flush.
  Smalltalk exit: 1 ].
SMALLTALK_VERIFY_IR

  rc=0
  (
    umask "$ORIG_UMASK"
    cd "$WORK_DIR"
    LLVMIR_LLVM_ST_DIR="$LLVM_ST_ABS" \
    AOT_REPO_ROOT="$REPO_ROOT" \
    AOT_VERIFY_SELF_TEST="$VERIFY_SELF_TEST" \
    AOT_VERIFY_MUTATE_REAL="$VERIFY_MUTATE_REAL" \
    AOT_VERIFY_NO_SIMD="$VERIFY_NO_SIMD" \
    AOT_VERIFY_MODE="$VERIFY_MODE" \
    AOT_VERIFY_INPUTS_FILE="$VERIFY_INPUTS_FILE" \
    AOT_ARCH="$EXPECTED_ARCH" \
    AOT_TARGET="$TARGET" \
    AOT_CANONICAL_PATH="$CANONICAL" \
    AOT_HEADER_PATH="$VERIFY_HEADER" \
    AOT_JIT_INC_PATH="$VERIFY_JIT_INC" \
    AOT_OBJECT_PATH="$OBJECT_FILE" \
    AOT_DISASM_PATH="$VERIFY_DISASM_FILE" \
    AOT_STAMP_PATH="$VERIFY_STAMP" \
      run_with_timeout "$PHARO_TIMEOUT" \
        "$PHARO_VM_ABS" --headless "$RUN_IMAGE" --no-default-preferences \
        st "${WORK_DIR}/verify_ir.st"
  ) || rc=$?
  if [ "$rc" -ne 0 ]; then
    if [ -n "$VERIFY_STAMP" ] && [ -e "$VERIFY_STAMP" ]; then
      rm -f "$VERIFY_STAMP" 2>/dev/null || true
    fi
    if [ "$rc" -eq 124 ] || [ "$rc" -eq 142 ]; then
      echo "ERROR: verify-ir timed out after ${PHARO_TIMEOUT}s" >&2
    fi
    exit "$rc"
  fi
elif [ -n "$PROFILE" ]; then
  cat > "${WORK_DIR}/compile_aot.st" <<'SMALLTALK_COMPILE'
[
  | env profilePath canonicalPath targetSym osSym addr32 withJit pinPolicy debugInfo preserveMostEnv outPath
    layoutCls compilerCls layout opts jsonText irText outFile |
  env := OSEnvironment current.
  profilePath := env at: 'AOT_PROFILE_PATH'.
  canonicalPath := env at: 'AOT_CANONICAL_PATH' ifAbsent: [ '' ].
  targetSym := (env at: 'AOT_TARGET') asSymbol.
  osSym := (env at: 'AOT_OS') asSymbol.
  addr32 := (env at: 'AOT_ADDRESS32' ifAbsent: [ '0' ]) = '1'.
  withJit := (env at: 'AOT_WITH_JIT' ifAbsent: [ '0' ]) = '1'.
  pinPolicy := (env at: 'AOT_PIN_POLICY' ifAbsent: [ 'auto' ]) asSymbol.
  debugInfo := (env at: 'AOT_DEBUG_INFO' ifAbsent: [ '0' ]) = '1'.
  preserveMostEnv := env at: 'AOT_PRESERVE_MOST' ifAbsent: [ '' ].
  outPath := env at: 'AOT_OUT_PATH'.

  layoutCls := Smalltalk globals at: #LLVMTargetLayout.
  compilerCls := Smalltalk globals at: #LLVMAOTProfileCompiler.

  layout := layoutCls
    forArch: targetSym
    os: osSym
    withJIT: withJit
    address32: addr32.

  opts := Dictionary new.
  opts at: #pinPolicy put: pinPolicy.
  opts at: #debugInfo put: debugInfo.
  preserveMostEnv isEmpty ifFalse: [
    opts at: #preserveMostColdHelpers put: (preserveMostEnv = '1').
    opts at: #preserveMost put: (preserveMostEnv = '1') ].
  opts at: #profilePath put: profilePath.
  canonicalPath isEmpty ifFalse: [ opts at: #canonicalPath put: canonicalPath ].

  jsonText := profilePath asFileReference readStreamEncoded: 'utf8' do: [ :rs | rs contents ].
  irText := compilerCls
    compileProfileJSON: jsonText
    targetLayout: layout
    options: opts.

  outFile := outPath asFileReference.
  outFile ensureDelete.
  outFile binaryWriteStreamDo: [ :ws |
    ws nextPutAll: irText utf8Encoded ].
  Smalltalk snapshot: false andQuit: true
] on: Error do: [ :ex |
  | stack |
  Stdio stderr nextPutAll: 'AOT COMPILE ERROR: ' , ex description asString; lf.
  stack := ex signalerContext stack.
  (stack first: (25 min: stack size)) do: [ :ctx |
    Stdio stderr nextPutAll: '  '; nextPutAll: ctx printString; lf ].
  Stdio stderr flush.
  Smalltalk exit: 1 ].
SMALLTALK_COMPILE

  IR_GEN_OUT="${WORK_DIR}/aot_out.ll"
  rc=0
  if [ -n "$OUT_FILE" ]; then
    (
      cd "$WORK_DIR"
      AOT_PROFILE_PATH="$PROFILE" \
      AOT_CANONICAL_PATH="$CANONICAL" \
      AOT_TARGET="$TARGET" \
      AOT_OS="$TARGET_OS" \
      AOT_ADDRESS32="$ADDRESS32" \
      AOT_WITH_JIT="$WITH_JIT" \
      AOT_PIN_POLICY="$PIN_POLICY" \
      AOT_DEBUG_INFO="$DEBUG_INFO" \
      AOT_OUT_PATH="$IR_GEN_OUT" \
        run_with_timeout "$PHARO_TIMEOUT" \
          "$PHARO_VM_ABS" --headless "$RUN_IMAGE" --no-default-preferences \
          st "${WORK_DIR}/compile_aot.st"
    ) || rc=$?
  else
    (
      cd "$WORK_DIR"
      AOT_PROFILE_PATH="$PROFILE" \
      AOT_CANONICAL_PATH="$CANONICAL" \
      AOT_TARGET="$TARGET" \
      AOT_OS="$TARGET_OS" \
      AOT_ADDRESS32="$ADDRESS32" \
      AOT_WITH_JIT="$WITH_JIT" \
      AOT_PIN_POLICY="$PIN_POLICY" \
      AOT_DEBUG_INFO="$DEBUG_INFO" \
      AOT_OUT_PATH="$IR_GEN_OUT" \
        run_with_timeout "$PHARO_TIMEOUT" \
          "$PHARO_VM_ABS" --headless "$RUN_IMAGE" --no-default-preferences \
          st "${WORK_DIR}/compile_aot.st" 1>&2
    ) || rc=$?
  fi

  if [ "$rc" -ne 0 ]; then
    if [ "$rc" -eq 124 ] || [ "$rc" -eq 142 ]; then
      echo "ERROR: Pass 3 AOT compilation timed out after ${PHARO_TIMEOUT}s" >&2
    fi
    exit "$rc"
  fi

  if [ ! -s "$IR_GEN_OUT" ]; then
    echo "ERROR: Pharo AOT compiler produced empty IR output" >&2
    exit 1
  fi

  if [ -n "$OUT_FILE" ]; then
    out_parent="$(dirname "$OUT_FILE")"
    ( umask "$ORIG_UMASK"; mkdir -p "$out_parent" )
    out_dir="$(cd "$out_parent" && pwd)"
    out_abs="${out_dir}/$(basename "$OUT_FILE")"
    TMP_OUT="${out_dir}/.$(basename "$OUT_FILE").tmp.$$"
    ( umask "$ORIG_UMASK"; cat "$IR_GEN_OUT" > "$TMP_OUT" )
    mv "$TMP_OUT" "$out_abs"
    TMP_OUT=""
  else
    cat "$IR_GEN_OUT"
  fi
fi
