#!/usr/bin/env bash
# check-aot-profile-drift.sh - Zero-Python, Pharo-native Pass 3 AOT profile drift
#                              & runtime workload verification gate.
#
# Operates on a disposable mktemp copy of the image (never mutates the original
# image) and runs directly on Linux and macOS ARM64 with POSIX utilities only.
#
# Usage:
#   scripts/check-aot-profile-drift.sh \
#     --vm <path> \
#     --profile <path> \
#     --image <path> \
#     [--min-match-rate 95.0] \
#     [--min-workload-matches 1] \
#     [--workload] \
#     [--check-pragmas]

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

VM=""
PROFILE=""
IMAGE=""
MIN_MATCH_RATE="95.0"
MIN_WORKLOAD_MATCHES="1"
RUN_WORKLOAD="0"
CHECK_PRAGMAS="0"

usage() {
  cat <<'EOF'
Usage: check-aot-profile-drift.sh --vm <path> --profile <path> --image <path> [options]

Options:
  --vm <path>                   Path to LLVM-IR Pharo VM executable (required)
  --profile <path>              Path to Pass 3 AOT profile JSON (required)
  --image <path>                Path to Pharo .image file (required)
  --min-match-rate <pct>        Minimum static curated match percentage (default: 95.0)
  --min-workload-matches <n>    Minimum live Pass 3 AOT matches for --workload (default: 1)
  --workload                    Run LLVMIR_AOT_STATS=1 workload probe and verify sum=78174
  --check-pragmas               Audit all <llvmAot>/<llvmAot:> pragma methods against profile
  -h, --help                    Show this help
EOF
}

while [ $# -gt 0 ]; do
  case "$1" in
    --vm)
      [ $# -ge 2 ] || { echo "ERROR: --vm requires an argument" >&2; exit 2; }
      VM="$2"
      shift 2
      ;;
    --profile)
      [ $# -ge 2 ] || { echo "ERROR: --profile requires an argument" >&2; exit 2; }
      PROFILE="$2"
      shift 2
      ;;
    --image)
      [ $# -ge 2 ] || { echo "ERROR: --image requires an argument" >&2; exit 2; }
      IMAGE="$2"
      shift 2
      ;;
    --min-match-rate)
      [ $# -ge 2 ] || { echo "ERROR: --min-match-rate requires an argument" >&2; exit 2; }
      MIN_MATCH_RATE="$2"
      shift 2
      ;;
    --min-workload-matches)
      [ $# -ge 2 ] || { echo "ERROR: --min-workload-matches requires an argument" >&2; exit 2; }
      MIN_WORKLOAD_MATCHES="$2"
      shift 2
      ;;
    --workload)
      RUN_WORKLOAD="1"
      shift
      ;;
    --check-pragmas)
      CHECK_PRAGMAS="1"
      shift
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

if [ -z "$VM" ] || [ -z "$PROFILE" ] || [ -z "$IMAGE" ]; then
  echo "ERROR: --vm, --profile, and --image are required" >&2
  usage >&2
  exit 2
fi

if [ ! -f "$VM" ] || [ ! -x "$VM" ]; then
  echo "ERROR: VM binary not an executable file: $VM" >&2
  exit 2
fi
if [ ! -f "$PROFILE" ] || [ ! -r "$PROFILE" ]; then
  echo "ERROR: profile JSON not a readable file: $PROFILE" >&2
  exit 2
fi
if [ ! -f "$IMAGE" ] || [ ! -r "$IMAGE" ]; then
  echo "ERROR: image not a readable file: $IMAGE" >&2
  exit 2
fi

if ! printf '%s\n' "$MIN_MATCH_RATE" | grep -Eq '^[0-9]+(\.[0-9]+)?$'; then
  echo "ERROR: --min-match-rate must be a non-negative number, got: $MIN_MATCH_RATE" >&2
  exit 2
fi
if ! printf '%s\n' "$MIN_WORKLOAD_MATCHES" | grep -Eq '^[0-9]+$'; then
  echo "ERROR: --min-workload-matches must be a non-negative integer, got: $MIN_WORKLOAD_MATCHES" >&2
  exit 2
fi

VM_ABS="$(cd "$(dirname "$VM")" && pwd)/$(basename "$VM")"
PROFILE_ABS="$(cd "$(dirname "$PROFILE")" && pwd)/$(basename "$PROFILE")"
IMG_DIR="$(cd "$(dirname "$IMAGE")" && pwd)"
IMG_BASE="$(basename "$IMAGE")"
IMG_STEM="${IMG_BASE%.image}"

TMP_BASE="${TMPDIR:-/tmp}"
while [ "$TMP_BASE" != "/" ] && [ "${TMP_BASE%/}" != "$TMP_BASE" ]; do
  TMP_BASE="${TMP_BASE%/}"
done
if [ "$TMP_BASE" = "/" ]; then
  WORK_DIR="$(mktemp -d "/aot-drift.XXXXXX")"
else
  WORK_DIR="$(mktemp -d "$TMP_BASE/aot-drift.XXXXXX")"
fi
trap 'rm -rf "$WORK_DIR"; exit 130' INT
trap 'rm -rf "$WORK_DIR"; exit 143' TERM
trap 'rm -rf "$WORK_DIR"' EXIT

# Prepare disposable copy of the image (original image & .changes are never mutated)
cp "$IMG_DIR/$IMG_BASE" "$WORK_DIR/$IMG_BASE"
chmod u+w "$WORK_DIR/$IMG_BASE" 2>/dev/null || true
if [ -f "$IMG_DIR/$IMG_STEM.changes" ]; then
  cp "$IMG_DIR/$IMG_STEM.changes" "$WORK_DIR/$IMG_STEM.changes"
  chmod u+w "$WORK_DIR/$IMG_STEM.changes" 2>/dev/null || true
fi
if [ -f "$IMG_DIR/pharo.version" ]; then
  cp "$IMG_DIR/pharo.version" "$WORK_DIR/pharo.version"
