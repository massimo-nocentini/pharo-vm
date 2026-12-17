#!/bin/sh
# 05-build-rules - the rules of the GNUmakefile, of the images and of stage.mjs
#
# Builds nothing of the VM.  The GNUmakefile and cmake/emscripten/webimage.cmake
# of SRCDIR are copied into small trees of TEST_DIR, where stand-ins log what
# cmake, emcmake, the Pharo VMs and the specs are asked to do, and the lane
# checks that
#
#   - a goal the GNUmakefile does not define goes to the Makefile of an
#     in-source build, a file of it (src/client.o) too, and that two goals
#     run one after the other under -j;
#   - the guard of WASM_BUILDDIR holds for a goal given as .DEFAULT_GOAL,
#     and for an empty WASM_BUILDDIR;
#   - a .st file of smalltalksrc that comes, goes or changes refreshes the
#     VMMaker image and generates the sources again, and nothing else does;
#   - an edit of cmake/Emscripten.cache.cmake configures the wasm build again,
#     and so does a change of WASM_LLVM_IR, WASM_TUNE, WASM_NODE_MEMORY64
#     (by default ON, NARROW and 2), WASM_FFI, WASM_FREETYPE, WASM_LIBGIT2,
#     WASM_LIBGIT2_HTTP, WASM_DEPS_DIR, WASM_IMAGE_ID, WASM_WORLD_DEFAULT,
#     WASM_EXTRA_IMAGES, WASM_EXTRA_SOURCES or WASM_GIT_PROXY, which
#     config.make records (a WASM_DEPS_DIR that does not exist is refused, and
#     so are an extra image that is not <id>=<zip>, of a bad id, of the id
#     sources, of an id given twice or of a zip that does not exist, an extra
#     .sources that does not exist, and a default proxy of git that stage.mjs
#     would refuse: not http:// or https://, with a user name or a
#     #fragment, and, as stage.mjs --check-git-proxy says, with a port or a
#     host that is none); a change of WASM_DEPS_DIR also sets it in the CMake
#     cache of the host tree (host/.deps-dir), without building the VMMaker
#     image or generating the sources again;
#   - WASM_SDL2 and WASM_FAST_INTERP, which are gone, are refused (WASM_SDL2
#     when it asks for SDL2, with WASM_SDL2=OFF changing nothing;
#     WASM_FAST_INTERP for any non-empty value, with WASM_FAST_INTERP= empty
#     changing nothing); cmake is given -UWASM_SDL2 and -UWASM_FAST_INTERP,
#     which drop them from the cache of a tree configured with them;
#   - wasm-check-browser fails without Playwright, runs page.spec.mjs and
#     then notebook.spec.mjs, webfetch.spec.mjs, websocket.spec.mjs,
#     main-thread.spec.mjs and pwa.spec.mjs on every build,
#     world.spec.mjs and channel.spec.mjs only for a build with the image
#     of the world,
#     ffi.spec.mjs only for one with the FFI,
#     git.spec.mjs only for one with libgit2, interpreter.spec.mjs only for
#     one with the module of the upstream interpreter (stockModule), and
#     pango.spec.mjs only for one with Pango (the placeholder
#     libpango-1.0.so.0 in its manifest);
#   - a class of OSWindow-Web that comes, goes or changes prepares the image
#     of the world again (and one that goes breaks nothing), and so does an
#     edit of web-libgit.st or web-channel.st, which the preparation
#     evaluates, and nothing else does; the preparation runs the command line that both Pharo 12
#     and Pharo 15 take, and leaves no image of an earlier build, nor the
#     .sources of another stock image, next to the world image;
#   - the fonts of the world image follow PHARO_WASM_HAS_FREETYPE, freetype
#     or bitmap, in PHARO_WEB_FONTS: other fonts prepare the image again, and
#     a configuration with the same ones does not;
#   - an extra image (WASM_EXTRA_IMAGE_IDS) is prepared into image/web-<id>,
#     in a work directory of its own, once, and again only when its stock
#     image changes, without preparing the default one again;
#   - download.cmake, as a script, unpacks a zip given without URL and
#     SHA256 (an extra image) once, recording it in its stamp, and wants a
#     URL without a zip;
#   - stage.mjs stages pharo-web-stock.js and .wasm as they are with
#     --stock-module, names it in manifest.stockModule and says
#     manifest.interpreter, removes an earlier one without it, and refuses a
#     bad --interpreter, a --stock-module with --interpreter stock, one of
#     another name, and one that does not exist;
#   - stage.mjs stages the catalog of images: the default one at its URLs of
#     before, an extra one (a copy of it as p99, and the image that
#     download.cmake unpacked) under image/<id>/, with the paths, labels,
#     builds and order of manifest.images, an --extra-sources file under
#     image/sources/ (not when an image has it already), and the default
#     proxy of git, checked, and written as the browser writes it; an extra
#     image named default is listed apart
#     from the default image; the build id follows the build of an image; it
#     refuses an id given twice, a bad one, the default's, sources, two
#     .sources of one name that differ, an extra world image
#     prepared with another OSWindow-Web, an --extra-sources file that is
#     not the .sources of its name, and --sdl2, which is gone; and a staging
#     without the extra image
#     removes its files;
#   - pharo_wasm_dep_fetch (cmake/emscripten/deps/fetch.cmake) takes an
#     archive from WASM_DEPS_DIR, or downloads it once (from a file:// URL
#     here), unpacks it once, records its notice, and stops at an archive of
#     another SHA256 with a message that names the file and both hashes, or
#     at a missing licence file;
#   - the patch of cmake/emscripten/deps/libffi.cmake writes both widened
#     returns into its copy of src/wasm/ffi.c, and refuses an ffi.c that has
#     the text it replaces zero times or twice.
#
# Environment (from make wasm-check): NODE, SRCDIR, TEST_DIR.  Needs GNU
# make and cmake (from PATH, or MAKE and CMAKE); exits 77 without them.

set -e

SRCDIR=$(cd "${SRCDIR:-$(dirname "$0")/../../..}" && pwd)
NODE=${NODE:-node}
# (run by hand without a TEST_DIR, in a temporary one)
if test -z "$TEST_DIR"; then
    TEST_DIR=$(mktemp -d "${TMPDIR:-/tmp}/build-rules.XXXXXX")
    trap 'rm -rf "$TEST_DIR"' EXIT
fi
make=${MAKE:-make}
cmake=${CMAKE:-cmake}
if ! "$make" --version 2>/dev/null | grep -q '^GNU Make'; then
    echo "skip: no GNU make ($make)"
    exit 77
fi
if ! "$cmake" --version >/dev/null 2>&1; then
    echo "skip: no cmake ($cmake)"
    exit 77
fi
cmake=$(command -v "$cmake")

# The settings of the make running wasm-check, and its own, must not reach
# the makes below.
for v in $(env | sed -n 's/^\(WASM_[A-Za-z0-9_]*\)=.*/\1/p'); do unset "$v"; done
unset MAKEFLAGS MFLAGS MAKELEVEL MAKEOVERRIDES GNUMAKEFLAGS EMSDK EMCMAKE PLAYWRIGHT_MODULE NODE_PATH

T=$TEST_DIR/05-build-rules
rm -rf "$T"
mkdir -p "$T/bin" "$T/home"
log=$T/calls.log
RULES_LOG=$log
export RULES_LOG

fail() {
    echo "FAIL 05-build-rules: $1"
    if test -s "$log"; then echo "(calls:)"; sed 's/^/  /' "$log"; fi
    exit 1
}

# calls WANT...: the calls logged since the last check are WANT, one line
# each (none for no WANT); empties the log
calls() {
    want=$T/want.log
    : >"$want"
    for w in "$@"; do echo "$w" >>"$want"; done
    if ! cmp -s "$want" "$log"; then
        echo "want:"; sed 's/^/  /' "$want"
        fail "$step: other calls than these"
    fi
    : >"$log"
}

# ---- stand-ins

cat >"$T/bin/cmake" <<'EOF'
#!/bin/sh
# cmake: logs a configure (-B DIR) or a build (--build DIR --target T); the
# arguments of the last configure go to RULES_LOG.configure
case $1 in
--build)
    dir=$2 target=all
    while test $# -gt 0; do
        case $1 in --target) target=$2; shift ;; esac
        shift
    done
    echo "build $(basename "$dir") $target" >>"$RULES_LOG" ;;
*)
    dir=
    echo " $* " >"$RULES_LOG.configure"
    while test $# -gt 0; do
        case $1 in -B) dir=$2; shift ;; esac
        shift
    done
    mkdir -p "$dir"
    echo "configure $(basename "$dir")" >>"$RULES_LOG" ;;
esac
EOF
cat >"$T/bin/emcmake" <<'EOF'
#!/bin/sh
echo "emcmake" >>"$RULES_LOG"
exec "$@"
EOF
# (the VMMaker VM: --headless IMAGE --no-default-preferences st --save --quit
# refreshVMMaker.st TREE, the command line of the Pharo 14 VMMaker image, whose
# Clap refuses a script without the st subcommand; it logs anything else)
cat >"$T/bin/vmmaker-vm" <<'EOF'
#!/bin/sh
case $#:$1:$2:$3:$4:$5:$6:$7 in
8:--headless:*.image:--no-default-preferences:st:--save:--quit:*/scripts/refreshVMMaker.st)
    echo "refresh" >>"$RULES_LOG" ;;
*)
    echo "refresh with $*" >>"$RULES_LOG"
    exit 1 ;;
