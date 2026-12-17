#!/usr/bin/env bash
# test-check-aot-profile-drift.sh - Zero-Python CI self-test harness for
#                                   scripts/check-aot-profile-drift.sh.
#
# Tests baseline pass, negative profile/CLI mutations, and live <llvmAot*>
# pragma fixtures (single method, stale/removed hints, narrowed target,
# bytecode-identical twins with conflicting unroll & intersected
# known_send_literals, stale known_send_literals, and pre-M7 profiles)
# using disposable mktemp copies of the image on Linux and macOS ARM64.
#
# Usage:
#   scripts/test-check-aot-profile-drift.sh \
#     --vm <path> \
#     --image <path> \
#     --profile <path>

set -euo pipefail
CDPATH=""

run_with_timeout() {
  local secs="$1"
  shift
  if command -v timeout >/dev/null 2>&1; then
    timeout "${secs}s" "$@"
  elif command -v gtimeout >/dev/null 2>&1; then
    gtimeout "${secs}s" "$@"
  elif command -v perl >/dev/null 2>&1; then
    perl -e 'alarm shift; exec @ARGV' "$secs" "$@"
  else
    "$@"
  fi
}

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
DRIFT_SCRIPT="$SCRIPT_DIR/check-aot-profile-drift.sh"

VM=""
IMAGE=""
PROFILE=""

usage() {
  cat <<'EOF'
Usage: test-check-aot-profile-drift.sh --vm <path> --image <path> --profile <path>

Options:
  --vm <path>        Path to LLVM-IR Pharo VM executable (required)
  --image <path>     Path to Pharo .image file (required)
  --profile <path>   Path to Pass 3 AOT profile JSON (required)
  -h, --help         Show this help
EOF
}

