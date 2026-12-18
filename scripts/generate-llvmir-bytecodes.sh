#!/usr/bin/env bash
# generate-llvmir-bytecodes.sh - Regenerate or check src/llvmir/src/bytecodes.c
# from smalltalksrc/VMMaker/LLVMIR*.class.st via Pharo Slang (LLVMIRCCodeGenerator).
#
# Usage:
#   scripts/generate-llvmir-bytecodes.sh [--check] [--test] [--sim-diff] [--metacello]
#                                        [--ir-gate REF.c | --ir-gate-rev REV]
#                                        [--seed INT] [--rand-cases INT] [--no-ubsan]
#                                        [--llvm-st DIR] [--out PATH] [--image PATH]
#                                        [--vm PATH] [--clang PATH]
#
# Environment variable fallbacks (overridden by CLI flags):
#   LLVMIR_VMMAKER_IMAGE, LLVMIR_PHARO_VM, LLVMIR_CLANG, LLVMIR_TIMEOUT
set -euo pipefail

export LC_ALL=C

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
TARGET_FILE="${REPO_ROOT}/src/llvmir/src/bytecodes.c"

CHECK_ONLY=0
RUN_TESTS=0
RUN_SIM_DIFF=0
SIM_DIFF_EXTRA=()
USE_METACELLO=0
IR_GATE_REF=""
IR_GATE_REV=""
OUT_FILE=""
VMMAKER_IMAGE="${LLVMIR_VMMAKER_IMAGE:-}"
PHARO_VM="${LLVMIR_PHARO_VM:-}"
CLANG_BIN="${LLVMIR_CLANG:-}"
PHARO_TIMEOUT="${LLVMIR_TIMEOUT:-900}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --check)
            CHECK_ONLY=1
            shift
            ;;
        --test)
            RUN_TESTS=1
            RUN_SIM_DIFF=1
            shift
            ;;
        --sim-diff)
            RUN_SIM_DIFF=1
            shift
            ;;
        --no-ubsan)
            SIM_DIFF_EXTRA+=("--no-ubsan")
            shift
            ;;
        --seed)
            SIM_DIFF_EXTRA+=("--seed" "$2")
            shift 2
            ;;
        --rand-cases|--random-cases)
            SIM_DIFF_EXTRA+=("--rand-cases" "$2")
            shift 2
            ;;
        --llvm-st)
            SIM_DIFF_EXTRA+=("--llvm-st" "$2")
            shift 2
            ;;
        --metacello)
            USE_METACELLO=1
            shift
            ;;
        --ir-gate)
            IR_GATE_REF="$2"
            shift 2
            ;;
        --ir-gate-rev)
            IR_GATE_REV="$2"
            shift 2
            ;;
        --out)
            OUT_FILE="$2"
            shift 2
            ;;
        --image)
            VMMAKER_IMAGE="$2"
            shift 2
            ;;
        --vm)
            PHARO_VM="$2"
            shift 2
            ;;
        --clang)
            CLANG_BIN="$2"
            shift 2
            ;;
        -h|--help)
            sed -n '2,10p' "$0"
            exit 0
            ;;
        *)
            echo "ERROR: unknown argument: $1" >&2
            exit 2
            ;;
    esac
done

find_vm_in_tree() {
    local tree_dir="$1"
    local cand
    for cand in \
        "${tree_dir}/vm/pharo" \
        "${tree_dir}/vm/Contents/MacOS/Pharo" \
        "${tree_dir}/vm/Pharo.app/Contents/MacOS/Pharo" \
        "${tree_dir}/vm/Debug/Pharo.app/Contents/MacOS/Pharo"; do
        if [[ -f "${cand}" && -x "${cand}" ]]; then
            printf '%s\n' "${cand}"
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
        if [[ -f "${cand}" && -r "${cand}" ]]; then
            printf '%s\n' "${cand}"
            return 0
        fi
    done
    return 1
}

# 1. Prefer a version-paired (VM, VMMaker.image) when neither was passed explicitly
if [[ -z "${PHARO_VM}" && -z "${VMMAKER_IMAGE}" ]]; then
    best_ver=-1
    for tree in \
        "${REPO_ROOT}/build-llvmir-stock/build/vmmaker" \
        "${REPO_ROOT}/build-wasm/host/build/vmmaker" \
        "${REPO_ROOT}/build-stackvm/build/vmmaker" \
        "${REPO_ROOT}/build/build/vmmaker"; do
        vm_cand="$(find_vm_in_tree "${tree}" || true)"
        img_cand="$(find_image_in_tree "${tree}" || true)"
        if [[ -n "${vm_cand}" && -n "${img_cand}" ]]; then
            ver=0
            if [[ -f "${tree}/image/pharo.version" ]]; then
                ver="$(tr -dc '0-9' < "${tree}/image/pharo.version" 2>/dev/null || printf '0')"
                [[ -z "${ver}" ]] && ver=0
            fi
            if [[ "${ver}" -gt "${best_ver}" ]]; then
                best_ver="${ver}"
                PHARO_VM="${vm_cand}"
                VMMAKER_IMAGE="${img_cand}"
            fi
        fi
    done
fi

