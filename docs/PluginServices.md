# Plugin services: what a plugin of this VM may use

This page lists the services that the VM gives its plugins beyond the primitives' own arguments, and says where a new one goes.
It is the Phase 2 specification's section 5 (shared machinery) as built: the asynchronous jobs of the VM core (`docs/AsyncJobs.md`), the callback kit (`docs/CallbackKit.md`), the batch-primitive contract (`docs/BatchedCursors.md`), and the conventions that the plugins of Phase 2 share for ids, errors, sessions and termination.

## The rule

- **A function that touches interpreter state goes through `interpreterProxy`**: anything that reads or writes an object, allocates, fails a primitive, or must run on the VM thread.
- **A thread-safe service that touches no object goes in the exports of libPharoVMCore**, with a protocol number of its own that a plugin reads before it relies on it.
- Code that only the plugins share, and that needs no VM state, is a static library linked into each plugin that uses it (the callback kit, TimSort's coroutine switch), not a VM export.

## `interpreterProxy`

- The proxy is version **1.15** (`VM_PROXY_MINOR` 15 in `include/pharovm/common/virtualMachine.h`), as upstream's.
- Six entries come after 1.15's without a bump of the minor version: `ptEnterInterpreterFromCallback`, `ptExitInterpreterToCallback`, `isNonImmediate`, `platformSemaphoreNew`, `scheduleInMainThread` (NULL) and `waitOnExternalSemaphoreIndex`.
  A plugin cannot test for them; none of the plugins of Phase 2 uses them.
- Phase 2 bumps nothing and adds no entry: no feature needed one, and a private 1.16 would collide with an upstream bump.
  A re-entry backend for the callback kit (the route to callbacks on WebAssembly) would need one (`ptCallbackIsInnermost`); that is asked upstream first.
- The callback kit restricts which proxy functions may run on an operation's own C stack (rule R-K2 of `docs/CallbackKit.md`), and its rules lane checks it.

## Exports of libPharoVMCore

| export | protocol | thread | what |
|---|---|---|---|
| `signalSemaphoreWithIndex` | (always there) | any | signals an external semaphore; the only VM function a foreign thread may call |
| `aioEnable`, `aioHandle`, `aioSuspend`, `aioDisable` of `include/pharovm/common/aio.h` | none | VM thread only | calls a C function of the plugin when a descriptor is ready; see below |
| the 15 `async_*` of `include/pharovm/asyncJobs.h` | `async_protocol()` = 1 | as the header says | the asynchronous jobs: owners, submits, states, cancels, the completion ring, the slice runner |

- The `async_*` functions are compiled into the core with `FEATURE_ASYNC_JOBS` (on for every target) and exported with `EXPORT` (Windows: `-export:` directives).
- A plugin that calls them (the AsyncJobsPlugin, the ZstdPlugin) links libPharoVMCore. The plugins load with `RTLD_NOW`, so on an older VM without these functions such a plugin does not load at all, its synchronous primitives included, and the image reports it unavailable (`AsyncJobsUnavailable`, `ZstdUnavailable`).
  The plugins ship in the zip of their VM.
- `include/pharovm/services.h` was not created: this page is enough while the only new exports are those of one header.

### Waiting for a descriptor: aio

A plugin that waits for a socket, a pipe or a terminal needs no thread: aio calls its handler when the descriptor is ready, and the handler signals an external semaphore.
The SocketPlugin and the FilePlugin work this way.

- `aioEnable(fd, clientData, flags)` makes a descriptor known, with nothing armed. With flags 0 aio takes the descriptor over: it makes it non-blocking and has it raise `SIGIO`. With `AIO_EXT` ("external") it changes nothing, and unloading the SocketPlugin (`aioFini`) leaves the descriptor alone: the flag for every plugin but the SocketPlugin.
- `aioHandle(fd, handler, mask)` arms `AIO_R`, `AIO_W` or both (`AIO_X` only adds the error flag of the delivery). It is **cumulative**: the direction that the mask does not name keeps its handler and stays armed. It is **one-shot**: a direction is disarmed before its handler is called, and must be armed again. On Windows a call replaces the one before.
- A hangup or an error that comes alone is delivered to every armed direction. The `read` or `write` that follows says what happened. A descriptor that has hung up stays ready, so a handler that always arms again keeps the VM busy.
- `aioDisable(fd)` forgets the descriptor. Call it **before** `close`: the number may belong to another file right after. It may be called in a handler. A plugin disables all its descriptors in `shutdownModule`, or aio keeps pointers into unloaded code.
- **All of them are for the VM thread only.** The handlers run there too, from the idle process or from the event check of the interpreter, and must not touch objects: they may set C state and call `signalSemaphoreWithIndex`. On macOS `aioHandle` and `aioDisable` may run handlers before they return.
- **A busy image gets its events too**: on Linux and macOS the event check polls at most once per heartbeat (2 ms), so an event takes about 1 ms to reach a waiting process of higher priority; with more than 128 armed descriptors Linux polls less often (1000: every 16 ms), to bound the cost. On Windows and WebAssembly events are delivered only when the image is idle.

Tests: `tests/aio/run.sh` (C) and `tests/aio/aio.st` (sockets of an idle and of a busy image).

## Static libraries for plugins

- **The callback kit** (`plugins/CallbackKit`, `PharoCallbackKit`): position-independent, hidden visibility, linked by `pharo_add_callback_kit(<plugin>)` into the SQLitePlugin, the PCRE2Plugin and the CallbackKitTestPlugin. Each native plugin gets its own copy of the kit's tables and stacks; the builtin plugins of the WebAssembly VMs share one copy, which has no backend. It needs no VM change: the plugins load on any 1.15 VM.
- **TimSort's coroutine switch** (`plugins/TimSortPlugin/src/coro`) stays TimSort's own; the kit's `plugins/CallbackKit/src/coro` is a generalised copy of it.
- No C file is shared between the core and a plugin: the core and a static plugin library cannot share one without a new export. So each module has its own helper for the packed ids below.

## Conventions of the plugins of Phase 2

**Batch primitives.** A plugin that hands the image many results (rows, records, matches) answers them in batches, by one contract with the answers END, MORE, INCOMPLETE, WAIT and "callback pending": `docs/BatchedCursors.md`.

**Ids.** New handle families (asynchronous jobs, the kit's operations) use one packed SmallInteger:

```
(1 << 56) | nonce16 << 40 | generation20 << 20 | index20
```

The nonce is random per process (per load of a plugin, for the kit), the free slots are reused first in, first out, and an id of a released slot, of an earlier load or of an earlier session answers `PrimErrNotFound`.
It is PCRE2's scheme; SQLite keeps its own handles.

**Errors.**

| family | error of a restart (`isFromEarlierSession` true) | other errors |
|---|---|---|
| asynchronous jobs | `AsyncJobStale` | its superclass `AsyncJobError` and the other subclasses: `AsyncJobFailed` (`code`), `AsyncJobCancelled`, `AsyncJobsLimit`, `AsyncJobsUnavailable` |
| callback kit | `CallbackKitStale` | its superclass `CallbackKitError` and the other subclasses: `CallbackKitAborted`, `CallbackKitBadAnswer`, `CallbackKitTooDeep`, `CallbackKitUnavailable`, `CallbackKitWrongThread` |
| SQLite, PCRE2 | `SQLiteClosed` with reason `#restart`; PCRE2 compiles its pattern again silently | their own |

One error and one predicate for a wait that would never end are shared, in the package `VM-Plugins-Services` of `plugins/UtilsPlugin/vm-plugins-primitives.st` (group `Services`):

- `VMServices mayWait` answers whether a process may block now.
  Natively it is always true.
  On WebAssembly it is `primitiveMayWait` of the WebHostPlugin, false while **any** FFI callback runs: the answer is global to the VM, since no process can wait while the VM cannot return to its host, so every process is refused, not only the one in the callback.
- `VMWaitInCallback` is what a refused wait signals (`AsyncJob>>#wait`, for instance).
- web-fetch.st keeps its own `WebFetchInCallback` (the same rule: `docs/WebFetch.md`), so that it needs no vm-plugins-primitives.st.

**Termination.** Image code that opens a native resource for one call closes it in that call's unwind: the terminals of lazy sequences in `ensure:`, the kit's operations in `ifCurtailed:` (only an operation still pending), the synchronous facades of the asynchronous jobs (`Zstd compress:`, `decompress:maxSize:`, `ZstdWriteStream>>#close`) by cancelling and discarding their job in `ifCurtailed:`.
Objects the user holds (a `LazyCursor`, an `AsyncJob` of `...Async:` or `newJobFor:`) are the user's to close or cancel; finalizers and orphan discards are only backstops.

**Sessions.**

| | SessionManager | at a resuming start | at quit |
|---|---|---|---|
| `AsyncJobs` | system class | new pool semaphore, dispatcher and stepper restarted, the jobs of the earlier session stale | nothing in C (`exit()` ends the threads) |
| `CallbackKit` | system class | the operations of the earlier session stale | nothing; sqlite.st and pcre2.st close their pending operations first |
| lazy.st | none | recipes intact; a native cursor fails with its producer's error | nothing |
| sqlite.st | user class | as before Phase 2 | `closeAll`, pending operations closed first |

**Where the image halves live.** The Smalltalk sides of VM services are groups of `plugins/UtilsPlugin/vm-plugins-primitives.st`: `Services` (`VM-Plugins-Services`), `Async` (`AsyncJobs`), `Callbacks` (`CallbackKit`), with their tests and benchmarks.
A plugin's own Smalltalk side is a repository of its own, a submodule under the plugin (`plugins/ZstdPlugin/zstd.st`, `plugins/SQLitePlugin/sqlite.st`, ...); a pure library with no plugin is a repository with no submodule here (lazy.st).

**WebAssembly lanes.** 87 PCRE2, 88 SQLite, 89 the asynchronous jobs, 90 zstd; 91 is kept for a later re-entry lane of the callback kit, 93 for brotli. In the web VMs the kit has no backend: lanes 87 and 88 check that `callout:` and the SQLite registrations signal `CallbackKitUnavailable`.

## Where to read more

- `docs/AsyncJobs.md`: the asynchronous jobs, their C API and the image's `AsyncJobs`.
- `docs/CallbackKit.md`: the callback kit, its rules and the image's `CallbackKitOperation`.
- `docs/BatchedCursors.md`: the batch-primitive contract.
- `docs/Zstd.md`, `docs/SQLite.md`, `docs/PCRE2.md`, `docs/SimdCSV.md`, `docs/WebFetch.md`: the plugins that use them.
