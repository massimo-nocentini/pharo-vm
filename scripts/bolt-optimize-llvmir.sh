#!/usr/bin/env bash
# bolt-optimize-llvmir.sh - Post-link llvm-bolt layout optimization for native
#                           Linux ELF Pharo LLVM-IR VMs (libPharoVMCore.so).
#
# Uses `llvm-bolt --instrument` (which works inside CI containers without
# hardware perf PMU / LBR access) to collect edge and call profiles on Pharo
# core workloads (tinyBenchmarks, OpalCompiler, Collections, Streams, SIMD),
# then optimizes libPharoVMCore.so with ext-tsp block layout, cdsort function
# ordering, hot/cold function splitting, and ICF.
#
# Prerequisites:
#   - Linux x86_64 or aarch64 ELF binary linked with -DLLVM_IR_BOLT=ON
#     (-Wl,--emit-relocs -Wl,-z,keep-text-section-prefix).
#   - llvm-bolt (and libbolt_rt_instr.a in <llvm-prefix>/lib/).
#
# Usage:
#   scripts/bolt-optimize-llvmir.sh --vm PATH --image PATH [options]
#
# Options:
#   --vm PATH          Path to the pharo VM executable (required)
#   --lib PATH         Path to libPharoVMCore.so (auto-detected from --vm if omitted)
#   --image PATH       Pharo .image file to train on (may be passed multiple times;
#                      always copied into a temporary directory before running)
#   --bolt PATH        Explicit path to llvm-bolt (auto-discovered if omitted)
#   --work-dir DIR     Scratch directory (default: mktemp -d, deleted on exit)
#   --keep-work-dir    Preserve scratch directory (fdata, logs, backup) on exit
#   --allow-skip       Exit 0 (leaving original binary intact) if llvm-bolt,
#                      libbolt_rt_instr.a, ELF relocations, or optimization fails
#   --dry-run          Validate toolchain and ELF relocations without modifying binary
#   -h, --help         Show this help message
set -euo pipefail

VM_BIN=""
LIB_PATH=""
BOLT_BIN=""
WORK_DIR=""
KEEP_WORK_DIR=0
ALLOW_SKIP=0
DRY_RUN=0
IMAGES=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --vm)            VM_BIN="$2"; shift 2 ;;
        --lib)           LIB_PATH="$2"; shift 2 ;;
        --image)         IMAGES+=("$2"); shift 2 ;;
        --bolt)          BOLT_BIN="$2"; shift 2 ;;
        --work-dir)      WORK_DIR="$2"; shift 2 ;;
        --keep-work-dir) KEEP_WORK_DIR=1; shift ;;
        --allow-skip)    ALLOW_SKIP=1; shift ;;
        --dry-run)       DRY_RUN=1; shift ;;
        -h|--help)
            sed -n '2,29p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "ERROR: unknown option: $1" >&2
            exit 2
            ;;
    esac
done

skip_or_die() {
    local msg="$1"
    if [[ "$ALLOW_SKIP" -eq 1 ]]; then
        echo "bolt-optimize-llvmir.sh: SKIP ($msg)" >&2
        exit 0
    fi
    echo "bolt-optimize-llvmir.sh: ERROR: $msg" >&2
    exit 1
}

if [[ "$(uname -s)" != "Linux" ]]; then
    skip_or_die "llvm-bolt optimization is only supported on Linux ELF binaries (got $(uname -s))"
fi

HOST_ARCH="$(uname -m)"
case "$HOST_ARCH" in
    x86_64|aarch64) ;;
    *) skip_or_die "unsupported Linux architecture '$HOST_ARCH' (expected x86_64 or aarch64)" ;;
esac

if [[ -z "$VM_BIN" ]]; then
    echo "ERROR: --vm <path/to/pharo> is required" >&2
    exit 2
fi
if [[ ! -x "$VM_BIN" ]]; then
    echo "ERROR: VM binary not found or not executable: $VM_BIN" >&2
    exit 1
fi
VM_BIN="$(cd "$(dirname "$VM_BIN")" && pwd)/$(basename "$VM_BIN")"
VM_DIR="$(dirname "$VM_BIN")"

