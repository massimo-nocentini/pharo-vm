#!/usr/bin/env bash
# export-batteries-aot-profile.sh - Zero-Python, Pharo-native paired Pass 3 AOT
#                                   profile exporter & in-image drift auditor.
#
# Exports curated VM kernel methods + all <llvmAot*> pragma methods from a
# co-bootstrapped Batteries image, optionally merges an existing base profile
# (preserving cross-version curated Pharo 13/14/15/GToolkit/Bloc entries),
# verifies the 512-entry g_aot_htab cap and zero dropped pragmas, audits the
# generated JSON in-image via LLVMAOTProfileAuditor, and atomically writes the
# verified profile JSON to --output.
#
# Operates on a disposable mktemp copy of the image (never mutates the source
# image) and runs directly on Linux and macOS with POSIX utilities only.
#
# Usage:
#   scripts/export-batteries-aot-profile.sh \
#     --vm <path> \
#     --image <path> \
#     [--base-profile <path> | --no-base-profile] \
#     [--target <all|native|wasm>] \
#     [--source-tag <tag>] \
#     [--min-pragmas <n>] \
#     [--timeout <secs>] \
#     [--skip-audit] \
#     -o|--output <out.json>

set -euo pipefail
export LC_ALL=C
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

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

VM=""
IMAGE=""
BASE_PROFILE="$REPO_ROOT/src/llvmir/profiles/aot_core_profile.json"
BASE_PROFILE_EXPLICIT="0"
TARGET="all"
SOURCE_TAG="batteries-p15"
MIN_PRAGMAS="1"
TIMEOUT="${BATTERIES_TIMEOUT:-300}"
SKIP_AUDIT="0"
OUTPUT=""

usage() {
  cat <<'EOF'
Usage: export-batteries-aot-profile.sh --vm <path> --image <path> -o <out.json> [options]

Options:
  --vm <path>             Path to Pharo VM executable (required)
  --image <path>          Path to Pharo .image file (required)
  --base-profile <path>   Base Pass 3 AOT profile JSON to merge (default:
                          <repo-root>/src/llvmir/profiles/aot_core_profile.json;
                          pass "" or --no-base-profile to disable merging)
  --no-base-profile       Export curated + pragma methods without merging a base profile
  --target <tgt>          AOT target: all, native, or wasm (default: all)
  --source-tag <tag>      Source tag recorded in exported profile (default: batteries-p15)
  --min-pragmas <n>       Minimum required <llvmAot*> pragma methods (default: 1)
  --timeout <secs>        VM execution timeout in seconds (default: BATTERIES_TIMEOUT or 300)
  --skip-audit            Skip post-export LLVMAOTProfileAuditor verification
  -o, --output <path>     Output Pass 3 AOT profile JSON path (required)
  -h, --help              Show this help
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
    --base-profile)
      [ $# -ge 2 ] || { echo "ERROR: --base-profile requires an argument" >&2; exit 2; }
      BASE_PROFILE="$2"
      BASE_PROFILE_EXPLICIT="1"
      shift 2
      ;;
    --no-base-profile)
      BASE_PROFILE=""
      BASE_PROFILE_EXPLICIT="1"
      shift
      ;;
    --target)
      [ $# -ge 2 ] || { echo "ERROR: --target requires an argument" >&2; exit 2; }
      TARGET="$2"
      shift 2
      ;;
    --source-tag)
      [ $# -ge 2 ] || { echo "ERROR: --source-tag requires an argument" >&2; exit 2; }
      SOURCE_TAG="$2"
      shift 2
      ;;
    --min-pragmas)
      [ $# -ge 2 ] || { echo "ERROR: --min-pragmas requires an argument" >&2; exit 2; }
      MIN_PRAGMAS="$2"
      shift 2
      ;;
    --timeout)
      [ $# -ge 2 ] || { echo "ERROR: --timeout requires an argument" >&2; exit 2; }
      TIMEOUT="$2"
      shift 2
      ;;
    --skip-audit)
      SKIP_AUDIT="1"
      shift
      ;;
    -o|--output)
      [ $# -ge 2 ] || { echo "ERROR: $1 requires an argument" >&2; exit 2; }
      OUTPUT="$2"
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

if [ -z "$VM" ] || [ -z "$IMAGE" ] || [ -z "$OUTPUT" ]; then
  echo "ERROR: --vm, --image, and -o/--output are required" >&2
  usage >&2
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

case "$TARGET" in
  all|native|wasm) ;;
  *)
    echo "ERROR: --target must be all, native, or wasm, got: $TARGET" >&2
    exit 2
    ;;
