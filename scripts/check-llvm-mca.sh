#!/usr/bin/env bash
# check-llvm-mca.sh - Static microarchitectural throughput analysis (llvm-mca)
#                     for Pharo VM's LLVM-IR Pass 1 handlers, Pass 2 stencils,
#                     Pass 3 AOT inner loops, and Stage 3 SIMD kernels.
#
# Zero Python dependency (pure Bash + awk + LLVM tools).
#
# Usage:
#   scripts/check-llvm-mca.sh --build-dir DIR [options]
#   scripts/check-llvm-mca.sh --asm FILE.s [options]
#   scripts/check-llvm-mca.sh --ir FILE.ll|.bc [options]
#   scripts/check-llvm-mca.sh --obj FILE.o [options]
#
# Options:
#   --build-dir DIR    CMake build directory containing llvmir/ artifacts
#                      (analyzes Pass 1, Pass 2 stencils, Pass 3 AOT, and SIMD)
#   --asm FILE         Analyze functions from a compiled .s assembly file
#   --ir FILE          Lower .ll or .bc via llc -filetype=asm and analyze
#   --obj FILE         Disassemble .o object via llvm-objdump and analyze
#   --func REGEX       Function name / ERE filter (may be repeated; defaults to
#                      curated hot Pass 1 / Pass 2 / Pass 3 / SIMD kernels)
#   --max-funcs N      Maximum functions analyzed per input (default: 12)
#   --mcpu CPU         Target microarchitecture for llvm-mca (e.g. skylake,
#                      cascadelake, znver4, neoverse-n2, apple-m2; default: auto)
#   --mtriple TRIPLE   Target triple (default: auto-detected from host)
#   --iterations N     Simulated llvm-mca iterations (default: 100)
#   --min-ipc FLOAT    Optional gate: exit non-zero if mean IPC < FLOAT
#   --detail           Print full llvm-mca bottleneck/resource output per function
#   --mca PATH         Explicit llvm-mca binary (auto-discovered if omitted)
#   --llc PATH         Explicit llc binary (auto-discovered if omitted)
#   --objdump PATH     Explicit llvm-objdump binary (auto-discovered if omitted)
#   -h, --help         Show this help message
set -euo pipefail

BUILD_DIR=""
ASM_FILES=()
IR_FILES=()
OBJ_FILES=()
FUNC_FILTERS=()
MAX_FUNCS=12
MCPU=""
MTRIPLE=""
ITERATIONS=100
MIN_IPC=""
DETAIL=0
MCA_BIN=""
LLC_BIN=""
OBJDUMP_BIN=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir)  BUILD_DIR="$2"; shift 2 ;;
        --asm)        ASM_FILES+=("$2"); shift 2 ;;
        --ir)         IR_FILES+=("$2"); shift 2 ;;
        --obj)        OBJ_FILES+=("$2"); shift 2 ;;
        --func)       FUNC_FILTERS+=("$2"); shift 2 ;;
        --max-funcs)  MAX_FUNCS="$2"; shift 2 ;;
        --mcpu)       MCPU="$2"; shift 2 ;;
        --mtriple)    MTRIPLE="$2"; shift 2 ;;
        --iterations) ITERATIONS="$2"; shift 2 ;;
        --min-ipc)    MIN_IPC="$2"; shift 2 ;;
        --detail)     DETAIL=1; shift ;;
        --mca)        MCA_BIN="$2"; shift 2 ;;
        --llc)        LLC_BIN="$2"; shift 2 ;;
        --objdump)    OBJDUMP_BIN="$2"; shift 2 ;;
        -h|--help)
            sed -n '2,33p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "ERROR: unknown option: $1" >&2
            exit 2
            ;;
    esac
done

discover_llvm_tool() {
    local tool="$1"
    local explicit="$2"
    if [[ -n "$explicit" ]]; then
        echo "$explicit"
        return 0
    fi
    local clang_bin clang_dir cand
    clang_bin="$(command -v clang || true)"
    if [[ -n "$clang_bin" ]]; then
        clang_dir="$(dirname "$(readlink -f "$clang_bin" 2>/dev/null || echo "$clang_bin")")"
        if [[ -x "$clang_dir/$tool" ]]; then
            echo "$clang_dir/$tool"
            return 0
        fi
    fi
    cand="$(command -v "$tool" || true)"
    if [[ -n "$cand" ]]; then
        echo "$cand"
        return 0
    fi
    shopt -s nullglob
    for cand in "$HOME"/.local/opt/llvm*/bin/"$tool" /opt/homebrew/opt/llvm/bin/"$tool" /usr/lib/llvm-*/bin/"$tool"; do
        if [[ -x "$cand" ]]; then
            shopt -u nullglob
            echo "$cand"
            return 0
        fi
    done
    shopt -u nullglob
    echo ""
}

