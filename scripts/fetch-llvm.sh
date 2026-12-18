#!/bin/sh
# fetch-llvm.sh - fetch, verify, and extract the pinned upstream LLVM toolchain
#
# Fetches the official llvm/llvm-project prebuilt Linux archive for LLVM 23.1.7
# (tag llvmorg-23.1.7), checks its SHA-256 digest before extracting, extracts
# the required compiler/IR/object/sanitizer toolchain (or the full archive with
# --full), removes the downloaded archive, and verifies every required tool
# reports version 23.1.7.
#
# Usage:
#   sh scripts/fetch-llvm.sh --prefix DIR [--arch x86_64|aarch64] [--version VER] [--with-orc|--full]
#   sh scripts/fetch-llvm.sh --verify-only --prefix DIR [--arch x86_64|aarch64] [--version VER] [--with-orc|--full]
#   sh scripts/fetch-llvm.sh --check-urls [--version VER]
#
# Required tools on the host:
#   curl, sha256sum, tar, zstd (with --long=30 support for upstream .tar.zst)
#
# Why selective extraction by default:
#   The full upstream LLVM-23.1.7-Linux-*.tar.zst archive unpacks to ~12 GB
#   (mostly flang, MLIR, LLDB, and static LLVM libraries), which can exhaust
#   disk space and cache quotas on CI runners.  Extracting clang/clang++,
#   opt, llc, lld, llvm-objdump/readobj/nm/ar/ranlib/objcopy/strip/symbolizer/
#   as/dis/link, lib/clang/23 (builtin headers + compiler-rt/ASan/TSan/UBSan),
#   and the target runtime library directory keeps the installation ~1.1 GB
#   while providing every tool needed to build PharoVM, the cairo stack,
#   sanitizer C tests, and the LLVM-IR Pass 1/Pass 2 JIT pipeline.

set -eu

LLVM_VERSION=23.1.7
LLVM_MAJOR=23
LLVM_TAG=llvmorg-23.1.7
LLVM_BASE_URL="https://github.com/llvm/llvm-project/releases/download/$LLVM_TAG"

# Official llvm/llvm-project release assets for llvmorg-23.1.7
X86_64_TOP="LLVM-${LLVM_VERSION}-Linux-X64"
X86_64_FILE="${X86_64_TOP}.tar.zst"
X86_64_URL="${LLVM_BASE_URL}/${X86_64_FILE}"
X86_64_SHA256="bfee2ae6c504a25959214f4af7bfaa7e29b4aaef54f98f59daa3385449c5baf0"

AARCH64_TOP="LLVM-${LLVM_VERSION}-Linux-ARM64"
AARCH64_FILE="${AARCH64_TOP}.tar.zst"
AARCH64_URL="${LLVM_BASE_URL}/${AARCH64_FILE}"
AARCH64_SHA256="c857d14fc85529a275f37299592886b6e15054200c33694527a07f34fc216260"

REQUIRED_BINS="
clang
clang++
clang-${LLVM_MAJOR}
clang-cpp
opt
llc
lld
ld.lld
llvm-objdump
llvm-readobj
llvm-readelf
llvm-nm
llvm-ar
llvm-ranlib
llvm-objcopy
llvm-strip
llvm-symbolizer
llvm-as
llvm-dis
llvm-link
"

die() {
    echo "fetch-llvm.sh: $*" >&2
    exit 1
}

usage() {
    sed -n '2,/^$/p' "$0" | sed 's/^# \{0,1\}//'
}

prefix=
arch=
want_version=
with_orc=no
full=no
verify_only=no
check_urls=no

while [ $# -gt 0 ]; do
    case $1 in
        --prefix)
            [ $# -ge 2 ] || die "--prefix requires a directory"
            prefix=$2
            shift 2
            ;;
        --arch)
            [ $# -ge 2 ] || die "--arch requires x86_64 or aarch64"
            arch=$2
            shift 2
            ;;
        --version)
            [ $# -ge 2 ] && [ -n "$2" ] || die "--version requires a non-empty version string"
            want_version=$2
            shift 2
            ;;
        --with-orc)
            with_orc=yes
            shift
            ;;
        --full)
            full=yes
            shift
            ;;
        --verify-only)
            verify_only=yes
            shift
            ;;
        --check-urls)
            check_urls=yes
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            die "unknown argument: $1"
            ;;
    esac
