# TreeSitterPlugin

`TreeSitterPlugin` provides incremental concrete syntax tree (CST) parsing, flat-tape AST extraction, S-expression structural queries, and out-of-the-box syntax highlighting to Pharo 12–15 VMs on both native 64-bit platforms (Linux, macOS, Windows) and WebAssembly (Emscripten).

## Pinned Dependencies & Licences

Configured by [cmake/tree-sitter.cmake](../cmake/tree-sitter.cmake) and compiled directly into the hidden static library `pharo_tree_sitter` (no upstream Cargo or CMake build is invoked; no patches applied):

| Component | Version | ABI | Licence | Source |
|---|---:|---:|---|---|
| `tree-sitter` runtime | `0.27.3` | 15 (min 13) | MIT | `lib/src/lib.c` |
| `tree-sitter-json` | `0.24.8` | 14 | MIT | `src/parser.c`, `queries/highlights.scm` |
| `tree-sitter-c` | `0.24.2` | 15 | MIT | `src/parser.c`, `queries/highlights.scm` |
| `tree-sitter-javascript` | `0.25.0` | 15 | MIT | `src/parser.c`, `src/scanner.c`, `queries/highlights.scm` |
| `tree-sitter-python` | `0.25.0` | 15 | MIT | `src/parser.c`, `src/scanner.c`, `queries/highlights.scm` |
| `smalltalk` (Pharo Smalltalk + Tonel) | `1.0.0` (first-party) | 15 | MIT | `treesitter.st/grammar/src/parser.c`, `queries/highlights.scm` |
| `tree-sitter-html` | `0.23.2` | 14 | MIT | `src/parser.c`, `src/scanner.c`, `queries/highlights.scm` |
| `tree-sitter-css` | `0.25.0` | 15 | MIT | `src/parser.c`, `src/scanner.c`, `queries/highlights.scm` |
| `tree-sitter-rust` | `0.24.2` | 15 | MIT | `src/parser.c`, `src/scanner.c`, `queries/highlights.scm` |
| `tree-sitter-sql` | `0.3.13-2d088525` | 15 | MIT | `src/parser.c`, `src/scanner.c`, `queries/highlights.scm` |
| `tree-sitter-toml` | `0.7.0` | 14 | MIT | `src/parser.c`, `src/scanner.c`, `queries/highlights.scm` |
| `tree-sitter-yaml` | `0.7.2` | 14 | MIT | `src/parser.c`, `src/scanner.c`, `queries/highlights.scm` |
| `tree-sitter-bash` | `0.25.1` | 15 | MIT | `src/parser.c`, `src/scanner.c`, `queries/highlights.scm` |
| `tree-sitter-markdown` (`markdown`, `markdown_inline`) | `0.5.4` | 15 | MIT | block & inline `parser.c`, `scanner.c`, `highlights.scm` |
| `tree-sitter-typescript` (`typescript`, `tsx`) | `0.23.2` | 14 | MIT | typescript & tsx `parser.c`, `scanner.c`, `highlights.scm` |

All 14 upstream `LICENSE` files are installed next to the plugin natively (`LICENSE.tree-sitter*`, or in `Contents/Resources/` on macOS) and appended automatically to `THIRD-PARTY-NOTICES.txt` on WebAssembly (the first-party `smalltalk` grammar is MIT-licensed in `treesitter.st/LICENSE`).

## Build Options

- `FEATURE_PLUGIN_TREESITTER` (CMake option in [cmake/plugins.cmake](../cmake/plugins.cmake)): `ON` by default on 64-bit targets (both native and Emscripten), refused on 32-bit targets (handles are 61-bit SmallIntegers `>= 2^56`).
- `TREESITTER_SOURCE_DIR`: optional local `tree-sitter 0.27.3` source tree override.
- `WASM_DEPS_DIR`: offline archive cache checked before `<build>/downloads` and GitHub.
- Native shared library symbol hygiene: Linux ELF links with `--exclude-libs,ALL` and macOS links with `-unexported_symbol,_ts_*` / `-unexported_symbol,_tree_sitter_*`, exporting only VM module functions and primitives.

## Primitive Contract (Protocol 1)

Module name: `TreeSitterPlugin` (every primitive has accessor depth `0`).

### Handles & Session Safety
All `TSParser`, `TSTree`, and `TSQuery` handles are 61-bit positive SmallIntegers in `[2^56, 2^57)` encoding kind (`1=parser`, `2=tree`, `3=query`), slot index, and a 44-bit generation nonce seeded from `getThisSessionID()`. Stale handles from saved images, freed handles, cross-kind handles, or forged integers fail with `PrimErrNotFound`.

