#!/bin/sh
# run-c-tests.sh - the C tests of the asynchronous jobs (src/common/sqAsyncJobs.c,
# include/pharovm/asyncJobs.h); no VM, image or build tree
#
#   sh tests/async/run-c-tests.sh [--only LANES] [--build DIR] [--emsdk DIR]
#                                 [--mingw-headers DIR] [--zstd DIR] [--seconds N] [--rounds N]
#
# asyncTest.c is linked with sqAsyncJobs.c alone (its signalSemaphoreWithIndex
# is a stub), the calling thread playing the VM thread.  The lanes:
#
#   unit       every case, clang (asserts on) and gcc (-O2 -DNDEBUG, which adds
#              the wrong-thread case), both -Wall -Wextra -Werror; and clang
#              with -DASYNC_THREADS=0, the slice runner alone, as on Emscripten
#   asan       every case under ASan and UBSan (clang)
#   tsan       every case under TSan, then 8 submitter loops on the VM thread
#              against 4 workers for --seconds (default 10) with random kinds,
#              lanes, cancels and discards, while another thread calls the
#              any-thread functions (clang)
#   stress     async_owner_shutdown with 64 running and 1000 queued jobs,
#              --rounds times (default 1000): each never longer than one step
#              (0.2 ms) plus 5 ms per turn of the 64 workers on the CPUs
#              (5 ms with 64 CPUs, 80 ms with 4), every state released, no
#              leak (ASan's LeakSanitizer)
#   fork       fork() while jobs run: in the child every job of the parent is
#              FAILED with ASYNC_E_NORUNNER and new jobs run on new threads
#   signals    2000 process-directed SIGUSR1 and SIGIO while jobs run: every
#              one handled on the VM thread (Linux)
#   forksig    forkSignalTest.c, with the real sqExternalSemaphores.c: fork()
#              while 2 threads that are not the pool's signal external
#              semaphores, 1000 times with a pool job running (the jobs' child
#              handler signals) and 1000 times without (the child runs an event
#              check): no child may hang on requestMutex (Linux, macOS); then
#              (glibc) 200 forks in which the child allocates nothing from
#              its first fork handler to the end of its event check, and
#              platform_semaphore_new answering NULL when an allocation fails
#   forkprep   (Linux) forkPrepareTest.c: the macOS fork handlers of the real
#              sqExternalSemaphores.c (__APPLE__), on tests/async/macstub's
#              dispatch semaphores over sem_t: two threads that fork at once
#              make one spare semaphore; three forks, each child taking the
#              parent's spare and forking a child that makes its own; 2 s of
#              prepares that each make a spare while a thread in malloc takes
#              signals whose handler signals (requestMutex): no deadlock
#   wasm       emcc -m64 (wasm64, -sMEMORY64=2), ASYNC_THREADS 0, run by the
#              node of --emsdk: the slice runner, deadlines, the same cases
#   cross-win  compile only: clang --target=x86_64-w64-mingw32 and
#              aarch64-w64-mingw32 with the MSYS2 headers of --mingw-headers
#              (DIR/clangarm64/include) and a pthread.h with the types and
#              functions of winpthreads (that package has none), -Wall -Wextra
#              -Werror: the core's object must carry exactly the 15 async_*
#              '-export:' directives (llvm-readobj --coff-directives), and a
#              plugin's object that calls them none; and the AsyncJobsPlugin
#              (plugins/AsyncJobsPlugin, with the VM's headers and
#              tests/semtable/include for the generated config.h), whose
#              object must export its primitives and no async_* function;
#              with --zstd DIR (a zstd 1.6.0 tree), the ZstdPlugin's glue and
#              engine too, the same way
#   semtable   tests/semtable/run.sh (the external semaphore table that the
#              pool's threads signal, WP-A2): TSan and ASan
#
#   --only LANES     comma-separated lanes; default: every lane that can run here
#                    (wasm without --emsdk or $EMSDK, cross-win without
#                    --mingw-headers or $ASYNC_MINGW_HEADERS, fork, forksig and signals off
#                    Linux and macOS, are skipped unless named)
#   --build DIR      where to build (kept); default: a temporary directory, removed
#   --zstd DIR       an unpacked zstd 1.6.0 (DIR/lib/zstd.h), for lane cross-win
#
# Environment: CC_CLANG (default clang), CC_GCC (default gcc).
# Exit status 1 when a lane fails, 2 on a usage error.

