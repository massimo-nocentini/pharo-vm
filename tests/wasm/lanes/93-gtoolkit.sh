#!/bin/sh
# 93-gtoolkit - the Glamorous Toolkit image (packaging/gtoolkit) in the node VM
#
# build-wasm/node/pharo on a copy of image/stock-gtoolkit, the extra image of id
# gtoolkit (WASM_EXTRA_IMAGES=gtoolkit=<the zip of packaging/gtoolkit/build.sh>):
# Glamorous Toolkit (Pharo 13.1) with Sparta-Cairo, PharoGToolkit-Web and
# PharoGToolkit-Welcome (docs/GToolkit.md):
#
#   registry  the registry of each VM has the libraries cairo and freetype with
#             the reference-counting functions that Sparta-Cairo binds
#             (cairo_reference, cairo_surface_get_reference_count,
#             cairo_scaled_font_get_reference_count,
#             cairo_font_face_get_reference_count), node/ has the placeholders
#             (libcairo.so.2, libfreetype.so.6), and so has manifest.libraries;
#   smoke     packaging/gtoolkit/smoke.st: checks classes, PharoGToolkit-Web
#             overrides and cursor handling, draws with Sparta-Cairo (BlElement,
#             BrButton, BrEditor, GtPharoSnippetCoder, GtInspector,
#             GtWorldElement, and directly into a PharoGToolkitMorphicForm),
#             and runs the PharoGToolkitParagraph and ByteArray fallback unit
#             checks; it must print 'PharoGToolkitMorphicForm needed: true' and
#             its last line ending in ' ok', with no FFI callout failed or
#             trapped on stderr, and no variadic one refused; it runs with
#             PHARO_WASM_FFI_TRACE=1 and names the functions the VM adapted.
#
# Skipped when the build has no image of id gtoolkit, or no cairo/FreeType.
#
# Environment (from make wasm-check): NODE, WASM_DIR, SRCDIR, TEST_DIR.

SRCDIR=$(cd "${SRCDIR:-$(dirname "$0")/../../..}" && pwd)
TEST_DIR=${TEST_DIR:+$TEST_DIR/93-gtoolkit}
. "$SRCDIR/tests/wasm/lib/common.sh"
lane=gtoolkit
started=$(date +%s)
SMOKE=$SRCDIR/packaging/gtoolkit/smoke.st
image=$WASM_DIR/image/stock-gtoolkit

if ! ls "$image"/*.image >/dev/null 2>&1; then
    skip "the build has no Glamorous Toolkit image (WASM_EXTRA_IMAGES has no gtoolkit=<zip>)"
fi
for vm in node web; do
    for library in cairo freetype; do
	if ! grep -q "^extern const PharoFFILibrary pharoFFILibrary_$library;\$" "$WASM_DIR/cmake/wasm/ffi/ffiRegistry-$vm.c" 2>/dev/null; then
	    skip "the $vm VM has no $library in its registry"
	fi
    done
done
for f in "$WASM_DIR/node/pharo" "$WASM_DIR/web/manifest.json" "$SMOKE"; do
    if ! test -f "$f"; then
	echo "FAIL 93-gtoolkit: no $f"
	exit 1
    fi
done
echo "93-gtoolkit: $WASM_DIR/node/pharo, $(ls "$image"/*.image | head -n 1)"

# registry
checks=$((checks + 1))
missing=
for vm in node web; do
    for library in cairo freetype; do
	grep -q "^extern const PharoFFILibrary pharoFFILibrary_$library;\$" "$WASM_DIR/cmake/wasm/ffi/ffiRegistry-$vm.c" \
	    || missing="$missing $library($vm)"
    done
done
for entry in cairo:cairo_reference cairo:cairo_get_reference_count cairo:cairo_surface_get_reference_count \
    cairo:cairo_scaled_font_get_reference_count cairo:cairo_font_face_get_reference_count \
    cairo:cairo_pattern_get_reference_count; do
    grep -q "{\"${entry#*:}\"," "$WASM_DIR/cmake/wasm/ffi/ffi_${entry%%:*}.c" 2>/dev/null \
	|| missing="$missing ${entry#*:}"
done
for f in libcairo.so.2 libfreetype.so.6; do
    test -f "$WASM_DIR/node/$f" || missing="$missing node/$f"
    grep -q "\"$f\"" "$WASM_DIR/web/manifest.json" || missing="$missing manifest.libraries:$f"
done
if test -n "$missing"; then
    fail registry "missing:$missing"
else
    ok registry "cairo freetype Sparta-Cairo symbols, and the placeholders"
fi

# smoke
fresh smoke "$image"
smoke() (
    PHARO_WASM_FFI_TRACE=1; export PHARO_WASM_FFI_TRACE
    limit 1200 "$WASM_DIR/node/pharo" --headless Pharo.image --no-default-preferences st --no-source "$SMOKE"
)
if run smoke smoke; then
    summary=$(grep '^GToolkit smoke classes ' smoke.out | tail -n 1)
    if test "$status" -ne 0; then
	fail smoke "exit status $status: $summary $(grep '^GToolkit smoke problem' smoke.out | head -n 3 | tr '\n' ' ')"
    elif ! grep -q 'ok$' <<EOF
$summary
EOF
    then
	fail smoke "no summary ending in ok: '$summary'"
    elif ! grep -q '^GToolkit smoke: .*PharoGToolkitMorphicForm needed: true ' smoke.out; then
	fail smoke "PharoGToolkitMorphicForm not needed: $(grep 'needed:' smoke.out)"
    elif grep -Eq 'FFI callout (failed|trapped|to a variadic function)' smoke.err; then
	fail smoke "FFI callouts on stderr: $(grep -E 'FFI callout (failed|trapped|to a variadic)' smoke.err | sort -u | head -n 3 | tr '\n' ' ')"
    else
	adapted=$(sed -n 's/^FFI callout adapted: \([^ ]*\).*/\1/p' smoke.err | sort -u | tr '\n' ' ')
	ok smoke "$summary; adapted: ${adapted:-none}"
    fi
fi

# world harness in pharo-web.js + display-worker.js (when prepared for the world)
if "$NODE" -e 'const m=JSON.parse(require("fs").readFileSync(process.argv[1],"utf8")); process.exit((m.images||[]).some(i=>i.id==="gtoolkit"&&i.world)?0:1);' "$WASM_DIR/web/manifest.json"; then
    checks=$((checks + 1))
    world_out=$TEST_DIR/world.out
    world_err=$TEST_DIR/world.err
    world_status=0
    limit 600 "$NODE" "$SRCDIR/tests/wasm/gtoolkit-world-harness.mjs" "$WASM_DIR/web" >"$world_out" 2>"$world_err" || world_status=$?
    summary=$(grep '^# [0-9]* cases,' "$world_out" | tail -n 1)
    if test "$world_status" -ne 0; then
	fail world "exit status $world_status: $summary $(grep -A 1 '^not ok -' "$world_out" | head -n 4 | tr '\n' ' ')"
    elif grep -Eq 'RuntimeError|RangeError|Aborted|unreachable|signature_mismatch|unsupported syscall' "$world_err"; then
	fail world "engine error on stderr: $(grep -E 'RuntimeError|RangeError|Aborted|unreachable|signature_mismatch|unsupported syscall' "$world_err" | head -n 3 | tr '\n' ' ')"
    else
	ok world "${summary#\# }"
    fi
fi

finish "93-gtoolkit: $(( $(date +%s) - started )) s"
