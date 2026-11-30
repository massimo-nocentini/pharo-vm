# The cairo stack

Athens draws through **cairo** and reads its fonts through **FreeType**, which the image loads by name (`CairoLibrary`, `FT2FFILibrary`). Every VM of this fork ships the same upstream release of cairo, **1.18.6**, pinned by its SHA256, with the libraries around it at their latest security releases. Two features of the stack add **Pango** with PangoCairo (text layout) and **Poppler** with poppler-glib (PDF), both on by default, next to the same cairo; [docs/PangoPoppler.md](PangoPoppler.md) explains them from the image's side. Five more features carry the other native libraries of the VM, which do not need cairo: **libgit2** with libssh2 (Iceberg), **SDL2** (OSWindow) and **SDL3**, **libarchive**, and **libffi**, which the VM itself links ([libgit2, SDL, libarchive and libffi](#libgit2-sdl-libarchive-and-libffi)). No library of a bundle comes from files.pharo.org any more. This page explains what is built, how, what is checked, and how to move to a later release.

| VM | How cairo gets there | cairo | FreeType | pixman | libpng | zlib | fontconfig | expat |
|---|---|---|---|---|---|---|---|---|
| Linux x86_64, aarch64 | built from the pinned archives (`scripts/cairo-stack/build.sh`) | 1.18.6 | 2.15.0 | 0.46.4 | 1.6.59 | 1.4 (static) | 2.18.4 | 2.11.0 (static) |
| macOS x86_64, arm64 | the same | 1.18.6 | 2.15.0 | 0.46.4 | 1.6.59 | 1.4 (static) | 2.18.4, Poppler's only | 2.11.0 (static), Poppler's only |
| Windows x86_64, ARM64 | MSYS2's binary packages, pinned by URL and SHA256 (`scripts/cairo-stack/fetch-msys2.sh`) | 1.18.6 + MSYS2's 2 patches | 2.15.0 | 0.46.4 | 1.6.59 | 1.4 | 2.18.4 | 2.10.0 |
| WebAssembly | built by CMake from the same archives (`cmake/emscripten/deps/`, `docs/WebAssembly.md`) | 1.18.6 | 2.15.0 | 0.46.4 | 1.6.59 | 1.4 | 2.18.4 with `WASM_PANGO` | 2.11.0 with `WASM_PANGO` |

The features (`build.sh --features`; the CMake option of each, all `ON` by default):

| Feature (option) | Libraries | Linux, macOS | Windows |
|---|---|---|---|
| `pango` (`FEATURE_LIB_PANGO`) | GLib 2.90.1 (with PCRE2 10.49 static inside; libffi: see `ffi`), FriBidi 1.0.18, HarfBuzz 15.2.0, Pango 1.58.2 and PangoCairo | built from the pinned archives (macOS: proxy-libintl 0.5 static inside GLib) | MSYS2's packages: the same versions but GLib 2.90.2, plus libthai 0.1.30 and libdatrie 0.2.14 |
| `poppler` (`FEATURE_LIB_POPPLER`) | GLib, libjpeg-turbo 3.2.1 (static inside libpoppler), Poppler 26.11.0 (libpoppler and libpoppler-glib, **GPL**) | built from the pinned archives (macOS also expat and fontconfig) | Poppler built from its pinned archive in the MSYS2 shell, against MSYS2's packages (libjpeg-turbo 3.2.1) |
| `ffi` (no option: always, the VM links it) | libffi 3.8.2, one per process: the VM's FFI and GLib's GObject | built, the shared `libffi.so.8` (Linux) or `libffi.8.dylib` (macOS) | MSYS2's `libffi-8.dll` 3.8.2 |
| `git` (`FEATURE_LIB_GIT2`) | libgit2 1.9.7 with 5 patches (PCRE2 and zlib static inside), libssh2 1.11.1 with 12 security patches | built from the pinned archives; OpenSSL 3.5.9's libcrypto static inside libssh2 | libgit2 and libssh2 built from their pinned archives in the MSYS2 shell, against MSYS2's OpenSSL 4.1.0 (`libcrypto-4-*.dll`), zlib and PCRE2 |
| `sdl2` (`FEATURE_LIB_SDL2`) | SDL2 2.32.10 | built from the pinned archive | MSYS2's sdl2-compat 2.32.74 (SDL2's API over SDL3 3.4.20: `SDL2.dll` loads `SDL3.dll`) |
| `sdl3` (`FEATURE_LIB_SDL3`) | SDL3 3.4.20 | built from the pinned archive | MSYS2's sdl3 3.4.20 |
| `archive` (`FEATURE_LIB_ARCHIVE`) | libarchive 3.8.11 with bzip2 1.0.8, xz 5.8.4 (liblzma) and zstd 1.6.0 static inside | built from the pinned archives | not bundled |

The WebAssembly VM has none of these features (`cmake/Emscripten.cache.cmake` turns them off), but its own options for the libraries of Pango and Poppler, `WASM_PANGO` and `WASM_POPPLER` ([docs/WebAssembly.md](WebAssembly.md), The libraries), which build them from these pins. Its own libgit2 (1.4.4, without SSH or HTTPS) and libffi (3.8.0) stay behind until they are regenerated (the `native-ahead` lines of `pins.txt`, until 2027-02-28).

`cmake/cairo-stack/pins.txt` is the single source of these versions. `check-pins.sh` keeps the wasm pins equal to the native ones, and reports the names that only the native VMs have.

**Linux needs glibc 2.38 for the stack** (Ubuntu 24.04+, Debian 13+, Fedora 39+, RHEL 10): it is built on the CI's Ubuntu 24.04 runners, and its libraries use `__isoc23_strtol`, `__isoc23_sscanf` and `fmod@GLIBC_2.38`. The VM itself still needs only glibc 2.34; on glibc 2.34 to 2.37 it starts, but Athens cannot load cairo. **Poppler also needs the system's libstdc++ with `GLIBCXX_3.4.32`** (that of GCC 13 or later: the same distributions): `libpoppler` and `libpoppler-glib` are C++ and are the only libraries of the stack that need `libstdc++.so.6` and `libgcc_s.so.1`, which the zip does not carry. `build.sh` compiles them against GCC 13's libstdc++ headers, even with clang and with a newer GCC installed (`--gcc-install-dir`), and `check.sh` fails above `GLIBCXX_3.4.32` (3.4.31 today).

## Files