esac
EOF
# (the host Pharo of webimage.cmake: --headless IMAGE --no-default-preferences
# st --save --quit prepare-web-image.st, the command line of both Pharo 12 and
# Pharo 15, with the directories in PHARO_WEB_ST_DIR and PHARO_WEB_IMAGE_DIR,
# where the stock .sources must be already, and the fonts in PHARO_WEB_FONTS,
# which go into the image; it logs anything else)
cat >"$T/bin/host-pharo" <<'EOF'
#!/bin/sh
case $#:$1:$2:$3:$4:$5:$6:$7 in
7:--headless:*.image:--no-default-preferences:st:--save:--quit:*/prepare-web-image.st) ;;
*)
    echo "prepare with $*" >>"$RULES_LOG"
    exit 1 ;;
esac
if test -z "$PHARO_WEB_ST_DIR" || test -z "$PHARO_WEB_IMAGE_DIR"; then
    echo "prepare without PHARO_WEB_ST_DIR or PHARO_WEB_IMAGE_DIR" >>"$RULES_LOG"
    exit 1
fi
case $PHARO_WEB_FONTS in
freetype|bitmap) ;;
*)
    echo "prepare with PHARO_WEB_FONTS=$PHARO_WEB_FONTS" >>"$RULES_LOG"
    exit 1 ;;
esac
if ! test -f "$PHARO_WEB_IMAGE_DIR/Pharo.sources"; then
    echo "prepare before the stock .sources is in PHARO_WEB_IMAGE_DIR" >>"$RULES_LOG"
    exit 1