### Status Codes (Returned in Answer Slot 1)
Bounded engine outcomes are returned as status integers (never VM primitive failures):
`0=OK`, `1=TIMEOUT`, `2=STEP_LIMIT`, `3=MEM_LIMIT`, `4=NODE_LIMIT`, `5=DEPTH_LIMIT`, `6=INPUT_TOO_LARGE`, `7=OUTPUT_TOO_LARGE`, `8=CAPTURE_LIMIT`, `9=QUERY_SYNTAX`, `10=QUERY_NODE_TYPE`, `11=QUERY_FIELD`, `12=QUERY_CAPTURE`, `13=QUERY_STRUCTURE`, `14=QUERY_LANGUAGE`, `15=PARSE_FAILED`.

### Primitives
1. `primitiveInfo` → `{ protocol(1), pluginVersion, abiVersion(15), minAbiVersion(13), platform, languageNames, defaultLimits }`
2. `primitiveStatistics` → `{ liveBytes, peakBytes, allocCount, freeCount, liveParsers, liveTrees, liveQueries, oomTrips, memBudget, timeoutMicros, maxSteps }`
3. `primitiveSetBudgets:timeoutMicros:maxSteps:` → `true` (`0` restores defaults)
4. `primitiveLanguageInfo:` → `{ name, abiVersion, symbolCount, fieldCount, symbolNamesNul, symbolTypes, fieldNamesNul, highlightsQueryBytes }`
5. `primitiveParseOneShot:source:flags:maxNodes:maxDepth:` → `{ status, nodeCount, hasError, tapeBitmapOrNil }` (`flags` bit 0 = `namedOnly`)
6. `primitiveParserNew:` → `parserHandle`
7. `primitiveParserFree:` → `true`
8. `primitiveParserParse:oldTree:source:` → `{ status, treeHandleOr0, hasError, rootDescendantCount }`
9. `primitiveTreeEdit:editWords:` → `true` (`editWords`: 9-word `WordArray`/`Bitmap`: `startByte, oldEndByte, newEndByte, startRow, startCol, oldEndRow, oldEndCol, newEndRow, newEndCol`)
10. `primitiveTreeChangedRanges:newTree:maxRanges:` → `{ status, count, rangesBitmapOrNil }` (6 words/range)
11. `primitiveTreeTape:flags:startByte:endByte:maxNodes:maxDepth:` → `{ status, nodeCount, hasError, tapeBitmapOrNil }`
12. `primitiveTreeSExp:maxBytes:` → `{ status, sexpByteArrayOrNil }`
13. `primitiveTreeNodeAt:startByte:endByte:namedOnly:` → `Bitmap(10)` or `nil`
14. `primitiveTreeFree:` → `true`
15. `primitiveQueryCompile:pattern:` → `{ status, queryHandleOr0, errorOffset, errorType, patternCount, captureNamesNulOrNil }`
16. `primitiveQueryExec:tree:source:startByte:endByte:flags:maxCaptures:` → `{ status, captureCount, didExceedMatchLimit, capturesBitmapOrNil }` (`flags` bit 0 disables C predicate evaluation)
17. `primitiveQueryFree:` → `true`
18. `primitiveFreeAll` → `true`

## Flat Tape & Capture Layouts

### Node Tape (`Bitmap`, 10 × `uint32_t` per node, pre-order DFS)
| Word (1-based) | Field |
|---:|---|
| 1 | `symbolId` (low 16) \| `fieldId << 16` |
| 2 | `flags` (low 16: bit 0 `named`, 1 `error`, 2 `missing`, 3 `extra`, 4 `hasError`, 5 `hasChanges`) \| `depth << 16` |
| 3 | `startByte` |
| 4 | `endByte` |
| 5 | `startRow` (0-based) |
| 6 | `startColumn` (0-based byte column) |
| 7 | `endRow` |
| 8 | `endColumn` |
| 9 | `parentIndex` (0-based, `0xFFFFFFFF` for root) |
| 10 | `subtreeEndIndex` (0-based inclusive index of last descendant) |

### Query Captures (`Bitmap`, 10 × `uint32_t` per capture)
`[1] patternIndex`, `[2] captureIndex`, `[3] symbolId | (nodeFlags << 16)`, `[4] matchId`, `[5] startByte`, `[6] endByte`, `[7] startRow`, `[8] startColumn`, `[9] endRow`, `[10] endColumn`.

## First-Party Pharo Smalltalk & Tonel Grammar

The `smalltalk` grammar (`treesitter.st/grammar/`, ABI 15, MIT, zero external dependencies) is authored in this project specifically for Pharo Smalltalk and Tonel files:

