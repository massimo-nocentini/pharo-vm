# ZstdPlugin

zstd 1.6.0 compression for the image, the first user of the asynchronous jobs of the VM core (`include/pharovm/asyncJobs.h`, the AsyncJobsPlugin). Hand-written C, protocol 1, `'ZstdPlugin 1.0'`; natively the external plugin `libZstdPlugin`, which links libPharoVMCore for the `async_*` functions (a VM without them does not load it), a builtin plugin on Emscripten. Built with `FEATURE_PLUGIN_ZSTD` (ON by default on 64-bit targets with `FEATURE_ASYNC_JOBS`). Its Smalltalk side is zstd.st (below).

zstd comes from `cmake/zstd.cmake`: the archive that the cairo stack pins (`cmake/cairo-stack/pins.txt`, the line `zstd 1.6.0 ...`; configure stops when the two pins differ), its SHA256 checked whatever its origin (`WASM_DEPS_DIR`, `<build>/downloads`, or GitHub), compiled from the C files of `lib/common`, `lib/compress` and `lib/decompress` into the static library `pharo_zstd`, hidden (the plugin exports no `ZSTD_` symbol), `-O3`, without the legacy formats; multithreaded natively, the x86-64 assembly of the Huffman decoder on x86-64 Linux and macOS. The licence (BSD-3-Clause, zstd's `LICENSE`) is copied next to the plugin as `LICENSE.zstd-plugin` natively, and goes into `THIRD-PARTY-NOTICES.txt` on Emscripten.

## Layout

- `src/common/ZstdPlugin.c`, the glue: reads the arguments of a primitive, calls the engine, answers or fails.
- `src/engine/zsEngine.c` and `include/common/zsEngine.h`, the engine: zstd behind calls that know nothing of the VM, the step functions of the streams' jobs, zstd's thread pool. Its functions are hidden.
- `zstd.st/`: the submodule of the Smalltalk code.

**The Smalltalk code** is the repository `zstd.st` ([massimo-nocentini/zstd.st](https://github.com/massimo-nocentini/zstd.st)), the submodule `plugins/ZstdPlugin/zstd.st` (`git submodule update --init plugins/ZstdPlugin/zstd.st`): the Tonel packages `Zstd` (the facade `Zstd`: `compress:`, `compress:level:`, `compress:level:workers:`, `decompress:maxSize:`, `compressAsync:level:`, `decompressAsync:maxSize:`; `ZstdWriteStream`, `ZstdReadStream`; `ByteArray>>zstdCompressed`, `zstdCompressedLevel:`, `zstdDecompressedMaxSize:`), `Zstd-Tests` and `Zstd-Benchmarks`, which Metacello loads with `BaselineOfZstd`. It needs the group `Async` of vm-plugins-primitives.st (`AsyncJobs`, the image's half of the jobs): `tests/load-zstd.st` loads that group from the submodule `plugins/UtilsPlugin/vm-plugins-primitives.st` and locks it there, then loads zstd.st from its submodule and checks the load (a round trip, synchronous and by the jobs; no undeclared variable; zstd prefixes on every extension). `sh plugins/ZstdPlugin/tests/run-st-tests.sh <vm-dir> <image>` loads them into a copy of a Pharo 12 to 15 image and runs `Zstd-Tests` (`ZSTD_EXPECT_PLUGIN=no` with a VM that has no plugin); its header lists the environment variables.

## Primitives

The receiver is `ZstdPrimitives class`. `from` and `to` are 1-based and inclusive (`to = from - 1` for nothing). Sources are a `ByteArray` or a `ByteString`, destinations a writable `ByteArray`, those classes exactly (a `ByteSymbol`, a `WordArray`, a subclass: `bad argument`).

| primitive | arguments | answers |
|---|---|---|
| `primitiveInfo` | | an Array: protocol (1), `'ZstdPlugin 1.0'`, `ZSTD_versionNumber()` (10600), min level (-131072), max level (22), default level (3), max workers (min(4, CPUs); 0 on Emscripten), held bytes, the budget of held bytes (2 GiB natively, 256 MiB on Emscripten), open streams, the largest synchronous input (256 KiB), the step unit (1 MiB natively, 256 KiB on Emscripten) |
| `primitiveCompressBound` | n | the largest compressed size of n bytes |
| `primitiveCompress` | src, from, to (at most 256 KiB), level, dst | one frame (with its content size and a checksum) written at dst's start: its size, or a negative code (a dst too small: zstd's `dstSize_tooSmall`) |
| `primitiveDecompress` | src, from, to (at most 256 KiB), dst | every frame decompressed at dst's start, whose size is the cap: the size, or a negative code (-2001 when dst is too small) |
| `primitiveContentSize` | src, from, to | the decompressed size that the frames declare, -1 when one does not say, or a negative code |
| `primitiveCompressorNew` | level, workers (0 .. max workers), checksum (a Boolean), pledged size (-1 unknown) | a stream's handle |
| `primitiveDecompressorNew` | the output cap (mandatory), windowLogMax (0 for 27, or 10 .. 27) | a stream's handle |
| `primitiveStreamSubmit` | handle, src, from, to (at most 1 MiB, copied), end (a Boolean: the last input), key | the id of the job that works on it, an `AsyncJob` of the image whose record carries the key |
| `primitiveStreamOutputSize` | handle | the bytes made and not taken |
| `primitiveStreamTake` | handle, dst, index, and optionally count | copies (and frees) as many of them as fit into dst from index on, at most count when given (so that a large output goes straight into the image's answer a bounded piece at a time): the count |
| `primitiveStreamFree` | handle | true: cancels the stream's jobs and frees it |
| `primitiveErrorName` | a negative code | a String |

Failures: `bad number of arguments`, `bad argument` (a class, a range, a level, a size), `no modification` (a read-only destination), `not found` (a stale or unknown handle), `resource limit exceeded` (too many streams or jobs), `insufficient C memory` (no C memory, or the budget of held memory), `inappropriate operation` (a stream that took its last input already, or whose earlier job failed or was cancelled; the plugin being unloaded), `operation failed` (no thread could run a job), `insufficient object memory` (the two primitives that allocate).

The errors of zstd and of the data (a corrupt frame, a cap exceeded, a truncated input) are not failures: the synchronous primitives answer them as negative codes, and a FAILED job carries one as its value. Codes: -1 .. -6 the asynchronous jobs' (`ASYNC_E_*`), -1001 .. -1999 zstd's (-1000 - its `ZSTD_ErrorCode`), -2001 .. the plugin's: -2001 output above the cap, -2002 the budget, -2003 no C memory, -2004 truncated (a decompressor's input ended inside a frame), -2005 broken (an earlier job of the stream failed or was cancelled). `primitiveErrorName` names each.

Only `primitiveInfo` and `primitiveErrorName` allocate in object memory.

## Streams

A stream takes its input in chunks of at most 1 MiB, each copied at the submit and worked on by one job of the asynchronous jobs; the jobs of a stream run one at a time, in submit order (their lane is the stream's handle), natively on the core's pool, on Emscripten in `vm_resume()` (and natively with `AsyncJobs threads: 0` in the image's stepper). A step works on at most one unit of input (1 MiB natively, 256 KiB on Emscripten, 128 KiB from level 16 on) or makes at most one window of output (decompression), so a cancel is seen within one step and a slice of the runner ends within one step of its deadline. The output goes to the stream's list of chunks, which `primitiveStreamTake` copies into the image's memory: a one-shot decompression of a large input takes its output in pieces, never in one 47 MB copy. A stream's last job takes `end = true`: a compressor ends its frame, a decompressor checks that its input ended at the end of a frame (else -2004). The decompressor stops at its cap (-2001), after at most the cap plus one byte; `windowLogMax` caps the memory a frame may ask for (a larger window: zstd's `frameParameter_windowTooLarge`).

A job that fails or is cancelled breaks its stream: every later job of it fails with -2005, and so does a job that finds that an earlier one ended without its work done (one cancelled while queued). A new submit to a broken stream fails (`inappropriate operation`).

With workers, the compressor's zstd context uses one plugin-wide `ZSTD_threadPool` of max-workers threads, created at the first such stream inside `async_call_masked` (its threads do not take the image's asynchronous signals). The bytes made with workers differ from those made without; both are valid frames.

`primitiveStreamFree` removes the handle at once, cancels the stream's jobs, and frees its zstd context in a last job of its lane, on the pool thread: freeing a context that has zstd workers waits for them (seconds at level 19), which never happens on the VM thread; the plugin discards that job itself (its record, under key 0, is not the image's).

The C memory that the streams hold (inputs not yet worked on, outputs not yet taken, and zstd's contexts) counts against the budget: a submit beyond it fails (`insufficient C memory`, a `ZstdError` in the image, not the jobs' `AsyncJobsLimit`), a step beyond it fails its job with -2002. A context is counted as `ZSTD_sizeof_CCtx`/`ZSTD_sizeof_DCtx` gives it after each step (a decompressor holds up to its window, 2^windowLogMax, and about 128 KiB); a compressor with zstd workers counts zstd's estimate once per worker and once for itself (`ZSTD_estimateCStreamSize_usingCParams` of the level's parameters for the pledged size, `ZSTD_estimateCStreamSize(level)` when the size is unknown), since measuring it would read the contexts zstd's workers are resetting, and reserves it when it is made; when the budget cannot hold it then, its first step reserves it, or fails its job with -2002 before zstd allocates (the image's `AsyncJobFailed` of `compressAsync:...`, the `ZstdError` code of the synchronous forms, as every step beyond the budget). A step that fails (corrupt data, the cap, the budget) frees its stream's context at once, since no step of the broken stream runs again: a broken stream holds only its output until it is freed. A freed stream's last job (its close) frees its context and the output nobody took on the pool's thread; a close that could not be submitted (no C memory, 65,536 jobs) is submitted again by the next call that creates, feeds or frees a stream. A job cancelled while it runs breaks its stream: the next submit fails at once (`inappropriate operation`).

## Unloading

`shutdownModule` shuts the plugin's owner of jobs down (its jobs are cancelled, it waits until none of their steps runs, every job is released and its id answers not found), frees every stream, then frees zstd's thread pool, which joins zstd's threads: their code is in the plugin, which the VM unmaps next. The builtin plugin of the WebAssembly VMs keeps its statics across `unloadModule:`: its next `initialiseModule` moves the 16-bit nonce of the handles on by one (odd) value, so that a handle of the earlier load stays `not found` instead of naming the new stream that takes its slot.

## Tests

- `tests/run-c-tests.sh`: the lanes `zstd` (the engine on the core's pool with clang and gcc, and on the slice runner), `zstd-asan`, `zstd-tsan`, `zstd-fuzz` (libFuzzer), `differential` (against the zstd CLI built from the same tree, both ways), `zstd-unload` (an unload while zstd's workers compress: their threads joined, the library unmapped), `zstd-wasm` (emcc, node) and `glue` (the primitives on a fake VM, shared and builtin); see its header.
- `tests/ci-load.st`: the CI load probe (`ZstdPlugin 1.0 zstd 10600 workers <N> ok`): the info, a synchronous round trip, a streamed one through the jobs, a cap.
- `tests/unload.st`: the unload of the plugin while zstd's workers compress, in the native VM (Linux): the threads named like the VM thread back to their number before the load.
- `tests/run-st-tests.sh` (with `tests/load-zstd.st`): zstd.st's `Zstd-Tests` on a VM and a Pharo 12 to 15 image, then (with the plugin) zstd.st's `scripts/restart.st` twice on a copy of the loaded image, a save and a restart while jobs run, which must print 'Zstd restart ok': 23 tests (round trips at levels 1, 3, 9 and 19 with 0 and 4 workers, below and above 256 KiB, on the pool and in slice mode; caps and a 64 MiB bomb; corrupt and truncated inputs; several frames; the async forms; the streams; a terminated caller leaves no job queued or running and no stream open; a forked caller survives full garbage collections while it waits; jobs made stale signal `ZstdStale`; the unavailable plugin).

## Measurements: gate G-A

The gate of the asynchronous jobs (Phase 2 specification 3.7), run by zstd.st's `scripts/gate-ga.st` (`ZstdBenchmark`).

- **Setup.**
  - Date and machine: 2026-12-06, Linux x86_64, Xeon Gold 6238R.
  - The native VM of this branch, and Pharo 15 with zstd.st loaded.
  - Data: the 46.8 MB `.sources` of Pharo 15. Level 3 gives 7,971,470 bytes, and 7,911,752 with 4 workers.
  - Three runs each. The process was pinned to the idle cores 13,15,17,19,21 of NUMA node 1 (their siblings idle too); the specification's cores 41-49 were busy.
- **The ticker.** It waits 1 ms, one priority above the caller, and ticks about 186 times per 400 ms when the image is idle. Shares below are against that idle rate.

| | the pool (4 threads) | `AsyncJobs threads: 0` (slices) | threshold |
|---|---|---|---|
| M1 ticker during `Zstd compress: sources level: 3` | 95-100 % (188-206 ms) | 17-23 % | ≥ 90 % |
| M2 a 200 ms Smalltalk loop beside it | loop 1.04-1.05x, compression 0.96-1.00x | loop 1.00-1.02x, compression 2.0-2.1x | ≤ 1.10x and ≤ 1.15x |
| M3 compression vs the plugin's zstd alone in C (171-192 ms) | 189-191 ms (≤ 1.12x) | 192-193 ms | ≤ 1.15x |
| M3 one job, round trip (median) | 16-19 µs | 6-7 µs | ≤ 25 µs |
| M3 10,000 jobs in flight | 5.6-6.1 µs/job | 4.3-5.2 (probes) | ≤ 3 µs/job: **missed** |
| M4 the VM thread during the compression | 19.5-21 ms of CPU; 125 calls, 14.3-14.5 ms, the longest 1.5 ms | 192-207 ms | ≤ 40 ms, none > 2 ms |
| M5 ticker during `Zstd decompress: maxSize:`, after M1-M4 | 84-87 % (92-94 ms) | 21-24 % | ≥ 90 %: **missed** |
| M5 the same, cold: M5 alone in a fresh image, its first call | **39-42 %** (202-215 ms); its later calls 78-93 % (91-113 ms) only because a global GC keeps the old space just used (80e5b567a, not in pharo-12); with one more GC before each call, as under pharo-12's policy, every call 40-43 % (205-217 ms) | | ≥ 90 %: **missed** |
| M5 during `(ZstdReadStream on: maxSize:) upToEnd` | 87-91 % (92-99 ms); cold, its first call 84-87 % | 30-33 % | ≥ 90 %: **missed** (median 88.9) |
| M5 the same stream, `readInto:startingAt:count:` 1 MiB at a time into one buffer | 97-100 % (53-54 ms) | 36-38 % | |
| M6 `workers: 4`, ticker | 91-96 % (74-80 ms) | 39-52 % | ≥ 75 % |
| M6 M1 on 2 cores (13,15) | 79-90 %, median 86.8 % | 18-30 % | ≥ 80 % |
| M7 `GZipWriteStream` of the same file | Pharo 15: 19.8 s (it calls no primitive); Pharo 12: 1.9 s through the native ZipPlugin, 19.0 s without | | recorded |

- **M3, 10,000 jobs in flight.** The submit primitive alone takes 2.4-3.3 µs per job here. The image's `AsyncJobs` adds about 3 µs per job (the `AsyncJob`, its registration, its delivery). That is 0.15 % of a zstd job of 1 MiB.
- **M5, the one-shot answers.** The decompression itself keeps the ticker at 97-100 % when its output is read into a buffer. What a one-shot answer adds is the allocation of one 47 MB ByteArray on the VM thread: 9-23 ms, and in some runs a collection of old space of about 100 ms that it starts. That collection always comes with the first such answer of a session: the rows above come from runs where M1-M4 ran first and old space had grown already, which understates the miss. Run alone in a fresh image (`ZSTD_GATE_PARTS=M5`, three launches on the VM of 98590b4ac, 2026-12-06, the same cores), the first one-shot decompression holds the ticker at 73-79 ticks of 185-187 (39-42 %) and takes 202-208 ms, against 91-108 ms for the calls after it; those later calls are warm only because the VM of this branch keeps the old space that a global GC just freed (80e5b567a, VM: a global GC keeps the old space that the program just used): with two `Smalltalk garbageCollect` before each call, which gives the memory back as pharo-12 does, every call is cold (workflow 4, the VM of 2d8b77cef, three launches: 75-81 ticks of 185-187, 40-43 %, 205-217 ms), and so it is on this VM, whose GC policy (option C, `docs/GC.md`, the user's choice) gives the space back at a global GC as pharo-12's does; the first `upToEnd` 157-161 ticks (84-87 %); `readInto:startingAt:count:` 98-100 % from the first call. The M4 row of the decompression shows the same: its first run held the VM thread 137 ms, 122 ms of them in one call (the allocation and its collection), the next ones 23-24 ms.
- **The user accepted the gate on 2026-12-06** with M3's pipelined jobs and M5 as misses (`docs/Zstd.md`, `docs/AsyncJobs.md`). The numbers of each run are in the message of the commit that recorded this table.