TESTS=$(cd "$(dirname "$0")" && pwd) || exit 2
ROOT=$(cd "$TESTS/../.." && pwd)
CLANG=${CC_CLANG:-clang}
GCC=${CC_GCC:-gcc}
only= build= emsdk=${EMSDK:-} mingw=${ASYNC_MINGW_HEADERS:-} zstd= seconds=10 rounds=1000
while [ $# -gt 0 ]; do
	case $1 in
	--only|--build|--emsdk|--mingw-headers|--zstd|--seconds|--rounds)
		[ $# -ge 2 ] || { echo "run-c-tests: $1 needs a value" >&2; exit 2; } ;;
	esac
	case $1 in
	--only) only=$2; shift 2 ;;
	--build) build=$2; shift 2 ;;
	--emsdk) emsdk=$2; shift 2 ;;
	--mingw-headers) mingw=$2; shift 2 ;;
	--zstd) zstd=$2; shift 2 ;;
	--seconds) seconds=$2; shift 2 ;;
	--rounds) rounds=$2; shift 2 ;;
	*) echo "run-c-tests: unknown argument $1" >&2; exit 2 ;;
	esac
done
all_lanes="unit asan tsan stress fork signals forksig forkprep wasm cross-win semtable"
case $only in
*[[:space:]]*|,*|*,|*,,*)
	echo "run-c-tests: --only takes names separated by commas, without blanks or empty names" >&2; exit 2 ;;
esac
for name in $(echo "$only" | tr ',' ' '); do
	case " $all_lanes " in
	*" $name "*) ;;
	*) echo "run-c-tests: unknown lane $name ($all_lanes)" >&2; exit 2 ;;
	esac
done
selected() {
	[ -z "$only" ] || case ",$only," in *",$1,"*) true ;; *) false ;; esac
}
if [ -n "$build" ]; then mkdir -p "$build" || exit 2; keep=1
else build=$(mktemp -d "${TMPDIR:-/tmp}/asynctest.XXXXXX") || exit 2; keep=; fi
build=$(cd "$build" && pwd)

SOURCES="$TESTS/asyncTest.c $ROOT/src/common/sqAsyncJobs.c"
INC="-I$ROOT/include"
STRICT="-std=gnu11 -Wall -Wextra -Werror"
os=$(uname -s)
failed=0

# compile NAME CC FLAGS...: builds $build/NAME, its log in $build/NAME.build.log
compile() {
	name=$1 cc=$2
	shift 2
	# shellcheck disable=SC2086
	if ! $cc $STRICT $INC "$@" -o "$build/$name" $SOURCES -lpthread > "$build/$name.build.log" 2>&1; then
		cat "$build/$name.build.log"
		echo "-- $name: BUILD FAILED"
		return 1
	fi
}

# run NAME LOG ARGS...: runs $build/NAME; the sanitizers' reports fail it
run() {
	name=$1 log=$2
	shift 2
	TSAN_OPTIONS="halt_on_error=1 exitcode=66 $TSAN_OPTIONS" \
	ASAN_OPTIONS="halt_on_error=1 detect_leaks=1 $ASAN_OPTIONS" \
	UBSAN_OPTIONS="halt_on_error=1 print_stacktrace=1 $UBSAN_OPTIONS" \
		"$build/$name" "$@" > "$build/$log" 2>&1
	rc=$?
	if grep -q '^FATAL: ThreadSanitizer' "$build/$log"; then
		echo "-- $name $*: CANNOT RUN ($(grep -m 1 '^FATAL' "$build/$log"))"
		return 1
	fi
	if [ $rc != 0 ] || grep -q 'WARNING: ThreadSanitizer\|ERROR: AddressSanitizer\|ERROR: LeakSanitizer\|runtime error' "$build/$log"; then
		tail -n 40 "$build/$log"
		echo "-- $name $*: FAILED (exit $rc)"
		return 1
	fi
	grep '^   (' "$build/$log"
	echo "-- $name $*: $(tail -n 1 "$build/$log")"
}

