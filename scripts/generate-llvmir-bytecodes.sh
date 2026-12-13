#!/usr/bin/env bash
# generate-llvmir-bytecodes.sh - Regenerate or check src/llvmir/src/bytecodes.c
# from smalltalksrc/VMMaker/LLVMIR*.class.st via Pharo Slang (LLVMIRCCodeGenerator).
#
# Usage:
#   scripts/generate-llvmir-bytecodes.sh [--check] [--test] [--sim-diff] [--metacello]
#                                        [--ir-gate REF.c | --ir-gate-rev REV]
#                                        [--out PATH] [--image PATH]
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

# Locate VMMaker.image
if [[ -z "${VMMAKER_IMAGE}" ]]; then
    for cand in \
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

# Locate Pharo headless VM
if [[ -z "${PHARO_VM}" ]]; then
    for cand in \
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
ST_SCRIPT="${TMPDIR_WORK}/run_llvmir_slang.st"

cat > "${ST_SCRIPT}" <<'SMALLTALK'
| args repoRoot outPath useMetacello runTests loadTonelFile |
args := CommandLineArguments new commandLineArguments.
"Arguments passed after script path: <repoRoot> <outPath> <useMetacello> <runTests>"
repoRoot := (args at: args size - 3) asFileReference.
outPath := args at: args size - 2.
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
    "${TIMEOUT_BIN}" "${PHARO_TIMEOUT}" "${PHARO_VM}" --headless "${TMPDIR_WORK}/VMMaker.image" --no-default-preferences \
        st --quit "${ST_SCRIPT}" "${REPO_ROOT}" "${GEN_OUT}" "${USE_METACELLO}" "${RUN_TESTS}" || rc=$?
    if [[ "${rc}" -eq 124 ]]; then
        echo "ERROR: Pharo headless Slang run timed out after ${PHARO_TIMEOUT}s" >&2
    fi
    if [[ "${rc}" -ne 0 ]]; then
        exit "${rc}"
    fi
else
    "${PHARO_VM}" --headless "${TMPDIR_WORK}/VMMaker.image" --no-default-preferences \
        st --quit "${ST_SCRIPT}" "${REPO_ROOT}" "${GEN_OUT}" "${USE_METACELLO}" "${RUN_TESTS}"
fi

# Sanity invariants + C-header parity (LLVMIRSpur64Constants vs spur64_types.h, pragmas vs vm_intrinsics.h)
python3 - "${GEN_OUT}" "${REPO_ROOT}" <<'PY'
import sys, re, pathlib
path = sys.argv[1]
repo = pathlib.Path(sys.argv[2])
raw = open(path, "rb").read()
assert b"\r" not in raw, "CR bytes found in generated bytecodes.c"
assert raw.endswith(b"\n"), "Generated bytecodes.c must end with LF"
text = raw.decode("utf-8")
for forbidden in ("sqInt", "usqInt", "sqLong", "usqLong", "EXPORT(", "static Oop bc_"):
    assert forbidden not in text, f"Forbidden token in generated bytecodes.c: {forbidden}"
bc_defs = re.findall(r"^Oop(?:\s+|\n)(bc_[a-z0-9_]+)\(void\)", text, re.M)
assert len(bc_defs) == 126, f"Expected 126 bc_* handlers, got {len(bc_defs)}"

# Cross-check LLVMIRSpur64Constants against spur64_types.h
spur_h = (repo / "src/llvmir/include/spur64_types.h").read_text()
c_consts = {}
for m in re.finditer(r"^#define\s+(SPUR_[A-Z0-9_]+)\s+(.+?)(?:/\*|$)", spur_h, re.M):
    name, expr = m.group(1), m.group(2).strip()
    expr_py = re.sub(r"\b(\d+|0x[0-9A-Fa-f]+)[UuLl]+\b", r"\1", expr)
    try:
        c_consts[name] = eval(expr_py, {"__builtins__": {}}, c_consts)
    except Exception:
        pass

