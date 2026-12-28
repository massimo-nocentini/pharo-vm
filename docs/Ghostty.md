# Ghostty: a terminal in the VM

The GhosttyPlugin gives Pharo on 64-bit Linux and macOS the terminal of [Ghostty](https://ghostty.org): libghostty-vt 1.1.0 (escape sequences, screen, history, keys, mouse, paste), linked statically into the plugin.
Its Smalltalk side is the repository `ghostty.st`.
The image feeds a terminal what a program wrote, asks for the rows that changed, and gets the bytes to send for a key, a mouse event or a paste, all in buffers that belong to the image.

**Now in the plugin: the module and the terminals.** Starting a program in a pseudo-terminal, and painting, are not in it yet; `primitiveInfo` already gives their limits.

Files, in `plugins/GhosttyPlugin`:

- `src/common/GhosttyPlugin.c`: the glue, the only file that includes the VM's headers: the module functions, the primitives, their argument checks, the objects they answer (C99);
- `src/engine/`: the engine, without a VM type: `gvTable.c` (handles, the clock, error texts), `gvTerm.c` (terminals);
- `include/common/gvEngine.h`: the interface between the two;
- `tests/`: the C tests (`run-c-tests.sh`) and the probe `ci-load.st`;
- `LICENSE.ghostty-plugin` (MIT), and `LICENSE.hoehrmann-utf8` and `LICENSE.x11-rgb`, two licences that Ghostty's archives name and do not hold.

## Building

    cmake -S . -B build -DFEATURE_PLUGIN_GHOSTTY=ON

The option is **OFF by default**, and nothing is fetched or checked while it is OFF.
ON stops the configuration on Windows, Emscripten and 32 bits, on other processors than x86_64 and aarch64, and on a Linux without `posix_spawn_file_actions_addclosefrom_np` (glibc before 2.34, musl).

`cmake/ghostty.cmake` takes three archives as every pinned archive is taken (`cmake/emscripten/deps/fetch.cmake`: from `WASM_DEPS_DIR`, else `<build>/downloads`, else downloaded; the SHA256 is checked):

| archive | size |
|---|---:|
| `libghostty-vt-1.1.0.tar.gz`, the release | 4.6 MB |
| `libghostty-vt-1.1.0-deps.tar.gz`, the Zig packages it needs | 5.9 MB |
| `zig-<host>-0.17.1.tar.xz`, the compiler (x86_64 Linux) | 57 MB |

With the three in one of the two directories the build is offline.
`-DGHOSTTY_ZIG_EXECUTABLE=<zig>` takes another Zig 0.17.1; one on the PATH is used when it is an unpacked archive of ziglang.org of exactly that version.
`-DGHOSTTY_VT_SOURCE_DIR` and `-DGHOSTTY_VT_DEPS_DIR` take extracted trees.
The library compiles in 3 to 5 minutes with 1.4 GB of memory, once per build tree.

It is compiled with `-Doptimize=ReleaseFast -Dcpu=baseline` and an explicit target (glibc 2.28, macOS 11): a native build would take the build machine's CPU and die with SIGILL on an older one.
Nothing of it is exported from the plugin.
`LICENSE.ghostty-vt` is written next to the plugins, with one section for each part that is linked in: libghostty-vt, simdutf, PyTorch's CPU detection (in simdutf), Highway, Wuffs, translate-c, uucode, the Unicode data, Bjoern Hoehrmann's decoder, X11's colour names, Zig, musl (in Zig's compiler-rt).

## Conventions

- **Handles** are SmallIntegers of at least 2^56 that hold their kind, a slot, a generation and a nonce of the load; no C address reaches the image. A released handle, or one of another load or session, fails with `#'not found'`; one of another kind, or no SmallInteger, with `#'bad argument'`. Nothing is finalized: a terminal that is not released lives until the VM ends.
- **Classes are exact**: `ByteArray` for bytes, `WordArray` for words, no subclass and no String. An object that a primitive writes differs from every other argument.
- **Checks**, in this order: the number of arguments, the handle, the classes, the ranges of the integers, whether what is written is mutable (`#'no modification'`), its size; then the limits (`#'resource limit exceeded'`). A call that fails has changed nothing.
- **Failures are for misuse and exhaustion.** What libghostty-vt answers is an answer: a negative integer, its `GhosttyResult` (-1 no memory, -2 invalid value, -3 out of space, -4 no value).
- **Memory**: `#'insufficient C memory'` when C has none for the plugin's own objects. **libghostty-vt 1.1.0 itself is not safe then**: when an allocation fails while a terminal is fed, for example under `ulimit -v`, the library can crash, and the VM with it (6 of 40 runs of a test with such a limit). `#'insufficient object memory'` (the VM collects and calls again) only from Info, ErrorString and Title, which change nothing.
- **Limits**: columns and rows, and the pixels of a cell, 1 to 65535; columns * rows at most 2^18; 64 KB of replies that wait to be taken.
- Every call runs on the VM thread. The buffers are used only during the call.

### Nothing freezes the VM

