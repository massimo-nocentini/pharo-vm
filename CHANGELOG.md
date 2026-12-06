# Change log

## Unreleased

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
* VM: a global GC gives back to the OS at most the old space that the program left unused since the previous global GC (`SpurMemoryManager>>#attemptToShrink`, new variable `totalFreeOldSpaceBeforeGC`, set when the GC starts). It unmapped every empty segment beyond the headroom, including the one that `new:` had just grown and filled: with `primitiveNewWithArg` growing old space for large objects, a loop of `collect:` on an Array of 1e6 grew a 16 MB segment, faulted in fresh pages for two Arrays, and lost the segment at the next GC, every 5 calls (batteries image: 4 mmap and 3 munmap of 16 MB in 16 calls, 1,953 page faults per 8 MB Array). The segment now stays mapped while it is used, and goes at the first global GC after a cycle without use; the saved image is the same size (`prepareForSnapshot` trims free space). Native Cog, batteries image, `collect:` on 1e6, 40 calls: calls without a GC 16.0-16.2 -> 14.2-14.3 ns per element (12e086a34: 14.1), 18 -> 4 of 32 faulting; bench-pipe eager lines at 1e7 (P12/P15/batteries, best of 3 rounds) 75.0/81.3/86.9 -> 51.2/55.6/56.7 ns (Interval) and 105.4/111.0/118.3 -> 84.1/89.5/90.2 ns (Array), P15 1e6 Array pipeline 185.4 -> 141.7 ns; on P12 and P15, 30 calls of `collect:` + `select:` at 1e6 run 15 global GCs instead of 29 and 60 calls of `select:` 20 instead of 30. Old space stays at the cycle's peak (+16 MB on these heaps) until such a GC; the peak RSS is unchanged. New tests in `VMSpurOldSpaceGarbageCollectorTest`
* VM (GC policy, branch `pharo-12-eager` for the user's decision): `primitiveNewWithArg` (`new:`, `basicNew:`) grows old space and retries when an object too large for eden (more than `maxSlotsForNewSpaceAlloc` slots, 512 KB on 64 bits) finds no free chunk, as long as the heap stays within `heapGrowthToSizeGCRatio` (vm parameter 55, a third) of its size at the last global GC, the ratio at which a scavenge runs one. It failed at once, and `Behavior>>#handleFailingBasicNew:` ran a global GC, which frees only the large objects already dropped and so leaves no headroom: eager `collect:`/`select:`/copies of 65,536 elements or more paid a global GC (65 to 120 ms on the 75 to 120 MB heaps of Pharo 12, 15 and the batteries image) for nearly every Array. Native Cog, mean over 40 calls, ns per element at 1e6 (P15 / batteries): `collect:` 110 → 48 / 134 → 38, `collect:` + `select:` + `inject:into:` 147 → 113 / 169 → 106 (P12: `collect:` 90 → 41, the pipeline unchanged); the Phase 2 benchmark (best of 5, Lz image) 166 → 58 (Interval) and 249 → 154 (Array); wasm 173 → 63 and 307 → 247. Unchanged below 65,536 elements and at 1e7 (an 80 MB Array exceeds the third of the heap: one global GC each, as before). Plugins keep their own handling (`instantiateClass:indexableSize:` still fails at once). New tests in `VMSpurOldSpaceGarbageCollectorTest`
* VM: the scavenger no longer aborts ("Could not allocate new object in the old space") when it tenures a survivor larger than the grow headroom while old space has no free chunk for it: `SpurGenerationScavenger>>#copyToOldSpace:bytes:format:` grew old space by `growHeadroom` only (16 MB by default, `vm parameterAt: 25`), now by at least the survivor's size. Eden admits objects up to `maxSlotsForNewSpaceAlloc` slots (`--maxSlotsForNewSpaceAlloc`, `vm parameterAt: 12 put:`), so a 24 MB array with `--maxSlotsForNewSpaceAlloc=4194304 --edenSize=64M`, or an 8 MB one with `--maxSlotsForNewSpaceAlloc=2000000` and a 4 MB headroom, crashed the VM at its first scavenge. New test `VMSpurScavengerTest>>#testTenuringASurvivorLargerThanGrowHeadroomGrowsOldSpaceEnough`
* Native VMs: the ZipPlugin (VMMaker's InflatePlugin and DeflatePlugin) is built on every platform (`FEATURE_PLUGIN_ZIP` now defaults to ON, not only on Emscripten), as the external plugin `libZipPlugin`, which the CI jobs load (`plugins/ZipPlugin/tests/ci-load.st`). Pharo 12 to 14, and Pharo 15 with `VM-Plugins-Primitives-Overrides` (the batteries image), gzip the 46.8 MB `.sources` of Pharo 15 in 2.0 s instead of 19.0-20.7 s, gunzip it in 1.1-1.5 s instead of 2.4-2.8 s and compute its CRC-32 in 0.1 s instead of 0.7-0.8 s, with the same bytes (gzip 1.8 to 10 times faster from 1 KB to 1 MB, and at least as fast at 100 bytes); a stock Pharo 15 does not call the plugin and is unchanged. The deflate primitive's check of the hash tables (`DeflatePlugin>>#deflateStateIsValidUpTo:chainLength:`) no longer stops at the first bad entry, so that it compiles to vector code: it took 23 us per call, which made a gzip of 100 bytes 16 % slower than the Smalltalk code; now the bitwise or of the 64K entries decides in one pass when it is below `blockPosition` (the first block of every stream), else their maximum, with the same answers (lane 86 has 4 more cases)
* VM: loading an image empties the chain of the processes suspended in same-thread callouts (special object 11, `SuspendedProcessInCallout`; `Smalltalk specialObjectsArray at: 12`). A snapshot taken inside a callout (from a callback, for instance) saved that chain, and the next session kept it, although the C frames of those callouts are gone: the slot held a dead Process forever, which `popSameThreadCalloutSuspendedProcess` would resume. `StackInterpreter>>#initializeInterpreter:`, which the CoInterpreter runs too, now stores nil there after the special objects are read, and unlinks the processes of the saved chain (their `nextLink`, which `addLastLink:toList:` expects to be nil if the image resumes one of them; `StackInterpreter>>#emptyTheCalloutChain`) (`VMCalloutChainTest`)
* VM: the table of external semaphore signals grows under its lock. `ioSetMaxExtSemTableSize` (primitive 49, `VirtualMachine>>#maxExternalSemaphoresSilently:`, also run by `maxExternalSemaphores:` when the image's ExternalSemaphoreTable fills up) reallocated the table without `requestMutex` while other threads and signal handlers (the FFI worker, the socket resolver, OSProcess's SIGCHLD handler, the FilePlugin's callbacks) signalled it through `signalSemaphoreWithIndex`: a signal could be written into the freed table or lost in the copy, which the image's own comment warns of. The realloc and the clearing of the new entries now hold `requestMutex` with the asynchronous signals blocked, as the signallers do; `signalSemaphoreWithIndex` reads the table's size under the lock too (index 0 is still ignored without it), the mutex is created before the first table, and a failed realloc keeps the old table. New test `tests/semtable/run.sh` (`semtableTest.c`: threads signal indices 1..2048 while the VM thread grows the table 8 times, 300 rounds, under ThreadSanitizer and AddressSanitizer, every signal delivered once; before the fix TSan reports the race and ASan a heap-use-after-free or lost signals). A signal costs the same as before (354 ns in a loop on one thread, mostly its two `pthread_sigmask` calls)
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
