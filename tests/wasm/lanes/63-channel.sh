#!/bin/sh
# 63-channel - the command channel in node (SPIKE, Phase 4 item 1)
#
# channel-harness.js boots the stock image as the Console page does, with
# packaging/emscripten/st/web-channel.st next to web-repl.st, and calls into
# it through vm-driver.js and web/channel-client.js: values, errors,
# timeouts, cancels, back pressure, the REPL next to the calls and the exit,
# and prints the measures (round trip, throughput, the latency while a loop
# runs at 40, the idle slices with and without the dispatcher).  --quick
# keeps the measures short.  Stopped after 600 s.  Before it,
# web-channel.test.mjs (the host service, host/web-channel.js, alone) and
# channel-hardening.js (the channel under abuse: failing handlers, a full
# image, saved images, origins, limits; agy's counter-review of the spike).
#
# Environment (from make wasm-check): NODE, WASM_DIR, SRCDIR, TEST_DIR.

set -e

SRCDIR=$(cd "${SRCDIR:-$(dirname "$0")/../../..}" && pwd)
. "$SRCDIR/tests/wasm/lib/common.sh"

for f in "$WASM_DIR/web/pharo-web.js" "$WASM_DIR/web/pharo-web.wasm"; do
    if ! test -f "$f"; then
        echo "FAIL 63-channel: no $f (make wasm)"
        exit 1
    fi
done
limit 60 "$NODE" "$SRCDIR/tests/wasm/web-channel.test.mjs"
limit 600 "$NODE" "$SRCDIR/tests/wasm/channel-hardening.js" "$WASM_DIR/web" "$WASM_DIR/image/stock"
limit 600 "$NODE" "$SRCDIR/tests/wasm/channel-harness.js" "$WASM_DIR/web" "$WASM_DIR/image/stock" --quick