lane_unit() {
	compile unit-clang "$CLANG" -O1 -g && run unit-clang unit-clang.log unit || return 1
	compile unit-gcc "$GCC" -O2 -DNDEBUG && run unit-gcc unit-gcc.log unit || return 1
	compile unit-slices "$CLANG" -O1 -g -DASYNC_THREADS=0 && run unit-slices unit-slices.log unit
}

lane_asan() {
	compile asan "$CLANG" -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined &&
		run asan asan.log unit
}

lane_tsan() {
	compile tsan "$CLANG" -O1 -g -fsanitize=thread && run tsan tsan.log unit && run tsan tsan-soak.log soak "$seconds"
}

lane_stress() {
	compile stress "$CLANG" -O1 -g -fno-omit-frame-pointer -fsanitize=address &&
		run stress stress.log stress "$rounds"
}

lane_fork() {
	compile fork "$CLANG" -O1 -g && run fork fork.log fork
}

lane_signals() {
	compile signals "$CLANG" -O1 -g && run signals signals.log signals
}

lane_forksig() {
	case $os in Darwin) platform=osx ;; *) platform=unix ;; esac
	sem=$ROOT/src/common/sqExternalSemaphores.c
	# as tests/semtable/run.sh: its headers stand in for the generated ones; NDEBUG as the VM
	# shellcheck disable=SC2086
	if ! $CLANG -std=gnu11 -O1 -g -DNDEBUG -DSOURCE_PATH_SIZE=0 -DLSB_FIRST=1 -DCOGMTVM=0 "-DSEMTABLE_SOURCE=\"$sem\"" \
			-I"$ROOT/tests/semtable/include" $INC -I"$ROOT/include/pharovm" -I"$ROOT/include/pharovm/common" \
			-I"$ROOT/include/pharovm/$platform" -o "$build/forksig" "$TESTS/forkSignalTest.c" \
			"$ROOT/src/common/sqAsyncJobs.c" "$ROOT/src/semaphores/platformSemaphore.c" -lpthread \
			> "$build/forksig.build.log" 2>&1; then
		cat "$build/forksig.build.log"
		echo "-- forksig: BUILD FAILED"
		return 1
	fi
	run forksig forksig-pool.log pool 1000 && run forksig forksig-childsig.log childsig 1000 &&
		run forksig forksig-nomalloc.log nomalloc 200 && run forksig forksig-nullsem.log nullsem
}

lane_forkprep() {
	sem=$ROOT/src/common/sqExternalSemaphores.c
	# the macOS paths on this system: __APPLE__, the osx headers, the stub's dispatch.h
	# shellcheck disable=SC2086
	if ! $CLANG -std=gnu11 -O1 -g -DNDEBUG -D__APPLE__ -DSOURCE_PATH_SIZE=0 -DLSB_FIRST=1 -DCOGMTVM=0 "-DSEMTABLE_SOURCE=\"$sem\"" \
			-I"$TESTS/macstub" -I"$ROOT/tests/semtable/include" $INC -I"$ROOT/include/pharovm" -I"$ROOT/include/pharovm/common" \
			-I"$ROOT/include/pharovm/osx" -o "$build/forkprep" "$TESTS/forkPrepareTest.c" \
			"$ROOT/src/semaphores/platformSemaphore.c" -lpthread \
			> "$build/forkprep.build.log" 2>&1; then
		cat "$build/forkprep.build.log"
		echo "-- forkprep: BUILD FAILED"
		return 1
	fi
	run forkprep forkprep-race.log race && run forkprep forkprep-fork.log fork || return 1
	# one arena, no thread cache: every malloc takes the arena's lock
	GLIBC_TUNABLES=glibc.malloc.tcache_count=0:glibc.malloc.arena_max=1; export GLIBC_TUNABLES
	run forkprep forkprep-sigalloc.log sigalloc
	status=$?
	unset GLIBC_TUNABLES
	return $status
}

