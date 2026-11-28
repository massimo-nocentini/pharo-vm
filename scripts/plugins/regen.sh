#!/bin/sh
# regen.sh [--check] VMMAKER_IMAGE CLASS... - translate the plugin classes of
# smalltalksrc with Slang and write each one's C, as VMMaker emits it, to
# plugins/<module>/src/common/<module>.c (the module is the class's
# moduleName: Matrix2x3Plugin, BMPReadWriterPlugin; ZipPlugin for the class
# DeflatePlugin).  With --check, write nothing and exit 1 when a checked-in
# file differs from the translation.
#
# VMMAKER_IMAGE is the image cmake/vmmaker.cmake builds (target vmmaker),
# <build>/build/vmmaker/image/VMMaker.image (with SmaCC, which the CAST
# package needs; the Pharo13 image next to it will not do); it is copied and
# never written.  PHARO_VM is the VM that runs it (default: the one cmake
# downloads next to it, <build>/build/vmmaker/vm/pharo).  The run takes
# about 30 s.  PLUGREGEN_KEEP=1 keeps the temporary directory (its
# regen.log and gen/), TMPDIR places it.
#
# Exit status: 0 agree or written, 1 drift (--check), 2 usage, 3 the
# translation failed (the PLUGREGEN-ERROR lines name what).
set -u
check=0
test "${1:-}" = --check && { check=1; shift; }
test $# -ge 2 || { sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
image=$1; shift
test -f "$image" || { echo "regen: no image $image" >&2; exit 2; }
imagedir=$(cd "$(dirname "$image")" && pwd)
imagebase=$(basename "$image" .image)
vm=${PHARO_VM:-$imagedir/../vm/pharo}
test -d "$vm" && vm=$vm/pharo
test -x "$vm" || { echo "regen: no VM $vm (set PHARO_VM)" >&2; exit 2; }
vmdir=$(cd "$(dirname "$vm")" && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/plugregen.XXXXXX") || exit 2
trap 'test -n "${PLUGREGEN_KEEP:-}" && echo "regen: kept $tmp" >&2 || rm -rf "$tmp"' EXIT
cp "$image" "$tmp/$imagebase.image" || exit 2
test -f "$imagedir/$imagebase.changes" && cp "$imagedir/$imagebase.changes" "$tmp/"
for s in "$imagedir"/*.sources; do test -f "$s" && cp "$s" "$tmp/"; done
(cd "$tmp" &&
    PLUGREGEN_SRC=$repo/smalltalksrc PLUGREGEN_OUT=$tmp/gen PLUGREGEN_CLASSES="$*" \
    LD_LIBRARY_PATH=$vmdir${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH} \
    timeout --kill-after=10 900 "$vm" --headless "$tmp/$imagebase.image" --no-default-preferences \
        st --quit "$here/regen.st" > "$tmp/regen.log" 2>&1 < /dev/null)
status=$?
grep 'PLUGREGEN-WARNING' "$tmp/regen.log" >&2
if test $status != 0; then
    grep -A 3 'PLUGREGEN-ERROR' "$tmp/regen.log" >&2 || tail -n 40 "$tmp/regen.log" >&2
    exit 3
fi
rc=0
for f in "$tmp"/gen/plugins/src/*/*.c; do
    test -f "$f" || { echo "regen: the translation wrote no C" >&2; exit 3; }
    m=$(basename "$f" .c)
    target=$repo/plugins/$m/src/common/$m.c
    if test $check = 1; then
        if cmp -s "$f" "$target"; then
            echo "regen: AGREE: $target"
        else
            echo "regen: DRIFT: $target"; rc=1
        fi
    else
        mkdir -p "$(dirname "$target")" && cp "$f" "$target" && echo "regen: wrote $target"
    fi
done
exit $rc