esac

if [ -z "$SOURCE_TAG" ]; then
  echo "ERROR: --source-tag must be non-empty" >&2
  exit 2
fi
if ! printf '%s\n' "$MIN_PRAGMAS" | grep -Eq '^[0-9]+$'; then
  echo "ERROR: --min-pragmas must be a non-negative integer, got: $MIN_PRAGMAS" >&2
  exit 2
fi
if ! printf '%s\n' "$TIMEOUT" | grep -Eq '^[1-9][0-9]*$'; then
  echo "ERROR: --timeout must be a positive integer, got: $TIMEOUT" >&2
  exit 2
fi

BASE_PROFILE_ABS=""
if [ -n "$BASE_PROFILE" ]; then
  if [ -f "$BASE_PROFILE" ] && [ -r "$BASE_PROFILE" ]; then
    BASE_PROFILE_ABS="$(cd "$(dirname "$BASE_PROFILE")" && pwd)/$(basename "$BASE_PROFILE")"
  elif [ "$BASE_PROFILE_EXPLICIT" = "1" ]; then
    echo "ERROR: --base-profile not a readable file: $BASE_PROFILE" >&2
    exit 2
  else
    echo "ERROR: default base profile not found: $BASE_PROFILE (pass --no-base-profile to disable)" >&2
    exit 2
  fi
fi

VM_ABS="$(cd "$(dirname "$VM")" && pwd)/$(basename "$VM")"
VM_DIR="$(dirname "$VM_ABS")"
IMG_DIR="$(cd "$(dirname "$IMAGE")" && pwd)"
IMG_BASE="$(basename "$IMAGE")"
IMG_STEM="${IMG_BASE%.image}"