lane_wasm() {
	emcc=$emsdk/upstream/emscripten/emcc
	node=$(ls -d "$emsdk"/node/*/bin/node 2>/dev/null | sort -V | tail -n 1)
	if [ ! -x "$emcc" ] || [ ! -x "$node" ]; then
		echo "-- wasm: FAILED: --emsdk DIR with upstream/emscripten/emcc and node/*/bin/node is required"
		return 1
	fi
	# shellcheck disable=SC2086
	if ! "$emcc" -O2 -m64 -sMEMORY64=2 -sSTACK_SIZE=8MB -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=2GB \
			-sENVIRONMENT=node $STRICT $INC -o "$build/wasm.js" $SOURCES > "$build/wasm.build.log" 2>&1; then
		cat "$build/wasm.build.log"
		echo "-- wasm: BUILD FAILED"
		return 1
	fi
	if ! "$node" "$build/wasm.js" unit > "$build/wasm.log" 2>&1; then
		tail -n 40 "$build/wasm.log"
		echo "-- wasm: FAILED"
		return 1
	fi
	echo "-- wasm: $(tail -n 1 "$build/wasm.log")"
}

lane_cross_win() {
	if [ -z "$mingw" ] || [ ! -f "$mingw/clangarm64/include/windows.h" ]; then
		echo "-- cross-win: FAILED: --mingw-headers DIR with DIR/clangarm64/include/windows.h is required"
		return 1
	fi
	readobj=$(command -v llvm-readobj || ls /usr/bin/llvm-readobj-* 2>/dev/null | sort -V | tail -n 1)
	[ -n "$readobj" ] || { echo "-- cross-win: FAILED: no llvm-readobj (for --coff-directives)"; return 1; }
	stubs=$build/cross-win/stubs
	mkdir -p "$stubs"
	# winpthreads' types (pthread.h of mingw-w64-winpthreads): handles are
	# pointers or uintptr_t, the static initializers (void *)-1
	cat > "$stubs/pthread.h" <<'EOF'
/* run-c-tests.sh cross-win: the declarations of winpthreads that sqAsyncJobs.c uses */
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef uintptr_t pthread_t;
typedef void *pthread_mutex_t;
typedef void *pthread_cond_t;
typedef void *pthread_rwlock_t;
typedef unsigned pthread_mutexattr_t;
typedef int pthread_condattr_t;
typedef struct pthread_attr_t { unsigned p_state; void *stack; size_t s_size; int sched_priority; } pthread_attr_t;
#define PTHREAD_MUTEX_INITIALIZER ((pthread_mutex_t)(intptr_t)-1)
#define PTHREAD_COND_INITIALIZER ((pthread_cond_t)(intptr_t)-1)
#define PTHREAD_RWLOCK_INITIALIZER ((pthread_rwlock_t)(intptr_t)-1)
#define PTHREAD_CREATE_DETACHED 0x04
pthread_t pthread_self(void);
int pthread_equal(pthread_t, pthread_t);
int pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
int pthread_attr_init(pthread_attr_t *);
int pthread_attr_destroy(pthread_attr_t *);
int pthread_attr_setstacksize(pthread_attr_t *, size_t);
int pthread_attr_setdetachstate(pthread_attr_t *, int);
int pthread_mutex_lock(pthread_mutex_t *);
int pthread_mutex_unlock(pthread_mutex_t *);
int pthread_cond_init(pthread_cond_t *, const pthread_condattr_t *);
int pthread_cond_destroy(pthread_cond_t *);
int pthread_cond_wait(pthread_cond_t *, pthread_mutex_t *);
int pthread_cond_signal(pthread_cond_t *);
int pthread_cond_broadcast(pthread_cond_t *);
int pthread_rwlock_rdlock(pthread_rwlock_t *);
int pthread_rwlock_wrlock(pthread_rwlock_t *);
int pthread_rwlock_unlock(pthread_rwlock_t *);
EOF
	printf '/* run-c-tests.sh cross-win: winpthreads is not in the headers package */\n' > "$stubs/pthread_time.h"
	cat > "$stubs/consumer.c" <<'EOF'
/* run-c-tests.sh cross-win: a plugin's calls of the core, as a builtin plugin redefines EXPORT */
#include "pharovm/asyncJobs.h"
#define EXPORT(returnType) static returnType
static int step(void *s, const AsyncStepContext *c) { (void)s; return async_cancelled(c) ? ASYNC_STEP_MORE : ASYNC_STEP_DONE; }
static const AsyncJobKind kind = { "x", step, 0 };
EXPORT(long long) consume(void);
EXPORT(long long) consume(void) { AsyncOwner *o = async_owner_new("x"); return async_submit(o, &kind, 0, 1, 0) + async_protocol(); }
__declspec(dllexport) long long primitiveConsume(void);
__declspec(dllexport) long long primitiveConsume(void) { return consume(); }
EOF
	ok=0
	for target in x86_64-w64-mingw32 aarch64-w64-mingw32; do
		dir=$build/cross-win/$target
		mkdir -p "$dir"
		win="--target=$target -nostdlibinc -isystem $stubs -isystem $mingw/clangarm64/include -fdeclspec -mms-bitfields
 -D_MT -DWIN32_LEAN_AND_MEAN -D_WIN32_WINNT=0x0600"
		# shellcheck disable=SC2086
		if ! { "$CLANG" $win $STRICT -O2 $INC -c "$ROOT/src/common/sqAsyncJobs.c" -o "$dir/sqAsyncJobs.o" &&
			"$CLANG" $win $STRICT -O2 $INC -c "$stubs/consumer.c" -o "$dir/consumer.o"; } > "$dir/build.log" 2>&1; then
			cat "$dir/build.log"
			echo "-- cross-win $target: BUILD FAILED"
			ok=1
			continue
		fi
		exports=$("$readobj" --coff-directives "$dir/sqAsyncJobs.o" | tr ' ' '\n' | sed -n 's/^-export:\([^,]*\).*/\1/p' | sort | tr '\n' ' ')
		expected=$(sed -n 's/^ASYNC_API([^)]*)[[:space:]]*\**[[:space:]]*\(async_[a-z_]*\)(.*/\1/p' "$ROOT/include/pharovm/asyncJobs.h" | sort | tr '\n' ' ')
		consumer=$("$readobj" --coff-directives "$dir/consumer.o" | tr ' ' '\n' | sed -n 's/^-export:\([^,]*\).*/\1/p' | sort | tr '\n' ' ')
		count=$(echo $exports | wc -w)
		if [ "$exports" = "$expected" ] && [ "$count" = 15 ] && [ "$consumer" = "primitiveConsume " ]; then
			echo "-- cross-win $target: 0 warnings; sqAsyncJobs.o exports the $count async_* functions, a plugin's object only its own"
		else
			echo "-- cross-win $target: FAILED: exports '$exports' (expected the 15 '$expected'), a plugin's '$consumer'"
			ok=1
		fi
		# the plugin, as plugins.cmake builds it (-Wno-ignored-qualifiers: virtualMachine.h's
		# volatile return types, not the plugin's)
		# shellcheck disable=SC2086
		if ! "$CLANG" $win $STRICT -Wno-ignored-qualifiers -O2 $INC -I"$ROOT/tests/semtable/include" \
				-I"$ROOT/include/pharovm" -I"$ROOT/include/pharovm/common" -I"$ROOT/include/pharovm/win" \
				-c "$ROOT/plugins/AsyncJobsPlugin/src/common/AsyncJobsPlugin.c" -o "$dir/AsyncJobsPlugin.o" \
				> "$dir/plugin.log" 2>&1; then
			cat "$dir/plugin.log"
			echo "-- cross-win $target: AsyncJobsPlugin.c BUILD FAILED"
			ok=1
			continue
		fi
		plugin=$("$readobj" --coff-directives "$dir/AsyncJobsPlugin.o" | tr ' ' '\n' | sed -n 's/^-export:\([^,]*\).*/\1/p' | sort | tr '\n' ' ')
		case " $plugin" in
		*" async_"*|" ") echo "-- cross-win $target: FAILED: AsyncJobsPlugin.o exports '$plugin'"; ok=1 ;;
		*) echo "-- cross-win $target: AsyncJobsPlugin.c 0 warnings, exports $(echo $plugin | wc -w) functions of its own" ;;
		esac
		if [ -z "$zstd" ]; then
			echo "-- cross-win $target: ZstdPlugin skipped (no --zstd)"
			continue
		fi
		zp=$ROOT/plugins/ZstdPlugin
		# shellcheck disable=SC2086
		if ! { "$CLANG" $win $STRICT -O2 $INC -I"$zp/include/common" -I"$zstd/lib" \
				-c "$zp/src/engine/zsEngine.c" -o "$dir/zsEngine.o" &&
			"$CLANG" $win $STRICT -Wno-ignored-qualifiers -O2 $INC -I"$ROOT/tests/semtable/include" \
				-I"$ROOT/include/pharovm" -I"$ROOT/include/pharovm/common" -I"$ROOT/include/pharovm/win" \
				-I"$zp/include/common" -I"$zstd/lib" -c "$zp/src/common/ZstdPlugin.c" -o "$dir/ZstdPlugin.o"; } \
				> "$dir/zstd.log" 2>&1; then
			cat "$dir/zstd.log"
			echo "-- cross-win $target: ZstdPlugin BUILD FAILED"
			ok=1
			continue
		fi
		plugin=$("$readobj" --coff-directives "$dir/ZstdPlugin.o" | tr ' ' '\n' | sed -n 's/^-export:\([^,]*\).*/\1/p' | sort | tr '\n' ' ')
		case " $plugin" in
		*" async_"*|*" zs_"*|" ") echo "-- cross-win $target: FAILED: ZstdPlugin.o exports '$plugin'"; ok=1 ;;
		*) echo "-- cross-win $target: ZstdPlugin.c and zsEngine.c 0 warnings, the glue exports $(echo $plugin | wc -w) functions of its own" ;;
		esac
	done
	return $ok
}

