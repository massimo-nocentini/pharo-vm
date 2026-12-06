#!/bin/sh
# run.sh - the external semaphore table test (semtableTest.c); no VM, image or build
#
#   sh run.sh [--source FILE] [--build DIR] [rounds [threads]]
#
# Compiles semtableTest.c, which includes src/common/sqExternalSemaphores.c, with
# src/semaphores/platformSemaphore.c and the headers in include/ standing in for the
# generated config.h and interp.h, in two lanes, and runs each:
#
#   tsan   -fsanitize=thread: no data race between the growth of the table
#          (ioSetMaxExtSemTableSize on the VM thread) and signalSemaphoreWithIndex
#          on other threads, nor between the signallers and the drains of the VM
#          thread (doSignalExternalSemaphores) or the pending checks of another
#          thread (isPendingSemaphores, as the heartbeat and aio threads do);
#   asan   -fsanitize=address,undefined: no signal written into a freed table.
#
# Both lanes also check that every signal is delivered to its index once.  A third
# lane compiles semtableMallocTest.c the same way, without a sanitizer:
#
#   malloc signal handlers that interrupt malloc and free signal the table while the
#          VM thread grows it, with one malloc arena and no tcache
#          (MALLOC_ARENA_MAX=1, GLIBC_TUNABLES=glibc.malloc.tcache_count=0): no
#          deadlock (the VM thread must not allocate or free while it holds
#          requestMutex); its watchdog fails the lane after 5 s without progress.
#
#   --source FILE  test another sqExternalSemaphores.c, e.g. the one before the lock:
#                  git show 12e086a34:src/common/sqExternalSemaphores.c > old.c
#                  (it fails: TSan reports a race between the realloc and the
#                  signal, ASan a heap-use-after-free or lost signals)
#   --build DIR    where to build (kept); default: a temporary directory, removed
#
# rounds (default 300) and threads (default 2) go to semtableTest.  The malloc lane
# runs for MALLOC_SECONDS seconds (default 8) with MALLOC_THREADS threads (default 4).
# Environment: CC (default clang; gcc builds both lanes, but its libtsan may refuse
# to run on kernels with high-entropy mmap ASLR: the lane then says CANNOT RUN).
# POSIX hosts only (Linux, macOS); 64-bit (the stand-in interp.h).
# Exit status 1 when a lane fails, 2 on a build error or a lane that cannot run.

TESTS=$(cd "$(dirname "$0")" && pwd) || exit 2
ROOT=$(cd "$TESTS/../.." && pwd)
source=$ROOT/src/common/sqExternalSemaphores.c
build=
while [ $# -gt 0 ]; do
	case $1 in
	--source) source=$(cd "$(dirname "$2")" && pwd)/$(basename "$2"); shift 2 ;;
	--build) build=$2; shift 2 ;;
	-*) echo "unknown option $1" >&2; exit 2 ;;
	*) break ;;
	esac
done
[ -f "$source" ] || { echo "no source $source" >&2; exit 2; }
CC=${CC:-clang}
case $(uname -s) in Darwin) platform=osx ;; *) platform=unix ;; esac
if [ -n "$build" ]; then mkdir -p "$build" || exit 2; keep=1
else build=$(mktemp -d "${TMPDIR:-/tmp}/semtable.XXXXXX") || exit 2; keep=; fi

INC="-I$TESTS/include -I$ROOT/include -I$ROOT/include/pharovm -I$ROOT/include/pharovm/common
     -I$ROOT/include/pharovm/$platform"
# -DNDEBUG as in the VM builds (Release and RelWithDebInfo): the test signals indices
# beyond the table on purpose, which a debug build's assert in signalSemaphoreWithIndex logs
DEFS="-DNDEBUG -DSOURCE_PATH_SIZE=0 -DLSB_FIRST=1 -DCOGMTVM=0 -DSEMTABLE_SOURCE=\"$source\""
status=0
for lane in tsan asan malloc; do
	test=semtableTest
	case $lane in
	tsan) san=-fsanitize=thread ;;
	asan) san="-fsanitize=address,undefined -fno-sanitize-recover=undefined" ;;
	malloc) san=; test=semtableMallocTest ;;
	esac
	# shellcheck disable=SC2086
	if ! $CC -g -O1 -fno-omit-frame-pointer $san $DEFS $INC -o "$build/semtable-$lane" \
		"$TESTS/$test.c" "$ROOT/src/semaphores/platformSemaphore.c" -lpthread \
		> "$build/$lane.build.log" 2>&1; then
		cat "$build/$lane.build.log" >&2
		echo "semtable $lane: BUILD FAILED" >&2
		[ -z "$keep" ] && rm -rf "$build"
		exit 2
	fi
	if [ $lane = malloc ]; then
		seconds=${MALLOC_SECONDS:-8}
		# the watchdog ends a deadlocked run; timeout, where there is one, guards the watchdog
		guard=; command -v timeout > /dev/null && guard="timeout $((seconds + 60))"
		MALLOC_ARENA_MAX=1 GLIBC_TUNABLES=glibc.malloc.tcache_count=0 \
			$guard "$build/semtable-$lane" "$seconds" "${MALLOC_THREADS:-4}" > "$build/$lane.log" 2>&1
	else
		TSAN_OPTIONS="halt_on_error=1 exitcode=66 $TSAN_OPTIONS" \
		ASAN_OPTIONS="halt_on_error=1 detect_leaks=0 $ASAN_OPTIONS" \
			"$build/semtable-$lane" "$@" > "$build/$lane.log" 2>&1
	fi
	rc=$?
	if grep -q '^FATAL: ThreadSanitizer' "$build/$lane.log"; then
		# e.g. gcc 13's libtsan on a kernel with high-entropy mmap ASLR
		echo "semtable $lane: CANNOT RUN ($(grep -m 1 '^FATAL' "$build/$lane.log"); try CC=clang)"
		[ $status = 0 ] && status=2
	elif [ $rc = 0 ]&& ! grep -q 'WARNING: ThreadSanitizer\|ERROR: AddressSanitizer\|runtime error' "$build/$lane.log"; then
		echo "semtable $lane: PASS ($(tail -1 "$build/$lane.log"))"
	else
		status=1
		echo "semtable $lane: FAIL (exit $rc)"
		grep -m 1 'WARNING: ThreadSanitizer\|ERROR: AddressSanitizer\|runtime error' "$build/$lane.log"
		grep -m 3 'signalled\|semtableTest:\|semtableMallocTest:' "$build/$lane.log"
	fi
done
[ -z "$keep" ] && rm -rf "$build"
exit $status