Feeding is the dangerous part: 64 KB of `CSI 65535 b` (repeat a character) take 830 ms.
So all feeding goes through one function, `gvFeed`, in **slices** of at most 256 bytes that hold the end of at most one escape sequence, also when a sequence is cut in two by the end of a buffer.
It reads the clock after each slice and stops when the time of the call, 3 ms, is over.

What a line feed or a letter costs depends on the size of the terminal: between left and right margins a line feed copies the whole region cell by cell (256 of them took 28 to 39 ms at 480 x 135, and 600 when each cell had a cluster), in insert mode a letter moves the rest of its row, and between margins two columns apart every second letter scrolls.
So a slice has at most 2^16 / (columns * rows) line feeds and 2^15 / (the longer side) letters, one at least: 12 and 248 at 120 x 40, 1 and 68 at 480 x 135. (A program can switch to 132 columns, so fewer columns count as 132.)

One sequence has no bound of its own, though: a single `CSI 65535 b` takes 60 ms at 120 columns with margins set, and 300 ms in a terminal of 2000 columns, or of one with a wide character.
So the engine recognises a repeat of more letters than a slice may have and feeds it in parts of that many, each a slice; the screen is the same (`tests/streamtest.c` compares it with the library's).

A call then takes 3 ms and one slice at most, and what is slow in a slice is one sequence or one line feed, which cannot be split.
The slowest ones known (CPU time; the larger figures are for a screen where each cell has a cluster, a colour and a link of its own):

| terminal | 80/132 columns | a line feed, or a line inserted or deleted, between margins |
|---|---:|---:|
| 120 x 40 | 11 to 15 ms | under 1 ms |
| 480 x 135 (a 4K screen) | 14 to 39 | 0.1 to 24 |
| 512 x 512 (the limit of the cells) | 13 to 130 | 0.5 to 180 |
| 4 x 65535, 65535 x 4 (letters without colours) | 60 to 90 | 3 to 32 |

The image chooses the size, a program cannot: **an image that wants calls of under 50 ms keeps to the size of a screen.**

Measured by the lane `engine` (120 x 40, 10 MB of scrollback full of coloured text; Linux x86_64, a busy machine; CPU time of the thread):

| input | slowest slice | slowest call | MB/s |
|---|---:|---:|---:|
| `yes` | 0.12 ms | 3.1 ms | 10 |
| plain text | 0.12 | 1.3 | 80 |
| a colour per letter | 0.09 | 1.4 | 54 |
| random bytes | 0.07 | 3.0 | 18 |
| colours and clears | 0.03 | 3.0 | 6 |
| repeat 65535 | 0.09 | 3.1 | 0.011 |
| the same in insert mode, 2000 x 100 | 0.2 | 3.1 | under 0.001 |
| full reset | 2.9 | 5.5 | 0.22 |
| 80/132 columns | 13.8 | 13.7 | under 0.001 |
| queries | 0.03 | 3.0 | 22 |
| line feeds between margins, every cell a cluster | 3.3 | 3.3 | - |
| the same, 480 x 135 | 8.2 | 8.0 | - |
| the same without clusters, 512 x 512 | 0.5 | 3.4 | - |

(Plain text goes into a terminal without history at 340 MB/s, and at 240 at 480 x 135.)

Images of the Kitty protocol are off: one of 87 KB took 53 ms in its last bytes.
What a program's size bounds: a frame of all rows 0.7 ms at 120 x 40, 5.5 at 480 x 100, 33 at 512 x 512; a resize with a full history 4 ms at 120 x 40 and 48 at 512 x 512; a release 3 ms at most.

A program that asks (`ESC [ 6 n`) and whose replies nobody takes cannot fill the memory: when the waiting replies of a terminal would pass 64 KB, those of the slice are dropped whole, and counted in `primitiveInfo`.

## Primitives

Module `GhosttyPlugin`, protocol 1. `t` is a terminal's handle, Int a SmallInteger, BA a ByteArray, WA a WordArray.
Every primitive may fail with `#'bad number of arguments'`, `#'bad argument'` and, with a handle, `#'not found'`; the last column has the others.

### Module

| primitive | arguments | answer | also fails |
|---|---|---|---|
| `primitiveInfo` | - | `{ protocol. plugin version. libghostty-vt version. platform. limits. live }`: the platform `linux-x86_64`, `linux-aarch64`, `macos-x86_64` or `macos-aarch64`; the limits `{ cells. pseudo-terminals. bytes of a queue. painters }`; live `{ terminals. pseudo-terminals. painters. children not reaped. replies dropped }` | insufficient object memory |
| `primitiveErrorString` | errno Int | the system's text, a ByteString | insufficient object memory |
| `primitiveRelease` | a handle of any kind | true | - |
| `primitiveReleaseAll` | - | how many were released; every handle is stale after it | - |

### Terminal

| primitive | arguments | answer | also fails |
|---|---|---|---|
| `primitiveTerminalNew` | columns, rows, cellWidth, cellHeight, scrollbackBytes Int | t, or a negative result | resource limit exceeded, insufficient C memory |
| `primitiveTerminalResize` | t, columns, rows, cellWidth, cellHeight Int | 0 or a negative result | resource limit exceeded |
| `primitiveTerminalFeed` | t, bytes BA, start (from 1), count Int | how many bytes were fed, fewer than count when the time is over: call again for the rest. 0 is possible, inside a long repeat: call again with the same bytes | bad index |
| `primitiveTerminalTakeReply` | t, into BA | how many bytes of the terminal's replies were moved into it (0: none) | no modification |
| `primitiveTerminalFrame` | t, header WA (32 or more), grid WA, dirtyRows WA, clusters BA | the number of rows that changed since the last frame; -3 when grid or dirtyRows is too small, with the size in the header and nothing consumed | no modification |
| `primitiveTerminalKey` | t, action, key, modifiers, consumedModifiers Int, text BA (UTF-8), unshifted code point Int, into BA | how many bytes to send; -3 when `into` is too small | no modification |
| `primitiveTerminalMouse` | t, action, button (0 none), modifiers Int, anyPressed Boolean, x, y Float (pixels), into BA | same | no modification |
| `primitiveTerminalPaste` | t, text BA, into BA (12 bytes more than the text) | same | no modification, insufficient C memory |
| `primitiveTerminalFocus` | t, gained Boolean, into BA | same (0 when the program did not ask) | no modification |
| `primitiveTerminalScroll` | t, rows Int (negative: into the history), or nil: to the bottom | 0 or a negative result | - |
| `primitiveTerminalSetColors` | t, foreground, background Int, 0xRRGGBB | 0 or a negative result | - |
| `primitiveTerminalTitle` | t | the title, BA of UTF-8 | insufficient object memory |
| `primitiveTerminalIsHeld` | t | whether the program holds the display (mode 2026) | - |

Actions, keys, buttons and modifiers are the numbers of `ghostty/vt/key/event.h` and `ghostty/vt/mouse/event.h`: actions 0 to 2, keys 0 to 175, buttons 0 to 11, modifiers of 16 bits; others are bad arguments.
A mouse position is finite and at most 2^24 pixels from the origin.
In the old UTF-8 mouse mode (1005) a position at cell 2015 or beyond answers 0: the library writes the cell as one character without a check, and its behaviour is undefined for some of them.

**The frame.** Only the rows that changed are written, each at its own place, so an image that keeps the buffers has the whole screen.

- `header`, one word each: 0 changed rows, 1 columns, 2 rows, 3 and 4 the cursor's column and row, 5 cursor visible, 6 its style (0 bar, 1 block, 2 underline, 3 hollow block), 7 its colour (16rFFFFFFFF: none of its own), 8 foreground, 9 background, 10 bytes used in `clusters`, 11 alternate screen, 12 the program wants the mouse, 13 bells and 14 changes of the title so far, 15 rows of the screen and its history, 16 the first one shown, 17 how many are shown, 18 the cursor is on the second half of a wide character, 19 the cursor blinks; the others are 0.
- `grid`, four words a cell, row by row: the code point (0: empty), foreground, background (0xRRGGBB, with the palette, inverse, faint and invisible already applied), and attributes: bits 0 to 15 `GhosttyStyleFlags` (bold is bit 0), 16 and 17 the width (0 narrow, 1 wide, 2 and 3 the spacers after and before a wide one), 18 selected, 19 a background of its own, 20 the cell has a cluster.
- `dirtyRows`: the numbers of the rows written, from 0, ascending.
- `clusters`: for each cell of several code points in those rows, the cell's index in the grid (from 0) and the size of its text, 32 bits each in the machine's order, then the text in UTF-8, padded to 4 bytes. A cell whose record has no room keeps only its first code point.

## Tests

    sh plugins/GhosttyPlugin/tests/run-c-tests.sh --vm-build <build> [--zig <zig>]
    <vm>/pharo --headless <image> --no-default-preferences st plugins/GhosttyPlugin/tests/ci-load.st

`run-c-tests.sh` lists its lanes at its head: the engine with the floods above (at `-O2` a call over 25 ms of CPU fails; the figures for a screen where each cell is dear are from a program that is not in the lane) and under ASan and UBSan, the glue against a stand-in for the VM, libFuzzer, the exported symbols, the sections of `LICENSE.ghostty-vt`, and a compilation for both macOS targets with Zig.
`--vt <libghostty-vt.a> --vt-include <dir>` instead of `--vm-build` needs no VM.
The probe compiles its own primitive methods, so any image will do; it prints `GhosttyPlugin <platform> 1.1.0 1 ok` and exits 0, or exits 1.

## A new libghostty-vt

Change the version and the hashes in `cmake/ghostty.cmake` (the comment there says where they come from) and Zig's when the release's `minimum_zig_version` asks for it; compare `deps/libghostty-vt-third-party.json` with the list `pharo_ghostty_licences`, and look for notices inside the sources, which that file does not name (the lane `licences` checks for those known now); run the C tests, whose floods show a sequence that became slow and whose `streamtest` shows a parser that changed, and the probe, which names the version.
