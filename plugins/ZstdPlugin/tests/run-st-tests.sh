#!/bin/sh
# run-st-tests.sh - the Smalltalk tests of the ZstdPlugin on a VM
#
#   sh run-st-tests.sh <vm-dir> <image.zip | X.image>
#
# <vm-dir> holds the VM, pharo, and its plugins (build/vm of a native build,
# the unzipped VM of a package, whose plugins are in lib/, or node/ of make
# wasm); <image> is a Pharo 12 to 15 image, zipped or not.  The script runs
# <vm-dir>/pharo with LD_LIBRARY_PATH: it is for Linux and WebAssembly VMs
# (on macOS only Pharo.app/Contents/MacOS on a case-insensitive file system
# could pass for <vm-dir>, untested; not on Windows).  The script works
# on a copy of the image in a directory of its own (ZSTD_WORK_DIR, or a new
# one in TMPDIR), and:
#
#   load     load-zstd.st loads the Smalltalk code with Metacello from the
#            submodule plugins/ZstdPlugin/zstd.st (git submodule update
#            --init): the groups of ZSTD_GROUPS of BaselineOfZstd, whose
#            dependency, the group Async of vm-plugins-primitives.st (the
#            image's half of the asynchronous jobs), is locked to the submodule
#            plugins/UtilsPlugin/vm-plugins-primitives.st; with its checks (a
#            round trip, synchronous and by the jobs, no undeclared variable,
#            zstd prefixes on the extension methods); the image is saved, and
#            the banner 'Zstd: loaded, protocol 1, plugin ZstdPlugin 1.0 zstd
#            1.6.0 workers <N> threads <T>' or 'Zstd: loaded, no plugin' must be
#            printed;
#   plugin   the image must find the plugin (and the AsyncJobsPlugin) when
#            ZSTD_EXPECT_PLUGIN is yes (by default when <vm-dir> or
#            <vm-dir>/lib holds libZstdPlugin.so, or <vm-dir>/Plugins
#            libZstdPlugin.dylib), and must not when it is no; set it to yes
#            for a VM whose plugin is elsewhere or builtin (WebAssembly), else
#            it is any: the tests that need the plugin would else skip
#            themselves, which the JUnit file counts as passes, and a run where
#            everything skipped would pass as green;
#   test     every test package that the groups loaded (Zstd-Tests), as
#            load-zstd.st lists them;
#   restart  (with the plugin) scripts/restart.st of the Smalltalk code, run
#            twice on a copy of the loaded image: a save and a restart while
#            jobs run (waiting compress: and decompress:maxSize:, streams, an
#            AsyncJob); it must print 'Zstd restart ok'.
#
# A JUnit file of each package is left in the directory.  The status is 0
# when every step passed.  The plugin is never hidden by deleting it (a VM
# of a build tree finds it through its absolute RUNPATH): the tests hide it
# with ZstdPrimitives missing: true during: [ ... ], and a run with no plugin
# takes a VM without it (ZSTD_EXPECT_PLUGIN=no).  Metacello makes UUIDs:
# <vm-dir> needs the UUIDPlugin.
#
# Environment: ZSTD_GROUPS (the groups to load, 'Core Tests' by default;
# 'Core Tests Benchmarks' adds Zstd-Benchmarks, which no test runs),
# ZSTD_EXPECT_PLUGIN (yes, no or any), ZSTD_PLUGIN_DIR (the directory of
# the plugin, by default the one above this script), ZSTD_ST_DIR (the
# repository of the Smalltalk code, by default zstd.st there), ZSTD_VPP_DIR
# (the repository of vm-plugins-primitives.st, by default
# ../UtilsPlugin/vm-plugins-primitives.st from the plugin's directory),
# ZSTD_LOADER (another loader script), ZSTD_WORK_DIR and ZSTD_TIMEOUT
# (seconds a step may take, 3600 by default).
#
# plugins/ZstdPlugin/README.md (Tests):
#   plugin      sh run-st-tests.sh build/build/vm <image>
#   no plugin   ZSTD_EXPECT_PLUGIN=no sh run-st-tests.sh <vm-dir without the plugin> <image>

if test $# -ne 2; then
    echo "usage: $0 <vm-dir> <image.zip | X.image>" >&2
    exit 2
fi
VM_DIR=$(cd "$1" && pwd) || exit 2
IMAGE=$2
if test -n "$ZSTD_PLUGIN_DIR"; then
    PLUGIN=$(cd "$ZSTD_PLUGIN_DIR" && pwd) || exit 2
else
    PLUGIN=$(cd "$(dirname "$0")/.." && pwd)
fi
load_groups=${ZSTD_GROUPS:-'Core Tests'}
expect=${ZSTD_EXPECT_PLUGIN:-}
if test -z "$expect"; then
    expect=any
    if test -f "$VM_DIR/libZstdPlugin.so" || test -f "$VM_DIR/lib/libZstdPlugin.so" \
	|| test -f "$VM_DIR/Plugins/libZstdPlugin.dylib"; then
	expect=yes
    fi
