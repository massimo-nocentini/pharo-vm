# CallbackKit

The callback kit lets a plugin's C code ask the image a question in the middle of a primitive (a SQL
function, a collation, a regex callout) and use the answer synchronously. Its design is Phase 2 SPEC
section 4; the user documentation (`docs/CallbackKit.md`) comes with WP-E1.

v1 has one backend, the **coroutine** (DC-1). The library call runs on a C stack of its own. When the
library calls back, the stack switches back to the primitive, and the primitive answers the operation
object. The image evaluates the request in the caller's Process and sends the same primitive again
with the answer, which switches back into the library. The switch is hand-written for x86-64 System V
and AArch64 (Linux, macOS), and uses Fibers on Windows x64 and arm64. Emscripten and 32-bit targets have
no backend, and neither does a process with a shadow stack (CET, GCS) or one run with
`PHARO_CBK_BACKEND=none`; there every operation fails with `PrimErrUnsupported`.

## Files

| file | what |
|---|---|
| `include/cbk.h` | engine side, no VM header: `cbk_call`, `cbk_value` (NIL BOOL INT FLOAT UTF8 LATIN1 UCS4 BYTES INTS), the answers, `cbk_kind_config`, `cbk_set_timed`, `cbk_image_us` |
| `include/cbkGlue.h` | glue side: `cbk_init`, `cbk_run`, `cbk_release`, `cbk_destination`, `cbk_object_of`, `cbk_value_of`, `cbk_abort`, `CBK_PRIMITIVES` (`primitiveCallbackClose`, `primitiveCallbackInfo`, `primitiveCallbackResume`), the op slot layout |
| `src/core/cbkCore.c` | the table of 64 live ops (R-K9), packed ids (SPEC 5.3) with a FIFO of free slots, request numbering (DC-34), the answer buffer, the clock, the thread check (R-K8), unload refusal |
| `src/coro/` | TimSort's `src/coro` generalised to a size per stack (`cbkCoroPosix.c`, `cbkCoroX64.c`, `cbkCoroA64.c`, `cbkCoroFibers.c`); TimSort keeps its own copy (DC-37) |
| `src/glue/cbkGlue.c` | `cbk_run`, the request objects made on the operation's stack (R-K3), conversions both ways, `op.buffers`, the three primitives |
| `tests/kittest.c`, `tests/fakevm.[ch]` | the C tests, over a fake VM that refuses any proxy call R-K2 forbids on a kit stack |
| `tests/run-c-tests.sh` | lanes `core coro coro-asan cross-win wasm` and the rules |

`cmake/plugins.cmake` builds the kit as one static library, position-independent and with hidden
visibility (`PharoCallbackKit`, in `build/callbackkit`, outside the packages). A plugin links it with
`pharo_add_callback_kit(<plugin>)`. Each native plugin gets its own copy of the tables and stacks. On
Emscripten the builtin plugins share one copy, which has no backend.

The test vehicle is `plugins/CallbackKitTestPlugin`. Its primitives are callN, callArgs, nest, depth,
sink, wrong thread, and WP-D0's probe step. `tests/kitstack.st` runs the WP-D1 proofs on a real VM,
and `probe/probe.st` times the kit call.

The image's half is the package `CallbackKit` of the submodule `plugins/UtilsPlugin/vm-plugins-primitives.st`
(group `Callbacks`): `CallbackKitOperation` (the op object, whose `run:` is the loop of SPEC 4.3),
`CallbackKitRegistry`, `CallbackKit` (backends, sessions) and the errors. Its tests, `CallbackKit-Tests`
(group `CallbacksTests`), run over the CallbackKitTestPlugin; `tests/callbackkit/restart.st` checks a
real save and restart inside blocks (run it twice on a copy of an image that has both packages).

## Rules for a plugin that uses the kit (SPEC 4.2)

- R-K1: keep no oop and no `firstIndexableField` pointer in C across `cbk_call`. Destinations are
  re-read from `op.buffers` with `cbk_destination` after every switch.
- A kind with destinations gives `destinationsValid` (`cbk_kind_config`): before every resume of a live op
  the glue calls it on the VM's stack with `op.buffers` and the op's `wideProto` (checked by the glue just
  before), and a resend whose destinations are no longer
  what the first send accepted (another class, read-only, too small: the image ran and a block may have
  stored into `op.buffers`) fails with `PrimErrBadArgument` without resuming; its close then gives the
  body no destination (nil). Sinks on the kit stack keep their own cheap checks (`isOopImmutable` is not
  allowed there). It runs at every callback: it checks only what is written between two resumes (what a
  primitive writes at the end, it checks then).
