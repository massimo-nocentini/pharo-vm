#!/usr/bin/env bash
# Load plugins/TreeSitterPlugin/treesitter.st into a copy of a Pharo image and run TreeSitter-Tests.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
VM="${1:-$ROOT/build/stack-llvm-jit-aot/build/vm/pharo}"
IMAGE="${2:-$ROOT/build-wasm/images/p15-b117/Pharo15.0-SNAPSHOT-64bit-053a562682.image}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/pharo-ts-st.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

cp "$IMAGE" "$WORK/test.image"
CHANGES="${IMAGE%.image}.changes"
[ -f "$CHANGES" ] && cp "$CHANGES" "$WORK/test.changes"
for src in "$(dirname "$IMAGE")"/*.sources; do
    [ -e "$src" ] && ln -s "$(realpath "$src")" "$WORK/$(basename "$src")"
done

TREESITTER_ST_DIR="$ROOT/plugins/TreeSitterPlugin/treesitter.st/src" \
    "$VM" --headless "$WORK/test.image" st --quit "$ROOT/plugins/TreeSitterPlugin/tests/load-treesitter.st"
