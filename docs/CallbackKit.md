# CallbackKit: Smalltalk blocks called from a plugin's C code

The callback kit lets a library inside a plugin ask the image a question in the middle of a primitive and use the answer at once: a SQL function, aggregate, collation, authorizer or progress handler written as a Smalltalk block (sqlite.st's group `Callbacks`), or a PCRE2 callout (pcre2.st's group `Callouts`).

```smalltalk
db createFunction: 'twice' arguments: 1 do: [ :x | x * 2 ].
db createCollation: 'reversed' do: [ :a :b | (a reversed compare: b reversed) - 2 ].
db rowsOf: 'SELECT twice(x) FROM t ORDER BY name COLLATE reversed'.

hits := 0.
regex := (PCRE2 compile: '\w+(?C1)')
	matchContext: (PCRE2MatchContext new callout: [ :c | hits := hits + 1. #continue ]; yourself);
	yourself.
regex matchesIn: 'ab cd'.	"2 matches; hits = 2"
```

| piece | where |
|---|---|
| the kit: engine side, glue side, the switch, its C tests and rules | `plugins/CallbackKit` (its README: the files, the rules for a plugin author) |
| the test vehicle | `plugins/CallbackKitTestPlugin` |
| the image's half | the package `CallbackKit` of `plugins/UtilsPlugin/vm-plugins-primitives.st`, group `Callbacks` (tests `CallbacksTests`, benchmarks `CallbacksBenchmarks`) |
| the first users | the SQLitePlugin (`docs/SQLite.md`) and sqlite.st's `Callbacks`; the PCRE2Plugin (`docs/PCRE2.md`) and pcre2.st's `Callouts` |

## How it works: one backend, the coroutine