done

if [ -n "$want_version" ] && [ "$want_version" != "$LLVM_VERSION" ]; then
    die "requested LLVM version '$want_version', but scripts/fetch-llvm.sh pins '$LLVM_VERSION'"
fi

if [ "$check_urls" = yes ]; then
    command -v curl >/dev/null 2>&1 || die "curl is required for --check-urls"
    for pair in "x86_64|$X86_64_URL" "aarch64|$AARCH64_URL"; do
        a=${pair%%|*}
        u=${pair#*|}
        curl -fsSI --retry 3 --retry-delay 5 "$u" >/dev/null || die "URL check failed for $a: $u"
        echo "ok llvm $LLVM_VERSION $a $u"
    done
    exit 0
fi

[ -n "$prefix" ] || die "--prefix DIR is required"

# Strip trailing slashes (preserving "/" so it is caught below) and reject
# unsafe install prefixes before any rm -rf "$prefix".
while [ "$prefix" != "/" ] && [ "${prefix%/}" != "$prefix" ]; do
    prefix=${prefix%/}
done
case $prefix in
    ""|"/"|"."|"..")
        die "refusing unsafe --prefix '$prefix'"
        ;;
esac

if [ -z "$arch" ]; then
    arch=$(uname -m)
fi
case $arch in
    x86_64|amd64|X64)
        arch=x86_64
        top=$X86_64_TOP
        file=$X86_64_FILE
        url=$X86_64_URL
        sha256=$X86_64_SHA256
        ;;
    aarch64|arm64|ARM64)
        arch=aarch64
        top=$AARCH64_TOP
        file=$AARCH64_FILE
        url=$AARCH64_URL
        sha256=$AARCH64_SHA256
        ;;
    *)
        die "unsupported Linux architecture '$arch' (expected x86_64 or aarch64)"
        ;;
esac

