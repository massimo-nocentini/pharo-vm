#!/bin/sh
# run-c-tests.sh - C-level tests of the ZstdPlugin: its engine
# (src/engine/zsEngine.c) on the asynchronous jobs of the VM core
# (src/common/sqAsyncJobs.c), with zstd 1.6.0 compiled as cmake/zstd.cmake
# compiles it, and the glue (src/common/ZstdPlugin.c) on a fake VM.
#
#   sh plugins/ZstdPlugin/tests/run-c-tests.sh [--zstd DIR|ARCHIVE]
#       [--vm-build DIR] [--emsdk DIR] [--build DIR] [--only LIST]
#       [--fuzz-seconds N] [--jobs N]
#
# zstd is compiled from the C files that cmake/zstd.cmake lists (its block
# `foreach(pharo_zstd_file IN ITEMS ...)`), with the definitions of its
# block `set(pharo_zstd_definitions ...)`, -fvisibility=hidden, natively
# ZSTD_MULTITHREAD and on x86_64 lib/decompress/huf_decompress_amd64.S, else
# ZSTD_DISABLE_ASM: the build of the plugin.  Never a build system of the
# archive.  The strict warning set (-Wall -Wextra -Werror) applies to the
# engine, the glue and the tests, not to zstd.  Objects of zstd are kept in
# the build directory per flavour (a stamp of the compiler and flags).
#
# Lanes:
#
#   zstd          tests/enginetest.c unit: the engine on the core's pool
#                 (clang -O2, and gcc -O2 -Wconversion on the engine), and on
#                 the slice runner alone (-DASYNC_THREADS=0, as on
#                 Emscripten): synchronous round trips (5 sizes, 3 kinds of
#                 data, 6 levels), streams in every chunking with and without
#                 zstd workers, concatenated and skippable frames, caps,
#                 truncated and corrupt input, windowLogMax, a broken stream
#                 (wrong pledged size, failed and cancelled jobs), a 1 GiB
#                 bomb stopped at a 64 MiB cap, the budget of held memory,
#                 partial takes, a free of a stream whose jobs run with zstd
#                 workers (no wait), zs_shutdown joining zstd's threads
#                 (Linux: /proc/self/task), slices of 5 ms (slice runner)
#   zstd-asan     the same, clang -O1 -g, ASan + UBSan
#                 (-fno-sanitize-recover=all), zstd instrumented too, leaks
#                 detected; pool and slices
#   zstd-tsan     the unit cases on the pool under TSan (zstd instrumented)
#   zstd-fuzz     tests/fuzz_engine.c with clang -fsanitize=fuzzer,address,
#                 undefined (zstd and the engine instrumented with
#                 fuzzer-no-link): first the seeds (frames of the pin made
#                 by the lane, empty input, garbage), then --fuzz-seconds of
#                 fuzzing; any crash, leak, sanitizer report or broken
#                 invariant fails
#   differential  the zstd CLI built from the same tree (programs/zstdcli.c,
#                 util.c, timefn.c, fileio.c, fileio_asyncio.c and the
#                 library, as the Makefile's zstd-small with
#                 ZSTD_MULTITHREAD: no benchmark, dictionary builder or
#                 legacy formats), then enginetest differential: every frame
#                 the engine makes (4 levels, with and without workers, 5
#                 sizes, 3 kinds) decodes with the CLI to the input, every
#                 frame the CLI makes (the same, -T, --single-thread,
#                 --check/--no-check, from a pipe with --long=27) decodes with
#                 the engine; a --long=28 frame is refused (windowLogMax 27)
#   zstd-unload   (Linux) tests/unloadtest.c: the engine and zstd as a shared
#                 library, dlopen'd; a level-19 compressor with 4 zstd workers
#                 fed 6 MiB; the plugin's shutdownModule (async_owner_shutdown
#                 then zs_shutdown) while they run, dlclose: the library
#                 unmapped, zstd's threads gone (/proc/self/task, by name),
#                 the core's pool threads kept, the process alive after; then
#                 the mutant without zs_shutdown must fail that check
#   zstd-wasm     emcc -m64 (-sMEMORY64=2, node of --emsdk): enginetest unit
#                 on the slice runner (ASYNC_THREADS 0), zstd as on Emscripten
#                 (ZSTD_DISABLE_ASM, no ZSTD_MULTITHREAD); needs --emsdk
#   glue          (needs --vm-build: the VM's headers) tests/gluetest.c on
#                 tests/fakevm.c with the glue, the engine, the core and zstd
#                 under ASan + UBSan: every primitive's argument checks
#                 (counts, exact classes, ranges, read-only destinations),
#                 answers and failures, a streamed round trip through the
#                 primitives, and the builtin table (-DSQUEAK_BUILTIN_PLUGIN,
#                 genPrimitiveTable.cmake's layout: 12 primitives and 4
#                 module functions)
#
# Options:
#   --zstd DIR|ARCHIVE  a zstd 1.6.0 tree, or the pinned archive
#                  zstd-1.6.0.tar.gz (its SHA256 checked against
#                  cmake/zstd.cmake, unpacked under --build); default: the
#                  tree the --vm-build tree fetched (<vm-build>/deps/zstd/*)
#   --vm-build DIR a configured native VM tree (its generated headers)
#   --emsdk DIR    the Emscripten SDK; default: $EMSDK
#   --build DIR    where to build (kept and reused); default: a temporary
#                  directory, removed at the end
#   --only LIST    comma-separated lanes; default: every lane that can run
#                  here (zstd-wasm without an SDK, glue without --vm-build and
#                  zstd-unload off Linux are skipped unless named)
#   --fuzz-seconds N  seconds of fuzzing (lane zstd-fuzz); default 60
#   --jobs N       parallel compilations of zstd; default 16
#
# Environment: CC_CLANG (default clang), CC_GCC (default gcc).
# Exits 1 when a lane fails, 2 on a usage error.

