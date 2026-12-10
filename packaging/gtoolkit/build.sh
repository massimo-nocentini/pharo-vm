#!/bin/sh
# build.sh - build the Glamorous Toolkit image: a GlamorousToolkit release image
# (Pharo 13.1) with Sparta-Cairo, PharoGToolkit-Web and PharoGToolkit-Welcome
# (load.st), checked by smoke.st, zipped (docs/GToolkit.md)
#
#   sh packaging/gtoolkit/build.sh <vm-dir> <GlamorousToolkit image zip> <out.zip>
#
# It delegates to packaging/batteries/build.sh with this directory's load.st and
# smoke.st, whose lines begin with GToolkit, and the name Pharo13.1-gtoolkit.
#
# Environment:
#   GTOOLKIT_SPARTA            path to the src/ directory of feenkcom/sparta
#                              (if unset, cloned at the pinned commit into a
#                              temporary directory)
#   GTOOLKIT_SPARTA_REPO       git URL of feenkcom/sparta (default:
#                              https://github.com/feenkcom/sparta.git)
#   GTOOLKIT_SPARTA_COMMIT     commit of feenkcom/sparta to check out (default:
#                              f265faecdefa1a325646d885e62a60f1c6250e89)
#   GTOOLKIT_VMPLUGINSPRIMITIVES  path to vm-plugins-primitives.st/src (default:
#                              plugins/UtilsPlugin/vm-plugins-primitives.st/src)
#   plus BATTERIES_NAME, BATTERIES_WORK, BATTERIES_TIMEOUT of batteries/build.sh.
#
# The status is 0 when load.st printed 'GToolkit loaded ... ok', smoke.st
# 'GToolkit smoke ... ok' and the zip was written, else 1 (2 for a usage error).

set -u

HERE=$(cd "$(dirname "$0")" && pwd) || exit 2

SPARTA_REPO=${GTOOLKIT_SPARTA_REPO:-https://github.com/feenkcom/sparta.git}
SPARTA_COMMIT=${GTOOLKIT_SPARTA_COMMIT:-f265faecdefa1a325646d885e62a60f1c6250e89}

cleanup_sparta=
if test -z "${GTOOLKIT_SPARTA:-}"; then
    SPARTA_TMP=$(mktemp -d "${TMPDIR:-/tmp}/gtoolkit-sparta.XXXXXX") || exit 1
    cleanup_sparta=$SPARTA_TMP
    trap 'rm -rf "$cleanup_sparta"' EXIT INT TERM
    echo "GToolkit: fetching Sparta-Cairo ($SPARTA_COMMIT) from $SPARTA_REPO"
    git init -q "$SPARTA_TMP" &&
        git -C "$SPARTA_TMP" remote add origin "$SPARTA_REPO" &&
        git -C "$SPARTA_TMP" fetch -q --depth 1 origin "$SPARTA_COMMIT" &&
        git -C "$SPARTA_TMP" checkout -q FETCH_HEAD || {
            echo "FAIL: could not fetch $SPARTA_REPO @ $SPARTA_COMMIT" >&2
            exit 1
        }
    GTOOLKIT_SPARTA=$SPARTA_TMP/src
fi
if ! test -d "$GTOOLKIT_SPARTA/Sparta-Cairo"; then
    echo "FAIL: no Sparta-Cairo in $GTOOLKIT_SPARTA" >&2
    exit 1
fi
GTOOLKIT_SPARTA=$(cd "$GTOOLKIT_SPARTA" && pwd) || exit 1

BATTERIES_SCRIPTS=$HERE
BATTERIES_MARK=GToolkit
BATTERIES_DEFAULT_NAME=Pharo13.1-gtoolkit
export BATTERIES_SCRIPTS BATTERIES_MARK BATTERIES_DEFAULT_NAME GTOOLKIT_SPARTA

sh "$HERE/../batteries/build.sh" "$@"
