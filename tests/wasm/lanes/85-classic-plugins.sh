#!/bin/sh
# 85-classic-plugins - the Matrix2x3Plugin, the BMPReadWriterPlugin and the
# MD5Plugin, built in, against the Smalltalk code of the stock image
#
# build-wasm/node/pharo on copies of the stock image runs
# tests/wasm/st/classic-plugins.st, with CLASSIC_PLUGINS naming the plugins
# that the CMake cache of the build turns on (FEATURE_PLUGIN_MATRIX2X3 and
# FEATURE_PLUGIN_BMPREADWRITER, on by default; FEATURE_PLUGIN_MD5, off):
#
#   builtin-*          Smalltalk vm listBuiltinModules has '<plugin> (i)'
#                      exactly for the plugins that are on;
#   matrix-primitives  the 7 primitives of MatrixTransform2x3 answer (a method
#                      of the same pragma whose code answers #fallback does
#                      not answer it);
#   matrix-equal       localPointToGlobal:, globalPointToLocal:, their
#                      rectangle forms and composedWithLocal:into: answer what
#                      the code of those methods without the primitive answers
#                      (the code of a VM without the plugin), for 11 matrices
#                      (rotations, scales, offsets, a singular one, an inverse)
#                      and 21 points (halves, negative ones, 2^59, 2^60, 1e300,
#                      a Fraction, a NaN) and 3 rectangles;
#   matrix-identity    isIdentity and isPureTranslation are right, while the
#                      code of the image without the primitive answers false
#                      for the identity (it tests a21 = 1.0 and a22 = 0.0);
#   matrix-readonly    composing into a read-only matrix fails with
#                      #'no modification';
#   bmp-primitives     the 2 primitives of BMPReadWriter answer;
#   bmp-equal          the BMPs written and read of 5 Forms of 32 bits are those
#                      of the code without the primitives, and read back as
#                      written (black is read as 16rFF000001, as by that code);
#   bmp-refused        a start index of 0, a line past the end of the Bitmap
#                      and a read-only Bitmap fail, and the image signals;
#   md5-stock          with the MD5Plugin, MD5 hashMessage: of the stock image
#                      fails (its state is a read-only literal);
#   md5-equal          with MD5>>#initialize copying that literal, the hashes of
#                      0 to 130 bytes, 1000 and 65536 are those of
#                      MD5NonPrimitive, and three digests are the known ones
#                      (of '', 'abc' and of 1 MiB);
#   md5-readonly       a read-only state fails with #'no modification', and a
#                      block of 63 bytes with #'bad argument';
#   suites             BMPReadWriterTest and ImageReadWriterTest of the image
#                      pass, and MD5Test when the MD5Plugin is off.
#
# Skipped when the build has none of the three.  Written for Pharo 15 and
# run on it; Pharo 12 has the same classes.
#
# Environment (from make wasm-check): NODE, WASM_DIR, SRCDIR, TEST_DIR, and
# WASM_CHECK_TIMEOUT (see lib/common.sh).

SRCDIR=$(cd "${SRCDIR:-$(dirname "$0")/../../..}" && pwd)
TEST_DIR=${TEST_DIR:+$TEST_DIR/85-classic-plugins}
# (the defaults of WASM_DIR, TEST_DIR and NODE, and the checks)
. "$SRCDIR/tests/wasm/lib/common.sh"
lane=classic
LANE_ST=$SRCDIR/tests/wasm/st/classic-plugins.st
cache=$WASM_DIR/cmake/CMakeCache.txt

on() { grep -Eiq "^FEATURE_PLUGIN_$1:BOOL=(ON|TRUE|YES|Y|1)\$" "$cache" 2>/dev/null; }
plugins=
on MATRIX2X3 && plugins="$plugins Matrix2x3Plugin"
on BMPREADWRITER && plugins="$plugins BMPReadWriterPlugin"
on MD5 && plugins="$plugins MD5Plugin"
if test -z "$plugins"; then
    skip "the build has none of the Matrix2x3Plugin, the BMPReadWriterPlugin and the MD5Plugin"
fi
if ! test -f "$WASM_DIR/node/pharo"; then
    echo "FAIL 85-classic-plugins: no $WASM_DIR/node/pharo (make wasm)"
    exit 1
fi
version=$(cat "$WASM_DIR/image/stock/pharo.version" 2>/dev/null)
echo "85-classic-plugins: $WASM_DIR/node/pharo, Pharo $version, plugins:$plugins"

pharo_run() { limit "$timeout" "$WASM_DIR/node/pharo" "$@"; }
P="pharo_run --headless Pharo.image --no-default-preferences"
classic() ( CLASSIC_PLUGINS=$plugins; export CLASSIC_PLUGINS; $P st --quit "$LANE_ST" )

# the lines that classic-plugins.st prints, in its order
lines="builtin-Matrix2x3Plugin builtin-BMPReadWriterPlugin builtin-MD5Plugin"
on MATRIX2X3 && lines="$lines matrix-primitives matrix-equal matrix-identity matrix-readonly"
on BMPREADWRITER && lines="$lines bmp-primitives bmp-equal bmp-refused"
on MD5 && lines="$lines md5-stock md5-equal md5-readonly"

fresh compare
if run compare classic; then
    if test "$status" -ne 0; then
	fail compare "exit status $status"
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
	    fail compare "unexpected output: $(grep -v -E '^[a-zA-Z0-9-]+ (ok|FAIL)' smoke.out | head -n 1)"
	fi
    fi
fi

suites="BMPReadWriterTest ImageReadWriterTest"
on MD5 || suites="$suites MD5Test"
fresh suites
expect suites "#(true true$(on MD5 || echo ' true'))" $P eval \
    "(#($suites) collect: [:n | | r | r := (Smalltalk at: n) suite run. r runCount > 0 and: [r hasPassed]]) asArray"

finish 85-classic-plugins
