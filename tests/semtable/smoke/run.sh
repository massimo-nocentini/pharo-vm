#!/bin/sh
# run.sh - the external semaphore table on a real VM (smoke.st), Linux
#
#   sh tests/semtable/smoke/run.sh [--build DIR] <pharo> <image>
#
# Builds libsembench.so from sembench.c (signalSemaphoreWithIndex looked up
# with dlsym in the VM's process, so that the FFI can signal an external
# semaphore through the C table), copies <image> (with its .changes and a
# .sources next to it) into the build directory, and runs smoke.st there with
# <pharo>, the VM's launcher (the pharo of a Linux zip).  It passes when the
# VM exits 0 and prints 'SMOKE table ... ok'; see smoke.st for what it checks.
# The table's C test under the sanitizers is tests/semtable/run.sh.
#
#   --build DIR  where to build (kept); default: a temporary directory, removed
#
# Environment: CC (default cc), SEM_SMOKE_NETWORK=1 (the socket and Zinc test
# classes too), SEM_SMOKE_TIMEOUT (seconds, default 900).
# Exit status 1 when the smoke fails, 2 on a usage or build error.

build= keep=
if [ "$1" = --build ]; then
	[ $# -ge 2 ] || { echo "run.sh: --build needs a directory" >&2; exit 2; }
	build=$2; keep=1; shift 2
fi
[ $# -eq 2 ] || { echo "usage: run.sh [--build DIR] <pharo> <image>" >&2; exit 2; }
vm=$1 image=$2
[ -x "$vm" ] || { echo "run.sh: $vm is not executable" >&2; exit 2; }
[ -f "$image" ] || { echo "run.sh: no image $image" >&2; exit 2; }
HERE=$(cd "$(dirname "$0")" && pwd) || exit 2
if [ -n "$build" ]; then mkdir -p "$build" || exit 2
else build=$(mktemp -d "${TMPDIR:-/tmp}/semsmoke.XXXXXX") || exit 2; fi
build=$(cd "$build" && pwd)
cleanup() { [ -n "$keep" ] || rm -rf "$build"; }
trap cleanup EXIT

${CC:-cc} -std=gnu11 -O2 -Wall -Wextra -Werror -shared -fPIC -pthread \
	-o "$build/libsembench.so" "$HERE/sembench.c" -ldl > "$build/build.log" 2>&1 \
	|| { cat "$build/build.log"; echo "run.sh: libsembench.so did not build" >&2; exit 2; }
dir=$(cd "$(dirname "$image")" && pwd)
base=$(basename "$image" .image)
cp "$dir/$base.image" "$build/smoke.image" || exit 2
[ ! -f "$dir/$base.changes" ] || cp "$dir/$base.changes" "$build/smoke.changes" || exit 2
for s in "$dir"/*.sources; do [ ! -f "$s" ] || ln -sf "$s" "$build/"; done

out=$(cd "$build" && SEM_LIB="$build/libsembench.so" timeout "${SEM_SMOKE_TIMEOUT:-900}" \
	"$vm" --headless smoke.image --no-default-preferences st "$HERE/smoke.st" < /dev/null 2>&1)
rc=$?
printf '%s\n' "$out"
if [ $rc != 0 ]; then echo "-- semaphore smoke: FAILED (exit $rc)"; exit 1; fi
case $out in
*"SMOKE table "*" external objects: ok"*) echo "-- semaphore smoke: ok" ;;
*) echo "-- semaphore smoke: FAILED (no ok line)"; exit 1 ;;
esac
