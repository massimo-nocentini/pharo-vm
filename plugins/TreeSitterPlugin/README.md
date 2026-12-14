# TreeSitterPlugin

The `TreeSitterPlugin` embeds the [tree-sitter](https://github.com/tree-sitter/tree-sitter) `0.27.3` incremental parsing library (ABI 15, min ABI 13) and **16 MIT-licensed C grammars** — including our first-party Pharo Smalltalk + Tonel grammar (`treesitter.st/grammar/`) alongside `json`, `c`, `javascript`, `python`, `html`, `css`, `rust`, `sql`, `toml`, `yaml`, `bash`, `markdown`, `markdown_inline`, `typescript`, and `tsx` — directly into the Pharo VM, both natively (Linux, macOS, Windows external plugin `libTreeSitterPlugin`) and on WebAssembly (Emscripten static builtin plugin `TreeSitterPlugin (i)`).

## Highlights
- **One-shot flat-tape AST parsing** (`primitiveParseOneShot`): iteratively walks the CST via `TSTreeCursor` (never C recursion) and exports a compact 10-word-per-node `Bitmap` tape with byte offsets, `(row, column)` start/end points, symbol & field IDs, node flags, `parentIndex`, and `subtreeEndIndex` for O(1) child/subtree traversal in Pharo.
- **True incremental parsing & editing**: session-nonced 61-bit handles (`>= 2^56`) for `TSParser`, `TSTree`, and `TSQuery`, supporting `ts_tree_edit`, incremental reparse with `oldTree`, `ts_tree_get_changed_ranges`, canonical S-expression export (`ts_node_string`), and `nodeAtByte:` lookup.
- **S-expression queries & built-in syntax highlighting**: compiles queries with exact error-type/byte-offset diagnostics, embeds every pinned grammar's upstream `queries/highlights.scm`, and evaluates `#eq?`, `#not-eq?`, `#any-of?`, `#not-any-of?`, `#match?`, and `#not-match?` predicates natively in C using a bounded linear-time Thompson NFA (immune to ReDoS).
- **Hard VM safety & zero leaks**: installs an intrusive tracking allocator via `ts_set_allocator` combined with cooperative `progress_callback` cancellation (memory budget, wall-clock timeout, step count) and an epoch-guarded emergency `longjmp` safety net for one-shot calls so no malformed or adversarial input can abort or leak inside the VM.

## Layout
- `include/common/tsEngine.h`: C engine boundary (zero VM headers, zero `tree_sitter/api.h`).
- `src/engine/`: pure C11 engine (`tsClock.c`, `tsTrack.c`, `tsTable.c`, `tsLang.c`, `tsRegex.c`, `tsEngine.c`).
- `src/common/TreeSitterPlugin.c`: VM glue (only file including VM headers; 18 primitives, all accessor depth 0).
- `treesitter.st/`: git submodule of [massimo-nocentini/treesitter.st](https://github.com/massimo-nocentini/treesitter.st) containing the Tonel packages `BaselineOfTreeSitter`, `TreeSitter`, and `TreeSitter-Tests`.
- `tests/`: `run-c-tests.sh` (3 lanes: `-O2 -Wall -Wextra -Werror`, ASan+UBSan+LSan, dynamic symbol hygiene), `ci-load.st` (standalone CI probe), `load-treesitter.st`, and `run-st-tests.sh`.

## Tests
- C engine + ASan/UBSan + symbol hygiene:
  `bash plugins/TreeSitterPlugin/tests/run-c-tests.sh build/stack-llvm-jit-aot`
- Standalone VM probe:
  `<vm> --headless <image> st --quit plugins/TreeSitterPlugin/tests/ci-load.st`
- Smalltalk SUnit suite (`TreeSitter-Tests`):
  `bash plugins/TreeSitterPlugin/tests/run-st-tests.sh <vm> <image>`
- WebAssembly lane:
  `bash tests/wasm/run-lanes.sh 94-treesitter`

See [docs/TreeSitter.md](../../docs/TreeSitter.md) for the complete primitive contract, tape/capture layouts, pinned versions, and licences.
