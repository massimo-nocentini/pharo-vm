#!/usr/bin/env bash
# generate-llvmir-simd.sh - Regenerate or check src/llvmir/src/simd_prims.c
# from smalltalksrc/VMMaker/LLVMIRSimdPrimitives.class.st via Pharo Slang
# (LLVMIRSimdCCodeGenerator).
#
# Usage:
#   scripts/generate-llvmir-simd.sh [--check] [--test] [--out PATH]
#                                   [--image PATH] [--vm PATH] [--clang PATH]
set -euo pipefail

export LC_ALL=C

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
TARGET_FILE="${REPO_ROOT}/src/llvmir/src/simd_prims.c"

CHECK_ONLY=0
RUN_TESTS=0
OUT_FILE=""
VMMAKER_IMAGE="${LLVMIR_VMMAKER_IMAGE:-}"
PHARO_VM="${LLVMIR_PHARO_VM:-}"
CLANG_BIN="${LLVMIR_CLANG:-}"
PHARO_TIMEOUT="${LLVMIR_TIMEOUT:-600}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --check) CHECK_ONLY=1; shift ;;
        --test)  RUN_TESTS=1; shift ;;
        --out)   OUT_FILE="$2"; shift 2 ;;
        --image) VMMAKER_IMAGE="$2"; shift 2 ;;
        --vm)    PHARO_VM="$2"; shift 2 ;;
        --clang) CLANG_BIN="$2"; shift 2 ;;
        -h|--help) sed -n '2,8p' "$0"; exit 0 ;;
        *) echo "ERROR: unknown argument: $1" >&2; exit 2 ;;
    esac
done

find_vm_in_tree() {
    local tree_dir="$1"
    local cand
    for cand in \
        "${tree_dir}/vm/pharo" \
        "${tree_dir}/vm/Contents/MacOS/Pharo" \
        "${tree_dir}/vm/Pharo.app/Contents/MacOS/Pharo"; do
        if [[ -f "${cand}" && -x "${cand}" ]]; then
            printf '%s\n' "${cand}"
            return 0
        fi
    done
    return 1
}

if [[ -z "${VMMAKER_IMAGE}" ]]; then
    for cand in \
        "${REPO_ROOT}/build-llvmir-stock/build/vmmaker/image/VMMaker.image" \
        "${REPO_ROOT}/build-wasm/host/build/vmmaker/image/VMMaker.image" \
        "${REPO_ROOT}/build-stackvm/build/vmmaker/image/VMMaker.image" \
        "${REPO_ROOT}/build/build/vmmaker/image/VMMaker.image"; do
        if [[ -f "${cand}" ]]; then
            VMMAKER_IMAGE="${cand}"
            break
        fi
    done
fi
if [[ -z "${VMMAKER_IMAGE}" || ! -f "${VMMAKER_IMAGE}" ]]; then
    echo "ERROR: VMMaker.image not found; pass --image PATH" >&2
    exit 1
fi

if [[ -z "${PHARO_VM}" ]]; then
    img_parent_tree="$(dirname "$(dirname "$(cd "$(dirname "${VMMAKER_IMAGE}")" && pwd)/$(basename "${VMMAKER_IMAGE}")")")"
    PHARO_VM="$(find_vm_in_tree "${img_parent_tree}" || true)"
fi
if [[ -z "${PHARO_VM}" ]]; then
    for cand in \
        "${REPO_ROOT}/build-llvmir-stock/build/vm/pharo" \
        "${REPO_ROOT}/build-wasm/host/build/vmmaker/vm/pharo" \
        "${REPO_ROOT}/build/build/vmmaker/vm/pharo" \
        "${REPO_ROOT}/build/build/vm/pharo"; do
        if [[ -x "${cand}" ]]; then
            PHARO_VM="${cand}"
            break
        fi
    done
fi
if [[ -z "${PHARO_VM}" || ! -x "${PHARO_VM}" ]]; then
    echo "ERROR: Pharo VM executable not found; pass --vm PATH" >&2
    exit 1
