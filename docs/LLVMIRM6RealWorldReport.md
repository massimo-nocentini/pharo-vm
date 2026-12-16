# Milestone M6 Empirical Report: Real-World Annotated AOT + JIT Across 4 Production Pharo Repositories

> **Status:** Verified across Native Linux x86-64 (`stack-llvm-jit-aot`) and WebAssembly (`WASM_LLVM_IR_AOT=ON`, Node v25.2.1), with **100% output-digest parity** across all 5 primary benchmark cells (+ 1 diagnostic cell, 6 total), **533/533 SUnit pass** across all 4 repositories, and **3-target IR verification** (`x86_64`, `aarch64`, `wasm64`).

---

## 1. Environment & Pinned Commit Hashes

| Component / Repository | Pinned Version / Commit |
|---|---|
| `pharo-vm` | `5d5bd49c6` (+ unstaged M6 fixes) |
| `llvm.st` | `02d1ace` (+ unstaged M6 `extB`-on-234 eligibility update) |
| `fzf.st` | `d31bf75` (+ unstaged M6 pragmas on 7 methods) |
| `modern-morphic.st` | `93f35ad` (+ unstaged M6 pragmas on 5 methods) |
| `simdcsv.st` | `e95d735` (+ unstaged M6 pragmas on 4 methods) |
| `RTree` | `a875929` (+ unstaged M6 pragmas on 3 methods) |
| Base Image | Pharo 15 (`Pharo15.0-64bit-4e572fe.sources`, stock Pharo 15) |
| Host OS / CPU | Linux `6.8.0-139-generic` x86-64, Dual-Socket Intel Xeon Gold 6238R @ 2.20 GHz (56C/112T, AVX-512) |
| Native LLVM Toolchain | LLVM/Clang `23.1.7` (`/home/mnocentini/.local/opt/llvm-23.1.7/bin`) |
| WebAssembly Toolchain | Emscripten `6.0.10` (`d6c521a7`), Node.js `v25.2.1` |
| Profile Artifact | `src/llvmir/profiles/aot_batteries_m6.json` (**179 / 512** slots: 161 core + 18 real-world `<llvmAot>`) |
| Benchmark Harness | `src/llvmir/tools/m6_real_world_bench.py --warmup 1 --iterations 7 --corpus-size 33000 --stats` (median + IQR, strict output-digest parity) |

**Binary Size Delta (Core 161 AOT vs Batteries M6 179 AOT + 14 Specialized Variants):**
- Native `libPharoVMCore.so`: `3.2 MiB` (baseline core) -> `3.6 MiB` (`native_auto_aot`, +0.4 MiB) -> `4.7 MiB` (`native_annotated`, +1.5 MiB for 18 methods + 14 specialized/unrolled `v1` clones).
- WebAssembly `pharo.wasm`: `22 MiB` (`wasm_baseline`) -> `24 MiB` (`wasm_annotated`, +2.0 MiB).

---

## 2. Executive Summary

Milestone M6 dogfooded the end-to-end `llvm.st` + Pass 3 Offline AOT + Pass 2 Hybrid JIT pipeline on **19 real-world hot methods** across four independent production Pharo repositories (`fzf.st`, `modern-morphic.st`, `simdcsv.st`, `RTree`), producing three major outcomes:

### 2.1 Two Real VM / Compiler Bugs Caught & Fixed by Real-World Dogfooding
1. **Hybrid JIT+AOT Stale `jitOutEntry` & `@llvmir_aot_e0_*` `%tos` Forwarding (Lane 2):**
   - Running real-world `<llvmAot>` methods under Hybrid `stack-llvm-jit-aot` exposed a stale `st->jitOutEntry` pointer persisting across AOT bailouts, plus `@llvmir_aot_e0_*` forwarding `%tos` instead of `i64 0` as `depth_pc` into `@llvmir_aot_exec_e0`.
   - **Fix:** Clear `st->jitOutEntry` to `null` at `@llvmir_aot_exec_e0` entry and in every Pass 1 thunk consuming `OFF_JIT_OUTENT`, zero `st->out_tos = 0` in `llvmir_rt_aot_tierup_jit`, and pass literal `i64 0` in `@llvmir_aot_e0_*` (`src/llvmir/src/runtime_bridge.inc`, `src/llvmir/tools/lower_pass1.py`, `src/llvmir/tools/lower_pass3_aot.py`).
2. **Pass 3 AOT Opcode `231` (`pushNewArrayWith:` `popIntoArray > 127`) Merge-Block Stack-Depth Corruption (Lane 3):**
   - Running `m6_real_world_bench.py` on `native_annotated` caught a `SmallInteger(Object)>>doesNotUnderstand: 'first'` triggered once Pass 3 AOT entered `FzfAlgorithm>>calculateScore:...` (Pass 1 and Pass 2 JIT executed the brace-array bytecode correctly), which ends with brace-array return `^ { score. pos }` (`[72, 229, 12, 231, 130, 92]`).
   - **Root Cause:** In `bc_push_new_array` (`canonical.ll`), when `n_arr > 127` (`popIntoArray = true`, popping `k = n_arr & 127` elements), the live branch `%11 -> %16 -> %18 -> %28 -> %38` executes `vm_stack_drop_dyn(k)` (dropping stack depth from `2` to `0`) in 4 BFS hops, while the *dead* `n_arr <= 127` branch `%11 -> %29 -> %38` skips `vm_stack_drop_dyn` and reaches merge block `%38` in only 2 BFS hops. The single-visit BFS in `lower_pass3_aot.py` locked `block_in_depth['38'] = 2` from the dead branch, storing the newly allocated 2-element `Array` into `%stk.2` instead of `%stk.0`, leaving `score` (`SmallInteger`) in `%stk.0` for `returnTop`! This silently affected 3 of the 18 M6 real-world methods (`calculateScore:`, `fuzzyMatchV2Phase2:`, `renderCornerCoverageFallbackSize:`).
   - **Fix:** In `src/llvmir/tools/lower_pass3_aot.py`, allow the live post-drop depth (`cur_d < block_in_depth[s]`) to overwrite and re-propagate at merge blocks when `op == 231 and ins.raw_bytes[-1] > 127`, and raise a compile-time `ValueError` if any other opcode exhibits conflicting intra-bytecode merge depths. Added regression test `test_push_new_array_pop_into_array_stack_depth` in `src/llvmir/tools/test_m4_aot_spec.py` (13/13 pass; 8/8 post-fix stability runs pass; all 6 benchmark cells achieve 100% output-digest parity).