fi
mkdir -p "$PHARO_WEB_IMAGE_DIR"
cat "$PHARO_WEB_ST_DIR"/OSWindow-Web/*.st >"$PHARO_WEB_IMAGE_DIR/OSWindow-Web.st"
echo "$PHARO_WEB_FONTS" >"$PHARO_WEB_IMAGE_DIR/Pharo-web.image"
: >"$PHARO_WEB_IMAGE_DIR/Pharo-web.changes"
# (the default image in image/web; an extra one says where, and in which
# work directory, the image it runs in being there)
case $(basename "$PHARO_WEB_IMAGE_DIR") in
web) echo "prepare" >>"$RULES_LOG" ;;
*) echo "prepare $(basename "$PHARO_WEB_IMAGE_DIR") in $(basename "$(dirname "$2")")" >>"$RULES_LOG" ;;
esac
EOF
chmod +x "$T/bin/"*

# A source tree: the GNUmakefile, smalltalksrc, the initial cache, the
# specs and stage.mjs (which checks WASM_GIT_PROXY)
src=$T/src
mkdir -p "$src/smalltalksrc/VMMaker" "$src/scripts" "$src/cmake" "$src/tests/wasm/lib" "$src/packaging/emscripten/tools"
cp "$SRCDIR/GNUmakefile" "$src/"
cp "$SRCDIR/packaging/emscripten/tools/stage.mjs" "$src/packaging/emscripten/tools/"
echo '"A"' >"$src/smalltalksrc/VMMaker/A.class.st"
echo '"B"' >"$src/smalltalksrc/VMMaker/B.class.st"
: >"$src/scripts/refreshVMMaker.st"
echo 'set(FLAVOUR "StackVM" CACHE STRING "" FORCE)' >"$src/cmake/Emscripten.cache.cmake"
echo 'console.log("page.spec.mjs " + process.argv[2])' >"$src/tests/wasm/page.spec.mjs"
echo 'console.log("notebook.spec.mjs " + process.argv[2])' >"$src/tests/wasm/notebook.spec.mjs"
echo 'console.log("webfetch.spec.mjs " + process.argv[2])' >"$src/tests/wasm/webfetch.spec.mjs"
echo 'console.log("websocket.spec.mjs " + process.argv[2])' >"$src/tests/wasm/websocket.spec.mjs"
echo 'console.log("main-thread.spec.mjs " + process.argv[2])' >"$src/tests/wasm/main-thread.spec.mjs"
echo 'console.log("pwa.spec.mjs " + process.argv[2])' >"$src/tests/wasm/pwa.spec.mjs"
echo 'console.log("world.spec.mjs " + process.argv[2])' >"$src/tests/wasm/world.spec.mjs"
echo 'console.log("channel.spec.mjs " + process.argv[2])' >"$src/tests/wasm/channel.spec.mjs"
echo 'console.log("ffi.spec.mjs " + process.argv[2])' >"$src/tests/wasm/ffi.spec.mjs"
echo 'console.log("git.spec.mjs " + process.argv[2])' >"$src/tests/wasm/git.spec.mjs"
echo 'console.log("pango.spec.mjs " + process.argv[2])' >"$src/tests/wasm/pango.spec.mjs"
echo 'console.log("interpreter.spec.mjs " + process.argv[2])' >"$src/tests/wasm/interpreter.spec.mjs"
mkdir -p "$T/vmmaker"
: >"$T/vmmaker/VMMaker.image"

W=$T/bw
knobs="WASM_BUILDDIR=$W CMAKE=$T/bin/cmake EMCMAKE=$T/bin/emcmake NODE=$NODE
  WASM_VMMAKER_IMAGE=$T/vmmaker/VMMaker.image WASM_VMMAKER_VM=$T/bin/vmmaker-vm"

# wmake GOAL...: the GNUmakefile of the tree on GOAL..., with the knobs
wmake() {
    HOME=$T/home "$make" -s --no-print-directory -f "$src/GNUmakefile" -C "$src" $knobs "$@" \
        >"$T/make.out" 2>&1 || { cat "$T/make.out"; fail "$step: make $* failed"; }
}

# ---- the Makefile of an in-source build

step="in-source goals"
insrc=$T/insrc
mkdir -p "$insrc/src"
echo 'int x;' >"$insrc/src/client.c"
cat >"$insrc/Makefile" <<'EOF'
.NOTPARALLEL:
.SUFFIXES:
all install:
	@echo "start $@" >>"$$RULES_LOG"; sleep 1; echo "end $@" >>"$$RULES_LOG"
src/client.o:
	@echo "forwarded $@" >>"$$RULES_LOG"
EOF
(cd "$insrc" && "$make" -s -j4 -f "$src/GNUmakefile" all install) || fail "$step: make -j4 all install failed"
calls "start all" "end all" "start install" "end install"
(cd "$insrc" && "$make" -s -f "$src/GNUmakefile" src/client.o) || fail "$step: make src/client.o failed"
calls "forwarded src/client.o"
if test -e "$insrc/src/client.o"; then fail "$step: a built-in rule made src/client.o"; fi

# ---- the guard of WASM_BUILDDIR

step="guard"
if HOME=$T/home "$make" -s -f "$src/GNUmakefile" -C "$src" .DEFAULT_GOAL=wasm-clean \
    "WASM_BUILDDIR=$src" >"$T/make.out" 2>&1; then
    fail "$step: wasm-clean as .DEFAULT_GOAL ran on the source tree"
fi
grep -q 'is the source tree' "$T/make.out" || { cat "$T/make.out"; fail "$step: no refusal of the source tree"; }
test -f "$src/cmake/Emscripten.cache.cmake" || fail "$step: the source tree lost cmake/"
if HOME=$T/home "$make" -s -f "$src/GNUmakefile" -C "$src" wasm-clean WASM_BUILDDIR= >"$T/make.out" 2>&1; then
    fail "$step: wasm-clean ran with an empty WASM_BUILDDIR"
fi
grep -q 'WASM_BUILDDIR is empty' "$T/make.out" || { cat "$T/make.out"; fail "$step: no refusal of an empty WASM_BUILDDIR"; }

# ---- the generation of the sources

step="first generation"
wmake "$W/host/.generated"
# (the copied VMMaker image is refreshed)
calls "configure host" "build host vmmaker_vm" "build host vmmaker" "refresh" "build host generate-sources"
step="nothing changed"
wmake "$W/host/.generated"
calls
step="a .st file goes"
rm "$src/smalltalksrc/VMMaker/B.class.st"
wmake "$W/host/.generated"
calls "build host vmmaker_vm" "build host vmmaker" "refresh" "build host generate-sources"
step="nothing changed after a .st file went"
wmake "$W/host/.generated"
calls
step="a .st file comes"
echo '"C"' >"$src/smalltalksrc/VMMaker/C.class.st"
wmake "$W/host/.generated"
calls "build host vmmaker_vm" "build host vmmaker" "refresh" "build host generate-sources"
step="a .st file changes"
# (a second later: the clock of file times is coarse, and an edit within the
# same tick as the stamp of the step before would look older than it)
sleep 1
echo '"A, edited"' >"$src/smalltalksrc/VMMaker/A.class.st"
wmake "$W/host/.generated"
calls "build host vmmaker_vm" "build host vmmaker" "refresh" "build host generate-sources"

# ---- the configuration of the wasm build

step="first configuration"
wmake "$W/cmake/.configured"
calls "emcmake" "configure cmake"
step="nothing changed in the configuration"
wmake "$W/cmake/.configured"
calls
step="the initial cache changes"
sleep 1
echo 'set(GENERATE_SOURCES OFF CACHE BOOL "" FORCE)' >>"$src/cmake/Emscripten.cache.cmake"
wmake "$W/cmake/.configured"
calls "emcmake" "configure cmake"
step="a setting changes"
wmake "$W/cmake/.configured" WASM_SLICE_MS=10
calls "emcmake" "configure cmake"
step="the generated interpreter, in a memory64 node VM"
wmake "$W/cmake/.configured" WASM_LLVM_IR=OFF WASM_TUNE=OFF WASM_NODE_MEMORY64=1
calls "emcmake" "configure cmake"
for s in WASM_LLVM_IR=OFF WASM_LLVM_IR_AOT=OFF WASM_TUNE=OFF WASM_NODE_MEMORY64=1 WASM_WEB_MEMORY64=2; do
    grep -qx "${s%%=*} = ${s#*=}" "$W/config.make" || { cat "$W/config.make"; fail "$step: config.make does not record $s"; }
done
for s in LLVM_IR_INTERP=OFF LLVM_IR_AOT=OFF WASM_TUNE=OFF WASM_NODE_MEMORY64=1 WASM_WEB_MEMORY64=2; do
    grep -q -- " -D$s " "$log.configure" || { cat "$log.configure"; fail "$step: cmake was not given -D$s"; }
done
step="the LLVM-IR interpreter, with 32-bit memories, by default"
wmake "$W/cmake/.configured"
calls "emcmake" "configure cmake"
for s in WASM_LLVM_IR=ON WASM_LLVM_IR_AOT=ON WASM_TUNE=NARROW WASM_NODE_MEMORY64=2 WASM_WEB_MEMORY64=2; do
    grep -qx "${s%%=*} = ${s#*=}" "$W/config.make" || { cat "$W/config.make"; fail "$step: config.make does not record $s"; }
done
for s in LLVM_IR_INTERP=ON LLVM_IR_AOT=ON WASM_TUNE=NARROW WASM_NODE_MEMORY64=2 WASM_WEB_MEMORY64=2; do
    grep -q -- " -D$s " "$log.configure" || { cat "$log.configure"; fail "$step: cmake was not given -D$s"; }
done
step="LLVM-IR is turned off (auto-disables AOT)"
wmake "$W/cmake/.configured" WASM_LLVM_IR=OFF
calls "emcmake" "configure cmake"
for s in WASM_LLVM_IR=OFF WASM_LLVM_IR_AOT=OFF; do
    grep -qx "${s%%=*} = ${s#*=}" "$W/config.make" || { cat "$W/config.make"; fail "$step: config.make does not record $s"; }
done
for s in LLVM_IR_INTERP=OFF LLVM_IR_AOT=OFF; do
    grep -q -- " -D$s " "$log.configure" || { cat "$log.configure"; fail "$step: cmake was not given -D$s"; }
done
step="LLVM-IR and AOT are on again, by default"
wmake "$W/cmake/.configured"
calls "emcmake" "configure cmake"
for s in WASM_LLVM_IR=ON WASM_LLVM_IR_AOT=ON; do
    grep -qx "${s%%=*} = ${s#*=}" "$W/config.make" || { cat "$W/config.make"; fail "$step: config.make does not record $s"; }
done
step="the FFI is turned off"
wmake "$W/cmake/.configured" WASM_FFI=OFF
calls "emcmake" "configure cmake"
grep -qx 'WASM_FFI = OFF' "$W/config.make" || { cat "$W/config.make"; fail "$step: config.make does not record WASM_FFI = OFF"; }
step="the FFI is on again, by default"
wmake "$W/cmake/.configured"
calls "emcmake" "configure cmake"
grep -qx 'WASM_FFI = ON' "$W/config.make" || { cat "$W/config.make"; fail "$step: config.make does not record WASM_FFI = ON"; }
step="FreeType is turned off"
wmake "$W/cmake/.configured" WASM_FREETYPE=OFF
calls "emcmake" "configure cmake"
grep -qx 'WASM_FREETYPE = OFF' "$W/config.make" || { cat "$W/config.make"; fail "$step: config.make does not record WASM_FREETYPE = OFF"; }
step="FreeType is on again, by default"
wmake "$W/cmake/.configured"
calls "emcmake" "configure cmake"
grep -qx 'WASM_FREETYPE = ON' "$W/config.make" || { cat "$W/config.make"; fail "$step: config.make does not record WASM_FREETYPE = ON"; }
step="libgit2 is turned on"
wmake "$W/cmake/.configured" WASM_LIBGIT2=ON
calls "emcmake" "configure cmake"
grep -qx 'WASM_LIBGIT2 = ON' "$W/config.make" || { cat "$W/config.make"; fail "$step: config.make does not record WASM_LIBGIT2 = ON"; }
grep -q -- ' -DWASM_LIBGIT2=ON ' "$log.configure" || { cat "$log.configure"; fail "$step: cmake was not given -DWASM_LIBGIT2=ON"; }
step="nothing changed with libgit2"
wmake "$W/cmake/.configured" WASM_LIBGIT2=ON
calls
step="libgit2 without its HTTP transport"
wmake "$W/cmake/.configured" WASM_LIBGIT2=ON WASM_LIBGIT2_HTTP=OFF
calls "emcmake" "configure cmake"
grep -qx 'WASM_LIBGIT2_HTTP = OFF' "$W/config.make" || { cat "$W/config.make"; fail "$step: config.make does not record WASM_LIBGIT2_HTTP = OFF"; }
grep -q -- ' -DWASM_LIBGIT2_HTTP=OFF ' "$log.configure" || { cat "$log.configure"; fail "$step: cmake was not given -DWASM_LIBGIT2_HTTP=OFF"; }
step="libgit2 is off again, by default"
wmake "$W/cmake/.configured"
calls "emcmake" "configure cmake"
grep -qx 'WASM_LIBGIT2 = OFF' "$W/config.make" || { cat "$W/config.make"; fail "$step: config.make does not record WASM_LIBGIT2 = OFF"; }
grep -qx 'WASM_LIBGIT2_HTTP = ON' "$W/config.make" || { cat "$W/config.make"; fail "$step: config.make does not record WASM_LIBGIT2_HTTP = ON"; }
step="cmake drops WASM_SDL2, which is gone, from the cache"
grep -q -- ' -UWASM_SDL2 ' "$log.configure" || { cat "$log.configure"; fail "$step: cmake was not given -UWASM_SDL2"; }
if grep -q -- '-DWASM_SDL2' "$log.configure" || grep -q 'WASM_SDL2' "$W/config.make"; then
    cat "$log.configure" "$W/config.make"
    fail "$step: cmake was given WASM_SDL2, or config.make records it"
fi
for sdl2 in ON on 1 yes; do
    step="WASM_SDL2=$sdl2 is refused"
    if HOME=$T/home "$make" -s --no-print-directory -f "$src/GNUmakefile" -C "$src" $knobs \
        "WASM_SDL2=$sdl2" "$W/cmake/.configured" >"$T/make.out" 2>&1; then
        cat "$T/make.out"
        fail "$step: make accepted it"
    fi
    grep -q "WASM_SDL2 ($sdl2) is gone: the WebAssembly VM has no SDL2 any more" "$T/make.out" ||
        { cat "$T/make.out"; fail "$step: no refusal"; }
    calls
done
step="WASM_SDL2 from the environment is refused too"
if WASM_SDL2=ON HOME=$T/home "$make" -s --no-print-directory -f "$src/GNUmakefile" -C "$src" $knobs \
    "$W/cmake/.configured" >"$T/make.out" 2>&1; then
    cat "$T/make.out"
    fail "$step: make accepted it"
fi
grep -q "WASM_SDL2 (ON) is gone" "$T/make.out" || { cat "$T/make.out"; fail "$step: no refusal"; }
calls
step="WASM_SDL2=OFF changes nothing"
wmake "$W/cmake/.configured" WASM_SDL2=OFF
calls
step="cmake drops WASM_FAST_INTERP, which is gone, from the cache"
grep -q -- ' -UWASM_FAST_INTERP ' "$log.configure" || { cat "$log.configure"; fail "$step: cmake was not given -UWASM_FAST_INTERP"; }
if grep -q -- '-DWASM_FAST_INTERP' "$log.configure" || grep -q 'WASM_FAST_INTERP' "$W/config.make"; then
    cat "$log.configure" "$W/config.make"
    fail "$step: cmake was given WASM_FAST_INTERP, or config.make records it"
fi
for fi_val in ON OFF 1 0; do
    step="WASM_FAST_INTERP=$fi_val is refused"
    if HOME=$T/home "$make" -s --no-print-directory -f "$src/GNUmakefile" -C "$src" $knobs \
        "WASM_FAST_INTERP=$fi_val" "$W/cmake/.configured" >"$T/make.out" 2>&1; then
        cat "$T/make.out"
        fail "$step: make accepted it"
    fi
    grep -q "WASM_FAST_INTERP ($fi_val) is gone:" "$T/make.out" ||
        { cat "$T/make.out"; fail "$step: no refusal"; }
    calls
done
step="WASM_FAST_INTERP from the environment is refused too"
if WASM_FAST_INTERP=OFF HOME=$T/home "$make" -s --no-print-directory -f "$src/GNUmakefile" -C "$src" $knobs \
    "$W/cmake/.configured" >"$T/make.out" 2>&1; then
    cat "$T/make.out"
    fail "$step: make accepted it"
fi
grep -q "WASM_FAST_INTERP (OFF) is gone:" "$T/make.out" || { cat "$T/make.out"; fail "$step: no refusal"; }
calls
step="WASM_FAST_INTERP= empty changes nothing"
wmake "$W/cmake/.configured" WASM_FAST_INTERP=
calls
step="a WASM_DEPS_DIR that does not exist"
if HOME=$T/home "$make" -s --no-print-directory -f "$src/GNUmakefile" -C "$src" $knobs \
    "WASM_DEPS_DIR=$T/no-archives" "$W/cmake/.configured" >"$T/make.out" 2>&1; then
    cat "$T/make.out"
    fail "$step: make accepted it"
fi
grep -q "WASM_DEPS_DIR: $T/no-archives does not exist" "$T/make.out" || { cat "$T/make.out"; fail "$step: no refusal"; }
calls
step="a WASM_DEPS_DIR"
mkdir -p "$T/archives"
wmake "$W/cmake/.configured" "WASM_DEPS_DIR=$T/archives"
# (the host's cache gets it too, for the simdjson of its SimdJSONPlugin:
# host/.deps-dir of GNUmakefile)
calls "configure host" "emcmake" "configure cmake"
grep -qx "WASM_DEPS_DIR = $T/archives" "$W/config.make" || { cat "$W/config.make"; fail "$step: config.make does not record it"; }
step="nothing changed with a WASM_DEPS_DIR"
wmake "$W/cmake/.configured" "WASM_DEPS_DIR=$T/archives"
calls
# recorded VARIABLE VALUE: config.make records it, and cmake was given it
recorded() {
    grep -qxF "$1 = $2" "$W/config.make" || { cat "$W/config.make"; fail "$step: config.make does not record $1 = $2"; }
}
given() {
    grep -qF -- " -D$1 " "$log.configure" || { cat "$log.configure"; fail "$step: cmake was not given -D$1"; }
}
step="the default proxy of git, by default"
wmake "$W/cmake/.configured"
# (without the WASM_DEPS_DIR of the step before: the host's cache drops it)
calls "configure host" "emcmake" "configure cmake"
recorded WASM_GIT_PROXY https://cors.isomorphic-git.org/
recorded WASM_EXTRA_IMAGES ""
given WASM_GIT_PROXY=https://cors.isomorphic-git.org/
given WASM_EXTRA_IMAGES=
step="nothing changed with the default proxy"
wmake "$W/cmake/.configured"
calls
mkdir -p "$T/zips"
: >"$T/zips/p98.zip"
: >"$T/zips/p99.zip"
: >"$T/zips/Old.sources"
step="extra images"
wmake "$W/cmake/.configured" "WASM_EXTRA_IMAGES=p99=$T/zips/p99.zip" WASM_IMAGE_ID=p15 \
    "WASM_EXTRA_SOURCES=$T/zips/Old.sources"
calls "emcmake" "configure cmake"
recorded WASM_EXTRA_IMAGES "p99=$T/zips/p99.zip"
recorded WASM_IMAGE_ID p15
recorded WASM_WORLD_DEFAULT ""
recorded WASM_EXTRA_SOURCES "$T/zips/Old.sources"
given "WASM_EXTRA_IMAGES=p99=$T/zips/p99.zip"
given WASM_IMAGE_ID=p15
given "WASM_EXTRA_SOURCES=$T/zips/Old.sources"
step="nothing changed with extra images"
wmake "$W/cmake/.configured" "WASM_EXTRA_IMAGES=p99=$T/zips/p99.zip" WASM_IMAGE_ID=p15 \
    "WASM_EXTRA_SOURCES=$T/zips/Old.sources"
calls
step="a second extra image, relative"
wmake "$W/cmake/.configured" "WASM_EXTRA_IMAGES=p99=$T/zips/p99.zip p98=../zips/p98.zip" WASM_IMAGE_ID=p15 \
    "WASM_EXTRA_SOURCES=$T/zips/Old.sources"
calls "emcmake" "configure cmake"
recorded WASM_EXTRA_IMAGES "p99=$T/zips/p99.zip p98=$T/zips/p98.zip"
given "WASM_EXTRA_IMAGES=p99=$T/zips/p99.zip;p98=$T/zips/p98.zip"
step="a default image of the world page"
wmake "$W/cmake/.configured" "WASM_EXTRA_IMAGES=p99=$T/zips/p99.zip" WASM_IMAGE_ID=p15 WASM_WORLD_DEFAULT=p99
calls "emcmake" "configure cmake"
recorded WASM_WORLD_DEFAULT p99
given WASM_WORLD_DEFAULT=p99
step="another default proxy of git"
wmake "$W/cmake/.configured" WASM_GIT_PROXY=https://proxy.example/git/
calls "emcmake" "configure cmake"
recorded WASM_GIT_PROXY https://proxy.example/git/
recorded WASM_EXTRA_IMAGES ""
recorded WASM_IMAGE_ID ""
given WASM_GIT_PROXY=https://proxy.example/git/
step="no default proxy of git"
wmake "$W/cmake/.configured" WASM_GIT_PROXY=
calls "emcmake" "configure cmake"
recorded WASM_GIT_PROXY ""
given WASM_GIT_PROXY=
step="nothing changed without a default proxy"
wmake "$W/cmake/.configured" WASM_GIT_PROXY=
calls
step="the default proxy of git again"
wmake "$W/cmake/.configured"
calls "emcmake" "configure cmake"
recorded WASM_GIT_PROXY https://cors.isomorphic-git.org/
# refused WHAT TEXT KNOB...: make refuses KNOB... with a message holding TEXT
refused() {
    refused_text=$2; shift 2
    if HOME=$T/home "$make" -s --no-print-directory -f "$src/GNUmakefile" -C "$src" $knobs \
        "$@" "$W/cmake/.configured" >"$T/make.out" 2>&1; then
        cat "$T/make.out"
        fail "$step: make accepted $*"
    fi
    grep -qF -- "$refused_text" "$T/make.out" || { cat "$T/make.out"; fail "$step: no refusal saying $refused_text"; }
    calls
}
step="bad extra images"
refused "an upper-case id" "the id of 'P99=$T/zips/p99.zip' is not" "WASM_EXTRA_IMAGES=P99=$T/zips/p99.zip"
refused "a dash first" "the id of '-p=$T/zips/p99.zip' is not" "WASM_EXTRA_IMAGES=-p=$T/zips/p99.zip"
refused "a long id" "the id of 'abcdefghijklmnopq=$T/zips/p99.zip' is not" \
    "WASM_EXTRA_IMAGES=abcdefghijklmnopq=$T/zips/p99.zip"
refused "no zip" "'p99' is not <id>=<zip>" "WASM_EXTRA_IMAGES=p99"
refused "a blank in the path" "'p99=$T/my': $T/my does not exist (paths with blanks are not supported)" \
    "WASM_EXTRA_IMAGES=p99=$T/my zips/p99.zip"
refused "a zip that does not exist" "$T/zips/none.zip does not exist" "WASM_EXTRA_IMAGES=p99=$T/zips/none.zip"
refused "an id twice" "an id is given twice" "WASM_EXTRA_IMAGES=p99=$T/zips/p99.zip p99=$T/zips/p98.zip"
refused "a .sources that does not exist" "'$T/zips/none.sources' does not exist" \
    "WASM_EXTRA_SOURCES=$T/zips/none.sources"
refused "no .sources" "'$T/zips/p99.zip' does not exist or is no .sources" "WASM_EXTRA_SOURCES=$T/zips/p99.zip"
refused "a bad image id" "WASM_IMAGE_ID (P15) is not" WASM_IMAGE_ID=P15
refused "a bad world default" "WASM_WORLD_DEFAULT (P15) is not" WASM_WORLD_DEFAULT=P15
refused "a world default of no image" "WASM_WORLD_DEFAULT (p98) is the id of no image" WASM_IMAGE_ID=p15 WASM_WORLD_DEFAULT=p98
refused "a proxy with a blank" "WASM_GIT_PROXY (http://a b/) is neither" "WASM_GIT_PROXY=http://a b/"
refused "the id sources" "the id of 'sources=$T/zips/p99.zip' is sources" "WASM_EXTRA_IMAGES=sources=$T/zips/p99.zip"
refused "a proxy of ftp" "WASM_GIT_PROXY (ftp://proxy.example/) is not an http:// or https:// URL" \
    "WASM_GIT_PROXY=ftp://proxy.example/"
refused "a proxy with a user" "WASM_GIT_PROXY (https://me:pw@proxy.example/) is not" \
    "WASM_GIT_PROXY=https://me:pw@proxy.example/"
refused "a proxy with a fragment" "WASM_GIT_PROXY (https://proxy.example/#x) is not" \
    "WASM_GIT_PROXY=https://proxy.example/#x"
refused "a proxy with a port that is none" \
    "WASM_GIT_PROXY (https://proxy:abc/) is refused: stage.mjs: WASM_GIT_PROXY https://proxy:abc/ is not a URL" \
    "WASM_GIT_PROXY=https://proxy:abc/"
refused "a proxy with a port too large" "WASM_GIT_PROXY (http://host:99999/) is refused" \
    "WASM_GIT_PROXY=http://host:99999/"
refused "a proxy with a bad escape in its host" "WASM_GIT_PROXY (https://%zz/) is refused" \
    "WASM_GIT_PROXY=https://%zz/"
step="a proxy with a port and an @ in its path"
wmake "$W/cmake/.configured" "WASM_GIT_PROXY=HTTPS://proxy.example:8443/a@b/?c=d"
calls "emcmake" "configure cmake"
recorded WASM_GIT_PROXY "HTTPS://proxy.example:8443/a@b/?c=d"
step="the default proxy of git, last"
wmake "$W/cmake/.configured"
calls "emcmake" "configure cmake"
recorded WASM_GIT_PROXY https://cors.isomorphic-git.org/

# ---- wasm-check-browser (on a web/ of its own; wasm is taken as built)

mkdir -p "$W/web"
echo '{ "world": false, "ffi": false, "git": false }' >"$W/web/manifest.json"
step="wasm-check-browser without Playwright"
if (cd "$src/tests/wasm/lib" && HOME=$T/home "$NODE" -e 'require.resolve("playwright")') >/dev/null 2>&1; then
    echo "05-build-rules: node finds a playwright package here: the goal without one is not checked"
elif HOME=$T/home "$make" -s -f "$src/GNUmakefile" -C "$src" $knobs -o wasm wasm-check-browser \
    >"$T/make.out" 2>&1; then
    cat "$T/make.out"
    fail "$step: it succeeded"
elif ! grep -q 'need Playwright' "$T/make.out" || grep -q 'spec.mjs /' "$T/make.out"; then
    cat "$T/make.out"
    fail "$step: no message, or a spec ran"
fi
step="wasm-check-browser, no image of the world, no FFI, no libgit2"
PLAYWRIGHT_MODULE=$T/playwright wmake -o wasm wasm-check-browser
grep -q "^page.spec.mjs $W/web\$" "$T/make.out" || { cat "$T/make.out"; fail "$step: page.spec.mjs did not run"; }
grep -q "^notebook.spec.mjs $W/web\$" "$T/make.out" || { cat "$T/make.out"; fail "$step: notebook.spec.mjs did not run"; }
grep -q "^webfetch.spec.mjs $W/web\$" "$T/make.out" || { cat "$T/make.out"; fail "$step: webfetch.spec.mjs did not run"; }
grep -q "^websocket.spec.mjs $W/web\$" "$T/make.out" || { cat "$T/make.out"; fail "$step: websocket.spec.mjs did not run"; }
grep -q "^main-thread.spec.mjs $W/web\$" "$T/make.out" || { cat "$T/make.out"; fail "$step: main-thread.spec.mjs did not run"; }
grep -q "^pwa.spec.mjs $W/web\$" "$T/make.out" || { cat "$T/make.out"; fail "$step: pwa.spec.mjs did not run"; }
test "$(grep -E -o '^(page|notebook|webfetch|websocket|main-thread|pwa)\.spec\.mjs' "$T/make.out" | tr '\n' ' ')" = "page.spec.mjs notebook.spec.mjs webfetch.spec.mjs websocket.spec.mjs main-thread.spec.mjs pwa.spec.mjs " ||
    { cat "$T/make.out"; fail "$step: the specs did not run in their order"; }
if grep -q "^world.spec.mjs" "$T/make.out" || ! grep -q "^skip world.spec.mjs" "$T/make.out"; then
    cat "$T/make.out"
    fail "$step: world.spec.mjs ran, or no skip was reported"
fi
if grep -q "^channel.spec.mjs" "$T/make.out" || ! grep -q "^skip channel.spec.mjs" "$T/make.out"; then
    cat "$T/make.out"
    fail "$step: channel.spec.mjs ran, or no skip was reported"
fi
if grep -q "^ffi.spec.mjs" "$T/make.out" || ! grep -q "^skip ffi.spec.mjs" "$T/make.out"; then
    cat "$T/make.out"
    fail "$step: ffi.spec.mjs ran, or no skip was reported"
fi
if grep -q "^git.spec.mjs" "$T/make.out" || ! grep -q "^skip git.spec.mjs" "$T/make.out"; then
    cat "$T/make.out"
    fail "$step: git.spec.mjs ran, or no skip was reported"
fi
if grep -q "^interpreter.spec.mjs" "$T/make.out" || ! grep -q "^skip interpreter.spec.mjs" "$T/make.out"; then
    cat "$T/make.out"
    fail "$step: interpreter.spec.mjs ran without a stockModule, or no skip was reported"
fi
step="wasm-check-browser, with the image of the world and the FFI, no libgit2"
printf '{\n  "world": true,\n  "ffi": true,\n  "git": false\n}\n' >"$W/web/manifest.json"
PLAYWRIGHT_MODULE=$T/playwright wmake -o wasm wasm-check-browser
grep -q "^world.spec.mjs $W/web\$" "$T/make.out" || { cat "$T/make.out"; fail "$step: world.spec.mjs did not run"; }
grep -q "^channel.spec.mjs $W/web\$" "$T/make.out" || { cat "$T/make.out"; fail "$step: channel.spec.mjs did not run"; }
grep -q "^ffi.spec.mjs $W/web\$" "$T/make.out" || { cat "$T/make.out"; fail "$step: ffi.spec.mjs did not run"; }
if grep -q "^git.spec.mjs" "$T/make.out" || ! grep -q "^skip git.spec.mjs" "$T/make.out"; then
    cat "$T/make.out"
    fail "$step: git.spec.mjs ran, or no skip was reported"
fi
step="wasm-check-browser, with the image of the world, the FFI and libgit2"
printf '{\n  "world": true,\n  "ffi": true,\n  "git": true\n}\n' >"$W/web/manifest.json"
PLAYWRIGHT_MODULE=$T/playwright wmake -o wasm wasm-check-browser
if grep -q "^pango.spec.mjs" "$T/make.out" || ! grep -q "^skip pango.spec.mjs" "$T/make.out"; then
    cat "$T/make.out"
    fail "$step: pango.spec.mjs ran, or no skip was reported"
fi
step="wasm-check-browser, with the image of the world, the FFI, libgit2, Pango and the upstream interpreter"
printf '{\n  "world": true,\n  "ffi": true,\n  "git": true,\n  "libraries": [\n    "libcairo.so.2",\n    "libpango-1.0.so.0"\n  ],\n  "stockModule": "pharo-web-stock.js"\n}\n' >"$W/web/manifest.json"
PLAYWRIGHT_MODULE=$T/playwright wmake -o wasm wasm-check-browser
for spec in page notebook webfetch websocket main-thread pwa world channel ffi git interpreter pango; do
    grep -q "^$spec.spec.mjs $W/web\$" "$T/make.out" || { cat "$T/make.out"; fail "$step: $spec.spec.mjs did not run"; }
done
if grep -q "^skip " "$T/make.out"; then cat "$T/make.out"; fail "$step: a spec was skipped"; fi
# (no rule of SDL any more: no sdl.spec.mjs, run or skipped; the paths of
# the specs, which name TEST_DIR, are not looked at)
if grep -Eq '(^|[ /])sdl\.spec\.mjs|^skip sdl' "$T/make.out"; then cat "$T/make.out"; fail "$step: something of SDL ran"; fi
step="wasm-check-browser, playwright found by node"
mkdir -p "$src/tests/node_modules/playwright"
echo 'module.exports = {}' >"$src/tests/node_modules/playwright/index.js"
wmake -o wasm wasm-check-browser
grep -q "^page.spec.mjs $W/web\$" "$T/make.out" || { cat "$T/make.out"; fail "$step: page.spec.mjs did not run"; }
grep -q "^notebook.spec.mjs $W/web\$" "$T/make.out" || { cat "$T/make.out"; fail "$step: notebook.spec.mjs did not run"; }
: >"$log"

# ---- webimage.cmake

wi=$T/webimage
st=$wi/packaging/emscripten/st
mkdir -p "$wi/cmake/emscripten" "$st/OSWindow-Web" "$wi/stock"
cp "$SRCDIR/cmake/emscripten/webimage.cmake" "$wi/cmake/emscripten/"
: >"$st/prepare-web-image.st"
: >"$st/web-libgit.st"
: >"$st/web-channel.st"
: >"$st/web-js.st"
echo 'Class { #name : #OSWebA }' >"$st/OSWindow-Web/OSWebA.class.st"
echo 'Class { #name : #OSWebB }' >"$st/OSWindow-Web/OSWebB.class.st"
: >"$wi/stock/Pharo.image"
: >"$wi/stock/Pharo.changes"
: >"$wi/stock/Pharo.sources"
cat >"$wi/CMakeLists.txt" <<EOF
cmake_minimum_required(VERSION 3.10)
project(webimage NONE)
set(WASM_HOST_PHARO "$T/bin/host-pharo")
set(WASM_STAGE_DIR "\${CMAKE_CURRENT_BINARY_DIR}")
set(WASM_STOCK_IMAGE_DIR "\${CMAKE_CURRENT_SOURCE_DIR}/stock")
set(WASM_STOCK_IMAGE_DEPENDS "\${WASM_STOCK_IMAGE_DIR}/Pharo.image")
# (as cmake/emscripten/deps/options.cmake computes it, from a cache variable of
# the test: ON by default, as there)
set(FONTS_FREETYPE ON CACHE BOOL "")
set(PHARO_WASM_HAS_FREETYPE \${FONTS_FREETYPE})
# (an extra image, as download.cmake sets it, with -DEXTRA=ON)
set(EXTRA OFF CACHE BOOL "")
if(EXTRA)
    set(WASM_EXTRA_IMAGE_IDS p99)
    set(WASM_EXTRA_STOCK_DIR_p99 "\${CMAKE_CURRENT_SOURCE_DIR}/stock-p99")
    set(WASM_EXTRA_STOCK_DEPENDS_p99 "\${WASM_EXTRA_STOCK_DIR_p99}/Pharo.image")
endif()
include(cmake/emscripten/webimage.cmake)
EOF
wb=$T/webimage-build
package=$wb/image/web/OSWindow-Web.st
fonts=$wb/wasm/webimage-fonts.txt

# wconfigure ARG...: configures the tree of webimage.cmake with ARG...
wconfigure() {
    "$cmake" -S "$wi" -B "$wb" "$@" >"$T/configure.out" 2>&1 || "$cmake" -H"$wi" -B"$wb" "$@" >"$T/configure.out" 2>&1 ||
        { cat "$T/configure.out"; fail "$step: configure failed"; }
}
# prepared_with FONTS: the world image was prepared with FONTS, which
# webimage-fonts.txt says
prepared_with() {
    test "$(cat "$wb/image/web/Pharo-web.image")" = "$1" || fail "$step: the image is not prepared with $1 fonts"
    test "$(cat "$fonts")" = "$1" || fail "$step: $fonts does not say $1"
}

# wbuild: builds the tree of webimage.cmake
wbuild() {
    "$cmake" --build "$wb" >"$T/build.out" 2>&1 || { cat "$T/build.out"; fail "$step: the build failed"; }
}

step="webimage.cmake, first build"
# (over the image of an earlier build, under its former name, and the .sources
# of another stock image, which stage.mjs would take for a second image and
# .sources)
mkdir -p "$wb/image/web"
for f in Pharo12-web.image Pharo12-web.changes Other.sources; do : >"$wb/image/web/$f"; done
"$cmake" -S "$wi" -B "$wb" >"$T/configure.out" 2>&1 || "$cmake" -H"$wi" -B"$wb" >"$T/configure.out" 2>&1 ||
    { cat "$T/configure.out"; fail "$step: configure failed"; }
wbuild
calls "prepare"
grep -q OSWebB "$package" || fail "$step: no OSWebB in $package"
prepared_with freetype
for f in Pharo12-web.image Pharo12-web.changes Other.sources; do
    if test -e "$wb/image/web/$f"; then fail "$step: $f is still in $wb/image/web"; fi
done
for f in Pharo-web.image Pharo-web.changes Pharo.sources; do
    test -f "$wb/image/web/$f" || fail "$step: no $f in $wb/image/web"
done
step="webimage.cmake, nothing changed"
wbuild
calls
step="webimage.cmake, a class comes"
echo 'Class { #name : #OSWebC }' >"$st/OSWindow-Web/OSWebC.class.st"
wbuild
calls "prepare"
grep -q OSWebC "$package" || fail "$step: no OSWebC in $package"
step="webimage.cmake, the new class changes"
sleep 1
echo '"OSWebC, edited"' >>"$st/OSWindow-Web/OSWebC.class.st"
wbuild
calls "prepare"
grep -q 'OSWebC, edited' "$package" || fail "$step: the edit is not in $package"
step="webimage.cmake, a class goes"
rm "$st/OSWindow-Web/OSWebB.class.st"
wbuild
calls "prepare"
if grep -q OSWebB "$package"; then fail "$step: OSWebB is still in $package"; fi
step="webimage.cmake, nothing changed after a class went"
wbuild
calls
step="webimage.cmake, web-libgit.st changes"
sleep 1
echo '"edited"' >>"$st/web-libgit.st"
wbuild
calls "prepare"
step="webimage.cmake, nothing changed after web-libgit.st"
wbuild
calls
step="webimage.cmake, web-channel.st changes"
sleep 1
echo '"edited"' >>"$st/web-channel.st"
wbuild
calls "prepare"
step="webimage.cmake, nothing changed after web-channel.st"
wbuild
calls
step="webimage.cmake, web-js.st changes"
sleep 1
echo '"edited"' >>"$st/web-js.st"
wbuild
calls "prepare"
step="webimage.cmake, nothing changed after web-js.st"
wbuild
calls
step="webimage.cmake, configured again with the same fonts"
wconfigure -DFONTS_FREETYPE=ON
wbuild
calls
prepared_with freetype
step="webimage.cmake, no FreeType"
wconfigure -DFONTS_FREETYPE=OFF
wbuild
calls "prepare"
prepared_with bitmap
step="webimage.cmake, configured again without FreeType"
wconfigure -DFONTS_FREETYPE=OFF
wbuild
calls
step="webimage.cmake, FreeType again"
wconfigure -DFONTS_FREETYPE=ON
wbuild
calls "prepare"
prepared_with freetype
step="webimage.cmake, an extra image"
mkdir -p "$wi/stock-p99"
for f in Pharo.image Pharo.changes Pharo.sources; do echo "p99" >"$wi/stock-p99/$f"; done
wconfigure -DEXTRA=ON
wbuild
calls "prepare web-p99 in webimage-p99"
for f in Pharo-web.image Pharo-web.changes OSWindow-Web.st Pharo.sources; do
    test -f "$wb/image/web-p99/$f" || fail "$step: no $f in $wb/image/web-p99"
done
test "$(cat "$wb/image/web-p99/Pharo.sources")" = p99 || fail "$step: not the .sources of the extra image"
prepared_with freetype
if test -e "$wb/wasm/webimage-p99"; then fail "$step: the work directory is left"; fi
step="webimage.cmake, nothing changed with an extra image"
wbuild
calls
step="webimage.cmake, the extra stock image changes"
sleep 1
echo "p99, edited" >"$wi/stock-p99/Pharo.image"
wbuild
calls "prepare web-p99 in webimage-p99"
step="webimage.cmake, the extra image goes"
wconfigure -DEXTRA=OFF
wbuild
calls
step="webimage.cmake, a fonts file that says something else"
echo 'outline' >"$fonts"
if "$cmake" --build "$wb" >"$T/build.out" 2>&1; then cat "$T/build.out"; fail "$step: the build accepted it"; fi
grep -q "says 'outline', neither freetype nor bitmap" "$T/build.out" || { cat "$T/build.out"; fail "$step: no message"; }
calls

# ---- download.cmake, in script mode, on the zip of an extra image

dl=$T/download
mkdir -p "$dl/zip"
pharo13=Pharo13.0-SNAPSHOT-64bit-d7c6f761d5
echo "image 13" >"$dl/zip/$pharo13.image"
echo "changes 13" >"$dl/zip/$pharo13.changes"
echo "sources 13" >"$dl/zip/Pharo13.1-64bit-d7c6f76.sources"
zip13=$dl/Pharo13.0-SNAPSHOT.build.749.sha.d7c6f761d5.arch.64bit.zip
(cd "$dl/zip" && "$cmake" -E tar cf "$zip13" --format=zip "$pharo13.image" "$pharo13.changes" \
    Pharo13.1-64bit-d7c6f76.sources) || fail "download: cannot make the zip"
stock13=$dl/image/stock-p13
# download WANT-STATUS ARG...: download.cmake with ARG..., into dl/download.out
download() {
    want=$1; shift
    if "$cmake" "$@" -DDOWNLOAD_DIR="$dl/downloads" -DIMAGE_DIR="$stock13" -DSTAMP="$stock13.stamp" \
        -P "$SRCDIR/cmake/emscripten/download.cmake" >"$dl/download.out" 2>&1; then
        status=ok
    else
        status=failed
    fi
    test $status = "$want" || { cat "$dl/download.out"; fail "$step: download.cmake $status"; }
}
step="download.cmake, a zip without URL and SHA256"
download ok -DURL= -DSHA256= -DZIP="$zip13"
grep -q "^-- Unpacking $zip13" "$dl/download.out" || { cat "$dl/download.out"; fail "$step: not unpacked"; }
if grep -q "not the pinned image" "$dl/download.out"; then cat "$dl/download.out"; fail "$step: compared with no pinned image"; fi
for f in Pharo.image Pharo.changes Pharo13.1-64bit-d7c6f76.sources; do
    test -f "$stock13/$f" || fail "$step: no $f in $stock13"
done
grep -qx "[0-9a-f]* $zip13" "$stock13.stamp" || { cat "$stock13.stamp"; fail "$step: the stamp does not record $zip13"; }
step="download.cmake, the same zip again"
download ok -DURL= -DSHA256= -DZIP="$zip13"
if grep -q "Unpacking" "$dl/download.out"; then cat "$dl/download.out"; fail "$step: unpacked again"; fi
step="download.cmake, neither a zip nor a URL"
download failed -DSHA256=00
grep -q "URL is not set, and no ZIP is given" "$dl/download.out" || { cat "$dl/download.out"; fail "$step: no message"; }

# ---- stage.mjs: the catalog of images

sg=$T/stage
v15=Pharo15.0-64bit-b85960f.sources
mkdir -p "$sg/stock" "$sg/web" "$sg/module" "$sg/legacy" "$sg/bad" "$sg/site"
echo "image 15" >"$sg/stock/Pharo.image"
echo "changes 15" >"$sg/stock/Pharo.changes"
echo "sources 15" >"$sg/stock/$v15"
echo "e3b0 /zips/Pharo15.0-SNAPSHOT.build.50.sha.b85960fcc6.arch.64bit.zip" >"$sg/stock.stamp"
echo "world image 15" >"$sg/web/Pharo-web.image"
echo "world changes 15" >"$sg/web/Pharo-web.changes"
cp "$sg/stock/$v15" "$sg/web/"
echo '"OSWindow-Web"' >"$sg/web/OSWindow-Web.st"
# (the copy of the default image as p99, with its stamp, and its world)
cp -R "$sg/stock" "$sg/stock-p99"
cp "$sg/stock.stamp" "$sg/stock-p99.stamp"
cp -R "$sg/web" "$sg/web-p99"
echo "legacy sources" >"$sg/legacy/Pharo15.0-64bit-4e572fe.sources"
echo "other sources 15" >"$sg/bad/$v15"
echo "var createPharoVM;" >"$sg/module/pharo-web.js"
echo "wasm" >"$sg/module/pharo-web.wasm"
echo "var createPharoVM; /* stock */" >"$sg/module/pharo-web-stock.js"
echo "stock wasm" >"$sg/module/pharo-web-stock.wasm"
cp "$sg/module/pharo-web-stock.js" "$sg/module/other.js"
echo "<!-- @BUILD@ -->" >"$sg/site/index.html"
# stage WANT-STATUS ARG...: stage.mjs into sg/out with the default image and
# ARG..., its output into sg/stage.out
stage() {
    want=$1; shift
    if "$NODE" "$SRCDIR/packaging/emscripten/tools/stage.mjs" --out "$sg/out" --web "$sg/site" \
        --module "$sg/module/pharo-web.js" --git 0123456 --ffi 1 --libgit2 1 --libgit2-http 1 \
        --web-package "$SRCDIR/packaging/emscripten/st/OSWindow-Web/OSWebDriver.class.st" \
        --stock-image "$sg/stock" --world-image "$sg/web" "$@" >"$sg/stage.out" 2>&1; then
        status=ok
    else
        status=failed
    fi
    test $status = "$want" || { cat "$sg/stage.out"; fail "$step: stage.mjs $status"; }
}
# stage_refused TEXT ARG...: stage.mjs with ARG... fails, saying TEXT
stage_refused() {
    refused_text=$1; shift
    stage failed "$@"
    grep -qF -- "$refused_text" "$sg/stage.out" || { cat "$sg/stage.out"; fail "$step: no message saying $refused_text"; }
}
# manifest JS [ARG]: JS holds of m, the manifest of sg/out, with the helpers
# of sg/check.cjs (and ARG as process.argv[4])
cat >"$sg/check.cjs" <<'CHECK'
const fs = require('fs'), path = require('path'), zlib = require('zlib'), crypto = require('crypto');
const out = process.argv[2];
const m = JSON.parse(fs.readFileSync(path.join(out, 'manifest.json'), 'utf8'));
const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);
// the file is there, as large as the manifest says, and unzips to its sha256
const served = (f) => {
  const gz = fs.readFileSync(path.join(out, f.url));
  const data = zlib.gunzipSync(gz);
  return gz.length === f.gzSize && data.length === f.size &&
    crypto.createHash('sha256').update(data).digest('hex') === f.sha256;
};
const urls = (files) => files.map((f) => f.url);
const paths = (files) => files.map((f) => f.path);
if (!eval(process.argv[3])) {
  console.log(JSON.stringify(m, null, 1));
  console.log('does not hold: ' + process.argv[3]);
  process.exit(1);
}
CHECK
manifest() {
    "$NODE" "$sg/check.cjs" "$sg/out" "$@" >"$sg/check.out" 2>&1 || { cat "$sg/check.out"; fail "$step: $1"; }
}