TESTS=$(cd "$(dirname "$0")" && pwd) || exit 2
PLUGIN=$(cd "$TESTS/.." && pwd)
ROOT=$(cd "$PLUGIN/../.." && pwd)
CLANG=${CC_CLANG:-clang}
GCC=${CC_GCC:-gcc}
zstd= vmbuild= emsdk=${EMSDK:-} build= only= fuzzSeconds=60 jobs=16
while [ $# -gt 0 ]; do
	case $1 in
	--zstd|--vm-build|--emsdk|--build|--only|--fuzz-seconds|--jobs)
		[ $# -ge 2 ] || { echo "run-c-tests: $1 needs a value" >&2; exit 2; } ;;
	esac
	case $1 in
	--zstd) zstd=$2; shift 2 ;;
	--vm-build) vmbuild=$2; shift 2 ;;
	--emsdk) emsdk=$2; shift 2 ;;
	--build) build=$2; shift 2 ;;
	--only) only=$2; shift 2 ;;
	--fuzz-seconds) fuzzSeconds=$2; shift 2 ;;
	--jobs) jobs=$2; shift 2 ;;
	*) echo "run-c-tests: unknown argument $1" >&2; exit 2 ;;
	esac
done
all_lanes="zstd zstd-asan zstd-tsan zstd-fuzz differential zstd-unload zstd-wasm glue"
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
else build=$(mktemp -d "${TMPDIR:-/tmp}/zstdtest.XXXXXX") || exit 2; keep=; fi
build=$(cd "$build" && pwd)
[ -n "$vmbuild" ] && vmbuild=$(cd "$vmbuild" && pwd)
os=$(uname -s)
arch=$(uname -m)
failed=0

