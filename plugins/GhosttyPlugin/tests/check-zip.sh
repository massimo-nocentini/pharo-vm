#!/bin/bash
# check-zip.sh - the GhosttyPlugin of an unpacked zip of the VM, for the CI
#
#   bash check-zip.sh <directory of the unpacked zip> <image> <logs>
#
# On Linux and macOS, for the machine it runs on.  tests/ci-load.st (any image
# will do: it compiles its own primitive methods) feeds a terminal and reads it
# back, runs programs on pseudo-terminals beside a process that never ends, and
# sees wrong arguments refused.  The licences must be in the zip; the plugin
# must export its primitives and no name of libghostty-vt or of the engine,
# start no thread, need nothing that neither the zip nor the system's own C
# library has and the VM itself does without, and no newer glibc, on macOS no
# other macOS, than the VM itself.
# All checks run, also when one fails; the exit status is then 1.  <logs> gets
# ci-load.txt, on macOS also about.txt, which says what the machine and the
# plugin are.

set -euo pipefail
if test $# -ne 3; then
    echo "usage: $0 <directory of the unpacked zip> <image> <logs>" >&2
    exit 2
fi
tests=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$1" && pwd) image=$2 logs=$3
mkdir -p "$logs"
failed=
bad() { echo "GhosttyPlugin: $*"; failed=yes; }
case $(uname -m) in arm64 | aarch64) arch=aarch64 ;; *) arch=x86_64 ;; esac
if test "$(uname)" = Darwin; then
    platform=macos-$arch app=$root/Pharo.app/Contents
    vm=$app/MacOS/Pharo lib=$app/MacOS/Plugins plugin=$app/MacOS/Plugins/libGhosttyPlugin.dylib
    licence=$app/Resources/LICENSE.ghostty-vt
    {
        sw_vers; uname -a; xcodebuild -version; xcrun --show-sdk-version; clang --version
        sysctl hw.ncpu hw.memsize kern.tty.ptmx_max kern.maxproc kern.maxprocperuid; ulimit -a
        ls -l /dev/ptmx "$lib"
        otool -L "$plugin"; otool -l "$plugin"; codesign -dvvv "$plugin"; nm "$plugin"
    } > "$logs/about.txt" 2>&1 || true
else
    platform=linux-$arch
    vm=$root/pharo lib=$root/lib plugin=$root/lib/libGhosttyPlugin.so
    licence=$lib/LICENSE.ghostty-vt
fi

bash "$tests/ci-watch.sh" 300 "$logs/ci-load.txt" \
    "$vm" --headless "$image" --no-default-preferences st "$tests/ci-load.st" || bad "ci-load.st failed"
grep -q "^GhosttyPlugin $platform 1\.1\.0 1 ok" "$logs/ci-load.txt" || bad "no line 'ok' of ci-load.st"
for f in "$plugin" "$licence"; do
    test -f "$f" || { echo "missing $f"; exit 1; }
done
first=$(head -n 1 "$licence")
test "$first" = '==== libghostty-vt 1.1.0 ====' || bad "LICENSE.ghostty-vt starts with '$first'"

if test "$(uname)" = Darwin; then
    exported=$(nm -gU "$plugin")
    imported=$(nm -u "$plugin")
    # all else that it loads is in the app, or part of macOS
    others=$(otool -L "$plugin" | sed 1d | grep -v -E '^[[:space:]]*(@|/usr/lib/|/System/Library/)' || true)
    minos() { otool -l "$1" | awk '$1 == "minos" { v = $2 } END { print v }'; }
    mine=$(minos "$plugin") its=$(minos "$lib/libPharoVMCore.dylib")
    echo "libGhosttyPlugin.dylib needs macOS $mine, the VM $its"
    test -n "$mine" && test "$mine" = "$its" || bad "needs macOS '$mine', the VM '$its'"
else
    exported=$(nm -D --defined-only "$plugin")
    imported=$(nm -D --undefined-only "$plugin")
    needed=$(readelf -d "$plugin" | grep NEEDED)
    echo "$needed"
    case $needed in *libstdc++*|*libgcc_s*|*libcairo*) bad "needs one library too many" ;; esac
    # what the plugin loads is in the zip, or the C library: nothing of Zig
    # or of libghostty-vt is a file of its own, all of it is in the plugin
    loads=$(ldd "$plugin")
    echo "$loads"
    if grep 'not found' <<<"$loads"; then bad "needs a library that is not there"; fi
    others=$(grep '=> /' <<<"$loads" | grep -v -F "=> $lib/" | grep -v -E '^[[:space:]]*(libc|libm|libdl|libpthread|librt)\.so' || true)
    # and what the VM itself takes from the machine it has anyway: the hybrid
    # LLVM-IR VM of aarch64 needs libgcc_s.so.1
    of_vm=$(ldd "$lib/libPharoVMCore.so" | awk '$2 == "=>" { printf "%s ", $1 }')
    others=$(awk -v of_vm="$of_vm" 'BEGIN { n = split(of_vm, a); for (i = 1; i <= n; i++) known[a[i]] = 1 } NF && !($1 in known)' <<<"$others")
    # the newest GLIBC_ version that the files need
    glibc() { objdump -T "$@" | { grep -o 'GLIBC_[0-9.]*' || true; } | sort -uV | tail -n 1; }
    mine=$(glibc "$plugin")
    its=$(glibc "$lib/pharo" "$lib/libPharoVMCore.so")
    echo "libGhosttyPlugin.so needs $mine, the VM $its"
    test -n "$mine" && test -n "$its" || bad "no GLIBC_ versions read"
    test "$(printf '%s\n%s\n' "$mine" "$its" | sort -V | tail -n 1)" = "$its" || bad "needs $mine, the VM only $its"
fi
test -z "$others" || bad "takes from the machine what the zip should hold: $others"
grep -q -E ' _?primitivePtyPump$' <<<"$exported" || bad "does not export primitivePtyPump"
if grep -E ' _*(ghostty_|gv[A-Z])' <<<"$exported"; then bad "exports names of libghostty-vt or of the engine"; fi
if grep -E '(^| )_*(ghostty_|gv[A-Z]|cairo_|pthread_create)' <<<"$imported"; then bad "imports what it must not"; fi
test -z "$failed"