MCA_BIN="$(discover_llvm_tool llvm-mca "$MCA_BIN")"
if [[ -z "$MCA_BIN" || ! -x "$MCA_BIN" ]]; then
    echo "ERROR: llvm-mca not found (pass --mca PATH or add LLVM bin dir to PATH)" >&2
    exit 1
fi
MCA_DIR="$(dirname "$(readlink -f "$MCA_BIN" 2>/dev/null || echo "$MCA_BIN")")"
if [[ -z "$LLC_BIN" && -x "$MCA_DIR/llc" ]]; then
    LLC_BIN="$MCA_DIR/llc"
else
    LLC_BIN="$(discover_llvm_tool llc "$LLC_BIN")"
fi
if [[ -z "$OBJDUMP_BIN" && -x "$MCA_DIR/llvm-objdump" ]]; then
    OBJDUMP_BIN="$MCA_DIR/llvm-objdump"
else
    OBJDUMP_BIN="$(discover_llvm_tool llvm-objdump "$OBJDUMP_BIN")"
fi

HOST_ARCH="$(uname -m)"
HOST_OS="$(uname -s)"
if [[ -z "$MTRIPLE" ]]; then
    case "${HOST_OS}:${HOST_ARCH}" in
        Linux:x86_64)        MTRIPLE="x86_64-unknown-linux-gnu" ;;
        Linux:aarch64)       MTRIPLE="aarch64-unknown-linux-gnu" ;;
        Darwin:arm64|Darwin:aarch64) MTRIPLE="arm64-apple-macos11.0" ;;
        Darwin:x86_64)       MTRIPLE="x86_64-apple-macos11.0" ;;
        *)                   MTRIPLE="${HOST_ARCH}-unknown-linux-gnu" ;;
    esac
fi

if [[ -z "$MCPU" ]]; then
    case "$MTRIPLE" in
        x86_64*)  MCPU="skylake" ;;
        aarch64*|arm64*) MCPU="neoverse-n1" ;;
        *)        MCPU="generic" ;;
    esac
fi

if [[ -n "$BUILD_DIR" ]]; then
    LLVMIR_DIR="$BUILD_DIR/llvmir"
    if [[ ! -d "$LLVMIR_DIR" ]]; then
        echo "ERROR: llvmir directory not found under --build-dir: $LLVMIR_DIR" >&2
        exit 1
    fi
    shopt -s nullglob
    for cand in \
        "$LLVMIR_DIR/interp_pass1.bc" \
        "$LLVMIR_DIR/interp_pass1.ll" \
        "$LLVMIR_DIR"/aot_pass3_*.bc \
        "$LLVMIR_DIR"/aot_pass3_*.ll \
        "$LLVMIR_DIR"/simd_prims_*.ll; do
        # Prefer .bc over .ll when both exist for the same stem
        if [[ "$cand" == *.ll && -f "${cand%.ll}.bc" ]]; then
            continue
        fi
        if [[ -f "$cand" ]]; then
            IR_FILES+=("$cand")
        fi
    done
    for cand in "$LLVMIR_DIR"/stencils_*.o; do
        if [[ -f "$cand" ]]; then
            OBJ_FILES+=("$cand")
        fi
    done
    shopt -u nullglob
fi