# The pin, from cmake/zstd.cmake
CMAKE_FILE=$ROOT/cmake/zstd.cmake
PIN_SHA=$(sed -n 's/^set(PHARO_ZSTD_SHA256 \([0-9a-f]*\))$/\1/p' "$CMAKE_FILE")
[ ${#PIN_SHA} = 64 ] || { echo "run-c-tests: no PHARO_ZSTD_SHA256 in $CMAKE_FILE" >&2; exit 2; }
DEFINITIONS=$(sed -n '/^set(pharo_zstd_definitions$/,/^)$/p' "$CMAKE_FILE" | sed '1d;$d' | sed 's/^[[:space:]]*//;s/^/-D/' | tr '\n' ' ')
FILES=$(sed -n '/foreach(pharo_zstd_file IN ITEMS/,/)$/p' "$CMAKE_FILE" | tr ' ' '\n' | grep '\.c)*$' | tr -d ')' | tr '\n' ' ')
case $DEFINITIONS in *ZSTD_LEGACY_SUPPORT=0*) ;; *) echo "run-c-tests: cannot read pharo_zstd_definitions of $CMAKE_FILE" >&2; exit 2 ;; esac
[ "$(echo $FILES | wc -w)" -ge 20 ] || { echo "run-c-tests: cannot read the zstd sources of $CMAKE_FILE" >&2; exit 2; }

# The zstd tree
if [ -z "$zstd" ] && [ -n "$vmbuild" ]; then
	zstd=$(ls -d "$vmbuild"/deps/zstd/zstd-* 2>/dev/null | head -n 1)
fi
[ -n "$zstd" ] || { echo "run-c-tests: --zstd DIR|ARCHIVE (or --vm-build) is required" >&2; exit 2; }
if [ -f "$zstd" ]; then
	sha=$(sha256sum "$zstd" 2>/dev/null | cut -d' ' -f1)
	[ "$sha" = "$PIN_SHA" ] || { echo "run-c-tests: $zstd is not the pinned archive (SHA256 $sha, not $PIN_SHA)" >&2; exit 2; }
	if [ ! -f "$build/zstd-src/.stamp-$PIN_SHA" ]; then
		rm -rf "$build/zstd-src" && mkdir -p "$build/zstd-src" && tar -xzf "$zstd" -C "$build/zstd-src" &&
			touch "$build/zstd-src/.stamp-$PIN_SHA" || exit 2
	fi
	zstd=$(ls -d "$build"/zstd-src/zstd-* | head -n 1)
fi
zstd=$(cd "$zstd" && pwd)
grep -q '^#define ZSTD_VERSION_MINOR    6$' "$zstd/lib/zstd.h" && grep -q '^#define ZSTD_VERSION_RELEASE  0$' "$zstd/lib/zstd.h" ||
	{ echo "run-c-tests: $zstd is not zstd 1.6.0" >&2; exit 2; }
LIB=$zstd/lib

ENGINE=$PLUGIN/src/engine/zsEngine.c
CORE=$ROOT/src/common/sqAsyncJobs.c
INC="-I$ROOT/include -I$PLUGIN/include/common -I$LIB"
STRICT="-Wall -Wextra -Werror"

