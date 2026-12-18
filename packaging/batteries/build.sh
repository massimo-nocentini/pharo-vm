#!/bin/sh
# build.sh - build the batteries image: a stock Pharo 15 image with the
# projects of load.st, checked by smoke.st, zipped (docs/Batteries.md)
#
#   sh packaging/batteries/build.sh <vm-dir> <Pharo15 image zip> <out.zip>
#
# <vm-dir> holds the VM that loads the projects: pharo (Linux; its
# directory and lib/ go first on LD_LIBRARY_PATH, as for a VM of a build
# tree), Pharo.app (macOS; or <vm-dir> is the .app itself) or
# PharoConsole.exe (Windows, from an MSYS2 or Git Bash shell).  The image
# zip is a Pharo 15 zip of files.pharo.org.  In a work directory
# (BATTERIES_WORK, or a new one in TMPDIR) the script copies the image as
# <name>.image and <name>.changes, with its .sources and pharo.version, then
#
#   1. runs load.st on it (st --save --quit): the projects are loaded and the
#      image saved, or the script stops with exit status 1;
#   2. starts the image saved and runs smoke.st on it (st --no-source: the
#      .changes are kept as they are);
#   2b. when BATTERIES_AOT_PROFILE_OUT is set, exports and audits a paired
#      Pass 3 AOT profile JSON from the saved image via
#      scripts/export-batteries-aot-profile.sh (using a disposable copy so the
#      built image and .changes are never mutated);
#   3. zips <name>.image, <name>.changes, the .sources and pharo.version, at
#      the top of the zip as in the zips of files.pharo.org, into <out.zip>,
#      and prints the sizes of the files, raw and gzipped (the site of the
#      WebAssembly VM serves them gzipped).
#
# Environment: BATTERIES_NAME (the name of the image, Pharo15-batteries by
# default), BATTERIES_WORK, BATTERIES_TIMEOUT (seconds for each run, 1800 by
# default), BATTERIES_SMOKE (basic, the default, or native: smoke.st),
# BATTERIES_AOT_PROFILE_OUT (optional output path for paired Pass 3 AOT
# profile JSON), BATTERIES_AOT_BASE_PROFILE (optional base profile to merge,
# defaulting to src/llvmir/profiles/aot_core_profile.json when present; set
# empty to export pragmas/curated only), BATTERIES_AOT_TARGET (default: all),
# and the BATTERIES_<KEY> and BATTERIES_<KEY>_GROUPS of load.st, which this
# script passes on: for a local checkout, tonel://<checkout>/src, whose git
# commit it prints.
#
# The status is 0 when load.st printed 'Batteries loaded ... ok', smoke.st
# 'Batteries smoke ... ok' and the zip was written, else 1 (2 for a usage
# error).
#
# Another image is built the same way from the load.st and smoke.st of
# another directory, BATTERIES_SCRIPTS (this one by default), whose lines
# begin with BATTERIES_MARK instead of Batteries, and named after
# BATTERIES_DEFAULT_NAME when BATTERIES_NAME is not set: so
# packaging/bloc/build.sh builds the Bloc image (docs/Bloc.md).  load.st
# finds its directory in BATTERIES_HOME.

set -u

if test $# -ne 3; then
    echo "usage: $0 <vm-dir> <Pharo15 image zip> <out.zip>" >&2
    exit 2