step="stage.mjs, the module of the upstream interpreter (WASM_STOCK_INTERP)"
stage ok --git-proxy-default= --interpreter fast --stock-module "$sg/module/pharo-web-stock.js"
manifest 'm.interpreter === "fast" && m.stockModule === "pharo-web-stock.js"'
cmp -s "$sg/out/pharo-web-stock.js" "$sg/module/pharo-web-stock.js" && cmp -s "$sg/out/pharo-web-stock.wasm" "$sg/module/pharo-web-stock.wasm" ||
    fail "$step: pharo-web-stock.js and .wasm are not staged as they are"
step="stage.mjs, without it (pharo-web-stock.js and .wasm go)"
stage ok --git-proxy-default= --interpreter fast
manifest 'm.interpreter === "fast" && !("stockModule" in m)'
test ! -e "$sg/out/pharo-web-stock.js" && test ! -e "$sg/out/pharo-web-stock.wasm" || fail "$step: an earlier stock module is left"
step="stage.mjs, the module of the upstream interpreter, refused"
stage_refused "--interpreter must be fast or stock" --git-proxy-default= --interpreter slow
stage_refused "--stock-module goes with --interpreter fast" --git-proxy-default= --interpreter stock --stock-module "$sg/module/pharo-web-stock.js"
stage_refused "--stock-module must name pharo-web-stock.js" --git-proxy-default= --stock-module "$sg/module/other.js"
stage_refused "does not exist" --git-proxy-default= --stock-module "$sg/module/missing/pharo-web-stock.js"
step="stage.mjs, an interpreter of the generated code (WASM_LLVM_IR=OFF)"
stage ok --git-proxy-default= --interpreter stock
manifest 'm.interpreter === "stock" && !("stockModule" in m)'

