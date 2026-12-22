#!/bin/sh
# package-llvm-orc-plugin.sh - package the optional external LLVMOrcPlugin
# sidecar zip (zero Python).
#
# Usage:
#   scripts/package-llvm-orc-plugin.sh \
#     --plugin <path/to/libLLVMOrcPlugin.{so,dylib}> \
#     --version <version> \
#     --platform <Linux-x86_64|Linux-aarch64|Darwin-arm64> \
#     -o <out.zip>
#
# Verifies symbol isolation (no public LLVM C/C++ symbols leaked) and zero
# dynamic libLLVM/libclang linkage before staging the plugin + README.md into
# a self-contained zip archive.

set -eu

die() {
    echo "package-llvm-orc-plugin.sh: $*" >&2
    exit 1
}

usage() {
    sed -n '2,/^$/p' "$0" | sed 's/^# \{0,1\}//'
}

plugin=
version=
platform=
out=

while [ $# -gt 0 ]; do
    case $1 in
        --plugin)
            [ $# -ge 2 ] || die "--plugin requires a path"
            plugin=$2
            shift 2
            ;;
        --version)
            [ $# -ge 2 ] || die "--version requires a value"
            version=$2
            shift 2
            ;;
        --platform)
            [ $# -ge 2 ] || die "--platform requires a value"
            platform=$2
            shift 2
            ;;
        -o|--output)
            [ $# -ge 2 ] || die "$1 requires an output zip path"
            out=$2
            shift 2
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

[ -n "$plugin" ] || die "--plugin is required"
[ -n "$version" ] || die "--version is required"
[ -n "$platform" ] || die "--platform is required"
[ -n "$out" ] || die "-o <out.zip> is required"

case $platform in
    Linux-x86_64|Linux-aarch64)
        expected_name="libLLVMOrcPlugin.so"
        is_linux=yes
        ;;
    Darwin-arm64)
        expected_name="libLLVMOrcPlugin.dylib"
        is_linux=no
        ;;
    *)
        die "unsupported --platform '$platform' (expected Linux-x86_64, Linux-aarch64, or Darwin-arm64)"
        ;;
esac

[ -f "$plugin" ] || die "plugin file not found: $plugin"
[ -s "$plugin" ] || die "plugin file is empty: $plugin"

plugin_base=$(basename "$plugin")
if [ "$plugin_base" != "$expected_name" ]; then
    die "expected plugin named '$expected_name' for $platform (got '$plugin_base')"
fi

if command -v zip >/dev/null 2>&1; then
    zip_tool=zip
elif command -v cmake >/dev/null 2>&1; then
    zip_tool=cmake
else
    die "zip (or cmake) is required on PATH"
fi

if [ "$is_linux" = yes ]; then
    if command -v nm >/dev/null 2>&1; then
        exported=$(nm -D --defined-only "$plugin" | awk '{print $NF}')
        leaked=$(printf '%s\n' "$exported" | grep -E '^(LLVM|_Z.*4llvm)' || true)
        if [ -n "$leaked" ]; then
            echo "package-llvm-orc-plugin.sh: ERROR: public LLVM symbols leaked from $plugin:" >&2
            printf '%s\n' "$leaked" | head -n 20 >&2
            exit 1
        fi
        for req_sym in getModuleName setInterpreter initialiseModule shutdownModule primitiveInfo; do
            if ! printf '%s\n' "$exported" | grep -qx "$req_sym"; then
                die "missing expected Pharo plugin symbol '$req_sym' in $plugin"
            fi
        done
        sym_count=$(printf '%s\n' "$exported" | grep -c . || true)
        echo "Symbol isolation ok ($sym_count exported Pharo plugin symbols, 0 leaked LLVM symbols)"
    fi

    if command -v ldd >/dev/null 2>&1; then
        ldd_out=$(ldd "$plugin")
        echo "Dynamic dependencies (ldd $plugin_base):"
        printf '%s\n' "$ldd_out" | sed 's/^/  /'
        if printf '%s\n' "$ldd_out" | grep -iE 'libLLVM|libclang' >/dev/null 2>&1; then
            die "unexpected dynamic libLLVM/libclang dependency in $plugin"
        fi
        if printf '%s\n' "$ldd_out" | grep -F 'not found' >/dev/null 2>&1; then
            die "unresolved dynamic dependency in $plugin"
        fi
        ldd_deps=$(printf '%s\n' "$ldd_out" | awk 'NF > 0 { print $1 }')
        disallowed=
        while IFS= read -r dep; do
            [ -n "$dep" ] || continue
            dep_base=${dep##*/}
            case "$dep_base" in
                linux-vdso.so.1|ld-linux-*.so.*|ld-linux.so.*|libc.so.6|libm.so.6|libdl.so.2|libpthread.so.0|librt.so.1|libz.so.1)
                    ;;
                *)
                    disallowed="${disallowed}${disallowed:+ }${dep}"
                    ;;
            esac
        done <<EOF