if [[ ${#ASM_FILES[@]} -eq 0 && ${#IR_FILES[@]} -eq 0 && ${#OBJ_FILES[@]} -eq 0 ]]; then
    echo "ERROR: provide at least one of --build-dir, --asm, --ir, or --obj" >&2
    exit 2
fi

if [[ ${#FUNC_FILTERS[@]} -eq 0 ]]; then
    FUNC_REGEX='^(vm_h_[0-9]+_bc_(send_add|send_sub|send_lt|push_ivar|push_temp)_s[01]|bc_(send_add|send_sub|send_lt|send_at|push_temp)|stencil_(send_pic_0|return_top_na0|fused_lt_jfalse)|llvmir_simd_(f32_add_array|index_of_byte|bytes_equal|copy_bytes_fwd)|llvmir_aot_fn_m00[0-3]_)'
else
    FUNC_REGEX="$(IFS='|'; echo "${FUNC_FILTERS[*]}")"
fi

WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/pharo-mca.XXXXXX")"
trap 'rm -rf "$WORK_DIR"' EXIT

TOTAL_ANALYZED=0
TOTAL_IPC_SUM="0"
TOTAL_UOPS_SUM="0"
FAILED_FUNCS=0

analyze_asm_file() {
    local label="$1"
    local asm_file="$2"
    local funcs func body_file mca_out instrs cycles uops_cyc ipc rthr bottleneck

    mapfile -t funcs < <(
        awk -v pat="$FUNC_REGEX" '
            /^[A-Za-z_][A-Za-z0-9_.$]*:[[:space:]]*(#.*)?$/ {
                name = $1
                sub(/:$/, "", name)
                if (name !~ /^\./ && name ~ pat) {
                    print name
                }
            }
        ' "$asm_file" | head -n "$MAX_FUNCS"
    )

    if [[ ${#funcs[@]} -eq 0 ]]; then
        # Fallback: first MAX_FUNCS non-local symbols when explicit --asm/--ir/--obj passed
        if [[ -z "$BUILD_DIR" ]]; then
            mapfile -t funcs < <(
                awk '
                    /^[A-Za-z_][A-Za-z0-9_.$]*:[[:space:]]*(#.*)?$/ {
                        name = $1
                        sub(/:$/, "", name)
                        if (name !~ /^\./) print name
                    }
                ' "$asm_file" | head -n "$MAX_FUNCS"
            )
        fi
    fi

    if [[ ${#funcs[@]} -eq 0 ]]; then
        return 0
    fi

    for func in "${funcs[@]}"; do
        body_file="$WORK_DIR/func.s"
        awk -v target="$func" '
            $0 ~ ("^" target ":([[:space:]]|$)") { in_fn = 1; next }
            in_fn && /^\.Lfunc_end/ { exit }
            in_fn && /^[A-Za-z_][A-Za-z0-9_.$]*:[[:space:]]*(#.*)?$/ { exit }
            in_fn {
                line = $0
                sub(/[[:space:]]*(#|\/\/).*$/, "", line)
                if (line ~ /^[[:space:]]*$/) next
                if (line ~ /^[[:space:]]*\./) next
                if (line ~ /^[[:space:]]*\.L[A-Za-z0-9_.$]*:/) next
                print line
            }
        ' "$asm_file" > "$body_file"

        if [[ ! -s "$body_file" ]]; then
            continue
        fi

        if ! mca_out="$("$MCA_BIN" -mtriple="$MTRIPLE" -mcpu="$MCPU" -iterations="$ITERATIONS" -bottleneck-analysis "$body_file" 2>/dev/null)"; then
            FAILED_FUNCS=$((FAILED_FUNCS + 1))
            printf "%-18s %-34s %7s %10s %8s %6s %9s  %s\n" \
                "$label" "${func:0:34}" "-" "-" "-" "-" "-" "mca-parse-skip"
            continue
        fi

        instrs="$(awk '/^Instructions:/ { print $2; exit }' <<< "$mca_out")"
        cycles="$(awk '/^Total Cycles:/ { print $3; exit }' <<< "$mca_out")"
        uops_cyc="$(awk '/^uOps Per Cycle:/ { print $4; exit }' <<< "$mca_out")"
        ipc="$(awk '/^IPC:/ { print $2; exit }' <<< "$mca_out")"
        rthr="$(awk '/^Block RThroughput:/ { print $3; exit }' <<< "$mca_out")"
        bottleneck="$(awk '
            /No resource or data dependency bottlenecks discovered/ { print "none"; exit }
            /Cycles with backend pressure increase/ {
                if (match($0, /\[[[:space:]]*[0-9.]+%[[:space:]]*\]/)) {
                    bp = substr($0, RSTART + 1, RLENGTH - 2)
                    gsub(/[[:space:]]+/, "", bp)
                }
            }
            /Resource Pressure[[:space:]]*\[/ {
                if (match($0, /\[[[:space:]]*[0-9.]+%[[:space:]]*\]/)) {
                    rp = substr($0, RSTART + 1, RLENGTH - 2)
                    gsub(/[[:space:]]+/, "", rp)
                }
            }
            /Data Dependencies:[[:space:]]*\[/ {
                if (match($0, /\[[[:space:]]*[0-9.]+%[[:space:]]*\]/)) {
                    dp = substr($0, RSTART + 1, RLENGTH - 2)
                    gsub(/[[:space:]]+/, "", dp)
                }
            }
            END {
                if (bp != "") {
                    out = "BE=" bp
                    if (rp != "") out = out " Res=" rp
                    if (dp != "") out = out " Dep=" dp
                    print out
                }
            }
        ' <<< "$mca_out")"
        [[ -z "$bottleneck" ]] && bottleneck="ok"

        if [[ -n "$ipc" ]]; then
            TOTAL_ANALYZED=$((TOTAL_ANALYZED + 1))
            TOTAL_IPC_SUM="$(awk -v a="$TOTAL_IPC_SUM" -v b="$ipc" 'BEGIN { printf "%.6f", a + b }')"
            TOTAL_UOPS_SUM="$(awk -v a="$TOTAL_UOPS_SUM" -v b="${uops_cyc:-0}" 'BEGIN { printf "%.6f", a + b }')"
            printf "%-18s %-34s %7s %10s %8s %6s %9s  %s\n" \
                "$label" "${func:0:34}" "${instrs:-?}" "${cycles:-?}" "${uops_cyc:-?}" "$ipc" "${rthr:-?}" "$bottleneck"
            if [[ "$DETAIL" -eq 1 ]]; then
                echo "--- llvm-mca detail: $func ($label) ---"
                echo "$mca_out" | head -n 40
            fi
        fi
    done
}

disassemble_obj_to_asm() {
    local obj_file="$1"
    local out_asm="$2"
    if [[ -z "$OBJDUMP_BIN" || ! -x "$OBJDUMP_BIN" ]]; then
        echo "ERROR: llvm-objdump not found (required for --obj $obj_file)" >&2
        exit 1
    fi
    "$OBJDUMP_BIN" -d --no-show-raw-insn --no-leading-addr "$obj_file" | awk '
        /^[0-9a-fA-F]*[[:space:]]*<[^>]+>:/ {
            line = $0
            sub(/^[^<]*</, "", line)
            sub(/>:.*$/, "", line)
            print line ":"
            next
        }
        /^[[:space:]]+/ {
            line = $0
            sub(/[[:space:]]*<[^>]*>[[:space:]]*$/, "", line)
            sub(/[[:space:]]*(#|\/\/).*$/, "", line)
            # Strip trailing hex target annotations on branches if symbolic
            if (line !~ /^[[:space:]]*$/ && line !~ /^[[:space:]]*\.\.\./) {
                print line
            }
        }
    ' > "$out_asm"
}

echo "=== llvm-mca Static Throughput Analysis ==="
echo "  llvm-mca   : $MCA_BIN"
echo "  triple/cpu : $MTRIPLE / $MCPU (iterations=$ITERATIONS)"
echo ""
printf "%-18s %-34s %7s %10s %8s %6s %9s  %s\n" \
    "Source" "Function" "Instrs" "Cycles" "uOps/Cyc" "IPC" "RThr" "Bottleneck"
printf "%-18s %-34s %7s %10s %8s %6s %9s  %s\n" \
    "------------------" "----------------------------------" "-------" "----------" "--------" "------" "---------" "--------------------------"

for f in "${ASM_FILES[@]}"; do
    [[ -f "$f" ]] || { echo "ERROR: assembly file not found: $f" >&2; exit 1; }
    analyze_asm_file "$(basename "$f")" "$f"
done

idx=0
for f in "${IR_FILES[@]}"; do
    [[ -f "$f" ]] || { echo "ERROR: IR file not found: $f" >&2; exit 1; }
    if [[ -z "$LLC_BIN" || ! -x "$LLC_BIN" ]]; then
        echo "ERROR: llc not found (required for --ir $f)" >&2
        exit 1
    fi
    idx=$((idx + 1))
    out_s="$WORK_DIR/ir_${idx}.s"
    "$LLC_BIN" -mtriple="$MTRIPLE" -O3 -relocation-model=pic -filetype=asm "$f" -o "$out_s"
    analyze_asm_file "$(basename "$f")" "$out_s"
done

for f in "${OBJ_FILES[@]}"; do
    [[ -f "$f" ]] || { echo "ERROR: object file not found: $f" >&2; exit 1; }
    idx=$((idx + 1))
    out_s="$WORK_DIR/obj_${idx}.s"
    disassemble_obj_to_asm "$f" "$out_s"
    analyze_asm_file "$(basename "$f")" "$out_s"
done

echo ""
if [[ "$TOTAL_ANALYZED" -eq 0 ]]; then
    echo "ERROR: no matching functions were analyzed (adjust --func or input files)" >&2
    exit 1
fi

MEAN_IPC="$(awk -v s="$TOTAL_IPC_SUM" -v n="$TOTAL_ANALYZED" 'BEGIN { printf "%.2f", s / n }')"
MEAN_UOPS="$(awk -v s="$TOTAL_UOPS_SUM" -v n="$TOTAL_ANALYZED" 'BEGIN { printf "%.2f", s / n }')"
echo "Summary: analyzed=$TOTAL_ANALYZED skipped=$FAILED_FUNCS mean_IPC=$MEAN_IPC mean_uOps/cycle=$MEAN_UOPS (mcpu=$MCPU)"

if [[ -n "$MIN_IPC" ]]; then
    if awk -v cur="$MEAN_IPC" -v min="$MIN_IPC" 'BEGIN { exit !(cur + 0 < min + 0) }'; then
        echo "FAIL: mean IPC $MEAN_IPC < --min-ipc $MIN_IPC" >&2
        exit 1
    fi
    echo "PASS: mean IPC $MEAN_IPC >= --min-ipc $MIN_IPC"
fi