fi
case $expect in
yes|no|any) ;;
*) echo "usage: ZSTD_EXPECT_PLUGIN is yes, no or any, not '$expect'" >&2; exit 2 ;;
esac

if ! test -x "$VM_DIR/pharo"; then
    echo "FAIL: no $VM_DIR/pharo" >&2
    exit 1
fi
ST=$(cd "${ZSTD_ST_DIR:-$PLUGIN/zstd.st}" 2>/dev/null && pwd)
if test -z "$ST" || ! test -d "$ST/src/BaselineOfZstd"; then
    echo "FAIL: no BaselineOfZstd in ${ZSTD_ST_DIR:-$PLUGIN/zstd.st}: git submodule update --init plugins/ZstdPlugin/zstd.st" >&2
    exit 1
fi

VPP=$(cd "${ZSTD_VPP_DIR:-$PLUGIN/../UtilsPlugin/vm-plugins-primitives.st}" 2>/dev/null && pwd)
if test -z "$VPP" || ! test -d "$VPP/src/BaselineOfVMPluginsPrimitives"; then
    echo "FAIL: no BaselineOfVMPluginsPrimitives in ${ZSTD_VPP_DIR:-$PLUGIN/../UtilsPlugin/vm-plugins-primitives.st}: git submodule update --init plugins/UtilsPlugin/vm-plugins-primitives.st" >&2
    exit 1
fi

failed=0
fail() { echo "FAIL $*"; failed=1; }

