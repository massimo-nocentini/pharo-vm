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

## Open Decisions for Next Iteration

- **Authoring frontend**: Slang/Smalltalk (preserves `StackInterpreterSimulator` and VMMaker tooling) vs. an external C/C++/Rust DSL (simpler Clang integration, closer to Deegen).
- **Target scope**: Start with hot primitives only (Dru-style), or start with a minimal core bytecode subset + uniform frame prototype?
- **GC oop handling in stencils**: Embedded oops with per-method relocation tables vs. literal-frame indirection.
- **WebAssembly alignment**: Whether the interpreter backend can also unify and replace the hand-written `src/emscripten/fastinterp/interpret.inc`.