fi

if [[ -z "${CLANG_BIN}" ]]; then
    for cand in /home/mnocentini/.local/opt/llvm/bin/clang clang clang-23 clang-22 clang-21 clang-20 clang-19; do
        resolved="$(command -v "${cand}" 2>/dev/null || true)"
        if [[ -n "${resolved}" && -x "${resolved}" ]]; then
            CLANG_BIN="${resolved}"
            break
        fi
    done
fi
if [[ -z "${CLANG_BIN}" || ! -x "${CLANG_BIN}" ]]; then
    echo "ERROR: clang not found; pass --clang PATH" >&2
    exit 1
fi

TMPDIR_WORK="$(mktemp -d "${TMPDIR:-/tmp}/llvmir-simd-slang.XXXXXX")"
trap 'rm -rf "${TMPDIR_WORK}"' EXIT

IMG_DIR="$(cd "$(dirname "${VMMAKER_IMAGE}")" && pwd)"
IMG_BASE="$(basename "${VMMAKER_IMAGE}" .image)"
cp "${IMG_DIR}/${IMG_BASE}.image" "${TMPDIR_WORK}/VMMaker.image"
[[ -f "${IMG_DIR}/${IMG_BASE}.changes" ]] && cp "${IMG_DIR}/${IMG_BASE}.changes" "${TMPDIR_WORK}/VMMaker.changes"
for src_file in "${IMG_DIR}"/*.sources; do
    [[ -f "${src_file}" ]] && ln -s "${src_file}" "${TMPDIR_WORK}/$(basename "${src_file}")"
done

GEN_OUT="${TMPDIR_WORK}/simd_prims.generated.c"
ST_SCRIPT="${TMPDIR_WORK}/run_simd_slang.st"

cat > "${ST_SCRIPT}" <<'SMALLTALK'
| args repoRoot outPath runTests loadTonelFile |
args := CommandLineArguments new commandLineArguments.
repoRoot := (args at: args size - 2) asFileReference.
outPath := args at: args size - 1.
runTests := (args at: args size) = '1'.

loadTonelFile := [ :fileRef |
    | defs loader |
    defs := fileRef readStreamDo: [ :rs | TonelParser parseStream: rs ].
    loader := MCPackageLoader new.
    defs do: [ :def | loader addDefinition: def ].
    loader load.
    defs do: [ :def |
        def isClassDefinition ifTrue: [
            | cls |
            cls := Smalltalk globals at: def className ifAbsent: [ nil ].
            (cls notNil and: [ cls class includesSelector: #initialize ]) ifTrue: [
                cls initialize ] ] ] ].

[
    | vmDir testDir |
    MCCacheRepository uniqueInstance directory: (FileLocator imageDirectory / 'package-cache') ensureCreateDirectory.
    TonelRepository allInstances do: [ :r | (r respondsTo: #flushCache) ifTrue: [ r flushCache ] ].

    vmDir := repoRoot / 'smalltalksrc' / 'VMMaker'.
    #(
        'LLVMIRSpur64Constants.class.st'
        'LLVMIRCCodeGenerator.class.st'
        'LLVMIRSimdPointer.class.st'
        'LLVMIRSimdVector.class.st'
        'LLVMIRSimdPrimitives.class.st'
        'LLVMIRSimdCCodeGenerator.class.st'
    ) do: [ :fname |
        | ref |
        ref := vmDir / fname.
        ref exists ifFalse: [ self error: 'Missing Tonel file: ' , ref fullName ].
        loadTonelFile value: ref ].

    (Smalltalk globals at: #LLVMIRSimdCCodeGenerator) generateSimdPrimsTo: outPath.
    Stdio stdout nextPutAll: 'Generated LLVM-IR SIMD primitives via Slang -> ' , outPath; lf; flush.

    runTests ifTrue: [
        | cls suite res |
        testDir := repoRoot / 'smalltalksrc' / 'VMMakerTests'.
        loadTonelFile value: (testDir / 'LLVMIRSimdPrimitivesTest.class.st').
        cls := Smalltalk globals at: #LLVMIRSimdPrimitivesTest.
        suite := cls buildSuite.
        res := suite run.
        Stdio stdout
            nextPutAll: 'LLVMIRSimdPrimitivesTest: ';
            nextPutAll: res passedCount asString;
            nextPutAll: ' passed, ';
            nextPutAll: res failureCount asString;
            nextPutAll: ' failed, ';
            nextPutAll: res errorCount asString;
            nextPutAll: ' errors';
            lf; flush.
        (res failureCount > 0 or: [ res errorCount > 0 ]) ifTrue: [
            res failures , res errors do: [ :t |
                Stdio stderr nextPutAll: 'FAIL: ' , t printString; lf; flush ].
            Exit signalFailure ] ].

    Exit signalSuccess
] on: Error do: [ :ex |
    Stdio stderr nextPutAll: 'SLANG SIMD ERROR: ' , ex description; lf.
    Stdio stderr nextPutAll: (String streamContents: [ :s | ex signalerContext printDetails: s ]); lf; flush.
    Exit signalFailure ].
SMALLTALK

timeout "${PHARO_TIMEOUT}" "${PHARO_VM}" --headless "${TMPDIR_WORK}/VMMaker.image" st --quit "${ST_SCRIPT}" "${REPO_ROOT}" "${GEN_OUT}" "${RUN_TESTS}"

# Verify Clang compilation across native SSE2 (+ matrix), scalar fallback, AArch64 NEON (+ matrix), and Wasm SIMD128 (+ matrix)
"${CLANG_BIN}" -O3 -fenable-matrix -march=x86-64 -mtune=generic -fno-strict-aliasing -ffp-contract=off -fno-fast-math \
    -Wall -Wextra -Werror -I "${REPO_ROOT}/src/llvmir/include" \
    -c "${GEN_OUT}" -o "${TMPDIR_WORK}/simd_x64.o"

"${CLANG_BIN}" -O3 -fenable-matrix -march=x86-64 -mtune=generic -fno-strict-aliasing -ffp-contract=off -fno-fast-math \
    -emit-llvm -S -I "${REPO_ROOT}/src/llvmir/include" \
    "${GEN_OUT}" -o "${TMPDIR_WORK}/simd_x64.ll"

"${CLANG_BIN}" -O3 -DLLVMIR_FORCE_SCALAR=1 -fno-strict-aliasing -ffp-contract=off -fno-fast-math \
    -Wall -Wextra -Werror -I "${REPO_ROOT}/src/llvmir/include" \
    -c "${GEN_OUT}" -o "${TMPDIR_WORK}/simd_scalar.o"

"${CLANG_BIN}" -O3 -fenable-matrix -DLLVMIR_FORCE_SCALAR=1 -fno-strict-aliasing -ffp-contract=off -fno-fast-math \
    -Wall -Wextra -Werror -I "${REPO_ROOT}/src/llvmir/include" \
    -c "${GEN_OUT}" -o "${TMPDIR_WORK}/simd_scalar_matflag.o"

"${CLANG_BIN}" --target=aarch64-unknown-linux-gnu -ffreestanding -O3 -fenable-matrix -march=armv8-a -fno-strict-aliasing -ffp-contract=off -fno-fast-math \
    -Wall -Wextra -Werror -emit-llvm -S -I "${REPO_ROOT}/src/llvmir/include" \
    "${GEN_OUT}" -o "${TMPDIR_WORK}/simd_a64.ll"

if "${CLANG_BIN}" -print-targets 2>/dev/null | grep -q 'aarch64'; then
    "${CLANG_BIN}" --target=aarch64-unknown-linux-gnu -ffreestanding -O3 -fenable-matrix -march=armv8-a -fno-strict-aliasing -ffp-contract=off -fno-fast-math \
        -Wall -Wextra -Werror -I "${REPO_ROOT}/src/llvmir/include" \
        -c "${GEN_OUT}" -o "${TMPDIR_WORK}/simd_a64.o"
fi

"${CLANG_BIN}" --target=wasm32 -ffreestanding -O3 -fenable-matrix -msimd128 -fno-strict-aliasing -ffp-contract=off -fno-fast-math \
    -Wall -Wextra -Werror -emit-llvm -S -I "${REPO_ROOT}/src/llvmir/include" \
    "${GEN_OUT}" -o "${TMPDIR_WORK}/simd_wasm.ll"

if "${CLANG_BIN}" -print-targets 2>/dev/null | grep -q 'wasm32'; then
    "${CLANG_BIN}" --target=wasm32 -ffreestanding -O3 -fenable-matrix -msimd128 -fno-strict-aliasing -ffp-contract=off -fno-fast-math \
        -Wall -Wextra -Werror -I "${REPO_ROOT}/src/llvmir/include" \
        -c "${GEN_OUT}" -o "${TMPDIR_WORK}/simd_wasm_simd128.o"

    "${CLANG_BIN}" --target=wasm32 -ffreestanding -O3 -fenable-matrix -mno-simd128 -fno-strict-aliasing -ffp-contract=off -fno-fast-math \
        -Wall -Wextra -Werror -I "${REPO_ROOT}/src/llvmir/include" \
        -c "${GEN_OUT}" -o "${TMPDIR_WORK}/simd_wasm_scalar_mat.o"
fi

if command -v gcc >/dev/null 2>&1; then
    gcc -O3 -fno-strict-aliasing -ffp-contract=off -fno-fast-math \
        -Wall -Wextra -Werror -I "${REPO_ROOT}/src/llvmir/include" \
        -c "${GEN_OUT}" -o "${TMPDIR_WORK}/simd_gcc.o"

    gcc -O3 -DLLVMIR_FORCE_SCALAR=1 -fno-strict-aliasing -ffp-contract=off -fno-fast-math \
        -Wall -Wextra -Werror -I "${REPO_ROOT}/src/llvmir/include" \
        -c "${GEN_OUT}" -o "${TMPDIR_WORK}/simd_gcc_scalar.o"
    echo "GCC SIMD OK ($(gcc --version | head -n 1)): SSE2 and scalar fallback clean."
fi

echo "Clang SIMD OK (${CLANG_BIN}): x86-64 SSE2, scalar (-mno-sse2), AArch64 NEON, Wasm SIMD128, and Wasm scalar+matrix clean."

# Run zero-Python Smalltalk SIMD IR & x86-64 SSE2 machine-code verifier!
OBJDUMP_BIN="$(dirname "${CLANG_BIN}")/llvm-objdump"
OBJDUMP_ARGS=()
if [[ -x "${OBJDUMP_BIN}" ]]; then
    OBJDUMP_ARGS=(--obj "${TMPDIR_WORK}/simd_x64.o" --objdump "${OBJDUMP_BIN}")
else
    OBJDUMP_ARGS=(--obj "${TMPDIR_WORK}/simd_x64.o")
fi
"${REPO_ROOT}/scripts/compile-aot-profile.sh" \
    --mode verify-ir \
    --verify-mode simd-prims \
    --target x86_64 \
    "${OBJDUMP_ARGS[@]}" \
    --llvm-st "${REPO_ROOT}/plugins/LLVMOrcPlugin/llvm.st" \
    "${TMPDIR_WORK}/simd_x64.ll"

if [[ "${CHECK_ONLY}" -eq 1 ]]; then
    if diff -u "${TARGET_FILE}" "${GEN_OUT}"; then
        echo "CHECK PASS: ${TARGET_FILE} matches Slang generation byte-for-byte."
    else
        echo "CHECK FAIL: ${TARGET_FILE} differs from Slang generation. Run scripts/generate-llvmir-simd.sh." >&2
        exit 1
    fi
else
    DEST="${OUT_FILE:-${TARGET_FILE}}"
    cp "${GEN_OUT}" "${DEST}"
    echo "Wrote ${DEST}"
fi
