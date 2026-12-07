# Zstd: zstd 1.6.0 on the asynchronous jobs

The ZstdPlugin (`plugins/ZstdPlugin`) gives Pharo 12 to 15 (64-bit) zstd 1.6.0, compression and decompression, and is the first user of the asynchronous jobs of the VM core (`include/pharovm/asyncJobs.h`, the AsyncJobsPlugin).
Inputs of at most 256 KiB are one synchronous primitive; larger ones are cut into jobs of 1 MiB that run on the core's pool of threads natively, and in `vm_resume()` after each slice on WebAssembly, while the image keeps running.
The Smalltalk side is the package `Zstd` of the submodule `plugins/ZstdPlugin/zstd.st` (`Zstd compress:level:`, `Zstd decompress:maxSize:`, the `...Async:` forms, `ZstdWriteStream`, `ZstdReadStream`).

The primitives, the streams, the unloading and the tests are described in `plugins/ZstdPlugin/README.md`, and the whole Smalltalk API in the README of zstd.st; this page summarises the API, the budget of held C memory, and the gate that decided the design with what it left open. The jobs themselves are `docs/AsyncJobs.md`.

## API

```smalltalk
compressed := Zstd compress: bytes.                       "level 3"
compressed := Zstd compress: bytes level: 19 workers: 4.   "with zstd's own threads (natively)"
bytes := Zstd decompress: compressed maxSize: 100 * 1024 * 1024.   "the cap is mandatory"
job := Zstd compressAsync: bytes level: 3.                 "an AsyncJob; job wait, job whenDone: [ :done | done result ]"
job := Zstd decompressAsync: compressed maxSize: 1 << 30.
(ZstdWriteStream on: aBinaryWriteStream) level: 3; workers: 0; checksum: true; nextPutAll: bytes; close.
(ZstdReadStream on: aBinaryReadStream maxSize: 1 << 30) upToEnd.
bytes zstdCompressed. bytes zstdCompressedLevel: 9. compressed zstdDecompressedMaxSize: 1 << 30.
Zstd isAvailable. Zstd version. Zstd maxWorkers. Zstd info.
```

- Inputs of at most 256 KiB (and decompressions whose frames declare at most 1 MiB) are one synchronous primitive; larger ones are cut into chunks of 1 MiB, each worked on by one job of a zstd stream, and **the caller waits while the image does not**.
- The synchronous forms (`compress:...`, `decompress:maxSize:`, `ZstdWriteStream>>#close`, the reads of `ZstdReadStream`) cancel and discard their jobs and free their stream when their caller unwinds or is terminated; the jobs of the `...Async:` forms are the caller's.
- `workers:` is 0 by default (at most `Zstd maxWorkers`: min(4, CPUs) natively, 0 on WebAssembly); the frames made with workers differ from those made without, and both decompress to the same bytes.
- Errors: `ZstdError` (`code`: zstd's -1001 .. -1999, the plugin's -2001 output above the cap, -2002 the budget, -2003 no C memory, -2004 a truncated frame, -2005 a broken stream) and its subclasses `ZstdLimitExceeded`, `ZstdUnavailable` (no plugin), `ZstdStale` (a stream or a wait of an earlier session); the `...Async:` forms signal `AsyncJobFailed` with the same codes, and `AsyncJobStale`.
- zstd is BSD-3-Clause (the BSD option of its dual licence): `LICENSE.zstd-plugin` next to the plugin natively (in `Contents/Resources` on macOS), `THIRD-PARTY-NOTICES.txt` on WebAssembly.

## The budget of held C memory