### 2.2 Honest Empirical Performance Summary
- **WebAssembly (`WASM_LLVM_IR_AOT=ON`, Pass 3 AOT vs Pass 1 `br_table` Interpreter):**
  - Clear wins well above Wasm's 1 ms timer quantization on SmallInteger-dominated kernels: **`1.91x`** on `RTPackedTreeCollection>>hilbertX:y:` (`42 -> 22 ms`) and `RTreeCollection>>hilbertX:y:order:` (`42 -> 22 ms`), and **`1.28x`** on `ModernCairoStamps>>premultipliedWordAlpha:...` (`23 -> 18 ms`). Smaller directional gains on `SimdCSVNumbers>>integerFrom:` (`23 -> 21 ms`, `1.10x`), `SimdCSVSmalltalk>>integer` (`12 -> 11 ms`, `1.09x`), and end-to-end `app_rtree` (`36 -> 33 ms`, `1.09x`) are within or near 1 ms clock quantization / IQR.
  - Workloads dominated by non-special-selector byte/word indexing (`#byteAt:`, `#basicAt:`, `#at:` on `Bitmap`) saw **`0.84x–1.00x`** on Wasm because Pass 3 AOT emitted **1,166,875 C runtime `prim_stay` calls** (`LLVMIR_AOT_STATS=1`) for those sends.
- **Native x86-64 (`stack-llvm-jit-aot`, Hybrid Pass 2 JIT + Pass 3 AOT):**
  - **Crucial Architectural Finding:** `lower_pass3_aot.py:9615–9629` unconditionally sets `mflags |= 2` (`has_m4b_hints`) on every method with `specializations` or `aot_unroll`, and `jit_pass2.inc:3081` declines Pass 2 JIT compilation whenever `(flags & 2) != 0`. Consequently, **`native_annotated` pinned all 18 real-world methods in Pass 3 AOT**, while **`native_auto_aot` (hints stripped, which also clears `flags & 2`) promoted them to Pass 2 Copy-and-Patch JIT after 32 calls**.
  - Because Pass 2 JIT has inline monomorphic PIC + inline primitive fast paths for `#byteAt:`, `#basicAt:`, `#bitXor:`, `#at:`/`#at:put:` on `Bitmap`/`WordArray` local temps & instVars, `#min:`, `#max:`, `#sqrt`, and `#between:and:`, whereas Pass 3 AOT routed all of them through C runtime `@llvmir_aot_send` -> `prim_stay` (**2,354,128 C calls** in `native_annotated` vs **2,318** in `native_auto_aot` — a **1,015x** increase!), pinning prim-heavy methods to Pass 3 AOT made `native_annotated` **`0.18x–0.93x`** vs `native_baseline` / `native_auto_aot` on all Native workloads/kernels except `kern_rt_gridKeysFor` (`1.01x`, `4.04 -> 3.98 ms`). (Note: because `native_auto_aot` clears both specialization/unroll hints and `flags & 2` together, attributing the regressions primarily to `flags & 2` pinning is a mechanistic inference backed by `lower_pass3_aot.py:9615–9629`, `jit_pass2.inc:3081`, and the `1,015x` `prim_stay` jump; an isolated bit-2-off ablation is tracked in M7 P2.)
  - **Diagnostic `native_inline_jit` cell** (stock curated-AOT VM on the `llvm.st`-compiled image; note that `native_baseline` already loads the annotated 4-repo sources without `llvm.st`, so `<llvmJit: #eager>` is active in both `native_baseline` and `native_inline_jit` while `<llvmInlineSelf:>` expansion is isolated to `native_inline_jit`): results are mixed — modest gains on `kern_csv_integerFrom` (**`1.09x`**, `3.11 -> 2.85 ms`), `kern_mm_cornerCov` (**`1.07x`**, `24.27 -> 22.70 ms`), `app_modern_morphic` (**`1.06x`**, `43.13 -> 40.66 ms`), `app_simdcsv` (`1.02x`, `4.71 -> 4.64 ms`), and `kern_fzf_asciiBounds` (`1.01x`, `3.69 -> 3.65 ms`), offset by slight regressions on `kern_fzf_calcScore` (`0.94x`, `2.54 -> 2.70 ms`), `kern_rt_gridKeysFor` (`0.87x`, `4.04 -> 4.67 ms`, whose bytecode doubled `131 -> 275 B`), `kern_fzf_isPureAscii` (`0.82x`, `2.55 -> 3.10 ms`, noisy IQR `0.43 ms`), and `kern_rt_hilbertOrder` (`0.80x`, `7.21 -> 9.01 ms`, high IQR `1.73 ms`).

---

## 3. Complete 19-Method Annotation Inventory