$ldd_deps
EOF
        if [ -n "$disallowed" ]; then
            die "disallowed dynamic dependency in $plugin: $disallowed (allowed: linux-vdso.so.1, ld-linux*.so.*, libc.so.6, libm.so.6, libdl.so.2, libpthread.so.0, librt.so.1, libz.so.1)"
        fi
        echo "Dynamic dependency allowlist ok ($plugin_base)"
    fi
else
    if command -v nm >/dev/null 2>&1; then
        exported=$(nm -gU "$plugin" | awk 'NF > 0 { print $NF }')
        leaked=$(printf '%s\n' "$exported" | grep -E '^(_?LLVM|__?Z.*4llvm)' || true)
        if [ -n "$leaked" ]; then
            echo "package-llvm-orc-plugin.sh: ERROR: public LLVM symbols leaked from $plugin:" >&2
            printf '%s\n' "$leaked" | head -n 20 >&2
            exit 1
        fi
        for req_sym in _getModuleName _setInterpreter _initialiseModule _shutdownModule _primitiveInfo; do
            if ! printf '%s\n' "$exported" | grep -qx "$req_sym"; then
                die "missing expected Pharo plugin symbol '$req_sym' in $plugin"
            fi
        done
        sym_count=$(printf '%s\n' "$exported" | grep -c . || true)
        echo "Symbol isolation ok ($sym_count exported Pharo plugin symbols, 0 leaked LLVM symbols)"
    fi

    if command -v otool >/dev/null 2>&1; then
        otool_out=$(otool -L "$plugin")
        echo "Dynamic dependencies (otool -L $plugin_base):"
        printf '%s\n' "$otool_out" | sed 's/^/  /'
        otool_deps=$(printf '%s\n' "$otool_out" | awk 'NR > 1 && NF > 0 { sub(/^[[:space:]]+/, ""); sub(/[[:space:]]+\(compatibility version.*$/, ""); print }')
        if printf '%s\n' "$otool_deps" | grep -vxF '@rpath/libLLVMOrcPlugin.dylib' | grep -iE 'libLLVM|libclang' >/dev/null 2>&1; then
            die "unexpected dynamic libLLVM/libclang dependency in $plugin"
        fi
        disallowed=
        while IFS= read -r dep; do
            [ -n "$dep" ] || continue
            case "$dep" in
                @rpath/libLLVMOrcPlugin.dylib|/usr/lib/libSystem.B.dylib|/usr/lib/libz.1.dylib|/usr/lib/libc++.1.dylib)
                    ;;
                *)
                    disallowed="${disallowed}${disallowed:+ }${dep}"
                    ;;
            esac
        done <<EOF
$otool_deps
EOF
        if [ -n "$disallowed" ]; then
            die "disallowed dynamic dependency in $plugin: $disallowed (allowed: @rpath/libLLVMOrcPlugin.dylib, /usr/lib/libSystem.B.dylib, /usr/lib/libz.1.dylib, /usr/lib/libc++.1.dylib)"
        fi
        echo "Dynamic dependency allowlist ok ($plugin_base)"
    fi

    if command -v vtool >/dev/null 2>&1; then
        vtool_out=$(vtool -show-build "$plugin" 2>&1 || true)
        echo "Mach-O build version (vtool -show-build $plugin_base):"
        printf '%s\n' "$vtool_out" | sed 's/^/  /'
    fi
fi

# Resolve output path before changing directories
out_dir=$(dirname "$out")
mkdir -p "$out_dir"
out_abs="$(cd "$out_dir" && pwd)/$(basename "$out")"