Every byte the plugin holds in C counts against one budget shared by all its streams: inputs not yet worked on, outputs not yet taken, and zstd's contexts.
It is 2 GiB natively and 256 MiB on WebAssembly (`Zstd info at: #budget`).
A submit beyond it fails (`ZstdError` -2002, not the jobs' `AsyncJobsLimit`), and so does a step that would pass it.

- A context without workers is counted as zstd measures it after each step (`ZSTD_sizeof_CCtx`, `ZSTD_sizeof_DCtx`); a decompressor holds up to its window, 2^`windowLogMax` (27 unless lowered), and about 128 KiB.
- A compressor with workers cannot be measured while zstd's workers reset their contexts, so it reserves zstd's estimate when it is made: `ZSTD_estimateCStreamSize_usingCParams` of the level's parameters for the pledged size (or `ZSTD_estimateCStreamSize(level)` when the size is unknown), once per worker and once for itself. Level 22 with 2 workers for 300 KiB so counts some 31 MB, not the 2.6 GB of an unknown size. When the budget cannot hold the reservation, the stream's first step fails its job with -2002 before zstd allocates.
- **Known undercount (decision D6, documented, to be fixed later).** zstd 1.6.0 has no estimate for its multithreaded compressor (`ZSTD_estimateCStreamSize_usingCCtxParams` refuses `nbWorkers > 0`), and the per-worker estimate misses zstdmt's own buffers: at level 3 with 1 to 4 workers a compressor really holds 43-98 MB while 7-18 MB are counted (0.11-0.99 of the real size over levels 1-9). So natively, with `workers:`, the plugin can hold more C memory than its budget says; WebAssembly has no workers and is not affected. Until it is fixed, size the compressions with workers that run at once by the real figures above, not by `Zstd info at: #heldBytes`.
- The output of an `...Async:` form stays in C until its result is collected, so it counts in full; the synchronous forms move their output into the image past 64 MiB.

## Gate G-A: accepted on 2026-12-06, with two misses

Gate G-A (the Phase 2 specification, 3.7) measured the asynchronous jobs through zstd on the 46.8 MB `.sources` of Pharo 15, with a ticker (a process one priority above the caller, waiting on 1 ms Delays) as the measure of how much the image keeps running.
The full tables, the setup (CoInterpreter, Linux x86_64, 5 idle cores and 2) and the reruns are in `plugins/ZstdPlugin/README.md` (Measurements: gate G-A); zstd.st's `scripts/gate-ga.st` runs it.

What passed: M1 (the ticker during a compression at level 3: 94.6-100.3 %, against at least 90 %), M2 (a CPU-bound loop beside a compression: 1.04-1.10x, the compression 0.95-1.02x; slice mode doubles the compression), M3's compression time (1.10-1.12x of the C benchmark, at most 1.15x) and round trip of one job (13-21 µs, at most 25), M4 (the VM thread held 15-21 ms in all during a compression, the longest call 1.49-1.71 ms, at most 40 and 2 ms) and M6 (with 4 zstd workers 89-97 %, at least 75 %; on 2 cores the median 86.8-88 %, at least 80 %).
So the pool is the default (`AsyncJobs threads` = min(4, CPUs)), and `workers:` stays 0 by default.

The user accepted the gate on 2026-12-06 with these two misses, which stay as they are:

- **M3 pipelined: 5.6-7.4 µs per job, against at most 3 µs.**
  10,000 jobs in flight cost 6.12 / 5.82 / 6.07 µs per job with the probe jobs and 5.79 / 5.65 / 5.61 with zstd's in the first run (6.6-7.4 in workflow 3's rerun, 6.1-7.1 in workflow 4's).
  The bare submit primitive takes 2.4-3.3 µs per job on that host, and the image's `AsyncJobs` adds about 3 µs: an `AsyncJob`, its registration under a Mutex in a WeakValueDictionary and the table of ids, and the delivery by the dispatcher.
  It does not matter for zstd, whose jobs are 1 MiB, about 4 ms of work each (6 µs is 0.15 %), and M3's compression time passes; it would matter to a future user with jobs of a few µs, for whom the remedy is in `AsyncJobs` (a batched submit, a leaner registry), not in zstd.
- **M5: the one-shot decompression of a 47 MB answer, 84-91 % after M1-M4 and 40-43 % cold, against at least 90 %.**
  - After M1-M4 (old space already grown): `Zstd decompress:maxSize:` 86.6 / 85.0 / 83.5 % (88.5-90.6 % in workflow 4's rerun), `(ZstdReadStream on:maxSize:) upToEnd` 90.7 / 88.9 / 87.1 % (85.5-90.3 %).
  - Cold: the first call in a fresh image keeps the ticker at 41-42 % (208-215 ms instead of 96-113 for calls 2 and 3; workflow 3's run: 39-42 %, 202-208 ms instead of 91-109), because allocating the 47 MB answer grows old space and runs a global GC on the VM thread.
    With pharo-12's GC policy, and with option C, the policy the user chose (pharo-12-gc), a global GC gives that space back, so every one-shot call that follows a global GC is cold: 40-43 % (measured with two `Smalltalk garbageCollect` before each call; only the zstd branch's own policy, 80e5b567a, kept the space, where calls 2 and 3 were 79-91 %).
  - The cause is the allocation of the answer itself, not the jobs: the same decompression read with `readInto:startingAt:count:` 1 MiB at a time into one buffer keeps the ticker at 97-100 % and takes 53-59 ms.
    So for very large outputs read the stream into a buffer of your own instead of asking for one answer (the README of zstd.st says so too).

## WebAssembly

The plugin is built into both WebAssembly VMs (`FEATURE_PLUGIN_ZSTD`, on by default, needs `FEATURE_ASYNC_JOBS`), with the same API as natively (question Q7, answer (a): compression and decompression).
There is no thread: the steps of the jobs run in `vm_resume()` after each slice of 20 ms, a whole slice while the image sleeps, a quarter of one after a busy slice; there are no zstd workers (`Zstd maxWorkers` is 0), and the budget of held C memory is 256 MiB (2 GiB natively).
It adds 484,433 bytes to `pharo-web.wasm` (121,019 with `gzip -9`) and 492,795 to `pharo.wasm` (125,161), measured on 2026-12-06 against a build with `-DFEATURE_PLUGIN_ZSTD=OFF` (Q7 had estimated +432 KB raw and +119 KB gzipped).

Lane 90 of `make wasm-check` (`tests/wasm/lanes/90-zstd.sh`, `tests/wasm/st/zstd-lane.st`) runs `Zstd-Tests` in the node VM and in pharo-web, round trips, the caps, and 8 MiB with a ticker: on the node VM a compression of 8 MiB at level 3 takes 73-134 ms and the ticker never waits more than 23-45 ms (the bound is 50 ms, two slices and 10), a read of it 1 MiB at a time into one buffer 34-59 ms with gaps of 8-21 ms, while the one-shot decompression's answer of 8 MiB holds the VM thread 158-288 ms at its end (M5 above). The step collects old space before the three calls: with the growth before a global GC of `docs/GC.md`, the one global GC that their allocations start (about 250 ms on node) fell in the read instead (gaps of 175-279 ms); after the collection none of the calls collects (on 2026-12-07 gaps of 29-41 ms in the compression, 20-32 ms in the decompression, 11-15 ms in the read).

zstd's contexts take their memory from the C heap, some 90 MB for a stream at level 19: on WebAssembly the C heap first fills the 360 MiB between new space and old space, and only then grows into the window of old space (`docs/WebAssembly.md`, Memory), so that a suite of large zstd streams and a large image no longer run out of old space together.