step="stage.mjs, one image"
stage ok --git-proxy-default=
manifest 'm.imageId === "p15" && m.images.length === 1 && m.images[0].default === true && m.worldImageId === "p15"'
manifest 'same(m.images[0].files, m.files) && m.files.every(served)'
manifest 'same(urls(m.files), ["image/Pharo.changes.gz", "image/Pharo.image.gz", "image/Pharo15.0-64bit-b85960f.sources.gz"])'
manifest 'same(paths(m.files), ["Pharo.changes", "Pharo.image", "Pharo15.0-64bit-b85960f.sources"])'
manifest 'm.images[0].id === "p15" && m.images[0].label === "Pharo 15" && m.images[0].pharo === "15.0"'
manifest 'm.images[0].pharoBuild === 50 && m.images[0].world === true && m.images[0].webPackage === m.webPackage'
manifest 'm.gitProxyDefault === "" && !("extraSources" in m) && m.world === true'
step="stage.mjs, extra images, an extra .sources and a default proxy"
stage ok --image-id p15 --extra-image "p99=$sg/stock-p99" --extra-world-image "p99=$sg/web-p99" \
    --extra-image "p13=$stock13" --extra-sources "$sg/legacy/Pharo15.0-64bit-4e572fe.sources" \
    --git-proxy-default https://proxy.example