if [[ -z "$LIB_PATH" ]]; then
    if [[ -f "$VM_DIR/libPharoVMCore.so" ]]; then
        LIB_PATH="$VM_DIR/libPharoVMCore.so"
    elif [[ -f "$VM_DIR/lib/libPharoVMCore.so" ]]; then
        LIB_PATH="$VM_DIR/lib/libPharoVMCore.so"
    else
        echo "ERROR: could not locate libPharoVMCore.so next to $VM_BIN (pass --lib)" >&2
        exit 1
    fi
fi
if [[ ! -f "$LIB_PATH" ]]; then
    echo "ERROR: libPharoVMCore.so not found: $LIB_PATH" >&2
    exit 1
fi
LIB_PATH="$(cd "$(dirname "$LIB_PATH")" && pwd)/$(basename "$LIB_PATH")"

if [[ ${#IMAGES[@]} -eq 0 && "$DRY_RUN" -eq 0 ]]; then
    echo "ERROR: at least one --image <path/to/Pharo.image> is required" >&2
    exit 2
fi
for img in "${IMAGES[@]}"; do
    if [[ ! -f "$img" ]]; then
        echo "ERROR: training image not found: $img" >&2
        exit 1
    fi
done

# Discover llvm-bolt (explicit flag -> alongside clang -> PATH -> ~/.local/opt/llvm*)
if [[ -z "$BOLT_BIN" ]]; then
    CLANG_BIN="$(command -v clang || true)"
    if [[ -n "$CLANG_BIN" ]]; then
        CLANG_DIR="$(dirname "$(readlink -f "$CLANG_BIN" 2>/dev/null || echo "$CLANG_BIN")")"
        if [[ -x "$CLANG_DIR/llvm-bolt" ]]; then
            BOLT_BIN="$CLANG_DIR/llvm-bolt"
        fi
    fi
fi
if [[ -z "$BOLT_BIN" ]]; then
    BOLT_BIN="$(command -v llvm-bolt || true)"
fi
if [[ -z "$BOLT_BIN" ]]; then
    shopt -s nullglob
    for cand in "$HOME"/.local/opt/llvm*/bin/llvm-bolt /usr/lib/llvm-*/bin/llvm-bolt; do
        if [[ -x "$cand" ]]; then
            BOLT_BIN="$cand"
            break
        fi
    done
    shopt -u nullglob
fi
if [[ -z "$BOLT_BIN" || ! -x "$BOLT_BIN" ]]; then
    skip_or_die "llvm-bolt not found (install full LLVM toolchain or pass --bolt PATH)"
fi

BOLT_REAL="$(readlink -f "$BOLT_BIN" 2>/dev/null || echo "$BOLT_BIN")"
BOLT_BIN_DIR="$(dirname "$BOLT_REAL")"
BOLT_PREFIX="$(cd "$BOLT_BIN_DIR/.." && pwd)"
BOLT_RT_INSTR=""
for cand in \
    "$BOLT_PREFIX/lib/libbolt_rt_instr.a" \
    "$BOLT_PREFIX/lib64/libbolt_rt_instr.a" \
    "$BOLT_PREFIX/lib/${HOST_ARCH}-unknown-linux-gnu/libbolt_rt_instr.a"; do
    if [[ -f "$cand" ]]; then
        BOLT_RT_INSTR="$cand"
        break
    fi
done
if [[ -z "$BOLT_RT_INSTR" ]]; then
    skip_or_die "libbolt_rt_instr.a not found under $BOLT_PREFIX/lib (required for llvm-bolt --instrument)"
fi

MERGE_FDATA=""
if [[ -x "$BOLT_BIN_DIR/merge-fdata" ]]; then
    MERGE_FDATA="$BOLT_BIN_DIR/merge-fdata"
else
    MERGE_FDATA="$(command -v merge-fdata || true)"
fi

READELF_BIN=""
if [[ -x "$BOLT_BIN_DIR/llvm-readelf" ]]; then
    READELF_BIN="$BOLT_BIN_DIR/llvm-readelf"
elif command -v llvm-readelf >/dev/null 2>&1; then
    READELF_BIN="$(command -v llvm-readelf)"
elif command -v readelf >/dev/null 2>&1; then
    READELF_BIN="$(command -v readelf)"
fi

if [[ -n "$READELF_BIN" ]]; then
    READELF_SECTIONS="$("$READELF_BIN" -SW "$LIB_PATH" 2>/dev/null || true)"
    if ! grep -q '\.rela\.text' <<< "$READELF_SECTIONS"; then
        skip_or_die "$LIB_PATH has no .rela.text relocations (rebuild with -DLLVM_IR_BOLT=ON)"
    fi
fi

echo "=== llvm-bolt Post-Link Optimization ($HOST_ARCH) ==="
echo "  VM     : $VM_BIN"
echo "  Lib    : $LIB_PATH"
echo "  BOLT   : $BOLT_BIN"
echo "  RT lib : $BOLT_RT_INSTR"
echo "  Images : ${#IMAGES[@]}"

if [[ "$DRY_RUN" -eq 1 ]]; then
    echo "bolt-optimize-llvmir.sh: dry-run OK"
    exit 0
fi

CREATED_WORK_DIR=0
if [[ -z "$WORK_DIR" ]]; then
    WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/pharo-bolt.XXXXXX")"
    CREATED_WORK_DIR=1
else
    mkdir -p "$WORK_DIR"
fi

ORIG_BACKUP="$WORK_DIR/libPharoVMCore.so.orig"
INSTR_LIB="$WORK_DIR/libPharoVMCore.so.instr"
OPT_LIB="$WORK_DIR/libPharoVMCore.so.bolt"
FDATA_PREFIX="$WORK_DIR/bolt-profile"
MERGED_FDATA="$WORK_DIR/merged.fdata"
BOLT_COMMITTED=0

cp -p "$LIB_PATH" "$ORIG_BACKUP"

cleanup() {
    local rc=$?
    if [[ "$BOLT_COMMITTED" -eq 0 && -f "$ORIG_BACKUP" ]]; then
        echo "bolt-optimize-llvmir.sh: restoring original $LIB_PATH" >&2
        cp -p "$ORIG_BACKUP" "$LIB_PATH" || true
    fi
    if [[ "$KEEP_WORK_DIR" -eq 0 && "$CREATED_WORK_DIR" -eq 1 && -d "$WORK_DIR" ]]; then
        rm -rf "$WORK_DIR"
    fi
    return "$rc"
}
trap cleanup EXIT

stage_image() {
    local src_img="$1"
    local dst_dir="$2"
    local src_dir src_base src_stem
    src_dir="$(cd "$(dirname "$src_img")" && pwd)"
    src_base="$(basename "$src_img")"
    src_stem="${src_base%.image}"
    mkdir -p "$dst_dir"
    cp "$src_dir/$src_base" "$dst_dir/$src_base"
    if [[ -f "$src_dir/$src_stem.changes" ]]; then
        cp "$src_dir/$src_stem.changes" "$dst_dir/$src_stem.changes"
    fi
    shopt -s nullglob
    for src_file in "$src_dir"/*.sources; do
        ln -sf "$src_file" "$dst_dir/$(basename "$src_file")"
    done
    shopt -u nullglob
    echo "$dst_dir/$src_base"
}

TRAIN_ST="
0 tinyBenchmarks.
80 timesRepeat: [
  OpalCompiler new source: 'foo: x | y | y := x + 1. ^ y * 2'; compile.
  OpalCompiler new source: 'bar: arr | s | s := 0. 1 to: arr size do: [:i | s := s + (arr at: i)]. ^ s'; compile.
].
[ | flags count |
  15 timesRepeat: [
    flags := Array new: 8190 withAll: true.
    count := 0.
    1 to: 8190 do: [:i |
      (flags at: i) ifTrue: [
        | prime k |
        prime := i + i + 1.
        k := i + prime.
        [ k <= 8190 ] whileTrue: [ flags at: k put: false. k := k + prime ].
        count := count + 1 ] ] ] ] value.
[ | a | a := (1 to: 10000) asArray. 80 timesRepeat: [ a collect: [:x | x + 1] ] ] value.
[ | a | a := (1 to: 100000) asArray.
  8 timesRepeat: [ a inject: 0 into: [:s :x | s + x] ].
  4 timesRepeat: [ a inject: 0 into: [:s :x | s - x] ].
  4 timesRepeat: [ (1 to: 15) asArray inject: 1 into: [:s :x | s * x] ] ] value.
[ | s | s := 0. 1 to: 500000 do: [:i | s := s + i] ] value.
[ | d s | d := Dictionary new. 1 to: 500 do: [:i | d at: i put: i * 2].
  200 timesRepeat: [ s := 0. d keysAndValuesDo: [:k :v | s := s + v] ] ] value.
[ | p q r | p := 1@2. q := 3@4. 300000 timesRepeat: [ r := p + q ] ] value.
[ | oc | 800 timesRepeat: [
  oc := OrderedCollection new.
  1 to: 100 do: [:i | oc addLast: i].
  oc do: [:e | e + 1] ] ] value.
[ | ws rs | 1500 timesRepeat: [
  ws := WriteStream on: (String new: 100).
  1 to: 50 do: [:i | ws nextPut: \$a].
  rs := ReadStream on: ws contents.
  [ rs atEnd ] whileFalse: [ rs next ] ] ] value.
[ | s1 s2 ba1 ba2 |
  s1 := String new: 2048 withAll: \$a.
  s2 := String new: 2048 withAll: \$a.
  2000 timesRepeat: [ s1 = s2. s1 sameAs: s2. s1 indexOf: \$z startingAt: 1 ].
  ba1 := ByteArray new: 2048 withAll: 42.
  ba2 := ByteArray new: 2048 withAll: 0.
  2000 timesRepeat: [ ba2 replaceFrom: 1 to: 2048 with: ba1 startingAt: 1 ] ] value.
'bolt-train-ok'
"

echo "=== [1/4] Instrumenting libPharoVMCore.so with llvm-bolt --instrument ==="
if ! "$BOLT_BIN" "$ORIG_BACKUP" \
    -o "$INSTR_LIB" \
    --instrument \
    --runtime-instrumentation-lib="$BOLT_RT_INSTR" \
    --instrumentation-file="$FDATA_PREFIX" \
    --instrumentation-file-append-pid \
    --align-functions=16 \
    --align-functions-max-bytes=16 \
    2>&1 | tee "$WORK_DIR/bolt-instrument.log"; then
    skip_or_die "llvm-bolt --instrument failed (see $WORK_DIR/bolt-instrument.log)"
fi

echo "=== [2/4] Training instrumented VM on ${#IMAGES[@]} Pharo image(s) ==="
cp -p "$INSTR_LIB" "$LIB_PATH"
idx=0
for src_img in "${IMAGES[@]}"; do
    idx=$((idx + 1))
    staged_img="$(stage_image "$src_img" "$WORK_DIR/train-$idx")"
    echo "  [$idx/${#IMAGES[@]}] Training on $src_img ..."
    train_out=""
    if ! train_out="$(cd "$(dirname "$staged_img")" && "$VM_BIN" --headless "$staged_img" --no-default-preferences eval "$TRAIN_ST")"; then
        cp -p "$ORIG_BACKUP" "$LIB_PATH"
        skip_or_die "instrumented VM failed during training on $src_img"
    fi
    echo "    -> $train_out"
    if [[ "$train_out" != *"bolt-train-ok"* ]]; then
        cp -p "$ORIG_BACKUP" "$LIB_PATH"
        skip_or_die "training run on $src_img did not print 'bolt-train-ok'"
    fi
done
# Immediately restore original before running BOLT optimizer
cp -p "$ORIG_BACKUP" "$LIB_PATH"

shopt -s nullglob
FDATA_FILES=("${FDATA_PREFIX}"*.fdata)
shopt -u nullglob
if [[ ${#FDATA_FILES[@]} -eq 0 ]]; then
    skip_or_die "no .fdata profile files were produced under $WORK_DIR"
fi
echo "  Collected ${#FDATA_FILES[@]} BOLT profile file(s)"
if [[ ${#FDATA_FILES[@]} -eq 1 ]]; then
    cp "${FDATA_FILES[0]}" "$MERGED_FDATA"
else
    if [[ -z "$MERGE_FDATA" ]]; then
        skip_or_die "multiple .fdata files collected but merge-fdata not found"
    fi
    if ! "$MERGE_FDATA" "${FDATA_FILES[@]}" -o "$MERGED_FDATA"; then
        skip_or_die "merge-fdata failed on ${#FDATA_FILES[@]} profile file(s)"
    fi
fi
if [[ ! -s "$MERGED_FDATA" ]]; then
    skip_or_die "merged BOLT profile is empty: $MERGED_FDATA"
fi

echo "=== [3/4] Optimizing libPharoVMCore.so with llvm-bolt ==="
if ! "$BOLT_BIN" "$ORIG_BACKUP" \
    -o "$OPT_LIB" \
    --data="$MERGED_FDATA" \
    --reorder-blocks=ext-tsp \
    --reorder-functions=cdsort \
    --split-functions \
    --split-all-cold \
    --align-functions=16 \
    --align-functions-max-bytes=16 \
    --icf=safe \
    --dyno-stats \
    2>&1 | tee "$WORK_DIR/bolt-optimize.log"; then
    skip_or_die "llvm-bolt optimization failed (see $WORK_DIR/bolt-optimize.log)"
fi

echo "=== [4/4] Verifying BOLT-optimized VM ==="
cp -p "$OPT_LIB" "$LIB_PATH"

# Zero runtime LLVM/BOLT linkage invariant
LDD_OUT=""
if ! LDD_OUT="$(ldd "$VM_BIN" "$LIB_PATH")"; then
    skip_or_die "ldd failed on BOLT-optimized binary"
fi
if echo "$LDD_OUT" | grep -iE 'libLLVM|libclang|libbolt'; then
    skip_or_die "unexpected runtime LLVM/BOLT linkage in BOLT-optimized binary"
fi

VERIFY_IMG="$(stage_image "${IMAGES[0]}" "$WORK_DIR/verify")"
EVAL_OUT=""
if ! EVAL_OUT="$(cd "$(dirname "$VERIFY_IMG")" && "$VM_BIN" --headless "$VERIFY_IMG" --no-default-preferences eval '3 + 4')"; then
    skip_or_die "post-BOLT smoke eval crashed or exited non-zero"
fi
if [[ "$EVAL_OUT" != "7" ]]; then
    skip_or_die "post-BOLT smoke test failed: expected '7', got '$EVAL_OUT'"
fi

SMOKE_ST="
| a s1 s2 ba1 ba2 p sum |
a := (1 to: 2000) asArray.
sum := a inject: 0 into: [:acc :x | acc + x].
s1 := String new: 512 withAll: \$a.
s2 := String new: 512 withAll: \$a.
ba1 := ByteArray new: 512 withAll: 42.
ba2 := ByteArray new: 512 withAll: 0.
ba2 replaceFrom: 1 to: 512 with: ba1 startingAt: 1.
p := (1@2) + (3@4).
(sum = 2001000
  and: [ (s1 = s2)
  and: [ (s1 indexOf: \$z startingAt: 1) = 0
  and: [ (ba2 at: 512) = 42
  and: [ p = (4@6) ] ] ] ]) ifTrue: [ 'bolt-smoke-ok' ] ifFalse: [ 'bolt-smoke-fail' ]
"
SMOKE_OUT=""
if ! SMOKE_OUT="$(cd "$(dirname "$VERIFY_IMG")" && "$VM_BIN" --headless "$VERIFY_IMG" --no-default-preferences eval "$SMOKE_ST")"; then
    skip_or_die "post-BOLT AOT/JIT/SIMD smoke expression crashed or exited non-zero"
fi
if [[ "$SMOKE_OUT" != *"bolt-smoke-ok"* ]]; then
    skip_or_die "post-BOLT AOT/JIT/SIMD smoke expression failed: $SMOKE_OUT"
fi

BENCH_OUT=""
if ! BENCH_OUT="$(cd "$(dirname "$VERIFY_IMG")" && "$VM_BIN" --headless "$VERIFY_IMG" --no-default-preferences eval '0 tinyBenchmarks')"; then
    skip_or_die "post-BOLT tinyBenchmarks crashed or exited non-zero"
fi
echo "  Post-BOLT 0 tinyBenchmarks: $BENCH_OUT"
if ! echo "$BENCH_OUT" | grep -Eq '[0-9]+ bytecodes/sec; [0-9]+ sends/sec'; then
    skip_or_die "post-BOLT tinyBenchmarks failed: $BENCH_OUT"
fi

ORIG_SIZE="$(stat -c %s "$ORIG_BACKUP")"
OPT_SIZE="$(stat -c %s "$LIB_PATH")"
BOLT_COMMITTED=1
echo "=== BOLT optimization complete ==="
echo "  Original size : $ORIG_SIZE bytes"
echo "  BOLT size     : $OPT_SIZE bytes"
echo "  Zero libLLVM/libclang/libbolt linkage verified"