- The lighter resume (SPEC 4.6): give every kind a `finish` (`cbk_kind_config`), the end of its
  primitive once `cbk_run` answers `CBK_RUN_DONE` (its answers written from `cbk_finished()`,
  `cbk_release`, the primitive's return or failure), called with the op's stack offset. The image's
  `run:` then sends `primCallbackResume: op answer: anObject` (`CBK_PRIMITIVES`'s third primitive, accessor
  depth 2, two arguments) after every block instead of the kind's own primitive with all its arguments,
  whose checks would be made and then ignored. The resume makes every check of a resend (LIFO group,
  `wideProto`, the answer's number, `destinationsValid`, the answer's kind) and answers what the kind's
  primitive would. A fresh op, an op of another plugin's kind or of a kind without a finish fail
  `PrimErrInappropriate`. The first send of an operation is always its own primitive.
- R-K2: code on a kit stack may call only the proxy functions listed in `cbkGlue.h`. Mark that code
  with `CBK_KIT_STACK_BEGIN` / `CBK_KIT_STACK_END` comments; the rules lane checks it, with the
  functions of the same file that it calls (transitively, wherever they are defined), and
  `--kit-stack-files` adds a plugin's files.
- R-K6: a library handle with a live op is busy (`cbk_handle_busy`). Its close, reset and finalize are
  refused.
- Give callback-capable primitives accessor depth 2: a destination or an answer forwarded by a
  `become:` during a callback then fails the resend with `PrimErrBadArgument`, the VM follows the
  forwarders, and it sends the primitive again.
- Bad answers fail the resend with `PrimErrCallbackError` (20, `#'callback error'`) and leave the op
  pending, so the image signals `CallbackKitBadAnswer` and its unwind closes the op. The 65th live op
  fails with `PrimErrLimitExceeded` (15).
- A request whose objects cannot be made answers the op with `requestArgs` set to the bytes it needs (a
  SmallInteger) and `requestSeq` unchanged. The image collects, grows memory if needed (as
  `Behavior>>handleFailingBasicNew:` does) and sends the primitive again.
- No room for a sink's objects (`cbk_abort_no_room`), for `op.buffers`, or for a finished op's result
  (`cbk_return_no_room`: SQLite's row) answers the op made fresh again (id 0) with `requestArgs` the
  bytes (at least 1 MiB); the image makes room the same way and the resend runs the library call
  afresh. No run path of the kit (`cbk_run`, `cbk_return_no_room`, a close) fails a primitive with
  `PrimErrNoMemory` (`primCallbackInfo` and the CallbackKitTestPlugin's own answers still can): the VM's
  retry of that failure ends in
  `CoInterpreter>>ceActivateFailingPrimitiveMethod:`, which reads the method's header through a
  pointer its full GC does not update.
- A closed op keeps its now dead id, so a later send with it fails with `PrimErrNotFound`. A finished
  op is fresh again (id 0).
- Nested calls of a library on one handle that must end innermost first (SQLite's statements of one
  connection) put their ops in one LIFO group with `cbk_set_lifo_group`. `primitiveCallbackClose`
  of an op of a group then fails with `PrimErrInappropriate`, closing nothing, while an op of the same
  group opened after it is live; the image signals `CallbackKitError` and the op stays live. An
  unwinding process closes its ops innermost first anyway, and so does sqlite.st at quit.

## Running the tests

```
sh plugins/CallbackKit/tests/run-c-tests.sh --vm-build <configured native VM tree> \
    --emsdk <emsdk> --mingw-headers <MSYS2 headers dir with clangarm64/include>
```

Only CI can run the AArch64 switch with BTI, Windows Fibers (cross-win only compiles them), and macOS.

## Measurements (gate G-C part 1, rerun after the fixes of agy's counter-review, 2026-12-06)

Native Cog VM, Pharo 15, `taskset -c 49` (its sibling idle), best of 5 per measure, four runs (`CallbackKitBenchmark run`
of vm-plugins-primitives.st's group `CallbacksBenchmarks`, `SQLiteCallbackBenchmark run` of sqlite.st's): a callback of
the CallbackKitTestPlugin 235-244 ns (T1 <= 350 ns: pass; 218 ns before this round's checks); a SQLite function
565-651 ns per row over the C expression on a connection without blocks (T2 <= 500 ns: missed by 1.13-1.30x; 504 ns
before); a collation of 100,000 rows (1.55 million comparisons) 1.01-1.10 s (T3 <= 0.6 s: missed by 1.7-1.8x; 0.96 s
before); a Smalltalk aggregate 778-871 ns per row. This round's checks at every callback (the destinations, A1; the
op's `wideProto`, A10; the LIFO group, A2) cost about 16-60 ns of that, after their cheapening. The correctness matrix
(T5) passes. Without callbacks (T6), measured over 11 link layouts of each build and paired layout by layout (the
layout of the plugin moves these cells by 2-4 %), the SQLitePlugin's eager paths are within 2 % of the pre-D3 sources
(medians +0.4 % to +1.9 %), and sqlite.st's group costs nothing (-1.4 % to +0.7 %). The full report is the gate's
(IMP/gate-GC.md of the Phase 2 work).