manifest 'same(m.images.map((i) => i.id), ["p13", "p15", "p99"])'
manifest 'same(urls(m.files), ["image/Pharo.changes.gz", "image/Pharo.image.gz", "image/Pharo15.0-64bit-b85960f.sources.gz"])'
manifest 'm.images.filter((i) => i.default).length === 1 && m.images[1].default && same(m.images[1].files, m.files)'
manifest 'same(urls(m.images[2].files), ["image/p99/Pharo.changes.gz", "image/p99/Pharo.image.gz", "image/p99/Pharo15.0-64bit-b85960f.sources.gz"])'
manifest 'same(paths(m.images[2].files), ["Pharo.changes", "Pharo.image", "Pharo15.0-64bit-b85960f.sources"])'
manifest 'm.images[2].world === true && m.images[2].webPackage === m.webPackage && m.images[2].pharoBuild === 50'
manifest 'm.images[2].label === "Pharo 15 (p99)" && !("default" in m.images[2]) && m.images[1].label === "Pharo 15"'
manifest 'm.images[0].label === "Pharo 13.1" && m.images[0].pharo === "13.1" && m.images[0].pharoBuild === 749'
manifest 'm.images[0].world === false && m.images[0].webPackage === 0'
manifest 'same(paths(m.images[0].files), ["Pharo.changes", "Pharo.image", "Pharo13.1-64bit-d7c6f76.sources"])'
manifest 'm.images.every((i) => i.files.every(served))'
manifest 'same(urls(m.extraSources), ["image/sources/Pharo15.0-64bit-4e572fe.sources.gz"]) && m.extraSources.every(served)'
manifest 'same(paths(m.extraSources), ["Pharo15.0-64bit-4e572fe.sources"])'
manifest 'm.gitProxyDefault === "https://proxy.example/" && m.imageId === "p15"'
manifest 'fs.readFileSync(path.join(out, "index.html"), "utf8").includes(m.build)'
step="stage.mjs, a default image of the world page"
stage ok --image-id p15 --extra-image "p99=$sg/stock-p99" --extra-world-image "p99=$sg/web-p99" \
    --world-default p99 --git-proxy-default=