stage=$(mktemp -d "${TMPDIR:-/tmp}/pharo-llvm-orc-pkg.XXXXXX")
cleanup() { rm -rf "$stage"; }
trap cleanup EXIT
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

cp "$plugin" "$stage/$plugin_base"

cat > "$stage/README.md" <<EOF
# Pharo LLVM ORC JIT Optional Sidecar Plugin

- **Version**: \`$version\`
- **Platform**: \`$platform\`
- **Plugin binary**: \`$plugin_base\`
- **Embedded LLVM**: \`23.1.7\` (statically linked with hidden visibility)

## What This Sidecar Is

\`$plugin_base\` is an **optional external Pharo VM plugin** that adds an
in-process LLVM 23.1.7 ORC LLJIT Tier-3 compiler to
\`PharoVM-$version-$platform-llvmir-bin.zip\`.

The default shipped \`PharoVM-$version-$platform-llvmir-bin.zip\` remains
**100% zero-LLVM at runtime** (Pass 1 threaded interpreter + Pass 2
Copy-and-Patch JIT + Pass 3 Offline Whole-Method AOT + SIMD primitives).
Dropping this sidecar plugin into the VM directory enables live Tier-3 ORC
compilation directly from Smalltalk via \`llvm.st\` (\`LLVMOrcEngine\`).

## Installation

- **Linux** (\`Linux-x86_64\`, \`Linux-aarch64\`):
  Copy \`libLLVMOrcPlugin.so\` into the unpacked VM's \`lib/\` directory
  (next to \`libPharoVMCore.so\`):

  \`\`\`sh
  cp libLLVMOrcPlugin.so /path/to/PharoVM/lib/
  \`\`\`

- **macOS** (\`Darwin-arm64\`):
  Requires **macOS 15+** (\`Darwin-arm64\`, built against Homebrew LLVM static archives).
  Copy \`libLLVMOrcPlugin.dylib\` into the app bundle's \`Plugins/\` directory:

  \`\`\`sh
  cp libLLVMOrcPlugin.dylib /path/to/Pharo.app/Contents/MacOS/Plugins/
  \`\`\`

## Activation & Runtime Control

Batteries images ship \`llvm.st\` preinstalled. \`LLVMOrcEngine\` finds
\`$plugin_base\`, but nothing is compiled until you ask for it:

\`\`\`smalltalk
LLVMOrcEngine default isAvailable.   "=> true"
LLVMOrcEngine default isEnabled.     "=> false"
LLVMOrcEngine default compileAndInstall: Integer >> #benchFib.   "enables the plugin"
LLVMOrcEngine default statusReport.
\`\`\`

To enable the plugin whenever the image opens and, in interactive sessions,
compile the \`<llvmAot>\` methods in the background, evaluate this and save the
image (\`disableAutoStartOnResume\` undoes it):

\`\`\`smalltalk
LLVMOrcEngine default enableAutoStartOnResumeWithIdle: true.
\`\`\`

\`PHARO_LLVM_ORC_IDLE=1\` in the environment does the same for one session.
To keep the plugin off whatever the image asks for, set
\`PHARO_LLVM_ORC\` to \`0\`, \`false\`, \`off\`, or \`no\` in the environment before
launching Pharo:

\`\`\`sh
PHARO_LLVM_ORC=0 /path/to/pharo Pharo15-batteries.image
\`\`\`

## License

- **Embedded LLVM 23.1.7 components**: Licensed under the **Apache License v2.0
  with LLVM Exceptions** (\`Apache-2.0 WITH LLVM-exception\`). See
  https://llvm.org/LICENSE.txt for the full text.
- **PharoVM \`LLVMOrcPlugin\` glue**: Licensed under the **MIT License**
  (same license as PharoVM).
EOF

rm -f "$out_abs"
if [ "$zip_tool" = zip ]; then
    (cd "$stage" && zip -qr "$out_abs" "$plugin_base" README.md)
else
    (cd "$stage" && cmake -E tar cf "$out_abs" --format=zip -- "$plugin_base" README.md)
fi

out_bytes=$(wc -c < "$out_abs" | tr -d ' ')
echo "Packaged $out_abs ($out_bytes bytes)"
