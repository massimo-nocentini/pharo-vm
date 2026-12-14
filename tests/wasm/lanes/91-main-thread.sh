#!/bin/sh
# 91-main-thread - main-thread embedding and synchronous JS/DOM bridge (Phase 4 item 3)
#
# Runs:
#   1. web-js.test.mjs: standalone unit tests of packaging/emscripten/host/web-js.js
#   2. embed.test.mjs: PharoEmbed scheduler, validation, channel calls, cooperative
#      interrupt/stop/reopen, and main-thread display framebuffer/input
#   3. js-bridge-harness.js: end-to-end WebJSPlugin + host/web-js.js + st/web-js.st
#      (values, handles, calls, new, DNU, exceptions, GC finalization with zero
#      leaks, DOM events, #vm-origin trust boundary, bridge: false refusal)
#   4. node CLI check: WebJSPlugin is built in and primitiveJSIsAvailable answers false
#
# Environment (from make wasm-check): NODE, WASM_DIR, SRCDIR, TEST_DIR.

set -e

SRCDIR=$(cd "${SRCDIR:-$(dirname "$0")/../../..}" && pwd)
. "$SRCDIR/tests/wasm/lib/common.sh"

for f in "$WASM_DIR/web/pharo-web.js" "$WASM_DIR/web/pharo-web.wasm" "$WASM_DIR/node/pharo"; do
    if ! test -f "$f"; then
        echo "FAIL 91-main-thread: no $f (make wasm)"
        exit 1
    fi
done

limit 60 "$NODE" "$SRCDIR/tests/wasm/web-js.test.mjs"
limit 300 "$NODE" "$SRCDIR/tests/wasm/embed.test.mjs" "$WASM_DIR/web"
limit 300 "$NODE" "$SRCDIR/tests/wasm/worker-embed.test.mjs" "$WASM_DIR/web"
if test -d "$WASM_DIR/image/stock-batteries"; then
    limit 420 "$NODE" --expose-gc "$SRCDIR/tests/wasm/js-bridge-harness.js" "$WASM_DIR/web" "$WASM_DIR/image/stock-batteries"
else
    limit 300 "$NODE" --expose-gc "$SRCDIR/tests/wasm/js-bridge-harness.js" "$WASM_DIR/web"
fi

# Node CLI must include WebJSPlugin but keep it disabled at the host boundary
cli_dir="$TEST_DIR/91-main-thread-cli"
rm -rf "$cli_dir" && mkdir -p "$cli_dir"
cp -R "$WASM_DIR/image/stock/." "$cli_dir/"
cli_out=$(limit 60 "$WASM_DIR/node/pharo" --headless "$cli_dir/Pharo.image" --no-default-preferences eval "
| cls |
cls := (Object << #WebJSCLIProbe package: 'WebJSCLIProbe') install.
cls class compile: 'isAvailable <primitive: #primitiveJSIsAvailable module: #WebJSPlugin> ^ #failed'.
{ Smalltalk vm listBuiltinModules includes: 'WebJSPlugin (i)'. cls isAvailable }
")
if test "$cli_out" != "#(true false)"; then
    echo "FAIL 91-main-thread: CLI WebJSPlugin probe answered '$cli_out', expected '#(true false)'"
    exit 1
fi
echo "ok - node CLI has WebJSPlugin built in and disabled by default"
rm -rf "$cli_dir"

# If a pre-compiled world image exists, verify WebJS classes exist in CLI but fail with WebJSUnavailableError / PrimErrUnsupported
if test -f "$WASM_DIR/image/web/Pharo-web.image"; then
    cli_wdir="$TEST_DIR/91-main-thread-cli-world"
    rm -rf "$cli_wdir" && mkdir -p "$cli_wdir"
    cp -R "$WASM_DIR/image/web/." "$cli_wdir/"
    cli_werr="$TEST_DIR/91-main-thread-cli-world.err"
    cli_wout=$(limit 60 "$WASM_DIR/node/pharo" --headless "$cli_wdir/Pharo-web.image" --no-default-preferences eval "
| docErr rawErr |
docErr := [ JSObject document. #ok ] on: WebJSUnavailableError do: [ :e | e class name ].
rawErr := [ WebJS primitiveInvoke: #[18 1 0 0 0 0 0 0 0] meta: (Array new: 2). #ok ] on: WebJSUnavailableError do: [ :e | e class name ].
{ Smalltalk hasClassNamed: #WebJS. WebJS isAvailable. docErr. rawErr. (WebJS classPool at: #Dispatcher) isNil. (WebJS classPool at: #FinalizerRegistrar) isNil }
" 2>"$cli_werr")
    if test "$cli_wout" != "#(true false #WebJSUnavailableError #WebJSUnavailableError true true)"; then
        echo "FAIL 91-main-thread: CLI pre-compiled world probe answered '$cli_wout'"
        cat "$cli_werr"
        exit 1
    fi
    if test -s "$cli_werr"; then
        echo "FAIL 91-main-thread: CLI pre-compiled world emitted stderr noise:"
        cat "$cli_werr"
        exit 1
    fi
    echo "ok - node CLI on pre-compiled world image refuses WebJS cleanly with 0 stderr noise"
    rm -rf "$cli_wdir" "$cli_werr"
fi