verify_prefix() {
    dir=$1
    for bin in $REQUIRED_BINS; do
        [ -x "$dir/bin/$bin" ] || die "missing executable: $dir/bin/$bin"
    done
    [ -f "$dir/lib/clang/$LLVM_MAJOR/include/stddef.h" ] || die "missing clang builtin header: $dir/lib/clang/$LLVM_MAJOR/include/stddef.h"
    for rt_name in asan tsan ubsan; do
        has_rt=no
        for rt in "$dir/lib/clang/$LLVM_MAJOR/lib"/*/libclang_rt."${rt_name}"* "$dir/lib/clang/$LLVM_MAJOR/lib/linux"/libclang_rt."${rt_name}"*; do
            if [ -f "$rt" ]; then
                has_rt=yes
                break
            fi
        done
        [ "$has_rt" = yes ] || die "missing compiler-rt ${rt_name} runtime under $dir/lib/clang/$LLVM_MAJOR/lib"
    done

    for tool in clang clang++ opt llc llvm-objdump ld.lld llvm-ar; do
        ver=$("$dir/bin/$tool" --version 2>&1) || die "failed to run $dir/bin/$tool --version"
        case $ver in
            *"$LLVM_VERSION"*) ;;
            *) die "$dir/bin/$tool did not report version $LLVM_VERSION (got: $(printf '%s\n' "$ver" | head -n 1))" ;;
        esac
    done

    if [ "$with_orc" = yes ] || [ "$full" = yes ]; then
        [ -x "$dir/bin/llvm-config" ] || die "missing executable: $dir/bin/llvm-config"
        llvm_cfg_ver=$("$dir/bin/llvm-config" --version 2>&1) || die "failed to run $dir/bin/llvm-config --version"
        [ "$llvm_cfg_ver" = "$LLVM_VERSION" ] || die "$dir/bin/llvm-config did not report version $LLVM_VERSION (got: $llvm_cfg_ver)"
        [ -f "$dir/include/llvm-c/Core.h" ] || die "missing LLVM C header: $dir/include/llvm-c/Core.h"
        [ -f "$dir/lib/libLLVMOrcJIT.a" ] || die "missing static ORC JIT library: $dir/lib/libLLVMOrcJIT.a"
    fi
}

if [ "$full" = yes ]; then
    mode=full
elif [ "$with_orc" = yes ]; then
    mode=selective-orc
else
    mode=selective
fi

if [ "$verify_only" = yes ]; then
    verify_prefix "$prefix"
    echo "ok llvm $LLVM_VERSION ($arch, $mode) verified at $prefix"
    exit 0
fi

# Fast path: already installed / restored from cache with matching marker
expected_marker="$LLVM_VERSION $arch $mode $sha256"
if [ -f "$prefix/.llvm-version" ] && [ "$(cat "$prefix/.llvm-version")" = "$expected_marker" ]; then
    verify_prefix "$prefix"
    echo "ok llvm $LLVM_VERSION ($arch, $mode) already present at $prefix"
    exit 0
fi

for req in curl sha256sum tar zstd; do
    command -v "$req" >/dev/null 2>&1 || die "required tool not found on PATH: $req"
done

parent=$(dirname "$prefix")
mkdir -p "$parent"
tmp=$(mktemp -d "$parent/.fetch-llvm.XXXXXX")
cleanup() { rm -rf "$tmp"; }
trap cleanup EXIT
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

archive="$tmp/$file"
echo "Downloading $url ..."
curl -fsSL --retry 3 --retry-delay 5 -o "$archive" "$url"

echo "Verifying SHA-256 of $file ..."
printf '%s  %s\n' "$sha256" "$archive" | sha256sum -c -

stage="$tmp/stage"
mkdir -p "$stage"

echo "Extracting LLVM $LLVM_VERSION ($arch) ..."
if [ "$full" = yes ]; then
    tar --use-compress-program="zstd -d --long=30" -xf "$archive" -C "$stage" --strip-components=1
else
    # Build the selective member list: every required binary/symlink, the full
    # lib/clang resource directory (headers + compiler-rt/sanitizers), and the
    # target triple runtime directory (if present in the archive).
    set --
    for bin in $REQUIRED_BINS; do
        set -- "$@" "$top/bin/$bin"
    done
    set -- "$@" "$top/lib/clang"
    if [ "$with_orc" = yes ]; then
        # Optional ORC sidecar mode: include llvm-config, LLVM C/C++ headers,
        # and static libLLVM*.a archives (deliberately omitting lib/cmake/llvm,
        # whose LLVMExports-release.cmake asserts every bin/llvm-* tool and
        # libLTO.so.23.1; cmake/llvmorc.cmake uses llvm-config seamlessly).
        set -- "$@" \
            "$top/bin/llvm-config" \
            "$top/include/llvm" \
            "$top/include/llvm-c" \
            "$top/lib/libLLVM*.a"
    fi
    # Extract target runtime dir (libc++/libunwind/libomp) with an anchored
    # wildcard so both x86_64-unknown-linux-gnu and aarch64-unknown-linux-gnu
    # match cleanly.
    tar --use-compress-program="zstd -d --long=30" -xf "$archive" \
        -C "$stage" --strip-components=1 --wildcards \
        "$@" "$top/lib/*-linux-gnu"
fi

# Free the 1.1-1.2 GB archive immediately before moving into place
rm -f "$archive"

verify_prefix "$stage"
printf '%s\n' "$expected_marker" > "$stage/.llvm-version"

rm -rf "$prefix"
mv "$stage" "$prefix"

echo "Installed LLVM $LLVM_VERSION ($arch) to $prefix:"
"$prefix/bin/clang" --version | sed -n 1p
"$prefix/bin/opt" --version | grep 'LLVM version' || true
"$prefix/bin/llc" --version | grep 'LLVM version' || true
"$prefix/bin/llvm-objdump" --version | grep 'LLVM version' || true