st_consts_txt = (repo / "smalltalksrc/VMMaker/LLVMIRSpur64Constants.class.st").read_text()
st_consts = {}
for m in re.finditer(r"^\t(SPUR_[A-Z0-9_]+)\s*:=\s*(.+?)\.(?:\s*\".*\")?$", st_consts_txt, re.M):
    name, expr = m.group(1), m.group(2).strip()
    expr_py = re.sub(r"16r([0-9A-Fa-f]+)", r"0x\1", expr).replace(" bitShift: ", " << ")
    st_consts[name] = eval(expr_py, {"__builtins__": {}}, st_consts)
assert len(st_consts) >= 30, f"Too few Spur64 constants parsed: {len(st_consts)}"
for name, val in st_consts.items():
    assert name in c_consts, f"Constant {name} missing from spur64_types.h"
    assert c_consts[name] == val, f"Constant {name} mismatch: Smalltalk={val} vs C={c_consts[name]}"

# Cross-check <llvmirIntrinsic:returns:args:> pragmas against vm_intrinsics.h
intr_h = (repo / "src/llvmir/include/vm_intrinsics.h").read_text()
c_sigs = {}
for m in re.finditer(r"^extern\s+([A-Za-z0-9_]+(?:\s*\*)?)\s*(vm_[a-z0-9_]+)\(([^)]*)\);", intr_h, re.M):
    ret = re.sub(r"\s+", " ", m.group(1).strip())
    cname = m.group(2)
    raw_args = m.group(3).strip()
    if raw_args == "void" or raw_args == "":
        arg_types = []
    else:
        arg_types = []
        for a in raw_args.split(","):
            a = a.strip()
            am = re.match(r"^([A-Za-z0-9_]+(?:\s*\*)?)\s+[A-Za-z0-9_]+$", a)
            assert am, f"Could not parse C param: {a}"
            arg_types.append(re.sub(r"\s+", " ", am.group(1).strip()))
    c_sigs[cname] = (ret, arg_types)

bc_st = (repo / "smalltalksrc/VMMaker/LLVMIRBytecodes.class.st").read_text()
checked_intr = 0
for m in re.finditer(r"<llvmirIntrinsic:\s*'([^']+)'\s+returns:\s*(?:#'([^']+)'|#([A-Za-z0-9_]+))\s+args:\s*#\(([^)]*)\)>", bc_st):
    cname = m.group(1)
    ret = m.group(2) or m.group(3)
    args_str = m.group(4).strip()
    st_args = [t.strip("#").strip("'") for t in re.findall(r"#'[^']+'|#[A-Za-z0-9_]+", args_str)]
    if cname.startswith("vm_"):
        assert cname in c_sigs, f"Intrinsic {cname} not declared in vm_intrinsics.h"
        c_ret, c_args = c_sigs[cname]
        assert ret == c_ret and st_args == c_args, f"Signature mismatch for {cname}: ST=({ret}, {st_args}) vs C=({c_ret}, {c_args})"
        checked_intr += 1
assert checked_intr == len(c_sigs), f"Intrinsic count mismatch: ST={checked_intr} vs C={len(c_sigs)} (missing={set(c_sigs)-set()})"

# Reject unsequenced sibling vm_* intrinsic calls in a single C expression (except across &&, ||, ?)
def _find_vm_calls(stmt):
    spans = []
    for cm in re.finditer(r"\bvm_[a-z0-9_]+\(", stmt):
        i = cm.end()
        depth = 1
        while i < len(stmt) and depth > 0:
            if stmt[i] == "(":
                depth += 1
            elif stmt[i] == ")":
                depth -= 1
            i += 1
        spans.append((cm.start(), i, cm.group(0)[:-1]))
    return spans

def _outermost(spans):
    return [c for c in spans if not any(p[0] < c[0] and c[1] <= p[1] for p in spans if p != c)]

unseq = []
for stmt in re.split(r"[;{}]", text):
    sp = _find_vm_calls(stmt)
    if len(sp) < 2:
        continue
    groups = [_outermost(sp)] + [_outermost([c for c in sp if o[0] < c[0] and c[1] <= o[1]]) for o in sp]
    for grp in groups:
        for a, b in zip(grp, grp[1:]):
            between = stmt[a[1]:b[0]]
            if "&&" in between or "||" in between or "?" in between:
                continue
            unseq.append(" ".join(stmt.split())[:140])
            break
        else:
            continue
        break
