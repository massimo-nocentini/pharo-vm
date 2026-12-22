# Unified Instruction Representation Using LLVM IR

*Status: Exploratory design note (2026-12-10)*

## Context and Motivation

In `pharo-vm`, the semantics of Smalltalk bytecodes and hot primitives are currently maintained in multiple separate places:

1. **Bytecode interpreter**: `StackInterpreter` / `CoInterpreter` and `InterpreterPrimitives` (Smalltalk/Slang translated to C by `CCodeGenerator` and post-processed by `Gnuifier`).
2. **Baseline JIT**: `SimpleStackBasedCogit` / `StackToRegisterMappingCogit` and `CogObjectRepresentationForSpur` (hand-written CogRTL templates for bytecodes and JIT-inlined primitives), backed by separate per-architecture code generators (`CogX64Compiler`, `CogARMv8Compiler`, `CogARMCompiler`, `CogIA32Compiler`, `CogRiscVCompiler`, `CogMIPSELCompiler`).
3. **WebAssembly fast interpreter**: `src/emscripten/fastinterp/interpret.inc` (a hand-written C fast path with top-of-stack caching and inline hot primitives).

The goal of this exploration is to evaluate using **LLVM IR as a single canonical representation of VM instructions (bytecodes and hot primitives)** so that one semantic definition can be lowered automatically to the interpreter, a baseline JIT, and potentially AOT/WebAssembly targets.

---

## Key Distinction: Build-Time LLVM IR vs. Runtime LLVM

### 1. Replacing Slang → C for the whole VM: **Not recommended**
- Clang (native and Emscripten) already lowers Slang-generated C to LLVM IR and optimizes it.
- Emitting LLVM IR directly from Slang for the whole VM would require reproducing C ABI lowering (calling conventions, struct padding, varargs, platform headers), replacing inline `cCode:` snippets, and tightening Slang's loose type system (`SlangTyper` / `SlangReturnTypeChecker`).
- Even the main interpreter optimization LLVM enables—tail-call threaded dispatch (`musttail` + `preserve_none`) keeping `IP`/`SP`/`FP` pinned in registers—can now be accessed from C via Clang attributes.

### 2. Embedding LLVM as a runtime JIT: **Poor fit for baseline; very heavy for Tier 2**
- **Baseline JIT**: Pharo is a live image where thousands of methods compile lazily. Cogit compiles methods in microseconds; LLVM JIT compilation (even `-O0`/ORC) has much higher compile latency and memory overhead, bloats the VM binary by tens of megabytes, and does not help the WebAssembly build.
- **Tier-2 Optimizing JIT**: Translating raw Smalltalk bytecodes 1-to-1 to LLVM IR yields limited speedups without Smalltalk-level speculative optimization first (PIC-driven inlining, type feedback, `SmallInteger` unboxing, closure elimination—as in Sista/Scorch). Integrating Spur's moving GC (`gc.statepoint`), OSR, and deoptimization back to Cog/interpreter frames is also high-complexity.

### 3. Build-time canonical LLVM IR for instructions: **Strong candidate**
Using LLVM **at VM build time** (not shipped at runtime) as the canonical IR for bytecode and primitive definitions—following the **Deegen** (LuaJIT Remake) / **Copy-and-Patch** (CPython 3.13) model, and aligned with Pharo's **Dru** lineage—plays to LLVM's strengths while avoiding its runtime costs.

---

## Proposed Pipeline Architecture

```text
Single source of truth (Slang/Smalltalk DSL or constrained C/C++ for bytecodes + hot primitives)
        │
        ▼  (build time: Slang → C → clang -emit-llvm, or direct IR emission)
Canonical Instruction LLVM IR
  (with VM intrinsics: readOperand, push/pop, safepoint, ic_send, dispatch_next)
        │
        ├──▶ Pass 1: Interpreter Backend
        │      • Pin IP/SP/FP/TOS in dedicated registers (preserve_none + musttail)
        │      • Automatically outline slow paths (GC, send miss, overflow) as cold calls
        │      • Lower to native threaded interpreter AND WebAssembly interpreter
        │
        ├──▶ Pass 2: Baseline JIT Backend (Copy-and-Patch stencils, build-time)
        │      • Turn bytecode immediates, literals & jump targets into relocatable symbols
        │      • Specialize stencils for TOS-in-register states & fused hot bytecode pairs
        │      • Compile via LLVM backends to stencil tables for x86_64 / ARM64 / RISC-V / etc.
        │      • Runtime JIT copies & patches stencils in microseconds (zero LLVM at runtime)
        │
        └──▶ Pass 3 (Optional Future): AOT / Whole-Method Optimization
               • Concatenate canonical instruction IR for hot/frozen methods (or Wasm hot paths)
               • Let LLVM optimize across bytecode boundaries offline
```

### Expected Benefits
- **Single source of truth** across interpreter, baseline JIT, and Wasm fast interpreter.
- **Eliminates per-ISA backend maintenance** (`CogX64Compiler`, `CogARMv8Compiler`, `CogRiscVCompiler`, etc.) by leveraging LLVM's instruction selection, register allocation, and SIMD support at build time.
- **Automatic hot/cold splitting** so slow paths (allocation, GC, cache miss, `LargeInteger` fallback) do not degrade register allocation on the hot path.
- **Preserves Smalltalk simulation** if Slang/Smalltalk remains the authoring frontend.

---

## Pharo-Specific Engineering Challenges

1. **Matching `StackToRegisterMappingCogit` performance (stack caching)**
   - Cogit avoids stack memory traffic via `simStack` register mapping across bytecodes.
   - Naive per-bytecode stencils push/pop memory on every bytecode and will lag behind Cogit.
   - **Mitigation**: Automatically specialize stencils for 1–2 top-of-stack values cached in registers (similar to `tos` state 0/1 in `src/emscripten/fastinterp/interpret.inc`) plus fused superinstructions for common pairs (e.g., `pushTemp` + `send+`, `compare` + `jumpIfFalse`).

2. **Unified stack frames, `thisContext`, and Debugger support**
   - `CoInterpreter` currently bridges distinct interpreter and Cog JIT frame layouts for stack-to-`Context` reification, stepping, and `become:`.
   - A unified instruction IR is dramatically cleaner if the generated interpreter and stencil JIT share **one uniform frame layout**.