# zstdObjects FLAVOUR CC FLAGS...: compiles the library once per flavour into
# $build/zstd-FLAVOUR; prints the objects
zstdObjects() {
	flavour=$1 cc=$2
	shift 2
	dir=$build/zstd-$flavour
	extra=
	case "$flavour:$arch" in
	wasm:*) extra="-DZSTD_DISABLE_ASM" ;;
	*:x86_64) extra="-DZSTD_MULTITHREAD" ;;
	*) extra="-DZSTD_MULTITHREAD -DZSTD_DISABLE_ASM" ;;
	esac
	stamp="$cc $* $DEFINITIONS $extra $FILES $zstd"
	if [ ! -f "$dir/.stamp" ] || [ "$(cat "$dir/.stamp")" != "$stamp" ]; then
		rm -rf "$dir" && mkdir -p "$dir"
		sources=
		for f in $FILES; do sources="$sources $LIB/$f"; done
		case "$flavour:$arch" in wasm:*) ;; *:x86_64) sources="$sources $LIB/decompress/huf_decompress_amd64.S" ;; esac
		# shellcheck disable=SC2086
		if ! printf '%s\n' $sources | xargs -P "$jobs" -I{} sh -c \
			'f={}; o='"$dir"'/$(echo "$f" | sed "s|.*/lib/||; s|/|_|g").o; exec '"$cc $* -std=gnu99 -fvisibility=hidden $DEFINITIONS $extra -I$LIB"' -c "$f" -o "$o"' \
			> "$dir/build.log" 2>&1; then
			cat "$dir/build.log" >&2
			echo "-- zstd ($flavour): BUILD FAILED" >&2
			return 1
		fi
		echo "$stamp" > "$dir/.stamp"
	fi
	ls "$dir"/*.o
}

# run NAME LOG ARGS...: runs $build/NAME; sanitizer reports fail it
run() {
	name=$1 log=$2
	shift 2
	TSAN_OPTIONS="halt_on_error=1 exitcode=66 $TSAN_OPTIONS" \
	ASAN_OPTIONS="halt_on_error=1 detect_leaks=1 $ASAN_OPTIONS" \
	UBSAN_OPTIONS="halt_on_error=1 print_stacktrace=1 $UBSAN_OPTIONS" \
		"$build/$name" "$@" > "$build/$log" 2>&1
	rc=$?
	if [ $rc != 0 ] || grep -q 'WARNING: ThreadSanitizer\|ERROR: AddressSanitizer\|ERROR: LeakSanitizer\|runtime error' "$build/$log"; then
		grep -m 20 'FAILED\|ERROR\|WARNING\|runtime error' "$build/$log"
		tail -n 30 "$build/$log"
		echo "-- $name $*: FAILED (exit $rc)"
		return 1
	fi
	grep '^   (' "$build/$log"
	echo "-- $name $*: $(tail -n 1 "$build/$log")"
}

# enginetest NAME FLAVOUR CC FLAGS...: builds $build/NAME
enginetest() {
	name=$1 flavour=$2 cc=$3
	shift 3
	objects=$(zstdObjects "$flavour" "$cc" "$@") || return 1
	# shellcheck disable=SC2086
	if ! $cc "$@" -std=gnu11 $STRICT $INC -DZS_TESTING -o "$build/$name" "$TESTS/enginetest.c" "$ENGINE" "$CORE" $objects -lpthread \
			> "$build/$name.build.log" 2>&1; then
		cat "$build/$name.build.log"
		echo "-- $name: BUILD FAILED"
		return 1
	fi
}

lane_zstd() {
	enginetest unit-clang opt "$CLANG" -O2 -g && run unit-clang unit-clang.log unit || return 1
	# the engine alone with gcc's -Wconversion
	"$GCC" -O2 -std=gnu11 $STRICT -Wconversion -Wno-sign-conversion $INC -DZS_TESTING -c "$ENGINE" -o "$build/zsEngine-gcc.o" \
		> "$build/gcc-conversion.log" 2>&1 || { cat "$build/gcc-conversion.log"; echo "-- engine (gcc -Wconversion): FAILED"; return 1; }
	echo "-- engine (gcc -O2 -Wconversion): 0 warnings"
	enginetest unit-gcc opt-gcc "$GCC" -O2 && run unit-gcc unit-gcc.log unit || return 1
	enginetest unit-slices opt "$CLANG" -O2 -g -DASYNC_THREADS=0 && run unit-slices unit-slices.log unit
}

lane_zstd_asan() {
	san="-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all"
	# shellcheck disable=SC2086
	enginetest asan asan "$CLANG" $san && run asan asan.log unit || return 1
	# shellcheck disable=SC2086
	enginetest asan-slices asan "$CLANG" $san -DASYNC_THREADS=0 && run asan-slices asan-slices.log unit
}

lane_zstd_tsan() {
	enginetest tsan tsan "$CLANG" -O1 -g -fsanitize=thread && run tsan tsan.log unit
}

lane_zstd_fuzz() {
	san="-O1 -g -fno-omit-frame-pointer -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=all"
	# shellcheck disable=SC2086
	objects=$(zstdObjects fuzz "$CLANG" $san) || return 1
	# shellcheck disable=SC2086
	if ! "$CLANG" -O1 -g -fno-omit-frame-pointer -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -std=gnu11 $STRICT $INC \
			-DZS_TESTING -DASYNC_THREADS=0 -o "$build/fuzz" "$TESTS/fuzz_engine.c" "$ENGINE" "$CORE" $objects -lpthread \
			> "$build/fuzz.build.log" 2>&1; then
		cat "$build/fuzz.build.log"
		echo "-- fuzz: BUILD FAILED"
		return 1
	fi
	# seeds: frames of the pin (made by a small program on the same library)
	seeds=$build/fuzz-seeds corpus=$build/fuzz-corpus
	rm -rf "$seeds" && mkdir -p "$seeds" "$corpus"
	cat > "$build/seeds.c" <<'EOF'
/* run-c-tests.sh zstd-fuzz: seed inputs, a mode byte and two parameter bytes before each */
#include <stdio.h>
#include <string.h>
#include "zstd.h"
static void put(const char *dir, const char *name, int mode, const void *p, size_t n) {
	char path[4096]; FILE *f; unsigned char head[3] = { (unsigned char)mode, 0x40, 0x13 };
	snprintf(path, sizeof path, "%s/%s", dir, name);
	if ((f = fopen(path, "wb"))) { fwrite(head, 1, 3, f); fwrite(p, 1, n, f); fclose(f); }
}
int main(int argc, char **argv) {
	static char text[3000], frame[4000];
	size_t n;
	for (int i = 0; i < 3000; i++) text[i] = "abc de\nfgh"[(i * i) % 10];
	n = ZSTD_compress(frame, sizeof frame, text, sizeof text, 3);
	put(argv[1], "frame", 0, frame, n);
	put(argv[1], "frame-free", 2, frame, n);
	put(argv[1], "frame-cut", 0, frame, n - 5);
	put(argv[1], "text", 1, text, sizeof text);
	put(argv[1], "empty", 0, "", 0);
	put(argv[1], "garbage", 0, "not a frame at all", 18);
	return 0;
}
EOF
	# shellcheck disable=SC2086
	"$CLANG" -O1 -I"$LIB" $DEFINITIONS -o "$build/seeds" "$build/seeds.c" $(zstdObjects opt "$CLANG" -O2 -g) -lpthread \
		> "$build/seeds.build.log" 2>&1 && "$build/seeds" "$seeds" || { cat "$build/seeds.build.log"; echo "-- fuzz seeds: FAILED"; return 1; }
	if ! ASAN_OPTIONS="detect_leaks=1" "$build/fuzz" -artifact_prefix="$build/" -runs=0 "$seeds" > "$build/fuzz-seeds.log" 2>&1; then
		tail -n 40 "$build/fuzz-seeds.log"
		echo "-- fuzz seeds: FAILED"
		return 1
	fi
	echo "-- fuzz: the $(ls "$seeds" | wc -l) seeds pass"
	if ! ASAN_OPTIONS="detect_leaks=1" "$build/fuzz" -artifact_prefix="$build/" -print_final_stats=1 -max_total_time="$fuzzSeconds" -max_len=65536 \
			-timeout=30 -rss_limit_mb=4096 \
			"$corpus" "$seeds" > "$build/fuzz-run.log" 2>&1; then
		tail -n 40 "$build/fuzz-run.log"
		echo "-- fuzz: FAILED (the input is in $build, crash-*)"
		return 1
	fi
	echo "-- fuzz: $(grep -o '^Done [0-9]* runs in [0-9]* second' "$build/fuzz-run.log")s, corpus $(ls "$corpus" | wc -l), peak RSS $(grep -o 'stat::peak_rss_mb: *[0-9]*' "$build/fuzz-run.log" | grep -o '[0-9]*$') MB"
}