lane_semtable() {
	CC=$CLANG sh "$ROOT/tests/semtable/run.sh" --build "$build/semtable"
}

lanes=
for lane in $all_lanes; do
	if [ -n "$only" ]; then
		selected "$lane" || continue
	else
		case $lane in
		wasm) [ -n "$emsdk" ] || { echo "== wasm skipped: no --emsdk"; continue; } ;;
		cross-win) [ -n "$mingw" ] || { echo "== cross-win skipped: no --mingw-headers"; continue; } ;;
		fork|forksig) case $os in Linux|Darwin) ;; *) echo "== $lane skipped: $os"; continue ;; esac ;;
		signals|forkprep) [ "$os" = Linux ] || { echo "== $lane skipped: Linux only"; continue; } ;;
		esac
	fi
	lanes="$lanes $lane"
done
for lane in $lanes; do
	echo "== $lane"
	t0=$(date +%s)
	if "lane_$(echo "$lane" | tr '-' '_')"; then
		echo "== $lane: ok ($(( $(date +%s) - t0 )) s)"
	else
		echo "== $lane: FAILED"
		failed=1
	fi
done
[ -z "$keep" ] && rm -rf "$build"
if [ $failed = 0 ]; then echo "run-c-tests: all lanes passed:$lanes"; else echo "run-c-tests: FAILED"; fi
exit $failed
