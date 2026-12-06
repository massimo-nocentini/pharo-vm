#!/bin/sh
# run.sh - class-table index reuse: jitted send sites and closed PICs after a full GC frees a class
#
#   sh tests/class-index-reuse/run.sh <vm-dir> <image> [rounds]
#
# Runs layout.st and dispatch.st (see their comments) rounds times each (default 3), each time on
# a fresh copy of the image (with its .changes and .sources) in a temporary directory, with HOME
# set to that directory, and checks that every run of the VM exits 0 and prints its summary line
# with 0 failures.  <vm-dir> holds the pharo launcher; <image> is a Pharo 12 to 15 image.
# Before the fix (the Cogit unlinks the sends and frees the closed PICs whose class tags are no
# longer valid after a full GC that freed a class), layout.st fails every run on a Cog VM and the
# image may crash (inst vars read and written past the end of an object), and dispatch.st fails 3
# of its 6 checks.  A StackVM passes before and after.
# Exit status 1 when a run fails, 2 on a usage error.

TESTS=$(cd "$(dirname "$0")" && pwd) || exit 2
VM=$1; IMAGE=$2; ROUNDS=${3:-3}
if [ -z "$VM" ] || [ -z "$IMAGE" ] || [ ! -x "$VM/pharo" ] || [ ! -f "$IMAGE" ]; then
  echo "usage: sh $0 <vm-dir> <image> [rounds]" >&2; exit 2
fi
IMAGE=$(cd "$(dirname "$IMAGE")" && pwd)/$(basename "$IMAGE")
IDIR=$(dirname "$IMAGE"); BASE=$(basename "$IMAGE" .image)
status=0
for script in layout dispatch; do
  r=1
  while [ "$r" -le "$ROUNDS" ]; do
    W=$(mktemp -d) || exit 2
    cp "$IMAGE" "$W/t.image"
    [ -f "$IDIR/$BASE.changes" ] && cp "$IDIR/$BASE.changes" "$W/t.changes"
    for s in "$IDIR"/*.sources; do [ -e "$s" ] && ln -s "$s" "$W/"; done
    out=$(cd "$W" && HOME="$W" "$VM/pharo" --headless t.image --no-default-preferences st "$TESTS/$script.st" 2>&1)
    rc=$?
    summary=$(printf '%s\n' "$out" | grep "^$script: ")
    if [ $rc -eq 0 ] && printf '%s\n' "$summary" | grep -q ', 0 failures$'; then
      echo "PASS $script round $r: $summary"
    else
      echo "FAIL $script round $r: exit $rc, ${summary:-no summary}"
      printf '%s\n' "$out" | grep -E 'WRONG|Error|error' | head -5 | sed 's/^/    /'
      status=1
    fi
    rm -rf "$W"
    r=$((r + 1))
  done
done
exit $status