while [ $# -gt 0 ]; do
  case "$1" in
    --vm)
      [ $# -ge 2 ] || { echo "ERROR: --vm requires an argument" >&2; exit 2; }
      VM="$2"
      shift 2
      ;;
    --image)
      [ $# -ge 2 ] || { echo "ERROR: --image requires an argument" >&2; exit 2; }
      IMAGE="$2"
      shift 2
      ;;
    --profile)
      [ $# -ge 2 ] || { echo "ERROR: --profile requires an argument" >&2; exit 2; }
      PROFILE="$2"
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

if [ -z "$VM" ] || [ -z "$IMAGE" ] || [ -z "$PROFILE" ]; then
  echo "ERROR: --vm, --image, and --profile are required" >&2
  usage >&2
  exit 2
fi

if [ ! -f "$DRIFT_SCRIPT" ] || [ ! -r "$DRIFT_SCRIPT" ]; then
  echo "ERROR: check-aot-profile-drift.sh not found at: $DRIFT_SCRIPT" >&2
  exit 2
fi
if [ ! -f "$VM" ] || [ ! -x "$VM" ]; then
  echo "ERROR: VM binary not an executable file: $VM" >&2
  exit 2
fi
if [ ! -f "$IMAGE" ] || [ ! -r "$IMAGE" ]; then
  echo "ERROR: image not a readable file: $IMAGE" >&2
  exit 2
fi
if [ ! -f "$PROFILE" ] || [ ! -r "$PROFILE" ]; then
  echo "ERROR: profile JSON not a readable file: $PROFILE" >&2
  exit 2
fi

VM_ABS="$(cd "$(dirname "$VM")" && pwd)/$(basename "$VM")"
PROFILE_ABS="$(cd "$(dirname "$PROFILE")" && pwd)/$(basename "$PROFILE")"
IMG_DIR="$(cd "$(dirname "$IMAGE")" && pwd)"
IMG_BASE="$(basename "$IMAGE")"
IMG_STEM="${IMG_BASE%.image}"
IMAGE_ABS="$IMG_DIR/$IMG_BASE"

TMP_BASE="${TMPDIR:-/tmp}"
while [ "$TMP_BASE" != "/" ] && [ "${TMP_BASE%/}" != "$TMP_BASE" ]; do
  TMP_BASE="${TMP_BASE%/}"
done
if [ "$TMP_BASE" = "/" ]; then
  WORK_DIR="$(mktemp -d "/aot-drift-test.XXXXXX")"
else
  WORK_DIR="$(mktemp -d "$TMP_BASE/aot-drift-test.XXXXXX")"
fi
trap 'rm -rf "$WORK_DIR"; exit 130' INT
trap 'rm -rf "$WORK_DIR"; exit 143' TERM
trap 'rm -rf "$WORK_DIR"' EXIT

copy_disposable_image() {
  local dest_dir="$1"
  mkdir -p "$dest_dir"
  cp "$IMG_DIR/$IMG_BASE" "$dest_dir/$IMG_BASE"
  chmod u+w "$dest_dir/$IMG_BASE" 2>/dev/null || true
  if [ -f "$IMG_DIR/$IMG_STEM.changes" ]; then
    cp "$IMG_DIR/$IMG_STEM.changes" "$dest_dir/$IMG_STEM.changes"
    chmod u+w "$dest_dir/$IMG_STEM.changes" 2>/dev/null || true
  fi
  if [ -f "$IMG_DIR/pharo.version" ]; then
    cp "$IMG_DIR/pharo.version" "$dest_dir/pharo.version"
  fi
  for src_file in "$IMG_DIR"/*.sources; do
    if [ -f "$src_file" ]; then
      ln -s "$src_file" "$dest_dir/$(basename "$src_file")"
    fi
  done
}

TESTS_PASSED=0
TESTS_TOTAL=0

assert_case() {
  local name="$1"
  local want_rc="$2"
  local want_grep="$3"
  shift 3
  TESTS_TOTAL=$((TESTS_TOTAL + 1))
  local out_file="$WORK_DIR/case_${TESTS_TOTAL}.out"
  local got_rc=0
  "$@" >"$out_file" 2>&1 || got_rc=$?
  if [ "$got_rc" -ne "$want_rc" ]; then
    echo "FAIL [$name]: expected exit $want_rc, got $got_rc" >&2
    cat "$out_file" >&2
    exit 1
  fi
  if [ -n "$want_grep" ]; then
    if ! grep -Fq "$want_grep" "$out_file"; then
      echo "FAIL [$name]: expected output to contain '$want_grep'" >&2
      cat "$out_file" >&2
      exit 1
    fi
  fi
  TESTS_PASSED=$((TESTS_PASSED + 1))
  echo "PASS [$TESTS_PASSED] $name (rc=$got_rc)"
}

echo "=== [1/3] Baseline positive pass ==="
assert_case \
  "baseline --workload --check-pragmas --min-match-rate 95.0" \
  0 \
  "sum=78174 (expected=78174)" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$PROFILE_ABS" \
    --image "$IMAGE_ABS" \
    --workload --check-pragmas --min-match-rate 95.0

echo "=== [2/3] Negative profile & CLI mutations ==="
copy_disposable_image "$WORK_DIR/mut_gen"
cat > "$WORK_DIR/make_mutations.st" <<'SMALLTALK_MUT'
[
  | env profPath outDir prof methods flippedMethods deletedMethods foundTarget |
  env := OSEnvironment current.
  profPath := env at: 'TEST_PROFILE_PATH'.
  outDir := env at: 'TEST_OUT_DIR'.
  prof := STONJSON fromString: profPath asFileReference contents.
  methods := prof at: 'methods'.

  foundTarget := false.
  flippedMethods := methods collect: [ :e |
    | copy bc |
    copy := e copy.
    (copy at: 'name' ifAbsent: [ '' ]) = 'Integer>>#benchmark' ifTrue: [
      foundTarget := true.
      bc := (copy at: 'bytecodes') copy.
      bc at: 1 put: ((bc at: 1) bitXor: 1).
      copy at: 'bytecodes' put: bc ].
    copy ].
  foundTarget ifFalse: [ self error: 'Could not find Integer>>#benchmark in profile' ].
  (outDir , '/mut_flipped_bc.json') asFileReference writeStreamDo: [ :s |
    s nextPutAll: (STONJSON toString: (prof copy at: 'methods' put: flippedMethods; yourself)) ].

  deletedMethods := methods reject: [ :e |
    (e at: 'name' ifAbsent: [ '' ]) = 'Integer>>#benchmark' ].
  (outDir , '/mut_deleted_curated.json') asFileReference writeStreamDo: [ :s |
    s nextPutAll: (STONJSON toString: (prof copy at: 'methods' put: deletedMethods; yourself)) ].

  (outDir , '/mut_non_object_root.json') asFileReference writeStreamDo: [ :s |
    s nextPutAll: '[]' ].

  (outDir , '/mut_methods_null.json') asFileReference writeStreamDo: [ :s |
    s nextPutAll: '{"format_version":1,"methods":null}' ].

  Smalltalk snapshot: false andQuit: true
] on: Error do: [ :ex |
  Stdio stderr nextPutAll: 'MUT_GEN_ERROR: '; nextPutAll: ex description asString; lf; flush.
  Smalltalk exitFailure ].
SMALLTALK_MUT

(
  cd "$WORK_DIR/mut_gen"
  TEST_PROFILE_PATH="$PROFILE_ABS" TEST_OUT_DIR="$WORK_DIR" \
    run_with_timeout 120 "$VM_ABS" --headless "$WORK_DIR/mut_gen/$IMG_BASE" --no-default-preferences st "$WORK_DIR/make_mutations.st"
)

assert_case \
  "mutated flipped bytecode byte -> exit 1" \
  1 \
  "drift: Integer>>#benchmark" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/mut_flipped_bc.json" \
    --image "$IMAGE_ABS" \
    --min-match-rate 100

assert_case \
  "deleted curated entry with --min-match-rate 100 -> exit 1" \
  1 \
  "drift: Integer>>#benchmark" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/mut_deleted_curated.json" \
    --image "$IMAGE_ABS" \
    --min-match-rate 100

assert_case \
  "non-object JSON root -> exit 1" \
  1 \
  "profile JSON root must be an object" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/mut_non_object_root.json" \
    --image "$IMAGE_ABS"

assert_case \
  "methods: null -> exit 1" \
  1 \
  'profile JSON "methods" must be an array' \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/mut_methods_null.json" \
    --image "$IMAGE_ABS"

assert_case \
  "directory passed as --vm -> exit 2" \
  2 \
  "VM binary not an executable file" \
  bash "$DRIFT_SCRIPT" \
    --vm "$WORK_DIR" \
    --profile "$PROFILE_ABS" \
    --image "$IMAGE_ABS"

echo "=== [3/3] Live <llvmAot*> pragma fixture tests ==="

# Helper Smalltalk library prepended to each fixture builder
cat > "$WORK_DIR/fixture_helpers.st" <<'SMALLTALK_HELPERS'
| fnv1a64 hex64 buildBaseEntry writeProf findLitIdx |
fnv1a64 := [ :hdOop :bcArr |
  | h prime mask |
  h := 16rCBF29CE484222325.
  prime := 16r100000001B3.
  mask := 16rFFFFFFFFFFFFFFFF.
  0 to: 7 do: [ :i |
    h := ((h bitXor: ((hdOop bitShift: (i * -8)) bitAnd: 255)) * prime) bitAnd: mask ].
  0 to: 3 do: [ :i |
    h := ((h bitXor: ((bcArr size bitShift: (i * -8)) bitAnd: 255)) * prime) bitAnd: mask ].
  bcArr do: [ :b |
    h := ((h bitXor: b) * prime) bitAnd: mask ].
  h ].

hex64 := [ :val |
  | raw pad |
  raw := (val printStringBase: 16) asLowercase.
  pad := 16 - raw size.
  pad > 0
    ifTrue: [ '0x' , (String new: pad withAll: $0) , raw ]
    ifFalse: [ '0x' , raw ] ].

buildBaseEntry := [ :cls :m :idStr |
  | hdOop bcStart bc |
  hdOop := (((m header bitShift: 3) bitAnd: 16rFFFFFFFFFFFFFFFF) bitOr: 1).
  bcStart := (hdOop bitAnd: 16r3FFF8) + 16.
  bc := (m initialPC to: m endPC) collect: [ :pc | m at: pc ] as: Array.
  Dictionary new
    at: 'id' put: idStr;
    at: 'name' put: cls name asString , '>>#' , m selector asString;
    at: 'header_oop' put: (hex64 value: hdOop);
    at: 'num_args' put: m numArgs;
    at: 'num_temps' put: m numTemps;
    at: 'num_literals' put: m numLiterals;
    at: 'bc_start' put: bcStart;
    at: 'bc_len' put: bc size;
    at: 'fnv1a_64' put: (hex64 value: (fnv1a64 value: hdOop value: bc));
    at: 'bytecodes' put: bc;
    yourself ].

writeProf := [ :path :entries |
  | doc |
  doc := Dictionary new
    at: 'format_version' put: 1;
    at: 'methods' put: entries;
    yourself.
  path asFileReference writeStreamDo: [ :s |
    s nextPutAll: (STONJSON toString: doc) ] ].

findLitIdx := [ :m :sym |
  | maxLit found |
  maxLit := (m numLiterals - 2) max: 0.
  found := nil.
  1 to: maxLit do: [ :li |
    (m literalAt: li) == sym ifTrue: [ found := li - 1 ] ].
  found ifNil: [ self error: 'Literal not found: ' , sym asString ].
  found ].
SMALLTALK_HELPERS

# --- Fixture A: Single <llvmAot> method with unroll + vectorize + type + #min: ---
copy_disposable_image "$WORK_DIR/fix_single"
cat "$WORK_DIR/fixture_helpers.st" > "$WORK_DIR/setup_single.st"
cat >> "$WORK_DIR/setup_single.st" <<'SMALLTALK_SINGLE'
[
  | outDir cls m minIdx base spec exact preM7 wrongKsel nullKsel extraSpec |
  outDir := OSEnvironment current at: 'TEST_OUT_DIR'.
  cls := Smalltalk classInstaller make: [ :b |
    b name: #AotDriftSingleFixture; superclass: Object; package: 'AotDriftTest' ].
  cls compile: 'clampMin: x
	<llvmAot>
	<llvmAotUnroll: 4>
	<llvmAotVectorize>
	<llvmAotType: #x as: #SmallInteger>
	^ x min: 10'.
  m := cls >> #clampMin:.
  minIdx := findLitIdx value: m value: #min:.
  base := buildBaseEntry value: cls value: m value: 'm000_single'.
  spec := Dictionary new
    at: 'types' put: (Dictionary new at: '0' put: 'SmallInteger'; yourself);
    at: 'unroll' put: 4;
    at: 'vectorize' put: true;
    yourself.

  exact := base copy
    at: 'aot_target' put: 'all';
    at: 'sources' put: #( 'fixture' );
    at: 'specializations' put: { spec };
    at: 'known_send_literals' put: { { minIdx. 'min:' } };
    yourself.
  writeProf value: outDir , '/single_exact.json' value: { exact }.

  preM7 := exact copy.
  preM7 removeKey: 'known_send_literals'.
  writeProf value: outDir , '/single_pre_m7.json' value: { preM7 }.

  wrongKsel := exact copy
    at: 'known_send_literals' put: { { minIdx. 'max:' } };
    yourself.
  writeProf value: outDir , '/single_wrong_ksel.json' value: { wrongKsel }.

  nullKsel := exact copy
    at: 'known_send_literals' put: nil;
    yourself.
  writeProf value: outDir , '/single_null_ksel.json' value: { nullKsel }.

  extraSpec := exact copy
    at: 'specializations' put: {
      spec.
      (Dictionary new at: 'types' put: (Dictionary new at: '0' put: 'SmallFloat64'; yourself); yourself)
    };
    yourself.
  writeProf value: outDir , '/single_extra_spec.json' value: { extraSpec }.

  Smalltalk snapshot: true andQuit: true
] on: Error do: [ :ex |
  Stdio stderr nextPutAll: 'FIX_SINGLE_ERROR: '; nextPutAll: ex description asString; lf; flush.
  Smalltalk exitFailure ].
SMALLTALK_SINGLE

(
  cd "$WORK_DIR/fix_single"
  TEST_OUT_DIR="$WORK_DIR" \
    run_with_timeout 120 "$VM_ABS" --headless "$WORK_DIR/fix_single/$IMG_BASE" --no-default-preferences st "$WORK_DIR/setup_single.st"
)

assert_case \
  "pragma single method exact match -> exit 0 (1/1)" \
  0 \
  "pragma AOT match: 1/1" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/single_exact.json" \
    --image "$WORK_DIR/fix_single/$IMG_BASE" \
    --check-pragmas --min-match-rate 0

assert_case \
  "pragma pre-M7 profile omitting known_send_literals -> exit 0" \
  0 \
  "pragma AOT match: 1/1" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/single_pre_m7.json" \
    --image "$WORK_DIR/fix_single/$IMG_BASE" \
    --check-pragmas --min-match-rate 0

assert_case \
  "pragma stale/wrong known_send_literals -> exit 1" \
  1 \
  "known_send_literals mismatch" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/single_wrong_ksel.json" \
    --image "$WORK_DIR/fix_single/$IMG_BASE" \
    --check-pragmas --min-match-rate 0

assert_case \
  "pragma null known_send_literals -> exit 1" \
  1 \
  "malformed known_send_literals" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/single_null_ksel.json" \
    --image "$WORK_DIR/fix_single/$IMG_BASE" \
    --check-pragmas --min-match-rate 0

assert_case \
  "pragma extra specialization in single-source profile -> exit 1" \
  1 \
  "unexpected specializations in profile" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/single_extra_spec.json" \
    --image "$WORK_DIR/fix_single/$IMG_BASE" \
    --check-pragmas --min-match-rate 0

# --- Fixture B: Removed <llvmAotUnroll:>, <llvmAotVectorize>, <llvmAotType:as:> ---
copy_disposable_image "$WORK_DIR/fix_stale"
cat "$WORK_DIR/fixture_helpers.st" > "$WORK_DIR/setup_stale.st"
cat >> "$WORK_DIR/setup_stale.st" <<'SMALLTALK_STALE'
[
  | outDir cls m base staleUnroll staleVec staleSpec |
  outDir := OSEnvironment current at: 'TEST_OUT_DIR'.
  cls := Smalltalk classInstaller make: [ :b |
    b name: #AotDriftStaleFixture; superclass: Object; package: 'AotDriftTest' ].
  cls compile: 'plainClamp: x
	<llvmAot>
	^ x min: 10'.
  m := cls >> #plainClamp:.
  base := (buildBaseEntry value: cls value: m value: 'm000_stale')
    at: 'aot_target' put: 'all';
    at: 'sources' put: #( 'fixture' );
    yourself.

  staleUnroll := base copy at: 'aot_unroll' put: 4; yourself.
  writeProf value: outDir , '/stale_unroll.json' value: { staleUnroll }.

  staleVec := base copy at: 'aot_vectorize' put: true; yourself.
  writeProf value: outDir , '/stale_vec.json' value: { staleVec }.

  staleSpec := base copy
    at: 'specializations' put: {
      (Dictionary new at: 'types' put: (Dictionary new at: '0' put: 'SmallInteger'; yourself); yourself)
    };
    yourself.
  writeProf value: outDir , '/stale_spec.json' value: { staleSpec }.

  Smalltalk snapshot: true andQuit: true
] on: Error do: [ :ex |
  Stdio stderr nextPutAll: 'FIX_STALE_ERROR: '; nextPutAll: ex description asString; lf; flush.
  Smalltalk exitFailure ].
SMALLTALK_STALE

(
  cd "$WORK_DIR/fix_stale"
  TEST_OUT_DIR="$WORK_DIR" \
    run_with_timeout 120 "$VM_ABS" --headless "$WORK_DIR/fix_stale/$IMG_BASE" --no-default-preferences st "$WORK_DIR/setup_stale.st"
)

assert_case \
  "removed <llvmAotUnroll:> vs stale profile -> exit 1" \
  1 \
  "unexpected aot_unroll in profile" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/stale_unroll.json" \
    --image "$WORK_DIR/fix_stale/$IMG_BASE" \
    --check-pragmas --min-match-rate 0

assert_case \
  "removed <llvmAotVectorize> vs stale profile -> exit 1" \
  1 \
  "unexpected aot_vectorize in profile" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/stale_vec.json" \
    --image "$WORK_DIR/fix_stale/$IMG_BASE" \
    --check-pragmas --min-match-rate 0

assert_case \
  "removed <llvmAotType:as:> vs stale profile -> exit 1" \
  1 \
  "unexpected specializations in profile" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/stale_spec.json" \
    --image "$WORK_DIR/fix_stale/$IMG_BASE" \
    --check-pragmas --min-match-rate 0

# --- Fixture C: Narrowed <llvmAot: #wasm> against single-source vs multi-source "all" ---
copy_disposable_image "$WORK_DIR/fix_wasm"
cat "$WORK_DIR/fixture_helpers.st" > "$WORK_DIR/setup_wasm.st"
cat >> "$WORK_DIR/setup_wasm.st" <<'SMALLTALK_WASM'
[
  | outDir cls m base |
  outDir := OSEnvironment current at: 'TEST_OUT_DIR'.
  cls := Smalltalk classInstaller make: [ :b |
    b name: #AotDriftWasmFixture; superclass: Object; package: 'AotDriftTest' ].
  cls compile: 'wasmOnly: x
	<llvmAot: #wasm>
	^ x + 1'.
  m := cls >> #wasmOnly:.
  base := buildBaseEntry value: cls value: m value: 'm000_wasm'.

  writeProf value: outDir , '/wasm_stale_all.json' value: {
    base copy at: 'aot_target' put: 'all'; at: 'sources' put: #( 'fixture' ); yourself
  }.
  writeProf value: outDir , '/wasm_exact.json' value: {
    base copy at: 'aot_target' put: 'wasm'; at: 'sources' put: #( 'fixture' ); yourself
  }.
  writeProf value: outDir , '/wasm_multi_all.json' value: {
    base copy at: 'aot_target' put: 'all'; at: 'sources' put: #( 'p14' 'p15' ); yourself
  }.

  Smalltalk snapshot: true andQuit: true
] on: Error do: [ :ex |
  Stdio stderr nextPutAll: 'FIX_WASM_ERROR: '; nextPutAll: ex description asString; lf; flush.
  Smalltalk exitFailure ].
SMALLTALK_WASM

(
  cd "$WORK_DIR/fix_wasm"
  TEST_OUT_DIR="$WORK_DIR" \
    run_with_timeout 120 "$VM_ABS" --headless "$WORK_DIR/fix_wasm/$IMG_BASE" --no-default-preferences st "$WORK_DIR/setup_wasm.st"
)

assert_case \
  "narrowed <llvmAot: #wasm> vs single-source aot_target=all -> exit 1" \
  1 \
  "unexpected aot_target in profile" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/wasm_stale_all.json" \
    --image "$WORK_DIR/fix_wasm/$IMG_BASE" \
    --check-pragmas --min-match-rate 0

assert_case \
  "narrowed <llvmAot: #wasm> vs exact aot_target=wasm -> exit 0" \
  0 \
  "pragma AOT match: 1/1" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/wasm_exact.json" \
    --image "$WORK_DIR/fix_wasm/$IMG_BASE" \
    --check-pragmas --min-match-rate 0

assert_case \
  "narrowed <llvmAot: #wasm> vs multi-source aot_target=all -> exit 0" \
  0 \
  "pragma AOT match: 1/1" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/wasm_multi_all.json" \
    --image "$WORK_DIR/fix_wasm/$IMG_BASE" \
    --check-pragmas --min-match-rate 0

# --- Fixture D: Bytecode-identical twins with conflicting unroll & intersected known_send_literals ---
copy_disposable_image "$WORK_DIR/fix_twins"
cat "$WORK_DIR/fixture_helpers.st" > "$WORK_DIR/setup_twins.st"
cat >> "$WORK_DIR/setup_twins.st" <<'SMALLTALK_TWINS'
[
  | outDir clsA clsB mA mB bcA bcB xorIdxA xorIdxB minIdx base |
  outDir := OSEnvironment current at: 'TEST_OUT_DIR'.
  clsA := Smalltalk classInstaller make: [ :b |
    b name: #AotDriftTwinA; superclass: Object; package: 'AotDriftTest' ].
  clsB := Smalltalk classInstaller make: [ :b |
    b name: #AotDriftTwinB; superclass: Object; package: 'AotDriftTest' ].
  clsA compile: 'twinOp: x with: y
	<llvmAot>
	<llvmAotUnroll: 4>
	^ (x min: y) bitXor: y'.
  clsB compile: 'twinOp: x with: y
	<llvmAot>
	<llvmAotUnroll: 8>
	^ (x max: y) bitXor: y'.
  mA := clsA >> #twinOp:with:.
  mB := clsB >> #twinOp:with:.
  bcA := (mA initialPC to: mA endPC) collect: [ :pc | mA at: pc ] as: Array.
  bcB := (mB initialPC to: mB endPC) collect: [ :pc | mB at: pc ] as: Array.
  (mA header = mB header and: [ bcA = bcB ]) ifFalse: [
    self error: 'Twin fixture methods did not compile to identical header/bytecode' ].
  minIdx := findLitIdx value: mA value: #min:.
  xorIdxA := findLitIdx value: mA value: #bitXor:.
  xorIdxB := findLitIdx value: mB value: #bitXor:.
  (xorIdxA = 1 and: [ xorIdxB = 1 ]) ifFalse: [
    self error: 'Expected #bitXor: at literal index 1 in both twins' ].

  base := (buildBaseEntry value: clsA value: mA value: 'm000_twins')
    at: 'aot_target' put: 'all';
    at: 'sources' put: #( 'fixture' );
    yourself.

  writeProf value: outDir , '/twins_merged.json' value: {
    base copy at: 'known_send_literals' put: { { 1. 'bitXor:' } }; yourself
  }.
  writeProf value: outDir , '/twins_stale_unroll.json' value: {
    base copy
      at: 'aot_unroll' put: 4;
      at: 'known_send_literals' put: { { 1. 'bitXor:' } };
      yourself
  }.
  writeProf value: outDir , '/twins_bad_ksel.json' value: {
    base copy
      at: 'known_send_literals' put: { { minIdx. 'min:' }. { 1. 'bitXor:' } };
      yourself
  }.

  Smalltalk snapshot: true andQuit: true
] on: Error do: [ :ex |
  Stdio stderr nextPutAll: 'FIX_TWINS_ERROR: '; nextPutAll: ex description asString; lf; flush.
  Smalltalk exitFailure ].
SMALLTALK_TWINS

(
  cd "$WORK_DIR/fix_twins"
  TEST_OUT_DIR="$WORK_DIR" \
    run_with_timeout 120 "$VM_ABS" --headless "$WORK_DIR/fix_twins/$IMG_BASE" --no-default-preferences st "$WORK_DIR/setup_twins.st"
)

assert_case \
  "bytecode-identical twins merged (conflict-dropped unroll, intersected known_send_literals) -> exit 0" \
  0 \
  "pragma AOT match: 1/1" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/twins_merged.json" \
    --image "$WORK_DIR/fix_twins/$IMG_BASE" \
    --check-pragmas --min-match-rate 0

assert_case \
  "bytecode-identical twins with stale aot_unroll in profile -> exit 1" \
  1 \
  "unexpected aot_unroll in profile" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/twins_stale_unroll.json" \
    --image "$WORK_DIR/fix_twins/$IMG_BASE" \
    --check-pragmas --min-match-rate 0

assert_case \
  "bytecode-identical twins with non-intersected known_send_literals -> exit 1" \
  1 \
  "known_send_literals mismatch" \
  bash "$DRIFT_SCRIPT" \
    --vm "$VM_ABS" \
    --profile "$WORK_DIR/twins_bad_ksel.json" \
    --image "$WORK_DIR/fix_twins/$IMG_BASE" \
    --check-pragmas --min-match-rate 0

echo "ALL $TESTS_PASSED/$TESTS_TOTAL check-aot-profile-drift.sh tests PASSED!"