| Path | What |
|---|---|
| `cmake/cairo-stack/pins.txt` | the pins: the 25 source archives and the `patch` lines of libgit2 and libssh2, and for Windows the MSYS2 packages of the closure of cairo, FreeType, libffi, Pango, SDL2, SDL3 and the DLLs that Poppler, libgit2 and libssh2 import, with their source packages and DLLs |
| `cmake/cairo-stack/patches/libgit2/*.patch`, `patches/libssh2/*.patch` | the patches of [Patches](#patches): their SHA256 in `pins.txt`; `patches/.gitattributes` keeps their bytes (no line-ending conversion) |
| `cmake/cairo-stack/keys/*.asc` | the public keys of the signers of zlib, expat, FreeType, pixman, cairo, PCRE2, libjpeg-turbo, Poppler, OpenSSL, libssh2, SDL2, SDL3, bzip2, xz, zstd and libarchive, for the [signature check](#bump-procedure) at bump time |
| `scripts/cairo-stack/build.sh` | builds the stack into a prefix (Linux, macOS); `--platform mingw` runs `fetch-msys2.sh`, then builds Poppler, libssh2 and libgit2 |
| `scripts/cairo-stack/fetch-msys2.sh` | unpacks the pinned MSYS2 packages into a prefix (Windows); `--closure` computes the closure when bumping |
| `scripts/cairo-stack/check.sh` | the assertions on a prefix or a bundle (see [What check.sh asserts](#what-checksh-asserts)) |
| `scripts/cairo-stack/probe.c` | the toy-text probe that `check.sh` compiles and runs |
| `scripts/cairo-stack/probe-text.c` | the Pango and Poppler probe that `check.sh` compiles and runs |
| `scripts/cairo-stack/probe-git.c`, `probe-sdl.c`, `probe-archive.c`, `probe-ffi.c` | the probes of the features `git` (versions, backends, a commit and a file:// clone, TLS verification, SSH host keys), `sdl2` and `sdl3`, `archive` and `ffi` |
| `scripts/cairo-stack/check-pins.sh` | pins.txt well formed, equal to the wasm pins, its URLs alive, its keys, and with `--signatures` the signatures |
| `scripts/cairo-stack/check-latest.sh` | the security watch: the pins against each upstream's latest release, and the advisories of the pinned versions |
| `scripts/cairo-stack/watch.sh` | runs `check-latest.sh`, then `check-pins.sh` (by hand, about once a week) |
| `scripts/cairo-stack/requirements.txt` | meson, ninja and pkgconf, pinned by hash |
| `cmake/cairoStack.cmake` | the VM build's side: builds or reuses the stack and puts it into the bundle |
| `cmake/emscripten/ffi/symbols/*.txt` | the C functions the images bind, per library (`git2.txt` and `sdl2.txt` too): `check.sh` asserts that each library exports them |
| `cmake/importLibFFI.cmake`, `importLibGit2.cmake`, `importSDL2.cmake`, `importLibArchive.cmake` | the VM's side: which libffi the VM links (the stack's, Apple's, the system's or the pinned pharo-project fork), and a `not bundled` line for a library without the stack |
| `packaging/cairo-stack/THIRD-PARTY-NOTICES.head.txt` | the text of the bundle's `THIRD-PARTY-NOTICES.cairo-stack.txt` |
| `packaging/cairo-stack/fonts.conf` | macOS: Poppler's fontconfig configuration (see [fontconfig on macOS](#fontconfig-on-macos)) |
| `tests/cairo-stack/ci-text.st` | CI: draws text with Pango and renders PDFs with Poppler through a zip |
| `tests/cairo-stack/ci-deps.st` | CI: loads libgit2 (a commit and a file:// clone through Iceberg), SDL2 (an OSWindow), SDL3, libarchive and libffi (callbacks) from a zip |
| `tests/cairo-stack/ci-net.st` | CI: an https clone from GitHub through a zip, badssl.com's bad certificates refused, ssh to GitHub up to authentication |

## Tools

To build the stack (Linux and macOS):

- meson ≥ 1.11 (fontconfig 2.18 needs it; Ubuntu 24.04's apt meson is 1.3.2), ninja and pkg-config:

  ```sh
  python3 -m venv ~/.venvs/cairo-stack
  ~/.venvs/cairo-stack/bin/pip install --require-hashes -r scripts/cairo-stack/requirements.txt
  export PATH=~/.venvs/cairo-stack/bin:$PATH
  ```
- cmake (zlib, libpng and expat are built with their own CMake), a C compiler (clang by default, `CC`/`CXX` otherwise), curl;
- on Linux, gperf (fontconfig): `apt install gperf`.

With a feature (Pango or Poppler) also:

- a C++ compiler (HarfBuzz, Poppler) and python3 (meson, `glib-mkenums`);
- cmake ≥ 3.28 (Poppler 26);
- on Linux, GCC 13's libstdc++: `apt install g++-13` (with clang, `build.sh` passes `--gcc-install-dir=<dir of g++-13's libgcc>`, or `$PHARO_CAIRO_STACK_GCC_INSTALL_DIR`; a GCC as `CXX` must be GCC 13);
- with Poppler: on Linux x86_64, NASM ≥ 2.13 (libjpeg-turbo's SIMD): `apt install nasm`; on macOS, gperf (Poppler's fontconfig): the Xcode command-line tools' `/usr/bin/gperf`, else `brew install gperf` (a build tool, never linked).

With the other features:

- `ffi`, `git` and `archive`: make (libffi's autotools, OpenSSL, bzip2's Makefile);
- `git`: perl (OpenSSL's `Configure`) and git (`git apply`, for the patches);
- `sdl2` and `sdl3` on Linux: the `-dev` packages of SDL's desktop backends, whose headers SDL compiles against (every backend is loaded with `dlopen` at run time, so none is a dependency of the library). CI's list, in `.github/workflows/build.yml` (`SDL_DEV_PACKAGES`), is for Ubuntu 24.04: `libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxfixes-dev libxtst-dev libxkbcommon-dev libwayland-dev wayland-protocols libpulse-dev libpipewire-0.3-dev libasound2-dev libdbus-1-dev libibus-1.0-dev libudev-dev libegl-dev libgl-dev` (SDL3 stops without XTest). A backend whose headers are missing is left out with a warning, and `check.sh` then fails on the SDL summaries. On a machine without them, `build.sh --sdl-sysroot <dir>` (`-DPHARO_CAIRO_STACK_SDL_SYSROOT=<dir>` from the VM's configure) takes the headers from a directory of packages extracted with `dpkg-deb -x`; the VM is not linked against it.

Windows needs nothing new for cairo, Pango, libffi and SDL: `fetch-msys2.sh` uses curl, zstd and tar of the MSYS2 shell. Poppler, libssh2 and libgit2 are compiled there: cmake ≥ 3.28, ninja, pkgconf, python3, git and the environment's clang/clang++ (`pacboy -S cmake:p ninja:p pkgconf:p python:p clang:p`, `pacman -S git`). A Linux stack built locally needs the glibc of the machine it was built on.

`-DFEATURE_LIB_PANGO=OFF -DFEATURE_LIB_POPPLER=OFF` needs only the tools of cairo and FreeType, and of the other features that are on.

## Building the stack

```sh
sh scripts/cairo-stack/build.sh --platform linux  --prefix <prefix> [--work <dir>] [--deps <dir>] [--downloads <dir>] [--features <list>] [--sdl-sysroot <dir>] [--glibc-max 2.38] [--jobs <n>]
sh scripts/cairo-stack/build.sh --platform darwin --arch arm64 --prefix <prefix> ...   # MACOSX_DEPLOYMENT_TARGET, default 11.0
sh scripts/cairo-stack/build.sh --platform mingw  --arch arm64 --prefix <prefix> ...   # in the MSYS2 shell: fetch-msys2.sh, then Poppler, libssh2 and libgit2
sh scripts/cairo-stack/fetch-msys2.sh --prefix <prefix> [--env ucrt64|clangarm64] [--features <list>] [--deps <dir>] [--downloads <dir>]
```

`--features` is a comma list of `pango`, `poppler`, `ffi`, `git`, `sdl2`, `sdl3` and `archive` (default all of them; `none` or empty: none); `--only freetype` builds zlib, libpng and FreeType only, and refuses features. On Linux and macOS `pango` and `poppler` imply `ffi` (libgobject links `libffi.so.8` or `libffi.8.dylib`). The map from a feature to its pins is fixed in `build.sh`, `check.sh` and `cmake/cairoStack.cmake`:

| Feature | Pins (in build order, after the core zlib, libpng, FreeType, expat, fontconfig, pixman, cairo) |
|---|---|
| `pango` | libffi, pcre2, proxy-libintl (macOS), glib, fribidi, harfbuzz, pango |
| `poppler` | libffi, pcre2, proxy-libintl (macOS), glib, libjpeg-turbo, poppler; on macOS also expat and fontconfig, which are core on Linux |
| `ffi` | libffi (Linux and macOS; Windows: MSYS2's package) |
| `git` | pcre2, openssl (Linux, macOS), libssh2, libgit2 (Windows: libssh2 and libgit2, with their patches) |
| `sdl2`, `sdl3` | SDL2, SDL3 |
| `archive` | bzip2, xz, zstd, libarchive (Linux, macOS) |

The VM's CMake does this for you (`cmake/cairoStack.cmake`): it runs `build.sh` into `<build>/cairo-stack/prefix`, or bundles the prefix of `-DPHARO_CAIRO_STACK_DIR=<prefix>` after validating its manifest. The stack is the only cairo, FreeType, libgit2, libssh2, SDL2, SDL3, libarchive and (Linux, Windows) libffi a bundle can have: nothing prebuilt is downloaded any more, except Windows' MSYS2 packages pinned in `pins.txt`.

- The features of a configure are its options: `FEATURE_LIB_PANGO`, `FEATURE_LIB_POPPLER`, `FEATURE_LIB_GIT2`, `FEATURE_LIB_SDL2`, `FEATURE_LIB_SDL3` and `FEATURE_LIB_ARCHIVE` (all `ON` by default, independent of each other; `FEATURE_LIB_ARCHIVE` bundles nothing on Windows, with a `libarchive: not bundled on Windows` line), and `ffi` on Linux and Windows always. The configure prints `cairo stack: features pango poppler ffi git sdl2 sdl3 archive` (or a part of it), passes them to `build.sh --features`, and bundles only theirs. **`-DFEATURE_LIB_POPPLER=OFF` makes a VM without GPL-3 code** (libgit2 is GPL-2.0 with a linking exception: see [Licences and sources](#licences-and-sources)). With `FEATURE_LIB_CAIRO=OFF` Pango and Poppler are off (`cairo stack: FEATURE_LIB_PANGO and FEATURE_LIB_POPPLER off (FEATURE_LIB_CAIRO is off)`); the other features do not need cairo.
- The stack is active with `BUILD_BUNDLE` on, on Linux, macOS and Windows (MSYS2), when `FEATURE_LIB_CAIRO`, `FEATURE_LIB_FREETYPE2`, `FEATURE_LIB_GIT2`, `FEATURE_LIB_SDL2`, `FEATURE_LIB_SDL3` or (not on Windows) `FEATURE_LIB_ARCHIVE` is on, and always, since the VM links the stack's libffi. FreeType, the stack's core, is then bundled even with `FEATURE_LIB_FREETYPE2` off (a line says so); cairo only with `FEATURE_LIB_CAIRO`.
- A `PHARO_CAIRO_STACK_DIR` prefix must have every requested feature (it may have more: the bundle takes only the requested ones), a manifest of `format 2`, and exactly the `patch` lines of `pins.txt` for its platform and libraries: a prefix of the earlier scripts is refused ("a stack of an older scripts/cairo-stack/build.sh or fetch-msys2.sh, from before the Pango and Poppler features"), as is one built without a requested feature ("built without the features git (its features: pango poppler ffi), which this build asks for ..."). With `ffi` the prefix must have `include/ffi.h`.
- `-DPHARO_CAIRO_STACK_GLIBC_MAX=<x.y>` (Linux, stack built by the configure) is passed to `build.sh --glibc-max`: the stack build fails when a library needs a newer `GLIBC_` symbol version than that. `-DPHARO_CAIRO_STACK_SDL_SYSROOT=<dir>` (Linux) is passed to `build.sh --sdl-sysroot`.
- Every configure of a tree with `BUILD_BUNDLE` on (the default) acts on the stack, even one that only generates the VM's sources: without the tools it stops and names them. Such a configure always needs the stack (for libffi), so a configure that only generates sources passes `-DBUILD_BUNDLE=OFF` (CI's `generate` job and the host tree of `make wasm` do); otherwise drop features (`-DFEATURE_LIB_PANGO=OFF -DFEATURE_LIB_POPPLER=OFF`, `-DFEATURE_LIB_SDL3=OFF` ...), or reuse a stack with `PHARO_CAIRO_STACK_DIR`.
- With `BUILD_BUNDLE=OFF` the stack is off (a `cairo stack: off` line): the VM bundles none of its libraries, the image loads the system's (`libgit2: not bundled (BUILD_BUNDLE=OFF): the image loads the system's (...)`, the same for SDL2, SDL3 and libarchive), and the VM links the system's libffi, or else the pharo-project fork of libffi, downloaded by URL and checked by SHA256.
- FreeBSD, OpenBSD, MSVC and Cygwin have no stack: their bundles have none of its libraries (a `not bundled` line), and the image loads the system's (on the BSDs, the cairo package and the FreeType it brings).
- The VM's configure prints where its libffi comes from: `libffi: the cairo stack's (<prefix>/lib/libffi.so.8)` on Linux, `(<prefix>/lib/libffi.8.dylib)` on macOS and `(<prefix>/lib/libffi.dll.a)` on Windows; `libffi: Apple's (<SDK>/usr/lib/libffi.tbd)` only on macOS with `BUILD_BUNDLE=OFF`.
- `-DPHARO_CAIRO_STACK=prebuilt`, which bundled the old files.pharo.org libraries (on Linux and Windows FreeType 2.9.1 to 2.12.1, cairo 1.16.0 and 1.17.4 and libpng 1.6.37, with known CVEs; on macOS cairo 1.18.4 and FreeType 2.14.3; on MSYS2, the unpinned packages of the build machine), was removed with the option itself: any value but `source` stops the configure. `PHARO_DEPENDENCIES_PREFER_DOWNLOAD_BINARIES` and `DEPENDENCIES_FORCE_BUILD`, which chose between the files.pharo.org zips of libgit2, libssh2, OpenSSL, SDL2 and libarchive and their builds from unpinned git tags, no longer have an effect: set, they print a warning. MinGW no longer copies DLLs of the build machine's MSYS2: its bundle takes them from the stack (`PHARO_STACK_BIN_DIR`, the first directory of the install step's search; a DLL found outside it stops the install, but the C/C++ runtime of the compiler).

**Downloads.** Each archive is looked for in `--deps` (the VM passes `WASM_DEPS_DIR`, which also serves the wasm deps), then in `$PHARO_CAIRO_STACK_DOWNLOADS`, then in `--downloads`. Anything missing is downloaded over HTTPS only (`curl --proto =https --tlsv1.2`) from its URL, or from its `mirror`, into `--downloads`. **Every SHA256 is checked before anything is extracted**: one wrong hash stops the build with the prefix untouched. The patches are in the repository (`cmake/cairo-stack/patches/`); their SHA256 is checked too.

**Offline and air-gapped builds** need the archives of the platform and features (24 on Linux and 25 on macOS: proxy-libintl is macOS's only; on Windows those of Poppler, libssh2 and libgit2 and the MSYS2 packages: `fetch-msys2.sh --list --env <env>` lists them) in `--deps` or `$PHARO_CAIRO_STACK_DOWNLOADS`, a pip wheelhouse for `requirements.txt` (`pip download --require-hashes -r ... -d <dir>`, then `pip install --no-index --find-links <dir> ...`), cmake, a compiler and gperf, and the tools of the features. On macOS GLib's build takes proxy-libintl from the checked archive (copied into GLib's `subprojects/packagecache/`, `--wrap-mode=nodownload`): meson downloads nothing.

**Time.** On a many-core Linux host the stack builds in about 80 s (150 s CPU) for cairo and FreeType alone, about 200 s with Pango and Poppler (Poppler's C++ dominates); on a 4-vCPU CI runner Pango and Poppler add 4 to 6 minutes (about 770 s CPU). The other features add about 1,000 s CPU on Linux x86_64 (measured: OpenSSL 340, SDL2 150, SDL3 140, libarchive 100, xz 30, zstd 20, bzip2 3, libgit2 70, libffi 13, libssh2 10); `build.sh` prints `<name>: done, <n> CPU-s` for each library. On Windows only libssh2 and libgit2 are compiled.

### Build options

All libraries: `--buildtype=release -Db_ndebug=false --wrap-mode=nofallback` (meson), `CMAKE_BUILD_TYPE=Release` (CMake), autotools (libffi), OpenSSL's `Configure` or bzip2's Makefile. cairo keeps its assertions on, as every shipped cairo had them. pkg-config sees the prefix and the private static prefix only (`PKG_CONFIG_LIBDIR=<prefix>/lib/pkgconfig:<work>/static/lib/pkgconfig`, `PKG_CONFIG_PATH` unset), CMake the prefix only (`CMAKE_PREFIX_PATH=<prefix>`, `CMAKE_FIND_USE_CMAKE_SYSTEM_PATH=OFF`, on macOS `CMAKE_IGNORE_PREFIX_PATH=/opt/homebrew;/usr/local`), and meson builds no subproject (but proxy-libintl on macOS, from the checked archive): a library of the system, Homebrew or MSYS2 cannot slip in. The one exception is SDL on Linux, which sees the system's pkg-config and CMake paths (or those of `--sdl-sysroot`) and nothing of the prefix: it needs the headers of the desktop's X11, Wayland, PulseAudio, PipeWire, ALSA, D-Bus, IBus and udev, and loads each of them with `dlopen` at run time, so that no NEEDED of SDL names them.

- **Private static copies.** zlib, expat, PCRE2, libjpeg-turbo, bzip2, xz, zstd and OpenSSL's libcrypto are static archives linked into their users (zlib into libpng, FreeType, cairo, GIO, libpoppler, libssh2, libgit2 and libarchive; expat into fontconfig; PCRE2 into libglib and libgit2; libjpeg-turbo into libpoppler; bzip2, xz and zstd into libarchive; libcrypto into libssh2, on Linux and macOS). Each is compiled with **hidden visibility** (`-fvisibility=hidden`, CMake `CMAKE_C_VISIBILITY_PRESET=hidden`; PCRE2 also `HAVE_VISIBILITY=OFF`, which empties its `PCRE2_EXPORT`, so its CMake prints a visibility warning), so that no library of the stack exports or imports one of their symbols: the IJG `jpeg_*` of `libJPEGReadWriter2Plugin`, or the system's `libcrypto.so.3` that SqueakSSL loads, would otherwise interpose. PCRE2, libjpeg-turbo, bzip2, xz and zstd are installed into `<work>/static` and OpenSSL into `<work>/stage/openssl`, never into `<prefix>`, whose `include/` is the CairoPlugin's include path.
- **libffi is shared** (Linux `libffi.so.8`, macOS `libffi.8.dylib`, with `ffi.h` in `<prefix>/include`): the VM core and libgobject link the same one, so a process holds one libffi.
- **Reproducible file names.** `-ffile-prefix-map=<work>=/cairo-stack-build` on every compile: no build path in `__FILE__` or `G_STRLOC` strings.
- **Linux, GCC 13's libstdc++** (with a feature): `--gcc-install-dir=<dir>` on every compile and link when `CC` and `CXX` are clang; the directory and `g++-13 --version` go into the manifest.

Link flags:

- Linux: `-Wl,--disable-new-dtags,-rpath,$ORIGIN` (a `DT_RPATH`, searched before `LD_LIBRARY_PATH`, so the libraries find each other even when the image loads cairo by absolute path) and `-Wl,--exclude-libs,libz.a:libexpat.a:libpcre2-8.a:libjpeg.a:libbz2.a:liblzma.a:libzstd.a:libcrypto.a` (the static copies are not re-exported); libssh2 also `-z nodelete` (OpenSSL registers exit handlers, so the library is never unmapped);
- macOS: `-arch <arch> -Wl,-rpath,@loader_path`, install names `@rpath/<name>`, an ad hoc signature on each dylib; libssh2 and libarchive export only `_libssh2_*` and `_archive_*` (`-exported_symbol`), which keeps libcrypto, zlib, bzip2, xz and zstd inside.

| Library | Built with | Options |
|---|---|---|
| zlib | CMake, static (PIC), hidden | `ZLIB_BUILD_SHARED=OFF ZLIB_BUILD_STATIC=ON ZLIB_BUILD_TESTING=OFF` |
| libpng | CMake, shared | `PNG_SHARED=ON PNG_STATIC=OFF PNG_TESTS=OFF PNG_TOOLS=OFF PNG_FRAMEWORK=OFF`, the prefix's static zlib |
| FreeType | meson, shared, **never static** | `-Dharfbuzz=disabled -Dbrotli=disabled -Dbzip2=disabled -Dpng=enabled -Dzlib=system -Dtests=disabled`; macOS also `-Dhvf=disabled` (2.15.0's HVF driver would link Apple's libhvf) |
| expat (Linux; macOS with Poppler) | CMake, static (PIC), hidden | `EXPAT_SHARED_LIBS=OFF`, no tools, examples, tests, docs or fuzzers |
| fontconfig (Linux; macOS with Poppler) | meson, shared | `-Ddoc=disabled -Dtests=disabled -Dtools=disabled -Dcache-build=disabled -Dnls=disabled -Diconv=disabled -Dfontations=disabled -Dxml-backend=expat`; Linux the system's directories (see [fontconfig](#fontconfig-on-linux)); macOS `-Ddefault-fonts-dirs=/System/Library/Fonts,/System/Library/Fonts/Supplemental,/Library/Fonts,~/Library/Fonts -Dadditional-fonts-dirs=no` (see [fontconfig on macOS](#fontconfig-on-macos)) |
| pixman | meson, shared | `-Dtests=disabled -Ddemos=disabled -Dgtk=disabled -Dlibpng=disabled -Dopenmp=disabled`; SIMD left to auto (SSE2/SSSE3, A64 NEON) |
| cairo | meson, shared | `-Dtests=disabled -Dgtk2-utils=disabled -Dglib=disabled -Dspectre=disabled -Dlzo=disabled -Dsymbol-lookup=disabled -Dxlib=disabled -Dxcb=disabled -Dxlib-xcb=disabled -Dfreetype=enabled -Dpng=enabled -Dzlib=enabled`; Linux `-Dfontconfig=enabled -Dquartz=disabled -Ddwrite=disabled`; macOS `-Dfontconfig=disabled -Dquartz=enabled -Ddwrite=disabled` |
| libffi | autotools, shared `libffi.so.8` / `libffi.8.dylib` | `--enable-shared --disable-static --with-pic --disable-docs --disable-multi-os-directory`, `ffi.h` in `<prefix>/include`; no unversioned `libffi.so` or `libffi.dylib` in a bundle |
| PCRE2 | CMake, static (PIC), hidden, `<work>/static` | 8-bit only, Unicode, no JIT, no tools, tests, libz, libbz2, libedit or readline |
| proxy-libintl (macOS) | inside GLib's build (meson subproject), static | `--force-fallback-for=intl -Dproxy-libintl:default_library=static` |
| GLib | meson, shared, staged (`lib/`, `include/`, `bin/` copied) | `-Dtests=false -Dinstalled_tests=false -Dnls=disabled -Dlibmount=disabled -Dselinux=disabled -Dxattr=false -Dman-pages=disabled -Ddocumentation=false -Ddtrace=disabled -Dsystemtap=disabled -Dsysprof=disabled -Dintrospection=disabled -Dlibelf=disabled -Dglib_debug=disabled -Dgio_module_dir=/dev/null/gio-modules -Dsysconfdir=/etc -Dlocalstatedir=/var` |
| FriBidi | meson, shared | `-Ddocs=false -Dbin=false -Dtests=false` |
| HarfBuzz | meson, shared | FreeType on; GLib, GObject, cairo, ICU, graphite2, subset, utilities and the rest off; macOS `-Dcoretext=enabled` |
| Pango | meson, shared | `-Dcairo=enabled -Dlibthai=disabled -Dxft=disabled -Dintrospection=disabled -Dsysconfdir=/etc`, no docs, tests or examples; Linux fontconfig and FreeType (with `libpangoft2`); macOS CoreText, no fontconfig, FreeType or `libpangoft2` |
| libjpeg-turbo | CMake, static (PIC), hidden, `<work>/static` | `ENABLE_SHARED=OFF WITH_TURBOJPEG=OFF WITH_TOOLS=OFF WITH_TESTS=OFF`; SIMD on (`REQUIRE_SIMD`) on Linux x86_64 (NASM), Linux aarch64 and macOS arm64 (NEON), off on macOS x86_64 |
| Poppler | CMake, shared, C++23 | glib wrapper and cairo output only: `ENABLE_GLIB=ON ENABLE_CPP=OFF ENABLE_QT5=OFF ENABLE_QT6=OFF ENABLE_UTILS=OFF ENABLE_BOOST=OFF ENABLE_LIBOPENJPEG=OFF ENABLE_LCMS=OFF ENABLE_LIBTIFF=OFF ENABLE_LIBCURL=OFF ENABLE_NSS3=OFF ENABLE_GPGME=OFF ENABLE_BROTLI=OFF ENABLE_HARFBUZZ=OFF ENABLE_LIBJPEG=ON`, no tests, introspection or gtk-doc; Linux and macOS `FONT_CONFIGURATION=fontconfig POPPLER_DATADIR=/usr/share/poppler CMAKE_SKIP_RPATH=ON` with the rpath as a linker flag; Windows `FONT_CONFIGURATION=win32`, relocatable |
| OpenSSL (Linux, macOS) | `Configure`, static `libcrypto.a`, staged in `<work>/stage/openssl` | `linux-x86_64`, `linux-aarch64` (`-fPIC`; the Linux hosts without a CI job: `linux-armv4` on armv6/armv7, `linux-x86`, `linux-ppc64le`, `linux64-riscv64`, `linux64-s390x`, `linux64-loongarch64`, else `linux-generic64` or `linux-generic32`), `darwin64-<arch>-cc`; `no-shared no-module no-engine no-dso no-docs no-tests no-apps no-ssl3 no-comp no-autoload-config --openssldir=/dev/null/openssl`: no configuration file is read and no module loaded; only `make build_libs` |
| libssh2 | CMake, shared, with the patches | `CRYPTO_BACKEND=OpenSSL` (Linux and macOS the static libcrypto above, Windows MSYS2's `libcrypto.dll.a`), `ENABLE_ZLIB_COMPRESSION=ON HIDE_SYMBOLS=ON`, no examples or tests; its `.pc` requires nothing |
| libgit2 | CMake, shared, with the patches | `USE_SSH=libssh2 USE_SHA1=CollisionDetection USE_SHA256=Builtin USE_HTTP_PARSER=builtin REGEX_BACKEND=pcre2 USE_BUNDLED_ZLIB=OFF USE_NTLMCLIENT=OFF USE_GSSAPI=OFF USE_THREADS=ON`, no tests, CLI, examples or fuzzers; Linux `USE_HTTPS=OpenSSL-Dynamic`, macOS `USE_HTTPS=SecureTransport USE_ICONV=ON` (the SDK's iconv, Security and CoreFoundation), Windows `USE_HTTPS=WinHTTP`; `build.sh` stops unless the summary shows these backends |
| SDL2, SDL3 | CMake, shared | `SDL_SHARED=ON SDL_STATIC=OFF SDL_OFFSCREEN=ON SDL_RPATH=OFF`, no tests; Linux every backend `*_SHARED` (X11, Wayland, PulseAudio, PipeWire, ALSA; D-Bus, IBus, udev), no libdecor, JACK, sndio, KMSDRM, libusb, libsamplerate (SDL2), liburing or tray (SDL3); macOS the defaults (Cocoa, OpenGL, Metal) but `SDL_OPENGLES=OFF` (EGL through ANGLE, which nobody ships; with it the offscreen driver claims OpenGL, which macOS SDL adds to every window, and windows fail), with the SDK's frameworks in `CMAKE_FRAMEWORK_PATH` (GameController, CoreHaptics, CoreMedia) |
| bzip2 | its Makefile, static (PIC), hidden, `<work>/static` | `make libbz2.a` only |
| xz, zstd | CMake, static (PIC), hidden, `<work>/static` | liblzma only (no tools, NLS or docs); libzstd only (no programs, tests or legacy formats; multithreaded) |
| libarchive | CMake, shared | zlib, bzip2, liblzma and zstd static inside, iconv (the C library's; macOS the SDK's libiconv) and the C library's regex; no OpenSSL, mbed TLS, Nettle, libb2, lz4, LZO, XML (libxml2, expat), ACL, xattr or tools |

`-Dlzo=disabled` and `-Dsymbol-lookup=disabled` keep LZO (GPL-2) and libbfd (GPL-3) out. PNG gives the PNG functions and the SVG surface, zlib the PDF, PostScript and script surfaces. COLRv1 and OT-SVG colour glyphs are on natively (FreeType ≥ 2.13 with its default modules). Poppler without libcurl, NSS, GPGME, lcms2, OpenJPEG, libtiff and brotli has no network, signature, colour-management, JPEG 2000 or TIFF code: a JPEG 2000 image of a PDF is not drawn. `POPPLER_DATADIR=/usr/share/poppler` is where a distribution's poppler-data lives; the stack ships none (the CJK and cyrillic CMaps of PDFs that do not embed their fonts come from there when it is installed).

`PHARO_CAIRO_STACK_<NAME>_ARGS` (NAME in ZLIB LIBPNG FREETYPE EXPAT FONTCONFIG PIXMAN CAIRO LIBFFI PCRE2 PROXY_LIBINTL GLIB FRIBIDI HARFBUZZ PANGO LIBJPEG_TURBO POPPLER OPENSSL LIBSSH2 LIBGIT2 SDL2 SDL3 BZIP2 XZ ZSTD LIBARCHIVE) adds meson, CMake or configure arguments to one library, for example `PHARO_CAIRO_STACK_PIXMAN_ARGS=-Da64-neon=disabled`. It is recorded in the manifest and in `CAIRO-STACK.txt`.

**Windows (`build.sh --platform mingw`).** `fetch-msys2.sh` unpacks the packages of the features (`--features`, default both), with their `lib/pkgconfig/*.pc` rewritten to the prefix, glib2's `lib/glib-2.0/include/glibconfig.h` and `bin/glib-mkenums-script.py`. With Poppler, `build.sh` then checks its tools, checks and extracts `poppler-26.11.0.tar.xz` and builds it with CMake and Ninja against the prefix (paths in `cygpath -m` form for the native programs), and copies `libpoppler-<N>.dll` and `libpoppler-glib-<M>.dll` (their names taken from the build) into `<prefix>/bin`, listed as `built` in `dlls.txt`. The compiler is the environment's clang: ucrt64 links libstdc++ and libgcc_s_seh, clangarm64 libc++ (the runtime DLLs of the core). With `git` it does the same for libssh2 (`libssh2-1.dll`, against MSYS2's `libcrypto-4-*.dll` and `zlib1.dll`) and libgit2 (`libgit2.dll`, WinHTTP, against that libssh2, MSYS2's PCRE2 and `zlib1.dll`), with their patches; it stops if either DLL imports a compiler runtime (`libgcc_s*`, `libwinpthread*`, `libc++*`, `libunwind*`), or if `libgit2.dll` does not import `WINHTTP.dll` and `libssh2-1.dll`. In `dlls.txt` their package is `libssh2-1.11.1` and `libgit2-1.9.7`, their features `git`.

### The prefix

```
<prefix>/include/                 cairo/, freetype2/, fontconfig/, pixman-1/, libpng16/, glib-2.0/, pango-1.0/, harfbuzz/, fribidi/, poppler/, git2/, SDL2/, SDL3/, png.h, zlib.h, expat.h, ffi.h, git2.h, libssh2.h, archive.h ...
<prefix>/lib/                     the libraries, their symlinks, pkgconfig/ (Windows: bin/*.dll and lib/*.dll.a)
<prefix>/bin/                     GLib's tools (glib-mkenums builds Poppler), sdl2-config; never bundled
<prefix>/share/pharo-cairo-stack/
    manifest.txt                  see below
    CAIRO-STACK.txt               the index for the bundle: versions, URLs, SHA256, signers, options, toolchain, features, patches
    licenses/<name>/<files>       the licence files of pins.txt, as in the archive
    meson-summaries/<name>.txt    what meson configured (FreeType, fontconfig, pixman, cairo, GLib, FriBidi, HarfBuzz, Pango)
    cmake-summaries/<name>.txt    what CMake configured: poppler, libssh2, libgit2, SDL2, SDL3, and libarchive (from its config.h)
    dlls.txt                      Windows: "<dll> <kind> <package> <sha256> <features>" of the closure, and the built Poppler DLLs
    msys2/<package>.PKGINFO       Windows: the packages' metadata
<prefix>/.pharo-cairo-stack       marks a stack prefix: build.sh empties only such a directory
```

The include directories of the plugin and of anything else that includes `cairo-ft.h` are `<prefix>/include`, `<prefix>/include/cairo` and `<prefix>/include/freetype2` (on Linux and Windows `cairo-ft.h` includes `<fontconfig/fontconfig.h>`). The headers of the private static copies are not in `<prefix>/include` on Linux and macOS (on Windows MSYS2's package headers are, which is harmless for those includes).

In `dlls.txt` the `kind` is `root`, `lib` or `runtime` (an MSYS2 package's DLL) or `built` (a DLL that `build.sh` compiled: Poppler's, whose `package` is the source pin `poppler`, and `libssh2-1.dll` and `libgit2.dll`, whose `package` is `libssh2-1.11.1` and `libgit2-1.9.7`), and `features` is the comma list of the `msys2-dll` line (`core`, `pango`, `poppler`, `sdl2`, `sdl3`, `git`; `poppler` or `git` for the built ones). The bundle's `CAIRO-STACK.txt` repeats them as 6-field `dll <dll> <kind> <package> <sha256> <features>` lines.

**The manifest** has one `key value...` per line (`#` lines are comments):

| Key | Value |
|---|---|
| `format` | `2` (`1` before the features; `cmake/cairoStack.cmake` refuses it) |
| `pins-sha256` | the SHA256 of the `pins.txt` the stack was made from |
| `platform` | `linux`, `darwin` or `mingw` |
| `arch` | `x86_64` or `aarch64` (Linux), `x86_64` or `arm64` (macOS, Windows) |
| `deployment-target` | macOS: `MACOSX_DEPLOYMENT_TARGET`; `-` elsewhere |
| `script` | `build.sh <n>` or `fetch-msys2.sh <n>` (3 today) |
| `only` | `freetype` for `--only freetype`, `-` otherwise (build.sh) |
| `features` | the features of the stack, in the order `pango poppler ffi git sdl2 sdl3 archive`, or `-` |
| `msys2-env`, `cairo-version`, `msys2-package <name> <version> <sha256>` | Windows |
| `built-by` | Windows with Poppler or git: `build.sh <n>`, which built Poppler, libssh2 and libgit2 on top of `fetch-msys2.sh`'s prefix (with their `lib` lines) |
| `args <NAME> <value>` | each non-empty `PHARO_CAIRO_STACK_<NAME>_ARGS` |
| `tool <name> <version>` | the toolchain: cc, c++, meson, ninja, pkg-config, cmake, python3, gperf, nasm (Linux x86_64 with Poppler), perl (with OpenSSL), git (with a patch), gcc-install-dir (Linux with a feature: the directory and `g++-13 --version`), glibc (Linux), Xcode and SDK (macOS) |
| `lib <name> <version> <sha256>` | each library built |
| `patch <name> <file> <sha256>` | each patch applied, for this platform, in the order of `pins.txt` |

`cmake/cairoStack.cmake` refuses a `PHARO_CAIRO_STACK_DIR` whose `format`, `pins-sha256`, `platform`, `arch` or `deployment-target` differ from the build's, whose `features` lack a requested one, or whose `patch` lines are not those of `pins.txt` for its platform and libraries: a stale stack from a cache cannot slip in. The `tool` lines are informational.

## What the bundles contain

cairo and FreeType are loaded by the image, and with the features GLib, GObject, Pango, PangoCairo and poppler-glib ([docs/PangoPoppler.md](PangoPoppler.md) has the image's side), libgit2 and SDL2 (the names in bold); SDL3 and libarchive are shipped for packages that bind them, and libffi is linked by the VM; everything else is a private dependency of those.

| Library | Linux (zip `lib/`) | macOS (`Contents/MacOS/Plugins`) | Windows (next to the exe) | Feature |
|---|---|---|---|---|
| cairo | `libcairo.so.2.11806.6`, symlinks `libcairo.so.2`, `libcairo.so` | `libcairo.2.dylib`, symlink `libcairo.dylib` | `libcairo-2.dll` | |
| FreeType | `libfreetype.so.6.20.7`, symlinks `.so.6`, `.so` | `libfreetype.6.dylib`, symlink `libfreetype.dylib` | `libfreetype-6.dll` | |
| pixman | `libpixman-1.so.0.46.4`, symlinks | `libpixman-1.0.dylib`, symlink | `libpixman-1-0.dll` | |
| libpng | `libpng16.so.16.59.0`, symlinks | `libpng16.16.59.0.dylib`, symlinks `libpng16.16.dylib`, `libpng16.dylib` | `libpng16-16.dll` | |
| fontconfig | `libfontconfig.so.1.17.0`, symlinks | `libfontconfig.1.dylib` (Poppler's) | `libfontconfig-1.dll` | macOS: poppler |
| zlib, expat | static inside their users | static | `zlib1.dll`, `libexpat-1.dll`; with Pango or Poppler also `libz-1.dll` (GIO's, from the same zlib package) | |
| GLib, GObject | `libglib-2.0.so.0.9000.1`, **`.so.0`**, `.so`; the same for `libgobject-2.0` | **`libglib-2.0.0.dylib`**, **`libgobject-2.0.0.dylib`**, symlinks | **`libglib-2.0-0.dll`**, **`libgobject-2.0-0.dll`** | pango or poppler (Windows: libglib is core) |
| GIO, GModule | `libgio-2.0.so.0(.9000.1)`, `libgmodule-2.0.so.0(.9000.1)` | `libgio-2.0.0.dylib`, `libgmodule-2.0.0.dylib` | `libgio-2.0-0.dll`, `libgmodule-2.0-0.dll` | pango or poppler |
| FriBidi | `libfribidi.so.0(.4.0)` | `libfribidi.0.dylib` | `libfribidi-0.dll` | pango |
| HarfBuzz | `libharfbuzz.so.0(.61520.0)` | `libharfbuzz.0.dylib` | `libharfbuzz-0.dll` | pango (Windows: core) |
| Pango, PangoCairo | `libpango-1.0.so.0.5800.2`, **`.so.0`**, `.so`; the same for `libpangocairo-1.0`; `libpangoft2-1.0.so.0(.5800.2)` | **`libpango-1.0.0.dylib`**, **`libpangocairo-1.0.0.dylib`**, symlinks | **`libpango-1.0-0.dll`**, **`libpangocairo-1.0-0.dll`**, `libpangoft2-1.0-0.dll`, `libpangowin32-1.0-0.dll` | pango |
| libthai, libdatrie | — | — | `libthai-0.dll`, `libdatrie-1.dll` | pango |
| Poppler | `libpoppler.so.166(.0.0)`; `libpoppler-glib.so.8.31.0`, **`.so.8`**, `.so` | `libpoppler.166.dylib`; **`libpoppler-glib.8.dylib`**, symlinks | `libpoppler-166.dll`, **`libpoppler-glib-8.dll`** | poppler |
| PCRE2, libjpeg-turbo | static inside libglib and libgit2, libpoppler | the same (and proxy-libintl inside libglib) | `libpcre2-8-0.dll` (core), `libjpeg-8.dll` (poppler) | |
| libffi | `libffi.so.8.5.2`, `libffi.so.8`: the VM core and libgobject NEED it | `libffi.8.dylib`: the VM core and libgobject load it | `libffi-8.dll` | ffi (Linux and macOS: also pango, poppler) |
| libgit2 | `libgit2.so.1.9.7`, symlinks **`libgit2.so.1.9`**, `libgit2.so` | `libgit2.1.9.7.dylib`, symlinks `libgit2.1.9.dylib` (its install name), **`libgit2-1.9.1.9.0.dylib`** (Pharo 14, 15) and **`libgit2.dylib`** (Pharo 12, 13) | **`libgit2.dll`** | git |
| libssh2 | `libssh2.so.1.0.1`, symlinks `.so.1`, `.so`; OpenSSL's libcrypto inside | `libssh2.1.0.1.dylib`, symlinks `libssh2.1.dylib`, `libssh2.dylib`; the same | `libssh2-1.dll`, `libcrypto-4-x64.dll` or `libcrypto-4-arm64.dll` | git |
| SDL2 | `libSDL2-2.0.so.0.3200.10`, symlinks **`libSDL2-2.0.so.0`**, `libSDL2.so` | `libSDL2-2.0.0.dylib`, symlinks `libSDL2-2.0.dylib`, **`libSDL2.dylib`** | **`SDL2.dll`** (sdl2-compat) and the `SDL3.dll` it loads | sdl2 |
| SDL3 | `libSDL3.so.0.4.20`, symlinks `.so.0`, `.so` | `libSDL3.0.dylib`, symlink `libSDL3.dylib` | `SDL3.dll` | sdl3 |
| libarchive | `libarchive.so.13.8.11`, symlinks `.so.13`, `.so`; zlib, bzip2, xz and zstd inside | `libarchive.13.dylib`, symlink `libarchive.dylib`; the same | — | archive |
| Windows only | | | `libintl-8.dll`, `libiconv-2.dll`, `libgraphite2.dll`, `libbrotlidec.dll`, `libbrotlicommon.dll`, `libbz2-1.dll`, and the C/C++ runtime | |
| notices | `LICENSE.<name>`, `THIRD-PARTY-NOTICES.cairo-stack.txt`, `CAIRO-STACK.txt` | the same, in `Contents/Resources`; with Poppler also `Contents/Resources/fontconfig/fonts.conf` | the same | |

The bundle's `CAIRO-STACK.txt` names its features after its first paragraph (`Bundled features: cairo freetype pango poppler ffi git sdl2 sdl3 archive`), keeps only the pins and DLLs of those, and lists the patches applied (its "Patches" section, which `check.sh` compares with `pins.txt`). Not bundled: libgthread, libgirepository, libcairo-script-interpreter, the unversioned `libffi.so` and `libSDL2-2.0.so` (development names), `bin/`, `libexec/`, `share/` and the static archives. On Windows a DLL is bundled when its `msys2-dll` features are `core` or name an enabled feature; `libffi-8.dll` is a core DLL, so the Windows VM's FFI has it whatever the features.

Gone from the zips with the files.pharo.org downloads: on Linux `libgit2.so.1.4*` and `.1.0*`, `libssh2.so.1.9.0`, OpenSSL 1.0.2q and 1.1.1k (`libssl.so*`, `libcrypto.so*`), the zlib 1.2.11 `libz.so.1` of aarch64, SDL2 2.0.7 (aarch64) and 2.24.1, and the unversioned `libffi.so` (soname 7) of the pharo-project fork; on macOS `libssl.3.dylib`, `libcrypto.3.dylib`, `libgit2-1.9.1.9.dylib`, `libgit2-1.9.dylib`, `libarchive.13.8.9.dylib` and (x86_64) `libffi.dylib`; on Windows `libgit2-1.9.dll`, `libhttp_parser-2.dll` and the DLLs that the build machine's MSYS2 happened to have. No library file in a bundle comes from anything but the stack: `check.sh --bundle` fails on a leftover (and the configure warns about the leftovers of an earlier configure of the tree).

Symlinks stay symlinks (`file(COPY)`, `cp -P`): a copied `libfreetype.dylib` would be a second FreeType for dyld.

Without a feature, nothing loads HarfBuzz, GLib or bz2 on Linux and macOS, so they are not shipped there, nor a shared expat (fontconfig links it statically), and on macOS no fontconfig: `check.sh` forbids `libharfbuzz*` in a bundle without Pango, `libglib*`, `libgobject*`, `libgio*` and `libgmodule*` in one with neither feature, and on macOS `libfontconfig*` in one without Poppler; the configure warns about such leftovers of an earlier configure of the tree. HarfBuzz is shipped as Pango's shaper (FreeType is still built without it). On Windows the closure is MSYS2's (FreeType is built with HarfBuzz, brotli and bzip2, and HarfBuzz with GLib), so it is kept whatever the features; `liblzo2-2.dll`, `libcairo-script-interpreter-2.dll` and `libcairo-gobject-2.dll` are in cairo's package but are not imported by `libcairo-2.dll`, and are not shipped.

### One FreeType

cairo and the image must share one FreeType instance: the image hands cairo `FT_Face`s.

- Linux: libcairo, libfontconfig, libharfbuzz, libpangoft2, libpoppler and libpoppler-glib `NEED libfreetype.so.6`, the image opens `libfreetype.so.6`, and glibc reuses an object already loaded under the same soname. No `FT_*` symbol is defined outside libfreetype. `DT_RPATH $ORIGIN` makes libcairo find the bundle's FreeType first even when it is loaded first. A VM started without its launcher, with a system FreeType 2.11 or 2.12 loaded first, would give cairo the wrong `FT_ColorStop` ABI (colour fonts misread).
- macOS: `libfreetype.dylib` (the image's name) is a symlink to `libfreetype.6.dylib` (cairo's `@rpath` name), so dyld sees one image.
- Windows: the image and cairo both name `libfreetype-6.dll`, and Windows reuses a loaded module by name.

### One GLib, one HarfBuzz, one cairo

The same holds for the libraries of the features: the bundled Pango and Poppler must bind the bundled GLib, GObject and HarfBuzz, and draw on Athens' libcairo. On Linux libpango needs `libharfbuzz.so.0`, libpangocairo and libpoppler-glib `libcairo.so.2`, and only libglib, libgobject, libgio and libgmodule define `g_*`; on macOS they load `@rpath/<name>`; on Windows the DLL names. **One GLib per process** is a known issue: see [Known accepted issues](#known-accepted-issues).

## libgit2, SDL, libarchive and libffi

These libraries used to come from files.pharo.org as prebuilt zips that nothing checked (`cmake/import*.cmake`), or from builds of unpinned git tags, and on Windows from the DLLs of the build machine's MSYS2. Linux shipped libgit2 1.4.4 (CVE-2024-24577, CVE-2026-5917), OpenSSL 1.1.1k (end of life) and 1.0.2q, macOS a libgit2 that needed a `libz.1.dylib` the app did not have, and no platform verified the certificates of Iceberg's https remotes (see [Patches](#patches), P1). They are now features of the stack, pinned and checked like cairo, and each bundle has one copy of each.

### The names the images load

| | Linux | macOS | Windows |
|---|---|---|---|
| libgit2, Pharo 12 | none: Pharo 12 asks for `libgit2.so.1.8` and older names (`.1.7` ... `.1.4.4`, `.1.4`), which the zip no longer has; a distribution's libgit2 1.5 to 1.8 is found if one is installed (see [Pharo 12 and Iceberg](#pharo-12-and-iceberg)) | `libgit2.dylib` → 1.9.7 (crashes: see [Pharo 12 and Iceberg](#pharo-12-and-iceberg)) | `libgit2.dll` → 1.9.7 (crashes: the same) |
| libgit2, Pharo 13 | `libgit2.so.1.9` | `libgit2.dylib` (new: Pharo 13 had no Iceberg on macOS) | `libgit2.dll` |
| libgit2, Pharo 14, 15 | `libgit2.so.1.9` | `libgit2-1.9.1.9.0.dylib` (it did not load before: its `libz.1.dylib` was missing) | `libgit2.dll` |
| SDL2 (OSWindow), Pharo 12 to 15 | `libSDL2-2.0.so.0` | `libSDL2.dylib` | `SDL2.dll` |
| SDL3, libarchive | no image binds them; they are shipped for packages that do | | |
| libssh2 | libgit2's NEEDED `libssh2.so.1`; `LGitLibrary>>libssh2_version` resolves through the libgit2 module | `@rpath/libssh2.1.dylib` | `libssh2-1.dll` (`GetProcAddress` on libgit2's module does not reach it) |

The library finder of the image tries each name in the VM's directory before the system's, so the bundled copy wins over a distribution's libgit2 1.9 or SDL2. On Linux the zip's libraries and the VM's ELF files have `$ORIGIN` as their RPATH; the launcher no longer puts the VM's `lib/` into `LD_LIBRARY_PATH`, so programs started from the image (OSProcess, `LibC system:`) see the system's libraries, not the bundle's.

### TLS and SSH

| | Linux | macOS | Windows |
|---|---|---|---|
| libgit2's HTTPS | OpenSSL-Dynamic: the system's `libssl.so.3` (else `libssl.so.4`), loaded with `dlopen` at the first https use, with its CA store and crypto policy; no 1.1 or 1.0 name (patch P2) | SecureTransport (Security.framework, the keychain), TLS 1.2 only (patch P4) | WinHTTP (the certificates of Windows) |
| libssh2's crypto | OpenSSL 3.5.9 (LTS), its libcrypto static and hidden inside `libssh2.so.1` | the same, inside `libssh2.1.dylib` | MSYS2's OpenSSL 4.1.0, `libcrypto-4-x64.dll` / `libcrypto-4-arm64.dll` |
| SqueakSSL (Zinc) | unchanged: the system's `libssl.so.3` and `libcrypto.so.3` | unchanged: Security.framework | unchanged: SChannel |

- **Linux needs the system's `libssl.so.3` and `ca-certificates` for https** (Iceberg's, as for Zinc's SqueakSSL). Without them libgit2 still loads, and file:// and ssh remotes work: libssh2 needs only glibc, and an https remote fails with "could not load ssl libraries". The process then holds one exported libcrypto, the system's: libssh2's copy is local and does not interpose. CI checks this in an `ubuntu:24.04` container without libssl.
- **Certificates are verified on every platform** (patch P1). An https clone through a TLS-intercepting proxy works only when the proxy's CA is in the system's store (Linux: the distribution's CA bundle, or `SSL_CERT_FILE`; macOS: the keychain; Windows: the certificate store). An image whose certificate callback must accept any certificate answers `0` from it.
- **SSH host keys** (patch P3): when `~/.ssh/known_hosts` already has a key of another value for the host (for example GitHub's RSA key from before 2023), the clone fails with "host key for <host> does not match known_hosts", as OpenSSH's "host key changed" does; `ssh-keygen -R <host>` removes the old entry. A host without an entry is accepted on first contact, as before; asking the user is the image's job (none of Pharo 12 to 15 does it). For a port other than 22 only the `[host]:port` entry counts, as in OpenSSH: a different key under the plain host name (the port 22 server of the same machine, say git on port 2222) is a first contact, not a mismatch.

### Patches

`build.sh` applies the `patch` lines of `pins.txt` to the extracted archive before configuring it: it checks the patch's SHA256, applies it with `git apply -p1 --whitespace=nowarn` inside the source tree, then requires `git apply -R --check` to succeed, and for a local patch greps the "Modified for the Pharo VM" line of every file it touches (the GPL-2.0's notice of modified files). The manifest and `CAIRO-STACK.txt` list them, and the bundles carry them in the sources tar ([Licences and sources](#licences-and-sources)).

libgit2 1.9.7 (`cmake/cairo-stack/patches/libgit2/`):

| | Platforms | What |
|---|---|---|
| P1 `0001-certificate-check-positive-is-passthrough` | all | A positive return of the certificate-check callback means `GIT_PASSTHROUGH` over HTTPS, as `include/git2/cert.h` documents, in `httpclient.c` and `winhttp.c`. libgit2 took it as "accept", and every Pharo 12 to 15 image returns `1` from `newCertificateCheckCallback`: expired, self-signed, wrong-host and untrusted certificates all reached HTTP. Now libgit2's own verification decides. |
| P2 `0002-openssl-dynamic-libssl3` | linux | OpenSSL-Dynamic tries `libssl.so.3`, then `libssl.so.4`, and nothing else (it tried `libssl.so.1.1`, `.so.1.0.0` and `.so.10` first, end-of-life releases). |
| P3 `0003-ssh-known-hosts-mismatch` | all | `check_against_known_hosts` tells a mismatching known_hosts entry from an absent one; with a callback that returns > 0 (Iceberg's), a mismatch fails with `GIT_ECERTIFICATE`. On a port other than 22 only the `[host]:port` entry counts (libssh2 falls back to the plain host's, OpenSSH does not). An absent entry, a callback that returns `0`, `GIT_PASSTHROUGH` and no callback are unchanged. |
| P4 `0004-securetransport-tls12-minimum` | darwin | SecureTransport's minimum protocol is TLS 1.2 (it allowed 1.0 and 1.1); SecureTransport has no TLS 1.3. |
| P5 `0005-msys2-git2-rc` | mingw | The `git2.rc` hunk of MSYS2's `0001-libgit2-1.4.2-rc-filename.patch`, which its PKGBUILD applies in every environment (windres needs the stringified file name). |

libssh2 1.11.1 (`cmake/cairo-stack/patches/libssh2/`, all platforms): libssh2 has had no release since 1.11.1 (October 2024), so the 2026 security fixes are patches: Debian's backports to 1.11.1 (DSA-6365-1, `1.11.1-1+deb13u2`), whose bytes are Debian's, or the upstream commits where they apply as they are. `0001-unconst-backport` is the prerequisite of the others; then CVE-2025-15661, CVE-2026-7598, CVE-2026-55199 (pre-authentication, reachable from any server), CVE-2026-55200, CVE-2026-66032, CVE-2026-66033, CVE-2026-66034, CVE-2026-66035, CVE-2026-58050, CVE-2026-58051, and GHSA-949f-w9qj-9q6h (the ETM `packet_length`, a hand backport of upstream commit 70864b4, without a CVE). The file name of each patch names its CVE or GHSA, which `check-latest.sh` then reports as `patched` instead of a warning. When upstream releases 1.11.2 or later, the patches it contains are dropped.

### Pharo 12 and Iceberg

**Pharo 12 with Iceberg crashes on this VM wherever it finds libgit2 1.9.7.** Pharo 12's bindings have the struct layouts of libgit2 1.4 to 1.8: its newest remote callbacks (`LGitRemoteCallbacksV120`, 120 bytes) lack the `update_refs` field of 1.9 (128 bytes), so its clone, fetch and push options are 8 bytes shorter than libgit2's. libgit2's `*_options_init` writes 8 bytes past each block the image allocated, and libgit2 reads the fields after the callbacks 8 bytes off. Measured on Linux x86_64 with Pharo 12 build 1599 and 1.9.7 (3 runs each): a file:// clone and an https clone abort in glibc's heap checks, a push jumps to a bad address (SIGSEGV), a fetch silently corrupts the heap, and only a commit works. Pharo 13 to 15 work (the same runs on Pharo 13: all good).

- **Linux:** the zip has no name that Pharo 12 asks for, so Iceberg finds no libgit2 there, unless the system has a libgit2 1.5 to 1.8 (Ubuntu 24.04's `libgit2-1.7`, for example), which it binds with the same mismatch, as it did before this VM.
- **macOS:** `libgit2.dylib` is shipped, the name Pharo 12 and Pharo 13 both load, so that Pharo 13 has Iceberg on macOS (it had none). Pharo 12 binds it and crashes. Before, it found no libgit2.
- **Windows:** `libgit2.dll` is 1.9.7, and Pharo 12 binds it and crashes (it already had mismatched layouts with the earlier 1.9 DLL).

The fix is on the image's side: the 1.9 layouts in Pharo 12's bindings (a backport of the Pharo 13 branch of libgit2-pharo-bindings).

**Images that ran an older libgit2.** An image keeps the layouts its `LGit*` structure classes computed when they were initialized. An image whose LibGit classes were initialized under libgit2 1.4 to 1.8 (the VMMaker image that `cmake/vmmaker.cmake` makes with a VM bundling 1.4, for example) has a 408-byte `LGitCloneOptions` for the 416 bytes that 1.9 writes, and crashes in the same way. Stock Pharo 13 to 15 images have the 1.9 sizes. Such an image recomputes its layouts for the loaded libgit2 with:

```smalltalk
| classes |
classes := FFIStructure allSubclasses select: [ :each | each name beginsWith: 'LGit' ].
2 timesRepeat: [ classes do: [ :each | each compileFields: each fields withAccessors: #never ] ]
```

(twice, so that the nested structures come first), then is saved. `tests/cairo-stack/ci-deps.st` and `ci-net.st` do this first and print the classes that changed (`LibGit2 relayout ...`).

### libffi

The VM's FFI (UnifiedFFI and ThreadedFFI) and GLib's GObject (Pango, Poppler) use one libffi per process:

- **Linux:** the stack's libffi 3.8.2, the shared `libffi.so.8`, which `libPharoVMCore.so` and libgobject NEED. The soname was 7 (the pharo-project fork of libffi 3.3, as an unversioned `libffi.so`): a third-party plugin linked against the zip's old `libffi.so` must be linked again.
- **macOS:** the stack's libffi 3.8.2, `Contents/MacOS/Plugins/libffi.8.dylib` (install name `@rpath/libffi.8.dylib`), for the VM on both architectures and for GLib; not Apple's `/usr/lib/libffi.dylib` (a decision of 2026-11-30: the same libffi release on every platform). x86_64 used the pharo-project fork before (an unversioned `libffi.dylib`, which the app no longer has; no third-party plugin is known to load `@rpath/libffi.dylib`), arm64 Apple's. On arm64 libffi's closures use its trampoline table (pages of `libffi.8.dylib` remapped, no writable and executable memory).
- **Windows:** MSYS2's `libffi-8.dll` 3.8.2: the VM compiles against that package's headers and import library (the runner's `libffi` package is not used).
- Without the stack (`BUILD_BUNDLE=OFF`, FreeBSD, OpenBSD, MSVC, Cygwin): the system's libffi, or the pharo-project fork, downloaded by URL and checked by SHA256.

## fontconfig on Linux

The bundled fontconfig reads the system's configuration, as the desktop does: `/etc/fonts/fonts.conf` and `conf.d`, `/usr/share/fontconfig/conf.avail`, the fonts of `/usr/share/fonts` and `/usr/local/share/fonts`, the user's `~/.config/fontconfig`. These paths are compiled in; nothing of fontconfig's configuration is installed into the prefix or the bundle (`build.sh` installs fontconfig into a staging directory and copies its `lib/` and `include/` only, and checks that nothing was written to `/etc/fonts` or `/var/cache/fontconfig`). The launcher sets no `FONTCONFIG_FILE`, which children of the VM would inherit. Pango (through `libpangoft2`) and Poppler (to substitute the fonts a PDF does not embed, such as the base-14 Helvetica) use the same fontconfig.

- Without `/etc/fonts/fonts.conf` (a minimal container) fontconfig falls back to its built-in configuration; the old bundles always did, and printed `Fontconfig error: Cannot load default config file`. With no fonts at all, toy text uses cairo's built-in "twin" font.
- Caches: fontconfig 2.18 writes cache version 12 into `~/.cache/fontconfig`; it cannot use the system's caches of another version. The first toy-text call of a user scans the fonts once (measured here: 18–20 ms cold, 6–13 ms warm, on a host with few fonts); where the home is read-only the scan repeats at each start.
- A distribution's `conf.d` newer than 2.18.4 may print "unknown element" warnings.
- Security: fontconfig parses the system and user caches and XML configuration (through expat). 2.18.4 fixes the known cache-validation bugs; see [Known issues](#known-accepted-issues).

## fontconfig on macOS

cairo and Pango use CoreText on macOS; only Poppler uses fontconfig, so the macOS stack builds fontconfig (and its static expat) with the `poppler` feature only. Its default font directories are compiled in as macOS's (`/System/Library/Fonts`, `/System/Library/Fonts/Supplemental`, `/Library/Fonts`, `~/Library/Fonts`), and the bundle carries `Contents/Resources/fontconfig/fonts.conf` (`packaging/cairo-stack/fonts.conf`: those directories, the `xdg` cache directory, and Helvetica, Times and Courier for sans-serif, serif and monospace). Since macOS has no `/etc/fonts/fonts.conf`, the image's LibPoppler loads that file once per session before its first document (`FcConfigCreate`, `FcConfigParseAndLoad`, `FcConfigSetCurrent`, located from the resolved `libpoppler-glib` path), unless `FONTCONFIG_FILE` is set; the launcher sets no environment variable. `check.sh` runs its probe with `FONTCONFIG_FILE` pointing to that file, and CI's text step requires no "Fontconfig error" on stderr.

## What check.sh asserts

```sh
sh scripts/cairo-stack/check.sh --prefix <prefix> --platform linux [--glibc-max 2.38] [--glibcxx-max 3.4.32] [--features <list>]
sh scripts/cairo-stack/check.sh --bundle <unzipped VM or build/vm> --platform linux|darwin|mingw [--minos 11.0] [--arch ...] [--tls-ca <dir>]
sh scripts/cairo-stack/check.sh --prefix <prefix> --platform mingw --env ucrt64|clangarm64     # also on Linux, with llvm-objdump
```

It prints `ok …` or `FAIL …` per assertion and exits 1 on any failure. The features it checks come from the manifest's `features` line (prefix) or the `Bundled features:` line (bundle), or from `--features`; the libraries of a feature that is neither checked nor declared must be absent. `--no-probe` skips the probes. `--tls-ca <dir>` names a test CA (`ca.pem`) and a server certificate it signed for `localhost` and `127.0.0.1` (`server.pem`, `server.key`), whose CA the caller put in the system's trust store (CI: the macOS System keychain, Windows' `certutil -addstore Root`): probe-git's positive TLS test uses it, and without it that test runs on Linux only (a CA made on the fly, through `SSL_CERT_FILE`) and prints `tls positive skipped (no --tls-ca)` elsewhere.

- **Linux:** the file names above, the link names are symlinks (`test -L`); every `NEEDED` is a stack soname or glibc's (`libc libm libpthread libdl librt ld-linux*`), plus `libstdc++.so.6` and `libgcc_s.so.1` for libpoppler and libpoppler-glib only, so no X11, `libz`, `libexpat`, LZO, libbfd, or a system GLib or HarfBuzz; a deny-list with its own message (libnss3, libsmime3, libnspr4, libplc4, libcurl, libgpgme, liblcms2, libopenjp2, libtiff, brotli, Qt, a shared libjpeg, zlib, OpenSSL, bzip2, xz, zstd or PCRE2, a libffi but `libffi.so.8` for GObject); `RPATH` exactly `$ORIGIN` and no `RUNPATH`; one FreeType, one GLib, one HarfBuzz and one cairo (who needs and who defines `FT_*`, `g_*`, `hb_*`, `cairo_*`); **no symbol of a private static copy** (`pcre2_*`, `jpeg_*`, `jinit_*`, `jcopy_*`, zlib's, `XML_*`, and those of the features below) defined or undefined in any library's dynamic symbol table, and `ffi_*` only in `libffi.so.8`; **the highest `GLIBC_` symbol version** (printed as `glibc-max <x.y>`, asserted with `--glibc-max`; 2.38 today) and the highest `GLIBCXX_` (`glibcxx-max`, at most `--glibcxx-max`, 3.4.32 by default with Poppler; 3.4.31 today); no build path in `.rodata` or `.data.rel.ro` but four known, unused ones of GLib, GIO and Pango (`<prefix>/share/locale`, `<prefix>/lib`, `<prefix>/libexec/gio-launch-desktop`, `<prefix>/lib/pango`), and libgio's module directory is `/dev/null/gio-modules`; every library exports the functions of its `cmake/emscripten/ffi/symbols/<name>.txt` (cairo also the names of `extra_cairo_symbols` in `check.sh`); on a prefix, no `etc/`, `var/` or `share/fontconfig`, no `pcre2.h`, `jpeglib.h` or their static archives, the licences, the meson summaries (FreeType, Fontconfig, PNG, PDF, SVG, PostScript on; Xlib, XCB, Quartz, DWrite off; LZO and symbol-lookup off; FreeType's zlib `system`; GLib without libmount, SELinux and sysprof; HarfBuzz without GLib, ICU, graphite and subset; Pango with fontconfig and FreeType, without libthai), Poppler's CMake summary (no NSS, GPGME, curl, OpenJPEG, lcms2, libtiff or brotli; glib wrapper, cairo output and libjpeg on; fontconfig), the manifest of the current pins (`format 2`, its features, a `tool gcc-install-dir .../13` line with Poppler); on a bundle, no dropped library and the notices (with Poppler: `LICENSE.poppler`, and a notice with "GNU General Public License", "version 3" and "three years").
- **The probes** (Linux, macOS): `probe.c` is compiled and loads libcairo with `dlopen` by absolute path; `cairo_version_string()` must be the pin, and toy text (`sans-serif`, "Ag") must draw ink with the system's configuration without any fontconfig message on stderr, and (Linux) fall back to twin with an empty configuration. It prints the family and the time of the first `cairo_show_text`, cold and warm. With a feature, `probe-text.c` loads the bundled libraries by absolute path too and prints `pango <version> font-map <type> family <family> ink <n>` (a layout of "Ag שלום" drawn), `poppler <version> pages 2 size 300x200 text "<...>" ink <n> jpeg <r,g,b>` (a 2-page PDF that cairo writes, opened from bytes: its text, its ink, and the colour of a JPEG image decoded by Poppler's DCT decoder), `base14 text "<...>" ink <n>` (a hand-written PDF with a non-embedded Helvetica, substituted through fontconfig) and `instances ok` (one libglib, libgobject, libcairo, libfreetype, libharfbuzz, libpango, libfontconfig in the process, each from the stack).
- **macOS:** the names and symlinks, install names `@rpath/<name>`, dependencies `@rpath/<stack>`, `/usr/lib/` and `/System/` only, no system zlib, no `/usr/local` or `/opt/homebrew`; `LC_RPATH @loader_path`; `minos` ≤ `--minos`; one architecture (`lipo`); `codesign -v`; no `FT_*` outside libfreetype and no symbol of a private static copy (`nm -gU`); libpangocairo and libpoppler-glib load cairo as `@rpath/libcairo.2.dylib`; Pango imports `hb_coretext_font_create`, and there is no `libpangoft2`; with Poppler, fontconfig has the macOS font directories compiled in and `fonts.conf` is in the bundle; the exports, `cairo_quartz_surface_create` included; on an app, every `@executable_path`, `@loader_path` and `@rpath` dependency of every Mach-O file of `Contents/MacOS` (the stack's or not) is a file of the app, and every other one is in `/usr/lib` or `/System`, so that dyld can load them all.
- **The features `ffi`, `git`, `sdl2`, `sdl3`, `archive`** (on every platform, unless said):
  - the names of [What the bundles contain](#what-the-bundles-contain) and only those for each library (`libgit2*`, `libssh2*`, `libSDL2*`, `libSDL3*`, `libarchive*`, `libffi*`), and on macOS `libgit2-1.9.1.9.0.dylib` and `libgit2.dylib` resolving to the same file as `libgit2.1.9.7.dylib`; no shared zlib or OpenSSL, no http-parser;
  - Linux: libssh2, SDL2, SDL3, libarchive and libffi NEED glibc only, libgit2 glibc and `libssh2.so.1`, and of the stack's libraries only GLib's NEED `libffi.so.8` (no other libffi); libssh2 has `DF_1_NODELETE`; libgit2 NEEDs no libssl or libcrypto and names `libssl.so.3` (and `.so.4`) in its `.rodata`, no end-of-life libssl; no library defines or imports a symbol of a private copy (`BZ2_`, `lzma_`, `ZSTD_`, `SSL_`, `EVP_`, `OPENSSL_`, `CRYPTO_`, `BN_` besides the earlier ones), and no `ffi_*` outside libffi (zstd is built with `ZSTD_TRACE=0`, so libarchive has no weak `ZSTD_trace_*` references either); `.rodata` paths: libssh2 may hold OpenSSL's unused module and engine directories (the build's `<work>/stage/openssl/lib/ossl-modules` and `engines-3`; OpenSSL is built without modules, engines or `dlopen`); on a bundle, SqueakSSL still NEEDs the system's `libssl.so.3` and `libcrypto.so.3` with `OPENSSL_` versions ≤ 3.0.0, and every other ELF of the VM has `$ORIGIN` or nothing as its RPATH or RUNPATH;
  - macOS: `nm -gU` of libssh2 lists only `_libssh2_*`, libgit2 imports `_SSLCreateContext` (SecureTransport), the VM core and libgobject link `@rpath/libffi.8.dylib` and no library links `/usr/lib/libffi.dylib`, and no `libz.*` or `libbz2*` is in the app;
  - Windows: `libgit2.dll` and `libssh2-1.dll` are the built ones (SHA256 of `dlls.txt`), import no compiler runtime, and import the zlib DLL that `libpng16-16.dll` imports (`zlib1.dll`); `SDL2.dll` (sdl2-compat) exports the functions of `sdl2.txt`;
  - the summaries: libgit2's backends (HTTPS OpenSSL-Dynamic, SecureTransport or WinHTTP; SSH libssh2; PCRE2; SHA1 CollisionDetection), SDL's backends on Linux (X11, Wayland, PulseAudio, PipeWire, ALSA, D-Bus, IBus, udev on; libdecor off; SDL3's tray off, and its library names no AppIndicator library) and on macOS Cocoa and offscreen (both SDLs link GameController and CoreHaptics), libarchive's codecs (zlib, bzip2, lzma, zstd yes; OpenSSL, XML, ACL, xattr, lz4 no); the manifest's `patch` lines; the exports of `git2.txt` and `sdl2.txt`;
  - on a bundle, the licences of the bundled features (with `git`: `LICENSE.libgit2`, `LICENSE.libssh2` and `LICENSE.openssl`, not empty), and the "Patches" section of `CAIRO-STACK.txt` equal to `pins.txt`'s lines for the platform;
  - the probes (compiled and run with the bundled libraries, by absolute path): `probe-git.c` prints the versions and backends, makes a commit and a file:// clone, and checks TLS against a local `openssl s_server` (`tls verify ok`: an untrusted certificate fails with a certificate error, the callback answering `1` as Iceberg's does; `tls positive ok`: a trusted one gets past TLS, for `localhost` and `127.0.0.1`), and SSH host keys against a temporary local sshd (`ssh clone ok`, `ssh known_hosts mismatch refused`; `ssh skipped` without sshd or git); `probe-sdl.c` renders red into a 64×32 window on the offscreen driver with SDL2 and SDL3 and lists the compiled-in video drivers (`x11` and `wayland` on Linux); `probe-archive.c` checks `archive_version_details()` (zlib, liblzma, bz2lib, libzstd at the pins) and writes and reads back a tar compressed with gzip, bzip2, xz and zstd; `probe-ffi.c` (Linux, Windows) calls the variadic `snprintf` through `ffi_prep_cif_var` and sorts 1,000 integers with a closure as `qsort`'s comparator.
- **Windows:** every DLL of the pinned closure for the features (`msys2-dll` lines naming `core` or a checked feature) is there and of the right machine, and imports only DLLs of the closure and of Windows; the `built` Poppler DLLs are there, have the SHA256 of `dlls.txt` (or of the bundle's 6-field `dll` lines), and import only the closure and Windows; in a bundle, each MSYS2 DLL is the pinned package's own copy (its SHA256 in `CAIRO-STACK.txt`), not another MSYS2 package's DLL of the same name (the C/C++ runtime may be the toolchain's), `libffi-8.dll` included; the deny-list; the exports of `libcairo-2.dll`, `libglib-2.0-0.dll`, `libgobject-2.0-0.dll`, `libharfbuzz-0.dll`, `libpango-1.0-0.dll`, `libpangocairo-1.0-0.dll` and `libpoppler-glib-8.dll`, no `FT_*`; MSYS2's cairo is the pinned version; no `liblzo2`, script interpreter or gobject DLL in the bundle. Toy text is ci-load's `CairoToy` line in CI, Pango and Poppler `tests/cairo-stack/ci-text.st`.

## The pins

Format (also at the top of `pins.txt`):

```
# signed-by <primary key fingerprint> <signature url> ...    or    # unsigned: <how the hash was cross-checked>
<name> <version> <sha256> <file> <url> <platforms> <licence files...>
patch <name> <file> <sha256> <origin> <platforms>
mirror <name> <url>
native-ahead <name> <until YYYY-MM-DD> <reason...>
accepted-behind <name> <version> <until YYYY-MM-DD> <reason...>
msys2-root <feature>[@<env>] <dll>...
msys2 <env> <kind> <package> <version> <sha256> <url> <source sha256> <source url>
msys2-dll <env> <dll> <package> <features>
msys2-mirror <base url>
```

The build order is the file's order. `<platforms>` is `all` or a comma list of `linux`, `darwin` and `mingw`; `mingw` marks the archives that `build.sh --platform mingw` builds on Windows on top of the MSYS2 prefix: Poppler (MSYS2's own Poppler imports libcurl, NSS, lcms2, OpenJPEG and libtiff: 32 more DLLs), libssh2 and libgit2 (they carry the patches; MSYS2's libgit2 also brings http-parser and a second libgit2 DLL). A `patch` line names a patch of the source archive `<name>`, applied in the file's order: `<file>` is relative to `cmake/cairo-stack/`, `<origin>` is `local` (written for the Pharo VM) or the URL of the upstream commit or of the distribution's patch, and `<platforms>` is a subset of the archive's. Windows' `msys2` lines are the packages that own a DLL of the closure of the `msys2-root` DLLs (`kind` root, lib or runtime): `core` (`libcairo-2.dll`, `libfreetype-6.dll`, `libffi-8.dll`), `pango` (`libpango-1.0-0.dll`, `libpangocairo-1.0-0.dll`, `libgobject-2.0-0.dll`), `poppler` (what the built `libpoppler` and `libpoppler-glib` import), `sdl2` (`SDL2.dll`, `SDL3.dll`), `sdl3` (`SDL3.dll`) and `git` (what the built `libgit2.dll` and `libssh2-1.dll` import: `libcrypto-4-x64.dll` or `libcrypto-4-arm64.dll` per environment, hence `git@ucrt64` and `git@clangarm64`, `zlib1.dll` and `libpcre2-8-0.dll`); the last field of each `msys2-dll` line lists the features whose roots reach it. `pactree` would also reach Python, Tcl/Tk and others (glib2's tools), which own no such DLL and are not pinned: the end of each section lists them.

To check the deps directory and the patches against the pins:

```sh
awk '!/^#/ && NF >= 7 && $1!="mirror" && $1!="native-ahead" && $1!="accepted-behind" && $1!~/^msys2/ {print $3"  "$4}' cmake/cairo-stack/pins.txt | (cd <deps> && sha256sum -c)
awk '$1=="patch" {print $4"  "$3}' cmake/cairo-stack/pins.txt | (cd cmake/cairo-stack && sha256sum -c)
```

### Bump procedure

0. **Authenticate the new archive.** For a signed one, with the committed key, by gpgv's status lines, not by its exit code:

   ```sh
   name=SDL3 archive=SDL3-3.4.20.tar.gz sig=SDL3-3.4.20.tar.gz.sig     # the new release and its signature (here the pinned one), downloaded into an empty directory
   fpr=1528635D8053A57F77D1E08630A59377A7763BE6                       # the fingerprint of the pin's "# signed-by" comment
   gpg --dearmor < cmake/cairo-stack/keys/$name.asc > /tmp/$name.gpg
   gpgv --status-fd 1 --keyring /tmp/$name.gpg $sig $archive > /tmp/$name.status 2>/dev/null
   grep '^\[GNUPG:\] BADSIG' /tmp/$name.status && echo "BAD SIGNATURE: stop"
   grep '^\[GNUPG:\] NO_PUBKEY' /tmp/$name.status                         # another signer: reported, not an error
   awk -v f=$fpr '$1 == "[GNUPG:]" && $2 == "VALIDSIG" && ($3 == f || $12 == f) { ok = 1 } END { exit !ok }' /tmp/$name.status \
       && echo "VALIDSIG by $fpr" && sha256sum $archive
   ```

   The archive is authentic when no line is `BADSIG` and a `VALIDSIG` line names the pin's fingerprint, as the signing key (its 3rd field) or as the primary key of the signing subkey (its 12th). gpgv exits 2 when a second signature is by a key that `keys/` does not have (SDL3's `.sig` carries one, by `0900104363B4C9D4223DE149D913FE7D4B61D39B`, which is not a trust anchor), so its exit code is not the answer. A key's expiry is a warning, never a failure: a signature made before it stays valid. `check-pins.sh` warns 90 days before a key of `keys/` expires (xz's on 2027-02-10, expat's and pixman's earlier), and a bump that checks a new signature needs a refreshed key. The signatures are `.sig` or `.asc` next to the archive (zlib, expat, OpenSSL, libssh2 and libarchive `.asc`; FreeType, PCRE2, libjpeg-turbo, Poppler, SDL2, SDL3, bzip2, xz and zstd `.sig`). cairo and pixman sign a checksum file instead: `gpgv --status-fd 1 --keyring /tmp/cairo.gpg --output - cairo-<v>.tar.xz.sha256sum.asc` (pixman: `.sha512.asc`) prints the checksum, which must equal `sha256sum` (`sha512sum`) of the archive, with the same `VALIDSIG` rule. Once `pins.txt` has the new line, `sh scripts/cairo-stack/check-pins.sh --no-probe --signatures <dir>` applies the same rule to every signed pin (downloading into `<dir>` the archives and signatures it does not find there).

   A new signer key is a deliberate change of `keys/`. For an unsigned archive, cross-check the hash with a second source: libpng, its files are byte-identical to the GitHub tag archive that MSYS2's PKGBUILD pins; fontconfig, its `.sha256sum`, and a distribution's record if there is one; GLib and Pango, GNOME's `.sha256sum` and MSYS2's PKGBUILD; libffi, FriBidi, HarfBuzz and libgit2, MSYS2's PKGBUILD (libgit2's archive is a GitHub tag archive of a lightweight tag on an unsigned commit). Write the result into the comment line before the pin.
1. Edit the line in `pins.txt` and, for a library the wasm VM has, the matching `cmake/emscripten/deps/<name>.cmake` (version and SHA256; `WASM_CAIRO_FREETYPE_VERSION` for FreeType). The wasm VM takes the libraries of the features (and expat and fontconfig) from `pins.txt` itself, but compiles the sources harvested from a build of the pinned version: for one of them, run `scripts/wasm-deps/regen-text-stack.sh` (and refresh its patches if they no longer apply), which `check-pins.sh` asks for.
2. For cairo, pixman or FreeType, regenerate the wasm configuration with `cmake/emscripten/deps/cairo/README` and diff it.
3. Run `check-pins.sh`, the stack build and `check.sh`, the C lanes of the CairoPlugin, the Smalltalk suites and the wasm lanes 64, 65 and 74; regenerate the lane-65 goldens. For a library of a feature, `check.sh` (the exports of the symbol lists, the summaries, the probe) and `tests/cairo-stack/ci-text.st` on the built VM, and the suites of libpangocairo.st and libpoppler.st; for libgit2, libssh2, OpenSSL, SDL, libarchive or libffi, `check.sh`'s probes (on Linux with an sshd for the SSH test) and `tests/cairo-stack/ci-deps.st` and `ci-net.st` on the built VM; for libffi, the UnifiedFFI and ThreadedFFI tests of Pharo 15.
4. For cairo, pixman or FreeType, re-measure the round-2 limits of the CairoPlugin.
5. For a pin with `patch` lines, apply each patch to the new release (`git apply --check`): a patch that the release contains is dropped (its line, its file), one that no longer applies is rebased, and a local patch keeps its "Modified for the Pharo VM" line with a new date. The patch's SHA256 goes into its line.

Particular pins:

- **GLib and proxy-libintl:** proxy-libintl (macOS) is the archive of GLib's `subprojects/proxy-libintl.wrap`, and meson checks its `source_hash`: bump it together with GLib, to the version and SHA256 of the new GLib's wrap. `check-latest.sh` reports it current while it equals that wrap. GLib and Pango take even minor versions only (Pango 1.90 and later is Pango 2: excluded).
- **Poppler** changes the soname of `libpoppler` with every release (`libpoppler.so.166` for 26.11): the bundle tables use a glob and the Windows DLL names come from the build, so nothing else changes. `libpoppler-glib.so.8` is what the image loads: a new soname there changes the names of [docs/PangoPoppler.md](PangoPoppler.md) and of the bindings. If the new Poppler imports another DLL on Windows, add it to the `msys2-root poppler` line and recompute the closure. Poppler needs a C++ standard that macOS's libc++ at the deployment target (11.0) must provide: a release that does not build there is either kept behind (`accepted-behind`) or the deployment target is raised, as a decision.
- **libgit2:** a release of the same major.minor (1.9.x) keeps the struct layouts of the bindings; the patches P1 to P5 must still apply. A new minor or major release (1.10, 2.0) changes the names the images load (`libgit2.so.1.9`, `libgit2-1.9.1.9.0.dylib`) and may change the layouts: `check-latest.sh` reports a major as BEHIND "(major: the bindings must be checked first)", and the bump waits for the bindings. The archive is a GitHub tag archive without a `mirror` line yet (its comment says "No mirror line yet", which `check-pins.sh` turns into a warning): a mirror must serve the same bytes.
- **libssh2:** its patches are the security fixes since 1.11.1. A new release drops those it contains; until then, an advisory against libssh2 is checked against the patches (`check-latest.sh` prints `patched` for a CVE or GHSA named in a patch's file name).
- **OpenSSL:** the pin follows the 3.5 LTS line (`check-latest.sh` compares it with the newest `openssl-3.5.*` tag, and says when a newer LTS line exists). It is static inside libssh2 on Linux and macOS, so a fix in what libssh2 uses (libcrypto: ciphers, key exchange, signatures) needs a VM release; TLS fixes do not apply (libgit2 uses the system's TLS library).
- **SDL2, SDL3:** SDL's `.sig` files are signed by Sam Lantinga's key (`keys/SDL2.asc`, `keys/SDL3.asc`); SDL3's also carry a second signature that is not a trust anchor (above). On Windows SDL2 is MSYS2's sdl2-compat, whose version (2.32.74) is not SDL2's.
- **libffi:** the soname must stay `libffi.so.8` (the VM core and GLib NEED it; the Windows DLL is `libffi-8.dll`, which `check-pins.sh` requires); the wasm VM has its own libffi pin (`native-ahead` until it is regenerated).
- **zstd, xz, bzip2:** they are static inside libarchive: a fix needs a VM release. zstd 1.6.0 replaced 1.5.7 on 2026-11-30 for CVE-2026-124851, which no 1.5.x release fixes; libarchive 3.8.11 uses only zstd's stable API.

**Windows (MSYS2).** When a package of the closure changes (cairo, FreeType, Pango, GLib...), or has a security fix:

```sh
sh scripts/cairo-stack/fetch-msys2.sh --closure --env ucrt64     --sources <dir> > ucrt64.txt
sh scripts/cairo-stack/fetch-msys2.sh --closure --env clangarm64 --sources <dir> > clangarm64.txt
```

It reads `https://repo.msys2.org/mingw/<env>/<env>.files`, downloads the packages (checked against the database), walks the DLL imports from the DLLs of each `msys2-root` line with objdump (GNU or LLVM; LLVM's reads ARM64), hashes every source package, and prints the `msys2` and `msys2-dll` lines with their features: replace the two sections of `pins.txt` with them. Check that cairo's source package still holds the pinned upstream archive (its SHA256) and which patches its PKGBUILD applies. `check-pins.sh` then requires: every root a `msys2-dll` of both environments with its feature, the roots of core, pango, poppler, sdl2, sdl3 and git present; no MSYS2 package of Poppler, curl, NSS, NSPR, lcms2, OpenJPEG, libtiff or GPGME (Poppler is built without them), nor of libgit2, libgit2-winhttp, libssh2, http-parser or libarchive (built from source, or not bundled); MSYS2's OpenSSL only for `git` (no core, pango or poppler root reaches it); the libffi package's only DLL `libffi-8.dll` (the Windows VM's FFI uses it, whatever the features); and it warns when MSYS2's Pango, GLib, FriBidi, HarfBuzz, libjpeg-turbo, libffi, PCRE2, zlib or SDL3 differs from the source pin (`WARNING msys2 <env> <name> <version> vs native <version>`), as for FreeType. The `git` roots name the zlib DLL that `libpng16-16.dll` imports (`zlib1.dll`), so that libssh2 and libgit2 link the same zlib DLL as libpng (`fetch-msys2.sh` makes `libz.dll.a` its import library).

**Retention.** repo.msys2.org removes superseded packages after a while, so every bump mirrors the pinned MSYS2 files as assets of a release of the fork, and adds the `msys2-mirror` line:

```sh
sh scripts/cairo-stack/fetch-msys2.sh --list --env ucrt64 > files.txt      # and clangarm64
# download each, check its SHA256, then:
gh release create cairo-stack-msys2-<date> --repo <owner>/pharo-vm --notes "MSYS2 packages pinned by cmake/cairo-stack/pins.txt" <files...>
# pins.txt: msys2-mirror https://github.com/<owner>/pharo-vm/releases/download/cairo-stack-msys2-<date>
```

`check-pins.sh` probes every URL and falls back to the mirror; a package gone from both fails it. A source pin whose URL is a GitHub tag archive (proxy-libintl, libgit2) must have a `mirror` line, since GitHub has regenerated such archives before; libgit2's has none yet (a warning while its comment says "No mirror line yet"): the mirror release of the fork is a push-level action, still to do. `check-pins.sh` also probes the origins of the `patch` lines (a warning when one does not answer: the patch itself is in the repository), checks that each `# signed-by` fingerprint is the primary key of `keys/<name>.asc`, and warns about keys that expire within 90 days (`--today YYYY-MM-DD` to look ahead).

**accepted-behind.** A pin kept behind a newer upstream release on purpose (decision U4; there is none today): `accepted-behind <name> <version> <until YYYY-MM-DD> <reason>` makes the weekly watch (`check-latest.sh`) report that exact release as "accepted" until the date; any other newer release, or the date passing, makes the run red again, so each exception is reviewed.

**native-ahead.** A security fix may go into the native VMs before wasm (whose configuration must be regenerated): `native-ahead <name> <until YYYY-MM-DD> <reason>` makes `check-pins.sh` warn about the difference until that date and fail after it.

## Security bumps

- `scripts/cairo-stack/check-latest.sh [--no-msys2] [--no-advisories] [--only <name>,...]` compares each pin with its upstream's latest release (the GitHub releases API for zlib, expat, libffi, PCRE2, FriBidi, HarfBuzz and libjpeg-turbo, without its pre-releases and x.y.9x betas, and for libgit2, libssh2, SDL2, SDL3, libarchive, xz and zstd, without their pre-releases; the GitHub tags of OpenSSL, the newest of the pinned 3.5 LTS line; the GitLab API for fontconfig; GNOME's `cache.json` for GLib and Pango; the cairographics.org listing for cairo and pixman; savannah for FreeType; SourceForge for libpng; poppler.freedesktop.org for Poppler; sourceware for bzip2; GLib's wrap for proxy-libintl) and each MSYS2 pin with MSYS2's database. It exits 1 when one is behind (or unknown). For a signed pin that is behind, it checks the newer release's signature with the committed key and warns "signer changed, the bump needs a key decision" when no `VALIDSIG` names the pinned fingerprint.
- **Advisories** (warnings only, never the exit status): for every source pin, and every MSYS2 package whose version is not that of its source pin (OpenSSL 4.1.0, for example), `check-latest.sh` lists the CVEs of the pinned version from three sources:
  - NVD, by CPE (`virtualMatchString=cpe:2.3:a:<vendor>:<product>:<version>`, from a fixed table of products in the script): a CVE is kept when a vulnerable criterion names the product at that version or in a range that holds it (a query by `cpeName` finds nothing for the versions missing from NVD's dictionary, and `virtualMatchString` alone also matches products that merely run on the platform). The requests are 6 s apart (1 s with `NVD_API_KEY`);
  - GitHub's advisories of libgit2 and libarchive published after the pinned release, but those whose patched versions include the pin or whose vulnerable range excludes it;
  - OSV, as a cross-check: Debian's records of the same source package. On the pin's major.minor line, a fix in a first Debian revision (`-1`, or `-1~debNNuM`) at or before the pin means not affected; a later fix, or a Debian patch of the pin's own release (`-1+deb13u1`), means affected; otherwise Debian's newest release decides. Records that Debian rates "unimportant" are left out. Only the CVEs that NVD did not list are printed (this is how zstd's CVE-2026-124851 was found before NVD had analysed it).

  A CVE or GHSA named in the file name of a `patch` line of the pin prints as `patched`, not as a warning. A full run takes about 4 minutes; without `GITHUB_TOKEN` the GitHub API's limit of 60 requests an hour is soon reached, and the GitHub-based checks print UNKNOWN. `scripts/cairo-stack/watch.sh` runs it and then `check-pins.sh`, and exits 1 when either fails: run it by hand, about once a week (`GITHUB_TOKEN=$(gh auth token) sh scripts/cairo-stack/watch.sh`; the token only lifts the rate limit of the GitHub API). It used to be the weekly GitHub workflow `cairo-stack-watch.yml`, removed on 2026-11-23.
- A release that fixes a CVE reachable from the images is bumped within 14 days, natively first (`native-ahead`) if wasm needs a configuration regeneration.
- zlib, expat, PCRE2, libjpeg-turbo, bzip2, xz, zstd and OpenSSL's libcrypto are static and private on Linux and macOS: distributions' patches no longer reach them, and every fix needs a VM release. GLib, Pango, Poppler, libgit2, libssh2, SDL, libarchive and (Linux) libffi are the system's no more either: a VM release carries their fixes. libgit2's TLS is the system's on every platform (OpenSSL's `libssl.so.3` on Linux, SecureTransport, WinHTTP), so TLS fixes reach it with the system's updates; libssh2's crypto is the bundled OpenSSL (Linux, macOS) or MSYS2's `libcrypto-4-*.dll` (Windows), whose fixes need a VM release.
- Every source pin is at its upstream's latest release: pixman 0.44.2 and zlib 1.3.2, kept behind with `accepted-behind` from 2026-11-18, were bumped to 0.46.4 and 1.4 on 2026-11-19 (zlib 1.4 fixes the `gzwrite` and `infback9` CVEs and window overruns after `inflateSync`, `inflatePrime` or `inflateGetDictionary`; pixman 0.46 adds the `pixman_region64f_*` functions and no security fix). The libraries of the features were added at their latest releases on 2026-11-19; expat 2.11.0 (security fixes, [below](#known-accepted-issues)), HarfBuzz 15.2.0 (crashes, hangs and high memory use with malformed fonts) and MSYS2's fontconfig 2.18.4 and HarfBuzz 15.2.0 followed on 2026-11-23. The libraries of `ffi`, `git`, `sdl2`, `sdl3` and `archive` were added at their latest releases on 2026-11-30, with libffi 3.8.2 (17 advisories of 3.8.1) and zstd 1.6.0 (CVE-2026-124851); GLib 2.90.2, out since, is the next bump (MSYS2 already ships it, so Windows has it).
- Poppler parses untrusted PDFs: its bumps are the likeliest security ones. The bindings open documents from bytes only and bind no annotation, form, link, attachment or signature function (docs/PangoPoppler.md).

## Known accepted issues

- **cairo 1.18.6:** CVE-2025-50422, a reachable assertion in cairo-ft (MR !621 still open): with assertions on, it aborts the VM, as the previous bundles did. The image-information fixes on cairo's master (JPEG, JPEG 2000, JBIG2 bounds) are reachable through `cairo_surface_set_mime_data`, which the Poppler test fixtures and `probe-text.c` call with their own JPEG only. 1.18.6 also creates more scaled fonts for toy text (commit 46d1e26c: the toy faces miss cairo's global cache); Athens' FreeType path is unaffected.
- **expat 2.11.0** (Windows: MSYS2's 2.10.0, its latest on 2026-11-23): upstream lists unfixed security issues; only fontconfig's XML configuration reaches it. The two library CVEs that 2.11.0 fixes are not reachable in 2.10.0 through it: CVE-2026-124317 (the decoder of unknown encodings) needs `XML_SetUnknownEncodingHandler`, which fontconfig does not call; CVE-2026-134703 (isolated high surrogates of malformed UTF-16 passed to the handlers) is in the converter to UTF-16 output, which only an expat built with `XML_UNICODE` uses (the source builds and MSYS2's `libexpat-1.dll` have `char` `XML_Char`, and the converter to UTF-8 is the same in both versions). fontconfig's `XML_ParserCreate("UTF-8")` is no protection: expat still detects UTF-16 input, with a BOM or without.
- **One GLib per process.** A process can hold one GLib, one GObject type system, one HarfBuzz and one cairo for the bundled Pango and Poppler. On Linux, a library linking the system's `libglib-2.0.so.0` that is loaded before Pango (a GTK-based plugin, `LD_PRELOAD`) makes glibc hand Pango that GLib by soname; on macOS a Homebrew GLib loaded by another library is a second GLib beside the bundle's; on Windows a stale `libglib-2.0-0.dll` & co. next to the image (the old libpoppler.st README told users to copy DLLs there) is loaded instead of the VM's. The bindings check this once per session before the first object (GLib ≥ 2.88, the same `g_free`/`g_object_unref` through each library as through the VM's GLib, HarfBuzz ≥ 11, the same cairo as Athens; on Windows the loaded DLLs' files) and signal `GLibInstanceMismatch` instead of crashing; CI runs `ci-text.st` with the system's GLib preloaded and requires a `PangoCairo FAILED` line and no crash. Delete such DLLs next to the image; load GTK-based libraries after Pango, or not at all.
- **GIO modules.** On Linux and macOS GLib is built with `-Dgio_module_dir=/dev/null/gio-modules`: it loads no GIO module from a directory of its own. On Windows MSYS2's relocatable libgio computes its module directory next to the VM (`<vm dir>/lib/gio/modules`, writable by the user who unzipped the VM) and scans it when a GIO extension point is first used (GVfs, GSettings, proxies, TLS; `GIO_MODULE_DIR` and `GIO_EXTRA_MODULES` apply as in any GLib program). Nothing the images bind touches one: Poppler documents are opened from bytes only (`poppler_document_new_from_bytes`, the file read by Smalltalk), and `poppler_document_new_from_file` and `_from_data` are not bound. Binding a function that uses GIO's VFS or settings would make that directory a place from which code is loaded.
- **Windows Thai:** MSYS2's Pango imports `libthai-0.dll` and `libdatrie-1.dll` (shipped) but not libthai's dictionary, so libthai cannot break Thai words there; the native stacks build Pango without libthai.
- **macOS x86_64:** libjpeg-turbo is built without SIMD (no NASM without Homebrew): JPEG images in PDFs decode more slowly on Intel Macs.
- **Windows x86_64 CI** compiles Poppler, libssh2 and libgit2 on every run (the ExternalProject path, not cached), 3 to 5 minutes for Poppler.
- **Build paths in libpoppler's symbol table:** the NASM objects of libjpeg-turbo keep their source paths (`<work>/src/libjpeg-turbo-<v>/simd/...`) as `STT_FILE` names in libpoppler's `.symtab`; NASM has no prefix map. They are in no loaded section.
- **Windows:** the versions are MSYS2's (cairo 1.18.6 with the D2D/DWrite patch and MR !673, FreeType 2.15.0 with HarfBuzz, GLib 2.90.2), recorded in `CAIRO-STACK.txt`.
- **Pharo 12 with Iceberg crashes** on this VM wherever it finds libgit2 1.9.7 (macOS and Windows; Linux only with a distribution's libgit2 1.5 to 1.8, with the same mismatch): see [Pharo 12 and Iceberg](#pharo-12-and-iceberg). An image whose LibGit classes were initialized under libgit2 1.4 to 1.8 must recompute its layouts (same section).
- **Windows: OpenSSL 4.1.0.** libssh2 uses MSYS2's OpenSSL 4.1.0 (`libcrypto-4-*.dll`), not the 3.5 LTS of Linux and macOS: OpenSSL 3.5 has no MinGW ARM64 target. 4.1.0 has known Low advisories, fixed in 4.1.1; `check-latest.sh` lists them and reports MSYS2's 4.1.1 when it comes.
- **macOS: no TLS 1.3 for Iceberg.** SecureTransport, libgit2's TLS on macOS, has no TLS 1.3; patch P4 makes TLS 1.2 its minimum, so it is also the only version. A server that accepts TLS 1.3 only cannot be cloned over https on macOS. Zinc (SqueakSSL) is unchanged.
- **Linux https needs the system's `libssl.so.3`** (or `libssl.so.4`) and its CA certificates, for Iceberg as for Zinc; without them libgit2 still loads, and file:// and ssh work. No libssl is bundled: a bundled one would shadow the system's and its CA store.
- **SSH first contact** is accepted without asking (as before): patch P3 refuses only a key that differs from the one `~/.ssh/known_hosts` has. A dialog for a new host key belongs to the images. For a port other than 22 only the `[host]:port` entry counts, as in OpenSSH.
- **libssh2** has no upstream release with its 2026 security fixes: the stack carries 12 patches (Debian's backports or upstream commits), checked by the patch's SHA256 and by `git apply -R --check`.
- **Windows: SDL2 is sdl2-compat.** MSYS2 replaced its SDL2 package by sdl2-compat (SDL2's API over SDL3), so the Windows `SDL2.dll` is sdl2-compat 2.32.74, which loads the bundled `SDL3.dll`; `SDL_GetVersion` answers 2.32.74 there and 2.32.10 on Linux and macOS.
- **Windows: two zlib DLLs.** MSYS2's GIO (glib2 2.90.2) imports `libz-1.dll`, so with Pango or Poppler the bundle has it next to `zlib1.dll`, both from MSYS2's zlib 1.4 package; libpng, cairo, FreeType, libssh2 and libgit2 use `zlib1.dll`.
- **Windows: no libarchive** (it would need MSYS2 pins of libb2, lz4, xz and zstd, and `xmllite.dll`): the image loads a system libarchive if there is one.
- **SDL on Wayland draws no title bar of its own:** libdecor is off in both SDLs, because its plugins NEED the system's cairo and GTK, which would meet the bundled cairo and GLib in one process. SDL2 prefers X11 (XWayland) anyway.
- **No SDL3 tray on Linux:** `SDL_CreateTray` fails there ("not supported"), since SDL3's Unix tray dlopens the system's GTK 3 and AppIndicator, which NEED the system's cairo, GLib and Pango, the sonames of the bundled ones. macOS keeps SDL3's Cocoa tray.
- **libssh2's `.rodata` holds two build paths**, OpenSSL's module and engine directories (`<work>/stage/openssl/lib/ossl-modules`, `engines-3`); they are never used, as OpenSSL is built without modules, engines and `dlopen`, and `check.sh` allows exactly these two.
- **The WebAssembly VM** still has libgit2 1.4.4 (no SSH or HTTPS, but CVE-2024-24577 does not need a transport) and libffi 3.8.0, until their configurations are regenerated (`native-ahead`, until 2027-02-28).

## CI

`.github/workflows/build.yml` wires the stack into the zips:

- **Linux and macOS** build the stack on the runner with `build.sh` (meson, ninja and pkgconf from `requirements.txt` in a venv; gperf, nasm, g++-13 and the `-dev` packages of SDL's backends from apt on Linux; gperf of the Xcode tools on macOS) into `$RUNNER_TEMP/cairo-stack`, with every feature (`--glibc-max 2.38` on Linux), and configure the VM with `-DPHARO_CAIRO_STACK_DIR` (the Configure step asserts "manifest checked", `libffi: the cairo stack's` on Linux or `libffi: Apple's` on macOS, and no `Adding third-party libraries` line). The prefix is cached by `actions/cache`, keyed by the OS, the architecture, the hash of `cmake/cairo-stack/**` and `scripts/cairo-stack/**`, and a fingerprint of the toolchain (compilers, glibc or Xcode and SDK, cmake, gperf, python; on Linux also nasm, g++-13 and the GCC installation clang selects). Release runs (pushes to `pharo-12`) do not restore the cache: they always build the stack.
- **Windows ARM64** builds the stack with `build.sh --platform mingw` (the MSYS2 packages, Poppler, libssh2 and libgit2, cached, keyed by the hash of `cmake/cairo-stack/**` and `scripts/cairo-stack/**` and of `clang --version` and `cmake --version`) and configures with `-DPHARO_CAIRO_STACK_DIR`; **Windows x86_64** uses the ExternalProject path of `cmake/cairoStack.cmake` (Configure asserts "cairo stack: built from"), which also compiles Poppler, libssh2 and libgit2. Both assert `libffi: the cairo stack's`. pacboy installs no cairo, freetype, libffi, libgit2, SDL2 or sdl3 (the VM compiles against the stack's libffi); it adds `pkgconf` and `python` for Poppler's build, and MSYS2's `git`, `openssl` (the test CA and server of `check.sh`) and `openssh` (an sshd for the SSH probe).
- The `generate` job configures with `-DBUILD_BUNDLE=OFF`: on Linux the stack is otherwise always active (libffi), and the generated sources do not depend on it.
- Every native job then runs `check.sh --bundle` on the unzipped zip (`--glibc-max 2.38` and `--glibcxx-max 3.4.32` on Linux, whose summary also reports the VM's own glibc floor; `--minos 11.0` on macOS, where it also checks that dyld can resolve every dependency of the app; `--tls-ca` with a test CA that the macOS job adds to the System keychain and the Windows job to the Root store with `certutil`, so that probe-git's positive TLS test runs against SecureTransport and WinHTTP), and ci-load.st must print `CairoPlugin native 1 cairo <the pin> ok` and `CairoToy ok family … ink <n>` with n > 0. macOS also asserts that dyld loads one libfreetype and one libcairo.
- **"Load the third-party libraries of the zip"** runs `tests/cairo-stack/ci-deps.st` on the VMMaker image (Pharo 14) with the zip's VM, which must print `LibGit2 ok libgit2 1.9.7 https <openssl|securetransport|winhttp> ssh libssh2 1.11.1 clone file ok commit ok`, `SDL2 ok <2.32.10, Windows 2.32.74> driver offscreen window ok`, `SDL3 present 3.4.20`, `LibArchive present 3.8.11 ...` (Windows: `LibArchive not bundled`), `LibFFI ok callbacks 1000 ...` and (Linux, macOS) `Child ok`: a child process of the image does not see the VM's library directory in `LD_LIBRARY_PATH` or `DYLD_LIBRARY_PATH`. Linux runs it again under Xvfb (`driver x11`) and under `LD_DEBUG=libs` with an https clone of a closed local port (libgit2, libssh2, libffi, libSDL2, libSDL3 and libarchive initialized once each, from the zip; `libssl.so.3` and `libcrypto.so.3` once each, from the system; no libcrypto needed by libssh2), macOS under `DYLD_PRINT_LIBRARIES` (one libgit2 and one libssh2 from `Contents/MacOS/Plugins`, no OpenSSL dylib, `/usr/lib/libffi.dylib`). Linux also runs it in an `ubuntu:24.04` container without libssl: libgit2 must load and clone by file://, and an https clone must report that the SSL libraries could not be loaded.
- **"Clone from GitHub through the zip"** (`tests/cairo-stack/ci-net.st`) clones `https://github.com/octocat/Hello-World.git` through Iceberg, with three attempts, and blocks the job when it fails. **"Refuse bad certificates and reach ssh authentication through the zip"** (not blocking) requires that badssl.com's expired, self-signed, wrong-host and untrusted-root certificates fail with a certificate error, and that ssh to `git@github.com` without a key gets past the key exchange and fails at authentication.
- **"Draw text and a PDF through the zip"** runs `tests/cairo-stack/ci-text.st` on the VMMaker image with the zip's VM. The script binds the libraries of the VM directory by uFFI (it loads neither binding repository), checks that they lie in the bundle and bind its GLib, and must print `PangoCairo ok pango <the pin> family … ink <n>` and `Poppler ok poppler <the pin> pages 1 text yes ink <n> base14 text yes ink <n>` (Windows: Pango's version from the MSYS2 pin). Linux runs it again under `LD_DEBUG=libs` (libglib, libpango, libpoppler-glib and libcairo each initialised once, from the zip), macOS under `DYLD_PRINT_LIBRARIES` (each of nine libraries mapped once, from the app; no "Fontconfig error"). Linux x86_64 also runs it with the runner's GLib preloaded ("Refuse a GLib of the system loaded first"), and requires a `PangoCairo FAILED` line, exit 0 and no crash.
- Linux x86_64 has two steps for the binding repositories, "Check out the bindings" and "Test libpangocairo.st and libpoppler.st on the zip", which do nothing until they are submodules under `bindings/`.
- The **`cairo-stack`** job runs `check-pins.sh` (with gpg, the key checks) and gathers `cairo-stack-sources.tar` (the 25 archives, each checked against `pins.txt`; MSYS2's source packages of both closures for every feature, from `fetch-msys2.sh --sources --no-runtime-sources`; `cmake/cairo-stack/` with the patches, `scripts/cairo-stack/` and `SHA256SUMS`), which the release job attaches. The C/C++ runtime's source packages (GCC, LLVM's libc++, winpthreads: about 350 MB) are left out; drop `--no-runtime-sources` to include them (see [Licences and sources](#licences-and-sources) for why they may be left out with Poppler).
- There is no scheduled watch in CI any more: `scripts/cairo-stack/watch.sh` (`check-latest.sh`, then `check-pins.sh`) is run by hand ([Security bumps](#security-bumps)).

## Licences and sources

Each bundle has `LICENSE.<name>` (the licence files of `pins.txt`, or of the MSYS2 packages) and `THIRD-PARTY-NOTICES.cairo-stack.txt` (made from `packaging/cairo-stack/THIRD-PARTY-NOTICES.head.txt`, with the paragraphs of the bundled features only), which elects cairo's LGPL-2.1 and FreeType's FTL, gives FreeType's credit line and BDF, PCF and fthash notices, and offers the sources. On Windows `LICENSE.freetype` is MSYS2's (`FTL.TXT` and `GPLv2.TXT`), which lacks the BDF, PCF and fthash notices: they are in `THIRD-PARTY-NOTICES.cairo-stack.txt`, which every bundle carries. Every GitHub release attaches `cairo-stack-sources.tar`: the 25 pinned archives, `cmake/cairo-stack/` (with the patches) and `scripts/cairo-stack/`. For Windows the sources are MSYS2's source packages of the closure (the upstream archives, MSYS2's patches and PKGBUILDs): `fetch-msys2.sh --sources <dir>` fetches and checks them (about 450 MB with the C/C++ runtime's, 100 MB with `--no-runtime-sources`).

With the features:

- **GLib, Pango, FriBidi** (and on Windows libthai and libdatrie) are under the LGPL, shared and replaceable, like cairo; on macOS proxy-libintl is static inside libglib, which is itself LGPL and replaceable as a whole. PCRE2, libffi and HarfBuzz are under permissive licences; libjpeg-turbo's notice ("based in part on the work of the Independent JPEG Group", its BSD-3-Clause and zlib texts) is in the notice file.
- **Poppler is GPL.** libpoppler and libpoppler-glib are under the GPL version 2 or later, their Xpdf-derived parts under the GPL version 2 or 3; **this VM distributes them under the GPL version 3**, which every part allows, and `LICENSE.poppler` (Poppler's `COPYING` and `COPYING3`) starts with that line. libpoppler links FreeType, which it uses under FreeType's GPL option (version 2 or later). The notice's "Poppler (GPL)" section says that the VM does not link Poppler (the image loads libpoppler-glib by name), that a program using Poppler through the image may be subject to the GPL, and carries the written offer: the release's `cairo-stack-sources.tar` holds the unmodified `poppler-26.11.0.tar.xz` and the build scripts, and for three years whoever distributed the build offers the source on request, through the repository's issues (`$GITHUB_SERVER_URL/$GITHUB_REPOSITORY/issues` at configure time, else "the address from which you obtained this build").
- The GPL version 3 is chosen because of Windows: the C/C++ compiler runtime ships next to libpoppler, and only GPLv3's "System Libraries" definition exempts it from the source offer, so `--no-runtime-sources` can stay. Keeping GPL-2.0-or-later instead means dropping `--no-runtime-sources` in the `cairo-stack` job (about 350 MB more per release) and changing the notice text.
- **A VM without GPL-3 code** is built with `-DFEATURE_LIB_POPPLER=OFF`: no Poppler file, no `LICENSE.poppler`, no Poppler section in the notice. **A VM without GPL code** is also built with `-DFEATURE_LIB_GIT2=OFF` (then Iceberg loads the system's libgit2, if any).

With the other features:

- **libgit2 is GPL-2.0 only, with a linking exception**, and modified (the [patches](#patches)). The notice's "libgit2 (GPL)" section says that the VM does not link libgit2 (the image loads it by name), quotes the exception, and states that **the combination of libgit2 with OpenSSL** (Apache-2.0: inside libssh2 on Linux and macOS, `libcrypto-4-*.dll` on Windows) **relies on that exception**. libgit2 contains xdiff (LGPL-2.1 or later; replaceable, since libgit2 is a shared library as a whole), llhttp and sha1dc (MIT); `LICENSE.libgit2` is libgit2's `COPYING`, with all of them. The written offer of the notice covers libgit2 with its patches as it covers Poppler, whenever `git` or `poppler` is bundled: `cairo-stack-sources.tar` holds the unmodified `libgit2-1.9.7.tar.gz` and `cmake/cairo-stack/patches/libgit2/`, and the GPL-2.0's notice of modification is the dated "Modified for the Pharo VM" comment in each patched file.
- **OpenSSL** (Apache License 2.0, `LICENSE.openssl`: from the pin on Linux and macOS, from MSYS2's package on Windows) has its own section and credit line ("This product includes software developed by the OpenSSL Project ..."), which says where it lives on each platform.
- **libssh2** (BSD-3-Clause, modified by its security patches), **SDL2 and SDL3** (zlib; on Windows sdl2-compat, also zlib), **libarchive** (BSD-2-Clause) with **bzip2** (its BSD-style licence), **xz**'s liblzma (0BSD) and **zstd** (BSD-3-Clause, chosen among its BSD and GPL-2.0 options), and **libffi** (MIT): one sentence each in the notice, and their `LICENSE.<name>`.
