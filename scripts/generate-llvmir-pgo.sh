#!/usr/bin/env bash
# generate-llvmir-pgo.sh - Reproducible build-time PGO profile generator for
#                          Pharo VM's native LLVM-IR Pass 1 & Pass 3 AOT objects.
#
# Trains an instrumented LLVM_IR_PGO_GEN=ON StackVM on Pharo core workloads
# (Pharo 13, 14, and/or 15 images: tinyBenchmarks, OpalCompiler, Collections,
# Point, OrderedCollection, and ReadStream/WriteStream) and merges the raw
# profiles via `llvm-profdata merge` into a single `.profdata` file for use
# with `-DLLVM_IR_PGO_USE=<profdata>`.
#
# Usage:
#   scripts/generate-llvmir-pgo.sh [options]
#
# Options:
#   --build-dir DIR       Instrumented build dir (default: build/stack-llvm-pgo-gen)
#   --out FILE            Output .profdata path (default: build/llvmir-pgo/pharo-core.profdata)
#   --with-aot            Also instrument & train Pass 3 AOT (default: ON)
#   --no-aot              Train Pass 1 interpreter only
#   --with-jit            Also enable Pass 2 JIT in the instrumented build (default: OFF)
#   --aot-profile FILE    Pass 3 AOT profile JSON (passed to -DLLVM_IR_AOT_PROFILE)
#   --vm PATH             Host Pharo VM executable for build-time llvm.st lowering
#                         (passed to -DLLVMIR_PHARO_VM)
#   --vmmaker-image PATH  Host VMMaker/Pharo .image for build-time llvm.st lowering
#                         (passed to -DLLVMIR_PHARO_IMAGE)
#   --image PATH          Add a Pharo .image to train on (may be passed multiple times;
#                         always staged into a temporary copy before execution;
#                         defaults to available Pharo 13/14/15 images under build-wasm/)
#   --gen-src-dir DIR     Directory holding generated/64/vm/src/interp.c (auto-detected if omitted)
#   --jobs N              Parallel build jobs (default: nproc)
#   --allow-skip          Exit 0 without creating --out if llvm-profdata is unavailable
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="$ROOT_DIR/build/stack-llvm-pgo-gen"
OUT_PROFDATA="$ROOT_DIR/build/llvmir-pgo/pharo-core.profdata"
GEN_SRC_ROOT=""
AOT_PROFILE=""
VMMAKER_VM=""
VMMAKER_IMAGE=""
WITH_AOT=ON
WITH_JIT=OFF
ALLOW_SKIP=0
JOBS="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)"
IMAGES=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir)     BUILD_DIR="$2"; shift 2 ;;
        --out)           OUT_PROFDATA="$2"; shift 2 ;;
        --gen-src-dir)   GEN_SRC_ROOT="$2"; shift 2 ;;
        --aot-profile)   AOT_PROFILE="$2"; shift 2 ;;
        --vm)            VMMAKER_VM="$2"; shift 2 ;;
        --vmmaker-image) VMMAKER_IMAGE="$2"; shift 2 ;;
        --with-aot)      WITH_AOT=ON; shift ;;
        --no-aot)        WITH_AOT=OFF; shift ;;
        --with-jit)      WITH_JIT=ON; shift ;;
        --image)         IMAGES+=("$2"); shift 2 ;;
        --jobs)          JOBS="$2"; shift 2 ;;
        --allow-skip)    ALLOW_SKIP=1; shift ;;
        -h|--help)
            sed -n '2,32p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            exit 2
            ;;
    esac
done

if [[ -z "$OUT_PROFDATA" || "$OUT_PROFDATA" == "/" ]]; then
    echo "ERROR: invalid --out path '$OUT_PROFDATA'" >&2
    exit 2
fi

