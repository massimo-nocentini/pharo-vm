#!/bin/sh
# 91-terminate-race - terminating processes that change their priority
#
# A controller at 41 or 50 starts, 40 times, a process at 40 that loops on
# `Processor activeProcess priority: 41; priority: 40' (prio), on
# `[3 + 4] valueUnpreemptively' (vu) or on `Processor yield' (yield), waits 1
# to 7 ms and terminates it.  The stock Pharo 12 image reports some of these
# terminations with Context>>#cannotReturn: from the bottom frame of the
# process (the native VMs too): until StackInterpreter>>#baseFrameCannotReturnTo:
# kept the stack page of that frame in use, the StackInterpreter ran the
# cannotReturn: on a freed page, which the next page it allocated overwrote,
# and the WebAssembly VM then looped forever inside one slice (a frozen tab,
# a frozen node).  Each process gets an error handler that records the error
# and suspends it, as the headless image exits on an unhandled one.
#
#   node      tests/wasm/st/terminate-race.st in build-wasm/node/pharo, for
#             prio, vu and yield, with 1 ms slices: 40 terminations, and no
#             error but 'computation has been terminated' (stopped after 90 s);
#   web       tests/wasm/terminate-race.test.js, through vm-driver.js and the
#             command channel as the Console page runs the VM, in pharo-web
#             and pharo-web-stock: prio and vu at 50 and 41, yield at 50,
#             with 1 and 20 ms slices; each case in a node of its own,
#             stopped after 60 s (a frozen VM keeps its event loop): the 40
#             terminations, and the channel answers after them.
#
# Environment (from make wasm-check): NODE, WASM_DIR, SRCDIR, TEST_DIR, and
# WASM_CHECK_TIMEOUT (see lib/common.sh).

SRCDIR=$(cd "${SRCDIR:-$(dirname "$0")/../../..}" && pwd)
TEST_DIR=${TEST_DIR:+$TEST_DIR/91-terminate-race}
. "$SRCDIR/tests/wasm/lib/common.sh"
lane=terminate-race
LANE_ST=$SRCDIR/tests/wasm/st/terminate-race.st
unset TERMINATE_RACE_KIND TERMINATE_RACE_SLICES TERMINATE_RACE_TIMEOUT PHARO_WEB_MODULE

for f in "$WASM_DIR/node/pharo" "$WASM_DIR/web/pharo-web.js" "$WASM_DIR/web/pharo-web.wasm" "$LANE_ST"; do
    if ! test -f "$f"; then
	echo "FAIL 91-terminate-race: no $f (make wasm)"
	exit 1
    fi
done

node_race() (
    TERMINATE_RACE_KIND=$1 PHARO_WASM_SLICE_MS=1; export TERMINATE_RACE_KIND PHARO_WASM_SLICE_MS
    limit 90 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences st --quit "$LANE_ST"
)
for kind in prio vu yield; do
    fresh "node-$kind"
    expect_match "node: $kind, 40 terminations" '^terminated 40, errors [0-9]+$' node_race $kind
done

web_race() { PHARO_WEB_MODULE=$1 limit 900 "$NODE" "$SRCDIR/tests/wasm/terminate-race.test.js" "$WASM_DIR/web" "$WASM_DIR/image/stock"; }
for module in pharo-web pharo-web-stock; do
    if ! test -f "$WASM_DIR/web/$module.wasm"; then
	skip_check "web: $module" "no $module.wasm in this build"
	continue
    fi
    fresh "web-$module"
    run "web: $module" web_race $module || continue
    if test "$status" -ne 0; then
	fail "web: $module" "$(grep -c '^not ok' smoke.out) of $(grep -c 'ok - ' smoke.out) cases failed"
	grep '^not ok' smoke.out | head -10 | sed 's/^/  | /'
    else
	ok "web: $module" "$(grep -c '^ok - ' smoke.out) cases"
    fi
done

finish 91-terminate-race
