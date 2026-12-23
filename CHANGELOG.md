# Change log

## Unreleased

* Batteries image (`packaging/batteries`, `docs/Batteries.md`): the default theme is Red Hat Bluecurve (`ModernBluecurveTheme` of modern-morphic.st), with the full-colour `BluecurveThemeIcons` of material-icons.st and Luxi Sans for the UI with Noto Sans Mono for code (`ModernBluecurveFonts`: Luxi Mono has no Greek letters, arrows or mathematical signs), instead of Adwaita Light, the gray Material Symbols and Noto. The other themes are one call away and bring back their own icons and fonts. The theme and its icons are GPL-3.0-or-later. The world tests expect the new theme and fonts (they still expected `ModernLightTheme`).
* LLVMOrcPlugin does not start by itself any more: when an image opens, the Batteries image included, `LLVMOrcEngine` leaves the plugin disabled and compiles nothing. `LLVMOrcEngine default compileAndInstall:` works as before (it enables the plugin); `enableAutoStartOnResume` and `enableAutoStartOnResumeWithIdle: true` (saved with the image) or `PHARO_LLVM_ORC_IDLE=1` (one session) opt in to the automatic start.
* LLVMOrcPlugin: the VM no longer crashes when it quits while a method is being compiled in the background (seen with `PHARO_LLVM_ORC_IDLE=1`: exit status 255 after the image's last output, sometimes with `error: scalar-to-vector conversion failed`). LLVM creates static objects while it compiles, so `exit()` destroyed them before the plugin's `atexit()` handler, registered earlier, could join the compiler thread. The VM core has exit hooks now (`ioRegisterExitHook`, `ioUnregisterExitHook`, `src/utils.c`), which `ioExitWithErrorCode` and the handlers of SIGTERM and SIGSEGV run before `exit()`; the plugin's hook stops the compilation, waiting at most `PHARO_LLVM_ORC_EXIT_WAIT_MS` (default 1000), and when LLVM does not stop in time the VM leaves with `_exit()` and the same exit status. SIGTERM during a compilation on the VM thread could hang (`strsignal()` allocates while the interrupted code holds malloc's lock). An error that LLVM reports while it compiles (it only prints it and goes on with undefined values) now fails the compilation instead of installing and caching the object; the version of the object cache is 9. Test: `tests/orc-exit/run.sh`.
* `scripts/compare-cogit-hybrid.sh`: one command that, for the current commit, generates the C sources, builds Cogit and the hybrid LLVM VM (and one with the AOT profile of a Batteries image) with the same clang and features, runs 12 microbenchmarks (`plugins/LLVMOrcPlugin/bench/run-bench.st`) and the applications of `scripts/run-m6-bench.sh` interleaved in both orders, checks that the results are identical and prints one table, which says of every VM whether it was built here, and from which commit; `run-m6-bench.sh --keep-going` reports the other cells when the VM of one fails (`docs/LLVMIRInstructionRepresentation.md`, Comparing with Cogit at the Current Commit).
* BitBltPlugin: `copyBits` with rule 32 (count the pixels) on an empty rectangle answers 0, not the count of an earlier call. The hybrid VMs showed it more often, because their own 32-bit copies do not reach the plugin, which used to reset the count: `Form>>rectangleEnclosingPixelsNotOfColor:` signalled `NotFound` for an empty form, and ModernMorphic-Tests failed.
* Unified LLVM-IR Instruction Representation (`docs/LLVMIRInstructionRepresentation.md`, `src/llvmir/`, `cmake/llvmir.cmake`): merged into `pharo-12` as a single canonical Spur64 SistaV1 instruction pipeline authored once in executable Smalltalk (`smalltalksrc/VMMaker/LLVMIRBytecodes.class.st`, translated via Slang `LLVMIRCCodeGenerator` to `src/llvmir/src/bytecodes.c` and verified by `scripts/generate-llvmir-bytecodes.sh --check --test` + `src/llvmir/tools/sim_c_diff.py` across 559 cases) and lowered at build time (zero runtime `libLLVM`/`libclang` linkage) to: (1) Pass 1 native threaded interpreter (`ghccc` on x86-64, `preserve_nonecc` on AArch64) and sole WebAssembly fast interpreter (`WASM_LLVM_IR=ON`, retiring hand-written `src/emscripten/fastinterp/` and replacing lane 78 with `tests/wasm/lanes/78-wasm-config.sh`), (2) Pass 2 native Copy-and-Patch Baseline JIT (`-DLLVM_IR_JIT=ON`, 562 stencils on x86-64 and AArch64, Linux `memfd_create` dual-mapped W^X slab, Apple Silicon `MAP_JIT`, 4096-entry megamorphic cache, ReturnMap resumption, RSB marry/perform thunks; reaching ~3.95B bc/s on x86-64, ~3.91B bc/s on Linux ARM64, and ~4.27B bc/s on Apple Silicon), (3) Pass 3 Offline Whole-Method AOT (`-DLLVM_IR_AOT=ON` natively and `WASM_LLVM_IR_AOT=ON` on Wasm, `+75 KB` gz-6 delta, reaching ~4.21B bc/s in Wasm), and (4) Stage 3 single-source auto-vectorized Spur64 SIMD primitives (`src/llvmir/src/simd_prims.c`, 17 kernels across x86-64 SSE2, AArch64 NEON, and Wasm SIMD128), guarded by build-time `src/llvmir/tools/verify_ir.py` (`58/58` self-tests + `--mutate-real`) and cross-tier `src/llvmir/tools/diff_fuzz.py`. `.github/workflows/build.yml` and `cmake/packaging.cmake` now build, verify, and publish release Hybrid LLVM-IR zips (`PharoVM-<version>-Linux-{x86_64,aarch64}-llvmir-bin.zip`, `PharoVM-<version>-Darwin-arm64-llvmir-bin.zip`) alongside the existing `CoInterpreter` and WebAssembly zips (10 VM zips total).
* SimdJSON & SimdUTF (`cmake/plugins.cmake`, `.github/workflows/build.yml`, `simdjson.st` `40211d8`, `simdutf.st` `8ea318a`): `FEATURE_SIMDJSON_FFI` and `FEATURE_SIMDUTF_FFI` now default to `OFF` so native builds and CI zips compile and ship only `SimdJSONPlugin` and `SimdUTFPlugin` (the FFI companion libraries remain opt-in via `-DFEATURE_SIMDJSON_FFI=ON` / `-DFEATURE_SIMDUTF_FFI=ON`); `BaselineOfSimdJSON` and `BaselineOfSimdUTF` `default` groups now load only VM plugin packages (`Core`, `Tests`, plus `NeoTests` for SimdJSON), and Batteries `smoke.st` / `welcome.md` were updated accordingly.
* VM (StackInterpreter, so every WebAssembly VM and the native StackVM): a base frame that cannot return no longer runs on a freed stack page. `baseFrameReturn` frees the page before it looks at the context to return to, and when that context is nil or dead `baseFrameCannotReturnTo:` sent `cannotReturn:` from the frame still on the freed page; the next page allocated (a stack overflow in the handler of `cannotReturn:`, a process switch) was that very page, whose frames were then divorced or overwritten. The stock Pharo 12 image gets there when `Process>>#terminate`, from another process, falls while the process is inside `ProcessorScheduler>>#interpriorityYield:` (`Process>>#priority:`, `BlockClosure>>#valueUnpreemptively`): the bottom frame returns to nil ('computation has been terminated', which the CoInterpreter reports too). In WebAssembly the corrupt stack sent selector 0, whose header (memory at address 0) reads as a forwarder, and `handleForwardedSelectorFaultFor:` followed it forever inside one slice: the event loop of node or of the browser tab froze, with the Console and the main-thread embedding alike. `StackInterpreter>>#baseFrameCannotReturnTo:` now makes the page used and the most recently used again before the send, as it was before `baseFrameReturn` freed it (two statements in the generated `interpret()`; the CoInterpreter rebuilds the frame on a page of its own and does not change). `src/emscripten/fastinterp/generated.txt`: the new code of bytecode 94 and `commonCallerReturn`, which the fast interpreter hands to the generic code for base frames. New lane 92-terminate-race (`tests/wasm/lanes/92-terminate-race.sh`, `tests/wasm/terminate-race.test.js`, `tests/wasm/st/terminate-race.st`): 40 terminations of a process looping on `priority: 41; priority: 40`, on `valueUnpreemptively` or on `yield`, from a controller at 50 or 41, in the node VM and, through `vm-driver.js` and the command channel, in pharo-web and pharo-web-stock with 1 and 20 ms slices; each process records the `cannotReturn:` errors in an error handler of its own (`Process>>#errorHandler:`), as the headless image exits on an unhandled one.
* WebAssembly, the command channel (experimental; `docs/WebAssembly.md`, The command channel): JavaScript calls into a running image and gets a Promise of the answer. Three primitives of the WebHostPlugin (`primitiveChannelOpen`, `primitiveChannelNext`, `primitiveChannelReply`) over `packaging/emscripten/host/web-channel.js` (`Module.webChannel`, a `--pre-js` of both VMs: the queue, records with a header of 8 bytes that the host writes, kind, format, origin and id, an epoch per opening, timeouts, cancels, limits), `packaging/emscripten/st/web-channel.st` (`WebChannel`: a dispatcher at 41 that waits on an external semaphore and never polls, handlers registered by name in the modes `#now`, `#fork` and `#ui`, with the origins they serve; `eval` for the page only, in a process of its own; at most 64 calls run and 10000 wait; errors, unwinds and terminations always answered; requests read by a strict JSON reader of its own, `WebChannelJSON`, at most 512 deep, the dispatcher reading the op only and at most 64 KiB, the arguments read and the answers written (STONJSON) in the process of the call, which posts them to the dispatcher; a `SerializationError` for what is not JSON or cannot be encoded; cancels terminate a call's process from a process of their own; the user's handlers under built-in names, and built-in ones the user removed, kept across saves; a call to a channel the image closed rejects at once), loaded at every boot in every mode of `vm-worker.js` (`vm-driver.js`'s option `channel`, off by default, through a loader that compiles `web-channel.st` only when the image has not got its bytes; `prepare-web-image.st` compiles it into the site's images), and `packaging/emscripten/web/channel-client.js`, the JSON client over a driver or a worker: `PharoWorld.call` (the world page), `PharoConsole.call` (the Console page), `PharoNotebook.call` (its Notebook tab, nb-kernel.js's `call`), and `packaging/emscripten/dist/channel-example.mjs`, an example for node in the WebAssembly zip. Stop leaves the channel alone (OSWindow-Web 11: `OSWebDriver>>#processToInterrupt` skips the dispatcher and the calls' processes). Tests: lane 63 (`web-channel.test.mjs`, `channel-client.test.mjs`, `channel-hardening.js`, `channel-harness.js`, the example), C25 of lane 61, case 7b of lane 70, and `tests/wasm/channel.spec.mjs` in `make wasm-check-browser` (on a build with the world image).
* Lane 81-webfetch, check `off`: the clone that must say that the network is off is asked for only when the build has libgit2 (`WASM_LIBGIT2`) with its smart-HTTP transport and the FFI; `WASM_LIBGIT2_HTTP` is ON by default also when `WASM_LIBGIT2`, OFF by default, leaves libgit2 out, and the check then failed with `Cannot locate any of #('libgit2.so.1.8' ...)`.
* Submodules after stage E3 (text only): vm-plugins-primitives.st ac7ece8 (the README's and the class comments' numbers of gates G-A and G-C) and zstd.st d3558df (the budget of held C memory with decision D6's undercount, gate G-A's accepted misses), then 82126c4 (the README's count of `Zstd-Tests`: 33 tests, and which skip); lazy.st, which is not a submodule, has the gate G-L's numbers and decision D5 at 68506d5.
* Docs of Phase 2 (WP-E1): `docs/PluginServices.md` (what a plugin may use: the 1.15 `interpreterProxy` with nothing added, the `async_*` exports of libPharoVMCore under `async_protocol()`, the kit as a static library; the packed ids, the "Stale" errors and the global `VMServices mayWait`, the termination rule, the sessions, where the image halves live), `docs/BatchedCursors.md` (the batch-primitive contract: END, MORE, INCOMPLETE, WAIT with an `AsyncJob` id, "callback pending" as the operation; R-B1..R-B9; `nextBatch` and the growing first batches; gate G-L with T3's accepted miss), `docs/AsyncJobs.md` (the C API and the step contract, the pool, the slice runner, the image's `AsyncJobs`, the semantics, gate G-A with its two accepted misses), `docs/CallbackKit.md` (the coroutine backend and where it is unavailable, the image's API, R-K1..R-K9, numbered requests, the fetch-time rule, the two clocks, exclusive with asynchronous jobs, gate G-C: T1 224 ns, T2 377 ns per row, T3 763 ms and T4 754-777 ns per callout accepted as misses, T6), `docs/GC.md` (GC option C with variant S2, the ratio plus 16 MB growth of decision D2, the loop state, measured against pharo-12's policy and 80e5b567a), `docs/Zstd.md` completed (the API, the budget of held C memory with decision D6: with zstd workers the budget counts 7-18 MB where zstdmt holds 43-98 MB at level 3, documented, to be fixed later); `docs/WebFetch.md` says that `primitiveMayWait` is global to the VM (every process is refused while any FFI callback runs, not only the callback's); `docs/SimdCSV.md` has the batched reads and decision D5 (a record abandoned by an escaping error after a configuration change is read again with the new configuration, each record at most once; one process per reader); `docs/PCRE2.md` the match cursors, the callouts and both contract tests of an older pcre2.st that fail on purpose (`testUtf8`, `testCompileChecks`); `docs/SQLite.md` and `docs/WebAssembly.md` link them, and the C-heap lines of PCRE2, SQLite and zstd say that the C heap takes the range below old space first; the plugin READMEs of the kit, the jobs and zstd lose their "to come" and "the user's decision" lines; README.md lists the new pages.
* CI (WP-E2, `.github/workflows/build.yml`): the C tests of the asynchronous jobs (`tests/async/run-c-tests.sh`: every lane on Linux, `semtable` included, which runs on Linux only by decision D7; unit, asan, tsan, stress, fork and forksig on macOS) and of the callback kit (`plugins/CallbackKit/tests/run-c-tests.sh`: R, core, coro, coro-asan on Linux, R, core, coro on macOS, R and core with Fibers on Windows); a load probe per native zip (`AsyncJobsPlugin 1.0 threads N ok`, a zstd round trip through the jobs, and the new `plugins/CallbackKitTestPlugin/tests/ci-load.st`, which must print `coroutine` and the architecture's switch); on Windows the 15 `async_*` exports of libPharoVMCore and its winpthreads; the semaphore smoke test of pharo-12-fixes as a regression test on the Linux zips (`tests/semtable/smoke`, decision D7). `plugins/CallbackKit/tests/run-c-tests.sh` takes a relative `--vm-build`.
* The submodules at the integrated Phase 2 tips: vm-plugins-primitives.st db26679 (phase2 with the callback kit's image half, cbkit bac65e3, merged), sqlite.st ca8ce4f (cbkit, which contains phase2), pcre2.st b72d4b2 (cbkit, and `PCRE2TestCase>>#subclassInstance:` makes a new anonymous subclass per call again: the cached subclasses of f33e0eb are gone now that the JIT no longer runs a freed class's linked sends for the class that reuses its index), simdcsv.st e95d735 (a dialect changed while a record is read keeps that record; was e63728e), zstd.st 8c01640. `docs/PCRE2.md` no longer describes the cached subclasses.
* ZstdPlugin, the budget of held C memory: a compressor with zstd workers reserves zstd's estimate of its context when it is made (for the pledged size when it is known: level 22 with 2 workers for 300 KiB counts some 31 MB, not the 2.6 GB of any size, which no budget held), and when the budget cannot hold it its first step fails its job with -2002 before zstd allocates, instead of after zstd allocated for it; a step that fails frees its stream's zstd context and uncounts it (a decompressor's window, up to 128 MiB, stayed allocated and uncounted until the stream was freed). `tests/enginetest.c`: case `context budget` (agy's review of workflow 4, A8).
* WebAssembly lane 90-zstd (WP-C8; `tests/wasm/lanes/90-zstd.sh`, `tests/wasm/st/zstd-lane.st`): the ZstdPlugin built in, the CI probe, the load of zstd.st, its info (mode `#wasm`, no zstd workers, a budget of 256 MiB), `Zstd-Tests` with old space still able to grow by 64 MiB after it, round trips, the caps, and 8 MiB with a ticker (the longest gap between ticks at most two slices and 10 ms during the compression and a buffered read), then the suite in pharo-web. `docs/WebAssembly.md`: the ZstdPlugin adds 484,433 bytes to `pharo-web.wasm` (121,019 with `gzip -9`) and 492,795 to `pharo.wasm` (125,161), against `-DFEATURE_PLUGIN_ZSTD=OFF` (question Q7).
* `docs/Zstd.md`: gate G-A, accepted on 2026-12-06 with two misses: M3's pipelined jobs, 5.6-7.4 µs a job against 3 (the image's `AsyncJobs` layer; nothing for zstd's 1 MiB jobs), and M5's one-shot decompression of a 47 MB answer, 84-91 % of the ticker after M1-M4 and 40-43 % after a global GC under pharo-12's policy and option C (the answer's allocation; reading into one buffer keeps 97-100 %).
* zstd.st (the submodule) at 14bb419: `ZstdTest>>#testStaleJobsSignalZstdStale` forgets the session before its simulated restart (AsyncJobs resets a session once since vm-plugins-primitives.st 44000af, so `startUp: true` alone did nothing and the test failed on every VM, 'timed out' on WebAssembly), and waits for the forked compression's first submit instead of 200 ms; `scripts/restart.st` keeps its write stream at level 3 (three level-19 contexts and the 16 MiB decompression passed the plugin's budget of 256 MiB on WebAssembly) and accepts the decompression's size when its jobs ended between run 1's look and the snapshot.
* Lane 89-async: AsyncJobs-Tests of vm-plugins-primitives.st 6229722 skip `testSuspendedStepperReplaced` and `testTerminatedStepperRestarted` on WebAssembly (no stepper: the VM runs the steps), as `testSliceMode`; the lane expected only `testSliceMode` and `testUnavailable` and failed its suite and web checks since the submodule bump 3bbcfa868.
* WebAssembly: the C heap takes the range between new space and old space (some 360 MiB under the default base of 512 MiB) before it grows into the window of old space: `memoryEmscripten.c` gives that range to malloc (one malloc of it, freed at once) before it places the first old-space segment. It was a hole nothing used, while every malloc landed in the window, where dlmalloc never gives memory back and old space cannot use its free chunks: the C memory of the plugins and old space ran out of the 512 MiB together. zstd.st c69c207's tests ran out of old space on the node VM in 3 runs of 3 (finding A4 of agy's review of workflow 4: C-heap growth into the window, which the layout let happen) and pass in 3 of 3. `tests/wasm/memory-unit.c` (lane 56): a malloc after the first segment lands below it, and 358 MiB of mallocs do before one lands above old space.
* External semaphores: a forked child allocates nothing in its fork handler (malloc is not async-signal-safe in the child of a multithreaded process). On Linux and the other POSIX systems with unnamed semaphores `requestMutex` lives in static storage and the child initializes its `sem_t` again in place; on macOS, where libdispatch must not be called in such a child, the prepare handler makes a spare semaphore in the parent, which the child takes (compiled against a stub of `dispatch.h` only: CI checks macOS). `platform_semaphore_new` answers NULL when its malloc or the platform's semaphore fails (it dereferenced NULL, or answered a Semaphore without a handle). `tests/async/forkSignalTest.c`: cases `nomalloc` and `nullsem` in lane `forksig` (agy's review of workflow 4, A5).
* The producers' submodules at their workflow-4 tips: sqlite.st phase2 1e3041c (was 02bf86b: a closing cursor gives its statement back under the connection's Mutex; a statement of a previous session is marked closed), simdcsv.st phase2 e63728e (was 74b042d: `upToEnd` leaves no nil when a converter closes or skips; only a first `nextBatch` starts small), pcre2.st phase2 e12762a (was f6ccbb0: a match cursor forgets its operation at its end and at close).
* zstd.st (the submodule) at 52434a2: the async forms' output counts in full in the plugin's budget of held C memory, documented (finding A6.3 of the second counter-review).
* `docs/PCRE2.md`: the exact input classes of the PCRE2Plugin make an older pcre2.st (2d22877, of the images released before) fail with `PCRE2InternalError #'bad argument'` on a subject, pattern or replacement that is a subclass of ByteString, WideString or ByteArray; pcre2.st f33e0eb or later copies such inputs (finding A3 of the first counter-review, unit u5, reconciled: document, no protocol bump).
* vm-plugins-primitives.st (the submodule) at phase2 6229722 (was 679e4cf, which predated workflow 4): AsyncJobs' fixes of both counter-review rounds, and of agy's review of workflow 4 (in slice mode the drain wakes the stepper, so the next job of a lane runs: the image half of A2; a result collected before its submitter went on leaves nothing behind; dropped results swept past half the table, while idle and at a full table; startUp: takes ConfiguredBefore once), the overrides' (the collecting Set and Bag enumerations stop looking at their clusters once the answer cannot grow; Dictionary select:thenCollect: reads the receiver's new Array after a block grew it) and their documentation. zstd.st (the submodule) at 8840966: the test of the lane in slice mode, and ZstdJobStream>>#free signals what is not a stale handle.
* CI, job `https-clone-layout` on Windows: the VM's exit status fails the step (pwsh does not stop on a native command's status; the macOS step's pipe does), and `USERPROFILE` is the scratch home too, so libgit2 reads no `.gitconfig` of the runner (agy's review of workflow 4, A7).
* ZstdPlugin: a stream one of whose jobs was cancelled while queued (or between two steps) and then discarded, as AsyncJobs discards a cancelled job at once, is broken at the next submit (`ZS_E_BROKEN`), not one job later: the engine keeps each job's place in the stream's order, and a discarded job counts as ended well only when `doneSeq` (now atomic) reached it. `tests/enginetest.c`: case `cancel queued, discarded` (agy's review of workflow 4, A2).
* `plugins/ZstdPlugin/README.md`: gate G-A's cold M5 says that the later one-shot calls are warm only under 80e5b567a's GC policy (a global GC keeps the old space just used); with pharo-12's policy every call is cold, 40-43 % (finding C2 of the second counter-review).
* Slang's return type checker (`SlangReturnTypeChecker`): the returns through a one-armed `ifNotNil:` or `ifNil:`, `caseOf:`, `caseOf:otherwise:` and a one-armed `cppIf:ifTrue:` are checked too, a `caseOf:` whose cases all return does not fall off the end, and only real primitives are skipped (the interpreter's primitive table and the exported entry points without arguments, not every selector starting with primitive). Three methods accept what it now reports: `primitiveGetVMParameter:` and `DeflatePlugin>>#sendBlock:with:with:with:` (nil after a failure, which the callers test) and the simulator's `LibFFIType>>#marshallToSmalltalk:`. The generated C is unchanged. `SlangReturnTypeCheckTestClass`: 8 more shapes (findings A6 and N3.3 of the first counter-review).
* `docs/PCRE2.md`: the order of the checks says that scan's buffer and substitute's state words, read as input, must hold their 12 header words at step 3 (`bad argument`), before the integers and the mutability (finding A12 of the first counter-review).
* `tests/libgit2/https-clone.sh`: removes its work directory (a copy of the image) when every case passed, unless `KEEP=1`; ignores `SSL_CERT_FILE` and `SSL_CERT_DIR` of the environment; kills its TLS server when it is interrupted (INT, TERM, HUP), which an interrupted run left behind. CI: a job `https-clone-layout` checks the size of `LGitCloneOptions` in the batteries image against the libgit2 of each macOS and Windows zip (finding A14 of the first counter-review).
* `plugins/ZipPlugin/tests/ci-load.st` (the CI step 'Load the ZipPlugin of the zip'): the gzip round trip goes through probe subclasses of `GZipWriteStream`, `ZipEncoder` and `GZipReadStream` that count the calls of `primitiveDeflateBlock`, `primitiveDeflateUpdateHashTable`, `primitiveZipSendBlock` and `primitiveInflateDecompressBlock` and their failures; 'ZipPlugin native ok' needs each called and none failed (a plugin whose four primitives always fail passed, since Pharo's Smalltalk code made the same bytes) (finding A10 of the first counter-review, part 2).
* zstd.st (the submodule) at 4ebe6d2 (c69c207 and smaller inputs in its new tests): an unload of the ZstdPlugin under a synchronous call signals a `ZstdError` (no `AsyncJobCancelled`, no second error while unwinding); a freed stream wakes the stepper (with `AsyncJobs threads: 0` its close job waited); a submit past the plugin's budget is a `ZstdError`; `ZstdReadStream>>#next:` reads a huge count in pieces of 4 MiB, and a reader read to its end answers the end in a later session; a `ZstdWriteStream` that failed before its stream existed stays open. Zstd-Tests: 29 (findings A3, A4, A6, A11 of the second counter-review).
* ZstdPlugin: a job cancelled while it runs breaks its stream (the next submit was accepted and failed one job late); the budget of held memory counts zstd's contexts, and a submit past it fails with `insufficient C memory` (a `ZstdError` in the image), not `resource limit exceeded` (which the image reports as the jobs' `AsyncJobsLimit`); the close job frees the output nobody took (62-64 MB stayed held until the next zstd call); a close that could not be submitted is submitted again by the next call instead of waiting for the plugin's unload. `enginetest.c` cases `cancel running`, `close frees output`, `orphan retried`; `gluetest.c` checks the budget's failure code (findings A4 and A6 of the second counter-review).
* AsyncJobsPlugin: the `#sleep` probe waits with `Sleep()` on Windows (as `heartbeat.c`), not winpthreads' `nanosleep`. `tests/async/run-c-tests.sh` lane `cross-win` also compiles the AsyncJobsPlugin and, with `--zstd DIR`, the ZstdPlugin's glue and engine for x86_64 and aarch64 mingw, and checks that their objects export only their own functions (findings A6 and C2).
* Asynchronous jobs: `async_configure` signals a newly set semaphore when records are already in the ring (they signalled nobody, and the next record would not signal either); `async_run_slice` saturates its deadline for budgets near `INT64_MAX` (a signed overflow before); on Windows the clock's frequency is read and published with relaxed atomics, any thread may be the first. `asyncTest.c` cases `configure-signals-ring` and `slice-huge-budget` (findings A13, A12, A8).
* External semaphores (`src/common/sqExternalSemaphores.c`): `fork()` takes `requestMutex` in a `pthread_atfork` prepare handler (asynchronous signals blocked) and the child gets a new one, so a child no longer inherits it locked by a thread that signalled at the moment of the fork (a ThreadedFFI worker, the resolver, a pool thread) and hangs at its first event check or in the asynchronous jobs' child handler (about 1 child in 3 or 4 before). `sqAsyncJobs.c`'s child handler makes its locks with `pthread_*_init` instead of copying static initializers. `tests/async/forkSignalTest.c`, lane `forksig` of `tests/async/run-c-tests.sh` (findings A3 and N4).
* Asynchronous jobs (`src/common/sqAsyncJobs.c`): a smaller pool (`async_configure`) no longer strands the next job of a lane. The worker that ran the lane's job parks when it is no longer below the pool's size, and the job it queued (laneAdvance) waited for an unrelated submit; it now wakes an idle worker below the new size before parking. `tests/async/asyncTest.c`: cases `shrink-lane` and `slices-lane` (finding A2 of the counter-review).
* vm-plugins-primitives.st (the submodule) at phase2 679e4cf (phase2-c4 merged into phase2): a job is held while a process waits for it (a forked process that only waits was collected with its job, its ensure: blocks never run, and zstd's synchronous calls leaked their C stream); `Set>>#select:thenCollect:`, `#reject:thenCollect:` and `Bag>>#collect:` grow their answer to Pharo's capacities, sooner when the values follow the receiver's slots, instead of an estimate that failed both ways (1.1-1.2 times Pharo's time for values that repeat late, 5.6 s for 5 in 6 of 1,000,000 SmallIntegers: now 0.185 s, Pharo 136 s); `Bag>>#collect:` of a Bag whose contents are not a Dictionary runs Pharo's code.
* zstd.st (the submodule) at 2b293ce: a synchronous call whose jobs went stale (a save and a restart while it waited) signals `ZstdStale`, a `ZstdError`; tests of the forked caller and of stale jobs (23); `scripts/restart.st`, a real save and restart, which `tests/run-st-tests.sh` now runs twice on a copy of the loaded image ('Zstd restart ok'); `scripts/gate-ga.st` says to run M5 alone for its cold first call. `plugins/ZstdPlugin/README.md` records M5 cold: the first one-shot decompression of a fresh image holds the ticker at 39-42 %, not 84-87 %.
* WebAssembly lanes: each check runs with its own `TMPDIR` (its directory's `tmp/`, `tests/wasm/lib/common.sh`'s `fresh`). Pharo's own tests write fixed names under `FileLocator temp` (`ZipArchiveTest>>#testArchiveWithThousandFilesShouldWork`: `testfiles/` and `result.zip`; `ZipCryptoTest`), and two checks that shared the host's `TMPDIR`, of two lanes or two runs of `make wasm-check` on one host, deleted each other's files: lane 86 failed its `suites` check now and then.
* ZstdPlugin: a handle from before `shutdownModule` is not found after the plugin is initialised again in the same process. `zs_shutdown` reset the slots and their generations but kept the nonce, so the first new stream got exactly the handle of the earlier load's first stream, and an old `ZstdReadStream` or `ZstdWriteStream` could take another stream's output or submit into it. That happens on the WebAssembly VMs, where the plugin is builtin and its statics survive `Smalltalk vm unloadModule:` (natively `dlclose` unmaps it and a reload draws a new nonce). Now the next `zs_init` after `zs_shutdown` moves the nonce on. Tests: `enginetest` case `reinit` and `gluetest` G6 (two loads, a stream each in the same slot: the earlier handle answers not found to the output size, a submit and a free); both fail on the engine before.
* ZstdPlugin: zstd.st (the submodule) at 0674162: takes straight into the answer in bounded pieces (the count of `primitiveStreamTake`), one buffer in `ZstdReadStream` and `ZstdReadStream>>#readInto:startingAt:count:`. Gate G-A of the asynchronous jobs measured (`plugins/ZstdPlugin/README.md`, "Measurements: gate G-A"): M1, M2, M3's time and round trip, M4 and M6 pass; M3's pipelined cost (5.6-6.1 us per job, the image's `AsyncJobs`) and M5's one-shot answers of 47 MB (84-91 % of the idle ticker, the allocation of the answer) miss; the user decides.
* ZstdPlugin: `primitiveStreamTake` takes an optional fourth argument, the most bytes to copy, so that the image takes a large output straight into its answer a bounded piece at a time: one memcpy of the plugin instead of a copy into a scratch ByteArray and `replaceFrom:to:with:startingAt:` (about 1.8 GB/s here). For the 46.8 MB `.sources`, the VM thread's calls fall from 40-41 to 24-25 ms in a decompression and from 23-25 to 14-15 ms in a level-3 compression. `tests/gluetest.c` checks the count (0, 7, above the room, -1, nil, 2 and 5 arguments, bounded takes of a streamed round trip).
* ZstdPlugin: its Smalltalk side, zstd.st, as the submodule `plugins/ZstdPlugin/zstd.st` (master 66ab77c): `Zstd` (`compress:`, `compress:level:`, `compress:level:workers:`, `decompress:maxSize:` with a mandatory cap, `compressAsync:level:`, `decompressAsync:maxSize:`; synchronous up to 256 KiB, else 1 MiB jobs of a zstd stream that the caller waits for while the image runs, the answer allocated once and filled 256 KiB at a time), `ZstdWriteStream`, `ZstdReadStream`, `ByteArray>>zstdCompressed`, `zstdCompressedLevel:`, `zstdDecompressedMaxSize:`, the errors `ZstdError`, `ZstdLimitExceeded`, `ZstdUnavailable`, `ZstdStale`; `Zstd-Tests` (21) and `Zstd-Benchmarks` (gate G-A, `scripts/gate-ga.st`). `plugins/ZstdPlugin/tests/load-zstd.st` loads it (after the group `Async` of vm-plugins-primitives.st from its submodule, locked there) and `plugins/ZstdPlugin/tests/run-st-tests.sh <vm-dir> <image>` runs its tests.
* ZstdPlugin: compression and decompression, synchronous up to 256 KiB of input (`primitiveCompress`: one frame with its content size and a checksum; `primitiveDecompress` into a destination whose size is the cap; `primitiveContentSize`, `primitiveCompressBound`) and as streams on the asynchronous jobs above (`primitiveCompressorNew` with a level, zstd workers, a checksum and a pledged size, `primitiveDecompressorNew` with a mandatory output cap and `windowLogMax` 10..27, `primitiveStreamSubmit` of at most 1 MiB copied per job, `primitiveStreamOutputSize`, `primitiveStreamTake` into a destination at an index, `primitiveStreamFree`, `primitiveErrorName`). The engine (`src/engine/zsEngine.c`, no VM header) runs a stream's jobs one at a time in its lane (natively on the core's pool, in `vm_resume()` on Emscripten), at most 1 MiB of input (256 KiB on Emscripten, 128 KiB from level 16) or one output window per step, the output in chunks that the image takes in pieces (so a large one-shot decompression is never one big copy); a failed or cancelled job breaks its stream (later jobs fail with -2005); the decompressor stops at its cap plus one byte (-2001) and fails a truncated frame (-2004); held C memory counts against a budget (2 GiB, 256 MiB on Emscripten; -2002); zstd's errors are -1000 - their code. Workers share one plugin-wide `ZSTD_threadPool` created inside `async_call_masked`; `primitiveStreamFree` frees the zstd context in a last job of the lane on the pool thread (freeing a context with workers waits for them), and `shutdownModule` frees zstd's thread pool after the owner's jobs, joining zstd's threads before the plugin is unmapped. `plugins/ZstdPlugin/tests/run-c-tests.sh`: lanes `zstd`, `zstd-asan`, `zstd-tsan`, `zstd-fuzz` (libFuzzer), `differential` (the zstd CLI built from the pinned tree, both ways), `zstd-unload`, `zstd-wasm` and `glue` (a fake VM); `tests/ci-load.st` now does a streamed round trip, `tests/unload.st` unloads the plugin while zstd's workers compress.
* Plugins: the ZstdPlugin (`plugins/ZstdPlugin`, protocol 1, `ZstdPlugin 1.0`), so far with `primitiveInfo` only (protocol, version, `ZSTD_versionNumber()` 10600, the levels, the most zstd workers a compressor may ask for, held bytes and their budget, open streams, the largest synchronous input, the step unit); natively an external plugin linking libPharoVMCore (its owner of asynchronous jobs is made in `initialiseModule`), a builtin on Emscripten, built with `FEATURE_PLUGIN_ZSTD` (ON on 64-bit targets with `FEATURE_ASYNC_JOBS`). zstd 1.6.0 comes from `cmake/zstd.cmake`: the archive the cairo stack pins (configure stops when `cmake/cairo-stack/pins.txt` and `cmake/zstd.cmake` name different archives; `ZSTD_SOURCE_DIR` takes a local tree), its SHA256 checked whatever its origin, compiled from the C files of `lib/common`, `lib/compress` and `lib/decompress` into the static library `pharo_zstd`: hidden (zstd.h's default-visibility macros emptied, so `libZstdPlugin.so` exports no `ZSTD_` symbol beside the cairo stack's libarchive, which has its own copy), `-O3`, no legacy formats, no tracing hooks, multithreaded natively, the x86-64 assembly of the Huffman decoder on x86-64 Linux and macOS (`ZSTD_DISABLE_ASM` elsewhere). Its BSD-3-Clause licence goes next to the plugin as `LICENSE.zstd-plugin` and into the WebAssembly notices. `plugins/ZstdPlugin/tests/ci-load.st` prints `ZstdPlugin 1.0 zstd 10600 workers <N> ok`; `tests/wasm/prim-audit.mjs` and `wasm-smoke.sh` expect the builtin module.
* WebAssembly: lane 89 (`tests/wasm/lanes/89-async.sh`, `tests/wasm/st/async-lane.st`), the asynchronous jobs on the runner of `vm_resume()`: the AsyncJobsPlugin built in, `tests/async/ci-load.st` (`AsyncJobsPlugin 1.0 threads 0 ok`), the groups `Services`, `Async` and `AsyncTests` of vm-plugins-primitives.st loaded and `AsyncJobs-Tests` run on the node VM and in pharo-web, the probe jobs through the package (an `unloadModule:` of a loaded plugin and of the AsyncJobsPlugin while a job runs included), a wait inside an FFI callback refused with `VMWaitInCallback` while a running job does not progress at all, and, through a wrapper of the node VM that times every `vm_resume()`, a 2 s spin job in steps of 1 ms: no `vm_resume()` longer than the slice, the share and 5 ms (45 ms while the image sleeps, 30 ms while it computes; measured 20-24 and 25 ms), and a CPU-bound loop and a ticker one priority above it keep about 80 % of their work and ticks (70 to 92 % and at least 65 % required). `tests/wasm/prim-audit.mjs` (lane 50) also requires, as primitives, the named primitives that the image calls whatever the sources say: with the AsyncJobsPlugin, its 8 primitives and `primitiveMayWait` of the WebHostPlugin.
* vm-plugins-primitives.st (the submodule) at its branch `phase2-c4` c2f3e81 (`phase2` 3c555c4 and one commit): `AsyncJobs-Tests` pass on WebAssembly, where the AsyncJobsPlugin refuses the `#sleep` probe (`testProbeKinds` expects the refusal there) and `vm_resume()` runs every runnable job in turn, so that no job waits queued behind another (`testCancelQueued` waits until the second spin runs there); natively nothing changes.
* VM: `unloadModule:` of a loaded module no longer traps the WebAssembly VMs. `ioUnloadModule` (`src/common/sqNamedPrims.c`) tells every other loaded module through its `moduleUnloaded`, which it called as `sqInt (*)(char *)`; a module without one (FilePlugin, LocalePlugin, MiscPrimitivePlugin ...) finds the VM's own (`StackInterpreter>>#moduleUnloaded:`, which answers void) through the fallback of the lookup to the VM's exports, and a WebAssembly indirect call traps unless the callee has exactly the type of the call ("null function or function signature mismatch" in `primitiveUnloadModule`). The VM's own is now called as void. Natively nothing changes.
* PCRE2Plugin: a WideString subject, replacement or destination is recognised by the identity of its class once one was found by name (`isWideString`, the class kept as a GC root with `addGCRoot`, released at `shutdownModule`), and before the format's tests: the exact-class checks of 74e1b1306 compared the name at every scan (agy's review of workflow 5, cbkit A2; with agy's pointer to the order of the tests). Short WideString searches: +3.2..+4.7 % against 9ccc3eaf9 before, +0.3..+2.8 % after (numbers in the commit). R1 allows `addGCRoot` and `removeGCRoot`; the fake VM counts the roots.
* PCRE2Plugin: the scan with callouts is a primitive of its own, `primitiveScanCallouts` (8 arguments, accessor depth 2; agy's review of workflow 5, cbkit A2), so that `primitiveScan`, the eager scan, is again the code of before WP-D6 (7 arguments, accessor depth 0, no test of an eighth). 17 primitives. Eager numbers (layout distributions; the WideString interpreter cell of pattern 4 is an alignment lottery of PCRE2's interpreter, -17 % .. +18 % by layout) in the commit.
* PCRE2Plugin, scans with callouts (agy's review of workflow 5, cbkit A8): the C copy of the subject and the records count against the transient budget (`pc_scratch_fits`), as a scan's widened and guarded copies do; over it, or when C memory refuses them, the scan answers -48 with a header of no records (`PC_H_BUDGET` when the budget refused), never the kit's "destinations changed" error nor an earlier call's records. pcre2.st's `testTheCopyCountsAgainstTheTransientBudget`.
* SQLitePlugin: an apply stopped by a collation of the image undoes only its own writes (agy's review of workflow 5, cbkit A4): it runs inside a savepoint of the plugin (`pharo_sqlite_plugin_apply`) that holds SQLite's own `changeset_apply`, and the undo rolls back to and releases that one, never a savepoint of the caller (before: `ROLLBACK TO changeset_apply` after SQLite had released its own reached a caller's savepoint of that name and dropped its writes). sqlite.st's `testApplyToACollatedKeyKeepsTheCallersSavepoints`.
* PCRE2Plugin, scans with callouts (agy's review of workflow 5, cbkit A1, A5): a callout that compiles codes (the handle table grows and its array moves), releases the searching regex or frees every code no longer frees memory under the suspended `pcre2_match`: the scan matches with a copy of its slot, and a code freed while a scan with callouts runs it is freed when the last such scan ends (`busyCodes`, nodes on the scans' own stacks; the handle is stale at once). A callout answer that `pcre2_match` or the engine answers for something else (-1 no match, -2 partial, the misuse codes -1001 .. -1006) ends the scan as -37 (`PCRE2_ERROR_CALLOUT`). enginetest's `testCalloutLifetimes` (red before: heap-use-after-free under ASan, a segmentation fault without).
* PCRE2Plugin: callouts answered by a Smalltalk block (WP-D6, Phase 2 SPEC 4.5, DC-29, DC-32), through the callback kit (`pharo_add_callback_kit(PCRE2Plugin)`). `primitiveScan` takes an operation of the kit as an eighth argument: the scan runs on the operation's 512 KiB stack over a C copy of the subject, with a match context, match data and JIT stack of its own (`pc_scan_callouts`; the engine's per-call state saved around each callout, so a block may compile or search, the same regex too), never windowed; each callout (numbered, string or automatic) is a request of 11 values, and its answer (int32) goes back to PCRE2. New: `primitiveCalloutEnumerate` (`pcre2_callout_enumerate`), the kit's three primitives, `PCRE2_AUTO_CALLOUT` allowed at compile; `pcre2_set_callout` only on a scan's own match context (rule R4). The image's half is pcre2.st's group `Callouts` (`PCRE2MatchContext>>#callout:`, `PCRE2Options>>#autoCallout:`, `PCRE2Regex>>#callouts`, `PCRE2Callout`), gitlinked here. Tests: `enginetest.c` (numbered, string, automatic callouts, captures, mark, fail and abort answers, a nested scan, the JIT and the interpreter giving the same callouts, enumerate), `fuzz_engine.c` (callouts answering from the input, nested scans: 677,412 and 565,691 runs, ASan + UBSan, clean), `gluetest.c` (scans with an op by resends and by resumes, bad answers, a read-only buffer refused at the resume, the close, enumerate), pcre2.st's `PCRE2CalloutTest` (P12-P15). Gate G-C part 2: T4 (`\w+(?C1)` over 1 MB, 166,887 callouts) 754-777 ns per callout against 500 (missed, 1.5x); T5 passes; the rest in IMP/gate-GC.md. Not done: the comparison with pcre2test's callout output, the engine-wasm lane and lane 87 (no emsdk here), callouts in substitute.
* SQLitePlugin, T6 (no cost without callbacks; agy's review of workflow 4, cbkit A2): perf cannot run on this host (perf_event_paranoid 4, no root), so the no-callback path was compared instruction by instruction (llvm-objdump of the pre-D3 objects, 14b76e1fe, and of these): the glue's per-row code (stepSink, valueObject, put) and the engine's readRow are identical but for addresses; the fetch loop (sl_fetch, which had become a call of sl_fetch_op) carried a test of the op per row and a few more stack reloads (register pressure from the op). `sl_fetch` and `sl_fetch_op` are now two entries of one always-inlined `fetchWith`, so the no-callback loop is compiled with op a constant NULL, and `readRow` is always inlined (with two callers clang had stopped inlining it). T6 over 11 link layouts (4 rounds, core 55), the 12 cells' medians against the pre-D3 sources: -0.5 % to +1.0 % (geomean +0.27 %; the build before this change: -3.4 % to -0.1 %, a noisier run); rechecked with a decoy (the pre-D3 binary against a copy of itself, layouts n0, B3, B4, s0, 6 rounds, core 47): this build +0.9 % to +1.8 % (geomean +1.17 %), the decoy +0.5 % to +1.0 % (geomean +0.69 %): about +0.5 % beyond the decoy, no cell above 2 %.
* SQLitePlugin, a connection with blocks: a collation of the image asked outside an operation (by a session's changeset or a changeset apply, which run without the kit) no longer leaves damage behind (agy's review of workflow 4, cbkit A4). A failed apply left its savepoint, so a transaction, open (SQLite's own rollback ran under the stopped call) and marked the enclosing transaction so that its COMMIT rolled everything back; a changeset over a collated key came back built with comparisons answered 0, and poisoned the transaction the same way. Now `collate` notes the refusal (`collationRefused`) instead of poisoning, the apply rolls back to and releases its savepoint (and rolls back a transaction it opened), the changeset is not given (`SQLITE_ABORT`), and an enclosing transaction commits its own writes; an apply without its savepoint still poisons (its writes stay). sqlite.st explains the 'query aborted' of such calls. Tests: sqlite.st's `testApplyToACollatedKeyIsUndone`, `testChangesetOfACollatedKeyIsNotGiven` (red on the plugin before), `testAttachUnderAnAuthorizer` and `testBlobSessionAndBackupMatrixInBothRestrictedBlocks` (A4 and N1's matrix: a session's `enabled:` and `indirect:` and a backup's `finish` in both blocks); C tests for the fixes of workflow 4 that had none (cbkit A5): `gluetest.c` the prepare's info read-only at the end (the statement released, A5; red without the fix), an inner sorter's interrupt ending an outer aggregate without its final (A3; red without `sqlite3_is_interrupted`), and `fakevm.c`'s `fake_set_immutable_after`; `kittest.c` a close whose unwinding body cannot allocate (A8; red without the fix), 64-bit answers of the depth and wrong-thread primitives (A16; red with `integerObjectOf`), and the reuse of a cached stack of a size that is no multiple of the page (A16; only 16 KiB pages can show it red).
* Callback kit: the lighter resume of SPEC 4.6. `CBK_PRIMITIVES` defines a third primitive, `primitiveCallbackResume` (`primCallbackResume: op answer: anObject`, accessor depth 2), which gives a block's answer to a live operation without the resend of its kind's own primitive (SQLite's step and prepare: 7 arguments, checked and then ignored, since the destinations live in `op.buffers`); `cbk_kind_config` gains `finish`, the end of the kind's primitive, which the resume calls when the body returns. Every check of a resend is kept (`cbk_run`'s live branch and the resume share `answerLive`: the LIFO group, the `wideProto`, the answer's number, `destinationsValid` with the step's header, the answer's kind; a request without room is made there too). The SQLitePlugin (step, prepare) and the CallbackKitTestPlugin (its 7 kinds) have finishes; `CallbackKitOperation>>#run:` of vm-plugins-primitives.st sends the resume after every block. Native Cog VM, Pharo 15, core 51 (sibling idle), 4 alternating rounds, best of rounds (paired per-round median): T1 233.4 -> 224.2 ns (0.941), T2 554.0 -> 377.0 ns per row (0.688; T2 <= 500 now passes), T3 1021 -> 763 ms (0.752; still missed, by 1.27x), M4 754 -> 584 ns per row (0.776); one operation of one callback 874 -> 875 ns. `kittest.c` (`testResume`, and the run-to-end tests again by resumes) and the SQLitePlugin's `gluetest.c` (G11 twice: by resends, by resumes; the random lane) test it.
* SQLitePlugin on the callback kit: the step's header and the prepare's info are checked again before each resume (header: words, mutable, 10 units; info: a mutable WordArray of 8 units), and at the end as a WordArray (a WideString is words too: its characters were overwritten with the header's words); a destination refused at the end keeps the op's id (`cbk_release_refused`), so the image signals `CallbackKitError`, not `SQLiteInternalError`. sqlite.st (the submodule) at `cbkit` ba78e4c: the test, and #'no modification' of a live operation (a destination made read-only) is the kit's error too (agy's review of workflow 4, A1).
* Callback kit: a resend whose request the operation's stack could not make (no room) checks the op's `wideProto` before it makes the request on the VM stack, as every other resend does (agy's review of workflow 4, A3: the wide text would have arrived as ByteArrays). `kittest.c`: the case.
* Gate G-C part 1 rerun after the fixes of agy's counter-review (workflow 4): T1 235-244 ns (pass), T2 565-651 ns (missed by 1.13-1.30x), T3 1.01-1.10 s (missed by 1.7-1.8x), T5 pass (85 cases, suites on P12-P15, the C lanes), T6 measured as distributions over 11 link layouts per build and paired: every cell within 2 % of the pre-D3 sources (+0.4 % to +1.9 %; narrowly on execute-1e6), sqlite.st's group free (-1.4 % to +0.7 %). WP-D6 waits for the user.
* Callback kit: the checks of this round that run at every callback cost less: the LIFO check answers at once when the op is the only live one; `destinationsValid` gets the op's `wideProto` (checked by the glue) and the SQLitePlugin's step checks only what is written between two resumes (its values, its wide prototype by identity), without `isMemberOf`; the prepare's info and the step's header are checked at the end as before. On the gate's benchmarks (core 49, 4 rotating rounds, best) against 25a58470b: T2 609 -> 565 ns per row, T3 1126 -> 1014 ms, M4 826 -> 778 ns per row (de7de759d: 504, 955, 730); T1 unchanged at 235 ns (218; the `wideProto` check of A10).
* vm-plugins-primitives.st (the submodule) at `cbkit` b47c03b and sqlite.st (the submodule) at `cbkit` 6f3e61d: the image's halves of the agy u6 fixes (`CallbackKitOperation>>#buffers` a copy, a closed op never sends its dead id; a refused resend signals `CallbackKitError`; a reopen without the kit's backend leaves a connection with blocks closed; release/close/finish refused inside an authorizer or progress block signal `SQLiteMisuse`; `newStatement:` leaks no statement; names keyed by ASCII-only lower case; an aggregate's accumulator kept until `final:` answers; `closeAtQuit` counts operations not sent yet; sessions and apply documented as running without the kit, their `SQLiteAuth` explained; the tests of every finding). docs/SQLite.md: the reopen without a backend, blobs/sessions/backups refused in restricted blocks, the explained `SQLiteAuth`.
* Callback kit nits (agy u6 A8, A10, A16): a resend after the op's `wideProto` was replaced fails with `PrimErrBadArgument` (wide text would have arrived as ByteArrays); `primitiveCallbackClose` answers the body's result even if an allocation of the unwinding body failed (latent); the stack cache compares page-rounded sizes (`cbk_stack_rounded`; latent with 16 KiB pages); the CallbackKitTestPlugin answers its int64 results as Integers of any size; the kit README says which paths never fail with `PrimErrNoMemory`.
* SQLitePlugin: the resend of a prepare's operation (one per authorizer request) no longer scans or converts the SQL again (the kit ignores it): 2 MB of SQL with 302 authorizer requests prepares in 6.4 ms (ASCII) and 9.7 ms (one non-ASCII character) instead of 386 and 1221 ms; new `cbk_op_id` in the kit's glue. A kit step's header [2] is documented: the time spent in SQLite when the call has a timeout or a progress block, else wall time with the blocks' (agy u6 A15; sqlite.st `cbkit` bdfcb03).
* Callback kit: a resend that would resume an operation while an operation of its LIFO group opened after it is live fails with `PrimErrInappropriate`, as its close already did (`cbk_core_close_refused` is now `cbk_core_lifo_blocked`): a hand-sent primitive with a forged answer can no longer run an outer SQLite statement to its end under an inner one (agy u6 A2; sqlite.st `cbkit` bc43d12 tests it).
* SQLitePlugin, a statement of a connection with blocks: a step that reaches a row while its operation is being closed (a failed collation answers 0 and SQLite goes on) resets the statement and delivers no row (the close's sink no longer allocates one into the batch); an aggregate's final callback answers NULL without asking the image when the statement ends abnormally (the fetch resets it, a timeout, the progress block's false, a failed collation, a close, an interrupt), so that the image's error cannot replace the real one (agy u6 A4, A3; a runtime SQL error halts inside SQLite, where final still runs: documented in sqlite.st `cbkit` 7263127); a prepare whose info destination is refused at its end releases the statement it made (A5).
* SQLitePlugin: a blob's read, write and reopen, a session's attach, changeset and config, a backup's step and the release of a backup refuse (`SL_E_BUSY`, `PrimErrInappropriate`; sqlite.st's `SQLiteMisuse`) while an authorizer or a progress block of their connection runs (for a backup: of its destination or its source), as statements already did: SQLite's rule that those callbacks do not use their connection (agy u6 N1; sqlite.st `cbkit` c5f0bcb tests it).
* Callback kit: a kind with destinations checks them again before every resume (`cbk_kind_config` gains `destinationsValid`, called by the glue on the VM's stack with `op.buffers`): a resend whose destinations a block changed (a read-only Array, a ByteArray or nil for the wide prototype, an Array too small) fails with `PrimErrBadArgument` and resumes nothing, and the close of that op gives its body no destination. The SQLitePlugin's step checks values (a mutable Array with room for the batch), header (a mutable WordArray of 10 units) and the wide prototype (as `wideProtoAt`, nil refused), its prepare the info words; the CallbackKitTestPlugin's sink its values (agy u6 A1: UCS-4 written into an 8-byte ByteArray, code points into an Array, rows into a read-only Array). The image side's `CallbackKitOperation>>#buffers` answers a copy (vm-plugins-primitives.st `cbkit` c9d887f; sqlite.st `cbkit` e875412).
* Gate G-C part 1 rerun after the stage D review fixes: vm-plugins-primitives.st (the submodule) at `cbkit` a2e38ed and sqlite.st (the submodule) at `cbkit` 19fc4cd (a refused close leaves the operation live; `SQLite releaseAll` and `reopen` refused while a block runs; finalizer releases retried after a restricted block; a resumed kit error signals `CallbackKitAborted`; room made for a fresh operation, `OutOfMemory` the third time; T2 measured against a connection without blocks). T1 216-219 ns (pass), T2 511-602 ns (missed by 1.02-1.20x), T3 0.96-0.98 s (missed by 1.6x), T5 pass, T6: sqlite.st's group free, the SQLitePlugin 1.0-3.8 % slower than the pre-D3 binary, within the spread of the pre-D3 sources relinked (`plugins/CallbackKit/README.md`). WP-D6 waits for the user.
* Callback kit: no kit path fails a primitive with `PrimErrNoMemory` any more. A sink that finds no room (`cbk_abort_no_room`), `op.buffers` that cannot be made, and a SQLite step of a connection with blocks whose first row cannot be made (`cbk_return_no_room`) answer the operation made fresh again with the bytes to make room for; `CallbackKitOperation>>run:` collects and grows memory (twice the bytes the second time in a row, `OutOfMemory` the third) and sends the primitive again. The VM's own retry of `PrimErrNoMemory` (a scavenge, then a full GC) ends in `CoInterpreter>>ceActivateFailingPrimitiveMethod:`, which reads the method's header through its argument, not updated by that GC (D1's commit said the kit no longer took that path, which was true only of requests; review finding of stage D). The plugins' other primitives still fail so (R12): that VM bug is not fixed here.
* Callback kit: each plugin keeps the kinds its `primitiveCallbackInfo` lists in its own file (`cbk_declare_kinds` is a static inline of `cbkGlue.h`, `cbk_primitive_info` takes them). On Emscripten the SQLitePlugin and the CallbackKitTestPlugin are builtins linked with one copy of the kit, and the second `initialiseModule` replaced the first plugin's kinds (review finding of stage D; info only, the kit has no backend there).
* Callback kit: `cbk_set_lifo_group` puts the operations of one library handle in a LIFO group, and `primitiveCallbackClose` refuses (`PrimErrInappropriate`, nothing closed) the close of an operation while one of its group started inside its block is live. The SQLitePlugin groups the operations of each connection: a block of a nested statement that closed the outer statement's operation (`SQLiteCallbacks>>runningOperations first close`) used to abort the outer statement under the running inner one, and both kept their writes although the outer statement failed (review finding of stage D).
* Gate G-C part 1 of the callback kit (WP-D5, Phase 2 SPEC 4.8): vm-plugins-primitives.st (the submodule) at `cbkit` a109c82 (`CallbackKitBenchmark`, group `CallbacksBenchmarks`) and sqlite.st (the submodule) at `cbkit` 1ec6f50 (`SQLiteCallbackBenchmark`, group `CallbacksBenchmarks`; two savings in the callback path). On the native Cog VM a callback of the CallbackKitTestPlugin costs 211-214 ns (T1 <= 350: pass), a SQLite function 485-499 ns per row over the C expression (T2 <= 500: pass, narrowly), a collation of 100,000 rows 0.94-0.97 s (T3 <= 0.6 s: missed by 1.58x; the SQLitePlugin's resend path is about 270-300 ns of each 580 ns comparison); the correctness matrix (T5, every case under a 60 s watchdog) and the cost without callbacks (T6) pass. `plugins/CallbackKit/README.md` has the numbers. The user decides whether WP-D6 (PCRE2 callouts) goes on.
* sqlite.st (the submodule) at its branch `cbkit` e959f5a: functions, aggregates, window functions, collations, an authorizer and a progress block written in Smalltalk (WP-D4, Phase 2 SPEC 4.3-4.5), the group `Callbacks` (package `SQLite-Callbacks`, which needs vm-plugins-primitives.st's group `Callbacks`): `SQLiteConnection>>createFunction:arguments:do:`, `createAggregate:arguments:init:step:final:` (and the window form with `inverse:value:`), `createCollation:do:`, `authorizer:`, `progressEvery:do:`, `removeFunction:arguments:`, `removeCollation:`; each prepare and batch of a connection with blocks is one operation of the kit inside the connection's Mutex, the accumulators live with the statement's execution, and `SQLiteRegistry closeAll` at quit aborts the operations of a connection stopped in a block before it closes it (the WAL is checkpointed). A connection without blocks sends the 6-argument primitives as before. Also from the branches `phase2` and `phase2-firstbatch` of sqlite.st: the rows before a failure delivered first, `SQLiteCursor>>nextBatch` and the 16-row first batch of `nextBatch` and `valueOf:`. Lane 88 has a `callbacks` check (`tests/wasm/st/sqlite-callbacks-lane.st`): on WebAssembly the registrations signal `CallbackKitUnavailable` and `SQLiteCallbackTest` passes (its `testUnavailable`).
* SQLitePlugin: functions, aggregates, window functions, collations, an authorizer and a progress block written in Smalltalk, through the callback kit (WP-D3, Phase 2 SPEC 4.5; `src/engine/slCallback.c`). Four new primitives register the image's blocks by registry index (`primitiveCreateFunction`, `primitiveCreateCollation`, `primitiveSetAuthorizer`, `primitiveSetProgress`), and the kit's `primitiveCallbackClose` and `primitiveCallbackInfo` come with them (40 primitives). On a connection that registered a block, `primitivePrepare` and `primitiveStep` take a 7th argument, a `CallbackKitOperation`, and run SQLite on the operation's own 4 MiB stack: the primitive answers the op while a block's request waits, and the image sends it again with the answer. A connection without blocks runs today's code whatever op it is given, and today's 6-argument sends keep working (sqlite.st 02bf86b: 211 tests pass on P12-P15). Functions are `SQLITE_DIRECTONLY` unless innocuous; an aggregate's groups have int64 ids so that the image keeps the accumulators; every callback saves and restores the connection's deadline (nested statements on the same connection keep both deadlines); a step's timeout excludes the image's time while its slice does not; a statement or connection that a live op uses cannot be released, reset or stepped elsewhere (`inappropriate operation`), and the module does not unload; a failed collation stops its statement through the progress handler (`sqlite3_interrupt` only inside the sorter) and its transaction cannot commit. Without an op (WebAssembly, a changeset apply, a blob open) a function fails, the authorizer denies. C tests: gluetest's G11 (the run: loop in C), the rules R4/R5/R14, every lane links the kit; `tests/callbacks.st` runs 16 proofs on a real VM. The callback kit allows `primitiveFailFor` on an operation's stack (a sink clears the code of a refused allocation).
* vm-plugins-primitives.st (the submodule) at its branch `cbkit` 7bf6aa6: the image's half of the callback kit (WP-D2, Phase 2 SPEC 4.3 and 4.4), the packages `CallbackKit` (group `Callbacks`: `CallbackKitOperation`, whose `run:` sends a callback-capable primitive, evaluates each pending request's block in the calling process and sends it again, closes a pending operation when the caller unwinds, makes room for a request that found none, and refuses an operation of an earlier session; `CallbackKitRegistry`; `CallbackKit`, the backends and a system class of the SessionManager that starts a new session of the operations at a resuming start; the errors `CallbackKitError`, `CallbackKitAborted`, `CallbackKitStale`, `CallbackKitTooDeep`, `CallbackKitBadAnswer`, `CallbackKitWrongThread`, `CallbackKitUnavailable`) and `CallbackKit-Tests` (group `CallbacksTests`, over the CallbackKitTestPlugin: nesting, errors and Proceed, terminate, the debugger's Restart, a simulated restart, 300,000 calls with scavenges; on WebAssembly only the unavailable cases run). `tests/callbackkit/restart.st`, run twice on a copy of an image with both packages, saves the image from inside the blocks of two operations and checks that both callers get `CallbackKitStale` after the restart and that no id of the earlier session reaches the plugin. Opt-in: `packaging/batteries/load.st` loads neither group.
* plugins/CallbackKit (WP-D1 of the callback kit, Phase 2 SPEC 4.2): plugin C code can ask the image in the middle of a primitive and use the answer. The library call runs on a C stack of its own (the coroutine backend: TimSort's switch generalised to a size per stack, x86-64 System V and AArch64, Fibers on Windows). A pending callback makes the primitive answer the operation object, and the image sends the same primitive again with the answer. Engine side `cbk.h` (`cbk_call`, values NIL BOOL INT FLOAT UTF8 LATIN1 UCS4 BYTES INTS); glue side `cbkGlue.h` (`cbk_run`, op.buffers destinations, conversions both ways, `CBK_PRIMITIVES` = `primitiveCallbackClose` and `primitiveCallbackInfo`); at most 64 live operations per plugin (`PrimErrLimitExceeded` beyond); packed ids with a FIFO of free slots; numbered requests (a mismatched answer number is refused); bad answers refused with `PrimErrCallbackError`, the op left pending; a request that cannot be made for lack of room answers the op with the bytes it needs; `CBK_WRONG_THREAD` from other threads; unload refused while operations live; `PHARO_CBK_BACKEND=none`. No backend on Emscripten, 32-bit targets or shadow-stack hosts. One static library with hidden visibility (`pharo_add_callback_kit`). `tests/run-c-tests.sh` has the lanes core, coro, coro-asan, rules, cross-win and wasm. plugins/CallbackKitTestPlugin is completed on the kit (callN, callArgs, nest, depth, sink, wrong thread, and the WP-D0 probe step). It is a builtin on Emscripten that refuses every operation. `tests/kitstack.st` holds the proofs on the real VMs (41 cases on P12-P15, the release and the assert CoInterpreter).
* vm-plugins-primitives.st (the submodule) at its branch `phase2` 3c555c4, which merges master's ccbb8c2 (`VM-Plugins-Primitives-Overrides-LibGit`, which `packaging/batteries/load.st` and `packaging/bloc/load.st` of pharo-12 load) and 6e47e53: a merge of this branch into pharo-12 keeps the libgit2 override (take this side of the gitlink; it contains pharo-12's). Also: a job of an owner that collects, delivered done and then dropped, is discarded when the image collects it (`AsyncJobFinalizer`); a terminated dispatcher starts its successor, so the waits already blocked end, and a suspended one is replaced; the hashed-collection overrides test the size of the receiver first (receivers below 4 keys and other classes run Pharo's code at once)
* vm-plugins-primitives.st (the submodule) has the image's half of the asynchronous jobs: the package `AsyncJobs` (group `Async`): `AsyncJobs` (the pool's threads and statistics, `newJobFor:` for the plugins with jobs of their own, the probe jobs, a dispatcher process at `lowIOPriority` that delivers the ends of the jobs from the one pool semaphore, a stepper process in slice mode, a system class of the SessionManager that marks the jobs of an earlier session stale at a restart), `AsyncJob` (`wait`, `waitTimeout:`, `result`, `cancel`, `state`, `progress`, `whenDone:`, `discard`), `AsyncJobsPrimitives` and the errors `AsyncJobFailed`, `AsyncJobCancelled`, `AsyncJobStale`, `AsyncJobsLimit`, `AsyncJobsUnavailable`; the package `VM-Plugins-Services` (group `Services`): `VMServices mayWait` (false on WebAssembly while an FFI callback runs) and `VMWaitInCallback`; their tests `AsyncJobs-Tests` (group `AsyncTests`). Opt-in: the batteries image loads the groups it loaded before. `tests/async/restart.st` checks a save and a restart with running jobs. The submodule also brings, in its `Overrides`, `Dictionary>>#collect:`, `#select:`, `#associationsSelect:`, `#select:thenCollect:`, `#reject:thenCollect:`, `Set>>#select:` and `Bag>>#select:` with their answer grown once to its final capacity (packages `-Collections-Support`, `-Collections`): Pharo's code grows the answer while it adds, which takes a time quadratic in the size for some capacities (31 to 174 s for `collect:` over a Dictionary of 1,000,000 SmallIntegers, ByteStrings or ByteSymbols, 0.2 to 0.8 s with the overrides); only the order in which the answer enumerates may differ.
* Plugins: the AsyncJobsPlugin (`plugins/AsyncJobsPlugin`, protocol 1, `AsyncJobsPlugin 1.0`), the generic primitives of the asynchronous jobs: `primitiveInfo`, `primitiveConfigure`, `primitiveNextFinished`, `primitiveState`, `primitiveCancel`, `primitiveDiscard`, `primitiveRunSlice` and `primitiveSubmitProbe` (noop, spin, sleep, fail); natively an external plugin, a builtin on Emscripten, built with `FEATURE_ASYNC_JOBS`. On Emscripten `vm_resume()` runs the steps of the jobs after each slice: a whole slice when the image sleeps, a quarter of one after a busy slice, and a sleeping VM then answers `VM_BUSY`. The pool's semaphore is now signalled only when the completion ring goes from empty to non-empty (the image drains it until it is empty before it waits), and a worker takes its next job in the lock hold that finishes the previous one: 1000 noop jobs in flight cost 2.42 us each on 4 threads (2.85 before) and 0.97 us on 1 thread (1.56). `tests/async/ci-load.st` prints `AsyncJobsPlugin 1.0 threads <N> ok`; `tests/async/latency.st` measures the round trip and throughput.
* VM core: asynchronous jobs for plugins (`include/pharovm/asyncJobs.h`, `src/common/sqAsyncJobs.c`, option `FEATURE_ASYNC_JOBS`, ON). A plugin describes long native work as a step function over a state it owns; natively the core runs the steps on a pool of up to 64 threads (min(4, CPUs) by default, created at the first submits, 4 MiB stacks, asynchronous signals blocked, named `pharo-async-N`), and in `async_run_slice` on the calling thread with `threads: 0` and on Emscripten. Ids are SmallIntegers (`1 << 56 | nonce16 << 40 | generation20 << 20 | index20`, at most 65,536 jobs), lanes run one job at a time in submit order, an owner per plugin load cancels its jobs and waits until none of their steps runs at unload, and every finished job enters a completion ring once and signals the pool's one external semaphore. libPharoVMCore exports the 15 `async_*` functions, versioned by `async_protocol()` (1), not by the interpreterProxy. `tests/async/run-c-tests.sh` runs the lanes unit (clang, gcc), asan, tsan (with a 10 s soak of 8 submitter loops against 4 workers), stress (1000 shutdowns of 64 running and 1000 queued jobs), fork, signals, wasm (wasm64 on node), cross-win (compile only) and semtable.
* Submodules: sqlite.st aa6a056 -> 02bf86b (the rows before a failure are delivered, then the failure; `SQLiteCursor>>#nextBatch`, the batch source protocol of lazy sequences; a 16-row first batch doubling to `rowsPerBatch` for a cursor first read by `nextBatch` and for `valueOf:`), simdcsv.st ca12099 -> 74b042d (public `SimdCSVReader>>#nextBatch`, `skipFailed`, `isClosed`, `firstBatchBytes:`; `upToEnd` builds its batches in place), pcre2.st f33e0eb -> f6ccbb0 (`PCRE2MatchCursor`, a pull form of the scan, one plugin call per batch)
* docs/SQLite.md: sqlite.st's first batch (`SQLiteLimits>>#firstBatchRows`, 16 by default): a cursor whose first pull is `nextBatch` (lazy sequences), and `valueOf:`, fetch 16 rows at the first call of the plugin and twice as many at each later call, up to `rowsPerBatch` (256); `next`, `atEnd`, `do:`, `rowsOf:` and `execute:` keep full batches. The sqlite.st submodule moves with the main session's merge of sqlite.st `phase2-firstbatch`.
* VM (GC option C, variant S2; agy's review of workflow 5): an allocation primitive grows old space without a global GC as long as the heap stays within `heapGrowthToSizeGCRatio` of its size at the last global GC plus `growHeadroom`, the free space that a global GC keeps beyond the ratio (`SpurMemoryManager>>#growOldSpaceWithinGCRatioFor:`; the ratio stays 0.333, and a ratio of 0 grows nothing there). Pharo 15's bench-pipe W2-eager-interval at 1e6 ran a global GC in the middle of every call and took 1.126x M's time (6 calls with every GC, 10 paired rounds); every bench-pipe line at 1e6 and 1e7 on Pharo 12, Pharo 15 and the batteries image is now faster than M (0.57-0.84 of M's total time, best calls 0.30-0.83), the 145-cell eager set within 2 % of M and of the previous tree after the decoy reruns. The cost: old space and VmHWM one growth step (16 MB) higher during such loops (HWM 126 / 145 / 188 MB against 111 / 130 / 157); after an explicit GC, and in ret/retauto/retbig, as before
* VM (variant S2): an automatic GC gives back a large empty segment only as long as `lowSpaceThreshold` stays free (with a threshold raised above the remaining free space, it gave back a 112 MB segment, left 22 MB free and signalled the low-space semaphore), and, in an allocation primitive's GC, room for the object it runs for (it gave back the 64 MB segment that could hold a 10 MB object and mapped a fresh one at once). A segment given back so that the next allocation grows old space for again marks a loop of such objects: the automatic GCs then keep large empty segments mapped until one stays unused for a whole cycle (a loop allocating a 35-85 MB Array that dies before the next automatic GC unmapped and remapped it every cycle and ran a global GC that freed nothing per Array: +47 % to +79 % against M; now one give-back per loop, +9 % to +12 % against M over 8 iterations). One dropped burst still goes back at the GC that collects it; a second one right after it counts as a loop and stays until a GC finds it unused or the explicit GC
* VM: an allocation primitive whose growth of old space is refused (the OS, or in WebAssembly no free range of the old-space window) gives back the empty segments that the GCs kept below `shrinkThreshold` and tries once more (`giveBackEmptySegmentsAfterARefusedGrowth`): in WebAssembly a 245 MB Array after a dropped one ran out of memory, since the growth step mapped after giving back the first one's segment split the hole it left
* VM: `Smalltalk vm parameterAt: 55 put:` refuses a ratio above the largest C float (3.4028234663852886e38, also 1.0e39 and 1.0e300), which the VM stored as +infinity (no ratio-triggered global GC any more; pharo-12 does the same); writing vm parameter 67 forgets a refused growth only when the limit rises (writing the same value or a lower one made the allocation primitives ask the OS again for what it had refused); the eden-overflow tests of `primitiveNew`/`primitiveNewWithArg` reach the primitive's failure in 32 bits too
* Corrections to the entries below: "within 2 % of M and of P" (the first entry) held after the confirmation reruns for the 145-cell set, not for bench-pipe's Pharo 15 W2-eager-interval at 1e6, which was a real slowdown against M (above, now fixed); "no longer gives back a growth step that leaves less than `lowSpaceThreshold` free" (the fifth entry) held for the explicit GC and for segments up to one growth step beyond what the GC keeps, not for larger ones under S2 (above, now fixed)
* VM (GC option C with variant S2), measured against pharo-12's policy (M) and 80e5b567a (P), native and WebAssembly: the explicit GC gives back as M; the automatic GC keeps at most a third of the live heap more than M, and no large empty segment; eager pipelines at 1e7 are 16-34 % faster than M (W1-eager-array 16-20 %, W1-eager-interval and W2 26-34 %) and as fast as P, steady `collect:` and the 145-cell eager regression set (lazy.st 334ad06) within 2 % of M and of P after the confirmation reruns. The cells that the review of workflow 4 found slower than M are not slowdowns of the policy: batteries `select:`/`reject:` on an Array of 1e6 depended on the cell run before them (within 1 % with a new cell order each round), and bench-pipe's Pharo 15 W2 at 1e6 is a GC-phase transient after W1-eager-array (M's best call; the same per call, and 19 % faster on the W1-eager-array line before it)
* WebAssembly VM: `Smalltalk vm parameterAt: 67 put:` keeps `maxOldSpaceSize` within the old-space window too (0 or a larger value means the window), in whole WebAssembly pages, as `--maxOldSpaceSize` (`SpurMemoryManager>>#setMaxOldSpaceSize:` stores `sqMaxOldSpaceSizeFor()`, which `pharovm/common/sq.h` makes the value itself on native VMs); `vm_init()` no longer checks `PHARO_WASM_OLD_SPACE_BASE` against new space before new space exists, nor exits from there on a bad setting (the first segment reports it, as before). New checks in lanes 22-old-space and 56-memory-unit
* VM: setting `maxOldSpaceSize` (vm parameter 67) forgets a growth of old space refused since the last global GC, so that an `OutOfMemory` handler that raises the limit and retries gets the growth without a global GC first (`SpurMemoryManager>>#setMaxOldSpaceSize:`). New simulator tests of option C's fixes in `VMSpurOldSpaceGarbageCollectorTest` (`#testRaisingMaxOldSpaceSizeForgetsARefusedGrowth`, `basicNewTenured: -1` with free space, `new: 4` on a full eden, the give-back before growing under `shrinkThreshold` and under `maxOldSpaceSize`)
* VM: `Smalltalk vm parameterAt: 55 put:` allocates its answer (the previous ratio) only after it accepted the new ratio, so a refused one allocates nothing. New tests in `VMPrimitiveTest` for a SmallInteger ratio (accepted), -1, -infinity and a SmallInteger that no double holds exactly (refused)
* VM: an automatic or explicit global GC no longer gives back a growth step that leaves less than `lowSpaceThreshold` free (`SpurMemoryManager>>#attemptToShrink`: it did when between `growHeadroom` and `growHeadroom` + `lowSpaceThreshold` was free), and `SpurSegmentManager>>#releaseEmptySegmentsLargerThan:keepingFree:` counts the free chunk that a segment takes (`segSize - bridgeSize`) in differences that cannot wrap. New tests `VMSpurOldSpaceGarbageCollectorTest>>#testReleasingAnEmptySegmentMayLeaveExactlyTheFreeSpaceToKeep` and `#testExplicitGCGivesBackNothingThatLeavesLessThanTheLowSpaceThreshold`
* VM (GC option C, variant S2, the user's choice): a global GC that the VM runs on its own gives back an empty segment larger than what it may keep plus `growHeadroom` (`reclaimedSpaceToKeep` + 16 MB) whatever free space that leaves, as 8b2f2f3e7 did; only a segment up to that size stays while giving it back would leave less than `growHeadroom` free (`SpurSegmentManager>>#releaseEmptySegmentsLargerThan:keepingFree:`). After one dropped Array of 240 MB, the next automatic GC leaves 87 / 95 / 122 MB of old space on Pharo 12 / Pharo 15 / the batteries image instead of keeping its 256 MB segment (338 / 346 / 374 MB). New test `VMSpurOldSpaceGarbageCollectorTest>>#testGlobalGCGivesBackAnEmptySegmentBeyondOneGrowthStepWhenLittleOtherFreeSpaceRemains`
* `SpurMemoryManager>>#giveBackEmptySegmentsBeforeGrowing`: its comment no longer says that the empty segments could block a growth under maxOldSpaceSize (there `makeRoomInOldSpaceFor:` fails before its GC and the image's explicit GC gives them back; c8cfc7b45's message said it too); it says that nothing is given back at or below shrinkThreshold, as in the explicit GC, and that such a call may count two shrinks (agy's review of workflow 4, A1).
* WebAssembly VM: `maxOldSpaceSize` (vm parameter 67) is at most the old-space window (`sqMaxOldSpaceSizeFor`, then `sqWasmMaxOldSpaceSize`; 512 MiB by default; `--maxOldSpaceSize` can only lower it), so that an allocation primitive knows, without trying and logging "Cannot allocate", that old space cannot grow past it.
* VMMakerTests: the counter-review's simulator checks of the GC branch as tests (`primitiveNewMethod` after a moving GC and beyond `maxSlotsForAlloc`, `basicNewTenured: nil`, small objects on a full eden, a chunk one allocation unit too large, the snapshot's give-back).
* VM: `Smalltalk vm parameterAt: 55 put:` (heap growth ratio) fails with PrimErrBadArgument on a negative, infinite or NaN value and keeps the ratio (-1 made every scavenge run a global GC, 17x slower; NaN none, old space grew without bound).
* VM (GC policy, branch `pharo-12-gc`): an automatic global GC gives back an empty segment larger than what it may keep (`toKeep`, was `toKeep + growHeadroom`), but only while at least `growHeadroom` (and `lowSpaceThreshold`) of free space remains (`releaseEmptySegmentsLargerThan:keepingFree:`): it unmapped a large segment and mapped a fresh 16 MB one in the same GC.
* VM (GC policy, branch `pharo-12-gc`): when the global GC of an allocation primitive finds no chunk for the object, the empty segments it kept for it go back to the OS before old space grows (`giveBackEmptySegmentsBeforeGrowing`, as the image's explicit GC would).
* VM (GC policy, branch `pharo-12-gc`): after an allocation primitive's global GC found no room and old space could not grow, `makeRoomInOldSpaceFor:` skips its GC only when the image calls it again for the same object with at most the image's GC in between (`failedRoomBytes`; cleared as soon as it makes room); it held back the VM's GCs for any object until two more global GCs (a caught OutOfMemory, then 40 dropped 32 MB Arrays: 1354 MB of old space against 106 MB). A growth that the OS refused is not asked again before the next global GC (`noteFailedGrowthBy:`, `growthFailedSinceLastGlobalGCFor:`); a refusal in the simulator answers nil as in C.
* VM (GC policy, branch `pharo-12-gc`, on the entry below): `shrinkThreshold` (vm parameter 24) gates the give-back of large empty segments again (an image that raised it lost them at every automatic global GC); an allocation that cannot be satisfied runs one global GC before `OutOfMemory` again, the image's: the allocation primitives run none of their own when old space cannot grow (`maxOldSpaceSize`), when the object is larger than old space (no GC can free a chunk that large), or while at most one global GC ran since their last one found no room (the image's, before its retry). Old space after an automatic GC with `shrinkThreshold` 2 GB: 87 -> 338 MB, as before option C; full GCs before `OutOfMemory`: 2 -> 1 at `maxOldSpaceSize` and for `ByteArray new: 1 << 40`.
* VM (GC policy, branch `pharo-12-gc` for the user's decision; option C of the review of the entry below): `Smalltalk garbageCollect` (`primitiveFullGC`) and the GC of a snapshot give back to the OS every empty segment beyond the headroom again, exactly as before that entry (a burst of 480 MB, dropped: old space after one explicit GC 548 -> 78 MB on Pharo 15, RSS 527 -> 99 MB, the same as before it). The allocation primitives (`primitiveNewWithArg`, `primitiveNew`, `primitiveNewMethod` for objects too large for eden, and `basicNewTenured`/`basicNewTenured:`, primitives 596/597) no longer fail into the image's `Behavior>>#handleFailingBasicNew:`, whose `Smalltalk garbageCollect` would now give back the space that a loop of large allocations reuses: `SpurMemoryManager>>#makeRoomInOldSpaceFor:` grows old space within the GC ratio, else runs the VM's own global GC and grows old space if that GC freed no chunk large enough, and the primitive fails only if old space cannot grow (`maxOldSpaceSize`, the OS). An object that eden could hold still fails at once into the scavenge that its allocation scheduled. A global GC that the VM runs on its own keeps mapped at most `max(growHeadroom, heapGrowthToSizeGCRatio x space in use, 2 x the object whose allocation ran it)` of the space it reclaims (`reclaimedSpaceToKeep`, `bytesToKeepForAllocation`), and gives back any empty segment larger than that (a one-off `Array new: 30000000`, 240 MB in a 256 MB segment, stayed mapped after any GC on Pharo 12 and 15 with every earlier policy; now gone at the first global GC). Native Cog, batteries image: `collect:` on an Array of 1e6, calls without a GC 13.33-13.38 ns per element, none faulting (pharo-12-phase2 13.33-13.63; before the entry below 14.6-15.6, 16 of 32 faulting); a burst of 6e6 small Arrays dropped: old space after the automatic GC 223 MB (542 with the entry below, 172 before it). `basicNewTenured:` with a negative or non-integer size fails with `PrimErrBadArgument` and leaves the stack alone (it replaced the receiver and argument by an empty instance, then failed with a generic code). New tests in `VMSpurOldSpaceGarbageCollectorTest`
* VM: a global GC gives back to the OS at most the old space that the program left unused since the previous global GC (`SpurMemoryManager>>#attemptToShrink`, new variable `totalFreeOldSpaceBeforeGC`, set when the GC starts). It unmapped every empty segment beyond the headroom, including the one that `new:` had just grown and filled: with `primitiveNewWithArg` growing old space for large objects, a loop of `collect:` on an Array of 1e6 grew a 16 MB segment, faulted in fresh pages for two Arrays, and lost the segment at the next GC, every 5 calls (batteries image: 4 mmap and 3 munmap of 16 MB in 16 calls, 1,953 page faults per 8 MB Array). The segment now stays mapped while it is used, and goes at the first global GC after a cycle without use; the saved image is the same size (`prepareForSnapshot` trims free space). Native Cog, batteries image, `collect:` on 1e6, 40 calls: calls without a GC 16.0-16.2 -> 14.2-14.3 ns per element (12e086a34: 14.1), 18 -> 4 of 32 faulting; bench-pipe eager lines at 1e7 (P12/P15/batteries, best of 3 rounds) 75.0/81.3/86.9 -> 51.2/55.6/56.7 ns (Interval) and 105.4/111.0/118.3 -> 84.1/89.5/90.2 ns (Array), P15 1e6 Array pipeline 185.4 -> 141.7 ns; on P12 and P15, 30 calls of `collect:` + `select:` at 1e6 run 15 global GCs instead of 29 and 60 calls of `select:` 20 instead of 30. Old space stays at the cycle's peak (+16 MB on these heaps) until such a GC; the peak RSS is unchanged. New tests in `VMSpurOldSpaceGarbageCollectorTest`
* JIT (ARM64, RISC-V, ARMv5): the Cogit flushes the instruction cache after every machine-code pass that unlinks a send while it frees a closed PIC. `Cogit>>#unlinkSendsToFree` cleared `codeModified` before its own scan, so when the caller's first pass had already rewritten a send (or a PIC literal) and freed a PIC, and no send to a freed method was left, the caller's flush was skipped (`unlinkSendsLinkedForInvalidClasses` after a full GC that frees two classes, a send's and a PIC case's; `followForwardedMethods`; `mapObjectReferencesInMachineCodeForBecome`), and `unlinkSendsTo:andFreeIf:` never flushed once it had freed a PIC. Upstream OpenSmalltalk flushed inside `unlinkSendsToFree`; pharo-vm moved the flush to the callers' `enableCodeZoneWriteDuring:flushingCacheWith:`. Now `unlinkSendsToFree` only sets `codeModified`, `followForwardedMethods` and `freeUnmarkedMachineCode` clear it first as the other callers do, and `unlinkSendsTo:andFreeIf:` flushes when it is set. On x86_64 the flush is a no-op, so only the simulator shows it: new `VMClassIndexReuseTest` cases on 5 ISAs (`DummyProcessor` counts the flushes). Found by review.
* JIT: after a full GC frees a class, a jitted send site or closed-PIC case that was linked for it no longer runs its methods for the instances of the class that gets its class-table index next. Send sites and PIC cases use class indices as tags, which do not keep a class alive; `SpurMemoryManager>>#expungeDuplicateAndUnmarkedClasses:` set unmarked (and duplicate) entries to nil and moved `classTableIndex` back, so the next class created got the freed index, and the stale sites dispatched its instances to the freed class's machine code: wrong answers (an anonymous `WideString` subclass answering `isWideString` false at a site linked for an anonymous `ByteString` subclass) and, when the layouts differ, inst-var reads and writes past the end of the receiver (heap corruption, VM crashes; `tests/class-index-reuse`). Pre-existing upstream Cog/Spur behaviour; the StackVM was not affected (its method cache is flushed before every full GC). Now the memory manager notes that it freed an entry (`classIndicesFreed`, also set when `allInstances` purges a duplicate entry or a class-table scan drops an unhashed one that was not forwarded: a forwarded one was already forgotten by `postBecomeAction:`), and after such a GC, before the mutator runs, `StackInterpreter>>#forgetFreedClassIndices` flushes the method cache and has the Cogit unlink every send whose tag is no longer a valid class index and free every closed PIC with such a case (`Cogit>>#unlinkSendsLinkedForInvalidClasses`, as after a class become). `isValidClassTag:` also rejects a forwarded entry (a becommed class), and the PIC check (`picHasInvalidClass:`, which replaces `picHasForwardedClass:`) uses it, so closed PICs with a case for a becommed class of index 4096 or more are freed too: `isForwardedClassIndex:` compared the class index, not its page, with the number of class-table pages (it is kept in the API, fixed). Nothing more is done after a GC that frees no class; on a full 16 MB method zone (60,000 jitted methods) the pass adds about 5 ms to a full GC of 175-190 ms. Tests: `VMClassIndexReuseTest` (VMMakerTests, without Unicorn: a monomorphic send and a two-case closed PIC across a full GC that frees a class of 8 slots and a class of no slot that takes its index, a high-index becommed class, and live classes that stay linked) and `sh tests/class-index-reuse/run.sh <vm-dir> <image>` (`layout.st`, `dispatch.st`). `Spur64BitMMLECoSimulator>>#longAt:put:` stores the negative values that `longAt:` answers for headers with their top bit set, so that a full GC with a cogit completes in the simulator. The fast interpreter of the WebAssembly VMs (`cmake/emscripten/fastInterpreter.py`) counts `forgetFreedClassIndices` among the functions that use the method cache and the at cache (it empties both, as `primitiveFlushCache` does), without which `make wasm` stopped with "other functions use the methodCache than it knows".
* VM (Cog): a jitted external (named) primitive that fails with `PrimErrNoMemory` no longer reads its method's header at the method's address from before the retry's GCs. `CoInterpreter>>#ceActivateFailingPrimitiveMethod:` retries such a primitive after a scavenge and then after a full GC, which can move the method, and then read the header through its stale argument instead of `newMethod` (which the GC updates) to choose between machine code and the interpreter: the choice came out the same, since `activateNewMethod` looks again, but a debug VM failed the `isCogMethodReference:` assert and a release VM read memory that the full GC may have released. New probe `tests/prim/run.sh` (a test plugin whose primitive fails with `PrimErrNoMemory`; on a debug VM, 19 of its 20 rounds failed the assert before the fix, none after).
* libgit2: the batteries and Bloc images no longer abort the VM at their first https clone through Iceberg. They are built on the VM of files.pharo.org (libgit2 1.4) and kept its layouts of the LGit structures under the libgit2 1.9 of this repository's VMs: `git_clone_options_init` wrote 416 bytes into a 408-byte `LGitCloneOptions`, and a later `free()` aborted (in libcrypto, reading the CA bundle). The fix is the package `VM-Plugins-Primitives-Overrides-LibGit` of vm-plugins-primitives.st (Pharo 13 to 15, group `Overrides`), whose override of `LGitLibrary>>#initializeStructures` computes the layouts again when the image starts under another libgit2: the batteries image loads it with its group `Overrides` (`load.st` now fails without it), the Bloc image files it in from the submodule `plugins/UtilsPlugin/vm-plugins-primitives.st` (now at ccbb8c2, vpp master with that package; `BLOC_VMPLUGINSPRIMITIVES` for another checkout; the `bloc` job checks the submodule out). New test `tests/libgit2/https-clone.sh` (relative or absolute paths; no network: a closed port, a local TLS smart-HTTP server with a test CA, trusted and untrusted (the untrusted case needs the stack's libgit2 with patch P1: on a libgit2 1.4.4 VM the clone succeeds and the case fails), and the size of `LGitCloneOptions` against the loaded libgit2's), run by the new job `https-clone` on both images with the VM of each Linux zip; the release waits for it (docs/CairoStack.md).
* VM (GC policy, branch `pharo-12-eager` for the user's decision): `primitiveNewWithArg` (`new:`, `basicNew:`) grows old space and retries when an object too large for eden (more than `maxSlotsForNewSpaceAlloc` slots, 512 KB on 64 bits) finds no free chunk, as long as the heap stays within `heapGrowthToSizeGCRatio` (vm parameter 55, a third) of its size at the last global GC, the ratio at which a scavenge runs one. It failed at once, and `Behavior>>#handleFailingBasicNew:` ran a global GC, which frees only the large objects already dropped and so leaves no headroom: eager `collect:`/`select:`/copies of 65,536 elements or more paid a global GC (65 to 120 ms on the 75 to 120 MB heaps of Pharo 12, 15 and the batteries image) for nearly every Array. Native Cog, mean over 40 calls, ns per element at 1e6 (P15 / batteries): `collect:` 110 → 48 / 134 → 38, `collect:` + `select:` + `inject:into:` 147 → 113 / 169 → 106 (P12: `collect:` 90 → 41, the pipeline unchanged); the Phase 2 benchmark (best of 5, Lz image) 166 → 58 (Interval) and 249 → 154 (Array); wasm 173 → 63 and 307 → 247. Unchanged below 65,536 elements and at 1e7 (an 80 MB Array exceeds the third of the heap: one global GC each, as before). Plugins keep their own handling (`instantiateClass:indexableSize:` still fails at once). New tests in `VMSpurOldSpaceGarbageCollectorTest`
* VM: the scavenger no longer aborts ("Could not allocate new object in the old space") when it tenures a survivor larger than the grow headroom while old space has no free chunk for it: `SpurGenerationScavenger>>#copyToOldSpace:bytes:format:` grew old space by `growHeadroom` only (16 MB by default, `vm parameterAt: 25`), now by at least the survivor's size. Eden admits objects up to `maxSlotsForNewSpaceAlloc` slots (`--maxSlotsForNewSpaceAlloc`, `vm parameterAt: 12 put:`), so a 24 MB array with `--maxSlotsForNewSpaceAlloc=4194304 --edenSize=64M`, or an 8 MB one with `--maxSlotsForNewSpaceAlloc=2000000` and a 4 MB headroom, crashed the VM at its first scavenge. New test `VMSpurScavengerTest>>#testTenuringASurvivorLargerThanGrowHeadroomGrowsOldSpaceEnough`
* Native VMs: the ZipPlugin (VMMaker's InflatePlugin and DeflatePlugin) is built on every platform (`FEATURE_PLUGIN_ZIP` now defaults to ON, not only on Emscripten), as the external plugin `libZipPlugin`, which the CI jobs load (`plugins/ZipPlugin/tests/ci-load.st`). Pharo 12 to 14, and Pharo 15 with `VM-Plugins-Primitives-Overrides` (the batteries image), gzip the 46.8 MB `.sources` of Pharo 15 in 2.0 s instead of 19.0-20.7 s, gunzip it in 1.1-1.5 s instead of 2.4-2.8 s and compute its CRC-32 in 0.1 s instead of 0.7-0.8 s, with the same bytes (gzip 1.8 to 10 times faster from 1 KB to 1 MB, and at least as fast at 100 bytes); a stock Pharo 15 does not call the plugin and is unchanged. The deflate primitive's check of the hash tables (`DeflatePlugin>>#deflateStateIsValidUpTo:chainLength:`) no longer stops at the first bad entry, so that it compiles to vector code: it took 23 us per call, which made a gzip of 100 bytes 16 % slower than the Smalltalk code; now the bitwise or of the 64K entries decides in one pass when it is below `blockPosition` (the first block of every stream), else their maximum, with the same answers (lane 86 has 4 more cases)
* VM: loading an image empties the chain of the processes suspended in same-thread callouts (special object 11, `SuspendedProcessInCallout`; `Smalltalk specialObjectsArray at: 12`). A snapshot taken inside a callout (from a callback, for instance) saved that chain, and the next session kept it, although the C frames of those callouts are gone: the slot held a dead Process forever, which `popSameThreadCalloutSuspendedProcess` would resume. `StackInterpreter>>#initializeInterpreter:`, which the CoInterpreter runs too, now stores nil there after the special objects are read, and unlinks the processes of the saved chain (their `nextLink`, which `addLastLink:toList:` expects to be nil, so that the run queue and the semaphore lists stay sound whatever the image does with them; `StackInterpreter>>#emptyTheCalloutChain`) (`VMCalloutChainTest`). Such a process cannot go on meaningfully: its context still holds the callout's receiver and arguments with the method that `ptEnterInterpreterFromCallback:` pushed on top, so resumed it would take that CompiledMethod for the callout's answer; the image can terminate it, which runs its unwind blocks
* VM: the table of external semaphore signals grows under its lock. `ioSetMaxExtSemTableSize` (primitive 49, `VirtualMachine>>#maxExternalSemaphoresSilently:`, also run by `maxExternalSemaphores:` when the image's ExternalSemaphoreTable fills up) reallocated the table without `requestMutex` while other threads and signal handlers (the FFI worker, the socket resolver, OSProcess's SIGCHLD handler, the FilePlugin's callbacks) signalled it through `signalSemaphoreWithIndex`: a signal could be written into the freed table or lost in the copy, which the image's own comment warns of. The realloc and the clearing of the new entries now hold `requestMutex` with the asynchronous signals blocked, as the signallers do; `signalSemaphoreWithIndex` reads the table's size under the lock too (index 0 is still ignored without it), the mutex is created before the first table, and a failed realloc keeps the old table. New test `tests/semtable/run.sh` (`semtableTest.c`: threads signal indices 1..2048 while the VM thread grows the table 8 times, 300 rounds, under ThreadSanitizer and AddressSanitizer, every signal delivered once; before the fix TSan reports the race and ASan a heap-use-after-free or lost signals). A signal costs the same as before (354 ns in a loop on one thread, mostly its two `pthread_sigmask` calls)
* VM: growing the table of external semaphore signals no longer allocates while it holds `requestMutex`. `ioSetMaxExtSemTableSize` called `realloc` under the lock, and `signalSemaphoreWithIndex` runs in signal handlers (OSProcess's SIGCHLD handler and its forwarded signals): a handler that interrupted a thread inside `malloc` or `free`, holding the malloc arena's lock, waited for `requestMutex` while the VM thread, holding `requestMutex`, waited in `realloc` for that arena lock, a deadlock (likely with one malloc arena: small machines, containers, musl). The grown table is now allocated and zeroed before taking the lock; under the lock the old entries are copied and the tables swapped; the old table is freed after the lock is released. New lane `malloc` in `tests/semtable/run.sh` (`semtableMallocTest.c`: threads malloc and free while a signal handler signals the table and the VM thread grows it, `MALLOC_ARENA_MAX=1`, no tcache, 5 s watchdog): before the fix it deadlocks, after it runs clean.
* VM: the counters of the external semaphore table are read and written atomically (pre-existing since 12e086a34). The VM thread's drain loop (`doSignalExternalSemaphores`) read each entry's `requests` count without `requestMutex` while other threads incremented it under the lock, and the heartbeat and aio threads read `checkSignalRequests` (`isPendingSemaphores`) while signallers set it: C11 data races, which a compiler may tear, hoist or cache (every signal was still delivered in every run). The drain and `isPendingSemaphores` now load with acquire, the increment is a relaxed atomic add and the flag's stores release (`__atomic` builtins; volatile accesses fenced by `MemoryBarrier` under cl.exe). `tests/semtable/semtableTest.c` now drains while the threads signal and polls `isPendingSemaphores` from another thread: ThreadSanitizer reported both races before, none after.
* VM: `signalSemaphoreWithIndex` compares its 64-bit index with the table before narrowing it to an int: an index such as 2^32 + 1 or -(2^32 - 3), which C callers can pass (the function is exported), wrapped to a valid entry and signalled index 1 or 3; `INT64_MIN` overflowed. Index 0 is still ignored; a negative index answers 0 and fails a debug assert again (lost in the earlier fix); an index past the table answers 0. `semtableTest.c` checks 13 such indices first: before the fix 5 answered 1 and signalled indices 1, 3, 5 and 2048 (UBSan: signed overflow), after it none.
* VMMaker: a VMMaker image started under a HOME other than the one it was built in no longer stops the generation with "SubclassResponsibility: ReSlangRedundantTypeDeclarationRule class had the subclass responsibility to implement #ruleName" (a reused `WASM_VMMAKER_IMAGE`, or a scratch HOME per run). `cmake/vmmaker.cmake` passed `--no-default-preferences` after the subcommand (`perform`, `save`, `st`), where `PharoOptionsHandler>>#isOmittingPreferences` (which looks only at the first image argument) does not see it, so the preferences still ran, and `SystemSettingsPersistence class>>#resumeSystemSettings` rebuilt the settings tree whenever the computerUUID of `HOME/.config/pharo` differed from the image's, asking every rule for its class-side `ruleName`. The flag now comes before the subcommand in the three commands (the preferences are skipped: a fresh HOME stays empty), and the rule has a class-side `ruleName` (either fix alone lets the old order or the old image generate). The generated C is byte for byte the same
* Slang: a `<doNotGenerate>` method no longer removes the translation of another method whose C name is its selector. `MIDIPlugin>>#primitiveMIDIParameterGet:` and `#primitiveMIDIParameterSet:value:` are SmartSyntax primitives named `primitiveMIDIParameterGet` and `primitiveMIDIParameterSet` in C, the selectors of their unary simulation stubs; `CCodeGenerator>>#addMethodFor:selector:` let a stub added after its primitive remove it, and the code generator adds the methods in the order of the class's selectors (identity hashes, which change from one VMMaker image build to the next): depending on the image, `MIDIPlugin.c` lacked one or both functions, which `primitiveMIDIParameterGetOrSet` still called, and their entries in the export table. A stub now removes only a method translated from its own selector (a subclass override, as before). `MIDIPlugin.c` now has both in every image (checked in the image that lost both); MIDIPlugin is not built here, and the 25 other translatable plugins (3 of which fail to translate, as before) and every file that the build generates are the same as before. With this, the plugins also give the same C in every VMMaker image tried, as the files that the build generates do. New test `VMPluginSimulationStubTranslationTest` (both orders; the stub-last order fails with the old rule)
* VM: `lookupSelector:inClass:` and the lookup of `mnuMethodOrNilFor:` (`StackInterpreter>>#lookupMethodFor:InDictionary:`), when the selector in a slot of a method dictionary is a forwarder (a Symbol moved by `become:` or by pinning), stored the followed selector two slots too far (`fixFollowedField: index + SelectorStart`, where `index` already counts from the start of the dictionary): the answer was right, but the key two slots further was overwritten with that selector, or the store went past the end of the dictionary when the selector was in one of its last two slots. It now stores it into the selector's own slot, as `lookupMethodInDictionary:` does (the C changes only in that line of `lookupSelectorinClass` and `mnuMethodOrNilFor`, 32 and 64 bits). The bug predates this branch. New test `VMLookUpTest>>#testLookupSelectorInClassFixesAForwardedSelectorInItsOwnSlot` (fails in all 8 variants with the old line)
* JIT: the meta primitives 118 (`primitiveDoPrimitiveWithArgs`: `ProtoObject>>tryPrimitive:withArgs:`, `MirrorPrimitives class>>withReceiver:tryPrimitive:withArguments:`) and 218 (`primitiveDoNamedPrimitiveWithArgs`: `Context>>tryNamedPrimitiveIn:for:withArgs:`, what the debugger runs to step over a plugin primitive) are marked `#maycallback` in Cogit's primitive table, as 117 and 120 are. The primitive that they run may call back into the image, and a callback that compacts the code zone may move or free the method that called the meta primitive: machine code then returned from the C routine into stale code (a `Trace/breakpoint trap` in every run of a plugin primitive that calls back through 218, or through 118 running 218, from a jitted method, with ThreadedFFI or the plugin's own callbacks, whether the primitive then succeeds or fails). Machine code now calls them with `cePrimReturnEnterCogCode` as the return address (`compileInterpreterPrimitiveMayCallBack:flags:`), which returns through `instructionPointer` and `newMethod`: the same runs give the right answers, 20 compactions each. The perform primitives (83, 84, 100) and 188/189 need no mark: `executeNewMethod` never returns to the machine code that called them (checked with 84 and 100). In the C only the two rows of each cogit's primitive table change, from `{ 0, -1, 0 }` to `{ genNonImplementedPrimitive, -1, 1 }`: the mark needs a generator, and a row with a generator also makes `initialMethodUsageCount` answer 3 instead of 2 for the methods of primitive 118 or 218, as for 117 and 120, so that their machine code survives more code-zone compactions (said in `Cogit class>>#initializePrimitiveTable` and `Cogit>>#initialMethodUsageCount`; only the comment of the latter changes in the C); new test `VMCogitPrimitiveTableTest`
* VMMaker: the 48 return type mismatches that the Slang check reports in the interpreter, the cogits and the plugins of the build are intended, and say so with `<returnMismatch: #category because: 'why'>`: 44 `nilAsZero` (`nil`, 0, for no object or after a failure, which the callers test with `isNil`, `ifNil:`, `notNil` or `failed`: the allocators, `classAtIndex:`, `popObjStack:`, `lookupMethodFor:InDictionary:`, `maybeSplObj:`, `stackObjectValue:`...; debugging printers; `wakeHighestPriority` after `error:`), `arrayValueOf:` (`NULL` after `primitiveFail`), `printOopShortInner:` (a printer inlined as statements), and two typing gaps where the C converts nothing (`segmentMetadataFile:inImage:`, `stackPointerIndexForFrame:WithSP:`). No real bug: the generation log has no report and the C is byte for byte the same
* Slang: a check of the returns against the return types. After type inference, `SlangReturnTypeChecker` reports in the generation log, once per method and code generator, the methods whose returns Slang translates silently into something else: a value returned by a `void` method (`valueInVoid`), `^self` (`selfAsZero`, `selfAsValue`) or `nil` (`nilAsZero`, also the missing branch of `^c ifTrue: [x]`) returned as 0 by a method that returns values, a void call returned as a value (`voidAsValue`), a pointer, integer or float returned by a method of another kind of type (`pointerAsInteger`, `integerAsPointer`, `floatAsInteger`), the implicit `return 0` at the end of a method that returns values (`fallsOffEnd`); the 0s are reported only for methods whose value is used (sent in an expression, returned, `<api>`, exported or named as a literal), and primitives, struct accessors and macros are not checked. A method accepts an intended mismatch with `<returnMismatch: #category because: 'why'>`, which the translation ignores. The reports are warnings; `SLANG_RETURN_MISMATCH_ERRORS=1` (or `SlangReturnTypeChecker mismatchesAreErrors: true`) makes them an error that stops the generation. The check only reads the methods: the generated C is byte for byte the same (docs/SlangReturnTypes.md; `SlangReturnTypeCheckTest`)
* Slang: generating the C of the same sources twice gives the same files, byte for byte (the files that the build generates, in three VMMaker image builds; the translatable plugins, MIDIPlugin's since the `<doNotGenerate>` entry above, in every image tried). Slang's type inference (`SlangTyper`) visited the methods in the order of a Set of TMethods (their identity hashes, which change from run to run) and, when a type depended on a method or a local not typed yet, took the default type (sqInt) for it and kept the guess, so that a few locals and return types flipped between runs (for example `usqInt _index` or `sqInt _index` in `lookupSelectorinClass` and `mnuMethodOrNilFor` of the 32-bit `cointerp.c`, `_cacheTag` in the cogits' `populatewithPICInfoForfirstCacheTag`, `_canRetry` in `retryPrimitiveOnFailure`, the return type of `numPointerSlotsOf` in `cointerp.h`). Each pass of the fixed-point iteration now reads only the return types known when it starts, and a type that is yet to be inferred is waited for instead of guessed (`CCodeGenerator>>#type:ifAsYetUntyped:`); the methods whose types cannot be inferred stop being waited for, and their uses take the default type as before (`SlangTyper>>#giveUpStuckMethodsIn:`). Over 17 shuffled orders of the methods every type of the interpreter and of the 11 cogits, 32 and 64 bits, is the same, and is the one of the complete information wherever the runs differed; the other types do not change. The C changes only there: `usqInt` for `_index` (32 bits) and `_cacheTag` (the type of their expressions), `int _canRetry` (32 bits), `sqInt` for `numPointerSlotsOf` and the `numPointerSlots` locals (64 bits; the VM's code generator harmonizes its sqInt and usqInt returns to sqInt). `SlangTypeInferenceOrderTest` types three such methods in ascending and descending selector order
* Callbacks into the image from a primitive (ThreadedFFI's same-thread runner, or a plugin calling `ptEnterInterpreterFromCallback`) now give the primitive back the `argumentCount`, `primFailCode` and `metaAccessorDepth` that it had, as they already gave back `newMethod` and `primitiveFunctionPointer`: the sends of the callback left their own `argumentCount`, so that `methodReturnValue:`, `methodReturnInteger:` and the others, which pop `argumentCount + 1` slots, popped the wrong number after a callback and shifted the caller's stack (a plugin had to pop a count read at entry, as `primitiveSameThreadCallout` pops a fixed 3), and a primitive failing after a callback retried with the wrong count. The callback also starts with no failure pending (`primFailCode` 0). The three are saved on the C stack of `ptEnterInterpreterFromCallback`, in a chain that `ptExitInterpreterToCallback` unlinks up to its `VMCallbackContext` (`callbackPrimitiveStates`), not in `VMCallbackContext`: `vmCallback.h` and its struct keep their size, so a plugin compiled against the previous header needs no new build. Checked by four VMFFICallbacksTest cases (one with nested callbacks), and natively by a plugin whose primitives call back and then return with `methodReturnInteger`, fail, or return with a failure marked before the callbacks (which fails as it should only with the restore of `primFailCode`), built against the previous header and against the new one
* WebAssembly: the site also has the web VM with the upstream interpreter, the one that VMMaker generates (`WASM_STOCK_INTERP=ON`, the default with `WASM_FAST_INTERP=ON`): `pharo-web-stock.js` and `.wasm`, linked from the same library with the generated interpreter in front (`manifest.stockModule`, `manifest.interpreter`). The Settings of the Console and of the world page choose the interpreter that the VMs run, the fast one by default (`interpreter-setting.js`, kept in localStorage; `?vm=stock` or `?vm=fast` chooses for one page), from the next start; the Notebook follows the Console. A page that does not choose it never downloads it (4.90 MB gzipped). `tests/wasm/interpreter.spec.mjs` checks the choice in the pages, lane 60 runs the VM harness on the stock module too, and lane 10 checks its link and signatures.
* The batteries image draws its UI in Google Sans Flex and its code in Google Sans Code, with the glyphs of Noto fonts that they lack, from the new project fonts.st (`github://massimo-nocentini/fonts.st:master/src`, `FontsST`, loaded last by `packaging/batteries/load.st`, then `GoogleSansFonts useAsDefault`): static instances of Google Sans Flex (opsz 12) and Google Sans Code, in Regular, Bold, Italic and Bold Italic, with the glyphs that they lack (Greek, Cyrillic, arrows, mathematical operators, technical and geometric symbols, dingbats: about 2170 code points per face, λ → ≤ Ж among them) from Noto Sans, Noto Sans Mono, Noto Sans Symbols, Noto Sans Math and Noto Sans Symbols 2, under the SIL Open Font License 1.1 as a Modified Version that keeps their family names, which identify them (neither Google font declares a Reserved Font Name; the name table of each face records the modification: its version string says "with Noto glyphs added (fonts.st)", its description what was added, its copyright notice every source). The fonts are embedded in the image as Source Sans Pro is, so they survive a restart and need no file on any VM with FreeType, the WebAssembly ones included; the preparation of an image for the world keeps the fonts of fonts.st that it uses (`OSWebDriver class>>#setUpFreeTypeFonts`, `FontsFamilySet inUse`), so the batteries world keeps them while the other images keep Source Sans Pro. `load.st` fails unless they are the standard fonts; `smoke.st` checks them (FreeType draws them, with glyphs for λ and →) and runs FontsST-Tests; `tests/wasm/st/world-probe.st` reports the code family and the sets of fonts.st, and world-harness.mjs case 4 and world.spec.mjs expect Google Sans Flex and Google Sans Code where the image has them; the welcome page, docs/Batteries.md and docs/WebAssembly.md name them and their licence. The image grows by about 9 MB (5.5 MB gzipped) and its `.changes` by 2.3 MB (docs/Batteries.md)
* CI: the releases no longer attach `cairo-stack-sources.tar`, and the `cairo-stack` job only checks the pins (no build step used the artifact). The notices' written offer, valid at least three years, now carries the source offer for the GPL and LGPL libraries of the cairo stack (Poppler, libgit2, cairo, Pango and the others); `THIRD-PARTY-NOTICES.cairo-stack.txt`, the WebAssembly notices and the docs say so.
* SQLitePlugin: SQLite 3.54.1 (FTS5, R*Tree, math functions, session/changesets; single-threaded, rows in batches, a progress-handler timeout, hardened connections), with the Smalltalk side sqlite.st (submodule) and wasm lane 88. The amalgamation is pinned by its SHA256 and the SHA3-256 that sqlite.org publishes (`cmake/sqlite.cmake`; `SQLITE_SOURCE_DIR` takes a local tree), compiled with `SQLITE_THREADSAFE=0`, no extension loading and no mmap, at `-O2` natively and `-Os` on WebAssembly, into a hidden static library: the plugin exports only its 72 entry points, so it never meets a system `libsqlite3` by name; option `FEATURE_PLUGIN_SQLITE` (on on 64-bit targets). A statement steps on the VM thread and its rows come back in batches that end between rows after a time slice (50 ms natively, 20 ms on WebAssembly), so the image runs between calls; **there is no default timeout**, as in plain SQLite: a timeout set on a connection or statement cuts a step inside SQLite, a runaway statement without one blocks a native image until it ends, and on the web VM a Stop pressed during a step that does not end within about 3 s replaces the worker, which loses the unsaved changes (set `db timeout: 2 seconds` there for long or untrusted queries). Every connection is opened with DEFENSIVE on, untrusted schemas off, ATTACH and `VACUUM INTO` off until `allowAttach:` opts in, the heap-limit, mmap, writable-schema, temporary- and data-directory pragmas and setting busy_timeout denied, no unlocked VFS from a URI, and its limits clamped per platform (LIKE and GLOB patterns at 200 characters natively and 100 on WebAssembly, since their time, value length x pattern length, cannot be cut; TRIGGER_DEPTH 400 / 200 and COLUMN 600 / 300, which bound C recursions); a process-wide hard heap limit of 1 GiB natively and 64 MiB on WebAssembly; `instr` and `replace` are linear-time, and `unhex`, `trim`, `ltrim` and `rtrim` with a set O((n + m) log m), with SQLite's answers; `allowAttach:` is the only switch of ATTACH (the `#attached` limit stays under its grant). On the web VM a database is a MEMFS file, durable only at the next image save; on the node VM a host file without fsync or locks between processes; `exportBytes` and `SQLite fromBytes:` move databases larger than the 64 MiB heap. Tests: 14 C lanes (the engine natively in four builds and on WebAssembly, the stack clamps, SQLite's fuzzcheck, sessionfuzz and speedtest1, the glue against a fake VM, the exported symbols, a libFuzzer target, Windows cross-compiles), 198 Smalltalk tests on Pharo 12 to 15, the CI probe of every zip, lane 88. It adds 997 KB to `pharo-web.wasm` (433 KB with `gzip -9`) (`docs/SQLite.md`).
* PCRE2Plugin: PCRE2 10.49 regular expressions (8-bit for ByteStrings, 32-bit for WideStrings, matched in place; JIT natively, interpreter on WebAssembly; time-sliced searches and finite limits), with the Smalltalk side pcre2.st (submodule) and wasm lane 87. The plugin carries both libraries of the archive that the cairo stack pins (`cmake/pcre2.cmake` checks that both pins agree), the 32-bit one sharing the 8-bit one's Unicode tables, hidden, so that it never meets GLib's or libgit2's PCRE2; option `FEATURE_PLUGIN_PCRE2` (on on 64-bit targets), `PCRE2_PLUGIN_JIT`, and `PHARO_PCRE2_NO_JIT=1` at run time. Every allocation of PCRE2 is counted against a budget, compiles are guarded against deep nesting, and a search with the JIT returns to the image at least once per time slice, through windows of start positions, so that a call lasts about the slice plus one start position at the match limit; with the interpreter (WebAssembly always, `PHARO_PCRE2_NO_JIT`, `useJit: false`) a call ends at a slice only after a match, so a long stretch without a match is one call that neither the slice nor `timeout:` cuts (about n x T(L) for n positions: use `PCRE2MatchContext strict`, short subjects and a low match limit for untrusted input). Pharo's own regular expressions are neither used nor changed, and without the plugin pcre2.st signals `PCRE2Unavailable`. Finding all the matches of four patterns in 1 MB takes 40 to 460 times less time than Rx with the JIT; the plugin adds 561 KB to `pharo-web.wasm` (166 KB with gzip). Checked by `plugins/PCRE2Plugin/tests/run-c-tests.sh` (the engine in seven lanes, PCRE2's own tests, the glue against a fake VM, the exported names, Windows cross-compiles, a fuzzer), `run-st-tests.sh` on Pharo 12 to 15, lane 87 and the CI step "Load the PCRE2Plugin of the zip"; the batteries image loads pcre2.st (docs/PCRE2.md)
* PCRE2Plugin: the validated flag of `primitiveScan` (PCRE2's UTF check skipped) is a promise the plugin cannot verify, and a wrong one can crash the VM in mode 1: docs/PCRE2.md says so, and pcre2.st (the submodule) sets it only for units no other object references, a `PCRE2Utf8`'s private read-only copy of its bytes (`on:` now copies a read-only ByteArray too) and mode 3's own copy of the WideString (a find-all over a read-only WideString with `utf32: true` now copies it: about 40% slower); `veryDeepCopy` shares the read-only bytes as `copy` does, and Fuel and `storeString` copies keep them read-only; a caller that toggles its read-only ByteArray during a search no longer makes PCRE2 read past the subject.
* PCRE2Plugin: `PCRE2MatchContext>>#timeout:` counts only the time spent inside the primitive (the sum of the elapsed microseconds the plugin measures on its monotonic clock: header [7] of each scan call, and the new state [11] of each substitute call, which was 0), no longer the wall clock between the calls nor `Time microsecondClockValue`, which a step of the system clock moves: a slow block of `matchesIn:do:` or another process never times out a fast search (pcre2.st, the submodule).
* PCRE2Plugin: docs/PCRE2.md and the `matchLimit:` item of the `PCRE2MatchContext` class comment say that small match limits make the JIT's windows small and slow (Wmax = L / 1000 stays: 64 MiB without a match in 61 ms with 100,000, 5.5 s with 1,000) and to bound a search with `timeout:` instead.
* PCRE2Plugin: every object a primitive writes must be of the exact class the image passes (compile's info, scan's buffer, substitute's state: a `WordArray`; substitute's dest: a `ByteString` or a `ByteArray` for an 8-bit code, a `WideString` for a 32-bit one), else `bad argument`: a mutable WideSymbol, ByteSymbol, BoxedFloat64 or LargePositiveInteger was overwritten before (glue-2, as in the SQLitePlugin); gluetest G10 and `PCRE2PrimitiveContractTest>>#testOutputClasses`.
* PCRE2Plugin: every argument a primitive reads must be of the exact class the image passes too, as the outputs since glue-2: a pattern, a subject or a replacement a `ByteString`, `ByteSymbol` or `ByteArray` (8-bit units) or a `WideString` or `WideSymbol` (32-bit units), the context and the limits a `WordArray`, the bytes of `primitiveUtf8Count` and `primitiveUtf8Skip` a `ByteArray`, else `bad argument` at step 3 with nothing written (docs/PCRE2.md lists every argument). Any bytes or words object was taken before: a `WordArray` or `Bitmap` subject, a `LargePositiveInteger` pattern, a subclass of `ByteString`. pcre2.st (the submodule, f33e0eb) copies a subclass of `ByteString`, `WideString` or `ByteArray` into its class's (`PCRE2Primitives class>>#units:`; a substitution on a subclass of `ByteArray` now answers a `ByteArray`); the glue tests the class first and takes the format from it, so the common classes cost no more proxy calls than before. gluetest G11, `PCRE2PrimitiveContractTest>>#testInputClasses`; the eager paths (`matchesIn:`, `matchingRangesIn:`, `countIn:`, substitutions, `split:` on 1 MB and on 20-character ByteStrings, WideStrings and `PCRE2Utf8`s) within noise, geomean 0.9999 (P15) and 0.9981 (P12)
* libgit2, SDL, libarchive and libffi come from the cairo stack, pinned by SHA256, checked and built like cairo, instead of the unchecked zips of files.pharo.org: libgit2 1.9.7 (Linux shipped 1.4.4, with CVE-2024-24577 and CVE-2026-5917) with libssh2 1.11.1 and its 2026 security fixes (12 patches) and, inside libssh2 on Linux and macOS, OpenSSL 3.5.9's libcrypto (OpenSSL 1.0.2q and 1.1.1k leave the zips; Windows: MSYS2's OpenSSL 4.1.0), SDL2 2.32.10 (Windows: MSYS2's sdl2-compat 2.32.74 over SDL3), SDL3 3.4.20, libarchive 3.8.11 with bzip2, xz and zstd 1.6.0 inside (not on Windows), and libffi 3.8.2; options `FEATURE_LIB_GIT2`, `FEATURE_LIB_SDL2`, `FEATURE_LIB_SDL3` (new) and `FEATURE_LIB_ARCHIVE`, all on, and `PHARO_DEPENDENCIES_PREFER_DOWNLOAD_BINARIES` and `DEPENDENCIES_FORCE_BUILD` only warn. **Iceberg verifies certificates**: every Pharo 12 to 15 image answers 1 from its certificate check, which libgit2 took as "accept any certificate", and patch P1 makes it mean "let the system decide", as libgit2's header documents; libgit2 uses the system's TLS (Linux the system's `libssl.so.3`, loaded at the first https use, so https needs it and `ca-certificates`; macOS SecureTransport, TLS 1.2 only; Windows WinHTTP), and an SSH host key that differs from `~/.ssh/known_hosts` is refused. Pharo 14 and 15 get Iceberg on macOS (the old `libgit2-1.9.1.9.0.dylib` needed a `libz.1.dylib` the app did not have), and Pharo 13 too (`libgit2.dylib`). **Pharo 12 + Iceberg crashes with this VM** wherever it finds libgit2 1.9 (macOS, Windows; on Linux the zip has no name it asks for, and a distribution's libgit2 1.5 to 1.8 crashes the same way): its bindings have the 1.4 to 1.8 layouts, 8 bytes short of 1.9's, so clones and pushes corrupt the C heap; the fix is the 1.9 layouts in its bindings. An image whose LibGit classes were initialized under libgit2 1.4 to 1.8 must recompute its struct layouts (docs/CairoStack.md, Pharo 12 and Iceberg). **Linux: the libffi soname is now 8** (`libffi.so.8`, which the VM core and GLib share; the unversioned `libffi.so` of soname 7 is gone): a third-party plugin linked against the old one must be linked again; macOS bundles the same libffi 3.8.2 (`libffi.8.dylib`, the VM's and GLib's) on both architectures, instead of Apple's `/usr/lib/libffi.dylib` (arm64) and the pharo-project fork (x86_64). Checked by `scripts/cairo-stack/check.sh` (TLS, SSH, SDL, libarchive and libffi probes) and by `tests/cairo-stack/ci-deps.st` and `ci-net.st` in CI (docs/CairoStack.md, libgit2, SDL, libarchive and libffi)
* macOS: `check.sh --bundle` checks that every `@executable_path`, `@loader_path` and `@rpath` dependency of every Mach-O file of the app's `Contents/MacOS` is in the app, and anything else in `/usr/lib` or `/System`; the CI steps that pipe the VM through `tee` run with pipefail. 945ef5552 had added `libz.1.dylib` and `libbz2.1.dylib` for the prebuilt libgit2, libssh2 and libarchive of files.pharo.org, which loaded them from `Contents/MacOS/Plugins` (without them Pharo 14's Iceberg failed at startup, and with it the macOS SimdUTF step); the stack now builds those libraries itself, with zlib and bzip2 static inside, so the two dylibs are gone again (docs/CairoStack.md)
* The welcome page of the batteries image lists every library that the VM bundles or compiles in (simdjson, simdutf, cmark-gfm, simdcsv and timsort.c in the plugins; the cairo stack with libgit2, libssh2, OpenSSL, SDL, libarchive and libffi; on Windows the versions of MSYS2's packages and the packages only Windows bundles), each with its version and a link to its source archive. `packaging/batteries/welcome/libraries.sh` writes the table from the pins (`cmake/cairo-stack/pins.txt` and the plugins' `cmake/*.cmake`), and the batteries job checks that `welcome.md` holds the one of the pins
* macOS CI: `scripts/cairo-stack/check-dyld.sh` checks the `DYLD_PRINT_LIBRARIES` traces of the zip's VM (CairoPlugin, text and PDF, libgit2, SDL, libarchive and libffi): every image mapped, in the VM and in its child, comes from the app or from macOS (`/usr/lib`, `/System`, `/bin`, `/usr/bin`), and no libcrypto or libssl but Apple's LibreSSL in `/usr/lib`, which AppKit maps through `/usr/lib/libcurl.4.dylib`. It replaces a check that failed on any libcrypto, Apple's included. Windows: build.sh extracts libgit2 without `tests/`, whose symlink MSYS2's tar could not create (both Windows jobs stopped there)
* vm-plugins-primitives.st (the submodule) overrides, without a primitive, `RunArray>>#copyReplaceFrom:to:with:`, behind every append of a WriteStream on a Text and `Text>>#replaceFrom:to:with:`, `,`, `addAttribute:` and `addAttribute:from:to:`: Pharo's code made three RunArrays and two concatenations for each copy and walked the runs from the first one twice, so that building a Text took a time quadratic in its runs; the copy is made at once after one sum of the runs (from the first index: after Pharo's `size` and a check of the runs, so that `prepend:` and typing at the start gain too), the runs of the copies found from the nearer end, with Pharo's runs, values, caches and comparisons (Pharo's code runs for the other receivers and indexes, and, on the interpreter of the WebAssembly VM, for receivers of fewer than 100 runs, for which it is faster there). The override and its helpers are in packages of their own, `VM-Plugins-Primitives-Overrides-Text` and `-Text-Support`, which loading an older version of the baseline leaves in place, and which Metacello loads with Pharo's code in use while the helpers are installed; the helper compares in a frame of 13 temporaries and makes the copy afterwards with primitives, so that on Cog its calls cross a stack page at every call at fewer depths (2 of 364 cases of a depth sweep, from 12): `Microdown asRichText:` of 87 KB 1.9 times as fast on Cog and 1.7 times in the WebAssembly node VM, 3,000 `nextPutAll:` of Texts 2.5 and 2.3 times, 1,500 `prepend:` 1.5 and 1.6 times
* UtilsPlugin 1.4: `primitive_sha256`, the compression function of SHA-256 (FIPS 180-4) on whole 64-byte blocks of a ByteArray or a ByteString into a WordArray of the 8 hash values, for the overrides of `SHA256>>#hashStream:` and `#processBuffer:` in the package VM-Plugins-Primitives-Overrides of vm-plugins-primitives.st (the submodule), which keep Pharo's padding and answer Pharo's digests: `SHA256 hashMessage:` of 20 KB 530 times as fast in the WebAssembly node VM and 160 times on Cog, HMAC-SHA256 of 32 bytes 27 and 16 times (docs/UtilsPlugin.md, SHA-256 blocks); 1.4 also refuses a CompiledMethod where `primitive_strtok_r` and the Knuth generator take an object of bytes: the VM's isBytes is true for it, and 1.3 read it from address 0, a crash natively
* UtilsPlugin 1.4: `primitive_canunderstand` and `primitive_implementors`, which read method dictionaries as `MethodDictionary`'s code reads them, for the overrides of `Behavior>>#canUnderstand:` (behind `respondsTo:`) and `SystemNavigation>>#allImplementorsOf:` in VM-Plugins-Primitives-Overrides, which answer what Pharo's code answers and send the elements its messages in its order (Pharo's code runs when a primitive answers nil: forwarders, other dictionaries, unhashed selectors or selectors with a `basicIdentityHash` of their own; for a behavior whose class side overrides a message Pharo's code sends, kept by the override after the primitive's answer 1; when `OrderedCollection>>#select:thenCollect:` has changed; and after one send when a method of `Behavior` or `MethodDictionary` that they check has changed; the lookups of these messages search small method dictionaries from their first key to their last, as the VM does): `respondsTo:`/`canUnderstand:` over every class 2.5 times as fast in the WebAssembly node VM and 1.85 times on Cog, the implementors of four selectors 3.7 and 2.35 times (docs/UtilsPlugin.md, Method lookup)
* vm-plugins-primitives.st (the submodule) overrides `String>>#substrings:` (and so `substrings`) with `primitive_strtok_r`, which every UtilsPlugin has, in packages of its own (VM-Plugins-Primitives-Overrides-Strings and -Strings-Support, which loading an older version leaves in place), for a ByteString or ByteSymbol receiver and separators that are exactly a ByteString, a ByteSymbol, an Array of Characters below 256 or a CharacterSet (on Cog by the plugin only `CSSeparators`, from 8 characters on), with Pharo's answer (an Array of new ByteStrings, no empty pieces); shorter receivers and the other CharacterSets are split by reading the set's map in Smalltalk, and everything else of a ByteString, ByteSymbol, WideString or WideSymbol by the messages of Pharo's code without its WriteStream, so that no shape measured is slower than Pharo's code but an Array of other elements made anew for each call (1.0 to 1.08 times): the csv workload of the profiles 1.94 times as fast on Cog and 1.93 times in the WebAssembly node VM, `substrings` of lines of words 1.5 and 2.55 times, `ReMethodSelectorKeywordCasingRule` 1.74 and 2.07 times, 32 MB of lines 12 and 20 times (split in parts of 65,536 characters, as the primitive grows no space; the separators copied once and a part dropped when another process changed its last character); the bytes of a CharacterSet are read from a copy of its map kept in 16 slots by the identity hash of the set, emptied at each start and save (docs/UtilsPlugin.md, Splitting)
* LargeIntegers: `primDigitGcd`, the gcd of two Integers by Lehmer's algorithm over 64-bit limbs (32-bit in WebAssembly), and of two SmallIntegers by Stein's on machine words, for the override of `Integer>>#gcd:` in VM-Plugins-Primitives-Overrides of the submodule, which answers Pharo's values, classes and identities: the `gcd:` of a 41,263-bit and a 45,728-bit Integer with `//` and `\\` 5.6 times as fast on Cog and 4.8 times in the WebAssembly node VM, Fractions 1.3 to 1.5 times (plugins/LargeIntegers/tests/README.md)
* vm-plugins-primitives.st (the submodule) also overrides, without a plugin, `SmalltalkImage>>#specialSelectorIndexOrNil:` (nil at once, by primitive 132, for a selector in no slot of the special selectors; in a package of its own, which loading an older version leaves in place) and, in Pharo 15, `SystemNavigation>>#allReferencesTo:` (the index asked once per query, not once per behavior): `allSendersOf:` and `allReferencesTo:` 1.13 to 1.16 times as fast on Cog and 1.21 to 1.24 times in the WebAssembly node VM, with the same methods in the same order
* MiscPrimitivePlugin: `primitiveStringHash`, the primitive of `ByteString class>>#stringHash:initialHash:`, now also answers `String class>>#stringHash:initialHash:` for exactly a ByteString or a ByteSymbol of at least 4 bytes, through an override in the package VM-Plugins-Primitives-Overrides-StringHash of the submodule whose fast path is Pharo's `ByteString class>>#stringHash:initialHash:` itself, from the low 28 bits of the initial hash (LargeIntegers included). Pharo sends that method, a Smalltalk loop, from `MCMethodDefinition>>#hash`, `Path>>#hash` and Metacello's registrations. Exactly a WideString or a WideSymbol of at least 4 characters takes a shorter loop of the same arithmetic on 64-bit images, and 1 to 3 elements Pharo's loop unrolled, so that every input measured takes less time than with Pharo's code, or the same, on Cog and in node. The override sends the string, its size and the initial hash no message that Pharo's code does not send: it compares the size only with `==` and reads classes with Pharo's `MirrorPrimitives class>>#classOf:`. The package needs no other one and reads only Pharo's classes: Monticello hashes its definitions through that method while it loads, before it initializes any class, so it works in one Monticello load, in Iceberg's Load and after an older version of the submodule is loaded over it. The answers matched those of Pharo's code, compiled from its source, in every comparison on Pharo 12 to 15, natively and in node: every string and method source of the image, random ByteStrings of 0 to 2,000 bytes and WideStrings of 0 to 600 characters, initial hashes of every range. `WideString class` and `WideSymbol class` get Pharo's code of the method, so that `String>>#hash` of their instances stays Pharo's code. Writing an `.mcz` (Microdown) takes 46.0 → 26.6 ms on Cog and 125 → 72 ms in the WebAssembly node VM; reading it, the Monticello snapshot and Tonel stay within 2%. No C changed.
* vm-plugins-primitives.st (the submodule) also overrides, without a primitive, `PackageOrganizer>>#packageMatchingExtensionName:`, the lookup of the package of a category behind Monticello's reader and loader (`CategoryConverter`) and the compiling of extension methods: an index of the names of the packages, mapped through `CaseInsensitiveOrder`, kept up to date by `basicRegisterPackage:` and `basicUnregisterPackage:` and dropped by `Package>>#name:`, about one organizer and kept while others are looked up, read and updated only while no other process changed it meanwhile (a count of changes, checked with no process switch before the use), the name looked up once as a key (a ByteString through `Symbol class>>#findInterned:`, without making a Symbol), then in the index, then by the rest of Pharo's code, Pharo's code alone in subclasses of `PackageOrganizer` and in organizers of two packages or fewer, with Pharo's answers, in packages of their own (`VM-Plugins-Primitives-Overrides-Packages*`) that loading an older version of the submodule leaves as they are; reading the definitions of the `.mcz` of Microdown 2.05 times as fast on Cog and 1.77 times in the WebAssembly node VM, loading a small `.mcz` 1.20 and 1.24 times, compiling 30 extension methods into new packages 1.65 and 1.72 times, measured in Pharo 15 against vm-plugins-primitives.st e103a14 (in one image, against Pharo's methods put back: 2.0 and 1.74 times, 1.22 and 1.24, 1.61 and 1.67; Pharo 12's reader does not ask for packages)
* vm-plugins-primitives.st (the submodule) also overrides, without a primitive, the regex matcher (markers moved instead of copied, a map of 256 bytes for the leading characters of a search: `Microdown parse:` of 87 KB 4.8 times as fast on Cog and 3.6 times in the WebAssembly node VM), the reading of the sources (the buffer of the read-only copy kept, preambles found in it: with the earlier override of the chunks, `sourceCode` of 29,027 methods 3.7 and 4.7 times as fast, `timeStamp` 36 and 12 times) and the arithmetic of dates (`addDays:`, `addMonths:`, `-`, `DateAndTime>>#+` and the calendar computed in fewer steps: 20,000 `addDays:` and `addMonths:` 5.0 and 3.6 times as fast), with Pharo's answers; measured together in Pharo 15, against `VMPrimitiveOverrides hidden: true`
* UtilsPlugin 1.3: `primitive_printfloat`, the shortest digits of a Float in base 10 with Pharo's layout, as `Float>>#absPrintExactlyOn:base:` chooses them (Ryu's `d2d`, vendored in `plugins/UtilsPlugin/src/ryu`, with Pharo's rounding up of ties), and `primitive_parsenumber`, the decimal SmallIntegers and Floats of a ReadStream on a ByteString as `NumberParser` reads them, correctly rounded (Clinger's fast path and Eisel and Lemire's 128-bit products, refusing the decimals they do not settle); for the overrides of `printOn:base:`, `printStringBase:`, `absPrintExactlyOn:base:`, `NumberParser>>#nextNumber`, `Number readFrom:` and `Integer readFrom:` in the package VM-Plugins-Primitives-Overrides of vm-plugins-primitives.st (the submodule), which answer what Pharo's code answers: Float `printString` 17 times as fast in the WebAssembly node VM and 9.6 times on Cog, `asNumber` of Floats 17 and 9 times (docs/UtilsPlugin.md, Printing Floats, Reading numbers)
* UtilsPlugin 1.2: `primitive_printinteger`, the characters of a SmallInteger in base 2 to 36 as Pharo prints them (at least a length, padded with spaces or zeros, or exactly a number of digits), for the overrides of `printString`, `printOn:` and `printStringBase:nDigits:` in the package VM-Plugins-Primitives-Overrides of vm-plugins-primitives.st (the submodule): `printString` of SmallIntegers 3.8 times as fast in the WebAssembly node VM, 1.8 times on Cog (docs/UtilsPlugin.md, Printing integers)
* WebAssembly: the ZipPlugin of VMMaker (InflatePlugin and DeflatePlugin) is built in (`FEATURE_PLUGIN_ZIP`, on with Emscripten, off natively): inflate, deflate, the block encoder, CRC-32 and Adler-32 of the Compression package, for gzip, zlib, zip, mcz and PNG, which take 3.7 to 33 times less time in the node VM (gzip 1136 to 34.6 ms, PNG written 506 to 28.4 ms); its C is translated by `scripts/plugins/regen.sh` from classes that read and write only inside their objects on any data and fail where the image's code would not answer the same, find the layout of Pharo 15's `DeflateStream` (with `level`) and the length codes of the image (Pharo 15 encodes a match of 258 bytes as 285); Pharo 12 to 14 call it as they are, Pharo 15 through the methods of `VM-Plugins-Primitives-Overrides`; lane 86 compares it with the image's code (docs/WebAssembly.md)
* WebAssembly: WebSocket client connections for Smalltalk code, in the Console, the Notebook, the world and the node VM: the WebSocketPlugin, ten primitives on the `WebSocket` of the host (`packaging/emscripten/host/web-socket.js`), three semaphores per socket signalled by events of the host, for the package `WebFetch-WebSocket` of web-fetch.st (`WebFetchWebSocket`); their handshakes carry the cookies that the browser holds for the server, so the hosts of the site's domain are refused; Settings and `PHARO_WASM_NETWORK=0` cover them; the batteries image loads the package (docs/WebSocket.md)
* WebAssembly: fetch for Smalltalk code, in the Console, the Notebook, the world and the node VM: the WebFetchPlugin, six primitives on the fetch of the host, over events of the host that signal any semaphore of the image (`packaging/emscripten/host`), for the packages `WebFetch` and `WebFetch-Zinc` (the repository web-fetch.st); a signal from the host reaches an idle VM in 0.4 ms instead of up to 32 ms; Settings says whether Smalltalk code may use the network (fetch, git and sockets; on by default), and `PHARO_WASM_NETWORK=0` turns fetch and git off in the node VM (docs/WebFetch.md)
* WebAssembly: Server-Sent Events for Smalltalk code, `WebFetchEventSource` of web-fetch.st, which reads event streams over the streamed requests of the WebFetchPlugin and reconnects as the `EventSource` of a browser does; `primitiveFetchStart` takes the cache mode no-store (flag 2), so that no stream comes from the HTTP cache of a browser; header values lose only the spaces and tabs at their ends, and in node a value with a control character other than a tab is a bad request, which the fetch of node would refuse as a network error; the test server has `/sse` (docs/WebFetch.md)
* The batteries image is the default of the world page of the site (`WASM_WORLD_DEFAULT`, the Console's stays the stock Pharo 15), and shows, the first time that it is opened, a Roassal page of what it and the VM add to those of pharo-project, in Markdown drawn by CMark (docs/Batteries.md, The welcome page)
* WebAssembly: a fast interpreter, written by hand, runs in front of the generated one, which keeps the rare bytecodes (`WASM_FAST_INTERP`), the modules compute their addresses in 32 bits (`WASM_TUNE=NARROW`), and the node VM has a 32-bit memory as the web VM (`WASM_NODE_MEMORY64=2`), all by default: the web VM is 1.2 to 1.4 times as fast in Chromium and 1.6 to 1.8 in Firefox, and the node VM 1.4 to 1.7; `make wasm WASM_FAST_INTERP=OFF WASM_TUNE=OFF WASM_NODE_MEMORY64=1` builds the VMs of before, whose node VM traps on a stray pointer. Needs python3 (docs/WebAssembly.md, Faster interpreters)
* Pango 1.58.2 with PangoCairo (GLib 2.90.1, FriBidi 1.0.18, HarfBuzz 15.2.0) and Poppler 26.11.0 with poppler-glib in the cairo stack of the native VMs, for the image's uFFI bindings libpangocairo.st and libpoppler.st: options `FEATURE_LIB_PANGO` and `FEATURE_LIB_POPPLER` (both on; Poppler is GPL, distributed under GPL-3.0, and `-DFEATURE_LIB_POPPLER=OFF` builds a VM without it), checked by `scripts/cairo-stack/check.sh` and `tests/cairo-stack/ci-text.st` (docs/PangoPoppler.md, docs/CairoStack.md)

## v12.0.8-beta

* Updating the cmake process to use P14 and pharo-12 VMs by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1166
* Avoid strict-aliasing UB in asIEEE64BitWord and asIEEE32BitWord by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1137
* Bound the fatal-signal crash report with a watchdog so it cannot hang forever by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1108
* Always inline segmentMetadataFile:inImage: to avoid dangling stack pointer by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1134
* Declare size as usqInt in two-way become validation by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1133
* Remove remaining ceShortCutTrace* methods and simulation guard by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1132
* Avoid left-shifting negative signed int in JPEG jdphuff by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1131
* Adding a new portable primitive for Getting Environment Variables by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1224
* Avoid leaving GWLP_USERDATA dirty on failure in enableDebugWindowMenu by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1216
* Fixing tests to run in Pharo14 by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1225
* Resolving conflicts by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1226
* Signed 64-bit JIT reads corrupt values outside the SmallInteger range by @lopezca in https://github.com/pharo-project/pharo-vm/pull/1122
* Fix/issue 1112 - VM crashes with ACCESS VIOLATION when JIT code zone address (0x320000000) is pre-occupied by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1162
* Fix stale perm remembered set arrays in multi-pass compaction by @VincentBlondeau in https://github.com/pharo-project/pharo-vm/pull/1127
* Use mmap to load the PermSpace (port of #1043 to Pharo 12) by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1163
* Follow forwarders in perm objects when rebuilding perm remembered sets by @VincentBlondeau in https://github.com/pharo-project/pharo-vm/pull/1146
* Apply the write barrier to permspace destinations in primitiveStringReplace by @VincentBlondeau in https://github.com/pharo-project/pharo-vm/pull/1150
* Follow permspace forwarders in the large-object branch of markLoopFrom: by @VincentBlondeau in https://github.com/pharo-project/pharo-vm/pull/1149
* Fix three small permspace defects: profileSemaphore follow, permspace clone remembered set, sanity check flags by @VincentBlondeau in https://github.com/pharo-project/pharo-vm/pull/1155
* Do not follow the selector of a freed method in followForwardedMethods by @VincentBlondeau in https://github.com/pharo-project/pharo-vm/pull/1156
* Do not fill the perm remembered sets while moving all old objects by @VincentBlondeau in https://github.com/pharo-project/pharo-vm/pull/1157
* Create the mourn queue on demand when queueing a mourner by @VincentBlondeau in https://github.com/pharo-project/pharo-vm/pull/1167
* Mark obj stack pages allocated between marking and sweeping by @VincentBlondeau in https://github.com/pharo-project/pharo-vm/pull/1168
* Reordering methods to follow Tonel order by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1227
* Fix NULL checks, int-to-pointer returns, and Win32 empty env var handling in vmGetEnv by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1229

### New Contributors
* @lopezca made their first contribution in https://github.com/pharo-project/pharo-vm/pull/1122

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v12.0.7-beta...v12.0.8-beta

## v12.0.7-beta

* jit.h: flush the instruction cache on RISC-V by @QDucasse in https://github.com/pharo-project/pharo-vm/pull/1124
* cmake: declare the downloaded VMMaker VM as a byproduct for ninja by @QDucasse in https://github.com/pharo-project/pharo-vm/pull/1123
* Extract GC statistics from SpurMemoryManager into SpurMemoryManagerStats by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1142
* Fix/riscv jit backend by @QDucasse in https://github.com/pharo-project/pharo-vm/pull/1144
* Avoid unused byte-swap when skipping ScreenSize header word by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1138
* Follow otherObject instead of thisObject in primitiveNotIdentical by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1140
* Remove Transcript noise from VMMakerTests by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1145
* [P12] DSAPrims primitives keep running after primitiveFailFor by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1128
* Changing the test image to P14 by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1160
* Fix #1148 - Incomplete encoding of constants in ARM64 by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1158
* Avoid segfault when started with non-path argv[0] by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1141
* Pin permanent space objects in place by @VincentBlondeau in https://github.com/pharo-project/pharo-vm/pull/1147
* Add missing newline after --maxSlotsForNewSpaceAlloc in --help by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1136
* Remove unused file-scope localHostName in SocketPluginImpl.c by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1135

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v12.0.6-beta...v12.0.7-beta

## v12.0.6-beta

* Just cleaning Bock into Block by @Ducasse in https://github.com/pharo-project/pharo-vm/pull/1119
* Handling the case where the libraries have symlinks by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1117
* Adding the dependency to libarchive for OSX by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1109
* Fix/all instances primitive memory corruption by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1115


**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v12.0.5-beta...v12.0.6-beta

## v12.0.5-beta
* Minimal ARM64 VA39 support, enabling the VM to run on ARM Chromebooks by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1079
* Relocate codeZone/newSpace/stackPages above the macOS dyld shared cache by @dweinstein in https://github.com/pharo-project/pharo-vm/pull/1078

### New Contributors
* @dweinstein made their first contribution in https://github.com/pharo-project/pharo-vm/pull/1078

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v12.0.4-beta...v12.0.5-beta

## v12.0.4-beta

* just add third party dependences if BUILD_BUNDLE is enabled by @estebanlm in https://github.com/pharo-project/pharo-vm/pull/1081
* Closed pics to pics by @Ducasse in https://github.com/pharo-project/pharo-vm/pull/1068
* Updating thirdparty libraries for OSX and Windows x86 by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1086
* Build on top of Pharo 13 by @guillep in https://github.com/pharo-project/pharo-vm/pull/1077
* Skip adding handles with empty mask to epoll (fixes #1018) by @daniels220 in https://github.com/pharo-project/pharo-vm/pull/1092
* Minimal changes to type annotations by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1083
* Build hygiene and small portability fixes by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1084
* Minimal Windows x86_64 and aarch64 cross-build support by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1082
* Minimal FreeBSD x86_64 and aarch64 cross-build support by @takano32 in https://github.com/pharo-project/pharo-vm/pull/1080
* Fix issue 1095 by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1097

### New Contributors
* @daniels220 made their first contribution in https://github.com/pharo-project/pharo-vm/pull/1092

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v12.0.3-beta...v12.0.4-beta

## v12.0.3-beta

Fix issue with ssl on linuxes https://github.com/pharo-project/pharo-vm/pull/1073

## v12.0.2-beta

This is a major release featuring:

* Frame unification and stack management improvements, delivering substantial interpreter and execution engine cleanups.
* RISC-V JIT support, expanding platform coverage and future-proofing VM development.
* New memory management capabilities, including direct old-space allocation and numerous GC and allocation improvements.
* Extensive compiler and Slang/C translation work, with many correctness fixes, new tests, and improved inspection tools.
* Platform and build modernization, including SDL updates, improved CI, cross-build support, and updated third-party dependencies.
* Large-scale cleanup and refactoring efforts across the VM, interpreter, Cogit, PICs, and infrastructure.

### VM Runtime, Interpreter & JIT

* Frame unification (#602)
* Improvements in stack management (#710)
* Initialize stack pages during simulation (#853)
* Robust `cannotInterpret:` in the interpreter (#641)
* Simplify stack-to-register mapping API (#627)
* Improve and use unreachable (#630)
* Clean up Interpreter State (#658)
* Void the instructionPointer systematically when creating a base frame (#914)
* Cleanup make base frame when compacting code (#943)
* Fix meta try primitive (#968)
* Feature: `thisProcess` JIT (#1037)
* OpenPIC / Megamorphic IC work (#1067)
* PIC Cleanup (#889)
* Cleanup PIC (#1021)
* Allow `Cogit>>#mnuMethodOrNilFor:` to return non-`CompiledMethod` oops (#936)
* Remove entry alignment (#934)
* Mark debugging overrides in Cogit as `#debuggerCompleteToSender` (#1035)

### Memory Management & Garbage Collection

* Do not unlink all sends on GC (#503)
* Improving perm space P12 (#621)
* Added new primitive for allocating directly in the old space (#701)
* Adding test to test Ephemerons in the Old Space (#702)
* Clean special object array a little (#640)
* Collapse allocation logs (#913)
* Only scan the class table if `become:` was performed to an active class object (#1023)
* Set the size of larger indexable objects allocated in young space (#976)
* Fix LargeIntegers segfault on allocation failure (#1040)

### Compiler, Slang & Code Generation

* Reject reserved words (#613)
* Rename reserved words: selectors, locals and instance variables (#624)
* Rename conflicting identifiers (#646)
* Validate if locals/args exist when adding a type declaration (#603)
* Check structs' instance variable type declarations (#607)
* Redundant type declaration linter rule (#662)
* Fix cast tests (#660)
* Fix and test inlinings with `if`s and right shifts not translated (#667)
* Add tests and fix incorrectly generated inlined C code from CCodeGenerator (#666)
* C AST translation right-side parenthesis in expression (#685)
* Add a palette with the C translation of any inspected C node (#686)
* Add C source code inspection tab for TParseNode (#687)
* Created new package CAST-Tests (#679)
* Better dead code elimination (#915)
* Fix issue #822: remove unused argument for `functionPointerFor:inClass:` (#956)
* Fix CASTParserTests>>#testParseSizeofTypeInt (#965)
* Refactor inlining code and add tests for it (#987)
* Suppress the old inlining implementation (#1000)
* Fix small bug related to method inlining and comments (#957)
* Remove the idea that we might have a different bytecode set (#927)
* Add a dumb `isNotNil` implementation (same as `notNil`) (#890)

### Platform Support & Portability

* RISC-V JIT Support (#932)
* Initial work on W^X for Linux systems (#905)
* Add Windows support for non-ASCII filenames in `basicImageFileExists` (#922)
* Fix the Windows build (#938)
* Windows improvements (#1062)
* Make `next` non-blocking on Linux (#1065)
* Support x86_64 musl cross-build smoke testing with QEMU (#1069)
* Updating versions for OSX (ARM / Intel) (#937)

### Build System, CI & Dependencies

* Update SDL (#615)
* Remove strange SDL2_copy CMake target (#620)
* Forward VM build parameters from CMake (#654)
* Use Pharo 11 on CI (#669)
* Use Pharo file server @ Inria (#868)
* Extract full semantic version from git (#870)
* Remove old versions of libgit in new builds (#902)
* Update CMake minimal version for recent CMake compatibility (#945)
* Updating LibGit2 build to use new OpenSSL and libssh2 (#1033)
* SDL2 2.32.6 update for Windows and macOS (#978)
* Fix OBS build (#981)
* Add FEATURE_JIT_SIMD option (#966)
* Fix Linux compilation error (#1053)

### Plugins, I/O & Networking

* New file plugin (#1024)
* Fix missing socket `accept` on Pharo 12 (#1005)
* Move warnings to debug when loading plugins (#675)

### Testing & Simulation

* Small stack interpreter tests (#690)
* Simulator fixes (#1025)
* Fix VM tests: `specialObjectsArrayAddress` (#1056)
* Fix broken GC tests (#917)
* Fix some Slang tests (#891)
* Redo ML localization test fixes (#1064)

### Bug Fixes

* Resolved UUID primitive bug (#610)
* Make `instantiateClass` more robust when format is missing (#629)
* Revert #629 (#631)
* Revert the revert and restore primitive failure handling (#634)
* Add `getClass` for Pharo 12 compatibility (#651)
* Fix warning absolute value (#782)
* Fix load 32 bits (#920)
* Fix headerAt:put: (#919)
* Fix sign coercion warnings (#950)
* Fix int boxing/loading (#1066)
* VM version primitive (#1050)
* Profile data extraction from PIC cache tags (#969)

### Refactoring, Cleanup & Maintenance

* Added comments and renamed methods during dojo (#623)
* Fixing categorization P12 (#626)
* Updating P12 with changes from P10 branch (#733)
* Forward porting P10 → P12 (#851)
* Forward port 10 → 12 (#893)
* Forward port 10.3.3 → Pharo 12 (#903)
* Realign P12 branch to P10 (#1057)
* Removing duplicated code (#857)
* Cleanups and improvements (#871)
* Lots of cleanups (#874)
* Cleaning (#881)
* Cleanup dead code (#961)
* Cleanup warnings (#906)
* Fix warnings (#1034)
* Remove debugging code (#911)
* Remove unused variables (#930)
* Normalize variable (#897)
* Remove `gcMode` because `getGCMode` is used (#963)
* Remove `ceShortCutTraceStore:` and simulation guard users (#960)
* Simplify signal handler space calculation using POSIX `SIGSTKSZ` (#910)

### Documentation & Developer Experience

* README: Developer documentation is not a link (#637)
* Update README (#878)
* Add default values to `--help` parameters (#872)
* Fix typos in comments (#958)

### New Contributors

* @Mathilde411
* @LucFabresse
* @ivojawer
* @Gabriel-Darbord
* @iglosiggio
* @rolandbernard
* @fouziray
* @kilian-kier
* @NathanMalenge
* @FedeLoch
* @Ducasse
* @takano32

**Full Changelog:** https://github.com/pharo-project/pharo-vm/compare/v10.3.3...v12.0.2-beta

## v10.3.8

* Fixing a race condition introduced in v10.3.7 by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1011

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.3.7...v10.3.8

## v10.3.7

* Improving debugging and types of aioWin.c by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1008
* Reducing the number of handles to test by @tesonep in https://github.com/pharo-project/pharo-vm/pull/1009

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.3.6...v10.3.7

## v10.3.6

* [P10] Fix OBS Build by @tesonep in https://github.com/pharo-project/pharo-vm/pull/980
* Fix Issue 982 - Pharo 10 branch by @guillep in https://github.com/pharo-project/pharo-vm/pull/984
* Fix missing accept on socket by @tesonep in https://github.com/pharo-project/pharo-vm/pull/995
* fixing-build-in-windows by @tesonep in https://github.com/pharo-project/pharo-vm/pull/997

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.3.5...v10.3.6

## v10.3.5

* Removed unused temp in `findNewMethodOrdinaryIfFound:` by @kumom in https://github.com/pharo-project/pharo-vm/pull/951
* Remove set cursor C code #210 by @kumom in https://github.com/pharo-project/pharo-vm/pull/952
* fix PharoWorker value when coming from plist file by @demarey in https://github.com/pharo-project/pharo-vm/pull/972
* log worker mode by @demarey in https://github.com/pharo-project/pharo-vm/pull/971
* Updating SDL2 to 2.32.6 for Windows (x86_64) and MacOS (ARM and Intel) by @tesonep in https://github.com/pharo-project/pharo-vm/pull/977
* Set the size of larger indexable object allocated in the young space by @tesonep in https://github.com/pharo-project/pharo-vm/pull/975


**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.3.4...v10.3.5

## v10.3.4

* Add windows support for non ASCII filenames in basicImageFileExists by @demarey in https://github.com/pharo-project/pharo-vm/pull/926
* Fix signal handler signature by @guillep in https://github.com/pharo-project/pharo-vm/pull/940

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.3.3...v10.3.4

## v10.3.3

* Fixes for 10.3.2 by @guillep in https://github.com/pharo-project/pharo-vm/pull/885
* Enhancement(versionning): Extract full semantic version from git by @guillep in https://github.com/pharo-project/pharo-vm/pull/884
* Fix linking of UnixOSProcessPlugin - Remove dead code by @guillep in https://github.com/pharo-project/pharo-vm/pull/888
* Fix failing tests by @guillep in https://github.com/pharo-project/pharo-vm/pull/887
* fixing-classTag-tests by @tesonep in https://github.com/pharo-project/pharo-vm/pull/886
* fix C warnings related to self assignments by @RenaudFondeur in https://github.com/pharo-project/pharo-vm/pull/894
* Build on old linux server by @guillep in https://github.com/pharo-project/pharo-vm/pull/898
* force non-shallow checkout on CI by @guillep in https://github.com/pharo-project/pharo-vm/pull/899
* Update build and dev VM and image to latest pharo 12 release by @guillep in https://github.com/pharo-project/pharo-vm/pull/900

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.3.2...v10.3.3

## v10.3.2

* Improving Implementation of CompositeImageFormat and PermanentSpace by @tesonep in https://github.com/pharo-project/pharo-vm/pull/855
* Fixing cygpath conversion for newer version of cmake by @tesonep in https://github.com/pharo-project/pharo-vm/pull/860
* use pharo file server @ inria by @demarey in https://github.com/pharo-project/pharo-vm/pull/867
* compatible with FreeBSD mmap() by @Dieken in https://github.com/pharo-project/pharo-vm/pull/863
* Improving Forwarders in the PermSpace by @tesonep in https://github.com/pharo-project/pharo-vm/pull/861
* When patching JITed code after become of a class, the class index can look like a negative number by @tesonep in https://github.com/pharo-project/pharo-vm/pull/873

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.3.1...v10.3.2

## v10.3.1
* Making it loadable in P12 by @guillep in https://github.com/pharo-project/pharo-vm/pull/825
* Added test on extended store and pop by @guillep in https://github.com/pharo-project/pharo-vm/pull/520
* Update build version to P12 by @guillep in https://github.com/pharo-project/pharo-vm/pull/826
* Improving log of old space limit error reporting by @tesonep in https://github.com/pharo-project/pharo-vm/pull/833
* a better comment support for Slang by @RenaudFondeur in https://github.com/pharo-project/pharo-vm/pull/838
* a first version of Slang with no type conflict and an exception if one appear by @RenaudFondeur in https://github.com/pharo-project/pharo-vm/pull/819
* remove unused cast and expression by @RenaudFondeur in https://github.com/pharo-project/pharo-vm/pull/837
* fix warnings related to multiple include of the same header file by @RenaudFondeur in https://github.com/pharo-project/pharo-vm/pull/840
* Fix a lot of unused expression by @RenaudFondeur in https://github.com/pharo-project/pharo-vm/pull/832
* add a comment explaining why declareCVarsIn: is empty in some subclasses by @RenaudFondeur in https://github.com/pharo-project/pharo-vm/pull/842
* small change in dead code elimination to considers a method with only comments empty by @RenaudFondeur in https://github.com/pharo-project/pharo-vm/pull/843
* small change in copyWithoutReturn to handle CCoerce by @RenaudFondeur in https://github.com/pharo-project/pharo-vm/pull/836
* Remove hostname lookup on network initialization by @guillep in https://github.com/pharo-project/pharo-vm/pull/845
* Update SDL2 version in OSX (Intel & Apple) by @tesonep in https://github.com/pharo-project/pharo-vm/pull/849
* Adding option for pin behaviour by @tesonep in https://github.com/pharo-project/pharo-vm/pull/844

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.3.0...v10.3.1

## v10.3.0

* New harmonize rule by @RenaudFondeur in https://github.com/pharo-project/pharo-vm/pull/817
* Ignoring EAGAIN in epoll_wait by @tesonep in https://github.com/pharo-project/pharo-vm/pull/818
* Extend macOS implementation of SqueakSSL plugin to support setting a certificate on the SSL session context by @Rinzwind in https://github.com/pharo-project/pharo-vm/pull/816
* Adding macro for win32.  by @tesonep in https://github.com/pharo-project/pharo-vm/pull/814

## v10.2.1

* Adding the missing tty.c file in the packaging. by @tesonep in https://github.com/pharo-project/pharo-vm/pull/771
* Do not allow comparing objects of different types by @guillep in https://github.com/pharo-project/pharo-vm/pull/772
* Prepare release 10.2.1 by @guillep in https://github.com/pharo-project/pharo-vm/pull/773
* Constant conversion warning by @guillep in https://github.com/pharo-project/pharo-vm/pull/777
* Fix tautological-pointer-compare warnings by @guillep in https://github.com/pharo-project/pharo-vm/pull/775
* Removed Cogit>>#voidNSSendCache:  by @jordanmontt in https://github.com/pharo-project/pharo-vm/pull/776
* Re-enable incompatible-function-pointer-types warning by @guillep in https://github.com/pharo-project/pharo-vm/pull/778
* Removed unused functions from the C written by hand by @jordanmontt in https://github.com/pharo-project/pharo-vm/pull/780
* Fix function pointer comparison warning by @guillep in https://github.com/pharo-project/pharo-vm/pull/783
* Fix -return-type warnings by @doste in https://github.com/pharo-project/pharo-vm/pull/781
* Fix shift-negative-value warning and reenable warning by @guillep in https://github.com/pharo-project/pharo-vm/pull/785
* Remove warnings c compiler by @PalumboN in https://github.com/pharo-project/pharo-vm/pull/789
* Remove StackInterpreter interruptPending instance variable by @jordanmontt in https://github.com/pharo-project/pharo-vm/pull/793
* Do not use asserta: in a statement by @guillep in https://github.com/pharo-project/pharo-vm/pull/788
* Bump to MacOS 11 and above by @guillep in https://github.com/pharo-project/pharo-vm/pull/792
* Moving pharo.signatures files for OSX Bundle to Resources folder by @tesonep in https://github.com/pharo-project/pharo-vm/pull/770
* Do not retain any selectors in CogAbstractInstruction by @RenaudFondeur in https://github.com/pharo-project/pharo-vm/pull/798
* remove warning because of type and unsigned shift issues by @RenaudFondeur in https://github.com/pharo-project/pharo-vm/pull/800
* add tests for type harmonization by @RenaudFondeur in https://github.com/pharo-project/pharo-vm/pull/807
* Primitive format by @doste in https://github.com/pharo-project/pharo-vm/pull/802
* Adding an implementation of the aio.c using EPOLL in Linux. by @tesonep in https://github.com/pharo-project/pharo-vm/pull/805
* Fixing warnings that are errors in newer versions of clang by @tesonep in https://github.com/pharo-project/pharo-vm/pull/813

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.2.0...v10.2.1

## v10.2.0
* Add library with function to spawn a process connected to a pseudo-terminal by @Rinzwind in https://github.com/pharo-project/pharo-vm/pull/742
* Fix VM build in MacOS sonoma by @guillep in https://github.com/pharo-project/pharo-vm/pull/758
* Primitive to compare bytes by @doste in https://github.com/pharo-project/pharo-vm/pull/759
* Translate documentation picture to Englitsh by @Inao0 in https://github.com/pharo-project/pharo-vm/pull/764

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.1.1...v10.2.0

## v10.1.1
* Change custom command in ‘vmmaker.cmake’ to take into account that the ‘CMAKE_CURRENT_BINARY_DIR_TO_OUT’ can contain other characters besides spaces that require escaping by @Rinzwind in https://github.com/pharo-project/pharo-vm/pull/741
* Backporting PR for allocating in the old space by @jordanmontt in https://github.com/pharo-project/pharo-vm/pull/709
* Fixing memory map in OSX by @tesonep in https://github.com/pharo-project/pharo-vm/pull/751
* Adding generation of signature files by @tesonep in https://github.com/pharo-project/pharo-vm/pull/749

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.1.0...v10.1.1

## v10.1.0
* Fixing undefined behaviors that Clang 15 removes by @tesonep in https://github.com/pharo-project/pharo-vm/pull/731
* Fix ‘doReport’ to take into account that ‘fopen’ can return NULL by @Rinzwind in https://github.com/pharo-project/pharo-vm/pull/739
* Change custom command in ‘vmmaker.cmake’ to take into account that the ‘CMAKE_CURRENT_BINARY_DIR_TO_OUT’ can contain spaces by @Rinzwind in https://github.com/pharo-project/pharo-vm/pull/738
* Integrating new format by @tesonep in https://github.com/pharo-project/pharo-vm/pull/734

 New Contributors
* @Rinzwind made their first contribution in https://github.com/pharo-project/pharo-vm/pull/739

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.0.9...v10.1.0

## v10.0.9

* Improves in PermSpace by @tesonep in https://github.com/pharo-project/pharo-vm/pull/684

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.0.8...v10.0.9

## v10.0.8

* Fixes #14768: File class>>primFileAttributes😷 answers corrupted result by @akgrant43 in https://github.com/pharo-project/pharo-vm/pull/697
* Fix/speed regression by @tesonep in https://github.com/pharo-project/pharo-vm/pull/705

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.0.7...v10.0.8

## v10.0.7

* Update README.md by @guillep in https://github.com/pharo-project/pharo-vm/pull/688
* Fix ephemeron scanning perf by @guillep in https://github.com/pharo-project/pharo-vm/pull/691

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.0.6...v10.0.7

## v10.0.6

Improvements in build environment
* Update build environment for Pharo 10 vm branch by @guillep in https://github.com/pharo-project/pharo-vm/pull/594
* Make tests run in parallel by @guillep in https://github.com/pharo-project/pharo-vm/pull/596
* Update Jenkins to use Pharo 110 for building by @PalumboN in https://github.com/pharo-project/pharo-vm/pull/661

Cleanups
* Cleanups/externalize internalize by @guillep in https://github.com/pharo-project/pharo-vm/pull/583
* Fix/warnings by @guillep in https://github.com/pharo-project/pharo-vm/pull/584
* fixing-categorization in P10 by @tesonep in https://github.com/pharo-project/pharo-vm/pull/625

Fixes
* Fix mnuMethodOrNilFor: for method wrappers by @guillep in https://github.com/pharo-project/pharo-vm/pull/578
* fix function signatures by @pavel-krivanek in https://github.com/pharo-project/pharo-vm/pull/582

Debugging improvements
* Gdbinit file and helpers v2 by @guillep in https://github.com/pharo-project/pharo-vm/pull/486
* VM Debugger improvement with IR by @QDucasse in https://github.com/pharo-project/pharo-vm/pull/342

VM Improvements
* improving-permSpace by @tesonep in https://github.com/pharo-project/pharo-vm/pull/614
* Changing the order of command-line processing and PList in OSX by @tesonep in https://github.com/pharo-project/pharo-vm/pull/609
* Adding parsing of image parameters from PList by @tesonep in https://github.com/pharo-project/pharo-vm/pull/636
* Change terminate handler to exit with 128+signal by @jvalteren in https://github.com/pharo-project/pharo-vm/pull/644
* Improvements in parameters handling in OSX by @tesonep in https://github.com/pharo-project/pharo-vm/pull/639
* Adding check to fix when the image is open with an older VM by @tesonep in https://github.com/pharo-project/pharo-vm/pull/642
* Fix/ephemeron list by @guillep in https://github.com/pharo-project/pharo-vm/pull/668

New Contributors
* @jvalteren made their first contribution in https://github.com/pharo-project/pharo-vm/pull/644

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.0.5...v10.0.6

## v10.0.5

* Testing scavenger tenuring by @PalumboN in https://github.com/pharo-project/pharo-vm/pull/588
* Deleting Pharo image from the vm repo by @jordanmontt in https://github.com/pharo-project/pharo-vm/pull/591
* Cleaning Up Third Party Libraries by @tesonep in https://github.com/pharo-project/pharo-vm/pull/581

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.0.4...v10.0.5

## v10.0.4

- Composed image format by @PalumboN in https://github.com/pharo-project/pharo-vm/pull/377
- Composed image format: C translation by @PalumboN in https://github.com/pharo-project/pharo-vm/pull/388
- Perm space on image by @PalumboN in https://github.com/pharo-project/pharo-vm/pull/416
- New & old remembered sets by @PalumboN in https://github.com/pharo-project/pharo-vm/pull/418
- Reduce segment files size on move objects to PermSpace by @PalumboN in https://github.com/pharo-project/pharo-vm/pull/508
- Adding Support for PermSpace by @tesonep in https://github.com/pharo-project/pharo-vm/pull/488

- Adding option to not use contant block optimization for test by @StevenCostiou in https://github.com/pharo-project/pharo-vm/pull/573
- Do not use newer CMAKE features by @estebanlm in https://github.com/pharo-project/pharo-vm/pull/572
- Split a method in two to reuse part in espell by @jecisc in https://github.com/pharo-project/pharo-vm/pull/569


## New Contributors
* @StevenCostiou made their first contribution in https://github.com/pharo-project/pharo-vm/pull/573
* @estebanlm made their first contribution in https://github.com/pharo-project/pharo-vm/pull/572
* @jecisc made their first contribution in https://github.com/pharo-project/pharo-vm/pull/569

**Full Changelog**: https://github.com/pharo-project/pharo-vm/compare/v10.0.3...v10.0.4

## v10.0.3

 - Fix ARM32 by @tesonep in #562
 - Verify ephemeron key is not immediate when marking by @guillep in #565

## v10.0.2

- Generate Pharo VM dependency graph by @hernanmd in #554
- Link against a shared SDL2 if already installed in target by @hernanmd in #555
- Slang: Integer>>#bitOr: and Integer>>#| are translated to C code differently by @hernanmd in #523
- Fix ephemeron compaction by @guillep in #561

## v10.0.1

- Adding image version field to the image header
- Fixes in String comparison primitive when JIT
- Improvements in dependency of the VMMaker code.

## v10.0.0

- Slang (Smalltalk to C Translator)
	- Introducing a C AST to ease the generation of C Code
	- Having a Pretty Printer for C AST
	- Translation Tests
	- Fixing Translation Issues
	- Clear separation between Slang and VM code
	- Improving Cast generation

- Clean Up:	
	- Remove Old Bytecode Set
	- Remove Old Block Implementation
	- Simplification of the Primitives
	- Removing Unused / Old Code / Dead Code
	- Cleanup / Removal of Old Unused primitives
	- Removing Old FFI Implementation
	- Removing MT Experiment from the code base (Kept in own branch)
	- Fixing Compilation Warnings
	- Improving Type annotations to fix bugs in the translation / compilation
	- Removing Conditional Code on Old Configurations / Features
	- Renaming Concepts to be inline with Common terminology
	- Remove Newspeak, Multiple Bytecode and Old Memory Managers
	- Removing Unused Plugins

- Tests
	- GNUification Tests
	- Tests for Math primitives including overflow and conversion testing.
	- Tests for comparison primitives (Equals / Not Equals / Less than / Less or Equals / Greater Than / Greater or Equals)
	- Testing Primitives for objects Pinned in Memory
	- Testing Math Primitives for Immediate Classes (SmallFloats / SmallIntegers)	
	- Improving Simulation Infrastructure
	- Using Sista Bytecode in all Tests
	- Updating Unicorn version
	- Improving Machine Code emulation
	- Testing Image Read / Image Write
	- Using the same memory map in Tests and Execution
	- Testing Ephemerons
	- Become Primitives

- Ephemeron
	- Fix for large ammounts
	- Make it available
	- Testing Signal Finalizations
	
- Fixing Become Errors.

- Fixing XRay Primitive

- Single-Instruction Multiple-Data (SIMD) initial Support:
	- Initialization of new objects using SIMD (ARM64)
	- Adding Bytecode Extensions to support SIMD instructions
	- Adding Vector Registers
	- Vector Register bytecodes

- Auto Localization of Interpreter loop variables and edge detection simplifying development and minimizing code

- ImageReader / ImageWriter reification needed for Permanent Space.

- Improving Memory Map of the VM (Using constant positions)

- Dependencies Improvements

## v9.0.21

- Implementing High resolution clock for ARM64 (Used during profiling)
- Updating third party libraries for all the graphic layer

## v9.0.20
- Fixing a performance regression on the allocation of opcodes and fix-ups. 
	Cleaning only the ones that are going to be used.
	Like this, this version has the same speed than before when allocating in the stack.

## v9.0.19
- Correctly handling the encoding of the command line arguments of the VM (Windows)
- Allocating the opcodes and fixup structs only once and reusing them (Reducing risk of C Stack Overflow)

## v9.0.18
- Update library downloads in Windows to
	- libgit2 => 1.4.4

## v9.0.17
- Supporting old images in OSX ARM64 with Libgit older than v1.4.4

## v9.0.16
- Fixes in users of declarationAt:
- Updating Readme
- Improving the generation of plugins
- Upgrade library dependencies
- Update library downloads to
	- libgit2 => 1.4.4
	- libssh2 => 1.9.0
	- openssl => 1.1.1k
- Update build instructions to build libgit v1.4.4

## v9.0.15

- Fixing FFI Variadic functions in OSX ARM64
- Fixing store of Int64 in FFI OSX ARM64 when using LongLong
- Fixing Error code in Primitive when more than one temporary is used.

## v9.0.14

- Adding support to read command line parameters from the PList (In OSX)

## v9.0.13

- Correct handling OOB (Out of Band Data) in Window
- Blocking signals while signaling semaphores to avoid deadlocks caused by signal handlers

## v9.0.12
- Make MAXHOSTNAMELEN at least 256: improving resolution of names in linux
- Improving VM Simulator Machine debugger
- Integrating Processor Simulator for RISCV
- Using a new SDL2 version built for OSX Mojave compatibility 

## v9.0.11

- Include FloatArrayPlugin in the build
- Updating SDL2 to 2.0.18 for OSX X86_64
- Using Pharo 10 image as VMMaker image
- Fixing issue in message counting on non JIT VM

## v9.0.10

- Improving error messages when looking for a symbol in Windows, and exporting symbol used when using worker thread.
- Adding message counting primitives in the interpreter
- Adding a compile time option to generate or not the counting of messages
- Adding generation of StackVM
- Fixing memory issue with spawned threads in AIO.

## v9.0.9
- Fixing dependencies of functions with Variadic Arguments
- Debug window and menu for Windows.
- Fixing Version Numbers when is not a Release in the Resources File (Windows).

## v9.0.8
- Improving AIO Support in windows to handle the maximum quantity of waiting on objects 
- SIGEMT is not defined in all Linux as it depends on the architecture
- Improving reporting of exception and version number

## v9.0.7

- Ignore SIGPIPE and let send fail with an error instead of killing the process
- Exposing the ABI selection to the image

## v9.0.6

- Fixing the marshalling of LargeIntegers in 32bits platforms

## v9.0.5

- Updating Linux ARM64/32 SDL versions

## v9.0.4

- Improving the logging when there is a signal to terminate the VM

## v9.0.3

- Logging the snapshot and quit primitives
- Adding testing function to see if we are in debug
- Improving the logging of unimplemented primitive to log it only once
- Fixing the hint handling when allocating memory in MINGW
- Fixing Upload of artifacts

## v9.0.2

- Releasing on Tag
- Fixing sqSetupSSL when not using LibGit
- Introduce SlangMemoryManager and MachineMemoryManager
- Builds for ARM using Docker
- Extracting the read of Image Header
- Refactoring of readImage to use the same implementation in the Simulator and real.
- Improving VMDebugger
- Fixes in Slang
- Fixing RumpCStack in simulation
- Building ARM32
- Fixing ARM32 issue when using mcprimHashMultiply

## v9.0.1

- Correct handling of Out-of-band data
- Improve error handling of network events in OSX

## v9.0.0

- Build for ARM32 Linux
- Fixing ARM64 in Windows
- Fixing asFloat primitives
- Fixing Platform name
- Fixing ARM32 to use Sista Bytecode and Full blocks
- Testing globalSession ID
- Support for OpenBSD
- Tests for the JIT, Memory management and Intrepreter
- Apple M1 Support
- Improve Allocation of JIT memory
- Improving FFI calls and Marshalling primitives
- Improving SurfacePlugin
- Fix Directed super sends for SISTA in ARMv5 
- Change register mapping in ARMv5
- Added accessors in Cogit for testing purposes
- Extracted directed super send trampoline creation
- Fixed disassembler 
- Enhance simulator and tests with calling convention accessors
- Fix fopen issue in Windows with encoding
- Configurations for desired eden size, old space size, new space size
- Adding configurable Features to the build from CMake
- Dead code removal and storage in specific branches for history
- Improving Stack report on errors
- Correct handling of time queries in Windows
- ARM64 JIT implementation
- Tons and Tons of tests