fi
for src_file in "$IMG_DIR"/*.sources; do
  if [ -f "$src_file" ]; then
    ln -s "$src_file" "$WORK_DIR/$(basename "$src_file")"
  fi
done

IMG_COPY="$WORK_DIR/$IMG_BASE"

cat > "$WORK_DIR/audit.st" <<'SMALLTALK_AUDIT'
| out errOut |

out := Stdio stdout.
errOut := Stdio stderr.

[
| env profilePath minMatchRate checkPragmas profile methods byKey
  fnv1a64 hex64 normHex64 isSeqList knownSels knownSelStrs
  extractKnownSendLiterals checkKnownSendLiterals
  supportedOps validateSistaV1 extractMethod schemaErrors kselMismatches
  curatedSpecs seen curatedTotal curatedMatched curatedUniqueKeys curatedDrifted
  curatedRate failed |

env := OSEnvironment current.
profilePath := env at: 'AOT_PROFILE_PATH'.
minMatchRate := (env at: 'AOT_MIN_MATCH_RATE') asNumber.
checkPragmas := (env at: 'AOT_CHECK_PRAGMAS') = '1'.
failed := false.
schemaErrors := OrderedCollection new.
kselMismatches := OrderedCollection new.

isSeqList := [ :obj |
  obj notNil and: [ obj isCollection and: [ obj isSequenceable and: [ obj isString not ] ] ] ].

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

normHex64 := [ :val |
  val isNil
    ifTrue: [ nil ]
    ifFalse: [
      val isInteger
        ifTrue: [
          (val >= 0 and: [ val <= 16rFFFFFFFFFFFFFFFF ])
            ifTrue: [ hex64 value: val ]
            ifFalse: [ nil ] ]
        ifFalse: [
          val isString
            ifTrue: [
              | s pad |
              s := val asString trimBoth asLowercase.
              (s beginsWith: '0x') ifTrue: [ s := s copyFrom: 3 to: s size ].
              (s isEmpty or: [ s size > 16 or: [
                (s allSatisfy: [ :ch | (ch between: $0 and: $9) or: [ ch between: $a and: $f ] ]) not ] ])
                ifTrue: [ nil ]
                ifFalse: [
                  pad := 16 - s size.
                  pad > 0
                    ifTrue: [ '0x' , (String new: pad withAll: $0) , s ]
                    ifFalse: [ '0x' , s ] ] ]
            ifFalse: [ nil ] ] ] ].

knownSels := #( #'byteAt:' #'basicAt:' #'basicAt:put:' #'byteAt:put:' #'bitXor:' #'min:' #'max:' #'between:and:' #'sqrt' #'squared' #'asFloat' ).
knownSelStrs := knownSels collect: [ :s | s asString ].

extractKnownSendLiterals := [ :m |
  | maxLit ksels |
  maxLit := (m numLiterals - 2) max: 0.
  ksels := Set new.
  1 to: maxLit do: [ :li |
    | lit |
    lit := m literalAt: li.
    (lit isSymbol and: [ knownSels identityIncludes: lit ]) ifTrue: [
      ksels add: { li - 1. lit asString } ] ].
  ksels ].

checkKnownSendLiterals := [ :liveSet :maxLit :entry |
  (entry includesKey: 'known_send_literals')
    ifFalse: [ nil ]
    ifTrue: [
      | haveKsels seenIdx malformed subsetOk |
      haveKsels := entry at: 'known_send_literals' ifAbsent: [ nil ].
      seenIdx := Dictionary new.
      malformed := (isSeqList value: haveKsels) not.
      subsetOk := true.
      malformed ifFalse: [
        haveKsels do: [ :pair |
          malformed ifFalse: [
            ((isSeqList value: pair)
              and: [ pair size = 2
              and: [ | idx sel |
                idx := pair first.
                sel := pair second.
                idx isInteger
                  and: [ idx >= 0
                  and: [ idx < maxLit
                  and: [ sel isString
                  and: [ (knownSelStrs includes: sel)
                  and: [ (seenIdx at: idx ifAbsent: [ sel ]) = sel
                  and: [ seenIdx at: idx put: sel. true ] ] ] ] ] ] ] ])
              ifFalse: [ malformed := true ]
              ifTrue: [
                (liveSet includes: { pair first. pair second })
                  ifFalse: [ subsetOk := false ] ] ] ] ].
      malformed
        ifTrue: [ 'malformed known_send_literals' ]
        ifFalse: [
          subsetOk
            ifTrue: [ nil ]
            ifFalse: [ 'known_send_literals mismatch' ] ] ] ].

supportedOps := Set new.
0 to: 83 do: [ :op | supportedOps add: op ].
88 to: 92 do: [ :op | supportedOps add: op ].
supportedOps add: 95.
96 to: 175 do: [ :op | supportedOps add: op ].
176 to: 216 do: [ :op | supportedOps add: op ].
#( 226 227 228 229 231 232 233 234 235 237 238 239 240 242 243 245 249 251 252 253 )
  do: [ :op | supportedOps add: op ].

validateSistaV1 := [ :bc |
  | n pc err |
  n := bc size.
  err := nil.
  (n = 0 or: [ n > 1024 ])
    ifTrue: [ err := 'len=' , n asString ]
    ifFalse: [
      pc := 1.
      [ pc <= n and: [ err isNil ] ] whileTrue: [
        | extA extB hasExtA hasExtB op blen |
        extA := 0.
        extB := 0.
        hasExtA := false.
        hasExtB := false.
        [ pc <= n and: [ err isNil and: [ (bc at: pc) = 224 or: [ (bc at: pc) = 225 ] ] ] ] whileTrue: [
          pc + 1 > n
            ifTrue: [ err := 'truncated ext' ]
            ifFalse: [
              (bc at: pc) = 224
                ifTrue: [
                  extA := (extA bitShift: 8) bitOr: (bc at: pc + 1).
                  hasExtA := true ]
                ifFalse: [
                  | b1 |
                  b1 := bc at: pc + 1.
                  (hasExtB not and: [ b1 >= 128 ]) ifTrue: [ b1 := b1 - 256 ].
                  extB := (extB bitShift: 8) + b1.
                  hasExtB := true ].
              pc := pc + 2 ] ].
        err isNil ifTrue: [
          pc > n
            ifTrue: [ err := 'dangling ext' ]
            ifFalse: [
              op := bc at: pc.
              op < 224
                ifTrue: [ blen := 1 ]
                ifFalse: [
                  op < 248
                    ifTrue: [
                      pc + 1 > n ifTrue: [ err := 'truncated 2-byte' ].
                      blen := 2 ]
                    ifFalse: [
                      pc + 2 > n ifTrue: [ err := 'truncated 3-byte' ].
                      blen := 3 ] ].
              err isNil ifTrue: [
                (supportedOps includes: op)
                  ifFalse: [ err := 'unsupported op ' , op asString ]
                  ifTrue: [
                    (hasExtA and: [ (#( 226 227 228 233 234 240 243 ) includes: op) not ])
                      ifTrue: [ err := 'extA on op ' , op asString ].
                    (err isNil and: [ hasExtB and: [ (#( 232 234 237 238 239 ) includes: op) not ] ])
                      ifTrue: [ err := 'extB on op ' , op asString ].
                    (err isNil and: [ hasExtB and: [ op = 234 and: [ extB < 0 or: [ extB > 31 ] ] ] ])
                      ifTrue: [ err := 'extB out of range on op 234' ] ] ].
              pc := pc + blen ] ] ] ].
  err ].

extractMethod := [ :cls :m |
  | name hdOop hdHex bcStart bc hashHex reason |
  name := cls name asString , '>>#' , m selector asString.
  reason := nil.
  m primitive = 0
    ifFalse: [ reason := 'primitive ' , m primitive asString ].
  (reason isNil and: [ (m basicSize - m endPC) ~= 5 ])
    ifTrue: [ reason := 'non-5-byte trailer' ].
  reason isNil ifTrue: [
    hdOop := (((m header bitShift: 3) bitAnd: 16rFFFFFFFFFFFFFFFF) bitOr: 1).
    bcStart := (hdOop bitAnd: 16r3FFF8) + 16.
    bcStart = (m initialPC + 7)
      ifFalse: [ reason := 'bc_start mismatch' ]
      ifTrue: [
        ((hdOop bitShift: -63) = 1 and: [ (hdOop bitAnd: 16r80000) = 0 ])
          ifFalse: [ reason := 'not pure Smalltalk SistaV1' ]
          ifTrue: [
            bc := (m initialPC to: m endPC) collect: [ :pc | m at: pc ] as: Array.
            reason := validateSistaV1 value: bc.
            reason isNil ifTrue: [
              hdHex := hex64 value: hdOop.
              hashHex := hex64 value: (fnv1a64 value: hdOop value: bc) ] ] ] ].
  Dictionary new
    at: #name put: name;
    at: #reason put: reason;
    at: #header_oop put: hdHex;
    at: #bc_len put: (bc ifNil: [ 0 ] ifNotNil: [ bc size ]);
    at: #fnv1a_64 put: hashHex;
    at: #bytecodes put: bc;
    yourself ].

profile := STONJSON fromString: profilePath asFileReference contents.
profile isDictionary ifFalse: [
  self error: 'profile JSON root must be an object' ].
(profile includesKey: 'methods') ifFalse: [
  self error: 'profile JSON missing "methods" array' ].
methods := profile at: 'methods' ifAbsent: [ nil ].
(isSeqList value: methods) ifFalse: [
  self error: 'profile JSON "methods" must be an array' ].

byKey := Dictionary new.
methods do: [ :entry |
  | rawHd normHd rawBc bcArr eName |
  entry isDictionary ifFalse: [
    self error: 'profile JSON method entry must be an object' ].
  eName := (entry at: 'name' ifAbsent: [ nil ]) ifNil: [ '<unnamed>' ] ifNotNil: [ :v | v asString ].
  rawHd := entry at: 'header_oop' ifAbsent: [ nil ].
  normHd := normHex64 value: rawHd.
  normHd ifNil: [
    self error: 'profile JSON method entry has invalid or missing header_oop: ' , eName ].
  rawBc := entry at: 'bytecodes' ifAbsent: [ nil ].
  (isSeqList value: rawBc) ifFalse: [
    self error: 'profile JSON method entry has invalid or missing bytecodes: ' , eName ].
  bcArr := rawBc asArray.
  (bcArr isEmpty or: [ (bcArr allSatisfy: [ :b | b isInteger and: [ b >= 0 and: [ b <= 255 ] ] ]) not ]) ifTrue: [
    schemaErrors add: eName , ': invalid bytecodes array' ].
  (entry includesKey: 'aot_target') ifTrue: [
    | rawTgt |
    rawTgt := entry at: 'aot_target' ifAbsent: [ nil ].
    (rawTgt isString and: [ #( 'all' 'native' 'wasm' ) includes: rawTgt ]) ifFalse: [
      schemaErrors add: eName , ': invalid aot_target ' , rawTgt printString ] ].
  (entry includesKey: 'aot_unroll') ifTrue: [
    | rawU |
    rawU := entry at: 'aot_unroll' ifAbsent: [ nil ].
    (rawU isInteger and: [ rawU >= 1 and: [ rawU <= 32 ] ]) ifFalse: [
      schemaErrors add: eName , ': invalid aot_unroll ' , rawU printString ] ].
  (entry includesKey: 'aot_vectorize') ifTrue: [
    | rawV |
    rawV := entry at: 'aot_vectorize' ifAbsent: [ nil ].
    (rawV == true or: [ rawV == false ]) ifFalse: [
      schemaErrors add: eName , ': invalid aot_vectorize ' , rawV printString ] ].
  (entry includesKey: 'specializations') ifTrue: [
    | rawSpecs |
    rawSpecs := entry at: 'specializations' ifAbsent: [ nil ].
    (isSeqList value: rawSpecs)
      ifFalse: [ schemaErrors add: eName , ': invalid specializations (must be array)' ]
      ifTrue: [
        rawSpecs do: [ :sp |
          (sp isDictionary and: [
            | spTypes |
            spTypes := sp at: 'types' ifAbsent: [ nil ].
            spTypes isDictionary and: [ spTypes notEmpty ] ])
            ifFalse: [ schemaErrors add: eName , ': malformed specialization entry' ] ] ] ].
  (entry includesKey: 'known_send_literals') ifTrue: [
    | rawKsels seenK kOk |
    rawKsels := entry at: 'known_send_literals' ifAbsent: [ nil ].
    seenK := Dictionary new.
    kOk := (isSeqList value: rawKsels) and: [
      rawKsels allSatisfy: [ :pair |
        (isSeqList value: pair)
          and: [ pair size = 2
          and: [ | idx sel |
            idx := pair first.
            sel := pair second.
            idx isInteger
              and: [ idx >= 0
              and: [ sel isString
              and: [ (knownSelStrs includes: sel)
              and: [ (seenK at: idx ifAbsent: [ sel ]) = sel
              and: [ seenK at: idx put: sel. true ] ] ] ] ] ] ] ] ].
    kOk ifFalse: [
      schemaErrors add: eName , ': malformed known_send_literals' ] ].
  byKey at: { normHd. bcArr } ifAbsentPut: [ entry ] ].

curatedSpecs := #(
  (Integer false benchmark)
  (Integer false benchFib)
  (Integer false timesRepeat:)
  (Integer false gcd:)
  (Number false to:do:)
  (Number false asPoint)
  (Number false abs)
  (Number false negated)
  (Magnitude false max:)
  (Magnitude false min:)
  (Magnitude false min:max:)
  (Magnitude false between:and:)
  (SmallInteger false maxVal)
  (SmallInteger false gcd:)
  (SmallInteger false hashMultiply)
  (Float false abs)
  (Float false negated)
  (Object false #'=')
  (Object false #'~=')
  (Object false yourself)
  (Object false isNil)
  (Object false notNil)
  (Object false isPoint)
  (Object false ifNil:)
  (Object false ifNotNil:)
  (UndefinedObject false isNil)
  (UndefinedObject false notNil)
  (UndefinedObject false ifNil:)
  (UndefinedObject false ifNotNil:)
  (True false not)
  (False false not)
  (Character false #'<')
  (Character false #'>')
  (Character false #'<=')
  (Character false #'>=')
  (Character false isDigit)
  (Character false isLetter)
  (Character false isSeparator)
  (Character false isAlphaNumeric)
  (Character false isUppercase)
  (Character false isLowercase)
  (Character false asLowercase)
  (Character false asUppercase)
  (Character false hash)
  (Point false #'+')
  (Point false #'-')
  (Point false #'*')
  (Point false #'/')
  (Point false #'=')
  (Point false #'<')
  (Point false #'<=')
  (Point false #'>')
  (Point false #'>=')
  (Point false max:)
  (Point false min:)
  (Point false abs)
  (Point false negated)
  (Point false rounded)
  (Point false truncated)
  (Point false setX:setY:)
  (Point false corner:)
  (Point false extent:)
  (Point false isPoint)
  (Point false asMargin)
  (Point false dotProduct:)
  (Point false hash)
  (Point false isZero)
  (Point true x:y:)
  (Rectangle false setOrigin:corner:)
  (Rectangle false setPoint:point:)
  (Rectangle false left)
  (Rectangle false right)
  (Rectangle false top)
  (Rectangle false bottom)
  (Number false asMargin)
  (Margin true fromNumber:)
  (Margin true fromPoint:)
  (Margin false fromPoint:)
  (Margin false expandRectangle:)
  (Margin false insetRectangle:)
  (Rectangle true left:right:top:bottom:)
  (Rectangle false width)
  (Rectangle false height)
  (Rectangle false extent)
  (Rectangle false containsPoint:)
  (Rectangle false intersects:)
  (Rectangle false intersect:)
  (Rectangle false merge:)
  (Rectangle false translateBy:)
  (Rectangle false insetBy:)
  (Rectangle false expandBy:)
  (Rectangle false #'=')
  (Rectangle true origin:corner:)
  (Rectangle true origin:extent:)
  (Association true key:value:)
  (Association false key:value:)
  (Association false value:)
  (Association false #'=')
  (HashedCollection false findElementOrNil:)
  (HashedCollection false fullCheck)
  (HashedCollection false atNewIndex:put:)
  (Dictionary false scanFor:)
  (Dictionary false at:)
  (Dictionary false at:ifAbsent:)
  (Dictionary false at:ifPresent:)
  (Dictionary false at:ifAbsentPut:)
  (Dictionary false at:put:)
  (Dictionary false includesKey:)
  (Dictionary false associationsDo:)
  (Dictionary false keysAndValuesDo:)
  (Dictionary false valuesDo:)
  (Dictionary false do:)
  (IdentityDictionary false scanFor:)
  (Set false scanFor:)
  (Set false includes:)
  (Set false add:)
  (Set false do:)
  (Collection false inject:into:)
  (SequenceableCollection false atAllPut:)
  (SequenceableCollection false from:to:put:)
  (SequenceableCollection false do:)
  (SequenceableCollection false doWithIndex:)
  (SequenceableCollection false withIndexDo:)
  (SequenceableCollection false collect:)
  (SequenceableCollection false inject:into:)
  (SequenceableCollection false indexOf:startingAt:ifAbsent:)
  (SequenceableCollection false includes:)
  (SequenceableCollection false first)
  (SequenceableCollection false last)
  (SequenceableCollection false isEmpty)
  (SequenceableCollection false copyFrom:to:)
  (SequenceableCollection false #'=')
  (OrderedCollection false addLast:)
  (OrderedCollection false add:)
  (OrderedCollection false at:)
  (OrderedCollection false at:put:)
  (OrderedCollection false size)
  (OrderedCollection false do:)
  (OrderedCollection false isEmpty)
  (OrderedCollection false resetTo:)
  (Interval false do:)
  (Interval false size)
  (Interval false at:)
  (String false #'=')
  (String false beginsWith:)
  (String false endsWith:)
  (String false findString:startingAt:caseSensitive:)
  (String false indexOf:startingAt:ifAbsent:)
  (ByteString false #'=')
  (ByteString false hash)
  (ByteSymbol false #'=')
  (PositionableStream false atEnd)
  (PositionableStream false peek)
  (PositionableStream false position:)
  (ReadStream false next)
  (WriteStream false nextPut:)
  (WriteStream false nextPutAll:)
  (WriteStream false contents)
  (BlBounds false left:top:right:bottom:)
  (BlBounds false origin:extent:)
  (BlBounds false origin:corner:)
  (BlBounds false width)
  (BlBounds false height)
  (BlBounds false extent)
  (BlBounds false origin)
  (BlBounds false corner)
  (BlBounds false translateBy:)
  (BlBounds false translateX:Y:)
  (BlBounds false expandBy:)
  (BlBounds false expandByNumber:)
  (BlBounds false expandByPoint:)
  (BlBounds false expandByMargin:)
  (BlBounds false insetBy:)
  (BlBounds false merge:)
  (BlBounds false intersect:)
  (BlBounds false intersects:)
  (BlBounds false containsPoint:)
  (BlBounds false asRectangle)
  (BlBounds false bounds:)
  (BlBounds false #'=')
  (BlInsets false width)
  (BlInsets false height)
  (BlInsets false expand:)
  (BlInsets false inset:)
  (BlInsets false top:right:bottom:left:)
  (BlMatrix2D false transformBounds:)
  (BlMatrix2D false transformX:Y:)
  (BlMatrix2D false transformPoint:)
  (BlMatrix2D false multiplyBy:)
  (BlMatrix2D false translateByX:Y:)
  (BlMatrix2D false scaleByX:Y:)
  (BlMatrix2D false isIdentity)
  (BlMatrix2D false isPureTranslation)
  (BlMeasurementSpec false sizeFor:maxSize:)
  (BlMeasurementSpec false isExact)
  (BlMeasurementSpec false isAtMost)
  (BlMeasurementSpec false isUnspecified)
  (BlMeasurementSpec false #'=')
  (BlChildrenArray false do:)
  (BlElement false childrenDo:)
  (BlElement false hasChildren)
  (BlElement false isAttachedToSceneGraph)
  (BlElement false styles)
  (BlElement false userData)
  (BlElement false position)
  (BlElement false extent)
  (BlElement false width)
  (BlElement false height)
  (PharoGToolkitParagraph false measureLineWidth:)
  (PharoGToolkitParagraph false computeLines)
).

seen := IdentitySet new.
curatedTotal := 0.
curatedMatched := 0.
curatedUniqueKeys := Set new.
curatedDrifted := OrderedCollection new.

curatedSpecs do: [ :sp |
  | cls m rec key entry exactOk |
  cls := Smalltalk at: sp first ifAbsent: [ nil ].
  cls ifNotNil: [
    sp second ifTrue: [ cls := cls class ].
    m := cls compiledMethodAt: sp third ifAbsent: [ nil ].
    (m notNil and: [ m primitive = 0 and: [ (seen includes: m) not ] ]) ifTrue: [
      seen add: m.
      rec := extractMethod value: cls value: m.
      (rec at: #reason) isNil ifTrue: [
        curatedTotal := curatedTotal + 1.
        key := { rec at: #header_oop. rec at: #bytecodes }.
        entry := byKey at: key ifAbsent: [ nil ].
        exactOk := entry notNil and: [
          | entryHd entryBcLen entryHash entryBc kselErr kselOk |
          entryHd := normHex64 value: (entry at: 'header_oop' ifAbsent: [ nil ]).
          entryBcLen := entry at: 'bc_len' ifAbsent: [ nil ].
          entryHash := normHex64 value: (entry at: 'fnv1a_64' ifAbsent: [ nil ]).
          entryBc := entry at: 'bytecodes' ifAbsent: [ nil ].
          kselErr := checkKnownSendLiterals
            value: (extractKnownSendLiterals value: m)
            value: ((m numLiterals - 2) max: 0)
            value: entry.
          kselOk := kselErr isNil.
          kselOk ifFalse: [ kselMismatches add: (rec at: #name) , ' (' , kselErr , ')' ].
          entryHd = (rec at: #header_oop)
            and: [ entryBcLen = (rec at: #bc_len)
            and: [ entryHash = (rec at: #fnv1a_64)
            and: [ (isSeqList value: entryBc)
            and: [ entryBc asArray = (rec at: #bytecodes)
            and: [ kselOk ] ] ] ] ] ].
        exactOk
          ifTrue: [
            curatedMatched := curatedMatched + 1.
            curatedUniqueKeys add: key ]
          ifFalse: [ curatedDrifted add: rec ] ] ] ] ].

curatedRate := curatedTotal > 0
  ifTrue: [ 100.0 * curatedMatched / curatedTotal ]
  ifFalse: [ 0.0 ].

out
  nextPutAll: '[drift] static curated AOT match: ';
  print: curatedMatched; nextPut: $/; print: curatedTotal;
  nextPutAll: ' ('; nextPutAll: (curatedRate printShowingDecimalPlaces: 2); nextPutAll: '%)';
  nextPutAll: ' | unique_keys='; print: curatedUniqueKeys size;
  nextPutAll: ' | drifted/new: '; print: curatedDrifted size;
  nextPutAll: ' | profile_slots='; print: byKey size; lf.
(curatedDrifted first: (15 min: curatedDrifted size)) do: [ :d |
  out
    nextPutAll: '    drift: '; nextPutAll: (d at: #name);
    nextPutAll: ' (bc_len='; print: (d at: #bc_len);
    nextPutAll: ', fnv1a_64='; nextPutAll: (d at: #fnv1a_64); nextPut: $); lf ].
curatedDrifted size > 15 ifTrue: [
  out nextPutAll: '    ... and '; print: curatedDrifted size - 15; nextPutAll: ' more'; lf ].

curatedTotal = 0 ifTrue: [
  errOut nextPutAll: 'FAIL: extracted 0 curated methods from image'; lf.
  failed := true ].
(curatedTotal > 0 and: [ curatedRate < minMatchRate ]) ifTrue: [
  errOut
    nextPutAll: 'FAIL: static curated match rate ';
    nextPutAll: (curatedRate printShowingDecimalPlaces: 2);
    nextPutAll: '% < min threshold ';
    nextPutAll: (minMatchRate printShowingDecimalPlaces: 2);
    nextPut: $%; lf.
  failed := true ].
kselMismatches notEmpty ifTrue: [
  kselMismatches do: [ :kn |
    errOut nextPutAll: 'FAIL: known_send_literals mismatch on curated method: '; nextPutAll: kn; lf ].
  failed := true ].
schemaErrors notEmpty ifTrue: [
  schemaErrors do: [ :se |
    errOut nextPutAll: 'FAIL: profile schema error: '; nextPutAll: se; lf ].
  failed := true ].

checkPragmas ifTrue: [ (Array with: [
  | allowedTypes isValidArgKey argKeyRank canonicalTypeSig specSortLessOrEq
    mergeTargets mergeUnroll pragmaGroups pragmaGroupOrder
    pragmaTotal pragmaMatched pragmaDrifted pragmaRejected |
  allowedTypes := #( #SmallInteger #SmallFloat64 #Array #ByteArray #ByteString #Float32Array #Float64Array #WordArray ).
  isValidArgKey := [ :k |
    k isString and: [
      k = 'self' or: [
        k notEmpty and: [
          (k allSatisfy: [ :ch | ch between: $0 and: $9 ])
            and: [ k = k asInteger asString ] ] ] ] ].
  argKeyRank := [ :k |
    k = 'self'
      ifTrue: [ -1 ]
      ifFalse: [ (isValidArgKey value: k) ifTrue: [ k asInteger ] ifFalse: [ 1000000 ] ] ].
  canonicalTypeSig := [ :typeDict |
    | sortedKeys |
    sortedKeys := typeDict keys asArray sorted: [ :a :b |
      | ra rb |
      a = b
        ifTrue: [ true ]
        ifFalse: [
          ra := argKeyRank value: a.
          rb := argKeyRank value: b.
          ra = rb
            ifTrue: [ a asString <= b asString ]
            ifFalse: [ ra < rb ] ] ].
    sortedKeys collect: [ :k | { k. typeDict at: k } ] ].
  specSortLessOrEq := [ :sigA :sigB |
    sigA size ~= sigB size
      ifTrue: [ sigA size > sigB size ]
      ifFalse: [
        | idx res decided |
        idx := 1.
        res := true.
        decided := false.
        [ idx <= sigA size and: [ decided not ] ] whileTrue: [
          | pa pb ra rb |
          pa := sigA at: idx.
          pb := sigB at: idx.
          ra := argKeyRank value: pa first.
          rb := argKeyRank value: pb first.
          ra ~= rb
            ifTrue: [
              res := ra < rb.
              decided := true ]
            ifFalse: [
              pa second ~= pb second ifTrue: [
                res := pa second asString <= pb second asString.
                decided := true ] ].
          idx := idx + 1 ].
        res ] ].
  mergeTargets := [ :t1 :t2 |
    t1 = t2 ifTrue: [ t1 ] ifFalse: [ 'all' ] ].
  mergeUnroll := [ :curVal :curConf :incVal |
    incVal isNil
      ifTrue: [ { curVal. curConf } ]
      ifFalse: [
        curConf
          ifTrue: [ { nil. true } ]
          ifFalse: [
            curVal isNil
              ifTrue: [ { incVal. false } ]
              ifFalse: [
                curVal = incVal
                  ifTrue: [ { curVal. false } ]
                  ifFalse: [ { nil. true } ] ] ] ] ].

  pragmaGroups := Dictionary new.
  pragmaGroupOrder := OrderedCollection new.
  pragmaMatched := 0.
  pragmaDrifted := OrderedCollection new.
  pragmaRejected := OrderedCollection new.

  Smalltalk globals allClassesAndTraits do: [ :ct |
    [ { ct. ct classSide } do: [ :beh |
      beh localMethods do: [ :m |
        | ps |
        ps := m pragmas select: [ :p | p selector == #llvmAot or: [ p selector == #llvmAot: ] ].
        ps notEmpty ifTrue: [
          | mName tgt err rec typePs unrollPs vecPs typeMap unrollVal vecVal |
          mName := beh name asString , '>>#' , m selector asString.
          err := nil.
          tgt := 'all'.
          ps size > 1
            ifTrue: [ err := 'duplicate <llvmAot> pragma' ]
            ifFalse: [
              | p rawTgt |
              p := ps first.
              rawTgt := p selector == #llvmAot ifTrue: [ #all ] ifFalse: [ p arguments first ].
              (#( #all #native #wasm ) identityIncludes: rawTgt)
                ifTrue: [ tgt := rawTgt asString ]
                ifFalse: [ err := 'invalid <llvmAot:> target ' , rawTgt printString ] ].
          err isNil ifTrue: [
            rec := extractMethod value: beh value: m.
            err := rec at: #reason ].
          typeMap := Dictionary new.
          unrollVal := nil.
          vecVal := false.
          err isNil ifTrue: [
            typePs := m pragmas select: [ :p | p selector == #llvmAotType:as: ].
            unrollPs := m pragmas select: [ :p | p selector == #llvmAotUnroll: ].
            vecPs := m pragmas select: [ :p | p selector == #llvmAotVectorize ].
            unrollPs size > 1 ifTrue: [ err := 'duplicate <llvmAotUnroll:> pragma' ].
            (err isNil and: [ unrollPs size = 1 ]) ifTrue: [
              | u |
              u := unrollPs first arguments first.
              ((u isKindOf: SmallInteger) and: [ u >= 1 and: [ u <= 32 ] ])
                ifTrue: [ unrollVal := u ]
                ifFalse: [ err := 'invalid <llvmAotUnroll:> value ' , u printString ] ].
            (err isNil and: [ vecPs size > 1 ]) ifTrue: [ err := 'duplicate <llvmAotVectorize> pragma' ].
            (err isNil and: [ vecPs size = 1 ]) ifTrue: [ vecVal := true ].
            (err isNil and: [ typePs notEmpty ]) ifTrue: [
              | argNames |
              argNames := [ m ast arguments collect: [ :a | a name asSymbol ] ] on: Error do: [ #() ].
              typePs do: [ :tp |
                err isNil ifTrue: [
                  | pName tName pKey aIdx |
                  pName := tp arguments first.
                  tName := tp arguments second.
                  (pName isSymbol and: [ tName isSymbol ])
                    ifFalse: [ err := 'non-symbol <llvmAotType:as:> argument' ]
                    ifTrue: [
                      (allowedTypes identityIncludes: tName)
                        ifFalse: [ err := 'unsupported <llvmAotType:as:> type ' , tName printString ]
                        ifTrue: [
                          pName == #self
                            ifTrue: [ pKey := 'self' ]
                            ifFalse: [
                              aIdx := argNames indexOf: pName ifAbsent: [ 0 ].
                              aIdx = 0
                                ifTrue: [ err := 'unknown param ' , pName printString , ' in <llvmAotType:as:>' ]
                                ifFalse: [ pKey := (aIdx - 1) asString ] ].
                          (err isNil and: [ typeMap includesKey: pKey ])
                            ifTrue: [ err := 'duplicate <llvmAotType:as:> for ' , pName asString ].
                          err isNil ifTrue: [ typeMap at: pKey put: tName asString ] ] ] ] ] ] ].
          err notNil
            ifTrue: [ pragmaRejected add: { mName. err } ]
            ifFalse: [
              | key mKsels mMaxLit grp |
              key := { rec at: #header_oop. rec at: #bytecodes }.
              mKsels := extractKnownSendLiterals value: m.
              mMaxLit := (m numLiterals - 2) max: 0.
              grp := pragmaGroups at: key ifAbsent: [ nil ].
              grp isNil
                ifTrue: [
                  | spMap |
                  spMap := Dictionary new.
                  typeMap notEmpty ifTrue: [
                    | sig |
                    sig := canonicalTypeSig value: typeMap.
                    spMap at: sig put: (Dictionary new
                      at: #types put: typeMap;
                      at: #unroll put: unrollVal;
                      at: #unrollConflict put: false;
                      at: #vectorize put: vecVal;
                      yourself) ].
                  grp := Dictionary new
                    at: #name put: mName;
                    at: #names put: (OrderedCollection with: mName);
                    at: #header_oop put: (rec at: #header_oop);
                    at: #bc_len put: (rec at: #bc_len);
                    at: #fnv1a_64 put: (rec at: #fnv1a_64);
                    at: #bytecodes put: (rec at: #bytecodes);
                    at: #maxLit put: mMaxLit;
                    at: #target put: tgt;
                    at: #genUnroll put: (typeMap isEmpty ifTrue: [ unrollVal ] ifFalse: [ nil ]);
                    at: #genUnrollConflict put: false;
                    at: #genVec put: (typeMap isEmpty ifTrue: [ vecVal ] ifFalse: [ false ]);
                    at: #specsBySig put: spMap;
                    at: #ksels put: mKsels copy;
                    yourself.
                  pragmaGroups at: key put: grp.
                  pragmaGroupOrder add: key ]
                ifFalse: [
                  (grp at: #names) add: mName.
                  grp at: #target put: (mergeTargets value: (grp at: #target) value: tgt).
                  grp at: #ksels put: ((grp at: #ksels) intersection: mKsels).
                  typeMap isEmpty
                    ifTrue: [
                      | uRes |
                      uRes := mergeUnroll value: (grp at: #genUnroll) value: (grp at: #genUnrollConflict) value: unrollVal.
                      grp at: #genUnroll put: uRes first.
                      grp at: #genUnrollConflict put: uRes second.
                      grp at: #genVec put: ((grp at: #genVec) or: [ vecVal ]) ]
                    ifFalse: [
                      | sig spMap curSp |
                      sig := canonicalTypeSig value: typeMap.
                      spMap := grp at: #specsBySig.
                      curSp := spMap at: sig ifAbsent: [ nil ].
                      curSp isNil
                        ifTrue: [
                          spMap at: sig put: (Dictionary new
                            at: #types put: typeMap;
                            at: #unroll put: unrollVal;
                            at: #unrollConflict put: false;
                            at: #vectorize put: vecVal;
                            yourself) ]
                        ifFalse: [
                          | uRes |
                          uRes := mergeUnroll value: (curSp at: #unroll) value: (curSp at: #unrollConflict) value: unrollVal.
                          curSp at: #unroll put: uRes first.
                          curSp at: #unrollConflict put: uRes second.
                          curSp at: #vectorize put: ((curSp at: #vectorize) or: [ vecVal ]) ] ] ] ] ] ] ] ]
      on: Error do: [ :ex |
        | ctName exDesc |
        ctName := [ ct name asString ] on: Error do: [ '<unknown class/trait>' ].
        exDesc := [ ex description asString ] on: Error do: [
          [ ex class name asString ] on: Error do: [ 'Error' ] ].
        pragmaRejected add: { ctName. 'scan error: ' , exDesc } ] ].

  pragmaTotal := pragmaGroupOrder size + pragmaRejected size.
  pragmaGroupOrder do: [ :key |
    | grp gName mergedTarget mergedUnroll mergedVec mergedKsels spMap orderedSigs
      mergedSpecsBySig entry reasons |
    grp := pragmaGroups at: key.
    gName := grp at: #name.
    mergedTarget := grp at: #target.
    mergedUnroll := (grp at: #genUnrollConflict) ifTrue: [ nil ] ifFalse: [ grp at: #genUnroll ].
    mergedVec := grp at: #genVec.
    mergedKsels := grp at: #ksels.
    spMap := grp at: #specsBySig.
    orderedSigs := spMap keys asArray sorted: specSortLessOrEq.
    orderedSigs size > 4 ifTrue: [ orderedSigs := orderedSigs copyFrom: 1 to: 4 ].
    mergedSpecsBySig := Dictionary new.
    orderedSigs do: [ :sig |
      | cur u v |
      cur := spMap at: sig.
      u := (cur at: #unrollConflict) ifTrue: [ nil ] ifFalse: [ cur at: #unroll ].
      v := cur at: #vectorize.
      mergedSpecsBySig at: sig put: (Dictionary new
        at: #unroll put: u;
        at: #vectorize put: v;
        yourself) ].

    entry := byKey at: key ifAbsent: [ nil ].
    reasons := OrderedCollection new.
    entry isNil
      ifTrue: [ reasons add: 'missing from profile' ]
      ifFalse: [
        | entryHd entryBcLen entryHash entryBc rawSources singleSource
          haveTgt haveUnroll haveVec haveSpecsValid haveSpecsBySig kselErr |
        entryHd := normHex64 value: (entry at: 'header_oop' ifAbsent: [ nil ]).
        entryBcLen := entry at: 'bc_len' ifAbsent: [ nil ].
        entryHash := normHex64 value: (entry at: 'fnv1a_64' ifAbsent: [ nil ]).
        entryBc := entry at: 'bytecodes' ifAbsent: [ nil ].
        entryHd = (grp at: #header_oop)
          ifFalse: [ reasons add: 'header_oop mismatch' ].
        entryBcLen = (grp at: #bc_len)
          ifFalse: [ reasons add: 'bc_len mismatch' ].
        entryHash = (grp at: #fnv1a_64)
          ifFalse: [ reasons add: 'fnv1a_64 mismatch' ].
        ((isSeqList value: entryBc) and: [ entryBc asArray = (grp at: #bytecodes) ])
          ifFalse: [ reasons add: 'bytecodes mismatch' ].

        rawSources := entry at: 'sources' ifAbsent: [ #() ].
        singleSource := (isSeqList value: rawSources) not or: [ rawSources asSet size <= 1 ].

        (entry includesKey: 'aot_target')
          ifTrue: [
            haveTgt := entry at: 'aot_target' ifAbsent: [ nil ].
            (haveTgt isString and: [ #( 'all' 'native' 'wasm' ) includes: haveTgt ])
              ifFalse: [ reasons add: 'aot_target mismatch' ]
              ifTrue: [
                singleSource
                  ifTrue: [
                    haveTgt = mergedTarget ifFalse: [
                      reasons add: 'unexpected aot_target in profile' ] ]
                  ifFalse: [
                    (haveTgt = mergedTarget or: [ haveTgt = 'all' ]) ifFalse: [
                      reasons add: 'aot_target mismatch' ] ] ] ]
          ifFalse: [
            haveTgt := 'all'.
            (singleSource and: [ mergedTarget ~= 'all' ]) ifTrue: [
              reasons add: 'unexpected aot_target in profile' ] ].

        haveUnroll := entry at: 'aot_unroll' ifAbsent: [ nil ].
        singleSource
          ifTrue: [
            haveUnroll = mergedUnroll ifFalse: [
              mergedUnroll isNil
                ifTrue: [ reasons add: 'unexpected aot_unroll in profile' ]
                ifFalse: [ reasons add: 'aot_unroll mismatch' ] ] ]
          ifFalse: [
            (mergedUnroll notNil and: [ haveUnroll notNil and: [ haveUnroll ~= mergedUnroll ] ])
              ifTrue: [ reasons add: 'aot_unroll mismatch' ] ].

        haveVec := (entry at: 'aot_vectorize' ifAbsent: [ nil ]) == true.
        singleSource
          ifTrue: [
            haveVec = mergedVec ifFalse: [
              mergedVec
                ifTrue: [ reasons add: 'aot_vectorize missing in profile' ]
                ifFalse: [ reasons add: 'unexpected aot_vectorize in profile' ] ] ]
          ifFalse: [
            (mergedVec and: [ haveVec not ])
              ifTrue: [ reasons add: 'aot_vectorize missing in profile' ] ].

        haveSpecsValid := true.
        haveSpecsBySig := Dictionary new.
        (entry includesKey: 'specializations') ifTrue: [
          | rawSpecs |
          rawSpecs := entry at: 'specializations' ifAbsent: [ nil ].
          (isSeqList value: rawSpecs)
            ifFalse: [
              reasons add: 'invalid specializations in profile'.
              haveSpecsValid := false ]
            ifTrue: [
              rawSpecs do: [ :sp |
                (sp isDictionary and: [
                  | spTypes |
                  spTypes := sp at: 'types' ifAbsent: [ nil ].
                  spTypes isDictionary and: [ spTypes notEmpty ] ])
                  ifFalse: [
                    reasons add: 'invalid specializations in profile'.
                    haveSpecsValid := false ]
                  ifTrue: [
                    | hSig |
                    hSig := canonicalTypeSig value: (sp at: 'types').
                    haveSpecsBySig at: hSig put: sp ] ] ] ].
        haveSpecsValid ifTrue: [
          mergedSpecsBySig keysAndValuesDo: [ :sig :wSp |
            | hSp |
            hSp := haveSpecsBySig at: sig ifAbsent: [ nil ].
            hSp isNil
              ifTrue: [ reasons add: 'missing specialization in profile' ]
              ifFalse: [
                | wU hU wV hV |
                wU := wSp at: #unroll.
                hU := hSp at: 'unroll' ifAbsent: [ nil ].
                wV := wSp at: #vectorize.
                hV := (hSp at: 'vectorize' ifAbsent: [ nil ]) == true.
                singleSource
                  ifTrue: [
                    hU = wU ifFalse: [
                      wU isNil
                        ifTrue: [ reasons add: 'unexpected specialization unroll in profile' ]
                        ifFalse: [ reasons add: 'specialization unroll mismatch' ] ].
                    hV = wV ifFalse: [
                      wV
                        ifTrue: [ reasons add: 'specialization vectorize missing in profile' ]
                        ifFalse: [ reasons add: 'unexpected specialization vectorize in profile' ] ] ]
                  ifFalse: [
                    (wU notNil and: [ hU notNil and: [ hU ~= wU ] ])
                      ifTrue: [ reasons add: 'specialization unroll mismatch' ].
                    (wV and: [ hV not ])
                      ifTrue: [ reasons add: 'specialization vectorize missing in profile' ] ] ] ].
          singleSource ifTrue: [
            (haveSpecsBySig keys anySatisfy: [ :hSig | (mergedSpecsBySig includesKey: hSig) not ])
              ifTrue: [ reasons add: 'unexpected specializations in profile' ] ] ].

        kselErr := checkKnownSendLiterals value: mergedKsels value: (grp at: #maxLit) value: entry.
        kselErr ifNotNil: [ reasons add: kselErr ] ].
    reasons isEmpty
      ifTrue: [ pragmaMatched := pragmaMatched + 1 ]
      ifFalse: [ pragmaDrifted add: { gName. ('; ' join: reasons) } ] ].

  (pragmaTotal = 0 and: [ pragmaRejected isEmpty ])
    ifTrue: [
      out nextPutAll: '[drift] pragma AOT match: 0/0 (no <llvmAot> methods)'; lf ]
    ifFalse: [
      | pRate |
      pRate := pragmaTotal > 0
        ifTrue: [ 100.0 * pragmaMatched / pragmaTotal ]
        ifFalse: [ 0.0 ].
      out
        nextPutAll: '[drift] pragma AOT match: ';
        print: pragmaMatched; nextPut: $/; print: pragmaTotal;
        nextPutAll: ' ('; nextPutAll: (pRate printShowingDecimalPlaces: 2); nextPutAll: '%)';
        nextPutAll: ' | drifted/new: '; print: pragmaDrifted size;
        nextPutAll: ' | rejected: '; print: pragmaRejected size; lf.
      pragmaDrifted do: [ :d |
        out nextPutAll: '    pragma drift: '; nextPutAll: d first; nextPutAll: ' ('; nextPutAll: d second; nextPut: $); lf ].
      pragmaRejected do: [ :r |
        out nextPutAll: '    pragma rejected: '; nextPutAll: r first; nextPutAll: ' ('; nextPutAll: r second; nextPut: $); lf ].
      (pragmaRejected notEmpty or: [ pragmaDrifted notEmpty ]) ifTrue: [
        errOut
          nextPutAll: 'FAIL: pragma audit failed (drifted=';
          print: pragmaDrifted size;
          nextPutAll: ', rejected=';
          print: pragmaRejected size; nextPut: $); lf.
        failed := true ] ] ]) first value ].

out flush.
errOut flush.
failed
  ifTrue: [ Smalltalk exitFailure ]
  ifFalse: [ Smalltalk snapshot: false andQuit: true ]
] on: Error do: [ :ex |
  errOut
    nextPutAll: 'FAIL: ';
    nextPutAll: ([ ex description asString ] on: Error do: [ ex class name asString ]);
    lf;
    flush.
  Smalltalk exitFailure ].
SMALLTALK_AUDIT

FAILED=0

if ! (
  cd "$WORK_DIR"
  AOT_PROFILE_PATH="$PROFILE_ABS" \
  AOT_MIN_MATCH_RATE="$MIN_MATCH_RATE" \
  AOT_CHECK_PRAGMAS="$CHECK_PRAGMAS" \
    run_with_timeout 120 "$VM_ABS" --headless "$IMG_COPY" --no-default-preferences st "$WORK_DIR/audit.st"
); then
  FAILED=1
fi

if [ "$RUN_WORKLOAD" = "1" ]; then
  cat > "$WORK_DIR/workload.st" <<'SMALLTALK_WORKLOAD'
| dict set pts sum stream compiled |
dict := Dictionary new: 256.
1 to: 200 do: [ :i | dict at: i put: (i * 3 + 1) ].
sum := 0.
1 to: 200 do: [ :i | sum := sum + (dict at: i ifAbsent: [ 0 ]) ].
set := Set new.
1 to: 100 do: [ :i | set add: (i \\ 37) ].
pts := (1 to: 100) collect: [ :i | (i @ (i * 2)) + (3 @ 4) ].
pts do: [ :p | sum := sum + p x + p y ].
stream := WriteStream on: (String new: 256).
1 to: 40 do: [ :i | stream nextPutAll: 'item_'; print: i; space ].
compiled := 0.
(Point methods first: (20 min: Point methods size)) do: [ :m |
  m methodClass compiler source: m sourceCode; compile.
  compiled := compiled + 1 ].
sum := sum + (12 benchFib) + (1 benchmark) + stream contents size + compiled.
Stdio stdout nextPutAll: 'WORKLOAD_SUM='; print: sum; lf; flush.
Smalltalk snapshot: false andQuit: true.
SMALLTALK_WORKLOAD

  WL_RC=0
  (
    cd "$WORK_DIR"
    LLVMIR_AOT_STATS=1 \
      run_with_timeout 120 "$VM_ABS" --headless "$IMG_COPY" --no-default-preferences st "$WORK_DIR/workload.st"
  ) >"$WORK_DIR/workload.out" 2>&1 || WL_RC=$?

  WL_SUM="$(awk '
    {
      line = $0
      gsub(/\r/, "", line)
      if (match(line, /WORKLOAD_SUM=-?[0-9]+/)) {
        tok = substr(line, RSTART, RLENGTH)
        sub(/^WORKLOAD_SUM=/, "", tok)
        val = tok
      }
    }
    END { print val }
  ' "$WORK_DIR/workload.out")"
  WL_MATCHES="$(awk '
    {
      line = $0
      gsub(/\r/, "", line)
      if (line ~ /\[LLVM-IR Pass 3 AOT\]/) {
        n = split(line, parts, /[ \t]+/)
        for (i = 1; i <= n; i++) {
          tok = parts[i]
          if (tok ~ /^matches=[0-9]+$/) {
            sub(/^matches=/, "", tok)
            m = tok + 0
          }
        }
      }
    }
    END { print m + 0 }
  ' "$WORK_DIR/workload.out")"
  WL_STATS_LINE="$(awk '
    {
      line = $0
      gsub(/\r/, "", line)
      if (line ~ /\[LLVM-IR Pass 3 AOT\]/) last = line
    }
    END { if (last != "") print last }
  ' "$WORK_DIR/workload.out")"

  echo "[drift] runtime workload rc=$WL_RC sum=${WL_SUM:-<missing>} (expected=78174) | matches=$WL_MATCHES"
  if [ -n "$WL_STATS_LINE" ]; then
    echo "    $WL_STATS_LINE"
  fi

  if [ "$WL_RC" -ne 0 ] || [ "$WL_SUM" != "78174" ]; then
    echo "FAIL: workload failed (rc=$WL_RC, sum=${WL_SUM:-<missing>}, expected=78174)" >&2
    cat "$WORK_DIR/workload.out" >&2
    FAILED=1
  elif [ -z "$WL_STATS_LINE" ] || [ "$WL_MATCHES" -lt "$MIN_WORKLOAD_MATCHES" ]; then
    echo "FAIL: runtime AOT matches ($WL_MATCHES) < required ($MIN_WORKLOAD_MATCHES)" >&2
    cat "$WORK_DIR/workload.out" >&2
    FAILED=1
  fi
fi

exit "$FAILED"