manifest 'm.imageId === "p15" && m.worldImageId === "p99" && m.images.find((i) => i.default).id === "p15"'
step="stage.mjs, an extra image named default"
stage ok --extra-image "default=$sg/stock-p99" --git-proxy-default=
manifest 'm.imageId === "p15" && same(m.images.map((i) => i.id), ["p15", "default"])'
manifest 'same(m.images.map((i) => i.label), ["Pharo 15", "Pharo 15 (default)"])'
manifest 'same(urls(m.files), ["image/Pharo.changes.gz", "image/Pharo.image.gz", "image/Pharo15.0-64bit-b85960f.sources.gz"])'
manifest 'm.images.filter((i) => i.default).length === 1 && same(m.images[0].files, m.files)'
manifest 'same(urls(m.images[1].files), ["image/default/Pharo.changes.gz", "image/default/Pharo.image.gz", "image/default/Pharo15.0-64bit-b85960f.sources.gz"])'
step="stage.mjs, the build id follows the build of an image"
stage ok --extra-image "p99=$sg/stock-p99" --git-proxy-default=
build_before=$("$NODE" -e 'console.log(JSON.parse(require("fs").readFileSync(process.argv[1], "utf8")).build)' "$sg/out/manifest.json")
echo "e3b0 /zips/Pharo15.0-SNAPSHOT.build.51.sha.b85960fcc6.arch.64bit.zip" >"$sg/stock-p99.stamp"
stage ok --extra-image "p99=$sg/stock-p99" --git-proxy-default=
manifest 'm.images[1].pharoBuild === 51 && m.build !== process.argv[4]' "$build_before"
cp "$sg/stock.stamp" "$sg/stock-p99.stamp"
step="stage.mjs, a proxy written as the browser would not"
stage ok --git-proxy-default=HTTPS:Proxy.Example:443/git
manifest 'm.gitProxyDefault === "https://proxy.example/git"'
step="stage.mjs, a proxy with a path, and no extra image any more"
stage ok --git-proxy-default=https://proxy.example/git/
manifest 'm.gitProxyDefault === "https://proxy.example/git/" && m.images.length === 1'
for f in image/p99 image/p13 image/sources; do
    if test -e "$sg/out/$f"; then fail "$step: $f is left from the staging before"; fi
done
step="stage.mjs, an --extra-sources that an image has"
stage ok --extra-sources "$sg/stock/$v15" --git-proxy-default=
manifest '!("extraSources" in m)'
if test -e "$sg/out/image/sources"; then fail "$step: image/sources is staged"; fi
step="stage.mjs, refusals"
stage_refused "--extra-image p99 is given twice" \
    --extra-image "p99=$sg/stock-p99" --extra-image "p99=$sg/stock-p99"