assert not unseq, f"Unsequenced sibling vm_* intrinsic call(s) in generated bytecodes.c: {unseq[:5]}"
print(f"Hygiene + Header Parity OK: {len(bc_defs)} bc_* functions, {len(st_consts)} Spur64 constants, {checked_intr} vm_* intrinsic signatures, 0 unsequenced calls verified.")
PY

# Compile generated C with strict warnings and canonical IR emission
"${CLANG_BIN}" -O1 -ffp-contract=off -emit-llvm -S -Wall -Wextra -Werror \
    -I "${REPO_ROOT}/src/llvmir/include" \
    "${GEN_OUT}" -o "${TMPDIR_WORK}/check_o1.ll"
"${CLANG_BIN}" -O2 -ffreestanding -fno-stack-protector -ffp-contract=off -fno-inline-functions -emit-llvm -S -Werror \
    -I "${REPO_ROOT}/src/llvmir/include" \
    "${GEN_OUT}" -o "${TMPDIR_WORK}/gen_canonical.ll"
echo "Clang OK (${CLANG_BIN}): -O1 -Wall -Wextra -Werror and -O2 -ffreestanding -fno-stack-protector -ffp-contract=off -fno-inline-functions clean."

if [[ "${RUN_SIM_DIFF}" -eq 1 ]]; then
    python3 -I "${REPO_ROOT}/src/llvmir/tools/sim_c_diff.py" \
        --bytecodes-c "${GEN_OUT}" \
        --clang "${CLANG_BIN}" \
        --vm "${PHARO_VM}" \
        --image "${VMMAKER_IMAGE}" \
        "${SIM_DIFF_EXTRA[@]}"
fi

if [[ -n "${IR_GATE_REV}" ]]; then
    IR_GATE_REF="${TMPDIR_WORK}/ref_rev.c"
    git -C "${REPO_ROOT}" show "${IR_GATE_REV}:src/llvmir/src/bytecodes.c" > "${IR_GATE_REF}"
fi

# Optional per-function LLVM IR parity gate against reference C
if [[ -n "${IR_GATE_REF}" ]]; then
    "${CLANG_BIN}" -O2 -ffreestanding -fno-stack-protector -ffp-contract=off -fno-inline-functions -emit-llvm -S \
        -I "${REPO_ROOT}/src/llvmir/include" \
        "${IR_GATE_REF}" -o "${TMPDIR_WORK}/ref_canonical.ll"
    python3 - "${TMPDIR_WORK}/ref_canonical.ll" "${TMPDIR_WORK}/gen_canonical.ll" <<'PY'
import sys, re, difflib

def parse_ir(path):
    funcs, raw_funcs, meta = {}, {}, {}
    cur, orig_lines = None, []
    for line in open(path).read().splitlines():
        if line.startswith(("; ModuleID =", "source_filename =")):
            continue
        m = re.match(r"^define\s+.*@(bc_[a-z0-9_]+)\(", line)
        if m:
            cur, orig_lines = m.group(1), [line]
        elif cur is not None:
            orig_lines.append(line)
            if line == "}":
                raw_funcs[cur] = "\n".join(orig_lines)
                funcs[cur] = canonicalize_cfg(orig_lines)
                cur = None
        elif re.match(r"^!\d+\s*=", line):
            k, v = line.split("=", 1)
            meta[k.strip()] = v.strip()
    return funcs, raw_funcs, meta

