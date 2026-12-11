#!/bin/sh
# check-clang.sh [--version VER] BUILD_DIR... - fail unless CMake configured
# each build tree with clang for C and clang++ for C++ (compiler id Clang, or
# AppleClang on macOS; emcc and em++ report Clang too), and optionally require
# CMAKE_<LANG>_COMPILER_VERSION to equal VER (e.g. 23.1.7), as the CI jobs
# require.
#
#   sh scripts/check-clang.sh build
#   sh scripts/check-clang.sh --version 23.1.7 build
#
# CMake records the compiler it detected in
# BUILD_DIR/CMakeFiles/<cmake version>/CMake<LANG>Compiler.cmake.

want_version=
while test $# -gt 0; do
    case $1 in
        --version)
            if test $# -lt 2 || test -z "$2"; then
                echo "usage: $0 [--version VER] BUILD_DIR..." >&2
                exit 2
            fi
            want_version=$2
            shift 2
            ;;
        --)
            shift
            break
            ;;
        -*)
            echo "usage: $0 [--version VER] BUILD_DIR..." >&2
            exit 2
            ;;
        *)
            break
            ;;
    esac
done

if test $# -eq 0; then
    echo "usage: $0 [--version VER] BUILD_DIR..." >&2
    exit 2
fi
status=0
for dir in "$@"; do
    for lang in C CXX; do
        file=$(ls "$dir"/CMakeFiles/*/CMake${lang}Compiler.cmake 2>/dev/null | tail -n 1)
        id=$(sed -n "s/^set(CMAKE_${lang}_COMPILER_ID \"\(.*\)\")\$/\1/p" "$file" 2>/dev/null)
        ver=$(sed -n "s/^set(CMAKE_${lang}_COMPILER_VERSION \"\(.*\)\")\$/\1/p" "$file" 2>/dev/null)
        compiler=$(sed -n "s/^set(CMAKE_${lang}_COMPILER \"\(.*\)\")\$/\1/p" "$file" 2>/dev/null)
        case $id in
        Clang|AppleClang)
            if test -n "$want_version" && test "$ver" != "$want_version"; then
                echo "$dir: $lang is $id ${ver:-unknown} ($compiler), expected version $want_version" >&2
                status=1
            else
                echo "$dir: $lang $id ${ver:-unknown} ($compiler)"
            fi
            ;;
        *)
            echo "$dir: $lang is '${id:-unknown}' (${compiler:-no $dir/CMakeFiles/*/CMake${lang}Compiler.cmake}), not clang" >&2
            status=1
            ;;
        esac
    done
done
exit $status