> **Load-Order & `#unchecked` Inlining Notes:**
> - When Tonel/Monticello loads a package alphabetically, 4 of the 5 `<llvmInlineSelf:>` callers (`calculateScore:`, `integerFrom:`, `integer`, `scan`) are compiled before their callee or helper exists and require a post-load `LLVMCompiler inlineSelfAnnotatedMethods do: [ :m | m methodClass recompile: m selector ]` pass to materialize inlining (see M7 Item #7).
> - All 4 classes hosting `<llvmInlineSelf: ... mode: #unchecked>` (`FzfAlgorithm`, `SimdCSVSmalltalk`, `SimdCSVNumbers`, `RTGridCollection`) are leaf classes with **zero subclasses** in their respective repositories, so `#unchecked` cannot silently misdispatch a subclass override today. However, because `llvm.st` does not yet track caller→callee dependencies, editing an inlined callee later leaves stale inlined bytecode in its caller until recompiled (tracked under M7 P7).

| # | Repo | `Class>>#selector` | Pragmas | Vanilla BC | Annotated BC | AOT Eligible | Specialized `v1` Types | AOT IR Sends (`v0` / `v1`) |
|---|---|---|---|---:|---:|---|---|---|
| 1 | `fzf.st` | `FzfAlgorithm>>#asciiFuzzyBoundsFor:pattern:caseSensitive:normalize:` | `<llvmAot>`, `<llvmAotType: #input/#pattern as: #ByteString>`, `<llvmAotUnroll: 4>` | 284 | 284 | Yes | `arg0,1: ByteString`, `unroll=4` | 14 / 12 |
| 2 | `fzf.st` | `FzfAlgorithm>>#calculateScore:pattern:start:end:caseSensitive:normalize:withPositions:` | `<llvmInlineSelf: #(lowercaseCodePoint:) mode: #unchecked>`, `<llvmAot>`, `<llvmAotType: #text/#pattern as: #ByteString; #sidx/#eidx as: #SmallInteger>`, `<llvmAotUnroll: 4>` | 256 | **291** (+35) | Yes | `arg0,1: ByteString; arg2,3: SmallInteger`, `unroll=4` | 20 / 16 |
| 3 | `fzf.st` | `FzfAlgorithm>>#fuzzyMatchV2:pattern:caseSensitive:normalize:forward:withPositions:slab:` | `<llvmAot>`, `<llvmAotType: #text/#pattern as: #ByteString>` | 209 | 209 | Yes | `arg0,1: ByteString` | 27 / 22 |
| 4 | `fzf.st` | `FzfAlgorithm>>#fuzzyMatchV2MatrixAndBacktracePattern:h0:c0:b:f:t:firstIdx:lastIdx:forward:withPositions:slab:` | `<llvmJit: #eager>` | 514 | 514 | **No** (`514 > 512` byte cap) | N/A (Pass 2 JIT eager) | N/A |
| 5 | `fzf.st` | `FzfAlgorithm>>#fuzzyMatchV2Phase2:pattern:firstIdx:maxIdx:caseSensitive:normalize:forward:withPositions:slab:` | `<llvmAot>`, `<llvmAotType: #text/#pattern as: #ByteString>` | 495 | 495 | Yes | `arg0,1: ByteString` | 37 / 33 |
| 6 | `fzf.st` | `FzfNormalizer class>>#isPureAscii:` | `<llvmAot>`, `<llvmAotType: #aString as: #ByteString>`, `<llvmAotUnroll: 4>` | 67 | 67 | Yes | `arg0: ByteString`, `unroll=4` | 6 / 3 |
| 7 | `fzf.st` | `FzfTopKHeap>>#siftDown:` | `<llvmAot>`, `<llvmAotType: #startIdx as: #SmallInteger>`, `<llvmJit: #eager>` | 95 | 95 | Yes | `arg0: SmallInteger` | 9 / 9 |
| 8 | `modern-morphic.st` | `ModernCairoStamps class>>#premultipliedWordAlpha:red:green:blue:` | `<llvmAot>`, `<llvmAotType: #a/#r/#g/#b as: #SmallInteger>` | 73 | 73 | Yes | `arg0..3: SmallInteger` | 3 / 3 |
| 9 | `modern-morphic.st` | `ModernCairoStamps class>>#renderCornerCoverageFallbackSize:cornerIndex:borderWidth:` | `<llvmAot>`, `<llvmAotType: #m/#cornerIndex/#bw as: #SmallInteger>`, `<llvmAotUnroll: 4>` | 402 | 402 | Yes | `arg0..2: SmallInteger`, `unroll=4` | 13 / 13 |
| 10 | `modern-morphic.st` | `ModernCairoStamps class>>#segmentDistanceX:y:x1:y1:x2:y2:` | `<llvmAot>`, `<llvmAotType: #px/#py/#x1/#y1/#x2/#y2 as: #SmallFloat64>` | 76 | 76 | Yes | `arg0..5: SmallFloat64` | 5 / 5 |
| 11 | `modern-morphic.st` | `ModernCairoStamps class>>#unpremultiplyForm:` | `<llvmAot>`, `<llvmAotUnroll: 4>` | 133 | 133 | Yes | `aot_unroll=4` (`v0` only) | 12 / — |
| 12 | `modern-morphic.st` | `ModernCornerRounder class>>#blendCornerUnder:over:outerAlphas:borderAlphas:borderColor:size:` | `<llvmAot>`, `<llvmAotType: #outerAlphas as: #ByteArray; #m as: #SmallInteger>`, `<llvmAotUnroll: 4>` | 374 | 374 | Yes | `arg2: ByteArray; arg5: SmallInteger`, `unroll=4` | 26 / 25 |
| 13 | `simdcsv.st` | `SimdCSVNumbers class>>#integerFrom:` | `<llvmInlineSelf: #(maxIntegerDigits) mode: #unchecked>`, `<llvmAot>`, `<llvmAotType: #aString as: #ByteString>`, `<llvmAotUnroll: 4>` | 162 | **161** (-1) | Yes | `arg0: ByteString`, `unroll=4` | 7 / 7 |
| 14 | `simdcsv.st` | `SimdCSVSmalltalk>>#decodeUTF8:from:to:` | `<llvmAot>`, `<llvmAotType: #start/#stop as: #SmallInteger>`, `<llvmAotUnroll: 4>` | 244 | 244 | Yes | `arg1,2: SmallInteger`, `unroll=4` | 6 / 6 |
| 15 | `simdcsv.st` | `SimdCSVSmalltalk>>#integer` | `<llvmInlineSelf: #(isBlank:) mode: #unchecked>`, `<llvmAot>`, `<llvmAotUnroll: 4>` | 161 | **181** (+20) | Yes | `aot_unroll=4` (`v0` only) | 6 / — |
| 16 | `simdcsv.st` | `SimdCSVSmalltalk>>#scan` | `<llvmInlineSelf: #(after: waitsForMoreAt:unit:) mode: #unchecked>`, `<llvmAot>`, `<llvmAotUnroll: 4>` | 263 | **378** (+115) | Yes | `aot_unroll=4` (`v0` only) | 17 / — |
| 17 | `RTree` | `RTGridCollection>>#keysFor:` | `<llvmInlineSelf: #(cellX: cellY:) mode: #unchecked>`, `<llvmAot>`, `<llvmAotUnroll: 4>` | 131 | **275** (+144) | Yes | `aot_unroll=4` (`v0` only) | 15 / — |
| 18 | `RTree` | `RTPackedTreeCollection>>#hilbertX:y:` | `<llvmAot>`, `<llvmAotType: #xIn/#yIn as: #SmallInteger>`, `<llvmAotUnroll: 4>` | 88 | 88 | Yes | `arg0,1: SmallInteger`, `unroll=4` | **1 / 1** (`#bitXor:`) |
| 19 | `RTree` | `RTreeCollection>>#hilbertX:y:order:` | `<llvmAot>`, `<llvmAotType: #xIn/#yIn/#anInteger as: #SmallInteger>`, `<llvmAotUnroll: 4>` | 100 | 100 | Yes | `arg0..2: SmallInteger`, `unroll=4` | **1 / 1** (`#bitXor:`) |

---

## 4. Profile Verification & 3-Target Lowering Gates

- **Profile Extraction:** `src/llvmir/tools/extract_aot_profile.py --merge-profile src/llvmir/profiles/aot_core_profile.json --pragmas-only` produced `src/llvmir/profiles/aot_batteries_m6.json` with **179 unique methods** (`161` core + `18` real-world `<llvmAot>`, `179/512` table slots).
- **Drift Audit (`check_aot_profile_drift.py --check-pragmas`):**
  - `[p15-m6] static curated AOT match: 134/134 (100.00%) | unique_keys=118 | drifted/new: 0`
  - `[p15-m6] pragma AOT match: 18/18 (100.00%) | target=all | drifted/new: 0 | rejected: 0`
- **3-Target Pass 3 AOT Lowering & IR Verification (`lower_pass3_aot.py` + `verify_ir.py --mode pass3-aot` + LLVM 23.1.7 `opt -passes=verify`):**
  - `x86_64` (`--os linux --with-jit`): **PASS** (`aot_fns=179, epoch_helpers_ok=2, safepoint_blocks=79, aot_events_calls=76, aot_table_entries=179`, `opt -passes=verify` exit 0)
  - `aarch64` (`--os linux`): **PASS** (`aot_fns=179, epoch_helpers_ok=2, safepoint_blocks=79, aot_events_calls=76, aot_table_entries=179`, `opt -passes=verify` exit 0)
  - `wasm64` (`--os emscripten --address32`): **PASS** (`heartbeat_refs=166, heartbeat_loads=83, aot_fns=179, epoch_helpers_ok=2, safepoint_blocks=79, aot_events_calls=76, aot_table_entries=179`, `opt -passes=verify` exit 0)
- **Unit Test Gates:** `test_m4_aot_spec.py` (**13/13 OK**, including new op-231 regression test), `test_m5_aot_vectorize.py` (**2/2 OK**).

---

## 5. End-to-End Real-World App Benchmarks

Shared deterministic corpus: **33,000 real Pharo 15 symbols** for `app_fzf` (5 queries: `'ordcol'`, `'stream'`, `'collect:'`, `'Morph'`, `'json'`, `topK: 50`, cache cleared per query). All numbers are **median ms (IQR ms)** over 7 timed iterations after 1 warmup iteration (note: Wasm timings have 1 ms clock quantization). Parity column shows the 16-hex prefix of the SHA-256 over each workload's deterministic Smalltalk FNV-32 / summary digest (`app_fzf`: top-50 scores, indices & match counts; `app_modern_morphic`: blended/unpremultiplied/coverage pixel checksums; `app_simdcsv`: scan field/record/number/UTF-8 checksums; `app_rtree`: Hilbert & spatial query/grid key checksums).

**Cell Definitions (5 primary cells + 1 diagnostic cell, 6 total):**
- `native_baseline` / `wasm_baseline`: Stock curated core AOT VM (161 slots) on the **vanilla image** (the 4 annotated repos loaded *without* `llvm.st`, so `<llvmInlineSelf:>` is not expanded, while `<llvmJit: #eager>` pragmas are already present in the source methods and recognized by Pass 2 JIT).
- `native_auto_aot`: Relinked Hybrid VM with an auto-AOT profile (161 core + 18 real-world `<llvmAot>` with `specializations` and `aot_unroll` stripped — which also clears `flags & 2`) on the vanilla image.
- `native_inline_jit` *(diagnostic)*: Stock curated core AOT VM on the `llvm.st`-compiled image (isolating `<llvmInlineSelf:>` expansion on Pass 2 JIT without `flags & 2` AOT pinning).
- `native_annotated` / `wasm_annotated`: Relinked VM with full `src/llvmir/profiles/aot_batteries_m6.json` (179 slots) on the `llvm.st`-compiled image.

| Workload | `native_baseline` (ms) | `native_auto_aot` (ms) | Auto vs Base | `native_inline_jit`* (ms) | InlineJIT vs Base | `native_annotated` (ms) | Ann vs Base | `wasm_baseline` (ms) | `wasm_annotated` (ms) | Wasm Ann vs Base | Output Digest (6/6) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| `app_fzf` | 75.26 (0.56) | 75.13 (0.28) | 1.00x | 75.17 (0.32) | 1.00x | 158.08 (0.68) | 0.48x | 303.00 (2.00) | 308.00 (2.00) | 0.98x | `8166dbfce288a637` (OK) |
| `app_modern_morphic` | 43.13 (2.59) | 40.70 (0.17) | 1.06x | 40.66 (1.18) | 1.06x | 51.86 (0.45) | 0.83x | 82.00 (1.00) | 94.00 (13.00) | 0.87x | `9fad1b89b5d60130` (OK) |
| `app_simdcsv` | 4.71 (0.23) | 4.70 (1.16) | 1.00x | 4.64 (0.04) | **1.02x** | 12.50 (0.69) | 0.38x | 24.00 (1.00) | 24.00 (1.00) | 1.00x | `8f4170f25a6dd2bd` (OK) |
| `app_rtree` | 10.51 (0.24) | 10.32 (0.15) | 1.02x | 10.64 (0.05) | 0.99x | 11.28 (0.43) | 0.93x | 36.00 (1.00) | **33.00 (1.00)** | 1.09x | `f0e50e98e85f6d21` (OK) |

*\*`native_inline_jit` isolates `<llvmInlineSelf:>` expansion on Pass 2 JIT (stock curated-AOT VM on the `llvm.st`-compiled image).*

---

## 6. Per-Method Isolated Kernel Benchmarks & AOT/JIT Dispatch Telemetry

### 6.1 Isolated Kernel Timings (Median ms, IQR ms, 7 Timed Iterations)

| Kernel | Target Method(s) | `native_baseline` | `native_auto_aot` | `native_inline_jit` | `native_annotated` | `wasm_baseline` | `wasm_annotated` | Wasm Speedup | Output Digest |
|---|---|---:|---:|---:|---:|---:|---:|---:|---|
| `kern_fzf_isPureAscii` | `FzfNormalizer>>#isPureAscii:` | 2.55 (0.25) | 2.71 (0.07) | 3.10 (0.43) | 13.25 (0.16) `0.19x` | 16.00 (1.00) | 19.00 (0.00) | 0.84x | `876c9b16254e157d` |
| `kern_fzf_asciiBounds` | `FzfAlgorithm>>#asciiFuzzyBoundsFor:...` | 3.69 (0.06) | 3.73 (0.12) | 3.65 (0.04) | 10.62 (0.15) `0.35x` | 15.00 (0.00) | 15.00 (1.00) | 1.00x | `d146f0489a920009` |
| `kern_fzf_calcScore` | `FzfAlgorithm>>#calculateScore:...` | 2.54 (0.08) | 2.63 (0.01) | 2.70 (0.03) | 7.92 (0.04) `0.32x` | 18.00 (0.00) | 18.00 (1.00) | 1.00x | `57b5bb1d24f0509f` |
| `kern_fzf_matchV2` | `fuzzyMatchV2:` + `Phase2` + `MatrixAndBacktrace` | 2.38 (0.06) | 2.43 (0.02) | 2.38 (0.06) | 5.49 (0.07) `0.43x` | 12.00 (0.00) | 12.00 (0.00) | 1.00x | `09d61c893876f502` |
| `kern_fzf_siftDown` | `FzfTopKHeap>>#siftDown:` | 3.33 (0.06) | 3.38 (0.05) | 3.39 (0.04) | 4.58 (0.07) `0.73x` | 18.00 (1.00) | 18.00 (1.00) | 1.00x | `5061e309b3ae7e36` |
| `kern_mm_premulWord` | `ModernCairoStamps>>#premultipliedWordAlpha:...` | 4.32 (0.03) | 4.65 (0.06) | 4.33 (0.04) | 5.21 (0.09) `0.83x` | 23.00 (1.00) | **18.00 (1.00)** | **1.28x** | `8b8bd64910710119` |
| `kern_mm_segDist` | `ModernCairoStamps>>#segmentDistanceX:...` | 9.76 (0.23) | 9.99 (2.75) | 9.82 (0.08) | 11.14 (0.09) `0.88x` | 20.00 (1.00) | 20.00 (1.00) | 1.00x | `d700a97043bec9f9` |
| `kern_mm_unpremul` | `ModernCairoStamps>>#unpremultiplyForm:` | 7.13 (0.04) | 7.11 (0.09) | 7.22 (0.09) | 17.56 (0.12) `0.41x` | 26.00 (1.00) | 27.00 (1.00) | 0.96x | `6e891c650b7aacc9` |
| `kern_mm_cornerCov` | `ModernCairoStamps>>#renderCornerCoverageFallbackSize:...` | 24.27 (0.26) | 22.96 (0.06) | 22.70 (0.19) | 26.78 (0.28) `0.91x` | 44.00 (0.00) | 45.00 (1.00) | 0.98x | `5fd952758f46175c` |
| `kern_mm_blendCorner` | `ModernCornerRounder>>#blendCornerUnder:...` | 1.44 (0.05) | 1.39 (0.03) | 1.45 (0.01) | 5.73 (0.02) `0.25x` | 5.00 (0.00) | 5.00 (0.00) | 1.00x | `97cd020d87788d6c` |
| `kern_csv_integerFrom` | `SimdCSVNumbers>>#integerFrom:` | 3.11 (0.08) | 3.12 (0.05) | **2.85 (0.02)** | 13.78 (0.06) `0.23x` | 23.00 (1.00) | 21.00 (0.00) | 1.10x* | `74314985e165f235` |
| `kern_csv_decodeUTF8` | `SimdCSVSmalltalk>>#decodeUTF8:from:to:` | 9.62 (0.16) | 9.53 (0.03) | 9.86 (0.11) | 18.93 (0.15) `0.51x` | 36.00 (0.00) | 36.00 (1.00) | 1.00x | `82d7a8ba38ff5288` |
| `kern_csv_scan` | `SimdCSVSmalltalk>>#scan` | 3.13 (0.03) | 3.14 (0.07) | 3.13 (0.05) | 17.42 (0.12) `0.18x` | 20.00 (1.00) | 23.00 (1.00) | 0.87x | `f3daef637fd13789` |
| `kern_csv_integer` | `SimdCSVSmalltalk>>#integer` | 2.02 (0.03) | 2.08 (0.06) | 1.99 (0.04) | 6.76 (0.07) `0.30x` | 12.00 (1.00) | 11.00 (1.00) | 1.09x* | `2993a4e76a68d705` |
| `kern_rt_hilbert16` | `RTPackedTreeCollection>>#hilbertX:y:` | 8.60 (1.05) | 8.50 (0.18) | 8.73 (0.07) | 13.45 (0.11) `0.64x` | 42.00 (2.00) | **22.00 (0.00)** | **1.91x** | `9dc8b85a70060c2a` |
| `kern_rt_hilbertOrder` | `RTreeCollection>>#hilbertX:y:order:` | 7.21 (0.09) | 7.30 (0.15) | 9.01 (1.73) | 13.91 (0.89) `0.52x` | 42.00 (1.00) | **22.00 (0.00)** | **1.91x** | `9dc8b85a70060c2a` |
| `kern_rt_gridKeysFor` | `RTGridCollection>>#keysFor:` | 4.04 (0.08) | 3.99 (0.10) | 4.67 (0.08) | 3.98 (0.06) `1.01x` | 8.00 (1.00) | 8.00 (0.00) | 1.00x | `9034cfc6e24d8438` |

*\*Wasm timings have 1 ms clock resolution; `1.09x–1.10x` (`12 -> 11 ms`, `23 -> 21 ms`) are within or near clock quantization / IQR, whereas `1.91x` and `1.28x` are well above quantization noise.*

### 6.2 Runtime Dispatch Telemetry (`LLVMIR_AOT_STATS=1` + `LLVMIR_JIT_STATS=1`)

Captured on a dedicated 1-iteration pass of the full benchmark suite (`--stats`):

| Cell | AOT Table | AOT Matches | AOT OSR | AOT `prim_stay` | AOT `prim_bail` | JIT Compiled | JIT OSR | JIT `hints(eager)` | Effective Execution Tier of 18 `<llvmAot>` Methods |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| `native_baseline` | 161 | 2,494 | 0 | 904 | 17 | 2,437 | 18,240 | 2 | **Pass 2 JIT** (not in core AOT table) |
| `native_auto_aot` | 179 | 2,615 | 0 | 2,318 | 16 | 2,433 | 19,063 | 2 | **Promoted to Pass 2 JIT** after 32 calls (`flags & 2 == 0`) |
| `native_annotated` | 179 | 2,670 | **51** | **2,354,128** | 16 | 2,426 | 13,966 | 1 | **Pinned in Pass 3 AOT** (`flags & 2 != 0` declines Pass 2 JIT; `siftDown:` stayed on AOT so `eager=1` only fired for `fuzzyMatchV2MatrixAndBacktracePattern:...`) |
| `wasm_baseline` | 161 | 4,500 | 237 | 11,080 | 29 | N/A | N/A | N/A | **Pass 1 Wasm `br_table` Interpreter** |
| `wasm_annotated` | 179 | 6,189 | **1,401** | **1,166,875** | 28 | N/A | N/A | N/A | **Pass 3 Wasm AOT** (with 4-bailout slot demotion to Pass 1) |

**Why `native_annotated` hit 2.35M `prim_stay` vs `wasm_annotated`'s 1.17M:** In Wasm-only AOT (`#elif defined(LLVM_IR_AOT)`, `src/llvmir/src/runtime_bridge.inc:1919, 2998-3003`), Pass 1 initializes `w[13] = -4` and increments it toward `0` on consecutive bailouts; after 4 consecutive bailouts (e.g. methods calling non-AOT helpers such as `fuzzyMatchV2MatrixAndBacktracePattern:` or allocating `Form`/`ByteArray`), Pass 1 skips AOT for that cache slot and runs in the Pass 1 `br_table` interpreter until cache refill/OSR (`osr=1,401`). In Native Hybrid (`#if defined(LLVM_IR_JIT) && defined(LLVM_IR_AOT)`), `flags & 2` keeps `w[13] = 0x80000000 | aidx` permanently pinned in Pass 3 AOT with no bailout demotion, so every call to all 18 methods continues paying C `prim_stay` calls.

**Diagnostic Confirmation on `FzfNormalizer class>>#isPureAscii:` (20,000 calls x 17 chars = 340,000 `byteAt:` calls):**
- `native_auto_aot`: `prim_stay = 1,409` (promoted to Pass 2 JIT after 32 calls -> inline `byteAt:` stencil -> `2.71 ms`).
- `native_annotated`: `prim_stay = 340,914` (pinned in Pass 3 AOT by `flags & 2` -> 340,000 C runtime calls to `llvmir_aot_prim_call` -> `13.25 ms`, `0.19x`).

---

## 7. 4-Repo SUnit & Bailout-Guard Edge Parity Matrix

### 7.1 Full SUnit Suite Verification (Zero Regressions)

| Test Package | Cell A: Vanilla Image + Stock VM | Cell B: `llvm.st` Annotated Image + Stock VM | Cell C: `llvm.st` Annotated Image + M6 Batteries AOT VM |
|---|---|---|---|
| `Fzf-Tests` | **35/35 pass** (0 fail, 0 err, 0 skip) | **35/35 pass** (0 fail, 0 err, 0 skip) | **35/35 pass** (0 fail, 0 err, 0 skip) |
| `ModernMorphic-Tests` | **41/41 pass** (0 fail, 0 err, 0 skip) | **41/41 pass** (0 fail, 0 err, 0 skip) | **41/41 pass** (0 fail, 0 err, 0 skip) |
| `SimdCSV-Tests` | **358/358 executed passed** (0 fail, 0 err; +2 gated skips* = 360 total) | **358/358 executed passed** (0 fail, 0 err; +2 gated skips* = 360 total) | **358/358 executed passed** (0 fail, 0 err; +2 gated skips* = 360 total) |
| `RTree-Tests` | **99/99 pass** (0 fail, 0 err, 0 skip) | **99/99 pass** (0 fail, 0 err, 0 skip) | **99/99 pass** (0 fail, 0 err, 0 skip) |
| **Total (4 Repos)** | **533/533 (100%)** | **533/533 (100%)** | **533/533 (100%)** |

*\*The 2 skipped tests are `SimdCSVSlowTest`, gated on `SIMDCSV_SLOW_TESTS=yes` (100 MB stress / Python `csv` comparison).*

### 7.2 Bailout / Guard Edge Tests (6/6 Cells Identical Output Strings & Digests)

| Edge Test | Exercised Guard / Bailout Path | Status | Digest (16 hex) | Verified Output Summary |
|---|---|---|---|---|
| `edge_fzf_non_ascii` | Latin-1 accented (`'café naïve résumé'`) + `WideString` (`'日本語テスト'`) `ByteString` guard bailout + `FzfNormalizer` folding | **PASS (6/6)** | `8b4371c84d92b1ff` | `true\|false\|false\|cafe naive resume\|#('café:114' 'café naïve résumé:98')\|72:#(1 6 12)` |
| `edge_mm_segment_edges` | Zero-length segment `(0.0,0.0)->(0.0,0.0)` + `SmallInteger` & `Fraction` `(1/2)` `SmallFloat64` guard bailout + alpha clamping (`0`, `255`, `-5`, `300`) | **PASS (6/6)** | `346568fad391b8a5` | `5.0\|5.0\|(3/2)\|0\|4291322930\|0\|4291322930` |
| `edge_csv_overflow_utf8` | 30-digit `LargePositiveInteger` / `LargeNegativeInteger` overflow + `WideString` guard bailout + valid 4-byte UTF-8 (`'héllo 世界 🚀'`) + malformed UTF-8 (`0xFF`, overlong `0xC0 0xAF`, surrogate `0xED 0xA0 0x80`) | **PASS (6/6)** | `59ae0ee2a7b7d1c8` | `999999999999999999999999999999\|LargePositiveInteger\|...\|nil\|nil\|nil` |
| `edge_rtree_hilbert_overflow` | `hilbertX: (1 bitShift: 62) y: 17` (`SmallInteger` arg guard bailout) + `hilbertX:y:order: 31/32` internal `LargePositiveInteger` overflow | **PASS (6/6)** | `95d4f7597be53149` | `939\|1140363655028362418\|16529997710735599026\|LargePositiveInteger` |

---

## 8. Evidence-Ranked M7 Prioritization Table

Ranked strictly by **measured real-world M6 evidence (call counts, time share, and regression severity)** versus engineering effort:

| Priority | M7 Work Item | Empirical Evidence from M6 | Affected M6 Methods (out of 19) | Expected Outcome (Evidence-Backed) | Effort |
|---:|---|---|---|---|---|
| **P1** | **Inline `#byteAt:` / `#basicAt:` / `#basicAt:put:` (prim 60/61) in Pass 3 AOT** | Single largest observed bottleneck: `native_annotated` made **2,354,128** `prim_stay` calls (`wasm_annotated`: **1,166,875**). `isPureAscii:` hit `340,914` `prim_stay` calls (`0.19x` Native, `0.84x` Wasm), `scan` hit `0.18x` Native (`0.87x` Wasm), and `integerFrom:` hit `0.23x` Native because M4 only specialized Sista special selector `op 112` (`#at:`), not normal sends `#byteAt:` / `#basicAt:`. | **7 / 19** (`isPureAscii:`, `asciiFuzzyBoundsFor:`, `fuzzyMatchV2:`, `integerFrom:`, `decodeUTF8:`, `integer`, `scan`) | Eliminates the `>1M` C `prim_stay` calls on Fzf & SimdCSV byte loops (Native & Wasm) and unlocks LLVM loop unrolling / auto-vectorization on byte scans | **Low–Medium** (literal-selector pattern match in `lower_pass3_aot.py` + `g_aot_fast_flags` epoch guard) |
| **P2** | **Cost-Aware Hybrid AOT-Pinning (`flags & 2` heuristic in `lower_pass3_aot.py`)** | `lower_pass3_aot.py:9615–9629` unconditionally sets `flags |= 2` on all M4/M5-hinted methods, forcing `jit_pass2.inc:3081` to decline Pass 2 JIT even when the AOT loop body still has hot `@llvmir_aot_send` calls — strongly implicated as the primary driver of the Native `native_annotated` regressions (`app_fzf` `0.48x`, `app_simdcsv` `0.38x`; first step is a direct bit-2-off ablation). | **All 18** `<llvmAot>` methods on Native Hybrid VM | Restores a `>=1.00x` Native Hybrid floor for send-heavy methods while keeping truly send-free specialized AOT loops pinned in Pass 3 AOT | **Low** (~20 lines in `lower_pass3_aot.py`: only set `flags |= 2` when specialized loop back-edge body has 0 un-inlined `@llvmir_aot_send` calls) |
| **P3** | **Inline `#bitXor:` / `#bitShift:` + SmallInteger/Float Utility Sends (`#min:`, `#max:`, `#between:and:`, `#sqrt`, `#squared`, `#asFloat`) in Pass 3 AOT** | `hilbertX:y:` and `hilbertX:y:order:` each have literally **1 send (`#bitXor:`)** inside their 16-iteration loop (already `1.91x` Wasm, `0.52x–0.64x` Native because of that single C call per iter). `premultipliedWordAlpha:` has only 3 `#min:` sends (`1.28x` Wasm). `segmentDistanceX:` has only `#sqrt`/`#squared`/`#min:`/`#max:` (5 sends). | **9 / 19** (`hilbertX:y:`, `hilbertX:y:order:`, `premultipliedWordAlpha:`, `segmentDistanceX:`, `renderCornerCoverageFallbackSize:`, `integerFrom:`, `decodeUTF8:`, `integer`, `calculateScore:`) | Turns Hilbert, SDF, and pixel-packing kernels into zero-send pure LLVM IR loops on both Native and Wasm | **Low–Medium** (small selector-verified inline LLVM IR templates in `lower_pass3_aot.py`) |
| **P4** | **Local-Temp & InstVar Array/Container Typing + `#Bitmap` (32-bit `WordArray`) Pixel Ops** | `blendCornerUnder:` (`0.25x` Native) and `unpremultiplyForm:` (`0.41x` Native) read/write pixels through local temps (`underBits := underForm bits`, `outBits := out bits` — `Bitmap` class, 32-bit word format). `SimdCSVSmalltalk>>scan`/`integer` read from instVar `source` (`ByteArray`/`ByteString`). M4 `<llvmAotType:as:>` only accepts method parameters and lacks `#Bitmap`. | **5 / 19** (`blendCornerUnder:`, `unpremultiplyForm:`, `scan`, `integer`, `siftDown:`) | Removes C primitive calls from ModernMorphic pixel loops and SimdCSV instVar loops; enables LLVM SIMD on 32-bit `Bitmap` pixel blending | **Medium** (extend `spec_types` to instVar slots & hoisted guard-on-load temps + add `#Bitmap` format 10 class-index slot) |
| **P5** | **Raise Pass 3 AOT Bytecode Cap from 512 to 1,024 Bytes** | `FzfAlgorithm>>fuzzyMatchV2MatrixAndBacktracePattern:...` — the hottest Smith-Waterman DP inner loop in `fzf.st` — is **514 bytes**, rejected from Pass 3 AOT by **2 bytes** (`514 > 512`), forcing Pass 1 interpreter execution on Wasm. | **1 / 19** (the hottest DP kernel in `fzf.st`, plus future `<llvmInlineSelf:>`-expanded methods near 400–500 B) | Unlocks full Smith-Waterman DP AOT on Wasm + headroom for `<llvmInlineSelf:>` inlining without breaching the cap | **Low** (bump `LLVMIR_AOT_MAX_BC` / `LLVMAOTEligibility maxBytecodeLength` to `1024`) |
| **P6** | **Early-Exit & `whileTrue:` Loop Unrolling / Vectorization Support** | Most real-world loops in `fzf.st`, `simdcsv.st`, and `RTree` are `whileTrue:` state machines (`scan`, `decodeUTF8:`, `hilbertX:y:`) or early-return `to:do:` loops (`isPureAscii:`, `asciiFuzzyBoundsFor:`, `integerFrom:`), which LLVM's loop vectorizer declines unless exit-count / no-alias guards are hoisted out of the loop. | **10 / 19** real-world loops | Unlocks SIMD128 / AVX2 auto-vectorization on real scanning & pixel loops (beyond synthetic M5 counted loops) | **High** (loop-nest canonicalization + hoisted bounds/alias checks before loop header) |
| **P7** | **Post-Load & Callee-Edit `<llvmInlineSelf:>` Recompile Tracking in `llvm.st`** | Tonel loads methods alphabetically; 4 of 5 `<llvmInlineSelf:>` callers (`calculateScore:`, `integerFrom:`, `integer`, `scan`) compiled before their callees existed and silently skipped inlining until manually recompiled post-load (`bc`: `256->291`, `162->161`, `161->181`, `263->378`). Conversely, editing an inlined callee later leaves stale inlined bytecode in `#unchecked` callers until recompiled. | **4 / 5** `<llvmInlineSelf:>` methods on initial Metacello/Tonel load (and all 5 on subsequent callee edits) | Prevents both silent post-load inlining misses and stale inlined copies after live edits | **Low** (add `LLVMCompiler recompileInlineSelfMethods` + `MethodAdded`/`MethodModified` callee-dependency recompile hook) |