# a copy of the image
WORK=${ZSTD_WORK_DIR:-$(mktemp -d "${TMPDIR:-/tmp}/zstd-st-tests.XXXXXX")} || exit 1
mkdir -p "$WORK" || exit 1
WORK=$(cd "$WORK" && pwd)
case $IMAGE in
*.zip)
    mkdir -p "$WORK/zip" && unzip -q -o "$IMAGE" -d "$WORK/zip" || exit 1
    image=$(ls "$WORK"/zip/*.image | head -1)
    ;;
*.image)
    image=$IMAGE
    ;;
*)
    echo "FAIL: $IMAGE is neither a .zip nor a .image" >&2
    exit 1
    ;;
esac
if ! test -f "$image"; then
    echo "FAIL: no image in $IMAGE" >&2
    exit 1
fi
cp "$image" "$WORK/Zstd.image" || exit 1
changes=${image%.image}.changes
if test -f "$changes"; then cp "$changes" "$WORK/Zstd.changes"; else : >"$WORK/Zstd.changes"; fi
cp "$(dirname "$image")"/*.sources "$WORK/" 2>/dev/null
rm -rf "$WORK/zip" "$WORK/PharoDebug.log"
echo "image: $image, copied to $WORK/Zstd.image"
echo "vm: $VM_DIR/pharo"

limit=
if command -v timeout >/dev/null 2>&1; then limit="timeout ${ZSTD_TIMEOUT:-3600}"; fi
# LD_LIBRARY_PATH: the libraries next to the VM (or in its lib/) load the
# libraries they need from there (libgit2 needs libssh2 and libssl, which
# Iceberg calls at startup)
libs=$VM_DIR
if test -d "$VM_DIR/lib"; then libs=$VM_DIR/lib:$VM_DIR; fi
pharo() {
    (cd "$WORK" && LD_LIBRARY_PATH="$libs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
	$limit "$VM_DIR/pharo" --headless Zstd.image --no-default-preferences "$@")
}

# load: the groups, saved
(ZSTD_PLUGIN_DIR=$PLUGIN ZSTD_ST_DIR=$ST ZSTD_VPP_DIR=$VPP ZSTD_GROUPS=$load_groups ZSTD_EXPECT_PLUGIN=$expect
 export ZSTD_PLUGIN_DIR ZSTD_ST_DIR ZSTD_VPP_DIR ZSTD_GROUPS ZSTD_EXPECT_PLUGIN
 pharo st --save --quit "${ZSTD_LOADER:-$PLUGIN/tests/load-zstd.st}") >"$WORK/load.out" 2>&1
status=$?
tr '\r' '\n' <"$WORK/load.out" | grep -v '^MetacelloNotification' | grep -v '^ *$' | sed 's/^/    /'
if test $status -ne 0; then
    fail "load: $load_groups (exit status $status, see $WORK)"
    exit 1
fi
banner=$(tr '\r' '\n' <"$WORK/load.out" | grep '^Zstd: loaded, ')
if test -z "$banner"; then
    fail "load: no banner 'Zstd: loaded, ...'"
    exit 1
fi
echo "load: $load_groups ($(git -C "$ST" log -1 --format=%h 2>/dev/null || echo 'zstd.st'))"

# plugin: the image's view, after the load
case $expect in
yes)
    if ! echo "$banner" | grep '^Zstd: loaded, protocol 1, plugin ZstdPlugin 1\.0 zstd 1\.6\.0 ' >/dev/null; then
	fail "plugin: the image finds no ZstdPlugin (or no AsyncJobsPlugin) (ZSTD_EXPECT_PLUGIN=yes$(test -n "$ZSTD_EXPECT_PLUGIN" || echo ", the default for $VM_DIR")): $banner"
	exit 1
    fi ;;
no)
    if ! echo "$banner" | grep '^Zstd: loaded, no plugin$' >/dev/null; then
	fail "plugin: the image finds a ZstdPlugin (ZSTD_EXPECT_PLUGIN=no): $banner"
	exit 1
    fi ;;
esac
echo "plugin: $(echo "$banner" | sed 's/^Zstd: loaded, //')"

# test: each test package, then the summary of its JUnit file
run_package() {
    package=$1
    pharo test --junit-xml-output --fail-on-failure --fail-on-error "$package" >"$WORK/$package.out" 2>&1
    status=$?
    tr '\r' '\n' <"$WORK/$package.out" | sed 's/^/    /' | grep -v '^    \[' | grep -v '^ *$' | tail -40
    xml=$WORK/$package-Test.xml
    if ! test -f "$xml"; then
	fail "test: $package (exit status $status, no $xml)"
	return
    fi
    # The runner writes the counts into <testsuite> when the run ends: a run
    # that died on the way (an error the runner did not catch) leaves them
    # out, and no </testsuite>; then the elements are counted.  (A skipped
    # test is a pass in the file: hence the banner check above)
    awk '
	/<testsuite / {
	    if (match($0, /failures="[0-9]*"/)) {
		failures = substr($0, RSTART + 10, RLENGTH - 11)
		match($0, /errors="[0-9]*"/); errors = substr($0, RSTART + 8, RLENGTH - 9)
		match($0, /tests="[0-9]*"/); tests = substr($0, RSTART + 7, RLENGTH - 8)
	    }
	}
	/<testcase / {
	    cases++
	    match($0, /classname="[^"]*"/); class = substr($0, RSTART + 11, RLENGTH - 12)
	    sub(/.*\./, "", class)
	    match($0, / name="[^"]*"/); name = substr($0, RSTART + 7, RLENGTH - 8)
	}
	/<(failure|error) / {
	    if (/<failure/) failed++; else erred++
	    match($0, /message="[^"]*"/)
	    print "    " (/<failure/ ? "failure" : "error") ": " class ">>" name " " substr($0, RSTART + 9, RLENGTH - 10)
	}
	/<\/testsuite>/ { complete = 1 }
	END {
	    if (failures == "") { tests = cases + 0; failures = failed + 0; errors = erred + 0 }
	    print tests " " failures " " errors " " (complete ? "complete" : "incomplete") > "/dev/stderr"
	}' "$xml" 2>"$WORK/$package.counts"
    set -- $(cat "$WORK/$package.counts")
    if test "$4" = complete; then
	echo "test: $package: $1 run, $2 failures, $3 errors"
    else
	echo "test: $package: $1 run, $2 failures, $3 errors before the run died (no </testsuite> in $xml)"
    fi
    if test $status -ne 0 || test "$4" != complete || test "${1:-0}" -eq 0 || test "$2" -ne 0 || test "$3" -ne 0; then
	fail "test: $package (exit status $status)"
    fi
}

packages=$(tr '\r' '\n' <"$WORK/load.out" | sed -n 's/^Zstd: test packages//p' | head -1)
if test -z "$packages"; then
    echo "test: the groups $load_groups load no test package"
fi
for package in $packages; do
    run_package "$package"
done

# restart: a save and a restart while jobs run, on a copy of the loaded image
if test "$expect" != no && test -f "$ST/scripts/restart.st" && echo "$banner" | grep '^Zstd: loaded, protocol ' >/dev/null; then
    rm -rf "$WORK/restart" && mkdir -p "$WORK/restart" || exit 1
    cp "$WORK/Zstd.image" "$WORK/Zstd.changes" "$WORK/restart/" && cp "$WORK"/*.sources "$WORK/restart/" 2>/dev/null
    for round in 1 2; do
	(cd "$WORK/restart" && LD_LIBRARY_PATH="$libs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
	    $limit "$VM_DIR/pharo" --headless Zstd.image --no-default-preferences st "$ST/scripts/restart.st") >"$WORK/restart-$round.out" 2>&1
    done
    verdict=$(tr '\r' '\n' <"$WORK/restart-2.out" | grep '^Zstd restart ' | head -1)
    case $verdict in
    'Zstd restart ok') echo "restart: ok" ;;
    '') fail "restart: no verdict (see $WORK/restart-1.out, $WORK/restart-2.out)" ;;
    *) fail "restart: $verdict" ;;
    esac
fi

if test $failed = 0; then
    echo "PASS: $VM_DIR/pharo ($WORK)"
fi
exit $failed
