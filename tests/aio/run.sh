#!/bin/sh
# run.sh - the tests of the VM's aio (aioTest.c, tickTest.c); no VM, image or build
#
#   sh run.sh [--source FILE] [--tree DIR] [--build DIR] [--zig PATH] [CASE]...
#
#   aio    aioTest.c, which includes src/unix/aio.c (src/osx/aioOSX.c on macOS): which
#          events reach a handler, and how often.  CASEs name some of its cases;
#   tick   tickTest.c, with the real sqTicker.c, heartbeat.c and utils.c: the event check
#          of a busy image polls for i/o, once per heartbeat;
#   cross-macos   only with --zig: aioOSX.c, sqTicker.c, heartbeat.c, utils.c and the two
#          tests compile for macOS, on arm64 and x86_64.
#
# The first two run under AddressSanitizer and UndefinedBehaviorSanitizer, with the
# headers in tests/semtable/include standing in for the generated config.h and interp.h.
#
#   --source FILE  test another aio.c, e.g. an earlier one, to see it fail:
#                  git show f1b3276f1:src/unix/aio.c > old.c
#   --tree DIR     test the sources of another checkout
#   --build DIR    where to build (kept); default: a temporary directory, removed
#
# Environment: CC (default clang).  64-bit Linux, macOS (cases that name epoll: Linux only).
# Exit status 1 when a test fails, 2 on a build error.

TESTS=$(cd "$(dirname "$0")" && pwd) || exit 2
ROOT=$(cd "$TESTS/../.." && pwd)
source= build= zig=
while [ $# -gt 0 ]; do
	case $1 in
	--source) source=$(cd "$(dirname "$2")" && pwd)/$(basename "$2"); shift 2 ;;
	--tree) ROOT=$(cd "$2" && pwd) || exit 2; shift 2 ;;
	--build) build=$2; shift 2 ;;
	--zig) zig=$2; shift 2 ;;
	-*) echo "unknown option $1" >&2; exit 2 ;;
	*) break ;;
	esac
done
CC=${CC:-clang}
case $(uname -s) in Linux) platform=unix; aio=unix/aio.c ;; *) platform=osx; aio=osx/aioOSX.c ;; esac
source=${source:-$ROOT/src/$aio}
[ -f "$source" ] || { echo "no source $source" >&2; exit 2; }
if [ -n "$build" ]; then mkdir -p "$build" || exit 2; keep=1
else build=$(mktemp -d "${TMPDIR:-/tmp}/aio.XXXXXX") || exit 2; keep=; fi

INC="-I$TESTS/../semtable/include -I$ROOT/include -I$ROOT/include/pharovm -I$ROOT/include/pharovm/common"
DEFS="-DNDEBUG -DSOURCE_PATH_SIZE=0 -DLSB_FIRST=1 -DCOGMTVM=0 -DHAVE_TM_GMTOFF=1 -DHAVE_BZERO=1
      -DHEARTBEAT_SOURCE=\"$ROOT/src/common/heartbeat.c\"
      -DVM_BUILD_STRING=\"\" -DVM_BUILD_SOURCE_STRING=\"\" -DOS_TYPE=\"\" -DVM_TARGET_OS=\"\" -DVM_TARGET_CPU=\"\""
hasPollReady() { if grep -q aioPollReady "$1"; then echo 1; else echo 0; fi; }

finish() { [ -z "$keep" ] && rm -rf "$build"; exit "$1"; }
compile() { # <name of the log> <command>...
	log=$build/$1.build.log; shift
	"$@" > "$log" 2>&1 && return
	cat "$log" >&2
	echo "BUILD FAILED: $*" >&2
	finish 2
}

SAN="-g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined"
# shellcheck disable=SC2086
compile aio $CC $SAN $DEFS $INC "-I$ROOT/include/pharovm/$platform" "-DAIO_SOURCE=\"$source\"" \
	-DAIO_HAS_POLL_READY="$(hasPollReady "$source")" -o "$build/aioTest" "$TESTS/aioTest.c"
# shellcheck disable=SC2086
compile tick $CC $SAN $DEFS $INC "-I$ROOT/include/pharovm/$platform" -o "$build/tickTest" \
	"$TESTS/tickTest.c" "$ROOT/src/common/sqTicker.c" "$ROOT/src/utils.c" -lpthread

status=0
export ASAN_OPTIONS="detect_leaks=0 $ASAN_OPTIONS"
"$build/aioTest" "$@" || status=1
"$build/tickTest" || status=1

if [ -n "$zig" ]; then
	for target in aarch64-macos.11.0 x86_64-macos.11.0; do
		for file in "$ROOT/src/osx/aioOSX.c" "$ROOT/src/common/sqTicker.c" "$ROOT/src/common/heartbeat.c" \
			"$ROOT/src/utils.c" "$TESTS/aioTest.c" "$TESTS/tickTest.c"; do
			name=$(basename "$file" .c)
			# shellcheck disable=SC2086
			compile "$name-$target" "$zig" cc -target $target -c $DEFS $INC "-I$ROOT/include/pharovm/osx" \
				"-DAIO_SOURCE=\"$ROOT/src/osx/aioOSX.c\"" -DAIO_HAS_POLL_READY="$(hasPollReady "$ROOT/src/osx/aioOSX.c")" \
				-o "$build/$name-$target.o" "$file"
		done
		echo "cross-macos $target: ok ($(cat "$build"/*-"$target".build.log | grep -c 'warning:') warnings)"
	done
fi
finish $status