def canonicalize_cfg(lines):
    """Canonicalize basic blocks and SSA numbering in deterministic DFS order from entry,
    preserving every instruction, operand, type, flag, and !prof/!llvm.loop metadata."""
    header = lines[0]
    body = lines[1:-1]
    blocks = {}
    order = []
    cur_lbl = "0"
    blocks[cur_lbl] = []
    order.append(cur_lbl)
    for ln in body:
        m = re.match(r"^([A-Za-z0-9_.]+):", ln)
        if m:
            cur_lbl = m.group(1)
            blocks[cur_lbl] = []
            order.append(cur_lbl)
        elif ln.strip():
            blocks[cur_lbl].append(ln)

    # DFS traversal from entry block "0" following terminator target labels in order
    visited = []
    seen = set()
    def dfs(lbl):
        if lbl in seen or lbl not in blocks:
            return
        seen.add(lbl)
        visited.append(lbl)
        if blocks[lbl]:
            term = blocks[lbl][-1]
            for tgt in re.findall(r"label\s+%([A-Za-z0-9_.]+)", term):
                dfs(tgt)
    dfs(order[0])
    for lbl in order:
        if lbl not in seen:
            dfs(lbl)

    # Build canonical label & SSA value renaming map in DFS order
    lbl_map = {lbl: f"B{i}" for i, lbl in enumerate(visited)}
    ssa_map = {}
    ssa_idx = 0
    for lbl in visited:
        for ln in blocks[lbl]:
            m = re.match(r"^\s+%([A-Za-z0-9_.]+)\s*=", ln)
            if m:
                ssa_map[m.group(1)] = f"v{ssa_idx}"
                ssa_idx += 1

    def rename_tokens(ln):
        # Replace label %X first, then phi block labels, then SSA %X
        def repl_lbl(m):
            return f"label %{lbl_map.get(m.group(1), m.group(1))}"
        ln = re.sub(r"label\s+%([A-Za-z0-9_.]+)", repl_lbl, ln)
        m_phi = re.match(r"^(\s+%[A-Za-z0-9_.]+\s*=\s*phi\s+\S+\s+)(.+)$", ln)
        if m_phi:
            prefix, rest = m_phi.group(1), m_phi.group(2)
            prefix = re.sub(r"%([A-Za-z0-9_.]+)", lambda mm: "%" + ssa_map.get(mm.group(1), mm.group(1)), prefix)
            pairs = []
            for pm in re.finditer(r"\[\s*([^,\]]+),\s*%([A-Za-z0-9_.]+)\s*\]", rest):
                val = re.sub(r"%([A-Za-z0-9_.]+)", lambda mm: "%" + ssa_map.get(mm.group(1), mm.group(1)), pm.group(1).strip())
                bl = lbl_map.get(pm.group(2), pm.group(2))
                pairs.append(f"[ {val}, %{bl} ]")
            pairs.sort()
            return prefix + ", ".join(pairs)
        return re.sub(r"%([A-Za-z0-9_.]+)", lambda mm: "%" + ssa_map.get(mm.group(1), mm.group(1)), ln)

    out = [header]
    for lbl in visited:
        out.append(f"{lbl_map[lbl]}:")
        for ln in blocks[lbl]:
            out.append(rename_tokens(ln))
    out.append("}")
    return "\n".join(out)

ref_funcs, ref_raw, ref_meta = parse_ir(sys.argv[1])
gen_funcs, gen_raw, gen_meta = parse_ir(sys.argv[2])
ref_order = list(ref_funcs.keys())
gen_order = list(gen_funcs.keys())

if ref_order != gen_order:
    print(f"ERROR: function order/set mismatch! ref={len(ref_order)} gen={len(gen_order)}")
    print("Missing:", sorted(set(ref_order) - set(gen_order)))
    print("Extra:  ", sorted(set(gen_order) - set(ref_order)))
    sys.exit(1)

raw_exact = sum(1 for n in ref_order if ref_raw[n] == gen_raw[n])
norm_diffs = [n for n in ref_order if ref_funcs[n] != gen_funcs[n]]
ref_bw = sorted(v for v in ref_meta.values() if "branch_weights" in v)
gen_bw = sorted(v for v in gen_meta.values() if "branch_weights" in v)
assert ref_bw == gen_bw, f"branch_weights metadata mismatch: ref={ref_bw} gen={gen_bw}"

print(
    f"IR Gate: {len(ref_order) - len(norm_diffs)}/{len(ref_order)} CFG-isomorphic identical "
    f"({raw_exact}/{len(ref_order)} raw byte-identical), branch_weights={len(ref_bw)} exact match."
)
if norm_diffs:
    print(f"Remaining CFG-differing functions ({len(norm_diffs)}): {', '.join(norm_diffs)}")
    for name in norm_diffs[:10]:
        print(f"--- DIFF @{name} ---")
        for dl in difflib.unified_diff(
            ref_funcs[name].splitlines(),
            gen_funcs[name].splitlines(),
            fromfile=f"ref/@{name}",
            tofile=f"gen/@{name}",
            lineterm="",
        ):
            print(dl)
    sys.exit(1)
PY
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
