# Pharo, batteries included

This image is the stock Pharo 15 with the projects below. They go with a VM that adds plugins, libraries and platforms to the one of [pharo-project](https://github.com/pharo-project/pharo-vm). This page lists what is ours, over what upstream has. Roll the wheel to scroll, drag to move.

- [The image](#the-image)
- [The VM](#the-vm)
- [The web](#the-web)

Open this page again with **Help > Batteries**.

## The image

### Drawing

| Project | What it adds |
|:---|:---|
| [Roassal](https://github.com/massimo-nocentini/Roassal) | The fork of pharo-graphics: de Casteljau and parametric lines, notes, UML sequence diagrams, random variables, faster hit tests, and fixes of repaints that skipped shapes in view |
| [RTree](https://github.com/massimo-nocentini/RTree) | Fixes and faster updates of the R-tree, and n-ary, packed, grid and loose quadtree collections |
| [RoassalLayouts](https://github.com/massimo-nocentini/RoassalLayouts) | Layouts of trees after Van der Ploeg, and fixes of the tree, graph and force layouts |
| [CMark](https://github.com/massimo-nocentini/cmark-gfm.st) | Markdown: cmark-gfm's parse trees, their Roassal drawing (this page), and a Markdown tab of class comments in Calypso |
| [LibPangoCairo](https://github.com/massimo-nocentini/libpangocairo.st) | GLib, Pango and PangoCairo: text layout in any script, as Roassal shapes too |
| [LibPoppler](https://github.com/massimo-nocentini/libpoppler.st) | PDF documents: their text, and their pages as Forms and Roassal shapes |
| [MaterialIcons](https://github.com/massimo-nocentini/material-icons.st) | The Material Symbols, active in monochrome gray as the icons of this image, symbols of the method protocols, and the Red Hat Bluecurve icons (GPL-3.0-or-later) |
| [Fonts](https://github.com/massimo-nocentini/fonts.st) | Google Noto: `Noto Sans` (for the UI) and monospaced `Noto Sans Mono` (for code), active by default (`NotoSansFonts`), plus `Noto Serif`, `Noto Sans Display` and `Noto Sans Symbols`, all with their full native glyph coverage under the SIL Open Font License 1.1 (`NotoFonts`), and `Luxi Sans`, `Luxi Serif` and `Luxi Mono` (`LuxiFonts`); `NotoFonts useSerifAsDefault` and `NotoFonts useDisplayAsDefault` switch UI families, and `FontsFamilySet restorePharoDefaults` puts Source Sans Pro back |
| [ModernMorphic](https://github.com/massimo-nocentini/modern-morphic.st) | Modern Light (`ModernLightTheme`, the default theme of this image: neutral Gray UI palette with monochrome `Color gray` Material Symbols), Modern Dark (`ModernMorphic installDark` / `ModernMorphic toggleTheme`), GTK4 / GNOME Libadwaita Light (`ModernMorphic installAdwaitaLight`), Google Material 3 Light (`ModernMorphic installMaterial3Light`), Arctic Nord (`ModernMorphic installNordDark` / `installNordLight`), Catppuccin Latte / Frappé / Macchiato / Mocha (`ModernMorphic installCatppuccinMocha`, 14 accents), and Red Hat Bluecurve (`ModernMorphic installBluecurve`, GPL-3.0-or-later, eight colour schemes), Athens-Cairo FFI vector stamps and anti-aliased rounded corners, quiet pill scrollbars, and SHA-256 guarded HiDPI overrides |

### Data

| Project | What it adds |
|:---|:---|
| [SimdJSON](https://github.com/massimo-nocentini/simdjson.st) | JSON read by simdjson and written, with the API of NeoJSON |
| [SimdCSV](https://github.com/massimo-nocentini/simdcsv.st) | CSV read and written, with the protocol of NeoCSV |
| [SimdUTF](https://github.com/massimo-nocentini/simdutf.st) | UTF-8, UTF-16, UTF-32 and Latin-1 transcoding and validation, and base64 |
| [TimSort](https://github.com/massimo-nocentini/timsort.st) | CPython's stable, adaptive sort |
| [PCRE2](https://github.com/massimo-nocentini/pcre2.st) | Regular expressions with PCRE2's own syntax: ByteStrings and WideStrings matched in place, without conversion, by its JIT natively |
| [SQLite](https://github.com/massimo-nocentini/sqlite.st) | SQLite 3.54.1 in the VM, with FTS5, R*Tree, JSON, the math functions and changesets: rows in batches, transactions, backups, blobs, and a timeout per connection |
| [VM plugins' primitives](https://github.com/massimo-nocentini/vm-plugins-primitives.st) | Fused multiply-add, strtok, de Casteljau, and the generators of Knuth and Vigna; jobs that run off the VM's thread natively, and in slices of it in the browser (AsyncJobs) |
| [Zstd](https://github.com/massimo-nocentini/zstd.st) | zstd 1.6.0 in the VM: compression one-shot, streamed, or as a job (off the VM's thread natively, with zstd's workers too) |
| [Lazy](https://github.com/massimo-nocentini/lazy.st) | Lazy sequences that compute nothing until asked (`(1 to: 1000000) lazy select: [ :x \| x isPrime ]`), with cursors over SQLite queries, CSV files, PCRE2 matches and fetched responses, read in batches |

### Network

| Project | What it adds |
|:---|:---|
| [WebFetch](https://github.com/massimo-nocentini/web-fetch.st) | HTTP and HTTPS by the `fetch` of the browser or of node, on WebAssembly; `WebFetchZinc install` sends the requests of Zinc through it; `WebFetchWebSocket` opens WebSocket clients by the `WebSocket` of the browser or of node |
| [AI](https://github.com/massimo-nocentini/ai.st) | Pure-Smalltalk AI toolkit (`AI-Core` multimodal blocks, `SimdJSON`/`STONJSON` codec, pluggable HTTP transport) and Google Gemini Decisions API (`v1beta/decisions`) client (`GeminiDecisionRubric`, calibrated `noul`/`choice`/`score` answers, confidence-guarded control flow, single-pass batched `GeminiDecisionReranker`, `Form`/`Morph` PNG bridges, and Spec2 Inspector probability-bar views) |

### Language

| Project | What it adds |
|:---|:---|
| [LLVM](https://github.com/massimo-nocentini/llvm.st) | Co-bootstrapped `<llvm*>` OpalCompiler plugins (`LLVMCompiler`, installed by default: `<llvmInlineSelf:>`, `<llvmTailRecursive>`, `<llvmAot*>`, `<llvmJit*>`), pure-Smalltalk LLVM IR builder & SistaV1 AOT lowerer, Pass 3 AOT profile exporter/auditor, `LLVMOrcEngine` live Tier-3 LLVM 23 ORC JIT facade, and the `LLVM-Spec` X-Ray Tool (`CompiledMethod` SistaV1 ↔ LLVM IR & ORC/PIC Inspector tabs + `LLVMWorkbenchPresenter`) |
| [Delimcc](https://github.com/massimo-nocentini/delimcc.st) | Multi-prompt delimited continuations, and fixes of Pharo's Continuation |
| [Containers-Essentials](https://github.com/massimo-nocentini/Containers-Essentials), [Containers-Category](https://github.com/massimo-nocentini/Containers-Category) | The collections that Delimcc builds on |
| [TreeSitter](https://github.com/massimo-nocentini/treesitter.st) | Incremental CST parsing, flat-tape ASTs, S-expression queries, syntax highlighting, and structural Find & Replace across 16 languages (including first-party Pharo Smalltalk & Tonel) with Spec2 browsers (`TSCodeSearchPresenter`, `TSPlaygroundPresenter`) |
| [Fzf](https://github.com/massimo-nocentini/fzf.st) | Pure Smalltalk port of `junegunn/fzf` (Smith-Waterman V2 fuzzy matching, extended search syntax, tiebreak ranking, incremental cache) and `FzfSpotter` (`FzfSpotter open`, or `FzfSpotter installAsSpotter` to replace Spotter / `Shift+Enter` across classes, methods, packages, pragmas, globals, settings and live objects) |

The tests of the projects are in the image too. Some things to evaluate:

```smalltalk
(CMarkRoassalRenderer new canvasFor: (CMark parse: '# Hello *world*')) open.
SimdJSONReader fromString: '{"answer": [42, true, null]}'.
SimdCSV rowsFrom: (String lf join: { 'a,b' . '1,2' }).
#( 3 1 2 ) copy timSort.
'due 2026-12-02' pcre2Substitute: '(\d+)-(\d+)-(\d+)' with: '$3/$2/$1'.
SQLite open: ':memory:' do: [ :db | db valueOf: 'SELECT sum(value) FROM json_each(''[1, 2, 39]'')' ].
TSLanguage smalltalk parse: 'add: a to: b ^ a + b' namedOnly: true.
(FzfMatcher filter: #( 'OrderedCollection' 'Dictionary' 'IdentityDictionary' ) query: 'idict') collect: #item.
```

## The VM

### New plugins

- **SimdJSONPlugin**, **SimdUTFPlugin**, **SimdCSVPlugin**, **CMarkPlugin**, **PCRE2Plugin**, **SQLitePlugin**, **TreeSitterPlugin**, **ZstdPlugin**, **AsyncJobsPlugin**, **TimSortPlugin** and **UtilsPlugin**, behind the projects above
- **CairoPlugin**: Athens' calls of cairo as primitives (its image side is opt-in)
- **LLVMOrcPlugin** (optional sidecar plugin): embedded LLVM 23 ORC JIT for live Tier-3 compilation of Smalltalk methods (`LLVMOrcEngine default compileAndInstall: aMethod`; it does not start by itself, `LLVMOrcEngine default enableAutoStartOnResumeWithIdle: true` opts in; inert on stock and WebAssembly VMs)
- **WebDisplayPlugin**, **WebHostPlugin**, **WebFetchPlugin** and **WebSocketPlugin**, for the browser

### Bundled libraries

- cairo, FreeType and their libraries, from pinned sources and packages checked by SHA256, instead of old prebuilt binaries
- Pango and PangoCairo, HarfBuzz and FriBidi, and Poppler
- libgit2 with libssh2, SDL2 and SDL3, libarchive and libffi, from the same pins, instead of the unchecked zips of files.pharo.org

Every library that the VM bundles or compiles in, with its version and the archive of its source, checked by SHA256. Linux and macOS build them all from these archives, Windows the libraries of the plugins, Poppler, libssh2 and libgit2; Windows takes the others from MSYS2's packages, pinned by SHA256 too: their versions are in the last column, and the last rows, linked to their source packages, are the ones that only Windows bundles.

[//]: # (The table below is generated by packaging/batteries/welcome/libraries.sh from the pins of the VM: edit those, then run libraries.sh --write)

| Library | Version | Source | Where |
|:---|:---|:---|:---|
| simdjson | 5.0.5 | [simdjson-5.0.5.tar.gz](https://github.com/simdjson/simdjson/archive/refs/tags/v5.0.5.tar.gz) | SimdJSONPlugin |
| simdutf | 9.4.0 | [simdutf-9.4.0.tar.gz](https://github.com/simdutf/simdutf/archive/refs/tags/v9.4.0.tar.gz) | SimdUTFPlugin |
| cmark-gfm | 0.29.0.gfm.14 | [cmark-gfm-0.29.0.gfm.14.tar.gz](https://github.com/github/cmark-gfm/archive/refs/tags/0.29.0.gfm.14.tar.gz) | CMarkPlugin |
| simdcsv | a9494a8 | [simdcsv-a9494a8.tar.gz](https://github.com/geofflangdale/simdcsv/archive/a9494a85c83525bb42ba368d8f9bcf3acf53a8d1.tar.gz) | SimdCSVPlugin |
| timsort.c | fd70381 | [timsort.c-fd70381.tar.gz](https://github.com/massimo-nocentini/timsort.c/archive/fd70381039da47507984b9c1306914828871afbf.tar.gz) | TimSortPlugin (CPython's listsort) |
| pcre2 | 10.49 | [pcre2-10.49.tar.bz2](https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.49/pcre2-10.49.tar.bz2) | PCRE2Plugin (8 and 32 bits, the JIT) |
| sqlite | 3.54.1 | [sqlite-3.54.1.zip](https://sqlite.org/2026/sqlite-amalgamation-3540100.zip) | SQLitePlugin (FTS5, R*Tree, math, session) |
| zstd | 1.6.0 | [zstd-1.6.0.tar.gz](https://github.com/facebook/zstd/releases/download/v1.6.0/zstd-1.6.0.tar.gz) | ZstdPlugin (multithreaded natively) |
| tree-sitter | 0.27.3 | [tree-sitter-0.27.3.tar.gz](https://github.com/tree-sitter/tree-sitter/archive/refs/tags/v0.27.3.tar.gz) | TreeSitterPlugin (16 MIT grammars incl. Pharo Smalltalk) |
| zlib | 1.4 | [zlib-1.4.tar.gz](https://github.com/madler/zlib/releases/download/v1.4/zlib-1.4.tar.gz) | Linux, macOS; Windows: MSYS2 1.4-2 |
| bzip2 | 1.0.8 | [bzip2-1.0.8.tar.gz](https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz) | Linux, macOS; Windows: MSYS2 1.0.8-4 |
| libpng | 1.6.59 | [libpng-1.6.59.tar.gz](https://download.sourceforge.net/libpng/libpng-1.6.59.tar.gz) | Linux, macOS; Windows: MSYS2 1.6.59-2 |
| FreeType | 2.15.0 | [freetype-2.15.0.tar.xz](https://download.savannah.gnu.org/releases/freetype/freetype-2.15.0.tar.xz) | Linux, macOS; Windows: MSYS2 2.15.0-1 |
| Expat | 2.11.0 | [expat-2.11.0.tar.xz](https://github.com/libexpat/libexpat/releases/download/R_2_11_0/expat-2.11.0.tar.xz) | Linux, macOS; Windows: MSYS2 2.11.0-1 |
| fontconfig | 2.18.4 | [fontconfig-2.18.4.tar.xz](https://gitlab.freedesktop.org/api/v4/projects/890/packages/generic/fontconfig/2.18.4/fontconfig-2.18.4.tar.xz) | Linux, macOS; Windows: MSYS2 2.18.4-1 |
| pixman | 0.46.4 | [pixman-0.46.4.tar.gz](https://www.cairographics.org/releases/pixman-0.46.4.tar.gz) | Linux, macOS; Windows: MSYS2 0.46.4-3 |
| cairo | 1.18.6 | [cairo-1.18.6.tar.xz](https://www.cairographics.org/releases/cairo-1.18.6.tar.xz) | Linux, macOS; Windows: MSYS2 1.18.6-2 |
| libffi | 3.8.2 | [libffi-3.8.2.tar.gz](https://github.com/libffi/libffi/releases/download/v3.8.2/libffi-3.8.2.tar.gz) | Linux, macOS; Windows: MSYS2 3.8.2-1 |
| PCRE2 (in GLib, libgit2) | 10.49 | [pcre2-10.49.tar.bz2](https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.49/pcre2-10.49.tar.bz2) | Linux, macOS; Windows: MSYS2 10.49-2 |
| proxy-libintl | 0.5 | [proxy-libintl-0.5.tar.gz](https://github.com/frida/proxy-libintl/archive/refs/tags/0.5.tar.gz) | macOS |
| GLib | 2.90.1 | [glib-2.90.1.tar.xz](https://download.gnome.org/sources/glib/2.90/glib-2.90.1.tar.xz) | Linux, macOS; Windows: MSYS2's glib2 2.90.2-1 |
| FriBidi | 1.0.18 | [fribidi-1.0.18.tar.xz](https://github.com/fribidi/fribidi/releases/download/v1.0.18/fribidi-1.0.18.tar.xz) | Linux, macOS; Windows: MSYS2 1.0.18-1 |
| HarfBuzz | 15.2.0 | [harfbuzz-15.2.0.tar.xz](https://github.com/harfbuzz/harfbuzz/releases/download/15.2.0/harfbuzz-15.2.0.tar.xz) | Linux, macOS; Windows: MSYS2 15.2.0-1 |
| Pango | 1.58.2 | [pango-1.58.2.tar.xz](https://download.gnome.org/sources/pango/1.58/pango-1.58.2.tar.xz) | Linux, macOS; Windows: MSYS2 1.58.2-1 |
| libjpeg-turbo | 3.2.1 | [libjpeg-turbo-3.2.1.tar.gz](https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.2.1/libjpeg-turbo-3.2.1.tar.gz) | Linux, macOS; Windows: MSYS2 3.2.1-1 |
| Poppler | 26.11.0 | [poppler-26.11.0.tar.xz](https://poppler.freedesktop.org/poppler-26.11.0.tar.xz) | Linux, macOS, Windows |
| OpenSSL | 3.5.9 | [openssl-3.5.9.tar.gz](https://github.com/openssl/openssl/releases/download/openssl-3.5.9/openssl-3.5.9.tar.gz) | Linux, macOS; Windows: MSYS2 4.1.0-1 |
| libssh2 | 1.11.1 and 12 patches | [libssh2-1.11.1.tar.xz](https://libssh2.org/download/libssh2-1.11.1.tar.xz) | Linux, macOS, Windows |
| libgit2 | 1.9.7 and 5 patches | [libgit2-1.9.7.tar.gz](https://github.com/libgit2/libgit2/archive/refs/tags/v1.9.7.tar.gz) | Linux, macOS, Windows |
| SDL2 | 2.32.10 | [SDL2-2.32.10.tar.gz](https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-2.32.10.tar.gz) | Linux, macOS; Windows: MSYS2's sdl2-compat 2.32.74-5 |
| SDL3 | 3.4.20 | [SDL3-3.4.20.tar.gz](https://github.com/libsdl-org/SDL/releases/download/release-3.4.20/SDL3-3.4.20.tar.gz) | Linux, macOS; Windows: MSYS2 3.4.20-1 |
| xz | 5.8.4 | [xz-5.8.4.tar.xz](https://github.com/tukaani-project/xz/releases/download/v5.8.4/xz-5.8.4.tar.xz) | Linux, macOS |
| zstd (in libarchive) | 1.6.0 | [zstd-1.6.0.tar.gz](https://github.com/facebook/zstd/releases/download/v1.6.0/zstd-1.6.0.tar.gz) | Linux, macOS |
| libarchive | 3.8.11 | [libarchive-3.8.11.tar.xz](https://github.com/libarchive/libarchive/releases/download/v3.8.11/libarchive-3.8.11.tar.xz) | Linux, macOS |
| libgcc | 16.2.0-7 | [MSYS2 source package](https://repo.msys2.org/mingw/sources/mingw-w64-gcc-16.2.0-7.src.tar.zst) | Windows x86_64, the C/C++ runtime |
| libstdc++ | 16.2.0-7 | [MSYS2 source package](https://repo.msys2.org/mingw/sources/mingw-w64-gcc-16.2.0-7.src.tar.zst) | Windows x86_64, the C/C++ runtime |
| brotli | 1.2.1-1 | [MSYS2 source package](https://repo.msys2.org/mingw/sources/mingw-w64-brotli-1.2.1-1.src.tar.zst) | Windows |
| libwinpthread | 14.0.0.r757.g7dceb7d77-1 | [MSYS2 source package](https://repo.msys2.org/mingw/sources/mingw-w64-winpthreads-14.0.0.r757.g7dceb7d77-1.src.tar.zst) | Windows x86_64, the C/C++ runtime |
| gettext-runtime | 1.0-1 | [MSYS2 source package](https://repo.msys2.org/mingw/sources/mingw-w64-gettext-1.0-1.src.tar.zst) | Windows |
| graphite2 | 1.3.15-1 | [MSYS2 source package](https://repo.msys2.org/mingw/sources/mingw-w64-graphite2-1.3.15-1.src.tar.zst) | Windows |
| libiconv | 1.19.1-1 | [MSYS2 source package](https://repo.msys2.org/mingw/sources/mingw-w64-libiconv-1.19.1-1.src.tar.zst) | Windows |
| libthai | 0.1.30-1 | [MSYS2 source package](https://repo.msys2.org/mingw/sources/mingw-w64-libthai-0.1.30-1.src.tar.zst) | Windows |
| libdatrie | 0.2.14-1 | [MSYS2 source package](https://repo.msys2.org/mingw/sources/mingw-w64-libdatrie-0.2.14-1.src.tar.zst) | Windows |
| libc++-runtime | 23.1.6-2 | [MSYS2 source package](https://repo.msys2.org/mingw/sources/mingw-w64-libc++-23.1.6-2.src.tar.zst) | Windows ARM64, the C/C++ runtime |

[//]: # (End of the generated table)

### Fixes and speed

- LargeIntegers: squaring, Montgomery multiplication and Burnikel-Ziegler division
- A review of the C plugins: bounds, leaks and failures of BitBlt, sockets, files, JPEG, SSL, OSProcess, DSA and others; lookups of names no longer freeze the image
- FFI queues, semaphores, `aio` and the lookup of primitives hardened

### Builds

- Zips of Linux, macOS and Windows, Intel and ARM, built with clang by one workflow
- This image, built, checked and released with them

## The web

- Pharo in the browser, by WebAssembly, with no server behind: the **world**, a **Console** (a REPL) and a **Notebook** of Smalltalk and Markdown cells
- Images of Pharo 15, 14 and 13.1, and this one, or one of your own; each is kept in the browser when it is saved
- The FFI, cairo, FreeType, Pango, Poppler and libgit2; Iceberg clones, pulls and pushes over HTTP
- Unified LLVM-IR Pass 1 `br_table` interpreter, Pass 3 Offline Whole-Method AOT, and WebAssembly SIMD128 primitives (built from the canonical Smalltalk instruction specification)

The documents are in [docs/](https://github.com/massimo-nocentini/pharo-vm/tree/pharo-12/docs) of the VM.