lane_differential() {
	cli=$build/zstd-cli
	objects=$(zstdObjects opt "$CLANG" -O2 -g) || return 1
	# shellcheck disable=SC2086
	if ! "$CLANG" -O2 -g0 -std=gnu99 -DZSTD_NOBENCH -DZSTD_NODICT -DZSTD_NOTRACE -DZSTD_MULTITHREAD $DEFINITIONS -I"$LIB" -I"$LIB/common" \
			-o "$cli" "$zstd/programs/zstdcli.c" "$zstd/programs/util.c" "$zstd/programs/timefn.c" "$zstd/programs/fileio.c" \
			"$zstd/programs/fileio_asyncio.c" $objects -lpthread > "$build/cli.build.log" 2>&1; then
		cat "$build/cli.build.log"
		echo "-- the zstd CLI: BUILD FAILED"
		return 1
	fi
	echo "-- the zstd CLI: $("$cli" -V)"
	enginetest unit-clang opt "$CLANG" -O2 -g || return 1
	mkdir -p "$build/differential"
	run unit-clang differential.log differential "$cli" "$build/differential"
}

lane_zstd_unload() {
	objects=$(zstdObjects pic "$CLANG" -O2 -g -fPIC) || return 1
	# shellcheck disable=SC2086
	if ! { "$CLANG" -O2 -g -fPIC -shared -std=gnu11 $STRICT $INC '-DZS_API=__attribute__((visibility("default")))' \
			-o "$build/libzsunload.so" "$ENGINE" $objects -lpthread &&
		"$CLANG" -O2 -g -std=gnu11 $STRICT $INC -rdynamic -o "$build/unloadtest" "$TESTS/unloadtest.c" "$CORE" -ldl -lpthread; } \
			> "$build/unload.build.log" 2>&1; then
		cat "$build/unload.build.log"
		echo "-- unload: BUILD FAILED"
		return 1
	fi
	exported=$(nm -D --defined-only "$build/libzsunload.so" | awk '{print $3}' | grep -c '^ZSTD_\|^XXH\|^HUF_\|^FSE_\|^POOL_')
	[ "$exported" = 0 ] || { echo "-- unload: the library exports $exported names of zstd"; return 1; }
	run unloadtest unload.log "$build/libzsunload.so" || return 1
	"$build/unloadtest" "$build/libzsunload.so" keep-pool > "$build/unload-mutant.log" 2>&1
	if grep -q '^unloadtest: ok' "$build/unload-mutant.log"; then
		cat "$build/unload-mutant.log"
		echo "-- unload: the mutant without zs_shutdown passed: the check sees nothing"
		return 1
	fi
	echo "-- unload: the mutant without zs_shutdown fails, as it must: $(grep -m 1 '^   (' "$build/unload-mutant.log" || echo 'it crashed')"
}

