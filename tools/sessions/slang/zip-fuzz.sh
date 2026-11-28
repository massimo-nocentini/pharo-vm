#!/bin/sh
# zip-fuzz.sh NATIVE_BUILD [ITERATIONS [SEED]] - builds zip-fuzz.c with clang, -fsanitize=address,undefined,
# against plugins/ZipPlugin/src/common/ZipPlugin.c of this checkout, and runs it (default 100000 iterations;
# about 30 s per 100000).  NATIVE_BUILD is a configured CMake build of the VM (for its config.h and the
# include flags of its ZipPlugin target: -DFEATURE_PLUGIN_ZIP=ON).  The binary is NATIVE_BUILD/zip-fuzz.
# Exit status: that of the fuzzer (non-zero, with the sanitizer's report, on the first fault).
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
test $# -ge 1 || { sed -n '2,7p' "$0"; exit 2; }
B=$(cd "$1" && pwd) || exit 2
flags=$B/CMakeFiles/ZipPlugin.dir/flags.make
test -f "$flags" || { echo "zip-fuzz: no $flags (configure with -DFEATURE_PLUGIN_ZIP=ON)" >&2; exit 2; }
inc=$(sed -n 's/^C_INCLUDES = //p' "$flags")
clang -DCOGMTVM=0 -DDEBUGVM=0 -DIMMUTABILITY=1 -DLSB_FIRST=1 $inc -I"$REPO/plugins/ZipPlugin/src/common" \
  -fsanitize=address,undefined -fno-sanitize-recover=all -g -O1 \
  -Wno-int-conversion -Wno-pointer-sign -Wno-unused-function "$HERE/zip-fuzz.c" -o "$B/zip-fuzz" || exit 2
exec "$B/zip-fuzz" "${2:-100000}" ${3:+"$3"}
