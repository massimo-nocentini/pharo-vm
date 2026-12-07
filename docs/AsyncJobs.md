# AsyncJobs: long native work off the VM thread

A plugin describes long native work once, as a **step function** over a state it owns; the VM core runs the steps on a pool of threads natively, and in slices on the VM thread on WebAssembly; the image sees one `AsyncJob` per job and keeps running meanwhile.
The ZstdPlugin is the first user (`docs/Zstd.md`): a compression of the 46.8 MB `.sources` keeps a ticker one priority above the caller at 95-100 % of its idle rate, against 17-23 % when the same steps run on the VM thread.

What it is not: a way to call any C function on a thread (that is ThreadedFFI's `TFWorker`), a way for a worker to call the image (a worker's only VM call is the core's signal of one external semaphore), shared-memory threads on WebAssembly, or asynchronous SQLite, file I/O or PCRE2.

| piece | where |
|---|---|
| the C API and the step contract | `include/pharovm/asyncJobs.h` |
| the core: the pool, the slice runner, the completion ring | `src/common/sqAsyncJobs.c`, in libPharoVMCore with `FEATURE_ASYNC_JOBS` (on for every target) |
| the generic primitives | `plugins/AsyncJobsPlugin` (its README lists them) |
| the image's half | the package `AsyncJobs` of `plugins/UtilsPlugin/vm-plugins-primitives.st`, group `Async` (with `Services`); tests in `AsyncTests` |
| the C tests | `tests/async/run-c-tests.sh` |
| the first user | `plugins/ZstdPlugin`, `plugins/ZstdPlugin/zstd.st` |

## The C API

The 15 functions of `include/pharovm/asyncJobs.h` are exported by libPharoVMCore and versioned by `async_protocol()` (1), not by the `interpreterProxy` (`docs/PluginServices.md`): `async_protocol`, `async_owner_new`, `async_owner_shutdown`, `async_submit`, `async_state`, `async_cancel`, `async_finished_state`, `async_discard`, `async_next_finished`, `async_configure`, `async_info`, `async_run_slice`, `async_pending`, `async_now_ns`, `async_call_masked`.
A plugin that calls them links libPharoVMCore, and does not load on a VM without them.

**The step contract** (the plugin author's; the header's comment is the reference):

1. Do bounded work, then return: about 1 MiB of input natively, 256 KiB on WebAssembly (zstd: 128 KiB from level 16 on). On a pool thread the core calls the steps again until DONE, a negative answer or a cancel; in the slice runner it starts no step after the slice's deadline.
2. Never block on the image, wait for another job, submit, discard, or call the `interpreterProxy`: touch only the C memory the state owns. The VM-thread-only functions refuse other threads (`ASYNC_E_THREAD`).
3. Read everything needed before answering: once a step answers DONE or a negative code, the VM thread may release the state.
4. Cancel cooperatively: poll `async_cancelled(ctx)` in long loops.
5. `release` runs on the VM thread, never during a step of the job: it frees plain memory only and calls no `async_*` (zstd frees a context that has workers in a last job of its stream instead, on the pool).
6. A library thread pool created on the VM thread is created inside `async_call_masked`, so that its threads do not take the image's asynchronous signals.

**Owners, lanes, ids.** An owner is one plugin load (`async_owner_new`, which also records the VM thread); `async_owner_shutdown` cancels all its jobs, waits until none of its steps runs (21.7 ms with 4 running jobs, where waiting for them to finish took 1,917 ms) and releases every state.
Jobs of one owner with the same non-zero lane run one at a time in submit order (every zstd stream is a lane).
Ids are the packed scheme of `docs/PluginServices.md`; at most 65,536 jobs exist at once, finished ones not yet discarded included (`ASYNC_E_LIMIT`).

**The pool.** `min(4, CPUs)` threads by default, settable from 0 to 64 (`async_configure`), never shrinking while jobs run; 4 MiB stacks, asynchronous signals blocked, named `pharo-async-N`; the most recently idle thread is woken first, and signalled after the unlock.
On completion the core appends `{clientKey, state, value}` to the completion ring and signals the **one** external semaphore that the image registered for the pool, when the ring goes from empty to non-empty: the image drains it until `async_next_finished` answers 0 before it waits again.
After `fork()`, the child marks the parent's queued and running jobs FAILED (`ASYNC_E_NORUNNER`) and runs new ones on new threads.
On Windows the pool runs on winpthreads (MSYS2's, which `cmake/Windows.cmake` links; `FEATURE_LIB_PTHREADW32` stays off), its threads are named with `SetThreadDescription`, and there is no fork handler.

**Slices.** `async_run_slice(budgetNs)` runs steps on the calling thread until the budget is spent.
On WebAssembly `vm_resume()` calls it after each slice of the VM: with the whole slice (20 ms) when the image sleeps, a quarter of it after a busy slice; so a `vm_resume()` lasts at most the slice, the share and one step (zstd's worst step 28 ms, 13 ms with 256 KiB steps), far below the page's 3 s Stop watchdog.
Natively with `AsyncJobs threads: 0` a stepper process of the image (at `userBackgroundPriority`) does the same, 20 ms at a time.

**The external semaphore table.** A pool thread signals while the image may grow the table (primitive 49): `ioSetMaxExtSemTableSize` takes the table's lock with the asynchronous signals blocked around its `realloc`, and every unlocked access goes through atomic helpers, so that no signal is written into a freed table and none is lost (`tests/semtable`, under TSan, ASan and malloc in signal handlers; `tests/semtable/smoke` on a real VM).

## The image: `AsyncJobs`

```smalltalk
AsyncJobs isAvailable.                  "the VM has the AsyncJobsPlugin"
AsyncJobs threads.                      "min(4, CPUs) natively; 0 on WebAssembly"
AsyncJobs threads: 0.                   "slice mode: the image's stepper runs the steps"
AsyncJobs info.                         "#queued #running #finished #submitted #completed ... #jobs #held"
(AsyncJobs probe: #spin arg: 2000) wait.
(Zstd compressAsync: bytes level: 19) whenDone: [ :job | ... job result ... ].
```

`AsyncJob`: `wait`, `value`, `waitTimeout:`, `result`, `cancel`, `state`, `isDone`, `progress`, `whenDone:`, `discard`.
Errors: `AsyncJobError` and its subclasses `AsyncJobFailed` (`code`, with the plugin's text for it), `AsyncJobCancelled`, `AsyncJobStale`, `AsyncJobsLimit`, `AsyncJobsUnavailable`; a refused wait signals the shared `VMWaitInCallback`.
The README of vm-plugins-primitives.st (AsyncJobs) has the owner's protocol for a plugin's Smalltalk side (`newJobFor:`, `submitWith:`, `collectAsyncJob:`, `errorTextFor:`).

## Semantics

- **Errors.** A negative step answer makes the job FAILED: `AsyncJobFailed` is signalled in the process that calls `wait` or `result`, never in the dispatcher. A cancel ends the job CANCELLED if its step saw it, else DONE or FAILED as it ended; every job reports exactly once.
- **The dispatcher.** One process at `Processor lowIOPriority` drains the ring, stores each job's end, wakes its waiters, forks its `whenDone:` blocks (at the priority of the process that registered them) and removes its key, so that 10,000 pipelined jobs leave the tables empty. It runs no user code and signals no job's error. A job the image collected before its record came is discarded. `wait` and `waitTimeout:` start a dispatcher too, not only submits; a wait inside the dispatcher signals `AsyncJobError`.
- **Waiting.** Several processes may wait for one job, and a terminated waiter cancels nothing. Natively a process may wait anywhere, inside an FFI callback or a callback of the kit too. On WebAssembly a wait inside an FFI callback signals `VMWaitInCallback` (`VMServices mayWait`, global to the VM: `docs/PluginServices.md`), and no job progresses while any callback runs, since the steps run in `vm_resume()`.
- **Termination.** A job submitted by a synchronous facade (`Zstd compress:`, `decompress:maxSize:`, `ZstdWriteStream>>#close`) is cancelled and discarded in the facade's `ifCurtailed:` when its caller unwinds or is terminated. A job the user holds (`...Async:`, `newJobFor:`) is the user's: a terminated waiter does not cancel it, and an orphan is discarded when its record arrives.
- **Unload.** `shutdownModule` shuts the owner down: its jobs come back CANCELLED with the value -4 (`ASYNC_E_CLOSING`), their ids answer not found.
- **Save and restart.** `AsyncJobs` is a system class of the SessionManager. A save while jobs run needs nothing (their inputs and outputs are C memory; a save with a running job took 432 ms). At a resuming start a new pool semaphore is registered, the pool reconfigured, the dispatcher and the stepper restarted, and the jobs of the earlier session are stale: their waiters get `AsyncJobStale`. On WebAssembly a save reaches IndexedDB only when the worker returns to its host, 0.5 s after the VM goes idle (`docs/WebAssembly.md`): a save inside a long primitive is on disk only when the primitive ends.
- **Memory.** Inputs are copied at most 1 MiB at a time (0.6 ms per MiB on the VM thread), outputs into objects that the image allocated; the primitives allocate nothing in object memory. Each plugin keeps a budget of the C memory it holds: 2 GiB natively, 256 MiB on WebAssembly (`PrimErrLimitExceeded` or the plugin's own code beyond it; zstd's budget and its known undercount are in `docs/Zstd.md`).
- **Older VMs.** A plugin that calls `async_*` does not load on a VM without them; the image reports it unavailable. The plugins ship in the zip of their VM.
- **Exclusive with callbacks.** A future asynchronous SQLite statement would run on a pool thread, where the callback kit answers `CBK_WRONG_THREAD` (rule R-K8 of `docs/CallbackKit.md`): such a statement could use no Smalltalk function, collation, authorizer or progress block. Only the VM thread runs the kit's operations.

## Measurements: gate G-A

Gate G-A of the Phase 2 specification (3.7) measured the jobs through zstd on the 46.8 MB `.sources` of Pharo 15, natively (CoInterpreter, Linux x86_64, 5 idle cores and 2), three runs each, every result compared with the same code under `AsyncJobs threads: 0`:

| | the pool | threshold | |
|---|---|---|---|
| M1 a 1 ms ticker one priority above the caller during `Zstd compress: sources level: 3` | 94.6-100.3 % of idle (slice mode: 17-23 %) | ≥ 90 % | pass |
| M2 a 200 ms CPU-bound loop beside the compression | loop 1.04-1.10x, compression 0.95-1.02x of solo (slice mode doubles the compression) | ≤ 1.10x and ≤ 1.15x | pass |
| M3 the compression against zstd alone in C | 1.10-1.12x | ≤ 1.15x | pass |
| M3 the round trip of one job | 13-21 µs | ≤ 25 µs | pass |
| M3 10,000 jobs in flight | **5.6-7.4 µs per job** | ≤ 3 µs | **missed, accepted** |
| M4 the VM thread during the compression | 15-21 ms in all, the longest call 1.49-1.71 ms | ≤ 40 ms, none > 2 ms | pass |
| M5 the ticker during a one-shot decompression of a 47 MB answer | **84-91 % after M1-M4, 40-43 % cold** | ≥ 90 % | **missed, accepted** |
| M6 `workers: 4`, and M1 on 2 cores | 89-97 %; on 2 cores the median 86.8-88 % | ≥ 75 %; ≥ 80 % | pass |

The user accepted the gate on 2026-12-06 with its two misses:

- **M3 pipelined.** The submit primitive itself takes 2.4-3.3 µs per job; the image's `AsyncJobs` adds about 3 µs (the `AsyncJob`, its registration, its delivery). For zstd's jobs of 1 MiB (about 4 ms of work) that is 0.15 %; a future user with jobs of a few µs would need a batched submit or a leaner registry in `AsyncJobs`.
- **M5.** The decompression itself keeps the ticker at 97-100 % when its output is read into one buffer (`readInto:startingAt:count:`); what costs is the allocation of the 47 MB answer on the VM thread, and the global GC it starts. `docs/Zstd.md` has the numbers.

So the pool is the default, and zstd's `workers:` stays 0 by default.
The full tables are in `plugins/ZstdPlugin/README.md`; zstd.st's `scripts/gate-ga.st` runs the gate.

## Tests

- `tests/async/run-c-tests.sh`: the lanes `unit` (clang and gcc, `-Werror`, and the slice runner alone), `asan`, `tsan` (and a 10 s soak of 8 submitters against 4 workers), `stress` (owner shutdowns with 64 running and 1000 queued jobs), `fork`, `signals`, `forksig`, `forkprep`, `wasm` (emcc, node), `cross-win` (compile only) and `semtable`; its header says what each checks.
- `tests/async/ci-load.st`: the CI's load probe (`AsyncJobsPlugin 1.0 threads <N> ok`); `tests/async/latency.st`: the round trip and the throughput of the probe jobs; `tests/async/restart.st`: a save while a job runs and the restart.
- vm-plugins-primitives.st's `AsyncJobs-Tests`; WebAssembly lane 89 (`tests/wasm/lanes/89-async.sh`).
- CI (`.github/workflows/build.yml`): the C tests on Linux and macOS (`fork()` and POSIX signals are not on Windows) and the load probe on every native zip; on Windows the exports of libPharoVMCore and its winpthreads.