stage_refused "the id P99 is not" --extra-image "P99=$sg/stock-p99"
stage_refused "--extra-image p15 has the id of the default image" --extra-image "p15=$sg/stock-p99"
stage_refused "--extra-world-image p98 has no --extra-image p98" --extra-world-image "p98=$sg/web-p99"
cp -R "$sg/stock" "$sg/stock-p98"
cp "$sg/bad/$v15" "$sg/stock-p98/"
stage_refused "have two different $v15" --extra-image "p98=$sg/stock-p98"
cp -R "$sg/web" "$sg/web-p98"
echo '"another OSWindow-Web"' >"$sg/web-p98/OSWindow-Web.st"
stage_refused "must be prepared with the same OSWindow-Web" \
    --extra-image "p99=$sg/stock-p99" --extra-world-image "p99=$sg/web-p98"
stage_refused "--extra-sources $sg/bad/$v15 is not the $v15 of the site" --extra-sources "$sg/bad/$v15"
stage_refused "is not an http:// or https:// URL" --git-proxy-default ftp://proxy.example/
stage_refused "has a user name or password" --git-proxy-default https://me:secret@proxy.example/
stage_refused "has a #fragment" --git-proxy-default https://proxy.example/#x
stage_refused "--image-id P15 is not" --image-id P15
stage_refused "--world-default P15 is not" --world-default P15
stage_refused "--world-default p98 is not the id of an image" --world-default p98
stage_refused "--world-default p99 is not prepared for the world" --extra-image "p99=$sg/stock-p99" --world-default p99
# (SDL2 is gone, and its page with it)
stage_refused "bad argument --sdl2" --sdl2 1
stage_refused "--extra-image sources: image/sources/ holds the --extra-sources files" \
    --extra-image "sources=$sg/stock-p99"

# ---- pharo_wasm_dep_fetch (fetch.cmake, in script mode)

fe=$T/fetch
mkdir -p "$fe/lib-1.0" "$fe/archives" "$fe/run"
echo 'int lib;' >"$fe/lib-1.0/lib.c"
echo 'The licence of lib' >"$fe/lib-1.0/COPYING"
(cd "$fe" && "$cmake" -E tar czf lib-1.0.tar.gz lib-1.0) || fail "fetch: cannot make the archive"
sha=$("$cmake" -E sha256sum "$fe/lib-1.0.tar.gz" | sed 's/ .*//')
other=0000000000000000000000000000000000000000000000000000000000000000
# (the script: SHA256, LICENSES and WASM_DEPS_DIR from the environment)
cat >"$fe/fetch-lib.cmake" <<EOF
set(WASM_STAGE_DIR "$fe/stage")
set(WASM_DEPS_DIR "\$ENV{DEPS}")
include("$SRCDIR/cmake/emscripten/deps/fetch.cmake")
pharo_wasm_dep_fetch(lib VERSION 1.0 URL "file://$fe/lib-1.0.tar.gz"
    SHA256 "\$ENV{SHA}" FILE lib-1.0.tar.gz LICENSES \$ENV{LICENSES})
get_property(notices GLOBAL PROPERTY PHARO_WASM_NOTICES)
message("source: \${lib_SOURCE_DIR}")
message("notices: \${notices}")
EOF
# fetch WANT-STATUS DEPS SHA LICENSES: runs the script in fe/run, into fe/fetch.out
fetch() {
    if (cd "$fe/run" && DEPS=$2 SHA=$3 LICENSES=$4 "$cmake" -P "$fe/fetch-lib.cmake") >"$fe/fetch.out" 2>&1; then
        status=ok
    else
        status=failed
    fi
    test $status = "$1" || { cat "$fe/fetch.out"; fail "$step: the fetch $status"; }
}
# said TEXT: the message of the fetch says TEXT (CMake folds the lines of
# its errors)
said() {
    tr '\n' ' ' <"$fe/fetch.out" | sed 's/   */ /g' | grep -qF "$1"
}
notice="notices: lib|1.0|file://$fe/lib-1.0.tar.gz|$sha|$fe/run/deps/lib/lib-1.0/COPYING"

step="fetch, from WASM_DEPS_DIR"
cp "$fe/lib-1.0.tar.gz" "$fe/archives/"
fetch ok "$fe/archives" "$sha" COPYING
grep -q "^-- Unpacking $fe/archives/lib-1.0.tar.gz" "$fe/fetch.out" || { cat "$fe/fetch.out"; fail "$step: not unpacked from WASM_DEPS_DIR"; }
if grep -q "Downloading" "$fe/fetch.out" || test -e "$fe/stage/downloads/lib-1.0.tar.gz"; then fail "$step: it downloaded"; fi
grep -qx "source: $fe/run/deps/lib/lib-1.0" "$fe/fetch.out" || { cat "$fe/fetch.out"; fail "$step: not the source directory"; }
grep -qxF "$notice" "$fe/fetch.out" || { cat "$fe/fetch.out"; fail "$step: not the notice"; }
test -f "$fe/run/deps/lib/lib-1.0/lib.c" || fail "$step: lib.c is not unpacked"
step="fetch, from WASM_DEPS_DIR again"
fetch ok "$fe/archives" "$sha" COPYING
if grep -q "Unpacking" "$fe/fetch.out"; then cat "$fe/fetch.out"; fail "$step: unpacked again"; fi
step="fetch, another SHA256 in WASM_DEPS_DIR"
fetch failed "$fe/archives" "$other" COPYING
for w in "$fe/archives/lib-1.0.tar.gz is not lib 1.0" "$sha" "$other" "WASM_DEPS_DIR"; do
    said "$w" || { cat "$fe/fetch.out"; fail "$step: the message does not name $w"; }
done
step="fetch, a missing licence file"
fetch failed "$fe/archives" "$sha" "COPYING;LICENSE"
said "has no licence file LICENSE" || { cat "$fe/fetch.out"; fail "$step: no message"; }
step="fetch, downloaded"
fetch ok "" "$sha" COPYING
grep -q "^-- Downloading file://$fe/lib-1.0.tar.gz" "$fe/fetch.out" || { cat "$fe/fetch.out"; fail "$step: not downloaded"; }
test -f "$fe/stage/downloads/lib-1.0.tar.gz" || fail "$step: not in the downloads"
if test -e "$fe/stage/downloads/lib-1.0.tar.gz.part"; then fail "$step: the .part is left"; fi
step="fetch, downloaded already"
fetch ok "$fe/no-archives" "$sha" COPYING
if grep -q "Downloading" "$fe/fetch.out"; then cat "$fe/fetch.out"; fail "$step: downloaded again"; fi
step="fetch, a download of another SHA256"
rm -rf "$fe/stage/downloads"
fetch failed "" "$other" COPYING
for w in "is not lib 1.0" "$sha" "$other" "WASM_DEPS_DIR"; do
    said "$w" || { cat "$fe/fetch.out"; fail "$step: the message does not name $w"; }
done
if test -e "$fe/stage/downloads/lib-1.0.tar.gz" || test -e "$fe/stage/downloads/lib-1.0.tar.gz.part"; then
    fail "$step: the download is kept"
fi

# ---- the return patch of libffi.cmake (in script mode)

ff=$T/libffi
mkdir -p "$ff"
anchor='  case FFI_TYPE_UINT64:
  case FFI_TYPE_SINT64:
    DEREF_U64(rvalue, 0) = result;
    break;'
printf 'switch (rtype_id) {\n%s\n  case FFI_TYPE_POINTER:\n}\n' "$anchor" >"$ff/once.c"
printf 'switch (rtype_id) {\n  case FFI_TYPE_POINTER:\n}\n' >"$ff/none.c"
printf 'switch (rtype_id) {\n%s\n%s\n}\n' "$anchor" "$anchor" >"$ff/twice.c"
# widen FFI_C: the patch of FFI_C into ff/out.c, its output into ff/widen.out
widen() {
    rm -f "$ff/out.c"
    "$cmake" -DFFI_C="$ff/$1" -DOUTPUT="$ff/out.c" -P "$SRCDIR/cmake/emscripten/deps/libffi.cmake" >"$ff/widen.out" 2>&1
}
step="libffi, the patch"
widen once.c || { cat "$ff/widen.out"; fail "$step: it failed"; }
grep -qF "DEREF_U64(rvalue, 0) = typeof result === 'bigint' ? result : BigInt(result >>> 0);" "$ff/out.c" ||
    { cat "$ff/out.c"; fail "$step: no zero-extended UINT64"; }
grep -qF "DEREF_U64(rvalue, 0) = typeof result === 'bigint' ? result : BigInt(result | 0);" "$ff/out.c" ||
    { cat "$ff/out.c"; fail "$step: no sign-extended SINT64"; }
if grep -qF "DEREF_U64(rvalue, 0) = result;" "$ff/out.c"; then cat "$ff/out.c"; fail "$step: the old return is left"; fi
test "$(grep -c 'break;' "$ff/out.c")" = 2 || { cat "$ff/out.c"; fail "$step: not two cases"; }
step="libffi, no text to replace"
if widen none.c; then fail "$step: it was accepted"; fi
grep -q "has no return of the 64-bit integers" "$ff/widen.out" || { cat "$ff/widen.out"; fail "$step: no message"; }
if test -e "$ff/out.c"; then fail "$step: it wrote the copy"; fi
step="libffi, the text twice"
if widen twice.c; then fail "$step: it was accepted"; fi
grep -q "more than once" "$ff/widen.out" || { cat "$ff/widen.out"; fail "$step: no message"; }
if test -e "$ff/out.c"; then fail "$step: it wrote the copy"; fi

echo "05-build-rules: all checks passed"