- **Unified entry points**: parses standalone method definitions (unary, binary, keyword headers), bare expression/DoIt scripts, and full Tonel `.st` / `.class.st` / `.extension.st` class, trait, and method definitions.
- **OpalCompiler alignment**: covers Pharo pragmas (`<primitive: ...>`, `<gtInspectorPresentationOrder: ...>`, keyword/unary/binary pragmas), dynamic arrays `{ a. b }`, literal arrays `#(...)` / `#[...]`, cascade chains (`;`), full & clean blocks, temporaries, non-local returns (`^`), pool/class/instance bindings, scaled decimals (`1.5s2`), radix numbers (`16rFF`), float exponents (`1.0e-5`), and string/comment/character literals.
- **Custom C scanner (`scanner.c`)**: resolves Smalltalk lexical ambiguities cleanly (binary selectors vs. unary negative numbers vs. block/temp bar delimiters `|`, literal symbol boundaries, and Tonel method body boundaries).
- **Highlights query (`queries/highlights.scm`)**: embedded at build time into `ts_highlights_gen.h` alongside the 15 upstream language highlight queries.

## Smalltalk Packages (`treesitter.st`)

The Smalltalk packages live in the submodule `plugins/TreeSitterPlugin/treesitter.st` ([massimo-nocentini/treesitter.st](https://github.com/massimo-nocentini/treesitter.st)) and are loaded into the Batteries image (`BaselineOfTreeSitter`, default group = `core`, `search`, `spec`, `tests`):

### 1. `TreeSitter` (Core Bindings)
Wraps all 18 primitives with safe session-checked handles, `useDuring:` lifecycle helpers, UTF-8/Pharo span conversion, and `TSUnavailable` when the plugin is absent:

```smalltalk
"One-shot AST tape"
tape := TSLanguage smalltalk parse: 'add: a to: b ^ a + b' namedOnly: true.
tape root type. "=> 'source_file'"

"Incremental parsing & syntax highlighting"
TSLanguage python newParser useDuring: [ :parser |
    (parser parse: 'MAX = 42', String lf, 'print(MAX)') useDuring: [ :tree |
        (TSQuery highlightsFor: 'python') useDuring: [ :q |
            q executeOn: tree ] ] ].
```

### 2. `TreeSitter-Search` (Structural Search & Find/Replace)
- **Scopes (`TSSearchScope`)**: search across `TSImageScope`, `TSPackageScope`, `TSHierarchyScope`, `TSMethodCollectionScope`, or `TSDirectoryScope` (any of the 16 bundled languages on disk).
- **Engine & Builder (`TSSearchEngine`, `TSQueryBuilder`, `TSSearchPreset`)**: run S-expression structural queries (or built-in presets) with capture extraction and accurate `TSUtf8SpanMapper` byte-to-character span mapping for both `ByteString` and `WideString` sources.
- **Structural Find & Replace (`TSRewriteEngine`, `TSRewritePreview`)**: template-based structural rewriting using `$capture` substitution, overlap detection (`skippedOverlaps`), dry-run previewing, and safe non-overlapping application across methods or files.

### 3. `TreeSitter-Spec` (Spec2 Browsers & Incremental Highlighting)
- **`TSHighlightStyler`**: incremental syntax highlighter backed by a persistent `TSParser` + `TSTree` and `tree edit` / `changedRanges` for responsive highlighting in Pharo text editors across all 16 languages.
- **`TSCodeSearchPresenter`**: interactive structural Code Search & Find/Replace browser combining `TSScopeSelectorPresenter`, `TSQueryEditorPresenter`, `TSMatchesTablePresenter`, `TSCodePreviewPresenter`, and `TSRewriteDiffPresenter`.
- **`TSPlaygroundPresenter` & `TSASTTreePresenter`**: live Tree-sitter CST inspector and query playground (also integrated via inspector extensions on `TSTree`, `TSTape`, `TSQuery`, and `CompiledMethod`).

### 4. `TreeSitter-Tests` (24 SUnit Tests)
- `TreeSitterPluginTest`, `TSSearchEngineTest`, and `TSSpecPresentersTest` — automatically skip with `TSPrimitives isAvailable` when run on a VM without `TreeSitterPlugin`, and all 24 run and pass on native Linux/macOS/Windows and WebAssembly VMs with the plugin.

## Verification

- C engine (strict warnings `-Wall -Wextra -Werror -Wshadow`, ASan + UBSan [+ LSan on Linux], symbol hygiene): `bash plugins/TreeSitterPlugin/tests/run-c-tests.sh` (wired into native Linux & macOS CI)
- Native Pharo probe: `plugins/TreeSitterPlugin/tests/ci-load.st` (wired into native Linux, macOS & Windows CI)
- Native Smalltalk SUnit suite (24 tests, fails on any skip): `bash plugins/TreeSitterPlugin/tests/run-st-tests.sh` (wired into native Linux & macOS CI)
- WebAssembly lane: `bash tests/wasm/run-lanes.sh 94-treesitter` (wired into Wasm CI)
