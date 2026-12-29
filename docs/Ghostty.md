# Ghostty: a terminal in the VM

The GhosttyPlugin gives Pharo on 64-bit Linux and macOS the terminal of [Ghostty](https://ghostty.org): libghostty-vt 1.1.0 (escape sequences, screen, history, keys, mouse, paste), linked statically into the plugin.
It starts a program on a pseudo-terminal, moves the bytes between the program and the terminal, and says when the program ends.
The image asks for the rows that changed, and gets the bytes to send for a key, a mouse event or a paste, all in buffers that belong to the image.
It can have those rows painted into a 32-bit Form, with the glyphs of cairo.
The Smalltalk side is the submodule `plugins/GhosttyPlugin/ghostty.st`, the repository [ghostty.st](https://github.com/massimo-nocentini/ghostty.st) (`git submodule update --init plugins/GhosttyPlugin/ghostty.st`).

Files, in `plugins/GhosttyPlugin`:

- `src/common/GhosttyPlugin.c`: the glue, the only file that includes the VM's headers: the module functions, the primitives, their argument checks, the objects they answer (C99);
- `src/engine/`: the engine, without a VM type: `gvTable.c` (handles, the clock, error texts), `gvTerm.c` (terminals), `gvPty.c` (pseudo-terminals: the traffic and the end of a program), `gvSpawn.c` (the start of a program, and what differs between Linux and macOS), `gvCairo.c` (finds the functions of cairo), `gvPaint.c` (the painter);
- `include/common/gvEngine.h`: the interface between the two; `gvCairo.h`: the part of cairo's interface that the painter uses, so that no header of cairo is needed;
- `tests/`: the C tests (`run-c-tests.sh`), the probe `ci-load.st` and the runner of the Smalltalk tests (`run-st-tests.sh`);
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
`sh scripts/fetch-zig.sh --prefix <dir>` installs that Zig, with the version and the SHA256 of `cmake/ghostty.cmake`, as the CI does.
`-DGHOSTTY_ZIG_EXECUTABLE=<zig>` takes another Zig 0.17.1; one on the PATH is used when it is an unpacked archive of ziglang.org of exactly that version.
`-DGHOSTTY_VT_SOURCE_DIR` and `-DGHOSTTY_VT_DEPS_DIR` take extracted trees; the first must have the patch already.
The release is **patched** (`cmake/ghostty/0001-bounded-time.patch`, with GNU `patch`): without that, some output of a program stops the VM for seconds (below).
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
- **Limits**: columns and rows, and the pixels of a cell, 1 to 65535; columns * rows at most 2^17 (131072; a window that fills a 5K screen has 640 x 180); 64 KB of replies that wait to be taken; 256 pseudo-terminals; 64 painters, with fonts of 1 to 1000 pixels and a grid of at most 32767 pixels in width (cairo's limit); 64 MB of input that waits for one program, the last 64 KB of them for the terminal's replies.
- Every call runs on the VM thread. The buffers are used only during the call.

### Nothing freezes the VM

Feeding is the dangerous part: 64 KB of `CSI 65535 b` (repeat a character) take 830 ms.
So all feeding goes through one function, `gvFeed`, in **slices** of at most 256 bytes that hold the end of at most one escape sequence, also when a sequence is cut in two by the end of a buffer.
It reads the clock after each slice and stops when the time of the call, 3 ms, is over.

What a line feed or a letter costs depends on the size of the terminal: between left and right margins a line feed copies the whole region cell by cell (256 of them took 28 to 39 ms at 480 x 135, and 600 when each cell had a cluster), in insert mode a letter moves the rest of its row, and between margins two columns apart every second letter scrolls.
So a slice has at most 2^16 / (columns * rows) line feeds and 2^15 / (the longer side) letters, one at least: 12 and 248 at 120 x 40, 1 and 68 at 480 x 135. (A program can switch to 132 columns, so fewer columns count as 132.)

One sequence has no bound of its own, though: a single `CSI 65535 b` takes 60 ms at 120 columns with margins set, and 300 ms in a terminal of 2000 columns, or of one with a wide character.
So the engine recognises a repeat of more letters than a slice may have and feeds it in parts of that many, each a slice; the screen is the same (`tests/streamtest.c` compares it with the library's).

A call then takes 3 ms and one slice at most, and what is slow in a slice is one sequence, one line feed or one letter, which cannot be split.

**Many code points in a cell, and long links**, made libghostty-vt 1.1.0 itself slow: its search for free memory passed the same full places again and again, so with 40 accents on each letter one letter took up to 0.5 s and a resize 1.7 to 5.9 s, and with links of 700 bytes in the history a resize or a switch between 80 and 132 columns took 0.5 to 2 s.
The patch corrects the search, copies the address of a link once and not for each of its cells, and lets a cell keep **16 code points after its first** (the release: 64), which is more than the longest emoji has (9); others are dropped.

The slowest steps known (CPU time). The first figure is for a screen where each cell has an accent, a colour and a link of its own, the second for 16 accents instead of one:

| terminal | 80/132 columns | a line feed, or a line inserted or deleted, between margins, or a letter that scrolls |
|---|---:|---:|
| 120 x 40 | 15, 25 ms | 1, 7 ms |
| 480 x 135 (a 4K screen) | 43, 84 | 26, 52 |
| 640 x 180 (a 5K screen) | 67, 97 | 48, 72 |
| 512 x 256, 640 x 204 (the limit of the cells) | 79, 96 | 73, 100 |
| 2 x 65535, 8 x 16384 | 167, 212 | 29, 32 |

The image chooses the size, a program cannot: **an image that wants calls of about 50 ms at most, whatever a program does, keeps to 120 x 40 or so; at the size of a 4K or 5K screen a program written for it can cause calls of up to 0.1 s.**
A letter in a stream of such cells costs up to 20 ms now and then, when a page of the history grows.

Measured by the lane `engine` (120 x 40, 10 MB of scrollback full of coloured text; Linux x86_64, a busy machine; CPU time of the thread):

| input | slowest slice | slowest call | MB/s |
|---|---:|---:|---:|
| `yes` | 0.12 ms | 3.1 ms | 10 |
| plain text | 0.12 | 1.3 | 80 |
| a colour per letter | 0.09 | 1.4 | 54 |
| random bytes | 0.07 | 3.0 | 18 |
| colours and clears | 0.03 | 3.0 | 6 |
| repeat 65535 | 0.09 | 3.1 | 0.011 |
| the same in insert mode, 1300 x 100 | 0.2 | 3.1 | under 0.001 |
| full reset | 2.9 | 5.5 | 0.22 |
| 80/132 columns | 13.8 | 13.7 | under 0.001 |
| queries | 0.03 | 3.0 | 22 |
| line feeds between margins, every cell a cluster | 3.3 | 3.3 | - |
| the same, 480 x 135 | 8.1 | 8.4 | - |
| the same, 640 x 180 | 15.0 | 15.1 | - |
| the same without clusters, 512 x 256 | 0.2 | 3.2 | - |
| letters with 40 accents | 0.9 | 9.4 | 30 |
| the same, 480 x 135 | 0.6 | 10.3 | 27 |
| the same, 640 x 180 | 0.2 | 19.9 | 21 |
| an endless family (men and joiners, mode 2027), 640 x 180 | 0.4 | 6.4 | 18 |

(Plain text goes into a terminal without history at 340 MB/s, and at 240 at 480 x 135.)

Images of the Kitty protocol are off: one of 87 KB took 53 ms in its last bytes.
What the size of the terminal bounds (a full history, a colour and a cluster in every cell of the screen): a frame of all rows 0.5 ms at 120 x 40, 12 at 480 x 135, 22 at 640 x 180, 25 at 512 x 256; a resize 10, 33, 62 and 74 ms; a release 3 ms at most.
With 16 accents in every cell of the history too: a frame 2 to 3, 28 to 34 and 44 to 67 ms, a resize up to 70, 95 and 145.

A program that asks (`ESC [ 6 n`) and whose replies nobody takes cannot fill the memory: when the waiting replies of a terminal would pass 64 KB, those of the slice are dropped whole, and counted in `primitiveInfo`.

## Programs

There is no thread, and no handler of SIGCHLD.
The master side of a pseudo-terminal does not block, and the VM's aio watches it; a second descriptor for each program, which aio watches too, becomes readable when the program ends (Linux: a pidfd; macOS: a kqueue with `EVFILT_PROC`).
Either only signals the semaphore given at the start.
The image then pumps:

    [ code := (pump: p into: t budget: 3000) bitAnd: 3. code = 0 ] whileFalse: [
        code = 1 ifTrue: [ "let others run" ].
        code = 2 ifTrue: [ semaphore waitTimeoutMilliseconds: 100 ].
        code = 3 ifTrue: [ semaphore wait ] ]

`primitivePtyPump` writes the input that waits, reads what the program wrote, feeds it to the terminal and queues the terminal's replies, for the time of its budget and one slice more at most.
It answers `bytes fed << 2 | code`:

| code | when |
|---|---|
| 0 END | the program has ended and all it wrote is in the terminal, even if a job that it left still holds the terminal open |
| 1 MORE | the budget is used: call again. The bytes can be 0, inside a long repeat, and the screen may have changed all the same |
| 2 RETRY | look again when the semaphore is signalled, or after 100 ms: the program lives but has closed its terminal (it may open `/dev/tty` again), or there is no descriptor for its end |
| 3 WAIT | nothing now; the semaphore will be signalled |

- **The semaphore may be signalled more often than needed**; a pump too many is harmless. It is signalled also when `primitivePtyStatus`, `primitivePtySignal` or `primitivePtyWrite` is the first to see the end, because no descriptor will tell of it then.
- **The end of a program** is known by `waitpid` for its own pid only, so plugins that wait for their own children are not disturbed. The status is kept until the handle is released. When somebody else has reaped the program it is -1.
- **A program that is not there**, a directory that cannot be opened or a pseudo-terminal that cannot be made is an answer of `primitivePtySpawn`, `-(stage << 16 | errno)`, with the stage 1 pseudo-terminal, 2 directory, 3 program.
- **What the program gets**: a session of its own with the pseudo-terminal as its controlling terminal and as descriptors 0, 1 and 2, no other descriptor, default handling of every signal, none blocked, and exactly the environment given. A relative path of the program starts at the directory.
- **Closing** hangs the program up (SIGHUP). One that ignores it goes on: the image waits, sends SIGKILL, and releases the handle. A released program that still runs is reaped when it ends, and signals nobody.
- **Without a descriptor for the end** (Linux before 5.3, a full table of descriptors) everything works with the 100 ms of RETRY. The environment variable `PHARO_GHOSTTY_NO_PIDFD`, looked at by each start, forces this, for tests.
- **Ctrl-C** (or `Ctrl-\`, or Ctrl-Z: what the program's terminal turns into a signal) makes the kernel forget the input and the output that wait. But the kernel looks at it only when it arrives, and a program that does not read (`cat /dev/urandom`, after one Enter) leaves its 4 KB buffer full. So `primitivePtyWrite` drops both itself, with what waits in the plugin, before it writes that character, and accepts it with a full queue too. It is a byte like others when the program has asked for that: raw mode, after Ctrl-V, or `stty noflsh`, which keeps the input, so that Ctrl-C waits for its turn.
- **Resizing**: `primitiveTerminalResize`, then `primitivePtyResize`, which sends SIGWINCH, then one pump: a program can ask for a report of the size (mode 2048), which only a pump sends.

### What can wait, and what a flood does

| call | can it wait for something? |
|---|---|
| `primitivePtyPump`, `primitivePtyWrite`, `primitivePtyStatus`, `primitivePtySignal`: `read`, `write` and `tcflush` of the master, `waitpid(WNOHANG)`, `kill` | no. A Ctrl-C takes up to 13 ms while programs write |
| `primitivePtyClose`, `primitivePtyResize`, and the release: `close` and `ioctl` of the master | **yes, without a bound, when a program has asked its terminal for bytes (closing) or for its size (resizing) into memory that is a page of a file on a file system that does not answer.** Only a program that maps such a file does that. Else closing takes 15 to 40 us for each process that uses the terminal: 7 ms with 500, 110 with 3000 |
| `primitivePtySpawn`: the `open` of the directory, and `posix_spawn` (on macOS a fork and an exec, since a terminal that `posix_spawn` opens does not become the controlling one there), which answers when the program runs | **yes, without a bound, when the directory or the program is on a network file system that does not answer**, as a file primitive of the VM does. Else under 1 ms |

At most 4 KB of a program's output is read ahead of the terminal, and less while the terminal is slow, down to 64 bytes.
So this, or 4 KB that the kernel still has on its way, is what the terminal takes in after a Ctrl-C: at once in general, up to 0.5 s for the repeats below, up to 8 s for a program that did nothing but switch between 80 and 132 columns. The program has ended by then, the calls stay short, and closing does not wait for it.

Measured by the lane `pty` with real programs (120 x 40 unless said, a history full of coloured text; Linux x86_64, a busy machine; CPU time of the thread; budget 3 ms):

| program | MB/s | slowest pump | with a budget of 0.1 ms | end after Ctrl-C, or closing |
|---|---:|---:|---:|---:|
| `yes` | 5.4 | 3.0 ms | 0.2 ms | 6.1 ms |
| `cat /dev/urandom` | 16.7 | 3.2 ms | 0.3 ms | 0.4 ms |
| colours and clears | 6.5 | 3.0 ms | 0.1 ms | 0.7 ms |
| colours and clears, 2 bytes at a time | 2.2 | 2.4 ms | 0.1 ms | 0.2 ms |
| repeat 65535 | 0.012 | 3.1 ms | 0.2 ms | 3.1 ms |
| full reset | 0.23 | 5.4 ms | 3.2 ms | 3.1 ms |
| 80/132 columns | under 0.002 | 12.5 ms | 12.4 ms | 12.3 ms |
| queries, and never reads | 17.7 | 3.0 ms | 0.2 ms | 19.1 ms |
| the same without echo, closed | 17.9 | 3.0 ms | 0.1 ms | 0.2 ms |
| line feeds between margins, every cell a cluster | 3.7 | 6.0 ms | 2.1 ms | 0.5 ms |
| the same, 480 x 135 | 0.65 | 9.2 ms | 7.0 ms | 6.0 ms |
| the same, 640 x 180 | 0.58 | 11.2 ms | 7.3 ms | 3.7 ms |
| `yes`, closed | 5.7 | 3.1 ms | 0.2 ms | 0.4 ms |
| letters with 40 accents | 14 | 8.6 ms | 0.9 ms | 0.8 ms |
| the same, 480 x 135 | 15 | 12.0 ms | 0.6 ms | 0.8 ms |
| the same, 640 x 180 | 14 | 20.4 ms | 0.2 ms | 0.6 ms |
| an endless family, 480 x 135 | 14 | 12.8 ms | 0.8 ms | 0.7 ms |
| Enter typed first, `cat /dev/urandom` | 13 | 3.1 ms | 0.3 ms | 0.8 ms |
| Enter typed first, queries | 13 | 3.5 ms | 0.1 ms | 6.9 ms |
| 200 KB of lines pasted first, `yes` | 4.9 | 3.1 ms | 0.3 ms | 6.7 ms |

`yes` is bound by the kernel here, which gives 12 bytes to a read: reading alone reaches 6 MB/s.

**Several busy terminals** each take 3 ms at a time, so the image must see to it that together they leave time to others: a process that pumps above the priority of the UI does not give way to it by `Processor yield`.

**fork()**: when a primitive of the image forks the VM (OSProcess does), every handle is stale in the copy: it does not read what the programs of its parent write, signals and reaps nobody, and does not hold their terminals open.

**Unloading** the plugin releases everything: the programs are hung up, and one that goes on is nobody's any more, a zombie from its end to the VM's. On macOS, once a program was started, the plugin refuses to be unloaded, because the handler of `fork()` cannot be taken back there.

## Painting

A painter holds a monospaced font in its four styles.
`primitivePainterPaint` takes the grid, the rows to paint and the records of their clusters as `primitiveTerminalFrame` wrote them, and the bits of a 32-bit Form.

    CairoBind(path of the cairo library)            "once in each session"
    g := PainterNew(family, size, metrics)          "metrics: the cell's width, height and ascent"
    PainterPaint(g, form bits, form width, form height, grid, columns, rows,
        dirtyRows, count, clusters, clusterBytes, cursor)

- **cairo** is not linked: the image names the library that it uses itself, 1.16 or later, and the plugin looks its functions up. The VM keeps the library loaded. A painter goes on with the cairo that it was made with when another is bound.
- **A row is the smallest unit.** Every cell of it is painted, and nothing leaves the row: painting some rows gives the pixels that painting all would give them. The rows may come in any order. What is right of the grid and below it is not touched. Every pixel written is opaque.
- **The cursor** is painted when its row is among the rows. So the image also paints the row that the cursor left, and the one it is in when only its look has changed.
- **Everything is checked before a pixel is written**, and a call that fails has written none. Only what cairo answers can come later: a negative number, its `cairo_status_t`, for example -32 for a grid that is too wide. Some rows may be painted then. A font that failed stays in error: release the painter and make another.
- **Glyphs**: a run of ASCII cells of the same look is one call of cairo. Each other cell is drawn alone, at its own place, so a glyph from another font with another width does not move the rest of the row.
- **Clusters**: there is no shaping, only places.
  - A mark goes to the letter before it. Fonts have the ink of their marks in a cell of its own, left of the origin or around it (Cousine has both of these), so the painter looks where it is: the diacritics of Latin, Greek and Cyrillic have their middle over that of the letter, a horn (o with U+031B) ends where the letter does, a tie over two letters has its middle there, and other marks (vowels of Thai and of India) are drawn after the letter, as their font expects. Marks do not stack: a second one lies over the first.
  - Code points with a width of their own that a program put into one cell with mode 2027 (a Devanagari consonant with its vowel sign, Thai with SARA AM, the two letters of a flag) stand one after the other. When they are wider than the cell they overlap evenly: three signs of Devanagari can be read, but the two letters of a flag, each as wide as the cell, lie over each other. A vowel sign that belongs before its consonant (U+093F) comes after it, and conjuncts are not made.
  - The members of an emoji (a family, a skin tone) and the parts of a decomposed Korean syllable are drawn over each other.
  - A code point that has no look of its own (joiners, variation selectors, tags) is not drawn after the first of a cell; it would be a box over the letter. One that is no character (U+FFFF, U+FDD0, a surrogate) looks like U+FFFD: cairo 1.17.4 refuses it (1.18 does not), and all that comes after it in that font.
- **Lines**: an underline (all its kinds are one line for now) one pixel below the baseline's, a strike at two thirds of the ascent, an overline at the top, each one pixel high.

### How long it takes

The time is proportional to the cells, so an image bounds it by the rows of each call: a call for each row costs about a tenth more than one for all.
CPU time in ms with cairo 1.18.6 (DejaVu Sans Mono 14, Linux x86_64, a busy machine; the lane `paint` prints these):

| each cell | a row of 120 | a row of 640 | 120 x 40 | 480 x 135 | 640 x 180 |
|---|---:|---:|---:|---:|---:|
| 12 colours in a row | 0.07 | 0.37 | 2.5 | 32 | 57 |
| a colour of its own | 0.14 | 0.76 | 5.1 | 69 | 128 |
| the same, a style and three lines | 0.21 | 1.2 | 8.2 | 111 | 206 |
| the same, a glyph that the font lacks | 0.25 | 1.4 | 8.9 | 121 | 223 |
| 17 code points that the font lacks | 0.56 | 3.7 | 21 | 290 | 524 |
| a letter and 16 accents, a colour and a style | 0.65 | 3.8 | 25 | 358 | 649 |

**The first time a glyph is drawn** cairo makes its picture, which takes 15 to 50 us. That happens once for each glyph of a font and size, as long as cairo keeps it, but a program can bring many into one row: 640 letters not seen before took 24 ms with cairo 1.18.6 and 11 with 1.17.4, and 640 cells of 17 code points, with 2300 new glyphs among them, 87 and 45 ms (at 28 pixels 110 and 79), then 7. The same rows of 120 cells took 6 and 28 ms with 1.18.6. A row cannot be split.
**Colour emoji are slower by far**, 0.4 to 1 ms each the first time. The painter takes all glyphs from its one family, so this needs a painter whose family is an emoji font: a row of 60 emoji not seen before took 25 to 47 ms with cairo 1.18.6 and 47 to 73 with 1.17.4, one of 320 emoji 133 to 193 and 247 to 331, then 0.2 to 4 (Noto Color Emoji, 14 and 28 pixels). So 0.1 s is no limit for such a row.

So an image that wants calls of about 5 ms paints the rows in batches and looks at the clock between them: 8 rows of 120 cells, or one of 640, take some 5 ms at most at this size when their glyphs are known.

## Primitives

Module `GhosttyPlugin`, protocol 1. `t` is a terminal's handle, `p` a pseudo-terminal's, Int a SmallInteger, BA a ByteArray, WA a WordArray.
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
| `primitiveTerminalSetColors` | t, foreground, background Int, 0xRRGGBB: the default colours, white on black in a new terminal, until the program sets others (OSC 10 and 11) and again when it resets them | 0 or a negative result | - |
| `primitiveTerminalTitle` | t | the title, BA of UTF-8 | insufficient object memory |
| `primitiveTerminalIsHeld` | t | whether the program holds the display (mode 2026) | - |

### Program

| primitive | arguments | answer | also fails |
|---|---|---|---|
| `primitivePtySpawn` | path, arguments, environment, directory BA; columns, rows (1 to 65535), pixelWidth, pixelHeight (0 or more, clamped to 65535), semaphoreIndex Int (1 or more, of `registerExternalObject:`) | p, or `-(stage << 16 \| errno)` | resource limit exceeded, insufficient C memory |
| `primitivePtyPump` | p, t, budget Int, 100 to 100000 microseconds | `bytes << 2 \| code` | inappropriate operation (closed) |
| `primitivePtyWrite` | p, bytes BA, start (from 1), count Int | how many bytes wait: it writes at once what the kernel takes, 64 KB at most, and a pump the rest; 0 when the program has ended. A Ctrl-C drops what waits before it | bad index, resource limit exceeded, insufficient C memory, inappropriate operation (closed) |
| `primitivePtyResize` | p, columns, rows, pixelWidth, pixelHeight Int, as above | 0 or -errno | inappropriate operation (closed) |
| `primitivePtySignal` | p, signal Int | 0 or -errno; -3 (ESRCH) when the program has ended | - |
| `primitivePtyStatus` | p | nil while it runs, 0 to 255 its exit status, 256 + the signal that ended it, -1 ended, but how is not known | - |
| `primitivePtyClose` | p | true, also when it is closed already. Status, Signal, Pid and Close still work | - |
| `primitivePtyPid` | p | Int | - |

`arguments` (the first is the program's name for itself; at least one) and `environment` (`NAME=value`; may be empty) are UTF-8 strings, each ended by a 0; path and directory are UTF-8 without a 0, and not empty.
There is no primitive for the foreground job: Ctrl-C goes through the terminal, as a byte 3 of input (above).

### Painter

`g` is a painter's handle.

| primitive | arguments | answer | also fails |
|---|---|---|---|
| `primitiveCairoBind` | the path of the library, a ByteString (the VM's loader takes nothing else) of 1 to 255 bytes, without a 0 | cairo's version, for example 11806 | not found (no such library, or one without these functions), unsupported operation (older than 1.16). What was bound stays bound |
| `primitivePainterNew` | family BA (UTF-8), size Float (1 to 1000 pixels), metrics WA (3 or more) | g, and in `metrics` the width, the height and the ascent of a cell; or a negative `cairo_status_t` | unsupported operation (no cairo is bound), resource limit exceeded, insufficient C memory, no modification |
| `primitivePainterPaint` | g, bits Bitmap (exactly width * height words), width, height Int, grid WA, columns, rows Int, dirtyRows WA, count Int, clusters BA, clusterBytes Int, cursor WA (4 or more) | 0 or a negative `cairo_status_t` | bad index (a row, the cursor's place, a record of a cluster, a count beyond its buffer), bad argument (also: the grid does not fit into the pixels), insufficient C memory, no modification |

- `cursor`: column, row, look, colour (0xRRGGBB). The look is 0 none, 1 a bar, 2 a block, 3 an underline, 4 a hollow block: 1 more than the style in the header of a frame. The image puts the text's colour where the header has 16rFFFFFFFF.
- `bits`: a Form that hibernates has a ByteArray there, a bad argument; `unhibernate` it first.
- `clusters`: records as a frame writes them, by ascending cells, each padded to 4 bytes (the last one may be cut there), with 2 to 17 code points of well-formed UTF-8, none of them 0. Records of cells that are not painted are passed over. A cell that says it has a cluster and has no record shows its first code point.

### Numbers and buffers

Actions, keys, buttons and modifiers are the numbers of `ghostty/vt/key/event.h` and `ghostty/vt/mouse/event.h`: actions 0 to 2, keys 0 to 175, buttons 0 to 11, modifiers of 16 bits; others are bad arguments.
A mouse position is finite and at most 2^24 pixels from the origin.
In the old UTF-8 mouse mode (1005) a position at cell 2015 or beyond answers 0: the library writes the cell as one character without a check, and its behaviour is undefined for some of them.

**The frame.** Only the rows that changed are written, each at its own place, so an image that keeps the buffers has the whole screen.

- `header`, one word each: 0 changed rows, 1 columns, 2 rows, 3 and 4 the cursor's column and row, 5 cursor visible, 6 its style (0 bar, 1 block, 2 underline, 3 hollow block), 7 its colour (16rFFFFFFFF: none of its own), 8 foreground, 9 background, 10 bytes used in `clusters`, 11 alternate screen, 12 the program wants the mouse, 13 bells and 14 changes of the title so far, 15 rows of the screen and its history, 16 the first one shown, 17 how many are shown, 18 the cursor is on the second half of a wide character, 19 the cursor blinks; the others are 0.
- `grid`, four words a cell, row by row: the code point (0: empty), foreground, background (0xRRGGBB, with the palette, inverse, faint and invisible already applied), and attributes: bits 0 to 15 `GhosttyStyleFlags` (bold is bit 0), 16 and 17 the width (0 narrow, 1 wide, 2 and 3 the spacers after and before a wide one), 18 selected, 19 a background of its own, 20 the cell has a cluster.
- `dirtyRows`: the numbers of the rows written, from 0, ascending. All of them when the default colours have changed: the cells hold those too.
- `clusters`: for each cell of several code points in those rows, the cell's index in the grid (from 0) and the size of its text, 32 bits each in the machine's order, then the text in UTF-8, padded to 4 bytes. A cell has at most 17 code points, so 76 bytes a cell always suffice. A cell whose record has no room keeps only its first code point.

## Tests

    sh plugins/GhosttyPlugin/tests/run-c-tests.sh --vm-build <build> [--zig <zig>]
    <vm>/pharo --headless <image> --no-default-preferences st plugins/GhosttyPlugin/tests/ci-load.st

`run-c-tests.sh` lists its lanes at its head: the engine with the floods above (at `-O2` a call over 25 ms of CPU fails; the table of the slowest steps is from programs that are not in the lane; for a resize and 80/132 columns with a history full of clusters or links it allows 250 ms; on a busy machine such a limit is missed by chance, so a flood that misses it runs again, and fails when three runs missed it: `tests/limit.h`) and under ASan and UBSan, the pseudo-terminals the same way with real programs, the painter with random pictures against a stand-in for cairo, which can fail at each call, and with a real one (`--cairo <libcairo>`), the glue against a stand-in for the VM, libFuzzer, the exported symbols, the sections of `LICENSE.ghostty-vt`, and a compilation for both macOS targets with Zig.
`--vt <libghostty-vt.a> --vt-include <dir>` instead of `--vm-build` needs no VM.
The probe compiles its own primitive methods, so any image will do; it runs a terminal and three programs (one that prints and exits 3, a silent one, and one that is not there), beside a process that never ends, and sees a painter refused without a cairo; it prints `GhosttyPlugin <platform> 1.1.0 1 ok` and exits 0, or exits 1.

The tests of `ghostty.st`, from its checkout in `plugins/GhosttyPlugin/ghostty.st` (or `GHOSTTY_ST_DIR`), in a stock Pharo 15 image and with a cairo, a FreeType and an SDL2 that the VM finds (the zips have them):

    sh plugins/GhosttyPlugin/tests/run-st-tests.sh <vm>/pharo <Pharo 15 image, zipped or not>

**CI** (`.github/workflows/build.yml`): the `linux` and `macos` jobs build the VM with the plugin, and so do `llvm-ir` and `llvm-ir-macos` for the zips of the LLVM-IR VM.
On the VM of each zip `tests/check-zip.sh` runs the probe, and checks the licences, the exported and imported symbols, and that the plugin needs no library that the zip lacks and no newer glibc or macOS than the VM.
The first two jobs then run the C tests, which need no VM, and all but `llvm-ir-macos` the tests of `ghostty.st`.
These steps run also when an earlier one failed, and leave what they printed in the artifact `ghostty-logs-<system>-<architecture>` (`-llvmir` at its end for the LLVM-IR VM); on macOS with a description of the machine and of the plugin, and with the crash reports.
On macOS each lane of the C tests runs by itself under `tests/ci-watch.sh`, which stops one that hangs and writes down where; the lane `fuzz` does not run (Xcode's clang has no libFuzzer), and a failure of `ghostty.st` does not fail the job yet.
The step "Install Zig 0.17.1" installs the pinned Zig (`scripts/fetch-zig.sh`), and the configure gets it as `GHOSTTY_ZIG_EXECUTABLE`.
The three archives are cached, and so is the library, except on the runs that publish a release; the jobs of one system and architecture share the caches.
The trees that build a VM for other ends (that of `generate`, those of the LLVM-IR jobs but the one of the zip, the host tree of `make wasm`) say `-DFEATURE_PLUGIN_GHOSTTY=OFF`.

## A new libghostty-vt

Change the version and the hashes in `cmake/ghostty.cmake` (the comment there says where they come from) and Zig's when the release's `minimum_zig_version` asks for it; see whether the patch still applies and is still needed (its head says what for; the lane `engine` fails without it), and run the library's own tests as it says; compare `deps/libghostty-vt-third-party.json` with the list `pharo_ghostty_licences`, and look for notices inside the sources, which that file does not name (the lane `licences` checks for those known now); run the C tests, whose floods show a sequence that became slow and whose `streamtest` shows a parser that changed, and the probe, which names the version.
