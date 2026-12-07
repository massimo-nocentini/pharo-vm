# AsyncJobsPlugin

The generic primitives of the asynchronous jobs of the VM core: `include/pharovm/asyncJobs.h` (the C API and the contract of a step function) and `src/common/sqAsyncJobs.c` (a pool of threads natively, the slice runner of `vm_resume()` on Emscripten); `docs/AsyncJobs.md` describes them.

A plugin with jobs of its own (the ZstdPlugin) holds only its submit and collect primitives; the image reaches the pool, the completion ring, the states, the cancels and the discards of every job through this plugin. Its Smalltalk side is the package `AsyncJobs` of `plugins/UtilsPlugin/vm-plugins-primitives.st` (group `Async`, with `VM-Plugins-Services`; tests in the group `AsyncTests`): `AsyncJobs`, `AsyncJob`, `AsyncJobsPrimitives` and their errors. `tests/async/ci-load.st` compiles its own primitive methods, for the VMMaker image, which has not got that package.

| primitive | arguments | answers |
|---|---|---|
| `primitiveInfo` | | an Array: protocol (1), `'AsyncJobsPlugin 1.0'`, mode (1 threads, 2 slices, 3 wasm), threads, max threads, CPUs, queued, running, finished not discarded, submitted total, completed total, semaphore index, ring high-water |
| `primitiveConfigure` | threads (-1..64), semaphore index (-1 or an index) | the threads; -1 leaves a value |
| `primitiveNextFinished` | an Array of 3..3072 slots, a multiple of 3 | n: the triples clientKey, state, value written into its first 3n slots |
| `primitiveState` | id, an Array of 2 or more slots | the state (0 queued, 1 running, 2 done, 3 failed, 4 cancelled); the value and the progress in the Array |
| `primitiveCancel` | id | true, or false when it had finished |
| `primitiveDiscard` | id | true |
| `primitiveRunSlice` | milliseconds (0..10000) | the jobs left runnable (slice mode, `threads: 0`; on Emscripten 0, nothing run: the VM runs them) |
| `primitiveSubmitProbe` | kind, argument, clientKey | the id of a probe job: 0 noop, 1 spin (argument microseconds, in steps of at most 1 ms), 2 sleep (unsupported on Emscripten), 3 fail with the code -argument |

The pool's one external semaphore is signalled when the completion ring goes from empty to non-empty: the image drains it until `primitiveNextFinished` answers 0 before it waits again.

Only `primitiveInfo` allocates in object memory (13 slots and a String); every other result is a SmallInteger, a Boolean, or is written into an Array the image allocated. Unloading the plugin (`shutdownModule`) cancels its probe jobs, waits until none of their steps runs, and releases them; their records come back cancelled with the value -4 (`ASYNC_E_CLOSING`).

Tests: `tests/async/run-c-tests.sh` (the core), `tests/async/ci-load.st` (the CI load probe: `AsyncJobsPlugin 1.0 threads <N> ok`), `tests/async/latency.st` (the round trip and throughput of the probe jobs), the package `AsyncJobs-Tests` of vm-plugins-primitives.st, the wasm lane 89 (`tests/wasm/lanes/89-async.sh`, `tests/wasm/st/async-lane.st`: the probe, `AsyncJobs-Tests` on the node and web VMs, the probes on the runner of `vm_resume()`, the refusal of a wait inside an FFI callback, and how long a `vm_resume()` lasts and what share of the CPU the runner takes), and `tests/async/restart.st` (run twice on a copy of an image with the package `AsyncJobs`: a save while a job runs, then a restart, after which the waiters of the earlier session's jobs get `AsyncJobStale`).
