#!/bin/sh
# 86-zip - the ZipPlugin, built in, against the Smalltalk code of the image
#
# build-wasm/node/pharo on copies of an image runs tests/wasm/st/zip-plugin.st.
# The image is the stock image of the build, or the directory ZIP_LANE_IMAGE
# (one .image with its .changes and .sources: a Pharo 12, 13 or 14, which
# calls the plugin as it is).  When the six methods that call the plugin lack
# their primitive (Pharo 15), the script files in tests/wasm/st/zip-overrides.st
# first: the methods of VM-Plugins-Primitives-Overrides.  The checks compare
# each answer with the plugin with the answer of the same methods without
# their primitive (the code that runs on a VM without the plugin):
#
#   builtin-ZipPlugin  Smalltalk vm listBuiltinModules has 'ZipPlugin (i)';
#   zip-methods        the six methods call the plugin (stock, or filed in);
#   zip-primitives     during a gzip, a zlib and a PNG round trip each of the
#                      six primitives answers, and none fails;
#   checksums-equal    CRC-32 and Adler-32 of 308 lengths (0 to 300, 1000,
#                      4095 to 4097, 65535, 65536, 100000) from 8 values at 13
#                      offsets, and the check values of '123456789';
#   checksums-args     indices out of range, empty ranges, values of more than
#                      32 bits or negative, collections that are not of bytes:
#                      the same answers or the same errors;
#   deflate-equal      the bytes of GZipWriteStream and ZLibWriteStream for 8
#                      data (text, runs, random bytes, empty...) written in
#                      chunks of random sizes, at every level the image has
#                      (Pharo 15: 0 to 9), byte after byte, and with a preset
#                      dictionary (Pharo 15); then read back;
#   inflate-vectors    8 streams of Python's zlib (raw deflate at levels 1 and
#                      9, fixed codes, stored, long runs, Z_RLE; zlib; gzip);
#   inflate-corrupt    2438 truncated or corrupt streams and random bytes: the
#                      same bytes or the same error;
#   inflate-refused    21 receivers and tables (positions before the start,
#                      bit buffers out of range, reads past the source and the
#                      tables, 17 bits, 17 sub tables, a distance before the
#                      start, a length of 0, read-only objects...) that the
#                      primitive refuses without changing the receiver, and the
#                      same outcome as without it;
#   deflate-refused    the same for 16 states of ZipWriteStream;
#   encoder-refused    the same for 10 states of ZipEncoder and its streams;
#   hash-tables        updateHashTable:delta: on entries of up to 32 bits;
#   gzip-read          what the plugin wrote, read without it;
#   png-equal          PNGs of 7 Forms of 32, 16, 8 and 1 bits, written and read;
#   suites             the TestCases of Compression-Tests and PNGReadWriterTest
#                      fail the same tests with and without the plugin (none,
#                      on Pharo 12 and 15).
#
# Skipped when the build has no ZipPlugin (FEATURE_PLUGIN_ZIP).
#
# Environment (from make wasm-check): NODE, WASM_DIR, SRCDIR, TEST_DIR, and
# WASM_CHECK_TIMEOUT (see lib/common.sh); ZIP_LANE_IMAGE, above.

SRCDIR=$(cd "${SRCDIR:-$(dirname "$0")/../../..}" && pwd)
TEST_DIR=${TEST_DIR:+$TEST_DIR/86-zip}
# (the defaults of WASM_DIR, TEST_DIR and NODE, and the checks)
. "$SRCDIR/tests/wasm/lib/common.sh"
lane=zip
LANE_ST=$SRCDIR/tests/wasm/st/zip-plugin.st
ZIP_OVERRIDES=$SRCDIR/tests/wasm/st/zip-overrides.st
export ZIP_OVERRIDES
cache=$WASM_DIR/cmake/CMakeCache.txt
image=${ZIP_LANE_IMAGE:-$WASM_DIR/image/stock}

if ! grep -Eiq '^FEATURE_PLUGIN_ZIP:BOOL=(ON|TRUE|YES|Y|1)$' "$cache" 2>/dev/null; then
    skip "the build has no ZipPlugin (FEATURE_PLUGIN_ZIP)"
fi
if ! test -f "$WASM_DIR/node/pharo"; then
    echo "FAIL 86-zip: no $WASM_DIR/node/pharo (make wasm)"
    exit 1
fi
version=$(cat "$image/pharo.version" 2>/dev/null || ls "$image"/*.sources 2>/dev/null | sed 's|.*/||')
echo "86-zip: $WASM_DIR/node/pharo, image $image ($version)"

pharo_run() { limit "$timeout" "$WASM_DIR/node/pharo" "$@"; }
P="pharo_run --headless Pharo.image --no-default-preferences"
zip_part() ( ZIP_LANE_PART=$1; export ZIP_LANE_PART; $P st --quit "$LANE_ST" )

# the lines that zip-plugin.st prints, in its order, for each part
compare_lines="builtin-ZipPlugin zip-methods zip-primitives checksums-equal checksums-args
 deflate-equal inflate-vectors inflate-corrupt inflate-refused deflate-refused encoder-refused
 hash-tables gzip-read png-equal"

part() {
    name=$1; lines=$2
    fresh "$name" "$image"
    if run "$name" zip_part "$name"; then
	if test "$status" -ne 0; then
	    fail "$name" "exit status $status: $(grep -m 1 -i 'error' smoke.err)"
	else
	    # (every line is a check of its own: the run counted one)
	    checks=$((checks - 1))
	    for l in $lines; do
		checks=$((checks + 1))
		got=$(grep "^$l " smoke.out | head -n 1)
		case $got in
		"$l ok"*) got=${got#"$l ok"}; ok "$l" "${got# }" ;;
		'') fail "$l" "no line '$l ...'" ;;
		*) fail "$l" "$got" ;;
		esac
	    done
	    if grep -v -E '^[a-zA-Z0-9-]+ (ok|FAIL)' smoke.out | grep -q .; then
		fail "$name" "unexpected output: $(grep -v -E '^[a-zA-Z0-9-]+ (ok|FAIL)' smoke.out | head -n 1)"
	    fi
	fi
    fi
}

part compare "$compare_lines"
part suites suites

finish 86-zip