# 2. Locate VMMaker.image
if [[ -z "${VMMAKER_IMAGE}" ]]; then
    for cand in \
        "${REPO_ROOT}/build-wasm/host/build/vmmaker/image/VMMaker.image" \
        "${REPO_ROOT}/build-stackvm/build/vmmaker/image/VMMaker.image" \
        "${REPO_ROOT}/build/build/vmmaker/image/VMMaker.image" \
        "${REPO_ROOT}/build-wasm/host/vmmaker-image/VMMaker.image"; do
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

# 3. Locate Pharo headless VM
if [[ -z "${PHARO_VM}" ]]; then
    img_parent_tree="$(dirname "$(dirname "$(cd "$(dirname "${VMMAKER_IMAGE}")" && pwd)/$(basename "${VMMAKER_IMAGE}")")")"
    PHARO_VM="$(find_vm_in_tree "${img_parent_tree}" || true)"
fi
if [[ -z "${PHARO_VM}" ]]; then
    for cand in \
        "${REPO_ROOT}/build-llvmir-stock/build/vm/pharo" \
        "${REPO_ROOT}/build-wasm/host/build/vmmaker/vm/pharo" \
        "${REPO_ROOT}/build-stackvm/build/vmmaker/vm/pharo" \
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

# Locate Clang for syntax/warning & IR-gate checks (required!)
if [[ -z "${CLANG_BIN}" ]]; then
    for cand in clang clang-23 clang-22 clang-21 clang-20 clang-19 clang-18; do
        resolved="$(command -v "${cand}" 2>/dev/null || true)"
        if [[ -n "${resolved}" && -x "${resolved}" ]]; then
            CLANG_BIN="${resolved}"
            break
        fi
    done
fi
if [[ -z "${CLANG_BIN}" || ! -x "${CLANG_BIN}" ]]; then
    echo "ERROR: clang not found; set LLVMIR_CLANG or pass --clang PATH" >&2
    exit 1
fi

TMPDIR_WORK="$(mktemp -d "${TMPDIR:-/tmp}/llvmir-slang.XXXXXX")"
cleanup() {
    local rc=$?
    if [[ "${rc}" -ne 0 ]]; then
        local fail_dir="${LLVMIR_DUMP_FAIL_DIR:-${RUNNER_TEMP:-}}"
        if [[ -n "${fail_dir}" && -d "${fail_dir}" && -f "${TMPDIR_WORK}/bytecodes.generated.c" ]]; then
            cp "${TMPDIR_WORK}/bytecodes.generated.c" "${fail_dir}/bytecodes.generated.failed.c" || true
            echo "Saved failed generated C to ${fail_dir}/bytecodes.generated.failed.c" >&2
        fi
    fi
    rm -rf "${TMPDIR_WORK}"
}
trap cleanup EXIT

# Copy VMMaker.image + .changes and symlink .sources so checked-in images are never mutated
IMG_DIR="$(cd "$(dirname "${VMMAKER_IMAGE}")" && pwd)"
IMG_BASE="$(basename "${VMMAKER_IMAGE}" .image)"
cp "${IMG_DIR}/${IMG_BASE}.image" "${TMPDIR_WORK}/VMMaker.image"
if [[ -f "${IMG_DIR}/${IMG_BASE}.changes" ]]; then
    cp "${IMG_DIR}/${IMG_BASE}.changes" "${TMPDIR_WORK}/VMMaker.changes"
