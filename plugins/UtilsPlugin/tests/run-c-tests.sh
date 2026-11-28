#!/bin/sh
# run-c-tests.sh -- the C tests of the UtilsPlugin's engine (upEngine.h),
# without a VM: tests/enginetest.c with src/engine/upEngine.c, against
# Knuth's rng-double.c compiled as he wrote it (knuthref, its main renamed
# on the command line, so that the file stays unchanged), Vigna's
# splitmix64.c with its own names (tests/vignaref.c includes it unchanged)
# and Ryu's d2s.c as Ulf Adams wrote it (ryuref, src/ryu).
#
#   sh run-c-tests.sh [--build <dir>] [--cc <compiler>] [--only engine,engine-asan]
#
# Lanes:
#   engine       -O2 -ffp-contract=off, the flags of the plugin
#   engine-asan  the same with AddressSanitizer and UBSan (skipped when the
#                compiler cannot link them), on a tenth of the random
#                Floats and decimals (enginetest --quick)
# Also checks that src/knuth/rng-double.c is Knuth's file,
# src/vigna/splitmix64.c Vigna's and the files of src/ryu those of Ryu at
# commit 4c0618b (their SHA256), and, when python3 is there, that
# src/engine/upPow10.h is the table that tools/pow10table.py writes.
# Prints one line per lane and exits non-zero when one failed.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
plugin=$(dirname "$here")
build=${TMPDIR:-/tmp}/utilsplugin-ctests.$$
cc=${CC:-cc}
only=engine,engine-asan
while [ $# -gt 0 ]; do
	case $1 in
	--build) build=$2; shift 2 ;;
	--cc) cc=$2; shift 2 ;;
	--only) only=$2; shift 2 ;;
	*) echo "run-c-tests.sh: unknown option $1" >&2; exit 2 ;;
	esac
done
mkdir -p "$build"

sha256() {
	if command -v sha256sum >/dev/null 2>&1; then
		sha256sum "$1" | cut -d' ' -f1
	else
		shasum -a 256 "$1" | cut -d' ' -f1
	fi
}
knuth_sha256=e8bc0a86c3da0ad50479ced63125c004583459703e88ff276452dc1a48c46fed
sum=$(sha256 "$plugin/src/knuth/rng-double.c")
if [ "$sum" != "$knuth_sha256" ]; then
	echo "rng-double.c: FAIL, not Knuth's file (SHA256 $sum)"
	exit 1
fi
echo "rng-double.c: Knuth's file"
vigna_sha256=675db831e667d8b505aecf10e084d51943f5ef4b59beaef18624ee5d8f23a45b
sum=$(sha256 "$plugin/src/vigna/splitmix64.c")
if [ "$sum" != "$vigna_sha256" ]; then
	echo "splitmix64.c: FAIL, not Vigna's file (SHA256 $sum)"
	exit 1
fi
echo "splitmix64.c: Vigna's file"
# the files of github.com/ulfjack/ryu at commit
# 4c0618b0e44f7ef027ebae05d2cc7812048f7c8f, unchanged
for entry in \
	common.h:0bbd71d26da6193e678d0776cf418f43f287c73d6fd6725353df0aadf70f2a19 \
	d2s.c:d24323c7eb77d63f1e52c415212b50060b776f0883525d907d04954fcd48cf64 \
	d2s_full_table.h:2618f6e5fae6c4443899b184efe3d08295dd267dc9f1a994c983c7caca59ebe6 \
	d2s_intrinsics.h:1d05702f2edacce428223d4b43dd3095c1bd1f3ad30128ce1761d84356dddc7d \
	digit_table.h:8b782573abc0b8554d74163ae6c02f0beb5c30d1e63eaebdb0ddf2c98d817e01 \
	ryu.h:b7feab0ba1df5e9ef3d602f386592ad152491405e49b408fb21c0e0e9e6bfb16 \
	LICENSE-Apache2:c71d239df91726fc519c6eb72d318ec65820627232b2f796219e87dcf35d0ab4 \
	LICENSE-Boost:c9bff75738922193e67fa726fa225535870d2aa1059f91452c411736284ad566; do
	file=${entry%%:*}
	sum=$(sha256 "$plugin/src/ryu/$file")
	if [ "$sum" != "${entry#*:}" ]; then
		echo "ryu/$file: FAIL, not Ryu's file (SHA256 $sum)"
		exit 1
	fi
done
echo "src/ryu: Ryu's files"
if command -v python3 >/dev/null 2>&1; then
	python3 "$plugin/tools/pow10table.py" --check "$plugin/src/engine/upPow10.h"
fi

status=0
lane() {
	name=$1; args=$2; shift 2
	case ",$only," in *",$name,"*) ;; *) return 0 ;; esac
	out=$build/$name
	mkdir -p "$out"
	# Knuth's file, as it is: only its main renamed
	if ! "$cc" "$@" -w -Dmain=knuth_rng_double_main -c "$plugin/src/knuth/rng-double.c" -o "$out/knuthref.o" 2>"$out/build.log" \
	|| ! "$cc" "$@" -Wall -Wextra -c "$here/vignaref.c" -o "$out/vignaref.o" 2>>"$out/build.log" \
	|| ! "$cc" "$@" -Wall -Wextra -I"$plugin/src" -c "$plugin/src/ryu/d2s.c" -o "$out/ryuref.o" 2>>"$out/build.log" \
	|| ! "$cc" "$@" -Wall -Wextra -I"$plugin/include/common" -I"$plugin/src" -c "$plugin/src/engine/upEngine.c" -o "$out/upEngine.o" 2>>"$out/build.log" \
	|| ! "$cc" "$@" -Wall -Wextra -I"$plugin/include/common" -c "$here/enginetest.c" -o "$out/enginetest.o" 2>>"$out/build.log" \
	|| ! "$cc" "$@" "$out/enginetest.o" "$out/upEngine.o" "$out/knuthref.o" "$out/vignaref.o" "$out/ryuref.o" -lm -o "$out/enginetest" 2>>"$out/build.log"; then
		if [ "$name" = engine-asan ] && grep -q -i 'sanitizer\|asan' "$out/build.log"; then
			echo "$name: skipped (no sanitizers)"
			return 0
		fi
		echo "$name: FAIL (build)"; cat "$out/build.log"; status=1; return 0
	fi
	if [ -s "$out/build.log" ]; then
		echo "$name: warnings"; cat "$out/build.log"
	fi
	# shellcheck disable=SC2086
	if result=$("$out/enginetest" $args 2>&1); then
		echo "$name: $result"
	else
		echo "$name: FAIL"; echo "$result"; status=1
	fi
}

lane engine "" -O2 -ffp-contract=off
lane engine-asan --quick -O1 -g -ffp-contract=off -fsanitize=address,undefined -fno-sanitize-recover=all
exit $status