3. **Spur moving GC & embedded oops**
   - Safepoints (sends, allocations, interrupt checks) can trigger Scavenge or Compaction, relocating `CompiledMethod`, receiver, and literals.
   - Stencils that embed object pointers need a compact **oop-relocation map** per JITted method (or indirect lookup via the method's literal frame).
   - Keeping live Smalltalk temps and stack slots in the Smalltalk stack frame across safepoints avoids needing full LLVM `gc.statepoint` rewriting.

4. **Inline Caches (PICs)**
   - Smalltalk send performance depends on monomorphic and polymorphic inline caches.
   - The canonical IR needs an explicit inline-cache intrinsic (e.g., `@vm.send_ic(selector, nargs, ic_slot)`) lowered to a method-cache/PIC table lookup in the interpreter and a patchable call/dispatch stencil in the JIT.

5. **Authoring language (do not hand-write `.ll`)**
   - LLVM IR is well-suited as the build-time transformation IR, not as a human-authored source format (verbose SSA, frequent cross-version IR churn).
   - Instructions should be authored in **Slang/Smalltalk** (to keep VMMaker simulation) or a **constrained C/C++ DSL** and compiled to LLVM IR via Clang.

---

## Validation Prototype (`experiments/llvm-ir-prototype/`)

Implemented and benchmarked on branch `pharo-12-llvm-ir-prototype` (`make -C experiments/llvm-ir-prototype test`), lowering a single canonical SistaV1 bytecode specification (`src/bytecodes.c` -> `build/canonical.ll`) across all three passes:

- **Pass 1 (Interpreter)**: native x86-64 `ghccc + musttail` (pinning `vm/ip/sp/fp/tos/method` in `r13/rbp/r12/rbx/r14/r15` with TOS=0/1 caching), native & Wasm `switch`/`switch-tos` (`br_table`), and Wasm `musttail` (`return_call_indirect`).
- **Pass 2 (Copy-and-Patch JIT)**: 128 PIC stencils extracted from ELF64 for both **x86-64** (4,037 B, 100 trailing fallthrough jumps trimmed) and **AArch64** (5,148 B, 106 trimmed); zero-LLVM runtime stitcher compiles 8 SistaV1 methods in ~8–14 µs/method with 2-page W^X layout (`[RX code | RW data pool]`) so Spur moving GC relocates heap literals without remapping code writable.
- **Pass 3 (Offline Whole-Method AOT)**: stitches canonical instruction IR across bytecode boundaries and promotes expression stack & temps to SSA via `opt -O3` for both native x86-64 and WebAssembly (`wasm32`), preserving uniform `VMFrame` / `thisContext` interoperability across all tiers.

### Empirical Findings (x86-64 Cascade Lake, LLVM 18, Emscripten 6.0.10, Node 25.2.1)

- **Native x86-64**: `ghccc + musttail` runs **1.8–1.9x** faster than `switch` (77 Msend/s); **Copy-and-Patch JIT** hits **170 Msend/s** (3.7–6.1x over `switch`, ~78% of native Cogit's 217 Msend/s on the same host); **Offline AOT `-O3`** hits **225 Msend/s** (8.9–9.1x over `switch`).
- **WebAssembly (`wasm32` / V8)**: Contrary to the initial assumption, `musttail` (`return_call_indirect`) is **2–3x slower** than single-loop `br_table` (`switch` / `switch-tos`, 42–48 Msend/s vs. 24 Msend/s) in V8 because of indirect table signature/bounds checks and cross-function local spilling — confirming why `src/emscripten/fastinterp/interpret.inc` uses a single `hotH0` loop. Pass 1 should therefore lower to `ghccc + musttail` on native and single-loop `br_table` + TOS caching on WebAssembly.
- **Offline AOT on WebAssembly**: reaches **122 Msend/s** and **3.6–5.0x** speedup over Wasm interpreters (vs. 41 Msend/s in `build-wasm/node/pharo`), making offline AOT of hot packaged-image methods (Bloc layout, `PharoGToolkitParagraph`, `Collection`/`String` loops) the highest-leverage browser optimization.
- **Uniform Frames & Moving GC**: verified live cross-tier call chains (`Interp -> Copy-and-Patch JIT -> AOT`, `JIT -> Interp -> JIT`, and Wasm `musttail -> AOT -> musttail`) with exact `thisContext` PC walking and W^X Spur literal relocation.

---

## Phase 1 + Phase 2: Native `StackInterpreter` Integration (`LLVM_IR_INTERP=ON`)

Implemented directly inside `pharo-vm` behind the opt-in CMake option `-DLLVM_IR_INTERP=ON` (default `OFF`, leaving stock `StackVM` and `CoInterpreter`/`Cogit` completely untouched):

- **Phase 1 — Canonical Spur64 SistaV1 Instruction IR (`src/llvmir/`)**:
  - `src/llvmir/include/spur64_types.h`: real `Spur64BitMemoryManager` header layout, tags (`SmallInteger`, `Character`, `SmallFloat64`), forwarding pun, immutability & remembered bits, compact class indices, real `StackInterpreter` `StackPage` frame offsets, and `LLVMIRHotState` bridge ABI.
  - `src/llvmir/include/vm_intrinsics.h` + `src/llvmir/src/bytecodes.c`: constrained C DSL defining 74 canonical `@bc_*` functions covering the SistaV1 hot bytecode set (pushes, ivars, literal vars with forwarding guards, temps/args, returns, `SmallInteger` + `SmallFloat64` arithmetic/comparisons with compare-branch fusion, `at:`/`at:put:`/`size` with `atCache` & 255-slot overflow headers, `==`/`~~`/`class`, `FullBlockClosure` activation & eden allocation, `Array` eden allocation, sends, `super` sends, jumps with `stackLimit` back-edge safepoints, remote temps, `thisContext`, and immutability/write-barrier guards). Compiled at build time via `clang -O2 -fno-inline-functions -emit-llvm -S` into `canonical.ll`.
- **Phase 2 — Pass 1 Native Threaded Interpreter (`cmake/llvmir.cmake`, `llvm.st` `LLVM-VMBackend`, `scripts/compile-aot-profile.sh`)**:
  - `llvm.st` `LLVMPass1NativeCompiler` (`scripts/compile-aot-profile.sh --mode lower-pass1`; formerly `src/llvmir/tools/lower_pass1.py`, retired in Milestone M9d.2): CFG-aware LLVM IR lowering from `canonical.ll` to a native x86-64 (`ghccc`) / AArch64 (`preserve_nonecc`) + `musttail` threaded interpreter (`interp_pass1.o`, zero runtime LLVM dependency) pinning `vm/ip/sp/fp/tos/method` in registers (`r13/rbp/r12/rbx/r14/rsi` on x86-64; `x20..x25` on AArch64), dual 256-entry TOS=0/1 dispatch tables, shared 3-probe `methodCache` send & hot-primitive helpers, and zero-C-call hot handlers (all slow paths tail-call cold thunks).
  - `llvm.st` `LLVMInterpPreparer` (`scripts/compile-aot-profile.sh --mode prepare-interp`) + `src/llvmir/src/runtime_bridge.inc`: rewrites generated `interp.c` into `interp_llvmir.c` (renaming `interpret()` to `interpretGeneric()` for cold fallbacks, enlarging `methodCache` to 4096×8-word entries with precomputed activation metadata and `atCache` to 64 entries, and checking all Spur64/`StackPage`/`LLVMIRHotState` invariants via `_Static_assert`).

### Real Image Verification & Head-to-Head Benchmarks (Linux x86-64, Clang 18 / LLVM 18)

| Image / Workload | Stock `StackVM` (`LLVM_IR_INTERP=OFF`, `gcc3x-interp.c`) | LLVM-IR Pass 1 (`LLVM_IR_INTERP=ON`) | Speedup vs. Stock | Native Cogit (Ref) |
|---|---:|---:|---:|---:|
| Pharo 13 `0 tinyBenchmarks` (bytecodes/s) | 853–856 M/s | **1,166–1,167 M/s** | **+36.5%** | 2,305 M/s |
| Pharo 13 `0 tinyBenchmarks` (sends/s) | 47.6–47.8 M/s | **65.7–68.9 M/s** | **+38–44.6%** | 207.5 M/s |
| Pharo 15 `0 tinyBenchmarks` (bytecodes/s) | 846–856 M/s | **1,166–1,170 M/s** | **+37.3%** | — |
| Pharo 15 `0 tinyBenchmarks` (sends/s) | 48.7–49.1 M/s | **62.6–66.1 M/s** | **+34.5%** | — |

- **Real Pharo 13 test suites (`LLVM_IR_INTERP=ON`, verified across Clang 18 Release, `DEBUGVM=1` assertions, and GCC 13 Release)**:
  - `Kernel-Tests` (981/981), `OpalCompiler-Tests` (1,609/1,609), `UnifiedFFI-Tests` including FFI callbacks (202/202), `Collections-Sequenceable-Tests`, `Collections-Strings-Tests`, `Collections-Unordered-Tests`, and `Reflectivity-Tests` (**7,500+ total passing, 0 VM failures/errors**).
  - Targeted Spur64 & runtime edge-case checks (Release + `DEBUGVM=1`): anonymous `Behavior` `basicNew` (unhashed fallback + `classTable`-verified fast path), `super` sends (`nil` superclass / `FullBlockClosure` / nested blocks), `receiverIsOnStack` closures, object-as-method (`run:with:in:`), `become:` on cached methods, `primitiveObjectAtPut`, >255-slot overflow headers, `SmallFloat64`/`BoxedFloat64`, old-to-new write barrier, immutability, `AndreasSystemProfiler`, and full GC.

---

## Phase 3: Pass 2 Build-Time Copy-and-Patch Baseline JIT (`LLVM_IR_JIT=ON`)

Implemented directly on top of Pass 1 inside native x86-64 `StackVM` behind the opt-in CMake option `-DLLVM_IR_JIT=ON` (used together with `-DLLVM_IR_INTERP=ON`, default `OFF`; stock `StackVM`, `LLVM_IR_INTERP=ON` alone, and `CoInterpreter`/`Cogit` remain untouched):

- **Single-Source-of-Truth Build-Time Stencil Pipeline (`llvm.st` `LLVMPass2StencilCompiler` + `LLVMElf64StencilExtractor`, `scripts/compile-aot-profile.sh --mode lower-pass2` / `--mode extract-stencils`, `cmake/llvmir.cmake`)**:
  - Lowers the **exact same `canonical.ll`** (compiled from `src/llvmir/src/bytecodes.c`) into 396 position-independent Copy-and-Patch stencils with zero runtime LLVM dependency (`ldd` links zero `libLLVM*` libraries).
  - Verified multi-ISA stencil extraction from the identical `canonical.ll`: **x86-64** (`396` stencils, `33,773` B, `173` trailing fallthrough jumps trimmed) and **AArch64** (`396` stencils, `36,052` B, `174` trailing fallthrough jumps trimmed).
  - Eliminates per-bytecode dispatch, constant-folds per-method FP-relative temp offsets (removing runtime `numArgs` branching on `pushTemp`/`popStoreTemp`/`storeTemp`), specializes constant-`numArgs` returns, caches TOS=0/1 via a sound 2-pass CFG dataflow (inserting `jit_flush_tos` / flush-on-jump at disagreeing merge edges), and fuses hot superinstructions (`compare + jumpIfFalse/True`, constant SmallInt `+/-` & `</<= + jumpFalse`, and State-1 FP-temp `+/-` & `</<= + jumpFalse`).
- **Uniform `StackPage` Frames & Seamless Mixed-Tier Interoperability (`src/llvmir/src/jit_pass2.inc`, `llvm.st` `LLVMPass1NativeCompiler` `--with-jit`)**:
  - Pass 2 shares the exact 6-word `StackInterpreter` `StackPage` frame layout (`FoxCallerSavedIP` .. `FoxIFReceiver`) and `ghccc` register assignment (`r13/rbp/r12/rbx/r14/rsi`) as Pass 1, so mixed Pass 1 + Pass 2 frames interoperate transparently for `thisContext` / `Context` marriage, Debugger `Context>>step`, non-local returns, `FullBlockClosure`, `super` sends, and re-entrant FFI callbacks.
  - **2-way Polymorphic Inline Caches (PICs)** (`64` B = 1 cache line in RW memory) dispatch monomorphic/polymorphic Smalltalk sends directly to callee JIT code and inline 0-arg quick primitives (`^self`, `^ivarN`, constants) with zero frame push; returns resume JIT callers in O(1) via a direct-mapped `ReturnMap` (`8192` entries) with self-healing miss refill.
  - **Lazy tier-up & heartbeat OSR**: hot `CompiledMethod`s compile lazily from Pass 1 via `methodCache[+52/+56]` countdown (`LLVMIR_JIT_THRESHOLD = 16`), hot `CompiledBlock`s compile via `blockCounters`, and long-running loops OSR into Pass 2 on back-edge heartbeat checks (`llvmir_rt_events` -> `llvmir_jit_try_osr`).
- **Strict W^X, Spur64 Moving-GC & Cache-Invalidation Safety (`src/llvmir/src/jit_pass2.inc`, `LLVMInterpPreparer` `--with-jit`)**:
  - Contiguous 8 MB arena split into `[4 MB RX code slab | 4 MB RW data/PIC slab]`; code pages are only briefly `mprotect`ed `RW` during method stitching and immediately resealed `RX` (no page is ever `W+X`).
  - Zero raw Spur64 heap oops embedded in RX code pages (literals load live from `%method`; `cur_ip`/`caller_ip` compute `%method + const_bc_off`), and zero JIT code addresses ever live on the C stack or `StackPage`s (every cold path `musttail`s a permanent static `ghccc` thunk in `interp_pass1.o`).
  - Full hooks wired for `flushMethodCache` / `fullGC` / `voidVMStateForSnapshot` (`llvmir_jit_flush_all`), `doScavenge` (`llvmir_jit_on_scavenge`, selectively invalidating NewSpace refs while preserving OldSpace JIT code and `ReturnMap` entries), `postBecomeAction`, `primitiveFlushCacheByMethod`, `primitiveFlushCacheBySelector`, `primitiveObjectAtPut`, and `primitiveAtPut` / `primitiveStringAtPut` / inline `bytecodePrimAtPut` on `CompiledCode`.

### Real Image Verification & Head-to-Head Benchmarks (Linux x86-64, Clang 18 / LLVM 18, 3 trials)

| Image / Metric | Stock `StackVM` (`OFF`) | Pass 1 (`LLVM_IR_INTERP=ON`) | Pass 2 Copy-and-Patch (`LLVM_IR_JIT=ON`) | Speedup vs. Stock | Native Cogit (Ref) |
|---|---:|---:|---:|---:|---:|
| Pharo 13 `0 tinyBenchmarks` (M bc/s, med / range) | 844 (774–858) | 1,161 (1,161–1,167) | **2,563** (2,237–2,565) | **3.04×** (**1.10× Cogit**) | 2,335 (2,335–2,337) |
| Pharo 13 `0 tinyBenchmarks` (M sends/s, med / range) | 48.9 (48.9–49.0) | 68.5 (58.4–68.9) | **178.9** (169.8–178.9) | **3.66×** (73% Cogit) | 244.4 (244.2–244.4) |
| Pharo 15 `0 tinyBenchmarks` (M bc/s, med / range) | 857 (852–857) | 1,168 (1,168–1,168) | **2,457** (2,230–2,570) | **2.87×** (**1.15× Cogit**) | 2,143 (2,141–2,302) |
| Pharo 15 `0 tinyBenchmarks` (M sends/s, med / range) | 49.3 (48.0–49.3) | 66.0 (65.7–66.2) | **181.6** (165.1–181.6) | **3.69×** (84% Cogit) | 216.6 (216.3–229.8) |

- **Code arena limit for tests (`LLVMIR_JIT_ARENA_KB=<n>`)**: uses only the first `<n>` KB of the 16 MB code arena (at least 32), so that it fills and is flushed often. The value can only lower the limit; anything else is reported on stderr and ignored. A method whose code cannot fit is not compiled. A flush keeps the `methodCache` entries that hold Pass 3 code, and in a build with `DEBUGVM=1` it asserts that no entry and no AOT slot points into the arena. `scripts/run-stress-runtime.sh --env LLVMIR_JIT_ARENA_KB=1024` runs the stress cases this way, and an exported variable reaches the VMs of `scripts/run-diff-fuzz.sh`.
- **Zero-LLVM Runtime Compile Latency** (`LLVMIR_JIT_STATS=1`):
  - `0 tinyBenchmarks`: `1,401` methods compiled, **median `12.6 µs/method`** (mean `15.1 µs`, p95 `30.0 µs`).
  - Full Pharo 13 7,500-test workload: `20,229` methods compiled across `48` full arena flushes, **median `14.9 µs/method`** (mean `18.7 µs`, p95 `44.8 µs`).
  - Full Pharo 15 3,305-test workload: `12,895` methods compiled across `31` arena flushes, **median `13.5 µs/method`** (mean `17.2 µs`, p95 `36.5 µs`).
- **Real Pharo 13 & Pharo 15 Test Suites (`LLVM_IR_JIT=ON`, Release Clang 18 AND `DEBUGVM=1` assertions)**:
  - **Pharo 13 Release**: `7,500 / 7,500` passing (`0` failures, `0` errors) across `Kernel-Tests` (981), `OpalCompiler-Tests` (1,609), `UnifiedFFI-Tests` (202), `Collections-Sequenceable-Tests` (1,762), `Collections-Unordered-Tests` (1,781), `Collections-Strings-Tests` (843), and `Reflectivity-Tests` (322).
  - **Pharo 13 `DEBUGVM=1`**: `2,792 / 2,792` passing (`0` failures, `0` errors, `0` VM assertions) across `Kernel-Tests` (981), `OpalCompiler-Tests` (1,609), and `UnifiedFFI-Tests` (202).
  - **Pharo 15 Release**: `3,305 / 3,305` passing (`0` failures, `0` errors) across `Kernel-Tests` (906) and `OpalCompiler-Tests` (2,399).
  - **Targeted Spur64 & Runtime Stress Suite (Release + `DEBUGVM=1`)**: hot loops interleaved with `Smalltalk garbageCollect` / `voidCogVMState` / `Object flushCache`, two-way `become:` on live JITted `CompiledMethod`s, live method recompilation, `FullBlockClosure` non-local returns, Debugger `Context>>step` over JITted methods, `super` sends, megamorphic PIC sites, `SmallInteger` overflow + `SmallFloat64`/`BoxedFloat64`/`NaN` edge cases in fused ops, old-to-new write barriers + >255-slot arrays + immutability, re-entrant `FFICallbackParametersTest` interleaved with GC & `flushCache`, and `AndreasSystemProfiler`.

---

## Phase 3b: LLVM 23.1.7 Migration & Closing the Send-Rate / Compile-Latency Gap

Upgraded the build-time toolchain to **LLVM 23.1.7** (still zero runtime LLVM dependency: `ldd` confirms `0 libLLVM/libclang links`) and eliminated the structural causes of the Phase 3 send-rate gap vs. Native Cogit (BTB mispredictions on indirect `ReturnMap` jumps, monolithic 465 B `send_pic` stencils, frame-push/receiver-store-to-load stalls, and O(methodCache) PIC upgrades):

- **LLVM 23.1.7 Build-Time Compatibility (`cmake/llvmir.cmake`, `LLVMPass1NativeCompiler`, `LLVMCanonicalModule`)**:
  - `cmake/llvmir.cmake` queries `${LLVMIR_CLANG} --version` directly (supporting `-DLLVMIR_CLANG=...` overrides even when `CC` is a different Clang version) and pairs `opt`, `llc`, and `llvm-objdump` strictly from the same LLVM installation (`HINTS ${_clang_dir} ${_clang_real_dir} NAMES_PER_DIR NO_DEFAULT_PATH`), preventing version mismatches while staying 100% backward-compatible with LLVM 18.
  - Fixed `branch_weights` metadata parsing (`!{!"branch_weights", !"expected", i32 <signed>, i32 <signed>}` with unsigned 32-bit comparison) so `UNLIKELY()` annotations are preserved under LLVM 23 instead of defaulting to `LIKELY`.
- **Hardware RSB `callq`/`retq` & Specialized Callee Entry-1 Prologues (`LLVMPass1NativeCompiler`, `LLVMPass2StencilCompiler`, `LLVMElf64StencilExtractor`, `jit_pass2.inc`, `runtime_bridge.inc`)**:
  - Replaced indirect `jmp *%rdi` + 128 KB `ReturnMap` hash-table lookup on the hot send/return path with hardware `callq *pic0+16(%rip)` into specialized callee Entry-1 prologues (`jit_prologue_na{0,1,2,n}_nn{0..4,any}`) and a 34-byte branchless `retq` fast path when `%rsp != vm->jitBaseRsp` (splitting the cold `isBlock` + `cfp == NULL` + `ReturnMap` fallback to 8 shared cold companions `jit_return_slow[_s1]_na{0,1,2,n}`).
  - Preserved zero-JIT-address C-stack safety via 2-instruction naked `module asm` wrappers (`movq 280(%r13), %rsp; jmp _impl`) on all 22 JIT-to-Pass-1/C thunks, stack-local `LLVMIRHotState` per `interpret()` activation (safe across multi-level nested FFI callbacks exiting via `siglongjmp`), and a **build-time RSB safety check** in `LLVMElf64StencilExtractor` asserting zero `%rsp`-mutating instructions across all x86-64 stencils.
  - Added **Entry-1 `push_rcvr` skip** (keeping `%r14 = rcvr` live into `insns[1]` to avoid the `FoxIFReceiver` store-to-load stall) and 40 2–3 instruction `retq` quick-primitive stubs (`llvmir_jit_quick_stubs[40]` for prims 256..295: `^self`, constants, `^ivar0..31`).
- **Hot/Cold Stencil Splitting, Intel JCC-Erratum Alignment, Direct PICs & Fusions (`spur64_types.h`, `bytecodes.c`, `LLVMPass2StencilCompiler`, `LLVMElf64StencilExtractor`, `jit_pass2.inc`)**:
  - Added `@__vm_hole_cold` + branch-safe `jcc` inversion in `LLVMElf64StencilExtractor`, shrinking `send_pic_0_s1` from 465 B to **48 B** hot, `return_top_na0_s1` from 134 B to **34 B** hot, and splitting `send_add_fast_s1`/`send_sub_fast_s1`, `send_at_fast_s1`/`send_at_put_fast_s1`/`send_at_put_pop_fast_s1` (hot pointer-Array path with zero taken fallthrough jump), and all fused-op cold fallbacks out of the hot straight-line body.
  - Added **33-byte known-SmallInt 0-arg PIC send (`send_pic_0_smi_s1`)** when the preceding straight-line stencil mathematically guarantees a tagged `SmallInteger` in `%r14`, eliminating redundant tag extraction and taken branches before `callq`.
  - Added **build-time + stitch-time Intel Skylake/Cascade Lake 32-byte JCC-erratum mitigation** (`jcc_bad_mask` computed directly from raw ELF64 instruction bytes by `LLVMElf64StencilExtractor` + minimal multi-byte NOP pre-padding in `jit_pass2.inc`), eliminating DSB uop-cache stalls on 32-byte boundary crossings across all compiled methods.
  - Simplified `OOP_IS_SMI` to bit-0 test (`(o & 1) != 0`), replaced SmallInteger overflow bit-twiddling with hardware `OF` (`__builtin_add_overflow`/`__builtin_sub_overflow`), folded x86-64 immediates/FP offsets inline via `!absolute_symbol` (`R_X86_64_32S`), eliminated `pic_ptrs[]` double indirection via direct RIP-relative `HOLE_PIC0`, added `jumpTo: returnTop` (preserving exact `returnTop` PC on `BlockCannotReturn`), `at:put:; pop`, and State-0 temp-update (`temp := temp +/- 1`, `t1 := t1 + t2`) fusions, and replaced full `methodCache` scans on compile with O(pending) `g_jit_pending_pics[1024]` upgrades.
  - Multi-ISA stencil extraction from the single `canonical.ll` under LLVM 23.1.7: **x86-64** (`445` stencils, `29,581` B, `232` trailing fallthrough jumps trimmed) and **AArch64** (`445` stencils, `37,812` B, `190` trailing fallthrough jumps trimmed); also verified clean under LLVM 18 (`445` stencils each).

### Head-to-Head Benchmarks & Verification (Linux x86-64 Xeon Gold 6238R, LLVM 23.1.7, 3 trials)

| Image / Metric | Stock `StackVM` (`OFF`) | Pass 1 (`LLVM_IR_INTERP=ON`) | Pass 2 Copy-and-Patch (`LLVM_IR_JIT=ON`) | Speedup vs. Stock | Native Cogit (Ref) |
|---|---:|---:|---:|---:|---:|
| Pharo 13 `0 tinyBenchmarks` (M bc/s, med / range) | 897.5 (895.9–901.4) | 1,256.4 (1,238.2–1,263.4) | **3,402.0** (3,376.8–3,615.2) | **3.79×** (**1.44× Cogit**) | 2,364.9 (2,364.9–2,367.6) |
| Pharo 13 `0 tinyBenchmarks` (M sends/s, med / range) | 48.0 (47.9–48.0) | 70.2 (70.2–70.7) | **268.8** (267.5–269.5) | **5.60×** (**1.35× Cogit**) | 198.9 (198.9–198.9) |
| Pharo 15 `0 tinyBenchmarks` (M bc/s, med / range) | 894.3 (892.0–895.1) | 1,268.1 (1,257.2–1,271.3) | **3,419.0** (3,327.4–3,680.1) | **3.82×** (**1.42× Cogit**) | 2,408.0 (2,019.7–2,408.0) |
| Pharo 15 `0 tinyBenchmarks` (M sends/s, med / range) | 49.5 (49.5–49.5) | 71.4 (71.4–71.6) | **272.6** (272.1–273.0) | **5.51×** (**0.99× Cogit peak**) | 276.0 (203.9–276.0) |

*(Note: `0 tinyBenchmarks` uses integer-millisecond `Time millisecondClockValue`, so at ~3.4–3.7 B bc/s each `benchmark` run takes ~7–8 ms, causing discrete quantization steps. Native Cogit reference is the pre-existing `build/build/vm/pharo` Release binary.)*

- **Zero-LLVM Runtime Compile Latency (`LLVMIR_JIT_STATS=1`, LLVM 23.1.7)**:
  - Pharo 13 `0 tinyBenchmarks`: `1,406` methods compiled, **median `5.26 µs/method`** (mean `6.73 µs`, p95 `14.14 µs`) — **2.4× faster** than Phase 3 (`12.6 µs`).
  - Pharo 15 `0 tinyBenchmarks`: `1,420` methods compiled, **median `5.39 µs/method`** (mean `7.05 µs`, p95 `14.91 µs`).
- **Real Image Verification (LLVM 23.1.7 — 23,532 / 23,532 SUnit passes, 0 failures, 0 errors, 0 VM assertions)**:
  - **Pharo 13 Release (Pass 2)**: `16,252 / 16,252` passing across `Kernel-Tests`, `OpalCompiler-Tests`, `UnifiedFFI-Tests`, `Collections-Sequenceable-Tests`, `Collections-Unordered-Tests`, `Collections-Strings-Tests`, `Reflectivity-Tests`, `Slot-Tests`, `AST-Core-Tests`, and `Compression-Tests`.
  - **Pharo 13 `DEBUGVM=1` (Pass 2)**: `2,792 / 2,792` passing (`0` VM assertions) across `Kernel-Tests`, `OpalCompiler-Tests`, and `UnifiedFFI-Tests`.
  - **Pharo 15 Release (Pass 2)**: `3,305 / 3,305` passing across `Kernel-Tests` and `OpalCompiler-Tests`.
  - **Pharo 13 Release (Pass 1)**: `1,183 / 1,183` passing across `Kernel-Tests` and `UnifiedFFI-Tests`.
  - **10-part Adversarial & Invalidation Stress Suite** (verified across Pass 2 Release, Pass 2 `DEBUGVM=1`, and Pass 1 Release): 3-level nested FFI `qsort` callbacks inside 45-deep JIT recursion with `garbageCollect` & `voidCogVMState`, `SmallInteger` boundary overflows (`maxVal`/`minVal`/`0 - minVal`) in direct & fused ops, `jumpTo: returnTop` across 500-deep `StackPage` boundaries + NLR + exact `BlockCannotReturn` `returnTop` PC (`92`), `skip_push_rcvr` across 600-deep `StackPage` overflow + Entry-0 `perform:`, multi-arg `send_pic_n` + `jit_prologue_*_nny`, quick prims `256..295` + `^ivar35` + polymorphic quick/Smalltalk PICs, live `CompiledMethod>>at:put:` bytecode mutation while on stack, concurrent process switching + preemptive `Delay` + `AndreasSystemProfiler`, and `send_at_fast`/`send_at_put_pop_fast`/`send_pic_0_smi` edge cases (`ByteArray`, `ByteString`, immutability, old-to-new write barriers + scavenge, out-of-bounds, custom `#at:`/`#at:put:`, and `voidCogVMState`).
  - **Prototype (`experiments/llvm-ir-prototype`)**: native x86-64 + AArch64 stencil build (`128` stencils each) and all correctness / cross-tier / moving-GC checks pass under LLVM 23.1.7.

---

## Phase 4: Native AArch64 Support & Upstream LLVM 23.1.7 CI Matrix

Extended the exact same single-source-of-truth pipeline (`canonical.ll`) to native **AArch64** (Linux ARM64 primary, live-verified on GitHub Actions `ubuntu-24.04-arm`, plus Apple Silicon macOS readiness):

- **Calling Convention & Hardware RSB ABI (`LLVMPass1NativeCompiler`, `LLVMPass2StencilCompiler`, `spur64_types.h`)**:
  - Uses **`preserve_nonecc`** on AArch64 (pinning `%vm=x20, %ip=x21, %sp=x22, %fp=x23, %tos=x24, %method=x25` with zero frame spills on both Linux ELF64 and Darwin Mach-O).
  - `llvmir_enter_s0` saves both `sp` (`jitBaseRsp` +280) and `x30` (`jitBaseLr` +288) in a single `stp`; all 22 JIT-callable thunks use 3-instruction naked wrappers (`ldp x16, x30, [x20, #280]; mov sp, x16; b *_impl`); all 40 quick-primitive stubs emit `ldur x25, [x23, #-8]; <body updating x24>; ret`.
  - Pass 2 AArch64 stencils use `-mattr=+reserve-x18`, atomic `str x30, [sp, #-16]!; blr x16; ldr x30, [sp], #16` on PIC hits, 1-instruction RSB `ret` on fast returns, and build-time pure-Smalltalk machine-code checks in `LLVMElf64StencilExtractor` (`--annotate-machine-code`) enforcing zero `x18`/`x29` touches, zero `sp`/`ret` in non-PIC/non-return stencils, and exact `ReturnMap` `code_end` alignment.
- **AArch64 Stitcher & CI (`jit_pass2.inc`, `LLVMElf64StencilExtractor`, `cmake/llvmir.cmake`, `.github/workflows/build.yml`, `scripts/fetch-llvm.sh`)**:
  - Range- and alignment-checked AArch64 relocation patcher (`JUMP26`, `CALL26`, `CONDBR19`, `TSTBR14`, `ADR_HI21`, `ADD_LO12`, `LDST{8,16,32,64,128}_LO12`, `ABS64`), 4-byte `skip_push_rcvr` branch, dynamic `u32_pool` compaction/rollback, Linux `__builtin___clear_cache`, and Apple Silicon `MAP_JIT` ±4 GB `ADRP` range checks.
  - All Linux CI jobs fetch & SHA-256 verify upstream `llvmorg-23.1.7` via `scripts/fetch-llvm.sh`; the `llvm-ir` CI job runs natively on both `ubuntu-24.04` (`x86_64`) and `ubuntu-24.04-arm` (`aarch64`) — **passing on the very first live ARM64 run**.

---

## Phase 5: Real-World Macrobenchmarks & Hot Primitive / Block-Call Coverage

Profiled 8 diverse real-world Pharo 13 workloads (`LLVMIR_JIT_STATS=2` + `MessageTally`), uncovering **17.6M `pic_misses`** (primitive sends, 2-way polymorphic thrashing, uncached `atCache` on new objects, non-RSB block activation/returns, and O(N) PIC scans on every OpalCompiler bytecode/literal write into brand-new `CompiledMethod`s). Implemented single-source-of-truth dual-ISA (x86-64 + AArch64) optimizations across `src/llvmir/`:

- **41 Direct Hardware-RSB Leaf / Block / Megamorphic Stubs (`LLVMPass1NativeCompiler` / `LLVMPass1JitRsbStubsEmitter`, `jit_pass2.inc`)**:
  - Direct `callq`/`blr` -> `retq`/`ret` LLVM-IR stubs installed into PIC slots for `SmallInteger` ops (`1..17`, `asFloat` 40 -> `SmallFloat64`), inline Spur64 Eden `basicNew` (70) & `basicNew:` (71), `size`/`class`/`==`/`~~`/`identityHash`/`asciiValue`/`Character value:`, `at:`/`at:put:`/`stringAt:`/`stringAt:put:`/`objectAt:`, `stringCompare` (158), `stringReplace` (105), and verified `MiscPrimitivePlugin` `stringHash` & `indexOfAscii` (117).
  - Direct RSB `FullBlockClosure` activation (`value`, `value:`, `value:value:` via bytecodes `121`/`122` & PIC prims `206..208`) + RSB `ret` on local block returns (`93`/`94`) + dedicated NLR stencils (`88..92`).
  - Direct RSB 3-probe megamorphic `methodCache` dispatch (`llvmir_jit_mega_send_{0,1,2}`) + 4-way PIC (`128` B) + `16 MB` code / `8 MB` data demand-paged arena.
  - Reflectivity-safe `classIndex` fast paths (`Array`/`ByteString`/`ByteArray` `at:`/`at:put:`/`size`, `Character =`, `eqIdentClasses`) + L1-resident 64-Kbit 2-hash Bloom filter (`g_jit_seen_bloom`) eliminating O(N) PIC scans during Opal compilation.
  - Verified dual-ISA parity: **487 stencils** on both x86-64 (`35,126` B, `240` trimmed) and AArch64 (`36,512` B, `236` trimmed, `1,795/1,795` patched instructions decoded exact, `41/41` RSB stubs with `0` violations on Linux & Darwin).

### Real-World Macrobenchmark Results (Linux x86-64, Pharo 13, LLVM 23.1.7)

| Workload | Native Cogit | Pass 2 JIT (Before) | Pass 2 JIT (Phase 5) | Stock `StackVM` | Phase 5 Speedup | vs. Native Cogit |
|---|---:|---:|---:|---:|---:|---:|
| `tinyBenchmarks` (bc/s) | 2,290 M/s | 3,618 M/s | **3,828–3,864 M/s** | 902 M/s | **+6.1%** | **1.67× faster** |
| `tinyBenchmarks` (sends/s) | 212.8 M/s | 267.9 M/s | **267.3–273.0 M/s** | 49.4 M/s | parity | **1.26–1.38× faster** |
| `dict_lookup` (`Dictionary` put/get) | 15.26 ms | 21.43 ms | **11.28 ms** | 22.14 ms | **1.90×** | **1.35× faster** |
| `float_math` (Mandelbrot `SmallFloat64`) | 172.32 ms | 261.33 ms | **166.23 ms** | 422.27 ms | **1.57×** | **1.04× faster** |
| `alloc_point` (`Point x:y:` + `Array new:`) | 16.32 ms | 54.89 ms | **16.86 ms** (16.03) | 53.36 ms | **3.26×** | **~1.00–1.03×** |
| `sunit_wall` (1,632 real SUnit tests) | 1,305.8 ms | 1,434.4 ms | **1,328.2 ms** | 1,472.6 ms | **1.08×** | **1.02×** |
| `string_ops` (`Stream` / `findString:`) | 26.92 ms | 70.82 ms | **30.53 ms** (26.66) | 80.17 ms | **2.32×** | 1.13× |
| `bit_ops` (`bitXor:` / `bitAnd:` / `bitShift:`) | 18.40 ms | 105.05 ms | **20.89 ms** | 100.91 ms | **5.03×** | 1.14× |
| `block_value` (`collect:` / `inject:into:`) | 6.64 ms | 14.56 ms | **9.75 ms** (8.97) | 19.20 ms | **1.49×** | 1.47× |
| `opal_compile` (compile 678 methods) | 247.71 ms | 854.47 ms | **403.82 ms** | 845.96 ms | **2.12×** | 1.63× |

- `pic_misses` on the macro suite dropped **185.5×** (`17,603,970` -> `94,888`); median compile latency stayed **`5.65–5.99 µs/method`**.
- Verified across Pharo 13 Release & `DEBUGVM=1` (`Kernel-Tests`, `OpalCompiler-Tests`, `UnifiedFFI-Tests`, `Collections-*`, `Reflectivity-Tests`), Pharo 15 Release (`Kernel-Tests`, `OpalCompiler-Tests`), and an 11,119-check adversarial stress suite (`Release` + `DEBUGVM=1`, `0` VM assertions).

---

## Phase 6: WebAssembly Unification (`LLVM_IR_INTERP=ON` / `WASM_LLVM_IR=ON`)

Unified the WebAssembly fast interpreter directly onto the **exact same canonical Spur64 SistaV1 instruction IR** (`src/llvmir/src/bytecodes.c` -> `canonical.ll`) used by native x86-64 and AArch64 Pass 1 & Pass 2, eliminating the need to maintain a third hand-written C bytecode interpreter (`src/emscripten/fastinterp/interpret.inc`) while keeping existing `WASM_FAST_INTERP=ON/OFF` and `WASM_STOCK_INTERP=ON` builds 100% intact:

- **Single-Source-of-Truth WebAssembly Pass 1 Backend (`llvm.st` `LLVMPass1WasmCompiler` via `scripts/compile-aot-profile.sh --mode lower-pass1-wasm`, `src/llvmir/src/runtime_bridge.inc`; formerly `src/llvmir/tools/lower_pass1_wasm.py`, retired in Milestone M9d.2)**:
  - Lowers `canonical.ll` (compiled at build time directly by Emscripten's own `emcc -m64 -O2 -fno-inline-functions -emit-llvm -S`, requiring **zero external LLVM tools**) into a single-function, reducible WebAssembly `br_table` loop (`@llvmir_trampoline_run` in `interp_pass1_wasm.o`) with unified TOS=0/1 dispatch (`0..255` = State 0, `256..511` = State 1) and zero C shadow-stack frame (`0` `__stack_pointer` touches, immune to `longjmp` stack drift).
  - **Biased Frame Pointer & Native 32-bit Address Locals (`--address32` for `MEMORY64=2`)**: pins `%ip`, `%sp`, `%fpb` (`%fp - 128`), `%vm_mc`, and `%vm_limp` as native `i32` SSA locals so all StackPage frame slots (`FoxIFReceiver`..`FoxCallerSavedIP`) and short temps `0..11` fold non-negative constant offsets directly into WebAssembly `load`/`store offset=N`, and pairs cleanly with Emscripten's `--memory64-lowering`, `--low-memory-unused`, and `wasm-narrow.mjs` (`9,932` narrowed ops); also supports full 64-bit `MEMORY64=1` (`--address32` off).
  - **Compact Grouped Handlers & Shared Hot Paths**: groups slot-masked families (`push_lit_var`, `push_lit`, `send_special`, `send_lit_{0,1,2}`, short jumps, `pop_store_ivar`) while constant-specializing `push_ivar` (`0..15`), `push_temp` (`0..11`), and `pop_store_temp` (`0..7`), yielding a **9.5% smaller** interpreter function (`16,083` vs `17,765` Wasm instructions, `21` vs `23` locals) and only **`+6.6 KB` gzipped** (`pharo-web.wasm` `1,271,824 B` vs `pharo-web-stock.wasm` `1,265,076 B`).
  - **Synchronous Heartbeat & Slice Yielding**: decrements and checks `@ioHeartbeatPollCountdown < 0 || sp < *stackLimitPtr` on every method activation, `FullBlockClosure` activation, and backward jump (`_Static_assert`-checked against `PHARO_POLL_HEARTBEAT()` in `runtime_bridge.inc`), preserving exact 1 ms slice yielding and 0 ms `Stop` responsiveness across `WASM_SJLJ=wasm`, `wasm-legacy`, and `emscripten`.
  - **Streamlined C-Bridge State Sync**: Pass 1 `llvmir_write_out_state` refreshes only `specialSelectorsOop` (all other `LLVMIRHotState` fields are pinned Spur roots, static C addresses, fixed `memoryMap` masks, or C function pointers), cutting primitive-callout bridge overhead.
- **Build & CI Integration (`cmake/Emscripten.cmake`, `cmake/llvmir.cmake`, `cmake/emscripten/stage.cmake`, `GNUmakefile`, `.github/workflows/build.yml`)**:
  - Opt-in via `make wasm WASM_LLVM_IR=ON` (or `-DLLVM_IR_INTERP=ON` under Emscripten); cleanly rejects `-DLLVM_IR_JIT=ON` on Emscripten; wraps `interp_llvmir.c` through `pharo_wasm_primitive_table` (`void(void)` trampolines, `--fatal-warnings`) and preserves `pharo-web-stock` (`WASM_STOCK_INTERP=ON`) automatically.
  - CI verifies 3-target lowering from the identical `canonical.ll` (`x86_64` + `aarch64` + `wasm64`) on both `ubuntu-24.04` and `ubuntu-24.04-arm`, plus live `WASM_LLVM_IR=ON` build, `77-interpreter.sh`, and `40-bench.sh` in the `wasm` job.

### WebAssembly Head-to-Head Benchmarks (Linux x86-64, Emscripten 6.0.10, Node 24.19 / V8, `MEMORY64=2` + `WASM_TUNE=NARROW`)

#### Pharo 12 `40-bench` Suite (Node CLI)

| Metric | Stock (`critic` / `e2e`) | Hand-written `fastinterp` (`WASM_FAST_INTERP=ON`) | **Phase 6 Unified LLVM-IR (`WASM_LLVM_IR=ON`)** | LLVM-IR vs. `fastinterp` |
|---|---:|---:|---:|---:|
| `tinyBenchmarks` bytecodes/s | 167.0M | 651.8M | **702.3M** | **+7.7%** |
| `tinyBenchmarks` sends/s | 10.1M | 37.8M | **41.8M** | **+10.6%** |
| `26 benchFib` | 39 ms | 11 ms | **10 ms** | **+10.0%** |
| `20 × 100000 inject:into:` | 535 ms | 137 ms | **128 ms** | **+7.0%** |
| `300k`-deep block recursion | 225 ms | 171 ms | **168 ms** | **+1.8%** |
| `1M`-deep block recursion | 987 ms | 873 ms | **884 ms** | 0.99× |
| `eval '3+4'` wall (best of 3) | 350 ms | 259 ms | **256 ms** | **+1.2%** |

#### Pharo 13 Macrobenchmarks (3 interleaved trials, median)

| Workload | Stock (`pharo-web-stock`) | Hand-written `fastinterp` (Node) | **Phase 6 LLVM-IR Wasm (Node)** | vs. Stock | vs. `fastinterp` (Node) | vs. `fastinterp` (`pharo-web`) |
|---|---:|---:|---:|---:|---:|---:|
| `tinyBenchmarks` (bc/s) | 455.1M | 649.7M | **700.4M** | **1.54×** | **1.078×** | **1.072×** |
| `tinyBenchmarks` (sends/s) | 28.4M | 38.9M | **39.9M** | **1.40×** | **1.027×** | **1.024×** |
| `float_math` (Mandelbrot) | 119 ms | 69 ms | **57 ms** | **2.09×** | **1.211×** | **1.211×** |
| `block_value` (`collect:`/`inject:`) | 38 ms | 25 ms | **23 ms** | **1.65×** | **1.087×** | **1.087×** |
| `bit_ops` (`bitXor:`/`bitShift:`) | 45 ms | 37 ms | **35 ms** | **1.29×** | **1.057×** | **1.057×** |
| `alloc_point` (`Point x:y:`) | 9 ms | 6 ms | **6 ms** | **1.50×** | **1.000×** | **1.167×** |
| `opal_compile` (compile 3 classes) | 337 ms | 271 ms | **274 ms** | **1.23×** | 0.989× | **1.007×** |
| `string_ops` (`Stream`/`findString:`) | 52 ms | 40 ms | **42 ms** | **1.24×** | 0.952× | 0.929× |
| `dict_lookup` (`Dictionary` put/get) | 77 ms | 65 ms | **70 ms** | **1.10×** | 0.929× | 0.957× |
| **Geomean (9 workloads)** | 1.00× | — | — | **1.424×** | **1.034×** | **1.053×** |

### Phase 6 Verification Record
- **WebAssembly Test Lanes (`WASM_LLVM_IR=ON`, Release `MEMORY64=2` + `WASM_TUNE=NARROW`)**:
  - `10-types` (0 signature mismatch stubs across `pharo`, `pharo-web`, `pharo-web-stock`, `--fatal-warnings`), `20-smoke` (`27/27`), `22-old-space` (`7/7`), `25-session-id` (`8/8`), `40-bench` (`8/8`), `50-prim-audit` (`626` rows, `500` void trampolines, all table indices `>= 1024`), `58-ffi` (`3/3`, `26` UFFI checks + busy callbacks), `60-vm-harness` (`35/35` on `pharo-web` AND `35/35` on `pharo-web-stock`), `66-libgit2` (`23/23` full `WASM_WORLD=ON WASM_LIBGIT2=ON` + `gtoolkit` + `HOST_PHARO` parity), `77-interpreter` (`12/12`: `arith`, `objects`, `control`, `methods`, 1 ms slices, `pharo-web`, and native VM agreement), and `93-gtoolkit` (`3/3`: Sparta-Cairo/FreeType registry, `50/50` GToolkit smoke, `8/8` world harness).
- **Real Image SUnit Suites (`WASM_LLVM_IR=ON`)**:
  - **Pharo 13**: `1,894 / 1,894` passing (`0` failures, `0` errors) across `SmallIntegerTest`, `LargePositiveIntegerTest`, `LargeNegativeIntegerTest`, `FloatTest`, `BlockClosureTest`, `ContextTest`, `BecomeTest`, `CompiledMethodTest`, `DelayTest`, `SemaphoreTest`, `ProcessTest`, `ArrayTest`, `ByteArrayTest`, `StringTest`, `DictionaryTest`, `SetTest`, `OrderedCollectionTest`, and `ReadWriteStreamTest`.
  - **Pharo 15**: `1,743 / 1,743` passing (`0` failures, `0` errors) across the same 18 core test classes.
- **Matrix & Guard Edge Cases**:
  - *(Historical, pre-Milestone 2)* `MEMORY64=1` (`address32=OFF`, `WASM_TUNE=OFF`) and mixed memory mode (`WASM_WEB_MEMORY64=2 WASM_NODE_MEMORY64=1`, `WASM_FAST_INTERP=OFF` [retired in Milestone 2], `WASM_STOCK_INTERP=ON` — linking dedicated `--address32` `interp_pass1_wasm_a32.o` into `pharo-web` and 64-bit `interp_pass1_wasm.o` into `pharo`): `10-types`, `60-vm-harness`, and `77-interpreter` (`9/9` including 1 ms slices and `pharo-web`) passing.
  - All three Emscripten SJLJ modes (`WASM_SJLJ=wasm`, `wasm-legacy`, `emscripten`, with zero `nounwind` UB on unwinding runtime helpers): `20-smoke` (`26/26`), `60-vm-harness`, and `77-interpreter` (`9/9` including 1 ms slices and `pharo-web`) passing.
  - `Debug` (`DEBUGVM=1`, `-sASSERTIONS=2`, `-sSTACK_OVERFLOW_CHECK=2`, `checkStackDrift`) with **1 ms slices**: `arith`, `objects`, `control`, `methods` `4/4` passing with `0` stack drift and `0` VM assertions.
  - `LLVM_IR_JIT=ON` on Emscripten: cleanly refused at CMake configure time.
  - *(Historical, pre-Milestone 2)* Existing `WASM_FAST_INTERP=ON` (`build-wasm/`, retired in Milestone 2): `78-fast-interp` (`8/8`, all `405` guard mutations caught) passing unchanged; native x86-64 Pass 1 (`build/stack-llvm`) and Pass 2 JIT (`build/stack-llvm-jit`) rebuild and pass cleanly; upstream LLVM 23.1.7 cross-compiles both `x86_64` and `aarch64` `canonical.ll` -> `wasm64-unknown-emscripten` objects (`--address32` and 64-bit) cleanly.

---

## Phase 7: Pass 3 Offline Whole-Method AOT (`LLVM_IR_AOT=ON` / `WASM_LLVM_IR_AOT=ON`)

Extended the **exact same canonical Spur64 SistaV1 instruction IR** (`src/llvmir/src/bytecodes.c` -> `canonical.ll`) into a single shared build-time **Whole-Method AOT compiler (`llvm.st` `LLVMAOTProfileCompiler` driven by `scripts/compile-aot-profile.sh`; formerly `src/llvmir/tools/lower_pass3_aot.py`, retired in Milestone M9c)** targeting **both WebAssembly (`WASM_LLVM_IR_AOT=ON`) and Native `StackVM` (`LLVM_IR_AOT=ON`, x86-64 + AArch64, with or without Pass 2 JIT)** with **zero runtime LLVM dependency** and **zero W^X / RWX memory**:

- **Curated Cross-Image Hot Method Profile (`llvm.st` `LLVMAOTProfileExporter` / `scripts/check-aot-profile-drift.sh`, `src/llvmir/profiles/aot_core_profile.json`)**:
  - **145 unique pure-Smalltalk SistaV1 methods** extracted and deduplicated across Pharo 12, Pharo 13, Pharo 15, and Glamorous Toolkit (`Pharo 13.1`), covering core benchmarks & arithmetic (`Integer>>benchmark`, `benchFib`, `gcd:`, `Magnitude>>min:/max:`, `Number`), geometry (`Point`, `Rectangle`, `Margin`), collections/hashing/streams (`SequenceableCollection`, `Dictionary`, `Set`, `HashedCollection`, `OrderedCollection`, `String`, `Streams`), and GToolkit/Bloc layout & rendering (`BlBounds`, `BlMatrix2D`, `BlInsets`, `BlMeasurementSpec`, `BlChildrenArray`, `BlElement`, `PharoGToolkitParagraph`).
  - Structurally identical methods across classes and Pharo versions (e.g., `Point class>>x:y:` / `Rectangle class>>origin:corner:`, `Point>>setX:setY:` / `Association>>key:value:`) deduplicate automatically to a single compiled AOT function.
- **Whole-Method SSA Lowering (`llvm.st` `LLVMAOTProfileCompiler`, `scripts/compile-aot-profile.sh`)**:
  - Adopts `canonical.ll`'s exact target `datalayout` and `triple`, lowers each method's SistaV1 bytecodes into a single whole-method LLVM IR function (`ptr %vm`), promotes expression stack slots and local temps to SSA allocas (`mem2reg` into native CPU registers / Wasm SSA locals), folds compare+jump pairs into direct conditional branches, and short-circuits NewSpace write barriers.
  - Emits module-internal `@orc_send_probe` (probing `methodCache` in registers with inline `256..519` quick primitives `^ivarN`/`^self`/`^true`/`^false`/`^nil`/`^-1..2`, inline hot primitives `primitiveMakePoint`/`primitiveSize`/`primitiveNew`/`primitiveNewWithArg`/`primitiveIdentityHash`/`primitiveClass`/`primitiveIdentical`, C primitive dispatch via `@llvmir_rt_aot_prim`, and direct AOT-to-AOT calls, falling back to `@llvmir_rt_aot_send_miss`), `g_aot_epoch`-guarded `@llvmir_aot_arith_mixed` and `@llvmir_aot_float_box`, shared closure/leaf helpers `@llvmir_aot_exec_closure`, `@llvmir_aot_scan_leaf`, and `@llvmir_aot_eval_leaf`, Reflectivity-safe fast loops for the 5 hot iteration idioms (`to:do:`, `do:`, `inject:into:`, `associationsDo:`, and `keysAndValuesDo:`), and `atCache` population (`llvmir_aot_populate_at_cache`, strictly gated on `#at:`/`#at:put:` special selector match, zero GC movement across the call, mutability on `at:put:`, and `fmt == 2` `Array` or byte formats `16..23`, never `fmt == 4` `WeakArray` subclasses).
  - Supports **back-edge & slice-resume OSR re-entry** (`((start_pc + 1) << 8) | depth` packed into the 5th argument, supporting loop headers and PC 0, wired into `llvmir_rt_events` and `interpret()`, gated via `LLVMIRAotEntry.flags & 1` so non-loop methods skip OSR probes), including **married frames and base frames** created by preemptive `Delay`/process switches: `vm_return_method` checks `(hasContext == 0 && *(void **)fp != NULL)` before doing a fast direct return (statically elided on non-OSR/no-safepoint returns like `benchFib`'s base case) and otherwise delegates cleanly to `llvmir_rt_return` (`commonReturn`). Dedicated `llvmir_rt_aot_events` avoids redundant OSR FNV-1a hashing on in-AOT heartbeat polls, and `--target wasm64` omits all `nounwind` attributes for strict Emscripten SJLJ (`wasm`/`wasm-legacy`/`emscripten`) compliance.
- **Live-Image Safety & Pass 1 / Pass 2 Interop (`spur64_types.h`, `runtime_bridge.inc`, `jit_pass2.inc`, `LLVMInterpPreparer`, `LLVMPass1NativeCompiler`, `LLVMPass1WasmCompiler`, `emscriptenMain.c`)**:
  - **Zero embedded raw GC oops**; every candidate `CompiledMethod` is verified lazily via an O(1) 1024-slot open-addressed 64-bit FNV-1a table (`header_oop`, `bc_len`, and exact byte-for-byte `memcmp` against the embedded bytecode array). Edited, recompiled, `become:`-swapped, `at:put:`-mutated, or Reflectivity-instrumented methods fail the exact match and fall back transparently to Pass 1/Pass 2.
  - **Exact `StackPage` frames & `0x7` bailout sentinel**: materializes real `StackInterpreter` frames (`FoxCallerSavedIP`..`FoxIFReceiver`) at every send/safepoint, reloads GC-movable oops (`method`, `ip`, `rcvr`, `temps`) across safepoints (comparing relative IP offset against `GIV(method)` across GC compaction), and unwinds cleanly on `thisContext`, NLR, divorce, debugger `Context>>step`, or `AOT_MAX_DEPTH = 64` via the impossible Spur64 tag-7 (`0x7`) sentinel.
  - **Unified invalidation & hybrid tiering**: `g_aot_epoch` bumps on explicit cache flushes (`primitiveFlushCache*`, `primitiveUnloadModule`), `postBecomeAction`, `primitiveAtPut`/`primitiveObjectAtPut`/`primitiveStringAtPut` (including an unconditional 1 ns bump in hybrid JIT+AOT mode so active AOT frames surviving `fullGC` Bloom clears still bail), `readImageNamed`, and snapshot voiding — while GC-only `flushMethodCache` sites (`fullGC` / `forgetFreedClassIndices`) zero `methodCache`/`atCache` and flush Pass 2 JIT code without bumping `g_aot_epoch`. `LLVMIR_AOT_STATS=1` prints breakdown counters on both Native (`atexit`) and WebAssembly Node (`emscriptenRegisterExitHook`). In hybrid native builds (`LLVM_IR_JIT=ON -DLLVM_IR_AOT=ON`), Pass 3 AOT encodes its index in `methodCache[+52]` as `0x80000000 | aidx` (`< -1`), executes cold calls immediately from call #1, and lets hot Pass 2 JIT callers promote PIC callees / OSR loops into Pass 2 JIT's hardware RSB + monomorphic inline PICs (retaining Pass 3 AOT for methods Pass 2 declines).
- **Build & CI Wiring (`CMakeLists.txt`, `cmake/llvmir.cmake`, `cmake/Emscripten.cmake`, `GNUmakefile`, `.github/workflows/build.yml`)**:
  - Native: `-DLLVM_IR_INTERP=ON -DLLVM_IR_AOT=ON` (with `-DLLVM_IR_JIT=OFF` or `ON`; custom profile via `-DLLVM_IR_AOT_PROFILE=...`).
  - WebAssembly: **enabled by default** (`WASM_LLVM_IR ?= ON`, `WASM_LLVM_IR_AOT ?= $(WASM_LLVM_IR)` in `GNUmakefile` and `LLVM_IR_INTERP=ON` / `LLVM_IR_AOT=ON` in `cmake/Emscripten.cache.cmake`; pass `WASM_LLVM_IR=OFF` or `-DLLVM_IR_INTERP=OFF` for stock `interp.c`, or `WASM_LLVM_IR_AOT=OFF` for Pass 1 alone). Supports both `--address32` `MEMORY64=2` and full 64-bit `MEMORY64=1`, plus mixed mode; leaves `pharo-web-stock.wasm` untouched.
  - Cross-ISA build verified across all 8 target configurations from the single `canonical.ll` (`x86_64` Linux/Darwin, `aarch64` Linux/Darwin, `wasm64` m64/`--address32`).

### WebAssembly Binary Size Impact (`pharo-web.wasm`, 145 AOT Methods, `MEMORY64=2` + `WASM_TUNE=NARROW`)

| Build | Raw `.wasm` | Gzipped `.wasm` | Delta vs. Pass 1 (`WASM_LLVM_IR=ON`) |
|---|---:|---:|---:|
| `pharo-web-stock.wasm` (untouched stock interp) | 5,740,789 B | 2,014,205 B | — |
| `build-wasm-llvmir/web/pharo-web.wasm` (Pass 1) | 5,767,911 B | 2,022,329 B | baseline |
| **`build-wasm-llvmir-aot/web/pharo-web.wasm` (Pass 1 + Pass 3 AOT)** | **6,027,995 B** | **2,081,046 B** | **+260.1 KB raw / +57.3 KB gzipped (+2.90%, well under 100 KB budget)** |

### Head-to-Head Benchmarks (Linux x86-64, LLVM 23.1.7, Emscripten 6.0.10, Node 24.19 / V8)

#### WebAssembly (`MEMORY64=2` + `WASM_TUNE=NARROW`, Node CLI)

| Workload | Hand-written `fastinterp` (`build-wasm`) | Pass 1 LLVM-IR (`build-wasm-llvmir`) | **Pass 3 AOT (`build-wasm-llvmir-aot`)** | vs. Pass 1 | vs. `fastinterp` |
|---|---:|---:|---:|---:|---:|
| Pharo 13 `0 tinyBenchmarks` (bc/s, 20 ms / 5000 ms slice) | 651.0M | 703.8M | **1,877.2M** (1,866.9M @ 5s) | **2.67×** | **2.88×** |
| Pharo 13 `0 tinyBenchmarks` (sends/s, 20 ms / 5000 ms slice) | 38.7M | 40.0M | **66.4M** (66.5M @ 5s) | **1.66×** | **1.72×** |
| Pharo 13 `500 benchmark` (sieve) | 389 ms | 359 ms | **143 ms** (steady 134 ms) | **2.51–2.68×** | **2.72–2.90×** |
| Pharo 13 `2048 benchmark` (20 ms / 5000 ms slice) | — | — | **568 ms** / **574 ms** | — | — |
| Pharo 13 `30 benchFib` | 70 ms | 67 ms | **43 ms** | **1.56×** | **1.63×** |
| Pharo 13 `indexOf:startingAt:ifAbsent:` (10M scans) | 286 ms | 248 ms | **48 ms** | **5.17×** | **5.96×** |
| Pharo 13 `SmallInteger>>gcd:` (200K calls) | 57 ms | 50 ms | **28 ms** | **1.79×** | **2.04×** |
| GToolkit `BlBounds` geometry (200K ops) | 74 ms | 75 ms | **49 ms** | **1.53×** | **1.51×** |
| GToolkit `BlMatrix2D>>transformBounds:` (100K) | 120 ms | 121 ms | **115 ms** | **1.05×** | **1.04×** |
| Pharo 12 `40-bench` `tinyBenchmarks` (bc/s) | 646.0M | 702.3M | **1,846.7M** *(1.96× faster than 941.0M native stock)* | **2.63×** | **2.86×** |
| Pharo 12 `40-bench` `26 benchFib` | 10 ms | 10 ms | **9 ms** | **1.11×** | **1.11×** |

#### Native `StackVM` (Linux x86-64, Release, Pharo 13 & GToolkit)

| Workload | Stock `StackVM` | Pass 1 LLVM-IR | **Pass 3 AOT (Zero JIT)** | Pass 2 JIT | **Pass 1+2+3 (JIT+AOT)** | Native Cogit | Pass 3 AOT vs. Pass 1 | Pass 3 AOT vs. Cogit |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `500 benchmark` (sieve) | 277 ms | 198 ms | **67 ms** | 67 ms | **68 ms** | 123 ms | **2.96×** | **1.84× faster** |
| `30 benchFib` | 54 ms | 39 ms | **24 ms** | 9 ms | 27 ms | 10 ms | **1.63×** | 0.42× |
| `indexOf:startingAt:ifAbsent:` | 180 ms | 132 ms | **35 ms** | 36 ms | **35 ms** | 106 ms | **3.77×** | **3.03× faster** |
| `SmallInteger>>gcd:` | 42 ms | 32 ms | **22 ms** | 25 ms | **22 ms** | 31 ms | **1.45×** | **1.41× faster** |
| `0 tinyBenchmarks` (bc/s) | 889M | 1,287M | **3,644.1M** (3,621–3,670M) | 3,828M | **3,842.4M** | 2,190M | **2.83×** | **1.66× faster** |
| GToolkit `BlBounds` geometry | 47 ms | 35 ms | **27 ms** | 16 ms | **12 ms** | — | **1.30×** | — |
| GToolkit `BlMatrix2D>>transformBounds:` | 77 ms | 77 ms | **79 ms** | 80 ms | **91 ms** | — | 0.97× | — |
| GToolkit `BlElement forceLayout` | 186 ms | 153 ms | **146 ms** | 104 ms | 115 ms | — | **1.05×** | — |

*(Note: Pure-AOT macrobenchmarks that call non-AOT C primitives on every iteration — such as `Point>>+` calling `Number>>@` (`primitiveMakePoint`) or `Rectangle>>expandBy:` creating `Margin` instances — remain within ~0.95–1.00× of Pass 1.)*

### Phase 7 Verification Record
- **Native SUnit Suites (`0` failures, `0` errors, `0` `DEBUGVM=1` assertions, `0` `libLLVM` links)**:
  - **Pharo 13 Release (Pass 1 + Pass 3 AOT)**: `7,500 / 7,500` passing across `Kernel-Tests` (981), `OpalCompiler-Tests` (1,609), `UnifiedFFI-Tests` (202), `Reflectivity-Tests` (322), `Collections-Sequenceable-Tests` (1,762), `Collections-Unordered-Tests` (1,781), and `Collections-Strings-Tests` (843).
  - **Pharo 13 `DEBUGVM=1` (Pass 1 + Pass 3 AOT)**: `1,505 / 1,505` passing across `Kernel-Tests` (981), `Reflectivity-Tests` (322), and `UnifiedFFI-Tests` (202).
  - **Pharo 13 Release (Pass 1 + Pass 2 JIT + Pass 3 AOT)**: `3,267 / 3,267` passing across `Kernel-Tests` (981), `Collections-Sequenceable-Tests` (1,762), `Reflectivity-Tests` (322), and `UnifiedFFI-Tests` (202); **`DEBUGVM=1` (Pass 1 + Pass 2 JIT + Pass 3 AOT)**: `1,496 / 1,496` passing across `Kernel-Tests`, `Reflectivity-Tests`, and `UnifiedFFI-Tests` (`0` assertions).
  - **Pharo 15 Release (Pass 1 + Pass 3 AOT)**: `906 / 906` passing on `Kernel-Tests`.
- **WebAssembly Official Test Lanes (`build-wasm-llvmir-aot`, `WASM_LLVM_IR=ON WASM_LLVM_IR_AOT=ON`)**:
  - `05-build-rules.sh`: all checks passed; `20-smoke.sh`: `26/26` passed (`2` skipped: S14b/S22); `50-prim-audit.sh`: passed (`699` rows, `569` void trampolines, `0` fpcast-emu wrappers, all table indices `>= 1024`); `40-bench.sh`: `8/8` passed (`1,846.7M bc/s`, `44.1M sends/s`, `26 benchFib = 9 ms`); `58-ffi.sh`: `3/3` passed; `60-vm-harness.sh`: `35/35` × 3 engines (`pharo-web` default, Liftoff, `pharo-web-stock`) passed; `30-engines.sh`: `8/8` passed; `77-interpreter.sh`: `12/12` passed (`arith`, `objects`, `control`, `methods`, `1 ms` slices, `pharo-web`, and native AOT agreement).
  - **WebAssembly Mixed `MEMORY64=1/2` & Debug `WASM_SJLJ=emscripten`**: Verified live `WASM_WEB_MEMORY64=2 WASM_NODE_MEMORY64=1` (pure 64-bit node + `--address32` web) and `WASM_DEBUG=1 WASM_SJLJ=emscripten` (`-sASSERTIONS=2 -sSTACK_OVERFLOW_CHECK=2` + `1 ms` slices), both passing `77-interpreter.sh` `12/12` with zero stack drift or assertions.
  - **GToolkit / Bloc / Sparta-Cairo (`packaging/gtoolkit/smoke.st`)**: `50/50` unit checks passed (`19` classes, `0` failed, `0` errors), rendering `BlElement`, `BrButton`, `BrEditor`, `GtPharoSnippetCoder`, `GtInspector`, `GtWorldElement`, and `PharoGToolkitMorphicForm`.
- **Live-Image Adversarial Safety Suite** (all passing across `Native-AOT`, `Native-AOT-DEBUGVM`, `Native-JIT-AOT`, `Native-JIT-AOT-DEBUGVM`, and `Wasm-AOT`):
  - Baseline AOT execution, preemptive `Delay`-triggered married/base-frame OSR + `fullGC` + `ensure:` return across `benchmark` and `benchFib`, live recompilation & restoration of `Point>>+`, Reflectivity `MetaLink` install/fire/uninstall on `Point>>+` & `Magnitude>>max:`, two-way `become:` swapping `Point>>+`/`-` and active `CompiledMethod` copies, in-place `CompiledMethod>>at:put:` and `objectAt:put:` mutation immediately after `fullGC`, Debugger `Context>>runSimulated:` / `Context>>step` over AOT `Integer>>benchFib`, `WeakValueDictionary` (`fmt == 4`) & non-`#at:` `<primitive: 60>` `atCache` poisoning guards (custom `Array` subclass & `ByteString`), GC-relocated active NewSpace `CompiledMethod`, `beReadOnlyObject` immutability, OldSpace->NewSpace write barriers, nested `qsort` FFI callback re-entering `interpret()` while AOT active, 300–400-deep recursion crossing `AOT_MAX_DEPTH = 64` + `StackPage` overflow, and non-local return through AOT `SequenceableCollection>>do:`.
- **Cross-ISA & Zero-Regression Checks**:
  - All 8 Pass 3 AOT compilation targets (`x86_64`/`aarch64` × `linux`/`darwin`, `wasm64` 64-bit/`--address32`) build cleanly from the single `canonical.ll`.
  - Existing `LLVM_IR_AOT=OFF` builds (`build/stack-llvm`, `build/stack-llvm-jit`, `build-wasm-llvmir`) rebuilt and verified with zero regressions.

---

## Phase 8: Pass 3 AOT Expansion (`#@` + Block-Loop Inlining), Hybrid Recursive Tier-Up & Pass 2 JIT Refinements

Phase 8 closes the remaining performance gaps in Pass 3 AOT (both Native and WebAssembly), Hybrid Native `JIT+AOT`, and Pass 2 JIT while keeping the gzipped `pharo-web.wasm` delta strictly under the `<100 KB` (`102,400 B`) budget and preserving full dual-ISA (`x86_64` + `aarch64`) and live-image safety:

### What Was Implemented
1. **Canonical `Point` Bytecodes & In-AOT Hot Primitives (`spur64_types.h`, `vm_intrinsics.h`, `bytecodes.c`, `LLVMPass1WasmCompiler`, `llvm.st` `LLVMAOTProfileCompiler`)**:
   - Added canonical `bc_send_make_point` (`op 107`, Eden bump-alloc via `vm_point_header()`), `bc_send_point_x` (`op 126`), and `bc_send_point_y` (`op 127`) shared across Pass 1 (Native + Wasm), Pass 2 JIT, and Pass 3 AOT.
   - Inlined `primitiveMakePoint` (18), `primitiveSize` (62), `primitiveNewWithArg` (71, `Array`/`ByteString`/`ByteArray`), `primitiveIdentityHash` (75), and `primitiveFullClosureValue`/`NoContextSwitch` (207/209) directly in `@orc_send_probe`, plus pointer-receiver dispatch in `@llvmir_aot_arith_mixed` (keeping `Point + Point`, `Point - Point`, `Rectangle =` inside AOT).
   - Expanded `src/llvmir/profiles/aot_core_profile.json` from 145 to **161 curated AOT methods** (`Number>>to:do:`, `Point>>corner:/isPoint/asMargin`, `Rectangle>>left/right/top/bottom`, `Margin`, `Dictionary>>valuesDo:/do:`, `Set>>do:`, `Collection>>inject:into:`, `SequenceableCollection>>withIndexDo:`, `BlMeasurementSpec>>=`, `BlElement>>styles/userData`).
2. **Reflectivity-Safe Block-Loop Inlining in Pass 3 AOT (`llvm.st` `LLVMAOTProfileCompiler`, `runtime_bridge.inc`)**:
   - Added shared hoisted leaf-block verifier `@llvmir_aot_scan_leaf(closure, nargs, pure_only)` and zero-frame evaluator `@llvmir_aot_eval_leaf`, plus compact small-block runner `@llvmir_aot_exec_closure` (capped at `<= 28` bytecode bytes so large non-leaf Opal/Bloc blocks hand straight off to Pass 1 without double-work).
   - Added Reflectivity-safe fast loops for the 5 hot collection/iteration idioms (`to:do:`, `do:`, `inject:into:`, `associationsDo:`, and `keysAndValuesDo:`):
     - `Number>>#to:do:` (with hoisted Pattern 2 register-accumulator for `[:i | s := s + i]`, plus general `@llvmir_aot_eval_leaf` loop; stays in fast loop across routine heartbeats via `@llvmir_rt_aot_events`, yields cleanly to `pc_2_entry`/`pc_11_entry` on decline or SmallInt overflow).
     - `SequenceableCollection>>#do:` (transactional 1-arg SmallInteger accumulator and pure element-read fast loop with `256`-iteration heartbeat + reload via `@llvmir_rt_aot_events`, married/base-frame return guard, and clean yield to `pc_6_entry` or entry fallback to `pc_0_entry`).
     - `Collection>>#inject:into:` (100% transactional pure-leaf loop + hoisted Pattern 1 `[:acc :x | acc + x]` register loop; verifies exact inner `CompiledBlock` + `#value:value:`; zero heap writes so any overflow/Float/decline rolls back cleanly to `pc_0_entry`).
     - `Dictionary>>#associationsDo:` & `Dictionary>>#keysAndValuesDo:` (100% transactional direct-`array` scan + hoisted Pattern 2 register-accumulator for `[:k :v | s := s + v/k]`; verifies exact `Dictionary` class via `aotFastFlags >> 10`, `Association` class via `assocClassIdx`, outer `#associationsDo:` literal, and exact inner `CompiledBlock` + `#key`/`#value:value:`, rejecting `MethodDictionary`, `WeakValueDictionary`, `AnnouncementSet`, and custom `Association` subclasses cleanly).
   - Added eager per-epoch fixed-class verification (`llvmir_aot_refresh_fast_flags` with `O(1)` 3-slot `methodCache` re-check), null-Oop guards on read-only `MethodDictionary` lookups, and a GC-generation-checked NewSpace Bloom filter in `llvmir_aot_flush_method` / `primitiveObjectAtPut` so Opal compilation never triggers redundant `methodCache` scans.
3. **Hybrid Native `JIT+AOT` Recursive Tier-Up & Pass 2 JIT Improvements (`runtime_bridge.inc`, `LLVMPass1NativeCompiler`, `LLVMPass2StencilCompiler`, `jit_pass2.inc`, `LLVMElf64StencilExtractor`)**:
   - Hybrid `LLVM_IR_JIT=ON -DLLVM_IR_AOT=ON` now checks `llvmir_jit_lookup_code` first on cache fill and encodes a **32-call tier-up countdown** in `methodCache[+52]` (`0x80000000 | (32 << 12) | aidx`), calling `llvmir_rt_aot_tierup_jit` so hot recursive AOT callees (`30 benchFib`) seamlessly promote into Pass 2 JIT's hardware-RSB monomorphic PICs (`36 ms -> 9 ms`).
   - Pass 2 JIT added `extA` (`op 224`) + marker primitives `198`/`199` (`ensure:`/`on:do:`, cutting `opal_compile` declined methods to `3`), `send_ne` + Reflectivity-safe `Character>>~=`, remote-temp FP stencils, canonical `Point` stencils (`107`/`126`/`127`), hardware-RSB `mega_send_1` routing for pointer-receiver cold arithmetic (`Point>>+`/`-`/`*`), direct hardware-RSB PIC leaf stubs (`prim 18, 551, 165, 166, 83`, `block_0_nocs` `209`), RSB-preserving `prim_fallback` (mode 4) & `pic_miss` (mode 5) asm wrappers on both x86-64 and AArch64 (Linux ELF + Darwin Mach-O local labels), and enlarged `retMap` (`2^17` entries = 2 MB).

### WebAssembly Binary Size Impact (`pharo-web.wasm`, 161 AOT Methods, `MEMORY64=2` + `WASM_TUNE=NARROW`)

| Build | Raw `.wasm` | Gzipped (level 6) | Gzipped (level 9) | Delta vs. Pass 1 (`budget = 102,400 B`) |
|---|---:|---:|---:|---:|
| `build-wasm-llvmir/web/pharo-web.wasm` (Pass 1) | 5,772,189 B | 2,021,489 B | 2,012,564 B | baseline |
| **`build-wasm-llvmir-aot/web/pharo-web.wasm` (Pass 1 + Pass 3 AOT)** | **6,095,470 B** | **2,094,559 B** | **2,087,839 B** | **+73,070 B (+71.36 KiB) gz-6 / +75,275 B (+73.51 KiB) gz-9 (~29 KB under budget)** |

### Head-to-Head Benchmarks (Phase 8, Pharo 13 & GToolkit, Linux x86-64, LLVM 23.1.7, Node 24)

| Workload | Native Cogit | Native Pass 1 | **Native Pass 3 AOT** | **Native Pass 2 JIT** | **Native Hybrid JIT+AOT** | Wasm Pass 1 | **Wasm Pass 3 AOT** | Wasm AOT vs. Pass 1 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `0 tinyBenchmarks` (bc/s) | 2,369M | 1,252M | **3,690M** | **3,821M** | **3,853M** | 651M | **1,862M** | **2.86×** |
| `0 tinyBenchmarks` (sends/s) | 199.3M | 69.7M | 76.1M | **267.7M** | **267.9M** | 37.1M | **66.8M** | **1.80×** |
| `30 benchFib` | 12 ms | 38 ms | 35 ms | **10 ms** | **9 ms** *(down from 36 ms)* | 69 ms | **41 ms** | **1.68×** |
| `Point` (`500k p + (1@1)`) | 16 ms | 24 ms | 25 ms | **14 ms** *(down from 51 ms)* | **11 ms** | 59 ms | **46 ms** | **1.28×** |
| `Rectangle` (`200k translateBy:+insetBy:`) | 50 ms | 118 ms | 107 ms | **64 ms** *(down from 126 ms)* | **63 ms** | 226 ms | **191 ms** | **1.18×** |
| `Dictionary keysAndValuesDo:` (`200×1000`) | 7 ms | 17 ms | **<1 ms** | 8 ms | **7 ms** | 29 ms | **3 ms** | **9.67×** |
| `block_value` (`100×2000 collect:+inject:into:`) | 6 ms | 12 ms | **3 ms** | **5 ms** *(beats Cogit)* | **5 ms** | 22 ms | **9 ms** | **2.44×** |
| `Number>>to:do:` (`1M` block arg) | 6 ms | 20 ms | **<1 ms** | 8–14 ms | **<1 ms** | 39 ms | **5 ms** | **7.80×** |
| `opal_compile` (`1,478` methods, 6 classes) | 312 ms | 944 ms | **911 ms** | **599 ms** | **626 ms** | 1,220 ms | 1,241 ms | 0.98× |
| GToolkit `BlElement forceLayout` (`40×240` els) | 45 ms | 104 ms | 112 ms | **83 ms** | **83 ms** | 162 ms | 182 ms | 0.89× |

*(Honest remaining gaps: `opal_compile` on Pass 2 JIT at `599 ms` vs. Cogit `312 ms` (`1.92×`, dominated by uniform ~1.8× larger copy-and-patch code footprint `3.7 MB` across 2,588 methods + `16,148` `terminateTo:` married-frame unwinds), and pure-AOT `BlElement forceLayout` at `182 ms` vs. `162 ms` Wasm Pass 1 due to frequent transitions between AOT helpers and non-AOT Bloc layout methods.)*

### Phase 8 Verification Record
- **Real Pharo 13 SUnit Suites (`6,441 / 6,441` passing across 7 packages: `Kernel-Tests`, `OpalCompiler-Tests`, `UnifiedFFI-Tests`, `Collections-Sequenceable-Tests`, `Collections-Unordered-Tests`, `Collections-Strings-Tests`, `Reflectivity-Tests`)**:
  - `stack-llvm-jit` (Release): `6,441 / 6,441` (`0` fail, `0` err)
  - `stack-llvm-jit-debug` (`DEBUGVM=1`): `6,441 / 6,441` (`0` fail, `0` err, `0` VM assertions)
  - `stack-llvm-aot` (Release): `6,441 / 6,441` (`0` fail, `0` err)
  - `stack-llvm-aot-debug` (`DEBUGVM=1`): `6,441 / 6,441` (`0` fail, `0` err, `0` VM assertions)
  - `stack-llvm-jit-aot` (Hybrid Release): `6,441 / 6,441` (`0` fail, `0` err)
  - `stack-llvm-jit-aot-debug` (Hybrid `DEBUGVM=1`): `6,441 / 6,441` (`0` fail, `0` err, `0` VM assertions)
- **Pharo 15 SUnit (`Kernel-Tests` + `OpalCompiler-Tests`)**: `1,475 / 1,475` on `stack-llvm-jit` and `stack-llvm-aot`; `OCTargetCompilerTest` suite `4/4` on Hybrid (matches Cogit on order-dependent `testModifiedReturnFromClass`).
- **4-Image Smoke (`Pharo 12`, `Pharo 13`, `Pharo 15`, `GToolkit`)**: all 4 boot and evaluate cleanly on Pass 3 AOT.
- **Audit Hardening Fixes Verified Across All 9 VMs (`stack-llvm`, `stack-llvm-aot`, `stack-llvm-aot-debug`, `stack-llvm-jit`, `stack-llvm-jit-debug`, `stack-llvm-jit-aot`, `stack-llvm-jit-aot-debug`, `build-wasm-llvmir-aot`, Cogit)**:
  - Atomic remote-temp store verification in `@llvmir_aot_scan_leaf` (`252`/`253` allowed only when immediately followed by `93`/`94`, rejecting `(253, 94)`) and transactional `pure_only=1` leaf checks (preventing double side-effect execution on mid-block decline).
  - `Context` (`classIdx == 36`) guards in `@llvmir_aot_exec_closure` (`op_st_ivar_u8`), `@orc_send_probe` quick ivars `264..266`, `llvmir_jit_prim_perform_0`, and `llvmir_rt_jit_pic_miss`, plus `extA` `op 226` `idx > 2` guard.
  - Explicit `bcs + 9 <= cb_len` bounds checks before Pattern 2 byte reads (`eval_leaf`, `to:do:`, `keysAndValuesDo:`), 0-iteration guard on `to:do:` Pattern 2, `numInstVars == 2` check in `llvmir_compute_point_header`, SistaV1/length bounds check on marker primitives `198/199`, and `llvmir_aot_is_seen_or_old` in Hybrid `primitiveObjectAtPut`.
- **Official WebAssembly Test Lanes (`build-wasm-llvmir-aot`, `HOST_PHARO=stack-llvm-aot`)**:
  - `10-types`: passed (`0` errors in `check-types.sh` with `emcc -m64`, `--fatal-warnings` verified, `0` signature mismatch stubs); `20-smoke`: `27/27` passed (`1` skipped: S22); `40-bench`: `8/8` passed (`1,841.7M bc/s`, `43.2M sends/s`, `26 benchFib = 9 ms`, `20×100k inject:into: = 162 ms`); `50-prim-audit`: passed (`699` rows, `0` `fpcast-emu`); `58-ffi`: `3/3` passed (`26/26` UFFI + busy callbacks); `60-vm-harness`: `35/35` passed; `77-interpreter`: `12/12` passed (`1 ms` slices, `pharo-web`, and native AOT agreement).
- **Full Cross-ISA Verification (`x86_64` + `aarch64` × `linux`/`darwin` + `wasm64`)**:
  - Pass 1 (`16/16` arch × OS × mode combinations), Pass 2 stencils (`515` stencils on both `x86_64` `39,375 B` and `aarch64` `40,812 B` with `0` RSB/`x18`/`x29` violations), and Pass 3 AOT (`x86_64-linux`, `aarch64-linux`, `aarch64-darwin` standalone + `--with-jit`, and `wasm64` pure64 + `--address32`) all lower, `opt -O3`, and emit object files cleanly from the single `canonical.ll`.

---

## Stages 1–3: Verification Hardening, Pharo 13–15 Parity, Superinstructions, Opt-In PGO & Single-Source SIMD Primitives

Following Phase 8, three stabilization and performance stages brought the unified LLVM-IR pipeline to pre-push readiness across **Pharo 13**, **Pharo 14**, and **Pharo 15 (`b117`)**:

### Architecture Summary (Stages 1–3)
1. **Stage 1 — Build-Time IR/Stencil Verification & Cross-Tier Differential Fuzzing**:
   - **`src/llvmir/tools/verify_ir.py`**: runs automatically during every Native and WebAssembly CMake build (writing `verify_*.stamp` gates before linking) and supports `--self-test` (`53/53` positive/negative invariant tests) plus `--mutate-real` (in-memory mutation testing confirming every check fires on real built Pass 1, Pass 2 stencils, Pass 3 AOT, and SIMD primitive artifacts). Enforces datalayout consistency against `canonical.ll`, zero forbidden runtime LLVM/C-stack/RSB/`x18`/`x29` violations, stencil hole coverage against `jit_pass2.inc`, zero `nounwind` on unwinding Wasm SJLJ helpers, and vector instruction presence in compiled SIMD objects (under `--no-simd`, verifies all 17 kernel exports and leaf/SJLJ purity without requiring vector instructions, while the CI stamp check enforces `vec_i8=0, vec_f32=0, vec_f64=0, vec_i32=0`).
   - **`src/llvmir/tools/diff_fuzz.py`**: deterministic SistaV1 cross-tier differential fuzzer combining **61 targeted high-bug-yield cases** (immutability, `ByteString` wide upgrade, subclass AOT overrides, GC/`becomeForward:` inside loops, 61-bit `SmallInteger` overflow, `SmallFloat64`/`NaN`/`-0.0`, `thisContext` marriage/divorce, NLR/`ensure:`/`resume:`/`retry`, megamorphic PICs, `extA`/`extB`, live recompilation, Stage 2 `CleanBlockClosure`/superinstructions, and Stage 3 SIMD edge cases) with a seeded random AST generator and automatic delta-debugging shrinking. Supports explicit `--vm NAME=PATH[:ref,wasm,jit,aot,debug]` and `--ref` flags for CI invocation across arbitrary build directories.
2. **Stage 2 — Pharo 13/14/15 `CleanBlockClosure`, Superinstructions & Opt-In PGO**:
   - Added Reflectivity-safe `CleanBlockClosure` fast activation (`llvmir_clean_closure_invalidate` hooked on cache flushes and `postBecomeAction`) so Pharo 13/14/15 constant blocks execute without falling back to generic dispatch.
   - Expanded Pass 2 & Pass 3 superinstructions (`isNil`/`dup+isNil` with forwarding guards, 5-op transactional `Collection>>#inject:into:` fast loops, `Point>>+`/`-` fast paths, and fused ivar/temp returns).
   - Added opt-in build-time PGO (`-DLLVM_IR_PGO_GEN=ON` / `-DLLVM_IR_PGO_USE=<profdata>`) for native LLVM-IR builds while keeping default non-PGO builds zero-setup.
3. **Stage 3 — Single-Source Auto-Vectorized SIMD Primitives (`src/llvmir/src/simd_prims.c`, `runtime_bridge.inc`, `LLVMInterpPreparer`)**:
   - Authored **17 pure leaf primitive kernels** once in portable C (`vector_size(16)` + strict `-ffp-contract=off -fno-fast-math`, zero VM headers/globals/allocations/PLT calls, zero over-reads past `[ptr, ptr + n)`), lowering from a single source to **x86-64 SSE2**, **AArch64 NEON**, and **WebAssembly SIMD128** (`WASM_SIMD128=ON` by default).
   - Accelerates `ByteString`/`ByteArray` collated comparison & equality (`prim 158`/`156` + `MiscPrimitivePlugin`), `indexOfAscii:`, `findFirstInString:inSet:`, `findSubstring:`, forward `replaceFrom:to:with:startingAt:` (`prim 105`), and `Float32Array` array/scalar arithmetic, zero-scan, IEEE-754 equality, and hashing (`FloatArrayPlugin`).
   - Under `WASM_SJLJ=wasm-legacy` (older Safari / non-SIMD engine compatibility), `cmake/Emscripten.cmake` automatically disables `-msimd128` (`verify_ir.py --mode simd-prims --target wasm64 --no-simd` reports `vec_i8=0, vec_f32=0, vec_f64=0, vec_i32=0`, enforced by the CI stamp `grep`).
   - Native disassembly confirms `llvmir_simd_f32_add_array` emits the exact same 2×-unrolled SSE2 `movups`/`addps` loop as Cogit's `FloatArrayPlugin` (`55 ms` vs. Cogit `60 ms` at `4096` elements × `100k`), while `index_of_byte` (`7.6×` faster than Cogit) and `copy_bytes_fwd` (`7.9×` faster than Cogit) stay 100% pure leaf single-source IR without native-only libc PLT divergence.

### WebAssembly Binary Size Impact (`pharo-web.wasm`, Stage 3, `MEMORY64=2` + `WASM_TUNE=NARROW`, Slim Build)

| Build | Raw `.wasm` | Gzipped (level 6) | Delta vs. Pass 1 (`budget <= 102,400 B`) |
|---|---:|---:|---:|
| `build-wasm-llvmir/web/pharo-web.wasm` (Pass 1 + SIMD128) | 3,766,344 B | 1,284,451 B | baseline |
| **`build-wasm-llvmir-aot/web/pharo-web.wasm` (Pass 1 + Pass 3 AOT + SIMD128)** | **4,093,814 B** | **1,360,367 B** | **+75,916 B (+74.14 KiB; 25.9 KiB / 26,484 B under budget)** |
| `build-wasm-legacy/web/pharo-web.wasm` (`WASM_SJLJ=wasm-legacy`, auto no-SIMD) | 4,088,426 B | 1,358,956 B | +74,505 B (+72.76 KiB) |

### Real-Workload & SIMD Benchmarks Across Pharo 13, Pharo 14, and Pharo 15 (`b117`)

*(Sequential, uncontended runs on Linux x86-64 Xeon Gold 6238R, upstream LLVM 23.1.7, Emscripten 6.0.10, Node 24.19 / V8. Startup = median of 3 cold `eval '3 + 4'` wall runs; `Opal` = full in-memory `OpalCompiler` batch compilation of all methods in `Collections-Strings` [594 / 584 / 583 methods]; `SUnit` = wall time of `Collections-Strings-Tests` + `Collections-Sequenceable-Tests` [2,605 / 2,574 / 2,576 tests]; `sieve` = `500 benchmark`; `inject` = `20×100k` `SmallInteger` sum; `str_ci` = `20k×4 KB` case-insensitive compare; `ba_rep` = `50k×4 KB` `replaceFrom:`; `f32_eq` = `50k×4K` `Float32Array>>=`.)*

#### Pharo 13 (`stock-p13`)

| VM Tier | Startup (ms) | Opal 594m (ms) | SUnit 2,605t (ms) | `tinyBenchmarks` (M bc/s / M sends/s) | `sieve` (ms) | `inject` (ms) | `str_ci` (ms) | `ba_rep` (ms) | `f32_eq` (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Native Cogit (Ref) | 117.7 | 174 | 840 | 2,211.7 / 241.4 | 114 | 34 | 67 | 73 | 113 |
| Native `stack-stock` | 135.5 | 595 | 1,299 | 857.6 / 49.5 | 301 | 95 | 67 | 65 | 114 |
| Native Pass 1 | 141.2 | 519 | 1,271 | 1,138.4 / 63.5 | 207 | 71 | **3** | **9** | **26** |
| Native Pass 2 JIT | 128.2 | **301** | **997** | 3,263.7 / **252.4** | 76 | 32 | **3** | **9** | 28 |
| Native Pass 3 AOT | 140.7 | 510 | 1,298 | **3,644.1** / 103.6 | 74 | **3** | **3** | **9** | **26** |
| **Native Hybrid JIT+AOT** | **125.3** | 307 | 1,031 | **3,608.8 / 252.4** | **72** | **3** | **3** | **9** | 28 |
| Wasm `fastinterp` | 292.3 | 652 | 1,771 | 634.8 / 37.8 | 400 | 128 | 80 | 92 | 164 |
| Wasm Pass 1 + SIMD128 | 294.3 | 674 | 1,909 | 666.7 / 42.0 | 387 | 121 | **6** | **9** | 45 |
| **Wasm Pass 3 AOT + SIMD128** | 302.9 | 697 | 1,918 | **1,586.4 / 65.7** | **140** | **5** | **6** | **9** | **43** |

#### Pharo 14 (`build 785`, `74f3a1b398`)

| VM Tier | Startup (ms) | Opal 584m (ms) | SUnit 2,574t (ms) | `tinyBenchmarks` (M bc/s / M sends/s) | `sieve` (ms) | `inject` (ms) | `str_ci` (ms) | `ba_rep` (ms) | `f32_eq` (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Native Cogit (Ref) | 114.5 | 176 | 1,114 | 2,430.9 / 222.6 | 103 | 31 | 66 | 73 | 114 |
| Native `stack-stock` | 133.8 | 604 | 2,027 | 873.0 / 47.7 | 288 | 95 | 67 | 65 | 115 |
| Native Pass 1 | 127.1 | 524 | 1,838 | 1,246.5 / 60.0 | 201 | 73 | **3** | **9** | 27 |
| Native Pass 2 JIT | **124.8** | **302** | 1,427 | 3,586.7 / 252.2 | 72 | 33 | **3** | **9** | 28 |
| Native Pass 3 AOT | 130.0 | 518 | 1,932 | 3,750.9 / 77.2 | 82 | **3** | **3** | **9** | **26** |
| **Native Hybrid JIT+AOT** | 129.6 | 304 | **1,390** | **3,835.2 / 252.6** | **69** | **3** | **3** | **9** | 28 |
| Wasm `fastinterp` | 286.8 | 653 | 2,496 | 640.4 / 38.9 | 393 | 147 | 80 | 91 | 164 |
| Wasm Pass 1 + SIMD128 | 289.2 | 669 | 2,715 | 691.0 / 43.3 | 364 | 119 | **7** | **9** | 44 |
| **Wasm Pass 3 AOT + SIMD128** | 297.8 | 702 | 2,948 | **1,858.4 / 66.5** | **138** | **12** | **7** | **9** | **43** |

#### Pharo 15 (`b117`, `053a562682`, CI-pinned image)

| VM Tier | Startup (ms) | Opal 583m (ms) | SUnit 2,576t (ms) | `tinyBenchmarks` (M bc/s / M sends/s) | `sieve` (ms) | `inject` (ms) | `str_ci` (ms) | `ba_rep` (ms) | `f32_eq` (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Native Cogit (Ref) | 118.7 | 174 | 1,134 | 2,519.1 / 210.5 | 100 | 34 | 66 | 111 | 114 |
| Native `stack-stock` | 136.7 | 611 | 1,912 | 898.2 / 49.5 | 278 | 96 | 67 | 65 | 114 |
| Native Pass 1 | 129.7 | 528 | 1,857 | 1,177.0 / 63.7 | 212 | 71 | **3** | **9** | **26** |
| Native Pass 2 JIT | **124.2** | **287** | **1,359** | 3,580.4 / 251.8 | **73** | 34 | **3** | **9** | 27 |
| Native Pass 3 AOT | 138.8 | 529 | 1,957 | **3,886.1** / 103.3 | **73** | **3** | **3** | **9** | **26** |
| **Native Hybrid JIT+AOT** | 127.0 | 317 | 1,377 | 3,593.0 / **252.2** | 76 | **3** | **3** | **9** | 28 |
| Wasm `fastinterp` | 289.0 | 659 | 2,440 | 617.6 / 38.9 | 405 | 148 | 80 | 91 | 164 |
| Wasm Pass 1 + SIMD128 | 286.5 | 673 | 2,793 | 682.2 / 43.4 | 370 | 118 | **6** | **9** | **43** |
| **Wasm Pass 3 AOT + SIMD128** | 297.3 | 699 | 2,832 | **1,858.4 / 66.5** | **139** | **5** | **6** | **9** | **43** |

*(Summary: Native Hybrid JIT+AOT beats Native Cogit by **1.43–1.63×** on `tinyBenchmarks` bc/s, **1.05–1.20×** on sends/s, **1.32–1.58×** on `sieve`, **~10–11×** on `inject:into:` [3 ms vs. 31–34 ms, integer-ms quantized], **22×** on `str_cmp_ci`, **8.1–12.3×** on `ba_replace` [Cogit measures 73 ms on P13/P14 and 111 ms on P15], and **4.0×** on `f32_eq`, while cutting `stack-stock` SUnit wall time by **1.26–1.46×** and `OpalCompiler` batch time by **1.93–1.99×** [Pass 2 JIT reaches **2.13×** on P15]. On Wasm, Pass 3 AOT + SIMD128 beats hand-written `fastinterp` by **2.50–3.01×** on `tinyBenchmarks` bc/s [P14 and P15 both land on the exact same integer-ms `Time millisecondClockValue` bucket: `1,858.4M / 66.5M`], **1.71–1.74×** on sends/s, **2.85–2.91×** on `sieve`, **~12–30×** on `inject:into:` [5–12 ms vs. 128–148 ms], **11.4–13.3×** on `str_cmp_ci`, **10.1–10.2×** on `ba_replace`, and **3.81×** on `f32_eq`, while cold unprofiled workloads (`Opal` / `SUnit`) remain within **1.06–1.18×** of `fastinterp`.)*

### Pre-Push Verification Matrix (Pharo 13, 14, and 15 `b117`)

- **Full 7-Package SUnit Parity Diff (`144,054` test executions across 6 native VMs × 3 Pharo releases)**:
  - Packages: `Kernel-Tests`, `Collections-Strings-Tests`, `Collections-Sequenceable-Tests`, `Collections-Unordered-Tests`, `Reflectivity-Tests`, `OpalCompiler-Tests`, `Traits-Tests` (isolated `.image`/`.changes` copy per VM).
  - **Pharo 13 (`7,575` tests)**: `pass1-native`, `pass3-aot`, `hybrid-jit-aot`, `cogit` all `7,575/7,575` (`0` fail, `0` err); `pass2-jit` and `stack-stock` each had `1` failure on the known upstream flaky `OCTargetCompilerTest>>#testModifiedReturnFromClass`.
  - **Pharo 14 (`8,215` tests)**: `pass3-aot`, `cogit`, `stack-stock` `8,215/8,215` (`0` fail, `0` err); `pass1-native`, `pass2-jit`, `hybrid-jit-aot` `8,214/8,215`, failing only on the same flaky upstream `OCTargetCompilerTest>>#testModifiedReturnFromClass` (which also failed on `stack-stock` in Pharo 13 and an earlier Pharo 14 run, and on `cogit` in Pharo 15 below).
  - **Pharo 15 `b117` (`8,219` tests)**: `stack-stock`, `pass1-native`, `pass2-jit`, `pass3-aot`, `hybrid-jit-aot` all **`8,219/8,219` (`0` fail, `0` err)** (`cogit` `8,218/8,219` due to `OCTargetCompilerTest>>#testModifiedReturnFromClass`).
  - **Zero reproducible LLVM-IR-only SUnit failures or errors across all 3 Pharo releases** (the only non-passing test across all 144,054 executions was the flaky upstream `OCTargetCompilerTest>>#testModifiedReturnFromClass`).
- **Differential Fuzzing & Stale AOT Profile Safety on Pharo 15 `b117`**:
  - `diff_fuzz.py --seed 1337 --cases 60 --iters 40 --debug-cases 0`: **`121/121` OK, `0` mismatches** across all 9 VMs (`stack-stock`, `cogit`, `pass1-native`, `pass2-jit`, `pass3-aot`, `hybrid-jit-aot`, `hybrid-jit-aot-dbg`, `pass1-wasm`, `pass3-wasm-aot`).
  - Stale-profile live recompilation stress test on Pharo 15 `b117` (recompiling `Integer>>#benchFib`, `Collection>>#inject:into:`, non-inlined `Number>>#to:do:`, `SequenceableCollection>>#collect:`, `Dictionary>>#keysAndValuesDo:`, and `Point>>#+` with altered semantics, then restoring originals): **100% bit-exact match against `stack-stock` with `0` stale dispatches** across `pass3-aot` (`invals=1134`), `hybrid-jit-aot` (`invals=1401`), `hybrid-jit-aot-dbg` (`invals=1401`, `0` assertions), `pass3-wasm-aot` (`invals=898`), and `pass3-wasm-legacy` (`invals=898`).
- **WebAssembly Real-Browser Chromium, Harness Lanes & `wasm-legacy`**:
  - **Playwright Chromium (real headless browser against `build-wasm/web`, `WASM_LLVM_IR=ON WASM_LLVM_IR_AOT=ON WASM_SIMD128=ON`)**: **`193/193` passed, `0` failed** across `interpreter.spec.mjs` (`5/5`), `page.spec.mjs` (`48/48`), `ffi.spec.mjs` (`6/6`), `main-thread.spec.mjs` (`13/13`), `world.spec.mjs` (`45/45`), `channel.spec.mjs` (`18/18`), and `notebook.spec.mjs` (`58/58`). *(Firefox skipped locally because the headless Linux host lacks `libgtk-3.so.0`.)*
  - **Pharo Node Harness Lanes (`60`, `61`, `62`, `63`, `70`, `77`, `80`, `91`, `92`)**: `8/9` lanes passed (`60-vm-harness`, `61-notebook-harness`, `62-web-repl-regress`, `63-channel`, `70-worker-harness`, `77-interpreter`, `80-world-harness`, `92-terminate-race`); in `91-main-thread`, `web-js.test.mjs` (`11/11`), `embed.test.mjs` (`9/9`), `worker-embed.test.mjs` (`13/13`), and `22/23` `js-bridge-harness.js` checks passed, while the single failing check (`Round 4` 480-cancel drain `setTimeout(500)`) reproduces identically on `WASM_LLVM_IR=OFF` (`build-wasm-fastinterp`, `[128, 96]`).
  - **`WASM_SJLJ=wasm-legacy` (`build-wasm-legacy`)**: `WASM_SIMD128` auto-disabled (`verify_ir [simd-prims/wasm64] OK` reporting `vec_i8=0, vec_f32=0, vec_f64=0, vec_i32=0`), `40-bench.sh` `8/8` passed (`1,853.3M bc/s`, `43.1M sends/s`, `26 benchFib = 9 ms`), and `diff_fuzz.py` passed `81/81` across `pass1-wasm` vs `pass3-wasm-aot` vs `pass3-wasm-legacy` (and `79/81` compared + `2` `stack_oracle_only` skipped against independent native `cogit`).
- **ABI, Linkage & CI Gates**:
  - **Zero runtime `libLLVM`/`libclang` linkage** across all native binaries (`ldd` verified) and **GLIBC symbol floor = `GLIBC_2.34`** (matching stock Linux VM).
  - **CI (`.github/workflows/build.yml`, dry-run locally; pending push)**: `llvm-ir` job (`ubuntu-24.04` x86-64 + `ubuntu-24.04-arm` ARM64) adds `verify_ir.py --self-test`, `--mutate-real` on all 4 host-arch artifacts, and seeded `diff_fuzz.py --seed 1337 --cases 40 --iters 25 --timeout 360` comparing `stack-stock` vs Pass 1 / Pass 2 JIT / Pass 3 AOT / Hybrid JIT+AOT on `VMMaker.image`; `wasm` job adds a dedicated step for slim `WASM_SJLJ=wasm-legacy` build + `vec_*=0` stamp check + `verify_ir --no-simd` + `40-bench.sh` and bounded `diff_fuzz.py` comparing independent native `cogit` against `pass1-wasm` / `pass3-wasm-aot` / `pass3-wasm-legacy`.

### Post-Stage-3 Milestones (Profiling, `fastinterp` Retirement, Option 3 Slang, macOS ARM64 CI & Item 4 Opal Optimization)

- **Milestone 1 — Zero-Overhead Profiling Metadata & Wasm Cold-Gap Closure (`73f6d0680`)**:
  - Added `LLVMIR_PERF_MAP=1` (`/tmp/perf-<pid>.map` with GC-free `Pharo:<Class>>><selector>` entries; `2,529/2,529` named on Opal, `0` fallbacks), opt-in native Pass 3 AOT DWARF (`-DLLVM_IR_DEBUG_INFO=ON`, `161` `DW_TAG_subprogram` DIEs, `llvm-dwarfdump --verify` clean), and opt-in `WASM_LLVM_IR_NAMES=ON` (`--profiling-funcs`, `0 B` overhead when `OFF`).
  - Root-gated Pass 1 Wasm AOT entry + out-of-line `llvmir_rt_wasm_aot_enter` (`0` AOT `call_indirect` sites in `interpret()`), 1024-bit AOT Bloom prefilter, symmetric non-numeric `op 96..105` routing, inline `primitiveSize`/`IdentityHash`/`NewWithArg`, `g_hot_state_gen` fast sync, and 16-entry `g_clean_closure_rej[]` cache: both `wasm-pass1` and `wasm-pass3-aot` now beat the retired `wasm-fastinterp` on batch `Opal` across Pharo 13, 14, and 15 `b117` (`-1.9%` to `-3.5%`), shrinking the Pass 3 gz-6 delta further to **`+75,211 B`** (`27.2 KB` under the `102,400 B` budget).
  - Exact 256-slot NewSpace seen-set + 256 Kbit OldSpace Bloom eliminated `llvmir_jit_flush_method_impl` from `#1` (`7.0% -> 0.0%` CPU; Hybrid Opal `invals` `19,721 -> 38`, `519×`).
- **Milestone 2 — Hand-Written Wasm `fastinterp` Retirement (`1cf540dbd`)**:
  - Removed `src/emscripten/fastinterp/`, `cmake/emscripten/fastInterpreter.py`, `tests/wasm/fast-interp-guards.py`, and `tests/wasm/lanes/78-fast-interp.sh` (`-1,959` lines), replacing lane 78 with `tests/wasm/lanes/78-wasm-config.sh` (`10/10` passed, `19,364` `narrow` checks + `verify_ir --self-test`). `WASM_STOCK_INTERP=ON` (`pharo-web-stock`) and `WASM_LLVM_IR=OFF` remain fully supported.
- **Milestone 3 (Option 3) + Slang CI Gate & C-vs-Simulator Differential Harness (`3c020b760`, `01ad18bb3`)**:
  - Authored all **126** Spur64 SistaV1 handlers as executable Smalltalk methods in `smalltalksrc/VMMaker/LLVMIRBytecodes.class.st` translated via real Slang/CAST (`LLVMIRCCodeGenerator`) to `src/llvmir/src/bytecodes.c` with **zero edits** to any LLVM-IR lowering pass (`126/126` raw byte-identical LLVM IR, `0`-byte diff on x86-64 and AArch64 Pass 2 stencils, `24/24` SUnit tests covering `126/126` handlers in `LLVMIRBytecodeSimulator`).
  - Added `src/llvmir/tools/sim_c_diff.py` (`559/559` frames: `126/126` handlers + `150` seeded random frames verified 1-for-1 across compiled `bytecodes.c` `-O2`, `-O0` ASan+UBSan, and Smalltalk `LLVMIRBytecodeSimulator`), wired with `scripts/generate-llvmir-bytecodes.sh --check --test` into the Linux `llvm-ir` CI job.
- **Darwin ARM64 Fixes & `llvm-ir-macos` CI Job (`0db96fc2f`)**:
  - Adopted `canonical.ll` exact datalayout/triple in `LLVMPass1NativeCompiler` (formerly `lower_pass1.py`) and `LLVMAOTProfileCompiler` (formerly `lower_pass3_aot.py`), added Apple Mach-O NEON disassembly support to `verify_ir.py` (`58/58` `--self-test`), resolved `CMAKE_OSX_SYSROOT` cleanly + `-fno-stack-protector` in `cmake/llvmir.cmake`, and added the non-blocking `llvm-ir-macos` job on `macos-15` (`arm64`) verifying AppleClang rejection, Homebrew upstream LLVM selection, zero `libLLVM`/`/opt/homebrew` runtime links (`otool -L/-l`), `verify_ir`, `sim_c_diff`, `diff_fuzz`, and `tinyBenchmarks`.
- **Item 4 — Native `OpalCompiler` & `SUnit` Pass 2 JIT Optimization (`7a066dd80`)**:
  - Direct hardware-RSB `perform:withArguments:` (`prim 84`, `26,825 -> 0` C fallbacks, `-93%` `c_prim` PIC misses), global 4096-entry megamorphic cache (`g_jit_mega_cache`, cold x86-64 `stackrealign` shims), JIT resumption after `llvmir_rt_return` / `llvmir_rt_generic` (`ReturnMap` + O(1) `g_jit_mtbl` + binary search), RSB-preserving marry/Context-ivar leaf thunks, Linux `memfd_create` zero-`mprotect` dual-mapped RX/RW slab (`pthread_atfork` private RX copy; compile latency mean `8.05 -> 5.01 µs`, median `6.21 -> 3.28 µs`), stencil shrinking (`optsize`, SmallInt-only split on `fused_{lt,gt,le,ge}_j*`, young-receiver-first write barrier), and monomorphic RSB `send_super_pic_{0,1,2}` (`562` stencils verified on x86-64 & AArch64 `2,143/2,143` patched instructions decoded exact).
  - Verified with `152/152` `diff_fuzz.py` (`+t66..t71`, `0` mismatches across 10 lanes on Pharo 13/14/15 `b117`) and **`17,897/17,897` PASSED** (`0` fail, `0` err, `0` assertions) on `hybrid-jit-aot-debug` (`DEBUGVM=1`) across `OpalCompiler-Tests`, `Reflectivity-Tests`, `Kernel-Tests`, `Collections-Strings-Tests`, and `Collections-Sequenceable-Tests`:

| Release | VM Tier | Cold Opal (`Collections-Strings`) | Warm 5× Opal (`ms/pass`) | SUnit (`Strings+Seq`) | Startup (`3+4`) | `tinyBenchmarks` (bc/s ; sends/s) |
|---|---|---:|---:|---:|---:|---:|
| **Pharo 13** | Native Cogit (Ref) | 188 ms | 876 ms (`175.2/p`) | 846 ms | 144.8 ms | 2,082M ; 246.2M |
| | **Native Pass 2 JIT** | `284 -> 242 ms` (**-42 ms**, 44% gap closed) | `1,312 -> 1,143 ms` (`228.6/p`) | `955 -> 898 ms` (**-57 ms**) | 153.3 ms | **3,950M ; 249.9M** (1.90×) |
| | **Native Hybrid JIT+AOT** | `284 -> 251 ms` (**-33 ms**) | `1,327 -> 1,160 ms` (`232.0/p`) | 972 ms | 154.0 ms | **3,950M ; 249.7M** (1.90×) |
| **Pharo 14** | Native Cogit (Ref) | 184 ms | 859 ms (`171.8/p`) | 1,100 ms | 164.2 ms | 2,026M ; 244.9M |
| | **Native Pass 2 JIT** | `290 -> 248 ms` (**-42 ms**, 40% gap closed) | **1,136 ms** (`227.2/p`) | 1,166 ms | **150.7 ms** (beats Cogit) | **3,957M ; 249.4M** (1.95×) |
| | **Native Hybrid JIT+AOT** | `292 -> 252 ms` (**-40 ms**) | **1,140 ms** (`228.0/p`) | 1,263 ms | **148.0 ms** (beats Cogit) | **3,927M ; 249.6M** (1.94×) |
| **Pharo 15 `b117`** | Native Cogit (Ref) | 195 ms | 874 ms (`174.8/p`) | 1,088 ms | 139.8 ms | 2,495M ; 213.7M |
| | **Native Pass 2 JIT** | `287 -> 244 ms` (**-43 ms**, 47% gap closed) | **1,127 ms** (`225.4/p`) | 1,209 ms | **131.0 ms** (beats Cogit) | **3,908M ; 249.2M** (1.57×) |
| | **Native Hybrid JIT+AOT** | `286 -> 250 ms` (**-36 ms**) | **1,142 ms** (`228.4/p`) | 1,196 ms | 141.1 ms | **3,935M ; 249.4M** (1.58×) |

- **Item 5 — Workload-Driven Pass 3 AOT Profile Drift Audit & Refresh Tool (`src/llvmir/tools/check_aot_profile_drift.py`)**:
  - Added `src/llvmir/tools/check_aot_profile_drift.py` to audit `src/llvmir/profiles/aot_core_profile.json` across Pharo releases with static curated hash-drift checks (`--min-match-rate`), live `LLVMIR_AOT_STATS=1` Collections/Streams/Geometry/Benchmark/OpalCompiler workload verification (`--workload`, `--min-workload-matches`), `MessageTally` AOT-eligible candidate discovery (`--discover`, filtered through `decode_and_validate_sistav1`), cross-image unreferenced-entry accounting, and non-destructive profile merging (`--refresh`, capped at the `512`-slot `g_aot_htab` limit).
  - Audited across **Pharo 12, Pharo 13, Pharo 14, Pharo 15 `b117`, and GToolkit**: **`134/134` (`100.00%`, `118` unique keys, `0` drifted)** on every Pharo release and **`177/177` (`100.00%`, `158` unique keys, `0` drifted)** on GToolkit, covering **`161/161`** profile entries with **`0`** unreferenced/stale entries and **`1,534`–`2,624`** live Pass 3 AOT workload matches (`WORKLOAD_SUM=78174` across Pharo 12–15 `b117`).
- **Profile-First Pass 2 JIT OpalCompiler Gap Closure (Follow-up on `pharo-12`)**:
  - Profiled the remaining OpalCompiler (`Collections-Strings`, 431 methods) gap vs. LLVM 23.1.7 Cogit (`227 ms` cold / `1,040 ms` warm 5× = `208.0 ms/pass` vs. Cogit `162 ms` cold / `748 ms` warm 5× = `150 ms/pass`) via 5 kHz `SIGPROF` + `LLVMIR_PERF_MAP=1` + `LLVMIR_JIT_STATS=2`, uncovering three dominant hotspots: (1) 2 KB default `StackPage` causing `314,026` stack-overflow OSR / RSB exits, (2) `1,080,657` C primitive fallbacks dominated by `primitiveAt` (`p60`), `primitiveSize` (`p62`), `primitiveClone` (`p148`), `primitiveStringReplace` (`p105`), and `primitiveAtPut` (`p61`), and (3) `100,255` 1-way `g_jit_mega_cache` conflict fills.
  - Implemented dual-ISA (x86-64 + AArch64) fixes: (a) native Pass 2 JIT default 8 KB stack pages (`desiredStackPageBytes = 7168` when CLI `--stackPageSize` is unset, honoring explicit overrides), (b) cache-line-packed 2-way set-associative `g_jit_mega_cache` (2048 sets × 2 ways = 64 B/set, improved `sel >> 3` hash across both `llvmir_jit_mega_send_{0,1,2}` and `llvmir_jit_prim_perform_with_args`), and (c) direct RSB Spur64 Eden `llvmir_jit_prim_clone` (with per-slot lazy-forwarder check before committing `freeStart` and `CompiledMethod`/ephemeron/context fallback), `CompiledMethod` + `fmt == 3/4` (`MethodDictionary`/`WeakArray`) + 32-bit word extensions to `prim_size`/`prim_at`/`prim_at_put`, and `Array`-to-`Array` + 0-length fast paths in `prim_string_replace`.
  - **Measured impact on Pharo 15 `b117` (`Collections-Strings`, LLVM 23.1.7)**: `osr` `314,026 -> 11,230` (**-96.4%**), `prim_fallback` `1,080,657 -> 379,019` (**-65.0%**), `mega_fill` `100,255 -> 38,269` (**-61.8%**); cold Opal `227 -> 207–209 ms` (Pharo 14 `201 ms`), warm 5× Opal `1,040 -> 928–938 ms` (`186–188 ms/pass`, **-20 to -22 ms/pass**; Pharo 14 `920 ms` = `184 ms/pass`), `0 tinyBenchmarks` `3,871 M bc/s ; 254.2 M sends/s`. Verified with `verify_ir --self-test` (`58/58`) + `--mutate-real` (x86-64) + AArch64 Pass 1 & Pass 2 cross-lowering, `stress_runtime.py` (`9/9`), `diff_fuzz.py` (`112/112`, `0` mismatches), 11 differential edge-case checks, `check_aot_profile_drift.py` (`134/134`), `generate-llvmir-bytecodes.sh --check`, and `5,901/5,901` Pharo 15 SUnit passes (`OpalCompiler-Tests`, `Collections-Strings-Tests`, `Collections-Sequenceable-Tests`, `Collections-Weak-Tests`).
- **Milestone M9 — 100% Zero-Python, Pure-Smalltalk Unified LLVM-IR Compiler, Verifier & Testing Pipeline (`llvm.st` + `scripts/compile-aot-profile.sh`, `scripts/run-sim-c-diff.sh`, `scripts/run-diff-fuzz.sh`, `scripts/run-stress-runtime.sh`, `scripts/run-m6-bench.sh`)**:
  - Retired **100% of Python scripts** from `src/llvmir/` (`0` `.py` files remaining!) — Pass 3 AOT profile & compiler scripts (`extract_aot_profile.py`, `check_aot_profile_drift.py`, `test_aot_profile_drift.py`, `lower_pass3_aot.py`, `test_m4_aot_spec.py`, `test_m5_aot_vectorize.py`, `test_m7_known_sends.py`), Milestone M9d.1 Pass 1 bridge & Pass 2 stencil tools (`prepare_interp.py`, `lower_pass2.py`, `extract_stencils.py`), Milestone M9d.2 Pass 1 Native & WebAssembly lowering compilers (`lower_pass1.py`, `lower_pass1_wasm.py`), and Milestone M9e verification, differential simulator, cross-tier fuzzing, runtime stress, and real-world benchmark suites (`verify_ir.py`, `sim_c_diff.py`, `diff_fuzz.py`, `stress_runtime.py`, and `m6_real_world_bench.py`) — unifying StackInterpreter bridge rewriting (`LLVMInterpPreparer`, `--mode prepare-interp`), Pass 1 native threaded-interpreter lowering (`LLVMPass1NativeCompiler` + `LLVMPass1SharedRuntimeEmitter` + `LLVMPass1JitRsbStubsEmitter`, `--mode lower-pass1`), Pass 1 WebAssembly `br_table` lowering (`LLVMPass1WasmCompiler`, `--mode lower-pass1-wasm`), Pass 2 Copy-and-Patch stencil lowering & pure-Smalltalk ELF64 extraction (`LLVMPass2StencilCompiler` + `LLVMElf64StencilExtractor`, `--mode lower-pass2` / `--mode extract-stencils`), offline build-time Pass 3 AOT compilation (`LLVMAOTProfileCompiler`, `--mode aot-profile`), build-time IR/stencil/SIMD invariant verification (`LLVMIRVerifier`, `--mode verify-ir`, `--self-test`, `--mutate-real`), Option 3 C-vs-Simulator differential verification (`LLVMSimCDiffHarness`, `scripts/run-sim-c-diff.sh`), cross-tier SistaV1 differential fuzzing with AST shrinking (`LLVMDiffFuzzHarness`, `scripts/run-diff-fuzz.sh`), adversarial runtime stress hardening (`LLVMRuntimeStressSuite`, `scripts/run-stress-runtime.sh`), real-world SHA-256 parity benchmarking (`LLVMM6BenchmarkSuite`, `scripts/run-m6-bench.sh`), and optional in-image runtime compilation (`LLVMOrcPlugin`, `-DLLVMIR_RUNTIME_ORC=ON`) on the single `llvm.st` Smalltalk backend (`cmake/llvmir.cmake`, `cmake/Emscripten.cmake`, `.github/workflows/build.yml`), while keeping zero runtime `libLLVM` dependency in `pharo` and `libPharoVMCore`.
- **Wave 2B — Release VM Speed Knobs & Static Throughput Tooling (`CMakeLists.txt`, `cmake/llvmir.cmake`, `scripts/generate-llvmir-pgo.sh`, `scripts/bolt-optimize-llvmir.sh`, `scripts/check-llvm-mca.sh`, `.github/workflows/build.yml`)**:
  - **`-DLLVM_IR_THINLTO=ON`** (default `OFF`; enabled in Linux Hybrid LLVM-IR CI release builds): enables ThinLTO (`-flto=thin` + `ld.lld` on Linux with `--lto-O3 -mllvm -fp-contract=off -mllvm -unroll-runtime-multi-exit --thinlto-cache-dir=...`, or Apple `ld64` with matching `libLTO.dylib` on macOS) across Pass 3 AOT (`opt --thinlto-bc`, using `thinlto-pre-link<O3>` when combined with `LLVM_IR_PGO_USE`), `interp_llvmir.c`, and `PharoVMCore` C sources, while keeping Pass 1 (`interp_pass1.o` — preserving x86-64 `ghccc` `%rbp`/`%rbx` register pinning and zero-spill cold thunks), Pass 2 (`stencils_*.o` — ELF64 extraction), and Stage 3 SIMD (`simd_prims_*.o` — pure leaf array loops so `verify_simd_prims` verifies 100% of the exact shipped machine code) as native object files. Zero runtime `libLLVM`/`libclang` linkage.
  - **`-DLLVM_IR_BOLT=ON` & `scripts/bolt-optimize-llvmir.sh`** (default `OFF`; Linux ELF `x86_64` / `aarch64`): emits `-Wl,--emit-relocs` (and `-Wl,-z,keep-text-section-prefix` under `ld.lld`) on `libPharoVMCore.so` and `pharo`. `scripts/bolt-optimize-llvmir.sh` runs container-safe `llvm-bolt --instrument` (requiring no hardware `perf` PMU/LBR), trains on staged temporary image copies, applies `llvm-bolt --reorder-blocks=ext-tsp --reorder-functions=cdsort --split-functions --split-all-cold --align-functions=16 --align-functions-max-bytes=16 --icf=safe --dyno-stats` (fixing empirically observed 2-byte-aligned packing of `llvmir_aot_e0_*` functions under BOLT's default `--align-functions=64 --align-functions-max-bytes=32`, keeping 16-byte function alignment and preserving `DT_RPATH = [$ORIGIN]`), verifies `3 + 4 = 7`, an AOT/JIT/SIMD smoke expression, `0 tinyBenchmarks`, and zero runtime LLVM/BOLT linkage, and atomically restores the original `libPharoVMCore.so` on failure or under `--allow-skip`.
  - **Build-Time PGO (`scripts/generate-llvmir-pgo.sh`)**: updated with `--aot-profile`, `--vm`, `--vmmaker-image`, `--allow-skip`, and isolated temporary image staging for CI Hybrid JIT+AOT builds (auto-activated in `.github/workflows/build.yml` when version-matched `llvm-profdata` is present in the LLVM bundle).
  - **Static Throughput Analysis (`scripts/check-llvm-mca.sh`)**: pure Bash+`awk` driver running `llvm-mca -bottleneck-analysis` over `--build-dir` (Pass 1 handlers, Pass 2 stencils, Pass 3 AOT loops, and Stage 3 SIMD kernels), `.s`, `.ll`/`.bc`, or `.o` inputs with `--mcpu`, `--func`, `--detail`, and optional `--min-ipc` regression gating.

### Comparing with Cogit at the Current Commit (`scripts/compare-cogit-hybrid.sh`)

One command generates the C sources from this tree's `smalltalksrc`, builds Cogit (`cog`) and the hybrid (`hyb`) with one clang and one set of `FEATURE_*` options, runs the 12 microbenchmarks of `plugins/LLVMOrcPlugin/bench/run-bench.st` and the four applications of `scripts/run-m6-bench.sh`, and prints one Markdown table: medians, interquartile ranges, ratios to Cogit, and whether every VM and round gave the same results.

```sh
scripts/compare-cogit-hybrid.sh --work-dir /somewhere/new --image Pharo15-batteries.image \
  --llvm-prefix "$HOME/.local/opt/llvm" [--build cog,hyb,hybbat] [--vmmaker-dir <dir>]
```

- Everything is written to `--work-dir`; the source tree and the image are only read. `--build cog,hyb,hybbat` adds a hybrid with the AOT profile of the Batteries image (`scripts/export-batteries-aot-profile.sh`).
- `--vm cog=<pharo> --vm hyb=<pharo>` compares VMs that exist (those of an earlier `--work-dir`, or of another commit) and builds nothing. The title of the report names this tree's commit only when VMs were built from it; a VM given with `--vm` is marked `not built here`, with its own version string (`--version`), because its commit, compiler and features are not checked. The header also names the llvm.st directory that was used, its commit and whether it has local changes. `--parts micro,apps,kernels,edges` and `--orc-modes none,shipped,idle,kernel,adaptive` choose what runs; `--help` has the rest.
- The rounds (`--rounds`, 4) run the VMs in alternating order, each run in a new process on a copy of the image, pinned with `taskset` where there is one. `~` marks a ratio whose difference is within the spread of the rounds: one process may be some 20 % faster than the next on a benchmark as small as `fib32`, so a difference seen in one round only means little.
- It needs a VMMaker image with its VM (`--vmmaker-dir`), CMake, and an LLVM with its CMake package for the LLVMOrcPlugin (`scripts/fetch-llvm.sh --with-orc`), and lists whatever is missing before it starts. It exits with 1 when a run failed (a crash while it quits included) or two results differ. A VM that fails in the applications loses only its own numbers of that round and is named among the problems under the table (`run-m6-bench.sh --keep-going`).
- Every benchmark is timed with the microsecond clock (`Time microsecondClockValue`).

### Platform Status & Known Limitations

| Platform / Target | Status | Notes |
|---|---|---|
| **Linux x86-64** (`StackVM` Pass 1 / Pass 2 JIT / Pass 3 AOT / Hybrid + SSE2) | **Merged into `pharo-12`; release zip published** | Upstream LLVM 23.1.7, `GLIBC_2.34` floor, zero runtime `libLLVM`, zero Python; `LLVMIRVerifier` (`--mode verify-ir`), Option 3 Slang `--check --test` (`run-sim-c-diff.sh` `559/559`), `run-diff-fuzz.sh`, `run-stress-runtime.sh`, and `PharoVM-<ver>-Linux-x86_64-llvmir-bin.zip` packaged with pinned cairo stack. |
| **Linux AArch64** (`StackVM` Pass 1 / Pass 2 JIT / Pass 3 AOT / Hybrid + NEON) | **Merged into `pharo-12`; CI-verified (`ubuntu-24.04-arm`, 3.91B bc/s)** | `562` stencils (`2,143/2,143` patched instructions decoded exact), NEON SIMD, Option 3 Slang `--check --test`, `run-sim-c-diff.sh`, `1,015/1,015` SUnit, `run-diff-fuzz.sh`, and `PharoVM-<ver>-Linux-aarch64-llvmir-bin.zip` packaged with pinned cairo stack. |
| **WebAssembly** (`MEMORY64=2` + `NARROW`, `wasm` SJLJ) | **Merged into `pharo-12`; default shipped Wasm VM (4.21B bc/s)** | Sole Wasm fast interpreter (`WASM_LLVM_IR=ON`, `WASM_LLVM_IR_AOT=ON`, `WASM_SIMD128=ON`, `+75,267 B` gz-6 delta; `fastinterp` retired in Milestone 2; zero Python in LLVM-IR pipeline); `45/45` Node lanes, `193/193` Playwright Chromium checks, and cross-tier `run-diff-fuzz.sh` (`WASM_SJLJ=wasm-legacy` remains supported in CMake for manual builds). |
| **macOS ARM64 (Apple Silicon)** | **Merged into `pharo-12`; CI-verified (`macos-15`, 4.27B bc/s)** | Mach-O Pass 1/3/SIMD (`neon_verified=1`, `minos 11.0`, zero LLVM/Homebrew linkage), AppleClang rejection for `LLVMIR_CLANG`, Homebrew upstream LLVM at build time, `MAP_JIT` ±4 GB ADRP checks, `run-sim-c-diff.sh`, `run-diff-fuzz.sh`, `run-stress-runtime.sh`, and `PharoVM-<ver>-Darwin-arm64-llvmir-bin.zip` packaged with pinned cairo stack. |
| **Windows (x86-64 / ARM64)** | **Unsupported** | `ghccc`/ELF/SysV ABI & POSIX `mmap`/`mprotect` assumptions; Windows continues using stock `CoInterpreter`/Cogit. |
| **Authoring frontend (Option 3)** | **Merged & CI-enforced (Milestone 3 + Item 1)** | Canonical instructions authored as real executable Smalltalk methods in `smalltalksrc/VMMaker/LLVMIRBytecodes.class.st`, translated via Slang (`LLVMIRCCodeGenerator`) to `src/llvmir/src/bytecodes.c` (`scripts/generate-llvmir-bytecodes.sh --check --test`), verified 1-for-1 against C (`scripts/run-sim-c-diff.sh`, `559/559`) and Pharo SUnit (`25/25`, `126/126` handlers) with zero Python and zero changes to any LLVM-IR lowering pass. |

---

## Open Decisions for Next Iteration

- **Housekeeping & Deferred Tracks**: Superseded `experiments/llvm-ir-prototype/` has been retired and `scripts/check-aot-profile-drift.sh` (with self-test harness `scripts/test-check-aot-profile-drift.sh`) is enforced in Linux and macOS ARM64 LLVM-IR CI; remaining optional/deferred tracks are Item 6 (expanding Slang authoring beyond `bytecodes.c` into `runtime_bridge.inc`), optional macOS `x86_64` (`macos-15-intel`) LLVM-IR artifact, deferred Sista/Scorch & Druid lowering, standalone `libclang` uFFI ABI checker, and RISC-V64 Pass 2 backend.