if [[ ${#IMAGES[@]} -eq 0 ]]; then
    shopt -s nullglob
    p14_imgs=("$ROOT_DIR"/build-wasm/images/p14/Pharo14*.image)
    shopt -u nullglob
    for cand in \
        "$ROOT_DIR/build-wasm/image/stock-p13/Pharo.image" \
        "${p14_imgs[0]:-}" \
        "$ROOT_DIR/build-wasm/image/stock-p15/Pharo.image"; do
        if [[ -n "$cand" && -f "$cand" ]]; then
            IMAGES+=("$cand")
        fi
    done
fi

if [[ ${#IMAGES[@]} -eq 0 ]]; then
    echo "ERROR: no Pharo image found; pass --image <path/to/Pharo.image>" >&2
    exit 1
fi

CLANG_BIN="$(command -v clang || true)"
if [[ -z "$CLANG_BIN" ]]; then
    echo "ERROR: upstream clang must be on PATH" >&2
    exit 1
fi
CLANG_REAL="$(readlink -f "$CLANG_BIN" 2>/dev/null || echo "$CLANG_BIN")"
LLVM_BIN_DIR="$(dirname "$CLANG_REAL")"
CXX_BIN="$LLVM_BIN_DIR/clang++"
if [[ ! -x "$CXX_BIN" ]]; then
    CXX_BIN="$(command -v clang++ || true)"
fi
if [[ -x "$LLVM_BIN_DIR/llvm-profdata" ]]; then
    PROFDATA_BIN="$LLVM_BIN_DIR/llvm-profdata"
else
    PROFDATA_BIN="$(command -v llvm-profdata || true)"
fi
if [[ -z "$PROFDATA_BIN" ]]; then
    if [[ "$ALLOW_SKIP" -eq 1 ]]; then
        echo "generate-llvmir-pgo.sh: SKIP (llvm-profdata not found alongside $CLANG_BIN or on PATH)" >&2
        exit 0
    fi
    echo "ERROR: llvm-profdata not found alongside $CLANG_BIN or on PATH" >&2
    exit 1
fi

if [[ -z "$GEN_SRC_ROOT" ]]; then
    for cand in \
        "$ROOT_DIR/build-wasm/host" \
        "$ROOT_DIR/build/stack-llvm-aot" \
        "$ROOT_DIR/build"; do
        if [[ -f "$cand/generated/64/vm/src/interp.c" ]]; then
            GEN_SRC_ROOT="$cand"
            break
        fi
    done
fi
if [[ -z "$GEN_SRC_ROOT" || ! -f "$GEN_SRC_ROOT/generated/64/vm/src/interp.c" ]]; then
    echo "ERROR: generated StackVM interp.c not found (pass --gen-src-dir <dir>)" >&2
    exit 1
fi

OUT_DIR="$(cd "$(dirname "$OUT_PROFDATA")" 2>/dev/null && pwd || dirname "$OUT_PROFDATA")"
if [[ -z "$OUT_DIR" || "$OUT_DIR" == "/" || "$OUT_DIR" == "$ROOT_DIR" ]]; then
    echo "ERROR: refusing unsafe --out directory '$OUT_DIR'" >&2
    exit 2
fi
RAW_DIR="$OUT_DIR/profraw"
rm -rf "$RAW_DIR"
mkdir -p "$RAW_DIR" "$BUILD_DIR"

# Reuse existing deps/downloads cache via symlink when available so configure/build stays fast
for cache_sub in downloads deps; do
    if [[ ! -e "$BUILD_DIR/$cache_sub" && -d "$ROOT_DIR/build/stack-llvm-aot/$cache_sub" ]]; then
        ln -s "$ROOT_DIR/build/stack-llvm-aot/$cache_sub" "$BUILD_DIR/$cache_sub"
    fi
done

CMAKE_EXTRA_ARGS=()
if [[ -n "$CXX_BIN" && -x "$CXX_BIN" ]]; then
    CMAKE_EXTRA_ARGS+=(-DCMAKE_CXX_COMPILER="$CXX_BIN")
fi
if [[ -n "$AOT_PROFILE" ]]; then
    if [[ ! -f "$AOT_PROFILE" ]]; then
        echo "ERROR: --aot-profile not found: $AOT_PROFILE" >&2
        exit 1
    fi
    CMAKE_EXTRA_ARGS+=(-DLLVM_IR_AOT_PROFILE="$AOT_PROFILE")
fi
if [[ -n "$VMMAKER_VM" ]]; then
    if [[ ! -x "$VMMAKER_VM" ]]; then
        echo "ERROR: --vm not found or not executable: $VMMAKER_VM" >&2
        exit 1
    fi
    CMAKE_EXTRA_ARGS+=(-DLLVMIR_PHARO_VM="$VMMAKER_VM")
fi
if [[ -n "$VMMAKER_IMAGE" ]]; then
    if [[ ! -f "$VMMAKER_IMAGE" ]]; then
        echo "ERROR: --vmmaker-image not found: $VMMAKER_IMAGE" >&2
        exit 1
    fi
    CMAKE_EXTRA_ARGS+=(-DLLVMIR_PHARO_IMAGE="$VMMAKER_IMAGE")
fi

echo "=== [1/3] Configuring & building LLVM_IR_PGO_GEN=ON VM ($BUILD_DIR) ==="
cmake -S "$ROOT_DIR" -B "$BUILD_DIR" \
    -DCMAKE_C_COMPILER="$CLANG_BIN" \
    -DCMAKE_BUILD_TYPE=Release \
    -DFLAVOUR=StackVM \
    -DGENERATE_SOURCES=OFF \
    -DGENERATED_SOURCE_DIR="$GEN_SRC_ROOT" \
    -DBUILD_WITH_GRAPHVIZ=OFF \
    -DBUILD_BUNDLE=OFF \
    -DFEATURE_LIB_CAIRO=OFF \
    -DFEATURE_LIB_SDL2=OFF \
    -DFEATURE_LIB_SDL3=OFF \
    -DFEATURE_LIB_GIT2=OFF \
    -DFEATURE_LIB_FREETYPE2=OFF \
    -DFEATURE_LIB_ARCHIVE=OFF \
    -DFEATURE_PLUGIN_SSL=OFF \
    -DFEATURE_PLUGIN_UUID=OFF \
    -DFEATURE_PLUGIN_BMPREADWRITER=OFF \
    -DFEATURE_PLUGIN_MATRIX2X3=OFF \
    -DFEATURE_PLUGIN_MD5=OFF \
    -DFEATURE_PLUGIN_GHOSTTY=OFF \
    -DLLVM_IR_INTERP=ON \
    -DLLVM_IR_JIT="$WITH_JIT" \
    -DLLVM_IR_AOT="$WITH_AOT" \
    -DLLVM_IR_PGO_GEN=ON \
    -DLLVM_IR_PGO_USE="" \
    "${CMAKE_EXTRA_ARGS[@]}"

cmake --build "$BUILD_DIR" --target pharo -j"$JOBS"

VM_BIN="$BUILD_DIR/build/vm/pharo"
if [[ ! -x "$VM_BIN" ]]; then
    echo "ERROR: instrumented VM binary not found at $VM_BIN" >&2
    exit 1
fi

TRAIN_ST="
0 tinyBenchmarks.
100 timesRepeat: [
  OpalCompiler new source: 'foo: x | y | y := x + 1. ^ y * 2'; compile.
  OpalCompiler new source: 'bar: arr | s | s := 0. 1 to: arr size do: [:i | s := s + (arr at: i)]. ^ s'; compile.
].
[ | flags count |
  20 timesRepeat: [
    flags := Array new: 8190 withAll: true.
    count := 0.
    1 to: 8190 do: [:i |
      (flags at: i) ifTrue: [
        | prime k |
        prime := i + i + 1.
        k := i + prime.
        [ k <= 8190 ] whileTrue: [ flags at: k put: false. k := k + prime ].
        count := count + 1 ] ] ] ] value.
[ | a | a := (1 to: 10000) asArray. 100 timesRepeat: [ a collect: [:x | x + 1] ] ] value.
[ | a | a := (1 to: 100000) asArray.
  10 timesRepeat: [ a inject: 0 into: [:s :x | s + x] ].
  5 timesRepeat: [ a inject: 0 into: [:s :x | s - x] ].
  5 timesRepeat: [ (1 to: 15) asArray inject: 1 into: [:s :x | s * x] ] ] value.
[ | s | s := 0. 1 to: 1000000 do: [:i | s := s + i] ] value.
[ | d s | d := Dictionary new. 1 to: 500 do: [:i | d at: i put: i * 2].
  300 timesRepeat: [ s := 0. d keysAndValuesDo: [:k :v | s := s + v] ] ] value.
[ | p q r | p := 1@2. q := 3@4. 500000 timesRepeat: [ r := p + q ] ] value.
[ | oc | 1000 timesRepeat: [
  oc := OrderedCollection new.
  1 to: 100 do: [:i | oc addLast: i].
  oc do: [:e | e + 1] ] ] value.
[ | ws rs | 2000 timesRepeat: [
  ws := WriteStream on: (String new: 100).
  1 to: 50 do: [:i | ws nextPut: \$a].
  rs := ReadStream on: ws contents.
  [ rs atEnd ] whileFalse: [ rs next ] ] ] value.
'pgo-train-ok'
"

STAGE_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/pharo-pgo-stage.XXXXXX")"
trap 'rm -rf "$STAGE_ROOT"' EXIT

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

echo "=== [2/3] Training on ${#IMAGES[@]} Pharo image(s) ==="
idx=0
for img in "${IMAGES[@]}"; do
    idx=$((idx + 1))
    staged_img="$(stage_image "$img" "$STAGE_ROOT/img-$idx")"
    echo "  [$idx/${#IMAGES[@]}] Training on $img ..."
    train_out="$(cd "$(dirname "$staged_img")" && \
        LLVM_PROFILE_FILE="$RAW_DIR/pharo-${idx}-%p-%m.profraw" \
        "$VM_BIN" --headless "$staged_img" --no-default-preferences eval "$TRAIN_ST")"
    echo "    -> $train_out"
    if [[ "$train_out" != *"pgo-train-ok"* ]]; then
        echo "ERROR: PGO training on $img did not print 'pgo-train-ok'" >&2
        exit 1
    fi
done

shopt -s nullglob
RAW_FILES=("$RAW_DIR"/*.profraw)
shopt -u nullglob
if [[ ${#RAW_FILES[@]} -eq 0 ]]; then
    echo "ERROR: no .profraw files written to $RAW_DIR" >&2
    exit 1
fi

echo "=== [3/3] Merging ${#RAW_FILES[@]} raw profile(s) -> $OUT_PROFDATA ==="
"$PROFDATA_BIN" merge -output="$OUT_PROFDATA" "${RAW_FILES[@]}"
HOST_ARCH="$(uname -m)"
if [[ "$HOST_ARCH" == "arm64" ]]; then HOST_ARCH="aarch64"; fi
cat > "${OUT_PROFDATA}.meta" <<EOF
ARCH=${HOST_ARCH}
JIT=${WITH_JIT}
AOT=${WITH_AOT}
IMAGES=${#IMAGES[@]}
EOF
"$PROFDATA_BIN" show --topn=10 "$OUT_PROFDATA"
echo ""
echo "Done! Build a PGO-optimized native LLVM-IR VM with:"
echo "  -DLLVM_IR_PGO_USE=$OUT_PROFDATA"
