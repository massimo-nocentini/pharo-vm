# Batched cursors: the batch-primitive contract

A plugin that hands the image many results of one source (the rows of a SQLite statement, the matches of a PCRE2 search, the records of a CSV file) answers them **in batches**: one primitive call fills an Array with the next elements and says why it stopped.
One primitive call per element costs 2.1-2.5 µs on Cog and 6.7-9.9 µs on WebAssembly; one call per batch of 256 SQLite rows brings a row to 378 ns on Cog (1,192 on WebAssembly).
This page is the contract for such primitives (Phase 2 specification, 5.2), and the image-side protocol, `nextBatch`, through which lazy.st reads every producer (`LazySequence opening:`, `LazyBatchCursor`).

## The image side: `nextBatch`

A batch source answers:

- `nextBatch`: a non-empty collection of the next elements, or nil at the end.
  A failure is signalled at the call that reaches the failed element: the elements before it come first, in the batch before, and the next `nextBatch` signals.
- `close`: releases the native side; safe to send twice.
- optionally `canSkipFailed` and `skipFailed`: whether a failed element can be passed, and passing it (SimdCSV's bad records; SQLite cannot: a failure resets its statement).

The producers' sources are `SQLiteCursor` (sqlite.st), `SimdCSVReader` (simdcsv.st), `PCRE2MatchCursor` (pcre2.st) and `WebFetchBodyStream`'s chunks and lines (web-fetch.st, through lazy.st's `Lazy-WebFetch`).
None of them depends on lazy.st: lazy.st's producer groups depend on them.

**Batch sizes grow.** A cursor first read by `nextBatch` starts small and doubles up to the producer's cap, so that an early stop (`take: 10`) costs little and a full scan reaches full batches after a few calls:

| producer | first batch | cap | early stop |
|---|---|---|---|
| SQLite (`SQLiteLimits>>firstBatchRows`, `rowsPerBatch`) | 16 rows | 256 rows | `take: 1000`: 0.73 ms against 0.72 for a hand loop (Cog) |
| PCRE2 (`PCRE2MatchCursor`) | 16 matches | 4096 matches | `take: 1000`: 6 calls, 0.30 ms against 0.99 ms for a non-local exit from `matchesIn:do:` (Cog) |
| SimdCSV (`firstBatchBytes`, `batchBytes:`) | 64 KiB | 1 MiB | the first 1,000 records of 25 MB: 0.65 ms instead of 0.89 (Cog) |

A cursor read otherwise (`do:`, `upToEnd`, eager reads) uses full batches from the start: starting small made eager SimdCSV reads of 256 KiB-1 MiB files 2-6 % slower.
lazy.st's `LazyGrowth` is the policy (16, doubling, up to a cap) that a new producer may copy.

**What runs ahead.** Image code that the producer calls while it computes a batch (SQL functions, collations, the authorizer and the progress block of sqlite.st's `Callbacks`, PCRE2's callouts, SimdCSV's converters) runs **when the batch is fetched**, up to one batch ahead of the consumer.
When such a block's error unwinds past the cursor, the elements already in that batch are dropped with the cursor, and a handler inside the consumer's per-element block cannot see the error of a later element.
Who needs element-exact effects sets the batch to one element (`rowsPerBatch: 1`).

## The C side

### Signature

```c
/*  <Name>Primitives class >> primNextBatch: handle into: values max: maxCount
                                limits: limitsWords header: headerWords [op: anOperationOrNil]
    values       an Array (or a ByteArray/WordArray of raw records) of at least maxCount slots,
                 written progressively, bounded by its real size
    maxCount     1 .. the producer's cap
    limitsWords  a WordArray of at least 8, read at entry:
                 [0] byte cap (0: the producer's default)   [1] time slice in ms (0: none)
                 [2] remaining timeout in ms (0: none)       [3] producer-specific
                 [4] the generation the cursor started with (0: no check)
    headerWords  a WordArray of at least 10, written at return:
                 [0] elements written   [1] flags   [2] µs spent in C
                 [3] the AsyncJob id of a WAIT answer   [4..9] producer-specific
    answer       0 END | 1 MORE | 2 INCOMPLETE | 3 WAIT | a negative failure
                 | the operation (anOperationOrNil): a callback is pending */
```

Flags of `[1]`, the bits of SQLite's step header: bit0 the time slice ended the batch, bit1 the byte cap, bit2 `maxCount`, bit3 an element is pending (computed, not written), bit4 the timeout fired, bit5 an allocation stopped the batch.

### Answers

| answer | meaning | the image |
|---|---|---|
| 0 END | no element follows; the native side may already be reset or released | delivers `[0]` elements, then answers nil |
| 1 MORE | the batch is full (`maxCount`, the byte cap, an allocation) | delivers them; the next `nextBatch` calls again |
| 2 INCOMPLETE | the time slice ended the batch | delivers them (possibly none) and calls again, letting other processes run between the calls |
| 3 WAIT | nothing is ready; `[3]` is the id of an `AsyncJob` that ends when it is | `job wait` (the pool's semaphore and the dispatcher, `docs/AsyncJobs.md`), then calls again |
| negative | a failure; the `[0]` elements before it are valid | delivers them, then signals the producer's error at the next `nextBatch` |
| the operation | a callback is pending (`docs/CallbackKit.md`) | evaluates the request's block in the caller and resumes the same operation (`CallbackKitOperation>>#run:`) |

No plugin answers WAIT yet: the first asynchronous producer brings the C header `include/pharovm/batchPrimitive.h` (the answer codes, the flags, the header indices, an inline `sliceOver`), and until then each plugin has its own small copy of these constants.
WebFetch keeps its own semaphore per call: the host signals it on the VM thread, and no pool thread is involved.

### Rules

- **R-B1** A call writes at most `maxCount` elements and at least one when one is available; one element larger than the byte cap comes alone.
- **R-B2** A batch ends **between** elements, so the producer stays resumable: MORE and INCOMPLETE mean "call again", END means that no element follows.
- **R-B3** A failure answers its negative code with the elements before it written and counted in `[0]`; the failed element is never written in part.
- **R-B4** The primitive never calls back and never waits: an asynchronous producer submits a job and answers WAIT with its id; only the core's pool signals from a thread (`docs/PluginServices.md`). The callback kit is the one way back into the image, and its answer is the operation, not a SmallInteger.
- **R-B5** The deadline is the producer's monotonic clock, checked between elements; `[2]` reports the time spent in C. With callbacks two clocks count (`docs/CallbackKit.md`, Time limits): the timeout excludes the time spent in the image, the time slice does not.
- **R-B6** On Emscripten the glue sets `ioHeartbeatPollCountdown = 0` before it answers (`sliceOver`), so that the VM returns to its host soon after a long call.
- **R-B7** Inputs are copied at entry and checked before anything is written; outputs differ from every input.
- **R-B8** A handle of an earlier session is refused (`PrimErrNotFound`, or the producer's stale code).
- **R-B9** No object memory is allocated but the elements written into `values`; when it runs out after at least one element the call answers MORE with flag bit5, before the first it fails with `insufficient object memory` and keeps the element pending.
- **Destinations of a pending operation.** After an answer "callback pending" the destinations of the batch are the operation's `buffers`, whatever the resend passes; after END, MORE, INCOMPLETE or WAIT the next call may bring new ones. A plugin that cannot keep its destinations in the operation refuses a resend whose destinations differ (`PrimErrInappropriate`).

### Today's plugins

| contract | SQLite `primitiveStep` | PCRE2 `primitiveScan`, `primitiveScanCallouts` | SimdCSV |
|---|---|---|---|
| END | 101 DONE | 0 END | the reader's index answers no more input |
| MORE | 100 ROW, -2 NEED_GC | 1 FULL | a batch of built records |
| INCOMPLETE | 100 with flag bit0 | 2 INCOMPLETE | none: index batches are bounded by `batchBytes:` |
| failure after elements | -1, -5, -10, SQLite's codes, with `[0]` rows | PCRE2's negative codes, the matches before valid | the reader's pending error, signalled at the next record |
| callback pending | the op, with an operation (a connection with blocks) | the op (`primitiveScanCallouts`) | none |
| header | `[0]` rows, `[1]` flags, `[2]` µs | the buffer's `[1]` count, `[8]` µs | none (the plugin keeps no state) |

The contracts of each primitive are in `docs/SQLite.md`, `docs/PCRE2.md` and `docs/SimdCSV.md`.

## Measurements (gate G-L)

lazy.st's `LazyProducerBenchmark` (`scripts/producer-bench.sh`) measured the batched producers through lazy sequences on Cog and on the WebAssembly VM of node, over a file database of a million rows and the same rows as 25.4 MB of CSV:

| test | rule | Cog | WebAssembly |
|---|---|---|---|
| T1 a lazy full scan against a hand loop over the same cursor | at most 1.10x | SQLite 1.020, SimdCSV 0.973 | 1.030, 0.931 |
| T2 eager (`rowsOf:`, `upToEnd`, then `select:`) against lazy | lazy at least 1.5x faster (1.15x on WebAssembly) | 3.46x, 2.35x | 2.01x, 1.78x |
| T3 `take: 1000` of a million rows | at most 0.5 ms (2 ms) | **0.732 ms, missed (1.46x)** | **2.64 ms, missed (1.32x)** |
| T4 old space used during a run at 1e6 rows against 1e5 | at most 1.2x or 64 KiB more, no full GC, at most 64 KiB retained | pass (+25,744 bytes, 0 GCs) | pass |
| T5 a failure after 999 rows at 1, 7, 256 and 4096 rows per batch | the 999 rows, then the error | pass | pass |

T3's miss is the cost of the producer's own first rows: a hand loop of `next` over the same cursor takes 0.723 ms (2.56 on WebAssembly) and misses as well.
The user accepted it on 2026-12-05.
Loading lazy.st and the producers' batched cursors changes none of Pharo's eager collection operations: over 150 cells the geometric mean of the paired medians is +0.3 %, and no cell is marked after the decoy reruns (the 2 % rule of the eager regression check).

The tables are in lazy.st's README.