case "$OUTPUT" in
  /*) OUTPUT_ABS="$OUTPUT" ;;
  *)  OUTPUT_ABS="$(pwd)/$OUTPUT" ;;
esac

if [ "$(uname -s)" = "Linux" ]; then
  export LD_LIBRARY_PATH="$VM_DIR:$VM_DIR/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi

TMP_BASE="${TMPDIR:-/tmp}"
while [ "$TMP_BASE" != "/" ] && [ "${TMP_BASE%/}" != "$TMP_BASE" ]; do
  TMP_BASE="${TMP_BASE%/}"
done
if [ "$TMP_BASE" = "/" ]; then
  WORK_DIR="$(mktemp -d "/aot-export.XXXXXX")"
else
  WORK_DIR="$(mktemp -d "$TMP_BASE/aot-export.XXXXXX")"
fi
TMP_DEST=""
cleanup() {
  rm -rf "$WORK_DIR"
  if [ -n "$TMP_DEST" ] && [ -e "$TMP_DEST" ]; then
    rm -f "$TMP_DEST"
  fi
}
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM
trap 'cleanup' EXIT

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
TMP_JSON="$WORK_DIR/exported_aot_profile.json"
RUN_LOG="$WORK_DIR/export.log"

cat > "$WORK_DIR/export.st" <<'SMALLTALK_EXPORT'
| out errOut |
out := Stdio stdout.
errOut := Stdio stderr.

[
	| env targetSym sourceTag baseProfilePath minPragmas skipAudit tmpOut
	  exporterClass auditorClass pragmaPluginClass frameModelClass
	  exporter entries skipped pragmaSelectors
	  targetPragmaMethods skippedPragmas entryKeys missingPragmas failed |

	env := OSEnvironment current.
	targetSym := (env at: 'AOT_EXPORT_TARGET') asSymbol.
	sourceTag := env at: 'AOT_EXPORT_SOURCE_TAG'.
	baseProfilePath := (env at: 'AOT_EXPORT_BASE_PROFILE' ifAbsent: [ '' ]) trimBoth.
	minPragmas := (env at: 'AOT_EXPORT_MIN_PRAGMAS') asInteger.
	skipAudit := (env at: 'AOT_EXPORT_SKIP_AUDIT') = '1'.
	tmpOut := env at: 'AOT_EXPORT_TMP_OUT'.
	failed := false.

	exporterClass := Smalltalk globals at: #LLVMAOTProfileExporter ifAbsent: [
		self error: 'LLVMAOTProfileExporter is not present in this image' ].
	auditorClass := Smalltalk globals at: #LLVMAOTProfileAuditor ifAbsent: [
		self error: 'LLVMAOTProfileAuditor is not present in this image' ].
	pragmaPluginClass := Smalltalk globals at: #LLVMAOTPragmaPlugin ifAbsent: [
		self error: 'LLVMAOTPragmaPlugin is not present in this image' ].
	frameModelClass := Smalltalk globals at: #LLVMAOTFrameModel ifAbsent: [
		self error: 'LLVMAOTFrameModel is not present in this image' ].

	exporter := exporterClass
		forCuratedAndPragmaSystemTarget: targetSym
		sourceTag: sourceTag.
	baseProfilePath isEmpty ifFalse: [
		exporter mergeProfileFileNamed: baseProfilePath ].

	entries := exporter entries.
	skipped := exporter skipped.

	entries size > 512 ifTrue: [
		errOut
			nextPutAll: 'FAIL: exported AOT profile has ';
			print: entries size;
			nextPutAll: ' entries, exceeding g_aot_htab limit of 512'; lf.
		failed := true ].
	(skipped select: [ :assoc | assoc value asString includesSubstring: 'maxEntries' ]) do: [ :assoc |
		errOut
			nextPutAll: 'FAIL: AOT profile entry dropped by maxEntries cap: ';
			nextPutAll: (assoc key isCompiledMethod
				ifTrue: [ exporterClass methodDisplayNameFor: assoc key ]
				ifFalse: [ assoc key asString ]);
			nextPutAll: ' (';
			nextPutAll: assoc value asString;
			nextPut: $); lf.
		failed := true ].

	"Inspect all <llvmAot*> pragma methods in the image to ensure zero silent drops"
	pragmaSelectors := pragmaPluginClass pragmaSelectors.
	targetPragmaMethods := OrderedCollection new.
	Smalltalk globals allClassesAndTraits do: [ :classOrTrait |
		{ classOrTrait. classOrTrait classSide } do: [ :behavior |
			behavior localMethods do: [ :method |
				(method pragmas anySatisfy: [ :p | pragmaSelectors includes: p selector ]) ifTrue: [
					(pragmaPluginClass method: method matchesTarget: targetSym) ifTrue: [
						targetPragmaMethods add: method ] ] ] ] ].

	skippedPragmas := skipped select: [ :assoc |
		assoc key isCompiledMethod and: [
			assoc key pragmas anySatisfy: [ :p | pragmaSelectors includes: p selector ] ] ].
	skippedPragmas do: [ :assoc |
		errOut
			nextPutAll: 'FAIL: skipped <llvmAot*> pragma method: ';
			nextPutAll: (exporterClass methodDisplayNameFor: assoc key);
			nextPutAll: ' (';
			nextPutAll: assoc value asString;
			nextPut: $); lf ].
	skippedPragmas notEmpty ifTrue: [ failed := true ].

	targetPragmaMethods size < minPragmas ifTrue: [
		errOut
			nextPutAll: 'FAIL: discovered ';
			print: targetPragmaMethods size;
			nextPutAll: ' <llvmAot*> pragma methods for target ';
			nextPutAll: targetSym asString;
			nextPutAll: ', required at least ';
			print: minPragmas; lf.
		failed := true ].

	entryKeys := (entries collect: [ :e |
		(e at: 'header_oop') -> (e at: 'bytecodes') ]) asSet.
	missingPragmas := OrderedCollection new.
	targetPragmaMethods do: [ :method |
		| headerOop headerHex bytecodes key |
		headerOop := frameModelClass headerOopForMethod: method.
		headerHex := '0x' , (headerOop printStringBase: 16 length: 16 padded: true) asLowercase.
		bytecodes := ByteArray new: method endPC - method initialPC + 1.
		method initialPC to: method endPC do: [ :i |
			bytecodes at: i - method initialPC + 1 put: (method at: i) ].
		key := headerHex -> bytecodes.
		(entryKeys includes: key) ifFalse: [
			missingPragmas add: (exporterClass methodDisplayNameFor: method) ] ].
	missingPragmas do: [ :mName |
		errOut
			nextPutAll: 'FAIL: <llvmAot*> pragma method missing from exported profile: ';
			nextPutAll: mName; lf ].
	missingPragmas notEmpty ifTrue: [ failed := true ].

	exporter writeToFileNamed: tmpOut.

	skipAudit ifFalse: [
		| pragmaAuditor curatedAuditor |
		pragmaAuditor := auditorClass auditFileNamed: tmpOut forTarget: targetSym.
		pragmaAuditor drifted do: [ :d |
			errOut
				nextPutAll: 'FAIL: pragma audit drifted/missing: ';
				nextPutAll: (d at: 'name' ifAbsent: [ d printString ]) asString;
				nextPutAll: ' (';
				nextPutAll: (d at: 'reason' ifAbsent: [ '?' ]) asString;
				nextPut: $); lf ].
		pragmaAuditor ineligible do: [ :inel |
			errOut
				nextPutAll: 'FAIL: pragma audit ineligible: ';
				nextPutAll: inel printString; lf ].
		pragmaAuditor isClean ifFalse: [
			errOut
				nextPutAll: 'FAIL: LLVMAOTProfileAuditor pragma audit failed (drifted=';
				print: pragmaAuditor drifted size;
				nextPutAll: ', ineligible=';
				print: pragmaAuditor ineligible size;
				nextPut: $); lf.
			failed := true ].

		curatedAuditor := auditorClass
			auditCuratedAndPragmasFileNamed: tmpOut
			target: targetSym
			minMatchRate: 100.0.
		curatedAuditor drifted do: [ :d |
			errOut
				nextPutAll: 'FAIL: curated+pragma audit drifted/missing: ';
				nextPutAll: (d at: 'name' ifAbsent: [ d printString ]) asString;
				nextPutAll: ' (';
				nextPutAll: (d at: 'reason' ifAbsent: [ '?' ]) asString;
				nextPut: $); lf ].
		(curatedAuditor isClean and: [ curatedAuditor passesMinMatchRate ]) ifFalse: [
			errOut
				nextPutAll: 'FAIL: LLVMAOTProfileAuditor curated+pragma audit failed (drifted=';
				print: curatedAuditor drifted size;
				nextPutAll: ', ineligible=';
				print: curatedAuditor ineligible size;
				nextPutAll: ', matchRate=';
				nextPutAll: (curatedAuditor matchRate printShowingDecimalPlaces: 2);
				nextPutAll: '%)'; lf.
			failed := true ] ].

	failed ifFalse: [
		out
			nextPutAll: 'EXPORT_AOT_PROFILE OK: total=';
			print: entries size;
			nextPutAll: ' pragmas=';
			print: targetPragmaMethods size;
			nextPutAll: ' skipped=';
			print: skipped size;
			nextPutAll: ' target=';
			nextPutAll: targetSym asString; lf ].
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
SMALLTALK_EXPORT

RC=0
(
  cd "$WORK_DIR"
  AOT_EXPORT_TARGET="$TARGET" \
  AOT_EXPORT_SOURCE_TAG="$SOURCE_TAG" \
  AOT_EXPORT_BASE_PROFILE="$BASE_PROFILE_ABS" \
  AOT_EXPORT_MIN_PRAGMAS="$MIN_PRAGMAS" \
  AOT_EXPORT_SKIP_AUDIT="$SKIP_AUDIT" \
  AOT_EXPORT_TMP_OUT="$TMP_JSON" \
    run_with_timeout "$TIMEOUT" "$VM_ABS" --headless "$IMG_COPY" --no-default-preferences \
      st --no-source --quit "$WORK_DIR/export.st"
) >"$RUN_LOG" 2>&1 || RC=$?

tr -d '\r' < "$RUN_LOG"

if [ "$RC" -ne 0 ] || ! tr -d '\r' < "$RUN_LOG" | grep -Eq '^EXPORT_AOT_PROFILE OK: '; then
  echo "ERROR: AOT profile export failed (exit status $RC)" >&2
  exit 1
fi

if [ ! -s "$TMP_JSON" ]; then
  echo "ERROR: exported AOT profile file is missing or empty" >&2
  exit 1
fi

OUT_DIR="$(dirname "$OUTPUT_ABS")"
mkdir -p "$OUT_DIR"
TMP_DEST="$OUT_DIR/.$(basename "$OUTPUT_ABS").tmp.$$"
cp "$TMP_JSON" "$TMP_DEST"
mv -f "$TMP_DEST" "$OUTPUT_ABS"
TMP_DEST=""
exit 0
