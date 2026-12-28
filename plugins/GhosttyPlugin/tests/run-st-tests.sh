#!/bin/sh
# run-st-tests.sh - the Smalltalk tests of the GhosttyPlugin on a VM
#
#   sh run-st-tests.sh <vm> <image.zip | X.image>
#
# <vm> is the program that starts the VM: pharo of an unpacked zip for Linux
# or of a build tree, Pharo.app/Contents/MacOS/Pharo on macOS.  <image> is a
# stock Pharo 15 image, zipped or not.  The VM must have the plugin (no test
# skips itself without it), and find a cairo, a FreeType and an SDL2: the zips
# hold them; for a build tree without them, name their directory in
# LD_LIBRARY_PATH.  The machine needs the font DejaVu Sans Mono.
#
# The Smalltalk code is the submodule plugins/GhosttyPlugin/ghostty.st (git
# submodule update --init), whose own scripts do the work, on a copy of the
# image:
#
#   load   scripts/st/load.st loads the packages of $GHOSTTY_ST, and prints
#          LOADED; the image is saved
#   test   scripts/st/test.st runs every test, prints a line for each, the
#          figures of the floods, and ALL PASSED
#
# Environment: GHOSTTY_ST_DIR (another checkout of ghostty.st),
# GHOSTTY_WORK_DIR (where to work: kept; by default a temporary directory,
# removed when all has passed) and GHOSTTY_TIMEOUT (seconds a step may take,
# 900 by default; without a program timeout, as on macOS, there is no limit).
# The programs that the tests start see a HOME of their own.

if test $# -ne 2; then
    echo "usage: $0 <vm> <image.zip | X.image>" >&2
    exit 2
fi
plugin=$(cd "$(dirname "$0")/.." && pwd)
test -x "$1" && test -f "$1" || { echo "FAIL: no program $1" >&2; exit 1; }
vm=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
st=$(cd "${GHOSTTY_ST_DIR:-$plugin/ghostty.st}" 2> /dev/null && pwd)
if test -z "$st" || ! test -d "$st/src/BaselineOfGhosttyVT"; then
    echo "FAIL: no BaselineOfGhosttyVT in ${GHOSTTY_ST_DIR:-$plugin/ghostty.st}: git submodule update --init plugins/GhosttyPlugin/ghostty.st" >&2
    exit 1
fi

work=${GHOSTTY_WORK_DIR:-$(mktemp -d "${TMPDIR:-/tmp}/ghostty-st-tests.XXXXXX")} || exit 1
mkdir -p "$work/home" && work=$(cd "$work" && pwd) || exit 1
case $2 in
*.zip)
    rm -rf "$work/zip"
    mkdir "$work/zip" && unzip -q "$2" -d "$work/zip" || exit 1
    image=$(ls "$work"/zip/*.image | head -1) ;;
*) image=$2 ;;
esac
cp "$image" "$work/Ghostty.image" && cp "${image%.image}.changes" "$work/Ghostty.changes" || exit 1
cp "$(dirname "$image")"/*.sources "$work/" 2> /dev/null
rm -rf "$work/zip"

limit=
if command -v timeout > /dev/null; then limit="timeout ${GHOSTTY_TIMEOUT:-900}"; fi
pharo() {
    (cd "$work" && HOME=$work/home GHOSTTY_ST=$st/src \
        $limit "$vm" --headless Ghostty.image --no-default-preferences st "$@")
}

# step NAME WORD ARGUMENT...: the script must exit 0 and print the line WORD
step() {
    name=$1 word=$2
    shift 2
    pharo "$@" > "$work/$name.log" 2>&1
    status=$?
    tr '\r' '\n' < "$work/$name.log"
    if test $status -ne 0 || ! tr '\r' '\n' < "$work/$name.log" | grep -x "$word" > /dev/null; then
        echo "FAIL: $name (exit status $status, see $work)"
        exit 1
    fi
}

echo "vm: $vm"
echo "image: $image"
echo "ghostty.st: $(git -C "$st" log -1 --format=%h 2> /dev/null || echo "$st")"
step load LOADED --save --quit "$st/scripts/st/load.st"
step test 'ALL PASSED' --quit "$st/scripts/st/test.st"
test -n "$GHOSTTY_WORK_DIR" || rm -rf "$work"
