# Unified LLVM IR Instruction Representation — Validation Prototype

Self-contained prototype validating the build-time canonical LLVM IR architecture described in [docs/LLVMIRInstructionRepresentation.md](../../docs/LLVMIRInstructionRepresentation.md).

## What It Demonstrates

**One canonical bytecode specification** ([src/bytecodes.c](src/bytecodes.c)) covering core Pharo SistaV1 bytecodes (Spur 64-bit `SmallInteger` tagged arithmetic with overflow guards, 1-based `Array at:`/`at:put:`, receiver ivars, temps, literals, loops with back-edge safepoints, monomorphic inline-cached sends, uniform `VMFrame` returns, and 3 fused superinstructions) is compiled **once at build time** into `build/canonical.ll` and lowered automatically by three Python/LLVM passes into:

1. **Pass 1 — Interpreter Backend** ([tools/lower_interpreter.py](tools/lower_interpreter.py)):
   - Native x86-64 `ghccc + musttail` threaded interpreter (pinning `vm`, `ip`, `sp`, `fp`, `tos`, `method` in `r13/rbp/r12/rbx/r14/r15` with TOS=0/1 register caching and outlined cold slow paths).
   - Single-loop `switch` and `switch-tos` (TOS=0/1) interpreters for both native x86-64 and WebAssembly (`wasm32` `br_table`).
   - WebAssembly `musttail` (`return_call_indirect`) threaded interpreter.
2. **Pass 2 — Copy-and-Patch Baseline JIT** ([tools/lower_copy_and_patch.py](tools/lower_copy_and_patch.py), [tools/extract_stencils.py](tools/extract_stencils.py), [src/jit_stitcher.c](src/jit_stitcher.c)):
   - Compiles 128 PIC stencils for **x86-64** (4,037 bytes, 100 trailing fallthrough jumps trimmed) and **AArch64** (5,148 bytes, 106 trailing fallthrough jumps trimmed) from the exact same `canonical.ll` — zero hand-written assembler.
   - Zero LLVM dependency at runtime: `jit_stitcher.c` fuses hot bytecode pairs, tracks TOS=0/1 state, copies stencils, patches RIP-relative relocations, and seals the code page `PROT_READ | PROT_EXEC` with an adjacent RW per-method data pool (~8–14 µs/method).
   - Spur moving-GC compatible: `vm_gc_relocate_object()` updates relocated heap literals in the RW data pool without ever remapping executable code pages writable.
3. **Pass 3 — Offline Whole-Method AOT** ([tools/lower_aot.py](tools/lower_aot.py)):
   - Stitches canonical instruction IR blocks for an entire SistaV1 method into one LLVM IR function (promoting expression stack and temps to SSA registers via `opt -O3`) for **both native x86-64 and WebAssembly (`wasm32`)**, preserving uniform `VMFrame` + `thisContext` interoperability across all tiers.

## Building & Running

```sh
# Native x86-64 + AArch64 stencil extraction + WebAssembly (requires Emscripten + Node 24+)
source /path/to/emsdk_env.sh
make -C experiments/llvm-ir-prototype clean test
```

## Measured Results (Linux x86-64 Cascade Lake, LLVM 18, Emscripten 6.0.10, Node 25.2.1)

Reference real Pharo VM `0 tinyBenchmarks` on the same machine:
- Native Pharo Cogit (`build-wasm/host/build/vmmaker/vm/pharo`): `2,299.8 M bytecodes/s; 216.6 M sends/s`
- Wasm Pharo `fastinterp` (`build-wasm/node/pharo`): `698.0 M bytecodes/s; 41.1 M sends/s`

### Native x86-64 (all 5 tiers from ONE `build/canonical.ll`)

| Tier | `fib(30)` (Msend/s) | `sieve x500` (vs Switch) | `sumLoop 20M` (vs Switch) |
|---|---:|---:|---:|
| Pass 1: Switch Interp | 64.3 ms (41.9 M/s) | 273.0 ms (1.00x) | 386.2 ms (1.00x) |
| Pass 1: Switch+TOS | 65.8 ms (40.9 M/s) | 317.5 ms (0.86x) | 461.1 ms (0.84x) |
| Pass 1: `ghccc` + `musttail` (TOS=0/1) | 35.0 ms (77.0 M/s) | 153.4 ms (1.78x) | 199.0 ms (1.94x) |
| Pass 2: Copy-and-Patch JIT (~10 µs/method) | 15.9 ms (169.5 M/s) | 74.8 ms (3.65x) | 63.6 ms (6.08x) |
| Pass 3: Offline AOT `-O3` | 12.0 ms (225.3 M/s) | 30.8 ms (8.86x) | 42.6 ms (9.06x) |

### WebAssembly `wasm32` in Node 25 / V8 (from the exact same `build/canonical.ll`)

| Wasm Tier | `fib(28)` (Msend/s) | `sieve x200` (vs Switch) | `sumLoop 10M` (vs Switch) |
|---|---:|---:|---:|
| Wasm Pass 1: Switch (`br_table`) | 24.4 ms (42.2 M/s) | 104.2 ms (1.00x) | 159.2 ms (1.00x) |
| Wasm Pass 1: Switch+TOS (`br_table`) | 21.5 ms (47.8 M/s) | 103.7 ms (1.01x) | 190.7 ms (0.83x) |
| Wasm Pass 1: `musttail` (`return_call_indirect`) | 42.2 ms (24.4 M/s) | 218.2 ms (0.48x) | 482.2 ms (0.33x) |
| Wasm Pass 3: Offline AOT `-O3` | **8.4 ms (122.1 M/s)** | **21.0 ms (4.97x)** | **44.7 ms (3.56x)** |

### Key Takeaways
1. **Native vs. Wasm dispatch diverge cleanly at Pass 1**: `ghccc + musttail` is **~1.9x faster** than `switch` on native x86-64, whereas in V8 WebAssembly `return_call_indirect` is **~2–3x slower** than single-loop `br_table` (`Switch`/`Switch+TOS`) due to Wasm indirect-table type/bounds checks and cross-function local spilling. The canonical LLVM IR lets Pass 1 emit `ghccc+musttail` for native and `br_table` (`Switch+TOS`) for WebAssembly from the same instruction semantics.
2. **Copy-and-Patch reaches ~78% of Cogit send throughput in ~10 µs/method** with 4 KB of x86-64 stencils, W^X data-pool literal updates for Spur moving GC, and multi-ISA AArch64 stencil extraction for free.
3. **Offline AOT on WebAssembly delivers 3–5x speedups** (122 Msend/s vs. 41–48 Msend/s), making it a high-impact path for hot framework methods in packaged Wasm images (`gtoolkit`, `bloc`, `batteries`).
