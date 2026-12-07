#!/bin/bash
# tests/prim/run.sh: image-level probes of the primitive failure paths of the VM.
#
#   tests/prim/run.sh <VM dir> <image> <cmake build dir of that VM>
#
# <VM dir> is an unzipped VM (with pharo and lib/), <image> a Pharo image (copied, never
# changed), <cmake build dir> the build tree of the VM (for its configured headers and the
# generated sources it was built from).  The probe plugin NoMemProbePlugin.c is compiled
# against them into the image copy's directory.
#
# nomem.st: a jitted named primitive that fails with PrimErrNoMemory is retried after a
# scavenge and after a full GC, and its method's fallback runs (20 rounds).  The VM runs
# with --logLevel=2, so with a debug VM (CMAKE_BUILD_TYPE=Debug) the probe also fails if
# an assert of ceActivateFailingPrimitiveMethod fails: before the fix it read the method
# header at the method's address from before the GCs (CoInterpreter>>#ceActivateFailingPrimitiveMethod:).
set -u
VM=$(cd "$1" && pwd); IMG=$(cd "$(dirname "$2")" && pwd)/$(basename "$2"); B=$(cd "$3" && pwd)
HERE=$(cd "$(dirname "$0")" && pwd); SRC=$(cd "$HERE/../.." && pwd)
GEN=$(sed -n 's/^GENERATED_SOURCE_DIR:[A-Z]*=//p' "$B/CMakeCache.txt")
W=$(mktemp -d "${TMPDIR:-/tmp}/prim-probe.XXXXXX")
cp "$IMG" "$W/probe.image"; cp "${IMG%.image}.changes" "$W/probe.changes" 2>/dev/null
for s in "$(dirname "$IMG")"/*.sources; do [ -e "$s" ] && ln -s "$s" "$W/"; done
${CC:-cc} -shared -fPIC -O2 -DLSB_FIRST=1 -I"$SRC/include" -I"$SRC/include/pharovm" -I"$SRC/include/pharovm/common" \
  -I"$SRC/include/pharovm/unix" -I"$B/build/include/pharovm" -I"$GEN/generated/64/vm/include" \
  -o "$W/libNoMemProbePlugin.so" "$HERE/NoMemProbePlugin.c" || { echo "FAIL: the probe plugin does not compile"; exit 1; }
mkdir -p "$W/home"
(cd "$W" && HOME="$W/home" timeout 600 "$VM/pharo" --headless --logLevel=2 probe.image --no-default-preferences st "$HERE/nomem.st") > "$W/nomem.out" 2>&1
cat "$W/nomem.out"
rc=0
grep -q '^nomem: .* 20 of 20$' "$W/nomem.out" || { echo "FAIL: nomem: a fallback did not run after the retries"; rc=1; }
if grep -q 'ceActivateFailingPrimitiveMethod (' "$W/nomem.out"; then
  echo "FAIL: nomem: $(grep -c 'ceActivateFailingPrimitiveMethod (' "$W/nomem.out") failed asserts in ceActivateFailingPrimitiveMethod"; rc=1
fi
[ $rc = 0 ] && echo "prim probes: ok"
[ "${KEEP:-0}" = 1 ] && echo "kept $W" || rm -rf "$W"
exit $rc