lane_zstd_wasm() {
	emcc=$emsdk/upstream/emscripten/emcc
	node=$(ls -d "$emsdk"/node/*/bin/node 2>/dev/null | sort -V | tail -n 1)
	if [ ! -x "$emcc" ] || [ ! -x "$node" ]; then
		echo "-- zstd-wasm: FAILED: --emsdk DIR with upstream/emscripten/emcc and node/*/bin/node is required"
		return 1
	fi
	objects=$(zstdObjects wasm "$emcc" -O2 -g0 -m64) || return 1
	# shellcheck disable=SC2086
	if ! "$emcc" -O2 -m64 -sMEMORY64=2 -sSTACK_SIZE=8MB -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4GB -sENVIRONMENT=node \
			-std=gnu11 $STRICT $INC -DZS_TESTING -o "$build/wasm.js" "$TESTS/enginetest.c" "$ENGINE" "$CORE" $objects \
			> "$build/wasm.build.log" 2>&1; then
		cat "$build/wasm.build.log"
		echo "-- zstd-wasm: BUILD FAILED"
		return 1
	fi
	if ! "$node" "$build/wasm.js" unit > "$build/wasm.log" 2>&1; then
		grep -m 20 FAILED "$build/wasm.log"
		tail -n 20 "$build/wasm.log"
		echo "-- zstd-wasm: FAILED"
		return 1
	fi
	grep '^   (' "$build/wasm.log"
	echo "-- zstd-wasm: $(tail -n 1 "$build/wasm.log")"
}

lane_glue() {
	if [ -z "$vmbuild" ]; then
		echo "-- glue: FAILED: --vm-build DIR, a configured VM tree with its generated sources, is required"
		return 1
	fi
	# the VM's headers: config.h of the --vm-build tree, interp.h of its
	# generated sources; the definitions every VM source gets (CMakeLists.txt)
	gen=$(sed -n 's/^GENERATED_SOURCE_DIR:[A-Z]*=//p' "$vmbuild/CMakeCache.txt")
	[ -n "$gen" ] || gen=$vmbuild
	case $os in Darwin) platform=osx ;; *) platform=unix ;; esac
	if [ ! -f "$vmbuild/build/include/pharovm/config.h" ] || [ ! -f "$gen/generated/64/vm/include/interp.h" ]; then
		echo "-- glue: FAILED: $vmbuild has no build/include/pharovm/config.h or no generated interp.h"
		return 1
	fi
	vminc="-DLSB_FIRST=1 -DIMMUTABILITY=1 -DCOGMTVM=0 -DDEBUGVM=0 -D_FILE_OFFSET_BITS=64 -I$ROOT/include -I$ROOT/include/pharovm
 -I$ROOT/include/pharovm/common -I$ROOT/include/pharovm/$platform -I$vmbuild/build/include/pharovm -I$gen/generated/64/vm/include"
	san="-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all"
	# shellcheck disable=SC2086
	objects=$(zstdObjects asan "$CLANG" $san) || return 1
	# the core and the engine without the VM's headers (whose assert.h is the VM's)
	# shellcheck disable=SC2086
	if ! { "$CLANG" $san -std=gnu11 $STRICT $INC -c "$CORE" -o "$build/glue-core.o" &&
		"$CLANG" $san -std=gnu11 $STRICT $INC -DZS_TESTING -c "$ENGINE" -o "$build/glue-engine.o"; } > "$build/glue-core.build.log" 2>&1; then
		cat "$build/glue-core.build.log"
		echo "-- glue: BUILD FAILED (core, engine)"
		return 1
	fi
	for mode in shared builtin; do
		def=
		[ $mode = builtin ] && def="-DSQUEAK_BUILTIN_PLUGIN -DGLUE_BUILTIN"
		# shellcheck disable=SC2086
		if ! "$CLANG" $san -std=gnu11 -Wall -Werror $def $vminc $INC -DZS_TESTING -o "$build/glue-$mode" \
				"$TESTS/gluetest.c" "$TESTS/fakevm.c" "$PLUGIN/src/common/ZstdPlugin.c" "$build/glue-engine.o" "$build/glue-core.o" \
				$objects -lpthread \
				> "$build/glue-$mode.build.log" 2>&1; then
			cat "$build/glue-$mode.build.log"
			echo "-- glue ($mode): BUILD FAILED"
			return 1
		fi
		run "glue-$mode" "glue-$mode.log" || return 1
	done
	# the builtin table, as cmake/emscripten/genPrimitiveTable.cmake reads it
	rows=$(grep -c '^	{(void\*)_m, "primitive[A-Za-z]*\\000\\000", (void\*)primitive[A-Za-z]*},$' "$PLUGIN/src/common/ZstdPlugin.c")
	depths=$(grep -c '^EXPORT(signed char) primitive[A-Za-z]*AccessorDepth = 0;$' "$PLUGIN/src/common/ZstdPlugin.c")
	[ "$rows" = 12 ] && [ "$depths" = 12 ] || { echo "-- glue: the table has $rows primitive rows and $depths accessor depths, not 12"; return 1; }
	echo "-- glue: the builtin table has the 12 primitives (and their 12 accessor depths)"
}

lanes=
for lane in $all_lanes; do
	if [ -n "$only" ]; then
		selected "$lane" || continue
	else
		case $lane in
		zstd-wasm) [ -n "$emsdk" ] || { echo "== zstd-wasm skipped: no --emsdk"; continue; } ;;
		glue) [ -n "$vmbuild" ] || { echo "== glue skipped: no --vm-build"; continue; } ;;
		zstd-unload) [ "$os" = Linux ] || { echo "== zstd-unload skipped: Linux only"; continue; } ;;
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