fi
VM_DIR=$(cd "$1" && pwd) || exit 2
IMAGE_ZIP=$2
OUT=$3
SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd) || exit 2
REPO_ROOT=$(cd "$SCRIPT_DIR/../.." && pwd) || exit 2
HERE=$(cd "${BATTERIES_SCRIPTS:-$SCRIPT_DIR}" && pwd) || exit 2
MARK=${BATTERIES_MARK:-Batteries}
NAME=${BATTERIES_NAME:-${BATTERIES_DEFAULT_NAME:-Pharo15-batteries}}
test -f "$IMAGE_ZIP" || { echo "FAIL: no $IMAGE_ZIP" >&2; exit 1; }
IMAGE_ZIP=$(cd "$(dirname "$IMAGE_ZIP")" && pwd)/$(basename "$IMAGE_ZIP")
case $OUT in
/*) ;;
*) OUT=$(pwd)/$OUT ;;
esac
AOT_PROFILE_OUT=
if test -n "${BATTERIES_AOT_PROFILE_OUT:-}" && test "$HERE" = "$SCRIPT_DIR"; then
    AOT_PROFILE_OUT=$BATTERIES_AOT_PROFILE_OUT
    case $AOT_PROFILE_OUT in
    /*) ;;
    *) AOT_PROFILE_OUT=$(pwd)/$AOT_PROFILE_OUT ;;
    esac
fi
if test "${BATTERIES_AOT_BASE_PROFILE+set}" = set; then
    AOT_BASE_PROFILE=$BATTERIES_AOT_BASE_PROFILE
    if test -n "$AOT_BASE_PROFILE"; then
        case $AOT_BASE_PROFILE in
        /*) ;;
        *) AOT_BASE_PROFILE=$(pwd)/$AOT_BASE_PROFILE ;;
        esac
    fi
elif test -f "$REPO_ROOT/src/llvmir/profiles/aot_core_profile.json"; then
    AOT_BASE_PROFILE="$REPO_ROOT/src/llvmir/profiles/aot_core_profile.json"
else
    AOT_BASE_PROFILE=
fi
AOT_TARGET=${BATTERIES_AOT_TARGET:-all}

# the VM executable
lib_path=no
if test -x "$VM_DIR/pharo" && ! test -d "$VM_DIR/pharo"; then
    vm=$VM_DIR/pharo
    lib_path=yes
elif test -x "$VM_DIR/Pharo.app/Contents/MacOS/Pharo"; then
    vm=$VM_DIR/Pharo.app/Contents/MacOS/Pharo
elif test -x "$VM_DIR/Contents/MacOS/Pharo"; then
    vm=$VM_DIR/Contents/MacOS/Pharo
elif test -f "$VM_DIR/PharoConsole.exe"; then
    vm=$VM_DIR/PharoConsole.exe
else
    echo "FAIL: no pharo, Pharo.app/Contents/MacOS/Pharo, Contents/MacOS/Pharo or PharoConsole.exe in $VM_DIR" >&2
    exit 1
fi
if test $lib_path = yes; then
    LD_LIBRARY_PATH="$VM_DIR:$VM_DIR/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    export LD_LIBRARY_PATH
fi

# paths as the VM sees them (Windows: C:/... from an MSYS2 or Git Bash shell)
native() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else echo "$1"; fi
}
limit=
if command -v timeout >/dev/null 2>&1; then limit="timeout ${BATTERIES_TIMEOUT:-1800}"
elif command -v gtimeout >/dev/null 2>&1; then limit="gtimeout ${BATTERIES_TIMEOUT:-1800}"
fi

# the image, under its new name
WORK=${BATTERIES_WORK:-$(mktemp -d "${TMPDIR:-/tmp}/batteries.XXXXXX")} || exit 1
mkdir -p "$WORK" || exit 1
WORK=$(cd "$WORK" && pwd)
rm -rf "$WORK/stock" "$WORK/image"
mkdir -p "$WORK/stock" "$WORK/image" || exit 1
unzip -q "$IMAGE_ZIP" -d "$WORK/stock" || exit 1
set -- "$WORK"/stock/*.image
if test $# -ne 1 || ! test -f "$1"; then
    echo "FAIL: expected one .image at the top of $IMAGE_ZIP" >&2
    exit 1
fi
stock=${1%.image}
test -f "$stock.changes" || { echo "FAIL: no $(basename "$stock").changes in $IMAGE_ZIP" >&2; exit 1; }
cp "$stock.image" "$WORK/image/$NAME.image" &&
    cp "$stock.changes" "$WORK/image/$NAME.changes" &&
    cp "$WORK"/stock/*.sources "$WORK/image/" || exit 1
test -f "$WORK/stock/pharo.version" && cp "$WORK/stock/pharo.version" "$WORK/image/"
rm -rf "$WORK/stock"
echo "image: $(basename "$IMAGE_ZIP") as $WORK/image/$NAME.image"
echo "vm: $vm ($("$vm" --version 2>/dev/null | head -n 1))"

# the local checkouts given to load.st
for key in LLVM ROASSAL VMPLUGINSPRIMITIVES SIMDJSON SIMDUTF SIMDCSV TIMSORT PCRE2 SQLITE TREESITTER WEBFETCH ZSTD LAZY LIBPANGOCAIRO LIBPOPPLER CMARK \
    CONTAINERSESSENTIALS CONTAINERSCATEGORY DELIMCC MATERIALICONS FONTS MODERNMORPHIC FZF; do
    repository=
    eval "repository=\${BATTERIES_$key:-}"
    case $repository in
    tonel://*|filetree://*)
        dir=${repository#*://}
        commit=$(git -C "$dir" describe --always --dirty --abbrev=12 2>/dev/null || echo 'not a git checkout')
        echo "BATTERIES_$key: $repository ($commit)"
        ;;
    ?*)
        echo "BATTERIES_$key: $repository"
        ;;
    esac
done

# 1. the load, saved by st --save --quit
BATTERIES_HOME=$(native "$HERE")
export BATTERIES_HOME
(cd "$WORK/image" && $limit "$vm" --headless "$NAME.image" --no-default-preferences \
    st --save --quit "$(native "$HERE/load.st")") > "$WORK/load.log" 2>&1
status=$?
tr -d '\r' < "$WORK/load.log"
if test $status -ne 0 || ! tr -d '\r' < "$WORK/load.log" | grep -q "^$MARK loaded .* ok\$"; then
    echo "FAIL: load.st, exit status $status ($WORK/load.log)" >&2
    exit 1
fi

# 2. the smoke, on the image saved
(cd "$WORK/image" && $limit "$vm" --headless "$NAME.image" --no-default-preferences \
    st --no-source "$(native "$HERE/smoke.st")") > "$WORK/smoke.log" 2>&1
status=$?
tr -d '\r' < "$WORK/smoke.log"
if test $status -ne 0 || ! tr -d '\r' < "$WORK/smoke.log" | grep -q "^$MARK smoke .* ok\$"; then
    echo "FAIL: smoke.st, exit status $status ($WORK/smoke.log)" >&2
    exit 1
fi

# 2b. optional paired Pass 3 AOT profile export (operates on a disposable copy;
#     only runs for packaging/batteries itself, never derived builds like Bloc)
if test -n "$AOT_PROFILE_OUT" && test "$HERE" = "$SCRIPT_DIR"; then
    export_script="$REPO_ROOT/scripts/export-batteries-aot-profile.sh"
    if ! test -f "$export_script"; then
        echo "FAIL: missing $export_script" >&2
        exit 1
    fi
    if test -n "$AOT_BASE_PROFILE"; then
        bash "$export_script" \
            --vm "$vm" \
            --image "$WORK/image/$NAME.image" \
            --base-profile "$AOT_BASE_PROFILE" \
            --target "$AOT_TARGET" \
            -o "$AOT_PROFILE_OUT" > "$WORK/aot-profile-export.log" 2>&1
    else
        bash "$export_script" \
            --vm "$vm" \
            --image "$WORK/image/$NAME.image" \
            --no-base-profile \
            --target "$AOT_TARGET" \
            -o "$AOT_PROFILE_OUT" > "$WORK/aot-profile-export.log" 2>&1
    fi
    status=$?
    tr -d '\r' < "$WORK/aot-profile-export.log"
    if test $status -ne 0 || ! test -f "$AOT_PROFILE_OUT"; then
        echo "FAIL: export-batteries-aot-profile.sh, exit status $status ($WORK/aot-profile-export.log)" >&2
        exit 1
    fi
    echo "aot profile: $AOT_PROFILE_OUT ($(wc -c < "$AOT_PROFILE_OUT") bytes)"
fi

# 3. the zip
rm -f "$OUT"
mkdir -p "$(dirname "$OUT")" || exit 1
# (zip, else the zipfile module of python3, which deflates too)
set -- "$NAME.image" "$NAME.changes"
for f in "$WORK"/image/*.sources "$WORK/image/pharo.version"; do
    if test -f "$f"; then set -- "$@" "$(basename "$f")"; fi
done
if command -v zip >/dev/null 2>&1; then
    (cd "$WORK/image" && zip -q -X "$OUT" "$@") || exit 1
else
    (cd "$WORK/image" && python3 -m zipfile -c "$OUT" "$@") || exit 1
fi
for f in "$WORK/image/$NAME.image" "$WORK/image/$NAME.changes" "$WORK"/image/*.sources; do
    echo "$(basename "$f"): $(wc -c < "$f") bytes, gzipped $(gzip -9 -c "$f" | wc -c)"
done
echo "PASS: $OUT ($(wc -c < "$OUT") bytes)"
