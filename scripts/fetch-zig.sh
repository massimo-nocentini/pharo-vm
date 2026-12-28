#!/bin/sh
# fetch-zig.sh - fetch, verify, and unpack the pinned Zig toolchain
#
# The Zig that compiles libghostty-vt for the GhosttyPlugin: the version and
# the SHA256 of each host's archive are read from cmake/ghostty.cmake, so that
# the pin is in one place, whether CMake fetches Zig itself or the CI installs
# it first with this script.
#
# Usage:
#   sh scripts/fetch-zig.sh --prefix DIR [--downloads DIR]
#
# Unpacks the official archive of ziglang.org for this machine (Linux or
# macOS, x86_64 or aarch64) into DIR: DIR/zig is the compiler.  With
# --downloads the archive is kept in that directory, and one that is there
# already is used when its SHA256 is right.  An installation of the pinned
# version in DIR is left as it is.
#
# Required tools on the host:
#   curl, tar with xz, sha256sum or shasum

set -eu

die() {
    echo "fetch-zig.sh: $*" >&2
    exit 1
}

prefix='' downloads=''
while [ $# -gt 0 ]; do
    case $1 in
    --prefix) [ $# -ge 2 ] || die "--prefix needs a directory"; prefix=$2; shift 2 ;;
    --downloads) [ $# -ge 2 ] || die "--downloads needs a directory"; downloads=$2; shift 2 ;;
    -h | --help) sed -n '2,/^$/p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) die "unknown argument: $1" ;;
    esac
done
[ -n "$prefix" ] || die "--prefix is missing"

pins=$(dirname "$0")/../cmake/ghostty.cmake
pin() { sed -n "s/^set($1 \([0-9a-f.]*\))\$/\1/p" "$pins"; }

case $(uname -m) in
x86_64 | amd64) host=x86_64 ;;
aarch64 | arm64) host=aarch64 ;;
*) die "no pinned Zig for the processor $(uname -m)" ;;
esac
case $(uname -s) in
Linux) host=$host-linux ;;
Darwin) host=$host-macos ;;
*) die "no pinned Zig for $(uname -s)" ;;
esac
version=$(pin PHARO_ZIG_VERSION)
sha256=$(pin "PHARO_ZIG_SHA256_$host")
[ -n "$version" ] && [ ${#sha256} -eq 64 ] || die "no version or SHA256 for $host in $pins"

if [ -x "$prefix/zig" ] && [ "$("$prefix/zig" version)" = "$version" ]; then
    echo "fetch-zig.sh: Zig $version is already in $prefix"
    exit 0
fi

verified() {
    if command -v sha256sum >/dev/null; then sum=$(sha256sum "$1"); else sum=$(shasum -a 256 "$1"); fi
    [ "${sum%% *}" = "$sha256" ]
}

# (its lib is replaced below: never that of /usr/local, for example)
if [ ! -e "$prefix/zig" ] && [ -n "$(ls -A "$prefix" 2>/dev/null)" ]; then
    die "$prefix is neither empty nor an unpacked Zig"
fi

mkdir -p "$prefix"
work=$(mktemp -d "$prefix/.fetch-zig.XXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM

name=zig-$host-$version
if [ -n "$downloads" ]; then
    mkdir -p "$downloads"
else
    downloads=$work
fi
archive=$downloads/$name.tar.xz
if [ ! -f "$archive" ] || ! verified "$archive"; then
    # to a name of its own: a download that breaks off leaves no archive
    curl -fsSL --retry 3 --retry-delay 5 -o "$work/part" "https://ziglang.org/download/$version/$name.tar.xz"
    verified "$work/part" || die "the SHA256 of $name.tar.xz is not the one in $pins"
    mv "$work/part" "$archive"
fi

tar -xJf "$archive" -C "$work"
rm -rf "${prefix:?}/lib" "$prefix/doc"      # of another version
for file in "$work/$name"/*; do mv -f "$file" "$prefix/"; done
[ "$("$prefix/zig" version)" = "$version" ] || die "$prefix/zig does not run, or is not $version"
echo "fetch-zig.sh: Zig $version ($host, SHA256 verified) in $prefix"