The library call runs on a C stack of its own (the operation's).
When the library calls back, the stack switches back to the primitive, which answers the **operation object** instead of a result; the calling process evaluates the request's block, then gives the answer back with `primCallbackResume: op answer: value` (the lighter resume, two arguments), which switches into the library again.
The block therefore runs **in the caller's process**: its exception handlers, its debugger, its Mutexes and its `terminate` are the caller's, as in a `collect:`.

The switch is TimSort's (`plugins/TimSortPlugin/src/coro`), generalised to a size per stack: hand-written for x86-64 System V and AArch64 with BTI (Linux and macOS), Windows Fibers on x64 and arm64 (the VM thread is converted to a fiber only when `IsThreadAFiber()` is false).
The kit needs **no VM change**: it is a static library linked into each plugin that uses it, which loads on any VM with the 1.15 `interpreterProxy` (`docs/PluginServices.md`).

**Where it is unavailable.** WebAssembly, 32-bit VMs, x86-64 processes with CET user shadow stacks, AArch64 processes with GCS, and any process run with `PHARO_CBK_BACKEND=none` have no backend: every operation fails with `PrimErrUnsupported`, and the image signals `CallbackKitUnavailable` from `createFunction:...`, `createAggregate:...`, `createCollation:do:`, `authorizer:`, `progressEvery:do:` and `callout:` (WebAssembly lane 88 checks it for SQLite's six registrations; no lane runs PCRE2's `callout:` on WebAssembly).
glibc enables shadow stacks only for programs marked for them, so the native hosts affected are rare.
`CallbackKit backendFor: aPrimitivesClass` answers `#coroutine` or `#none`; every native CI job checks `coroutine` (`plugins/CallbackKitTestPlugin/tests/ci-load.st`).

Why only the coroutine in v1: re-entering the interpreter from the callback is 2-3x slower natively (0.68 µs against about 0.25 µs), and it brings hazards the coroutine has not (answers out of order across processes, a caller terminated or rewritten by the debugger while C frames above it are live, the WebAssembly page's 3 s Stop watchdog during a long collation). A re-entry backend is the route to callbacks on WebAssembly, later.

## The image's API

```smalltalk
| op |
op := CallbackKitOperation primitives: CallbackKitTestPrimitives registry: (CallbackKitRegistry with: [ :i | i * i ]).
op run: [ CallbackKitTestPrimitives primCallN: 10 tag: 1 op: op ].    "385"
CallbackKit backendFor: CallbackKitTestPrimitives.                     "#coroutine natively"
CallbackKit infoFor: CallbackKitTestPrimitives.   "#backend #live #maxLive #callbacks #aborts #stacks #layoutVersion #switch"
```

- **`CallbackKitOperation>>#run: aSendBlock`** sends the primitive (with the operation as its last argument); while the primitive answers the operation, it evaluates the pending request's block (`registry at: requestTag`, with the request's values) and resumes; it answers the primitive's result once the library returned. The operation's slots are read by the plugins by index: `id primitives buffers requestTag requestArgs requestSeq answer answerSeq wideProto registry session` (layout version 1, checked at the first use).
- **`CallbackKitRegistry`** holds the blocks by index (C keeps integer tags only); one per library handle (a SQLite connection, a PCRE2 match context).
- **`CallbackKit`** (class side) answers the backend and the counters of a plugin, and is a system class of the SessionManager.
- **Errors**: `CallbackKitError` and its subclasses `CallbackKitAborted` (the operation was closed while its caller was in a block), `CallbackKitBadAnswer` (a block answered a value of a kind the request does not accept), `CallbackKitStale` (a restart), `CallbackKitTooDeep` (a 65th live operation), `CallbackKitUnavailable`, `CallbackKitWrongThread`.

sqlite.st (group `Callbacks`): `createFunction:arguments:do:` (and `...flags: #(deterministic innocuous)`), `createAggregate:arguments:init:step:final:` (and `inverse:`/`value:` for window functions), `createCollation:do:`, `authorizer:`, `progressEvery:do:`, `removeFunction:arguments:`, `removeCollation:`. Functions are `SQLITE_DIRECTONLY` unless `innocuous` is given. An aggregate's accumulators live with the statement's execution, keyed by the group's id that C keeps in `sqlite3_aggregate_context`.
pcre2.st (group `Callouts`): `PCRE2MatchContext>>#callout:`, `PCRE2Options>>#autoCallout:`, `PCRE2Regex>>#callouts`, the `PCRE2Callout` accessors; a block answers `0` or `#continue`, a positive number or `#fail`, a negative number or `#abort`.
Both depend on the kit only from those groups.

## The C side

`plugins/CallbackKit/include/cbk.h` is the engine's side (no VM header): `cbk_call` with values of the kinds `NIL BOOL INT FLOAT UTF8 LATIN1 UCS4 BYTES INTS`, its answers `CBK_OK`, `CBK_ABORT`, `CBK_WRONG_THREAD`, `CBK_TOO_DEEP`, `CBK_BAD_ANSWER`, `CBK_UNAVAILABLE` (2, `CBK_NO_SERVER`, stays reserved for a re-entry backend), `cbk_image_us` (the time spent in the image) and `cbk_epoch`.
`plugins/CallbackKit/include/cbkGlue.h` is the glue's (VM headers): `cbk_init` (from `setInterpreter`: the proxy, the backend, the VM thread), `cbk_run`, `cbk_release`, `cbk_destination`, `cbk_shutdown` (0 while an operation of the plugin is live, so `shutdownModule` refuses the unload), and `CBK_PRIMITIVES`, the three primitives every such plugin exports: `primitiveCallbackClose`, `primitiveCallbackInfo` (`{backend. live ops. 64. callbacks. aborts. {{kind. stack size}...}. layout version. switch}`) and `primitiveCallbackResume`.
A callback-capable primitive takes the operation as its last argument (nil: no kit, the primitive's old path) and has accessor depth 2.
The plugin's README has the shape of such a primitive and what a plugin author must give each kind (`destinationsValid`, `finish`).

### Rules

- **R-K1** No oop and no `firstIndexableField` pointer is kept in C across `cbk_call`: destinations are read again from the operation's `buffers` after every switch.
- **R-K2** Code on an operation's stack calls only proxy functions that cannot run Smalltalk or switch processes (`fetchPointerofObject`, `storePointerofObjectwithValue`, `instantiateClassindexableSize`, `slotSizeOf`, `firstIndexableField`, `floatObjectOf`, `failed`, and the like listed in `cbkGlue.h`); never `signalSemaphoreWithIndex`, a `methodReturn*`, a `pop*` or a `push*`. The code is marked `CBK_KIT_STACK_BEGIN`/`END`, and the rules lane checks it with every function of the file it calls; the assert VM ran every such call (allocations, scavenges and an old-space growth among them) without an assert.
- **R-K3** A request's objects are made in `cbk_call` just before the switch and stored in the operation; `pushRemappableOop` only within one conversion.
- **R-K4** Bytes the library reads during an operation are C memory (PCRE2's subject is copied; SQLite's binds are `SQLITE_TRANSIENT`); nothing is pinned.
- **R-K5** Blocks live in the image's registries; C keeps integer tags.
- **R-K6** A library handle with a live operation is busy: its close, reset, finalize and release are refused (`PrimErrInappropriate`) except through the operation's own close.
- **R-K7** One operation per chain of primitive invocations.
- **R-K8** Only the VM thread runs operations: `cbk_call` from another thread answers `CBK_WRONG_THREAD`.
- **R-K9** At most 64 live operations per plugin copy (the 65th fails with `PrimErrLimitExceeded`, `CallbackKitTooDeep` in the image); ids in the packed scheme of `docs/PluginServices.md`, with a new nonce at each load of the plugin, so that an id saved in an image never names an operation of a later session.

**Numbered requests.** C numbers every request, and a resume whose answer's number is not the pending request's is refused: the Restart of `answerPendingRequest` in the debugger evaluates the block again for the same request, and the Restart of `run:` (or of a frame below it) closes the operation and starts the library call again.

## Semantics

- **Errors.** An exception the block does not handle reaches the caller unchanged, with the block on its stack; Proceed returns into the block. When the caller unwinds before the end (an error handled outside, a non-local return, `terminate`), `run:`'s `ifCurtailed:` closes the operation: the library gets abort answers (SQLite `sqlite3_result_error`, PCRE2 -37 `PCRE2_ERROR_CALLOUT`) and its result is discarded.
- **A collation cannot fail in SQLite**: the kit makes the operation's progress handler stop the statement at its next opcode check and answers 0 to further comparisons; only inside SQLite's sorter, where no opcode runs, it calls `sqlite3_interrupt`, which stops every running statement of the connection.
- **Fetch time.** Functions, collations, the authorizer and the progress block run when a batch of rows is fetched, up to `rowsPerBatch - 1` rows ahead of the consumer (`docs/BatchedCursors.md`). When a block's error unwinds past the cursor, the rows already in that batch are dropped with it; a handler in the consumer's per-row block cannot see a function's error for a later row. Who needs row-exact effects sets `rowsPerBatch: 1`.
- **Nesting.** A block may run any primitive, another operation of the same plugin too (a lookup query inside a SQL function, a regex inside a callout). Each operation has its own stack (SQLite 4 MiB, PCRE2 512 KiB, the test plugin 256 KiB, committed as touched, a guard page, two kept per plugin copy for reuse), up to 64 live operations. SQLite's per-connection deadline state is a stack that each operation saves and restores; a PCRE2 search with callouts has its own match context, match data and JIT stack.
- **One connection, one chain of operations.** sqlite.st holds the connection's Mutex for the whole `run:`: the block's own statements on the same connection work (the Mutex is re-entrant for its owner), another process waits (`busyTimeout`, then `SQLiteBusy #inUse`), so SQLite's nesting stays last-in first-out.
- **Two clocks.** SQLite's and PCRE2's `timeout:` count the library's time only: the time spent in the image (`cbk_image_us`) is excluded. The **time slice** that ends a batch with INCOMPLETE counts wall time, callbacks included, on every target. The progress block runs at most once per 100 ms of SQLite time by default. A PCRE2 search with callouts runs without time windows (a retried window would run the callouts twice): its match limit and its blocks bound it. A pending callback and an INCOMPLETE answer never coincide.
- **Waiting.** The block may wait (natively the VM idles as usual): it runs in the caller.
- **Exclusive with asynchronous jobs.** Only the VM thread runs operations (R-K8): a statement run on the pool of `docs/AsyncJobs.md` (none exists yet) could use no Smalltalk function, collation, authorizer or progress block.
- **Termination.** No process waits inside a callback. Terminating the caller while it evaluates a block unwinds it and closes the operation; a caller held in the debugger holds its operation, and its connection, until resumed or abandoned.
- **Quit.** `SQLite class>>shutDown:` closes every pending operation of a connection first (which aborts the library call), then the connection, so that the WAL is checkpointed; pcre2.st closes its live searches with callouts too.
- **Unload.** Refused while an operation of the plugin copy is live.
- **Save and restart.** A snapshot taken inside a block resumes in the block after the restart, but the operation's C stack is gone: when the block returns, `CallbackKitStale` is signalled in the caller. `CallbackKit`'s startup marks the operations of the earlier session stale, and an id of the earlier session sent to the plugin fails not found, which the image signals as `CallbackKitStale` too.
- **Memory.** A request that finds no room in object memory comes back with the bytes it needs; `run:` collects garbage, grows memory if needed, and resends. No run path of the kit fails a primitive with `PrimErrNoMemory`.

## Measurements: gate G-C

`CallbackKitBenchmark run` (vm-plugins-primitives.st, group `CallbacksBenchmarks`), sqlite.st's `SQLiteCallbackBenchmark` and pcre2.st's callout benchmark, native Cog VM, Pharo 15, pinned to a core whose hyperthread sibling was idle, best of 5, 2026-12-06:

| | measure | threshold | result | |
|---|---|---|---|---|
| T1 | one callback of `[ :i \| i ]` (1,000,000 in one operation of the CallbackKitTestPlugin) | ≤ 350 ns | 224 ns | pass |
| T2 | `SELECT f(x)` over 1e6 rows with `f` = `[ :x \| x * 2 ]`, minus `SELECT x * 2` | ≤ 500 ns per row | 377 ns | pass |
| T3 | `ORDER BY s COLLATE c` of 1e5 random 8-letter rows (about 1.55 million comparisons) | ≤ 0.6 s | **763 ms** | **missed (1.27x), accepted** |
| T4 | `\w+(?C1)` over 1 MB (166,887 callouts), block `[ :c \| 0 ]`, minus the search without a block | ≤ 500 ns per callout | **754-777 ns** | **missed (1.5x), accepted** |
| T4 | pcre2.st's benchmarks without callouts | within 2 % | over 5 link layouts the cell medians -2.2 % to +2.4 %, geometric mean -0.22 % | pass |
| T5 | the correctness matrix, each case in a VM of its own under a 60 s watchdog | no VM exit, no hang | 92 cases of SQLite and the kit (2 skipped by design), 11 of PCRE2's callouts (1 skipped by design), the C lanes | pass |
| T6 | no cost without callbacks: SQLite's eager paths on a connection without blocks | within 2 % | over 6 link layouts the worst cell +2.07 % (`execute:` of 1000 rows x 200), geometric mean +1.37 % | at the level accepted at part 1 (+1.94 % over 11 layouts) |

The lighter resume (two arguments, the destinations kept in the operation) brought T1 from 233 to 224 ns, T2 from 554 to 377 ns per row and T3 from 1,021 to 763 ms.
The safety checks made at every resume (the destinations, the operation's `wideProto`, the LIFO group of SQLite's statements, the request's number) cost about 16-60 ns of that; the user accepted them as they are.
T3 and T4 miss by less than 2x, where the specification's stop rule does not apply; the user accepted both on 2026-12-07.
For a plain `ORDER BY` of many rows a built-in collation, or fetching the rows and sorting them in the image (TimSort's port sorts 1e5 rows in about 0.1 s), stays cheaper than a Smalltalk collation.
Cells of T4's second row and of T6 move by 2-4 % (PCRE2's interpreter and compiler up to ±17 %) with the link layout of the plugin alone, with the same code: they are judged as medians over several layouts (decision D1 of Phase 2).

## Tests

- `plugins/CallbackKit/tests/run-c-tests.sh`: the rules R1-R5 and the lanes `core` (the operation table, ids, numbering, the switch, a 4 MiB stack recursed to 3.5 MiB; once with `PHARO_CBK_BACKEND=none`), `coro` and `coro-asan` (the glue and the test plugin over a fake VM that refuses every proxy call R-K2 forbids on a kit stack), `cross-win` (compile only, `tests/kittest.c` included) and `wasm` (no backend, every operation refused).
- `plugins/CallbackKitTestPlugin/tests/ci-load.st`: the CI's load probe (`CallbackKitTestPlugin coroutine <switch> ok`); `plugins/CallbackKitTestPlugin/tests/kitstack.st`: the kit on a real VM, for the release and the assert VM; `plugins/CallbackKitTestPlugin/probe/probe.st`: the cost of a call.
- vm-plugins-primitives.st's `CallbackKit-Tests`; sqlite.st's `SQLite-Callbacks-Tests`, pcre2.st's `PCRE2-Callouts-Tests`; `tests/callbackkit/restart.st` (a save and a restart inside blocks, run twice on a copy of an image).
- WebAssembly lane 88 (its `callbacks` check): the refusals of SQLite's six registrations.
- CI (`.github/workflows/build.yml`): the rules and the core lane on every native job, the coro lanes on Linux (with coro-asan) and macOS, and the load probe, which must answer `coroutine`, on every native zip.
