# GhosttyPlugin

The GhosttyPlugin gives Pharo on 64-bit Linux and macOS a terminal and the programs that run in it: libghostty-vt 1.1.0, the core of [Ghostty](https://ghostty.org), linked statically into the plugin, pseudo-terminals over the VM's aio, and a painter that draws the rows of a terminal into a Form with cairo, which it finds at run time. Its Smalltalk side is the repository `ghostty.st`. OFF by default: `-DFEATURE_PLUGIN_GHOSTTY=ON` (Zig 0.17.1, which the build fetches, compiles the library in 3 to 5 minutes).

**Layout:**
- `src/common/GhosttyPlugin.c`: the glue, the only file that includes the VM's headers: the module functions, the 4 module, 13 terminal, 8 pseudo-terminal and 3 painter primitives, their argument checks and the objects they answer.
- `src/engine/`, `include/common/gvEngine.h`: the engine, which wraps libghostty-vt and holds no VM type: handles (`gvTable.c`), terminals (`gvTerm.c`), pseudo-terminals (`gvPty.c`), the start of a program (`gvSpawn.c`), the functions of cairo (`gvCairo.c`; `gvCairo.h` declares them) and the painter (`gvPaint.c`). The glue gives it the VM's aio, semaphores and loader of libraries (`gvHost`).
- `tests/`: the C tests (`run-c-tests.sh`, whose header lists the lanes) and the probe for a VM (`ci-load.st`).
- `LICENSE.ghostty-plugin`: the plugin's licence, MIT. `LICENSE.hoehrmann-utf8`, `LICENSE.x11-rgb`: the licences of a UTF-8 decoder and of a table of colours inside Ghostty. The build writes the licences of everything linked in to `LICENSE.ghostty-vt`, next to the plugin.

**Rules of the code:**
- Every byte that a program wrote goes through `gvFeed`, in slices of at most 256 bytes and one escape sequence, and fewer letters and line feeds the larger the terminal is, with a look at the clock after each, and a long repeat (`CSI n b`) in parts. So a call takes 3 ms and one sequence or line feed at most: 39 ms in the worst case found at 480 x 135, 56 at 640 x 180, 165 at the oddest sizes (docs/Ghostty.md has the figures). Never call `ghostty_terminal_vt_write` elsewhere.
- No thread, no handler of SIGCHLD, no `waitpid` but `reap()`'s, and `aioDisable` before each `close`. Memory that a later step needs is taken before the program starts: nothing may fail once it runs.
- The painter checks everything before it writes a pixel, keeps no pointer into the image, and keeps the functions of the cairo that made its fonts. A row is drawn whole, and nothing of it leaves the row.
- Engine functions start with `gv`, never with `ghostty_`: on macOS the link hides that prefix.
- A primitive fails for misuse and exhaustion, before it changes anything; what the library answers is an answer.

[docs/Ghostty.md](../../docs/Ghostty.md) has the build, the conventions and each primitive with its arguments, answers and failures.