fi
for src_file in "${IMG_DIR}"/*.sources; do
    if [[ -f "${src_file}" ]]; then
        ln -s "${src_file}" "${TMPDIR_WORK}/$(basename "${src_file}")"
    fi
done

GEN_OUT="${TMPDIR_WORK}/bytecodes.generated.c"
PARITY_C="${TMPDIR_WORK}/check_header_parity.c"
ST_SCRIPT="${TMPDIR_WORK}/run_llvmir_slang.st"

cat > "${ST_SCRIPT}" <<'SMALLTALK'
| args repoRoot outPath parityCPath useMetacello runTests loadTonelFile |
args := CommandLineArguments new commandLineArguments.
"Arguments passed after script path: <repoRoot> <outPath> <parityCPath> <useMetacello> <runTests>"
repoRoot := (args at: args size - 4) asFileReference.
outPath := args at: args size - 3.
parityCPath := args at: args size - 2.
useMetacello := (args at: args size - 1) = '1'.
runTests := (args at: args size) = '1'.

loadTonelFile := [ :fileRef |
    | defs loader |
    defs := fileRef readStreamDo: [ :rs | TonelParser parseStream: rs ].
    loader := MCPackageLoader new.
    defs do: [ :def | loader addDefinition: def ].
    loader load.
    defs do: [ :def |
        (def isClassDefinition) ifTrue: [
            | cls |
            cls := Smalltalk globals at: def className ifAbsent: [ nil ].
            (cls notNil and: [ cls class includesSelector: #initialize ]) ifTrue: [
                cls initialize ] ] ] ].

[
    "Isolate package-cache inside temporary workdir so checked-in image dirs are never read or mutated."
    MCCacheRepository uniqueInstance directory: (FileLocator imageDirectory / 'package-cache') ensureCreateDirectory.
    TonelRepository allInstances do: [ :r | (r respondsTo: #flushCache) ifTrue: [ r flushCache ] ].

    useMetacello
        ifTrue: [
            Iceberg remoteTypeSelector: #httpsUrl.
            MCWorkingCopy allWorkingCopies do: [ :wc | wc modified: false ].
            [
                Metacello new
                    baseline: 'VMMaker';
                    repository: 'tonel://' , repoRoot fullName , '/smalltalksrc';
                    onConflictUseIncoming;
                    onUpgrade: [ :ex | ex useIncoming ];
                    onDowngrade: [ :ex | ex useIncoming ];
                    load ]
                valueSupplyingAnswer: true ]
        ifFalse: [
            | vmDir testDir |
            vmDir := repoRoot / 'smalltalksrc' / 'VMMaker'.
            #(
                'LLVMIRSpur64Constants.class.st'
                'LLVMIRFloatBits.class.st'
                'LLVMIRContinuation.class.st'
                'LLVMIRTraceEvent.class.st'
                'LLVMIRAtCacheView.class.st'
                'LLVMIRSimulatedMemory.class.st'
                'LLVMIRObjectBuilder.class.st'
                'LLVMIRBytecodes.class.st'
                'LLVMIRCCodeGenerator.class.st'
                'LLVMIRBytecodeSimulator.class.st'
            ) do: [ :fname |
                | ref |
                ref := vmDir / fname.
                ref exists ifFalse: [ self error: 'Missing required Tonel file: ' , ref fullName ].
                loadTonelFile value: ref ].
            runTests ifTrue: [
                testDir := repoRoot / 'smalltalksrc' / 'VMMakerTests'.
                #(
                    'LLVMIRBytecodeSimulatorTest.class.st'
                    'LLVMIRCCodeGeneratorTest.class.st'
                    'LLVMIRSpecPropertyTest.class.st'
                ) do: [ :fname |
                    | ref |
                    ref := testDir / fname.
                    ref exists ifFalse: [ self error: 'Missing required Tonel test file: ' , ref fullName ].
                    loadTonelFile value: ref ] ] ].

    (Smalltalk globals at: #LLVMIRCCodeGenerator) generateBytecodesTo: outPath.
    Stdio stdout nextPutAll: 'Generated LLVM-IR bytecodes via Slang -> ' , outPath; lf; flush.

    "Sanity invariants + C-header parity (LLVMIRSpur64Constants vs spur64_types.h, pragmas vs vm_intrinsics.h)"
    [
        | rawBytes genText genLines bcDefs prevOop spurH stPool definedSpur
          intrH cSigs normalizeWs checkedIntr findVmCalls outermost unseq |
        rawBytes := outPath asFileReference binaryReadStreamDo: [ :bs | bs contents ].
        (rawBytes includes: 13) ifTrue: [
            self error: 'CR bytes found in generated bytecodes.c' ].
        (rawBytes isNotEmpty and: [ rawBytes last = 10 ]) ifFalse: [
            self error: 'Generated bytecodes.c must end with LF' ].
        genText := rawBytes utf8Decoded.
        #( 'sqInt' 'usqInt' 'sqLong' 'usqLong' 'EXPORT(' 'static Oop bc_' ) do: [ :forbidden |
            (genText includesSubstring: forbidden) ifTrue: [
                self error: 'Forbidden token in generated bytecodes.c: ' , forbidden ] ].

        genLines := genText lines.
        bcDefs := OrderedCollection new.
        prevOop := false.
        genLines do: [ :ln |
            | checkTail |
            checkTail := nil.
            ln = 'Oop'
                ifTrue: [ prevOop := true ]
                ifFalse: [
                    prevOop
                        ifTrue: [
                            checkTail := ln.
                            prevOop := false ]
                        ifFalse: [
                            (ln beginsWith: 'Oop ') ifTrue: [
                                checkTail := (ln copyFrom: 5 to: ln size) trimLeft ] ] ].
            (checkTail notNil and: [
                (checkTail beginsWith: 'bc_') and: [ checkTail endsWith: '(void)' ] ]) ifTrue: [
                bcDefs add: (checkTail copyFrom: 1 to: checkTail size - 6) ] ].
        bcDefs size = 126 ifFalse: [
            self error: 'Expected 126 bc_* handlers, got ' , bcDefs size asString ].

        spurH := (repoRoot / 'src' / 'llvmir' / 'include' / 'spur64_types.h')
            readStreamEncoded: 'utf8' do: [ :rs | rs contents ].
        definedSpur := Set new.
        spurH lines do: [ :ln |
            (ln beginsWith: '#define ') ifTrue: [
                | toks |
                toks := ln substrings.
                (toks size >= 3 and: [ (toks at: 2) beginsWith: 'SPUR_' ]) ifTrue: [
                    definedSpur add: (toks at: 2) ] ] ].
        stPool := (Smalltalk globals at: #LLVMIRSpur64Constants) classPool.
        stPool size >= 30 ifFalse: [
            self error: 'Too few Spur64 constants in LLVMIRSpur64Constants: ' , stPool size asString ].
        parityCPath asFileReference ensureDelete; writeStreamEncoded: 'utf8' do: [ :ws |
            ws
                nextPutAll: '#include "vm_intrinsics.h"'; lf;
                nextPutAll: '#define LLVMIR_EXPR_IS_NEG(x) (_Generic((x), signed char: (int64_t)(x), short: (int64_t)(x), int: (int64_t)(x), long: (int64_t)(x), long long: (int64_t)(x), default: 0LL) < 0)'; lf.
            stPool keys sorted do: [ :k |
                | nameStr val u64Val negFlag |
                nameStr := k asString.
                (definedSpur includes: nameStr) ifFalse: [
                    self error: 'Constant ' , nameStr , ' missing from spur64_types.h' ].
                val := stPool at: k.
                (val < -16r8000000000000000 or: [ val > 16rFFFFFFFFFFFFFFFF ]) ifTrue: [
                    self error: 'Constant ' , nameStr , ' out of 64-bit range: ' , val asString ].
                u64Val := val < 0
                    ifTrue: [ val + 16r10000000000000000 ]
                    ifFalse: [ val ].
                negFlag := val < 0 ifTrue: [ '1' ] ifFalse: [ '0' ].
                ws
                    nextPutAll: '_Static_assert(((uint64_t)(';
                    nextPutAll: nameStr;
                    nextPutAll: ') == ';
                    nextPutAll: u64Val asString;
                    nextPutAll: 'ULL) && (LLVMIR_EXPR_IS_NEG(';
                    nextPutAll: nameStr;
                    nextPutAll: ') == ';
                    nextPutAll: negFlag;
                    nextPutAll: '), "Constant ';
                    nextPutAll: nameStr;
                    nextPutAll: ' mismatch");';
                    lf ] ].

        normalizeWs := [ :s | ' ' join: s trimBoth substrings ].
        intrH := (repoRoot / 'src' / 'llvmir' / 'include' / 'vm_intrinsics.h')
            readStreamEncoded: 'utf8' do: [ :rs | rs contents ].
        cSigs := Dictionary new.
        intrH lines do: [ :rawLn |
            | ln semiPos beforeSemi lpar rpar head vmHit ret cname rawArgs argTypes |
            ln := rawLn trimLeft.
            ((ln beginsWith: 'extern ') and: [ ln includesSubstring: 'vm_' ]) ifTrue: [
                semiPos := ln indexOf: $;.
                semiPos > 0 ifTrue: [
                    beforeSemi := ln copyFrom: 8 to: semiPos - 1.
                    lpar := beforeSemi indexOf: $(.
                    rpar := beforeSemi lastIndexOf: $).
                    (lpar > 0 and: [ rpar > lpar ]) ifTrue: [
                        head := (beforeSemi copyFrom: 1 to: lpar - 1) trimBoth.
                        vmHit := head findString: 'vm_' startingAt: 1.
                        vmHit > 1 ifTrue: [
                            ret := normalizeWs value: (head copyFrom: 1 to: vmHit - 1).
                            cname := (head copyFrom: vmHit to: head size) trimBoth.
                            rawArgs := (beforeSemi copyFrom: lpar + 1 to: rpar - 1) trimBoth.
                            argTypes := (rawArgs isEmpty or: [ rawArgs = 'void' ])
                                ifTrue: [ #() ]
                                ifFalse: [
                                    ((rawArgs splitOn: $,) collect: [ :param |
                                        | p idStart |
                                        p := param trimBoth.
                                        idStart := p size.
                                        [ idStart >= 1 and: [
                                            | ch |
                                            ch := p at: idStart.
                                            ch isAlphaNumeric or: [ ch == $_ ] ] ]
                                            whileTrue: [ idStart := idStart - 1 ].
                                        (idStart < 1 or: [ idStart = p size ]) ifTrue: [
                                            self error: 'Could not parse C param: ' , p ].
                                        normalizeWs value: (p copyFrom: 1 to: idStart) ]) asArray ].
                            cSigs at: cname put: { ret . argTypes } ] ] ] ] ].

        checkedIntr := 0.
        (Smalltalk globals at: #LLVMIRBytecodes) methods do: [ :cm |
            cm pragmas do: [ :prg |
                prg selector == #llvmirIntrinsic:returns:args: ifTrue: [
                    | cname ret stArgs cSig |
                    cname := (prg argumentAt: 1) asString.
                    ret := (prg argumentAt: 2) asString.
                    stArgs := ((prg argumentAt: 3) collect: [ :a | a asString ]) asArray.
                    (cname beginsWith: 'vm_') ifTrue: [
                        cSig := cSigs at: cname ifAbsent: [
                            self error: 'Intrinsic ' , cname , ' not declared in vm_intrinsics.h' ].
                        (ret = cSig first and: [ stArgs = cSig second ]) ifFalse: [
                            self error: 'Signature mismatch for ' , cname
                                , ': ST=(' , ret , ', ' , stArgs printString
                                , ') vs C=(' , cSig first , ', ' , cSig second printString , ')' ].
                        checkedIntr := checkedIntr + 1 ] ] ] ].
        checkedIntr = cSigs size ifFalse: [
            self error: 'Intrinsic count mismatch: ST=' , checkedIntr asString
                , ' vs C=' , cSigs size asString ].

        findVmCalls := [ :stmt |
            | spans pos n |
            spans := OrderedCollection new.
            n := stmt size.
            pos := 1.
            [ pos <= n ] whileTrue: [
                | hit |
                hit := stmt findString: 'vm_' startingAt: pos.
                hit = 0
                    ifTrue: [ pos := n + 1 ]
                    ifFalse: [
                        | prevOk j |
                        prevOk := hit = 1 or: [
                            | pc |
                            pc := stmt at: hit - 1.
                            (pc isAlphaNumeric or: [ pc == $_ ]) not ].
                        j := hit + 3.
                        [ j <= n and: [
                            | c |
                            c := stmt at: j.
                            (c isLowercase or: [ c isDigit or: [ c == $_ ] ]) ] ]
                            whileTrue: [ j := j + 1 ].
                        (prevOk and: [ j > (hit + 3) and: [ j <= n and: [ (stmt at: j) == $( ] ] ])
                            ifTrue: [
                                | k depth |
                                k := j + 1.
                                depth := 1.
                                [ k <= n and: [ depth > 0 ] ] whileTrue: [
                                    | kc |
                                    kc := stmt at: k.
                                    kc == $( ifTrue: [ depth := depth + 1 ].
                                    kc == $) ifTrue: [ depth := depth - 1 ].
                                    k := k + 1 ].
                                spans add: { hit . k - 1 . (stmt copyFrom: hit to: j - 1) }.
                                pos := hit + 3 ]
                            ifFalse: [ pos := hit + 3 ] ] ].
            spans asArray ].

        outermost := [ :spanArr |
            spanArr select: [ :c |
                (spanArr anySatisfy: [ :p |
                    p ~~ c and: [ p first < c first and: [ c second <= p second ] ] ]) not ] ].

        unseq := OrderedCollection new.
        (genText findTokens: ';{}') do: [ :stmt |
            | sp |
            (stmt includesSubstring: 'vm_') ifTrue: [
                sp := findVmCalls value: stmt.
                sp size >= 2 ifTrue: [
                    | groups foundBad |
                    groups := OrderedCollection with: (outermost value: sp).
                    sp do: [ :o |
                        groups add: (outermost value: (sp select: [ :c |
                            o first < c first and: [ c second <= o second ] ])) ].
                    foundBad := false.
                    groups do: [ :grp |
                        foundBad ifFalse: [
                            1 to: grp size - 1 do: [ :gi |
                                foundBad ifFalse: [
                                    | a b between |
                                    a := grp at: gi.
                                    b := grp at: gi + 1.
                                    between := b first > (a second + 1)
                                        ifTrue: [ stmt copyFrom: a second + 1 to: b first - 1 ]
                                        ifFalse: [ '' ].
                                    ((between includesSubstring: '&&')
                                        or: [ (between includesSubstring: '||')
                                        or: [ between includes: $? ] ]) ifFalse: [
                                        | compact |
                                        compact := ' ' join: stmt substrings.
                                        unseq add: (compact copyFrom: 1 to: (140 min: compact size)).
                                        foundBad := true ] ] ] ] ] ] ] ].
        unseq isEmpty ifFalse: [
            self error: 'Unsequenced sibling vm_* intrinsic call(s) in generated bytecodes.c: '
                , (unseq first: (5 min: unseq size)) printString ].

        Stdio stdout
            nextPutAll: 'Hygiene + Header Parity OK: ' , bcDefs size asString
                , ' bc_* functions, ' , stPool size asString
                , ' Spur64 constants, ' , checkedIntr asString
                , ' vm_* intrinsic signatures, 0 unsequenced calls verified.';
            lf; flush
    ] value.

    runTests ifTrue: [
        | suite result testClassNames |
        testClassNames := #( #LLVMIRCCodeGeneratorTest #LLVMIRBytecodeSimulatorTest #LLVMIRSpecPropertyTest ).
        suite := TestSuite named: 'LLVMIR Slang Frontend'.
        testClassNames do: [ :clsName |
            (Smalltalk globals at: clsName ifAbsent: [ nil ]) ifNotNil: [ :cls |
                suite addTests: cls buildSuite tests ] ].
        suite tests isEmpty ifTrue: [
            Stdio stderr nextPutAll: 'ERROR: no LLVMIR test classes loaded'; lf; flush.
            Smalltalk exit: 1 ].
        result := suite run.
        Stdio stdout
            nextPutAll: 'SUnit: ';
            nextPutAll: result runCount asString;
            nextPutAll: ' run, ';
            nextPutAll: result passedCount asString;
            nextPutAll: ' passed, ';
            nextPutAll: result failureCount asString;
            nextPutAll: ' failures, ';
            nextPutAll: result errorCount asString;
            nextPutAll: ' errors';
            lf;
            flush.
        result failures do: [ :f |
            Stdio stderr nextPutAll: '  FAIL: ' , f printString; lf; flush ].
        result errors do: [ :e |
            Stdio stderr nextPutAll: '  ERROR: ' , e printString; lf; flush ].
        result hasPassed ifFalse: [ Smalltalk exit: 1 ] ]
] on: Error do: [ :ex |
    Stdio stderr nextPutAll: 'SLANG ERROR: ' , ex description; lf; flush.
    Smalltalk exit: 1 ].

Smalltalk exit: 0
SMALLTALK

TIMEOUT_BIN=""
if command -v timeout >/dev/null 2>&1; then
    TIMEOUT_BIN="timeout"
elif command -v gtimeout >/dev/null 2>&1; then
    TIMEOUT_BIN="gtimeout"
fi

if [[ -n "${TIMEOUT_BIN}" ]]; then
    rc=0
    "${TIMEOUT_BIN}" -k 10s "${PHARO_TIMEOUT}" "${PHARO_VM}" --headless "${TMPDIR_WORK}/VMMaker.image" --no-default-preferences \
        st --quit "${ST_SCRIPT}" "${REPO_ROOT}" "${GEN_OUT}" "${PARITY_C}" "${USE_METACELLO}" "${RUN_TESTS}" || rc=$?
    if [[ "${rc}" -eq 124 ]]; then
        echo "ERROR: Pharo headless Slang run timed out after ${PHARO_TIMEOUT}s" >&2
    fi
    if [[ "${rc}" -ne 0 ]]; then
        exit "${rc}"
    fi
else
    "${PHARO_VM}" --headless "${TMPDIR_WORK}/VMMaker.image" --no-default-preferences \
        st --quit "${ST_SCRIPT}" "${REPO_ROOT}" "${GEN_OUT}" "${PARITY_C}" "${USE_METACELLO}" "${RUN_TESTS}"
fi

# Verify Spur64 constant preprocessor values directly via Clang _Static_assert
"${CLANG_BIN}" -fsyntax-only -Wall -Wextra -Werror \
    -I "${REPO_ROOT}/src/llvmir/include" \
    "${PARITY_C}"

# Compile generated C with strict warnings and canonical IR emission
"${CLANG_BIN}" -O1 -ffp-contract=off -emit-llvm -S -Wall -Wextra -Werror \
    -I "${REPO_ROOT}/src/llvmir/include" \
    "${GEN_OUT}" -o "${TMPDIR_WORK}/check_o1.ll"
"${CLANG_BIN}" -O2 -ffreestanding -fno-stack-protector -ffp-contract=off -fno-inline-functions -emit-llvm -S -Werror \
    -I "${REPO_ROOT}/src/llvmir/include" \
    "${GEN_OUT}" -o "${TMPDIR_WORK}/gen_canonical.ll"
echo "Clang OK (${CLANG_BIN}): -O1 -Wall -Wextra -Werror and -O2 -ffreestanding -fno-stack-protector -ffp-contract=off -fno-inline-functions clean."

if [[ "${RUN_SIM_DIFF}" -eq 1 ]]; then
    "${REPO_ROOT}/scripts/run-sim-c-diff.sh" \
        --bytecodes-c "${GEN_OUT}" \
        --clang "${CLANG_BIN}" \
        --vm "${PHARO_VM}" \
        --image "${VMMAKER_IMAGE}" \
        ${SIM_DIFF_EXTRA[@]+"${SIM_DIFF_EXTRA[@]}"}
fi

if [[ -n "${IR_GATE_REV}" ]]; then
    IR_GATE_REF="${TMPDIR_WORK}/ref_rev.c"
    git -C "${REPO_ROOT}" show "${IR_GATE_REV}:src/llvmir/src/bytecodes.c" > "${IR_GATE_REF}"
fi

# Optional per-function LLVM IR parity gate against reference C (zero Python)
if [[ -n "${IR_GATE_REF}" ]]; then
    "${CLANG_BIN}" -O2 -ffreestanding -fno-stack-protector -ffp-contract=off -fno-inline-functions -emit-llvm -S \
        -I "${REPO_ROOT}/src/llvmir/include" \
        "${IR_GATE_REF}" -o "${TMPDIR_WORK}/ref_canonical.ll"
    IR_GATE_ST="${TMPDIR_WORK}/check_ir_gate.st"
    cat > "${IR_GATE_ST}" <<'SMALLTALK_IR_GATE'
| args refPath genPath isIdentChar extractIdent canonicalize parseIr
  refRes genRes refFuncs refRaw refMeta refOrder genFuncs genRaw genMeta genOrder
  rawExact normDiffs refBw genBw |
args := CommandLineArguments new commandLineArguments.
refPath := args at: args size - 1.
genPath := args at: args size.

isIdentChar := [ :ch | ch isAlphaNumeric or: [ ch == $_ or: [ ch == $. ] ] ].
extractIdent := [ :s :start |
    | i |
    i := start.
    [ i <= s size and: [ isIdentChar value: (s at: i) ] ] whileTrue: [ i := i + 1 ].
    i > start ifTrue: [ { (s copyFrom: start to: i - 1) . i } ] ifFalse: [ nil ] ].

canonicalize := [ :lines |
    | header body blocks order curLbl visited seen dfs lblMap ssaMap ssaIdx replacePercent renameLine |
    header := lines first.
    body := lines copyFrom: 2 to: lines size - 1.
    blocks := Dictionary new.
    order := OrderedCollection with: '0'.
    curLbl := '0'.
    blocks at: curLbl put: OrderedCollection new.
    body do: [ :ln |
        | semi cleanLn idPair |
        semi := ln indexOf: $;.
        cleanLn := (semi > 0
            ifTrue: [ ln copyFrom: 1 to: semi - 1 ]
            ifFalse: [ ln ]) trimRight.
        idPair := (cleanLn isNotEmpty and: [ isIdentChar value: cleanLn first ])
            ifTrue: [ extractIdent value: cleanLn value: 1 ]
            ifFalse: [ nil ].
        (idPair notNil and: [ idPair second = cleanLn size and: [ cleanLn last == $: ] ])
            ifTrue: [
                curLbl := idPair first.
                blocks at: curLbl ifAbsentPut: [ OrderedCollection new ].
                (order includes: curLbl) ifFalse: [ order add: curLbl ] ]
            ifFalse: [
                ln trimBoth isNotEmpty ifTrue: [ (blocks at: curLbl) add: ln ] ] ].

    visited := OrderedCollection new.
    seen := Set new.
    dfs := nil.
    dfs := [ :lbl |
        ((seen includes: lbl) or: [ (blocks includesKey: lbl) not ]) ifFalse: [
            | bl |
            seen add: lbl.
            visited add: lbl.
            bl := blocks at: lbl.
            bl isNotEmpty ifTrue: [
                | term pos |
                term := bl last.
                pos := 1.
                [ pos <= term size ] whileTrue: [
                    | hit |
                    hit := term findString: 'label %' startingAt: pos.
                    hit = 0
                        ifTrue: [ pos := term size + 1 ]
                        ifFalse: [
                            (extractIdent value: term value: hit + 7) ifNotNil: [ :p |
                                dfs value: p first ].
                            pos := hit + 7 ] ] ] ] ].
    dfs value: order first.
    order do: [ :lbl | (seen includes: lbl) ifFalse: [ dfs value: lbl ] ].

    lblMap := Dictionary new.
    visited withIndexDo: [ :lbl :idx | lblMap at: lbl put: 'B' , (idx - 1) asString ].
    ssaMap := Dictionary new.
    ssaIdx := 0.
    visited do: [ :lbl |
        (blocks at: lbl) do: [ :ln |
            | tl |
            tl := ln trimLeft.
            (tl isNotEmpty and: [ tl first == $% ]) ifTrue: [
                (extractIdent value: tl value: 2) ifNotNil: [ :p |
                    | rest |
                    rest := (tl copyFrom: p second to: tl size) trimLeft.
                    ((rest beginsWith: '=') and: [ (rest beginsWith: '==') not ]) ifTrue: [
                        ssaMap at: p first put: 'v' , ssaIdx asString.
                        ssaIdx := ssaIdx + 1 ] ] ] ] ].

    replacePercent := [ :str :dict |
        String streamContents: [ :out |
            | i |
            i := 1.
            [ i <= str size ] whileTrue: [
                (str at: i) == $%
                    ifTrue: [
                        (extractIdent value: str value: i + 1)
                            ifNotNil: [ :p |
                                out nextPut: $%; nextPutAll: (dict at: p first ifAbsent: [ p first ]).
                                i := p second ]
                            ifNil: [
                                out nextPut: $%.
                                i := i + 1 ] ]
                    ifFalse: [
                        out nextPut: (str at: i).
                        i := i + 1 ] ] ] ].

    renameLine := [ :origLn |
        | ln pos |
        ln := String streamContents: [ :out |
            pos := 1.
            [ pos <= origLn size ] whileTrue: [
                | hit |
                hit := origLn findString: 'label %' startingAt: pos.
                hit = 0
                    ifTrue: [ out nextPutAll: (origLn copyFrom: pos to: origLn size). pos := origLn size + 1 ]
                    ifFalse: [
                        out nextPutAll: (origLn copyFrom: pos to: hit + 6).
                        (extractIdent value: origLn value: hit + 7)
                            ifNotNil: [ :p |
                                out nextPutAll: (lblMap at: p first ifAbsent: [ p first ]).
                                pos := p second ]
                            ifNil: [ pos := hit + 7 ] ] ] ].
        (ln includesSubstring: '= phi ')
            ifTrue: [
                | bOpen |
                bOpen := ln indexOf: $[.
                bOpen > 0
                    ifTrue: [
                        | prefix rest pairs p |
                        prefix := replacePercent value: (ln copyFrom: 1 to: bOpen - 1) value: ssaMap.
                        rest := ln copyFrom: bOpen to: ln size.
                        pairs := OrderedCollection new.
                        p := 1.
                        [ p <= rest size ] whileTrue: [
                            | o c |
                            o := rest indexOf: $[ startingAt: p.
                            c := o > 0 ifTrue: [ rest indexOf: $] startingAt: o + 1 ] ifFalse: [ 0 ].
                            (o > 0 and: [ c > o ])
                                ifTrue: [
                                    | inner comma vPart bPart |
                                    inner := rest copyFrom: o + 1 to: c - 1.
                                    comma := inner lastIndexOf: $,.
                                    vPart := replacePercent value: (inner copyFrom: 1 to: comma - 1) trimBoth value: ssaMap.
                                    bPart := (inner copyFrom: comma + 1 to: inner size) trimBoth.
                                    (bPart beginsWith: '%') ifTrue: [ bPart := bPart copyFrom: 2 to: bPart size ].
                                    pairs add: '[ ' , vPart , ', %' , (lblMap at: bPart ifAbsent: [ bPart ]) , ' ]'.
                                    p := c + 1 ]
                                ifFalse: [ p := rest size + 1 ] ].
                        prefix , (', ' join: pairs asArray sorted) ]
                    ifFalse: [ replacePercent value: ln value: ssaMap ] ]
            ifFalse: [ replacePercent value: ln value: ssaMap ] ].

    String lf join: (OrderedCollection new
        add: header;
        in: [ :col |
            visited do: [ :lbl |
                col add: (lblMap at: lbl) , ':'.
                (blocks at: lbl) do: [ :ln | col add: (renameLine value: ln) ] ] ];
        add: '}';
        yourself) ].

parseIr := [ :path |
    | funcs rawFuncs meta order cur origLines text |
    funcs := Dictionary new.
    rawFuncs := Dictionary new.
    meta := Dictionary new.
    order := OrderedCollection new.
    cur := nil.
    origLines := nil.
    text := path asFileReference readStreamEncoded: 'utf8' do: [ :rs | rs contents ].
    text lines do: [ :line |
        ((line beginsWith: '; ModuleID =') or: [ line beginsWith: 'source_filename =' ]) ifFalse: [
            ((line beginsWith: 'define ') and: [ line includesSubstring: '@bc_' ])
                ifTrue: [
                    | bcHit |
                    bcHit := line findString: '@bc_' startingAt: 1.
                    (extractIdent value: line value: bcHit + 1) ifNotNil: [ :p |
                        cur := p first.
                        order add: cur.
                        origLines := OrderedCollection with: line ] ]
                ifFalse: [
                    cur notNil
                        ifTrue: [
                            origLines add: line.
                            line = '}' ifTrue: [
                                rawFuncs at: cur put: (String lf join: origLines).
                                funcs at: cur put: (canonicalize value: origLines).
                                cur := nil ] ]
                        ifFalse: [
                            (line size >= 3 and: [ line first asciiValue = 33 and: [ (line at: 2) isDigit ] ]) ifTrue: [
                                | eq |
                                eq := line indexOf: $=.
                                eq > 0 ifTrue: [
                                    meta
                                        at: (line copyFrom: 1 to: eq - 1) trimBoth
                                        put: (line copyFrom: eq + 1 to: line size) trimBoth ] ] ] ] ] ].
    { funcs . rawFuncs . meta . order asArray } ].

[
    refRes := parseIr value: refPath.
    genRes := parseIr value: genPath.
    refFuncs := refRes first. refRaw := refRes second. refMeta := refRes third. refOrder := refRes fourth.
    genFuncs := genRes first. genRaw := genRes second. genMeta := genRes third. genOrder := genRes fourth.
    refOrder = genOrder ifFalse: [
        Stdio stderr nextPutAll: 'ERROR: function order/set mismatch: ref=' , refOrder size asString , ' gen=' , genOrder size asString; lf; flush.
        Smalltalk exit: 1 ].
    rawExact := refOrder count: [ :n | (refRaw at: n) = (genRaw at: n) ].
    normDiffs := refOrder select: [ :n | (refFuncs at: n) ~= (genFuncs at: n) ].
    refBw := (refMeta values select: [ :v | v includesSubstring: 'branch_weights' ]) asArray sorted.
    genBw := (genMeta values select: [ :v | v includesSubstring: 'branch_weights' ]) asArray sorted.
    refBw = genBw ifFalse: [
        Stdio stderr nextPutAll: 'ERROR: branch_weights metadata mismatch'; lf; flush.
        Smalltalk exit: 1 ].
    Stdio stdout
        nextPutAll: 'IR Gate: ' , (refOrder size - normDiffs size) asString , '/' , refOrder size asString
            , ' CFG-isomorphic identical (' , rawExact asString , '/' , refOrder size asString
            , ' raw byte-identical), branch_weights=' , refBw size asString , ' exact match.';
        lf; flush.
    normDiffs isEmpty ifFalse: [
        Stdio stderr nextPutAll: 'Remaining CFG-differing functions (' , normDiffs size asString , '): ' , (', ' join: normDiffs); lf; flush.
        Smalltalk exit: 1 ].
    Smalltalk exit: 0
] on: Error do: [ :ex |
    Stdio stderr nextPutAll: 'IR GATE ERROR: ' , ex description; lf; flush.
    Smalltalk exit: 1 ].
SMALLTALK_IR_GATE
    IR_GATE_OUT="${TMPDIR_WORK}/ir_gate_out.log"
    ir_rc=0
    if [[ -n "${TIMEOUT_BIN}" ]]; then
        "${TIMEOUT_BIN}" -k 10s "${PHARO_TIMEOUT}" "${PHARO_VM}" --headless "${TMPDIR_WORK}/VMMaker.image" --no-default-preferences \
            st --quit "${IR_GATE_ST}" "${TMPDIR_WORK}/ref_canonical.ll" "${TMPDIR_WORK}/gen_canonical.ll" >"${IR_GATE_OUT}" || ir_rc=$?
    else
        "${PHARO_VM}" --headless "${TMPDIR_WORK}/VMMaker.image" --no-default-preferences \
            st --quit "${IR_GATE_ST}" "${TMPDIR_WORK}/ref_canonical.ll" "${TMPDIR_WORK}/gen_canonical.ll" >"${IR_GATE_OUT}" || ir_rc=$?
    fi
    cat "${IR_GATE_OUT}"
    if [[ "${ir_rc}" -ne 0 ]]; then
        exit "${ir_rc}"
    fi
    if ! grep -Fq "IR Gate:" "${IR_GATE_OUT}"; then
        echo "ERROR: Smalltalk IR gate did not emit mandatory 'IR Gate:' summary line" >&2
        exit 1
    fi
fi

if [[ "${CHECK_ONLY}" -eq 1 ]]; then
    if ! cmp -s "${GEN_OUT}" "${TARGET_FILE}"; then
        echo "ERROR: ${TARGET_FILE} is out of sync with smalltalksrc/VMMaker/LLVMIRBytecodes.class.st!" >&2
        diff -u "${TARGET_FILE}" "${GEN_OUT}" | head -n 120 >&2 || true
        echo "Run: scripts/generate-llvmir-bytecodes.sh" >&2
        exit 1
    fi
    echo "CHECK PASS: ${TARGET_FILE} matches Slang generation byte-for-byte."
elif [[ -n "${OUT_FILE}" ]]; then
    cp "${GEN_OUT}" "${OUT_FILE}"
    echo "Wrote ${OUT_FILE}"
else
    mv "${GEN_OUT}" "${TARGET_FILE}"
    echo "Updated ${TARGET_FILE}"
fi
