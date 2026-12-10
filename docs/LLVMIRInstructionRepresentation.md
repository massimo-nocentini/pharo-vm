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

## Suggested Validation Prototype

Before touching `CoInterpreter` or replacing Cogit:

1. Select ~15–20 core SistaV1 bytecodes (temps, instVars, literals, `SmallInteger` `+`/`-`/`<`, jumps, returns, monomorphic send) with a fixed uniform frame layout.
2. Define each bytecode once with a small set of `@vm.*` intrinsics and lower to LLVM IR via `clang -O2 -emit-llvm`.
3. Build two small LLVM IR passes/tools:
   - Emit a `musttail` / `preserve_none` interpreter loop.
   - Emit Copy-and-Patch stencils for x86-64 and ARM64 plus a minimal runtime stitcher.
4. Benchmark `tinyBenchmarks` (fib, sieve, bytecode loop) against `StackInterpreter`, `src/emscripten/fastinterp/interpret.inc`, and `StackToRegisterMappingCogit`.

---

## Open Decisions for Next Iteration

- **Authoring frontend**: Slang/Smalltalk (preserves `StackInterpreterSimulator` and VMMaker tooling) vs. an external C/C++/Rust DSL (simpler Clang integration, closer to Deegen).
- **Target scope**: Start with hot primitives only (Dru-style), or start with a minimal core bytecode subset + uniform frame prototype?
- **GC oop handling in stencils**: Embedded oops with per-method relocation tables vs. literal-frame indirection.
- **WebAssembly alignment**: Whether the interpreter backend can also unify and replace the hand-written `src/emscripten/fastinterp/interpret.inc`.
