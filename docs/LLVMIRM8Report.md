# Milestone M8 Empirical Report: 1,024 B AOT Cap, `IntegerArray` Layer A, P2 Pinning Refinements, Auto-Recompiling `<llvmInlineSelf:>` & CI Gates

> **Status:** Verified across Native Linux x86-64 (`stack-llvm-jit-aot`) and WebAssembly (`WASM_LLVM_IR_AOT=ON`, Node.js `v25.2.1`) on a **unified Core image corpus** across all 6 cells, with **100% 6/6 output-digest parity** (4 apps + 17 kernels + 4 bailout/guard edges = **25/25**), **zero end-to-end Native or WebAssembly app regressions** under default `LLVMIR_AOT_PIN=auto`, **982/982 parameterized 4-repo SUnit pass** (976 executed + 6 gated skips: 2 font, 4 slow; `0` failures, `0` errors) under both `LLVMIR_AOT_PIN=auto` and `LLVMIR_AOT_PIN=m6` (plus `SimdCSVNumbersTest>>#testSmallIntegerBoundaries` verified at `359` passed + `2` slow-gated skips = `361` headless `SimdCSV-Tests`), **110/110 Python/IR verification & unit tests**, **100/100 `llvm.st` SUnit pass tested on Pharo 12 and Pharo 15** (with verified zero-warning automatic `<llvmInlineSelf:>` materialization on alphabetical Tonel load), **4-target Pass 3 AOT `opt -O3` + `llc -O3 -filetype=obj` codegen verification** (`x86_64/linux`, `aarch64/linux`, `wasm64/emscripten`, `aarch64/darwin`), and **CI gates wired into `.github/workflows/build.yml`** (Linux & macOS arm64).

---

## 1. Environment, Pinned Commits, Command Line & Binary Size Delta

### 1.1 Environment & Pinned Repositories

> **Unstaged Working-Tree Note:** All Milestone M8 changes across the four modified repositories (`pharo-vm`, `llvm.st`, `fzf.st`, `simdcsv.st`) are intentionally left **unstaged** pending user review and commit approval.

| Component / Repository | Pinned Version / Commit |
|---|---|
| `pharo-vm` | `b91464df5` (+ unstaged M8a/M8c changes: 1,024 B cap, `IntegerArray` prim 165/166 Layer A, P2 refinements w/ `AOT_PIN_MAX_BC_LEN = 256`, tightened `rel_pc >= llvmir_aot_max_bclen` OSR bound, 180-slot `aot_batteries_m6.json`, `.github/workflows/build.yml` CI `opt -O3`/`llc -O3` gates) |
| `llvm.st` | `9bf2778` (+ unstaged M8b changes: pending-dependency auto-recompilation & callee-edit tracking for `<llvmInlineSelf:>`) |
| `fzf.st` | `d225764` (+ unstaged M8a `<llvmAot>` + `<llvmAotType: #pattern as: #ByteString>` on `fuzzyMatchV2MatrixAndBacktracePattern:...`) |
| `modern-morphic.st` | `29cb8e1` |
| `simdcsv.st` | `dbb27fe` (+ unstaged M8a `<llvmInlineSelf: #( maxIntegerDigits skipBlanksOf: lastNonBlankOf: )>` & `0 - value` in `SimdCSVNumbers class>>#integerFrom:`) |
| `RTree` | `143905e` |
| Base Image | Pharo 15 (`Pharo15.0-64bit-4e572fe.sources`, stock Pharo 15) |
| Host OS / CPU | Linux `6.8.0-139-generic` x86-64, Dual-Socket Intel Xeon Gold 6238R @ 2.20 GHz (56C/112T, AVX-512) |
| Native LLVM Toolchain | LLVM/Clang `23.1.7` (`/home/mnocentini/.local/opt/llvm/bin`) |
| WebAssembly Toolchain | Emscripten `6.0.10` (`d6c521a7`), Node.js `v25.2.1` |
| Profile Artifact | `src/llvmir/profiles/aot_batteries_m6.json` (**180 / 512** slots: 161 core + **19 real-world `<llvmAot>`** with `known_send_literals`) |

### 1.2 Benchmark Invocation & Baseline Note

```bash
# Note: Milestone M9e ported the retired `src/llvmir/tools/m6_real_world_bench.py`
# 1-for-1 to `./scripts/run-m6-bench.sh` (`LLVMM6BenchmarkSuite` in `llvm.st`) with identical CLI flags.
# 4 Native cells (re-measured after Round-1 AOT_PIN_MAX_BC_LEN=256 & OSR bound fix):
./scripts/run-m6-bench.sh \
  --warmup 1 --iterations 7 --corpus-size 33000 --stats \
  --cell "native_baseline=build/stack-llvm-jit-aot/build/vm/pharo::/tmp/m8-r1-bench/img-vanilla/Pharo.image" \
  --cell "native_m8=/tmp/m8-r1-bench/vm-native-m8/pharo::/tmp/m8-r1-bench/img-annot/Pharo.image::env=LLVMIR_AOT_PIN=auto" \
  --cell "native_m8_pin_m6=/tmp/m8-r1-bench/vm-native-m8/pharo::/tmp/m8-r1-bench/img-annot/Pharo.image::env=LLVMIR_AOT_PIN=m6" \
  --cell "native_m8_pin_none=/tmp/m8-r1-bench/vm-native-m8/pharo::/tmp/m8-r1-bench/img-annot/Pharo.image::env=LLVMIR_AOT_PIN=none"

# 2 WebAssembly cells (measured on identical Core image recipe; Wasm AOT IR is bit-identical
# because use_jit=False ignores P2 pinning):
./scripts/run-m6-bench.sh \
  --warmup 1 --iterations 7 --corpus-size 33000 --stats \
  --cell "wasm_baseline=build-wasm/node/pharo::/tmp/m8-bench-run/img-vanilla/Pharo.image::wasm" \
  --cell "wasm_m8=/tmp/m8-bench-run/vm-wasm-m8/pharo::/tmp/m8-bench-run/img-annot/Pharo.image::wasm"
```

> **Unified Corpus & Baseline Comparison Note:** All 6 cells ran against the exact same Core image recipe (`img-vanilla` and `img-annot`: `Fzf-Core`, `ModernMorphic-Core`, `SimdCSV`, `RTree`, with `LLVM-Compiler` installed first in `img-annot`) and the exact same 33,000-symbol Pharo 15 corpus (`a2f284914436cf24` on `app_fzf`, **25/25 6/6 SHA-256 parity** across all 4 re-measured Native cells and both WebAssembly cells). `native_baseline` runs the rebuilt M8 `stack-llvm-jit-aot` binary (161 core AOT methods, M8 runtime bridge with Layer A + `aot_pin_declines=13` on core fast-loops), whereas `wasm_baseline` runs the stock M6 `build-wasm/node/pharo` binary (161 core AOT methods, M6 runtime bridge) and `wasm_m8` recompiles both the M8 `interp_llvmir.c` (`vm_primitives.c.o`) bridge and the 180-slot `aot_pass3_wasm.o`. Note that on the Core-only image (fewer long test-class symbol names than M7's Core+Tests Wasm image), `wasm_baseline` `app_fzf` runs in `222.00 ms` vs M7's `308.00 ms`, so Wasm `app_fzf` comparisons must be read against this run's `wasm_baseline`.

### 1.3 Binary Size Delta (Core 161 AOT vs M8 Batteries 180)

| Target Binary | Baseline Core (161 AOT) | M8 Batteries (180 AOT + 15 `v1` + M8 inline sends) | Delta vs Baseline Core | Delta vs M7 (179 AOT) |
|---|---:|---:|---:|---:|
| Native `libPharoVMCore.so` | `3,337,192 B` (`3.18 MiB`) | `5,359,640 B` (`5.11 MiB`) | **`+2,022,448 B`** (**`+1.93 MiB`**) | **`+319,744 B`** (`+312.25 KiB` / `+0.30 MiB` vs M7 `5,039,896 B`) |
| WebAssembly `pharo.wasm` | `22,609,629 B` (`21.56 MiB`) | `24,480,017 B` (`23.35 MiB`) | **`+1,870,388 B`** (**`+1.78 MiB`**) | **`+293,482 B`** (`+286.6 KiB` / `+0.28 MiB` vs M7 `24,186,535 B`) |

*(Object-symbol size breakdown via `llvm-nm -S` on `aot_pass3_m8.o` [`2,420,488 B` vs Core `aot_pass3_x86_64.o` `337,360 B`]: the newly added 19th method `llvmir_aot_fn_m003_FzfAlgorithm_fuzzyMatchV2MatrixAndBacktracePatte` [`514 B` bytecode] accounts for **`252,877 B` (`247.0 KiB`)** of `.o` code, while the re-inlined 3-loop unrolled `llvmir_aot_fn_m015_SimdCSVNumbers_class_integerFrom` [`269 B` bytecode] has total `.o` symbol size **`118,561 B` (`115.8 KiB`)**. Because M7 already contained a smaller pre-inlined `integerFrom:` symbol in `libPharoVMCore.so`, the net M7 -> M8 `libPharoVMCore.so` delta is `+319,744 B` [`+312.25 KiB`], smaller than the sum of those two total `.o` symbol sizes [`371,438 B` = `362.7 KiB`].)*

---

## 2. Executive Summary

Milestone M8 delivered four targeted engineering upgrades across `pharo-vm`, `llvm.st`, `fzf.st`, and `simdcsv.st`:

1. **M8a — 1,024 B Pass 3 AOT Bytecode Cap & `IntegerArray` Prim 165/166 Layer A:**
   - Raised the Pass 3 AOT bytecode cap from `512 B` to **`1,024 B`** in `extract_aot_profile.py` (and raised the vectorizer loop-trace step bound in `lower_pass3_aot.py` to `1,024`), and tightened the OSR PC fast-reject bound in `runtime_bridge.inc` to `rel_pc >= (uintptr_t)llvmir_aot_max_bclen` (**514 B lowering & `verify_ir` / `opt -passes=verify` verified** in `test_m7_known_sends.py`; runtime OSR entry at `pc > 512` was not directly exercised at runtime), admitting `FzfAlgorithm>>#fuzzyMatchV2MatrixAndBacktracePattern:...` (`514 B`, `#4` in the 19-method table, bringing the profile to **180 / 512 slots**).
   - Added Layer A signed 32-bit `IntegerArray` fast paths for `primitiveIntegerAt` (`165`) and `primitiveIntegerAtPut` (`166`) in `@llvmir_aot_send_tag` (`LLVMIRHotState` offsets `496`/`504` with JIT, `376`/`384` without JIT), covering the `h`/`c`/`b`/`f` `IntegerArray` matrix accesses inside `fzf.st`'s Smith-Waterman DP loop.
2. **M8a — P2 Cost-Aware Pinning Refinements (`AOT_PIN_MAX_BC_LEN = 256`) & `integerFrom:` 0-Send Inlining:**
   - Refined P2 (`--with-jit --pin-policy auto`) in `lower_pass3_aot.py` to: (a) pin **specialized zero-send `SmallFloat64` leaf methods** (`ModernCairoStamps class>>#segmentDistanceX:y:x1:y1:x2:y2:`, `76 B`, `flags=0xa`, `pin=1`), (b) pin **reachable zero-send outermost loops with <= 1 unary guard send outside loops** (`FzfNormalizer class>>#isPureAscii:`, `67 B`, `flags=0xb`, `pin=1`), recovering both M7 false-negative unpins, and (c) cap non-fast-loop `auto` pinning at **`blen <= AOT_PIN_MAX_BC_LEN` (`256 B`)**, keeping large multi-loop / heavily unrolled methods like `SimdCSVNumbers class>>#integerFrom:` (`269 B`, `115.8 KiB` `.o`) unpinned (`pin=0`) under `auto` so Pass 2 JIT executes them without C-dispatch or I-cache overhead.
   - Annotated `SimdCSVNumbers class>>#integerFrom:` with `<llvmInlineSelf: #( maxIntegerDigits skipBlanksOf: lastNonBlankOf: ) mode: #unchecked>` and replaced `value negated` with `0 - value`, turning the entire `269 B` method into a **0-residual-send** Pass 3 AOT method (`12` `ksel` sites for `#basicAt:` & `#between:and:`) that speeds up both Native Pass 2 JIT (`1.13x`) and WebAssembly Pass 3 AOT (`1.10x`).
3. **M8b — `llvm.st` Pending-Dependency Auto-Recompilation (`100/100`, tested on Pharo 12 and Pharo 15):**
   - `LLVMInlineSelfPlugin` now tracks pending callee dependencies and callee edits automatically without clobbering already-installed callers on failed strict compiles (`isFaultyCompilationPermitted`) and without logging spurious fallback warnings while multi-helper alphabetical Tonel loads are still installing helpers (while still invalidating stale inlined code on `MethodRemoved`). Verified empirically when creating `img-annot` and in headless Transcript capture: loading `SimdCSV` via standard alphabetical Tonel loads **without** calling `recompileInlineSelfMethods` emits **zero** fallback warnings and automatically materializes `SimdCSVNumbers class>>#integerFrom:` (`bc_len=269`, zero helper sends), `SimdCSVSmalltalk>>#scan` (`bc_len=378`), and `RTGridCollection>>#keysFor:` (`bc_len=275`).
4. **M8c — CI Gates Locked in `.github/workflows/build.yml`:**
   - Added `test_m7_known_sends.py` (with `LLVMIR_CANONICAL_LL`/`LLVMIR_OPT` env-var resolution so CI never skips IR tests) and full Pass 3 AOT lowering + `verify_ir.py --mode pass3-aot` + `opt -passes=verify` + **`opt -O3` + `llc -O3 -filetype=obj`** object-code generation on `src/llvmir/profiles/aot_batteries_m6.json` to both the **Linux LLVM-IR job** (`x86_64 --os linux --with-jit`, `aarch64 --os linux`, `wasm64 --os emscripten --address32` w/ `-mattr=+simd128`) and the **macOS arm64 LLVM-IR job** (`aarch64 --os darwin --with-jit`), writing and cleaning up temporary `.ll`/`.bc`/`.o` files strictly in `$RUNNER_TEMP`.

### 2.1 Headline Empirical Outcomes (M7 -> M8)

- **Native x86-64 Default `LLVMIR_AOT_PIN=auto` (`native_m8` vs `native_baseline` and vs Pass 2 JIT `native_m8_pin_none`):**
  - **Zero end-to-end Native app regressions:** `app_fzf` **`1.01x`** (`59.92 -> 59.57 ms`), `app_modern_morphic` **`1.01x`** (`40.04 -> 39.82 ms`), `app_simdcsv` **`1.00x`** (`4.67 -> 4.68 ms`, completely recovering from `0.83x` prior to the `256 B` P2 pin cap!), and `app_rtree` **`1.01x`** (`10.64 -> 10.51 ms`, `1.03x` vs JIT `pin_none` `10.82 ms`).
  - **Four Pass 3 AOT kernels decisively beat Pass 2 Copy-and-Patch JIT under default `auto`** (up from 2 in M7, recovering both M7 false-negative unpins with `0.00–0.01 ms` IQR):
    - `kern_fzf_isPureAscii`: **`1.76x`** vs baseline (`3.09 -> 1.76 ms`), **`1.78x`** vs JIT `pin_none` (`3.13 ms`), **`1.47x`** faster than M7 `auto` (`2.58 ms`).
    - `kern_mm_segDist`: **`1.65x`** vs baseline (`9.82 -> 5.95 ms`), **`1.69x`** vs JIT `pin_none` (`10.04 ms`), **`1.69x`** faster than M7 `auto` (`10.05 ms`).
    - `kern_rt_hilbert16`: **`1.45x`** vs baseline (`8.64 -> 5.94 ms`), **`1.44x`** vs JIT `pin_none` (`8.56 ms`).
    - `kern_rt_hilbertOrder`: **`1.42x`** vs JIT `pin_none` (`7.33 -> 5.16 ms`, IQR `0.06 ms` vs `0.01 ms`) and **`1.39x`** vs baseline (`7.17 -> 5.16 ms`, IQR `0.00 ms` vs `0.01 ms`).
  - **Plus M8 `<llvmInlineSelf:>` + Pass 2 JIT win:** `kern_csv_integerFrom` runs at **`2.79 ms` (`1.13x`** vs baseline `3.15 ms`, matching `pin_none` `2.78 ms` `1.13x`, cleanly unpinned under `auto` instead of paying `pin_m6`'s `6.82 ms` `0.46x`).
- **WebAssembly (`wasm_m8` vs `wasm_baseline` on identical Core image corpus):**
  - **`4.20x`** on `kern_rt_hilbertOrder` (`42 -> 10 ms`).
  - **`3.82x`** on `kern_rt_hilbert16` (`42 -> 11 ms`).
  - **`3.75x`** median (`>=2.50x` accounting for `2.00 ms` IQR) on `kern_fzf_isPureAscii` (`15 -> 4 ms`).
  - **`1.67x`** on `kern_mm_segDist` (`20 -> 12 ms`).
  - **`1.35x`** on `kern_mm_premulWord` (`23 -> 17 ms`).
  - **`1.33x`** on `kern_csv_integer` (`12 -> 9 ms`).
  - **`1.16x`** end-to-end on `app_rtree` (`36 -> 31 ms`).
  - **`1.02x`** end-to-end on `app_fzf` (`222 -> 218 ms`, IQR `0.00 ms` — deterministic **`-4 ms`** reduction; because `wasm_baseline` is the stock M6 binary, this `-4 ms` improvement reflects the **combined M7+M8 Wasm runtime bridge + `IntegerArray` Layer A + 514 B `fuzzyMatchV2MatrixAndBacktracePattern:` AOT** effect rather than an isolated single-feature ablation).
  - `app_modern_morphic` held steady at **`1.00x`** (`81 -> 81 ms`), and `app_simdcsv` at `1.04x` (`25 -> 24 ms`, within 1 ms Wasm clock step).
- **C-Runtime `prim_stay` Collapse:**
  - **Strictly apples-to-apples (identical M8 Core image):** `wasm_m8` vs `wasm_baseline` dropped from `11,894 -> 2,024` (**`5.88x`** fewer `prim_stay` calls, with `prim_bail` also falling from `46` to `31`).
  - **Directional cross-milestone comparison (M6 ran on Core+Tests vs M8 on Core-only):** Native all-pinned `native_m8_pin_m6` dropped from `2,354,128 -> 6,572` (**`-99.72%`**, **`358x`**) and `wasm_m8` dropped from `1,166,875 -> 2,024` (**`-99.83%`**, **`577x`**).

### 2.2 Honest Regressions, Root-Cause Diagnosis & Noise Caveats

- **Why `AOT_PIN_MAX_BC_LEN = 256` Matters (`SimdCSVNumbers class>>#integerFrom:` under `pin_m6` vs `auto`):**
  - Making `integerFrom:` zero-residual-send (`res_primary=0`) cut its pinned AOT time more than in half compared to M7 (`14.17 -> 6.82 ms`, **`2.08x`** faster than M7 `pin_m6`) and accelerated Pass 2 JIT to **`2.79 ms` (`1.13x` vs baseline `3.15 ms`)**.
  - Under `pin_m6` (where `integerFrom:` IS pinned), `<llvmAotUnroll: 4>` unrolls all three inlined loops (`skipBlanksOf:`, `lastNonBlankOf:`, digit accumulation) across an 18-temp frame, inflating `llvmir_aot_fn_m015_SimdCSVNumbers_class_integerFrom` to **`118,561 B` (`115.8 KiB`)** of x86-64 machine code (`4.7x–9.5x` larger than `isPureAscii:` `12.2 KiB`, `hilbertX:y:` `23.0 KiB`, `hilbertX:y:order:` `24.6 KiB`, and `segmentDistanceX:` `24.7 KiB`). Calling that `115.8 KiB` function 10,000 times on short 9–13 digit strings from a JIT-compiled caller (`Array>>#do:`) pays the JIT->C->AOT dispatch boundary and I-cache footprint (`6.82 ms`, `0.46x`), dragging `app_simdcsv` to `9.14 ms` (`0.51x`).
  - Capping non-fast-loop P2 `auto` pinning at `blen <= AOT_PIN_MAX_BC_LEN` (`256 B`) keeps `integerFrom:` (`269 B`) unpinned (`pin=0`) under default `auto`, recovering `kern_csv_integerFrom` to **`1.13x` (`2.79 ms`)** and `app_simdcsv` to **`1.00x` (`4.68 ms`)** while keeping all 5 compact real-world AOT wins (`67–181 B`) pinned.
- **Pre-existing Native & Wasm Kernel Regressions / Noise:**
  - `kern_rt_gridKeysFor`: **`0.88x`** on Native (`3.87 -> 4.38 ms`, matching `pin_none` `4.39 ms` `0.88x`) — unchanged from M7 (`<llvmInlineSelf: #(cellX: cellY:)>` doubled bytecode `131 -> 275 B` under Pass 2 JIT; pinned AOT `pin_m6` runs at `3.88 ms`, `1.00x` vs baseline, `1.13x` vs JIT).
  - `kern_csv_scan`: **`0.90x`** on Native (`3.02 -> 3.34 ms`, matching `pin_none` `3.36 ms` `0.90x`) and **`0.91x`** on Wasm (`20 -> 22 ms`, IQR `0–1 ms`) — unchanged from M7 (`source` instVar untyped + 12 residual sends; bytecode `263 -> 378 B`).
  - Minor `0.97x–0.98x` unpinned Native kernel deltas (`kern_fzf_asciiBounds` `0.98x`, `kern_mm_unpremul` `0.97x`, `kern_mm_blendCorner` `0.97x`, `kern_csv_decodeUTF8` `0.97x`): identical unpinned methods running under Pass 2 JIT; differences reflect JIT code-layout / arena placement jitter (`~2–3%`) rather than AOT execution.
  - **Wasm clock quantization:** Emscripten's millisecond clock yields `1–2 ms` steps; `1.04x–1.10x` / `0.95x–0.98x` Wasm deltas (`app_simdcsv`, `kern_csv_integerFrom`, `kern_csv_decodeUTF8`, `kern_mm_unpremul`) lie within or near quantization noise and should not be overstated.
  - **Native `pin_m6` `app_fzf` (`0.51x`, `117.72 ms` vs M7's `92.58 ms`):** Confirming P2's value on Native, forcing the new `514 B` send-heavy `fuzzyMatchV2MatrixAndBacktracePattern:` (`res_primary=22`) to stay pinned in AOT under `pin=m6` hurts Native `app_fzf` by `25.1 ms` vs M7 `pin_m6`, whereas `pin=auto` correctly leaves it unpinned (`pin=0`) and achieves **`1.01x`** (`59.57 ms`).

---

## 3. Complete 19-Method `known_send_literals` & P2 Bit-8 Pin Table

All 19 `<llvmAot>` pragma methods in `src/llvmir/profiles/aot_batteries_m6.json` (`m000..m018` of 180 total slots), with bytecode lengths, extracted `known_send_literals`, LLVM IR `@llvmir_aot_verify_ksel` site counts (`v0+v1`), primary-variant residual un-inlined sends (`res_primary`, exact P2 input), and P2 `flags` / `pin` decisions under `--with-jit --pin-policy auto` (with `AOT_PIN_MAX_BC_LEN = 256`):

| # | `Class>>#selector` | BC | `has_v1` | Extracted `known_send_literals` | `ksel` Sites | `res_primary` | `flags` | `pin` (`auto`) | Pin Rationale / Outcome |
|---:|---|---:|:---:|---|---:|---:|---:|:---:|---|
| 1 | `FzfAlgorithm>>#asciiFuzzyBoundsFor:pattern:caseSensitive:normalize:` | 284 | Yes | `#byteAt:` (lit 1) | 8 | 8 | `0x3` | `0` | Residual helper sends & `>256 B` -> Pass 2 JIT (`0.98x`) |
| 2 | `FzfAlgorithm>>#calculateScore:pattern:start:end:caseSensitive:normalize:withPositions:` | 291 | Yes | `#max:` (lit 17) | 4 | 14 | `0x3` | `0` | Send-heavy loop & `>256 B` -> Pass 2 JIT (`1.12x`) |
| 3 | `FzfAlgorithm>>#fuzzyMatchV2:pattern:caseSensitive:normalize:forward:withPositions:slab:` | 209 | Yes | `#byteAt:` (lit 14) | 6 | 19 | `0x2` | `0` | Non-loop dispatch + helper calls -> Pass 2 JIT (`1.00x`) |
| 4 | **`FzfAlgorithm>>#fuzzyMatchV2MatrixAndBacktracePattern:h0:c0:b:f:t:firstIdx:lastIdx:forward:withPositions:slab:`** *(new in M8)* | **514** | Yes | `#max:` (lit 8) | 8 | 22 | `0x3` | `0` | Admitted by 1,024 B cap + `IntegerArray` Layer A; send-heavy -> Pass 2 JIT Native (`1.01x` `app_fzf`), Pass 3 AOT Wasm (`1.02x`, `-4 ms` combined M7+M8 `app_fzf`) |
| 5 | `FzfAlgorithm>>#fuzzyMatchV2Phase2:pattern:firstIdx:maxIdx:caseSensitive:normalize:forward:withPositions:slab:` | 495 | Yes | `#min:` (lit 18), `#max:` (lit 25) | 4 | 31 | `0x3` | `0` | Send-heavy DP setup -> Pass 2 JIT |
| 6 | **`FzfNormalizer class>>#isPureAscii:`** *(M8 P2 fix)* | 67 | Yes | `#byteAt:` (lit 1) | 2 | 2 | **`0xb`** | **`1`** | Reachable zero-send outermost loop w/ 1 unary guard (`zsor=1`, `<=256 B`) -> **Pinned AOT (`1.76x` Native / `1.78x` vs JIT, `3.75x` Wasm)** |
| 7 | `FzfTopKHeap>>#siftDown:` | 95 | Yes | *(none)* | 0 | 9 | `0x3` | `0` | InstVar array + comparator sends -> Pass 2 JIT (`1.01x`) |
| 8 | `ModernCairoStamps class>>#premultipliedWordAlpha:red:green:blue:` | 73 | Yes | `#min:` (lit 2) | 6 | **0** | `0x2` | `0` | Zero-send integer leaf (`has_back_edge=0`, `sf=0`) -> Pass 2 JIT Native (`1.00x`), **`1.35x` Wasm** |
| 9 | `ModernCairoStamps class>>#renderCornerCoverageFallbackSize:cornerIndex:borderWidth:` | 402 | Yes | `#asFloat` (lit 1), `#max:` (lit 4) | 18 | 4 | `0x3` | `0` | Remaining `#rounded`/`ByteArray` sends & `>256 B` -> Pass 2 JIT (`1.02x`) |
| 10 | **`ModernCairoStamps class>>#segmentDistanceX:y:x1:y1:x2:y2:`** *(M8 P2 fix)* | 76 | Yes | `#min:` (lit 3), `#max:` (lit 4), `#squared` (lit 5), `#sqrt` (lit 6) | 10 | **0** | **`0xa`** | **`1`** | Specialized zero-send `SmallFloat64` leaf (`sf=1`, `<=256 B`) -> **Pinned AOT (`1.65x` Native / `1.69x` vs JIT, `1.67x` Wasm)** |
| 11 | `ModernCairoStamps class>>#unpremultiplyForm:` | 133 | No | `#min:` (lit 9) | 3 | 9 | `0x3` | `0` | Local-temp `Bitmap` sends -> Pass 2 JIT (`0.97x`) |
| 12 | `ModernCornerRounder class>>#blendCornerUnder:over:outerAlphas:borderAlphas:borderColor:size:` | 374 | Yes | `#min:` (lit 13) | 2 | 23 | `0x7` | `0` | Local-temp `Bitmap` sends -> Pass 2 JIT (`0.97x`) |
| 13 | `RTGridCollection>>#keysFor:` | 275 | No | *(none)* | 0 | 15 | `0x3` | `0` | Allocation/collection sends -> Pass 2 JIT (`0.88x`) |
| 14 | `RTPackedTreeCollection>>#hilbertX:y:` | 88 | Yes | `#bitXor:` (lit 2) | 2 | **0** | **`0xb`** | **`1`** | Zero-send loop (`<=256 B`) -> **Pinned AOT (`1.45x` Native / `1.44x` vs JIT, `3.82x` Wasm)** |
| 15 | `RTreeCollection>>#hilbertX:y:order:` | 100 | Yes | `#bitXor:` (lit 1) | 2 | **0** | **`0xb`** | **`1`** | Zero-send loop (`<=256 B`) -> **Pinned AOT (`1.39x` Native / `1.42x` vs JIT, `4.20x` Wasm)** |
| 16 | **`SimdCSVNumbers class>>#integerFrom:`** *(M8 auto-inlined; `>256 B` unpinned)* | **269** | Yes | `#basicAt:` (lit 0), `#between:and:` (lit 6) | 12 | **0** | `0x3` | `0` | Zero-send 3-loop (`269 B > 256 B`, `115.8 KiB` unrolled) -> **Unpinned Pass 2 JIT Native (`1.13x`, `app_simdcsv` `1.00x`); Pass 3 AOT Wasm (`1.10x`*)** |
| 17 | `SimdCSVSmalltalk>>#decodeUTF8:from:to:` | 244 | Yes | `#basicAt:` (lit 1), `#between:and:` (lit 18) | 6 | 3 | `0x3` | `0` | Fallback allocation sends -> Pass 2 JIT (`0.97x`; `1.06x` when pinned) |
| 18 | `SimdCSVSmalltalk>>#integer` | 181 | No | `#basicAt:` (lit 0), `#between:and:` (lit 6) | 6 | **0** | **`0xb`** | **`1`** | Zero-send loop (`<=256 B`) -> **Pinned AOT (`1.00x` Native / `1.04x` vs JIT, `1.33x` Wasm)** |
| 19 | `SimdCSVSmalltalk>>#scan` | 378 | No | `#basicAt:` (lit 0) | 5 | 12 | `0x3` | `0` | InstVar + helper sends -> Pass 2 JIT (`0.90x` Native, `0.91x` Wasm) |

*Core table note:* Across the remaining 161 curated core slots, 3 fast-loop methods also receive `pin=1` (`flags=0xa`): `Dictionary>>#associationsDo:` (`15 B`), `Dictionary>>#keysAndValuesDo:` (`7 B`), and `Collection>>#inject:into:` (`19 B`) — **8 pinned slots total** out of 180 under default `auto` (3 core + 5 real-world). Wasm and non-JIT native `@llvmir_aot_table` flags keep bit `8` cleared (`flags & 8 == 0`), remaining byte-identical to M6 bits `0..2`.

---

## 4. Unified 6-Cell End-to-End Real-World App Benchmarks

All numbers are **median ms (IQR ms)** over 7 timed iterations after 1 warmup iteration on the **exact same 33,000 real Pharo 15 symbols** (`img-vanilla` / `img-annot` Core images). All ratios are computed directly from the displayed 2-decimal medians (`baseline / cell`, and `M7_auto / M8_auto` for "vs M7 `auto`").

| Workload | `native_baseline` (ms) | `native_m8` (`auto`, ms) | `auto` vs Base (vs M7 `auto`) | `native_m8_pin_m6` (ms) | `pin_m6` vs Base | `native_m8_pin_none` (ms) | `pin_none` vs Base | `wasm_baseline` (ms) | `wasm_m8` (ms) | Wasm vs Base | Parity (6/6) |
|---|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---|
| `app_fzf` | 59.92 (0.17) | **59.57 (0.37)** | **1.01x** (0.99x) | 117.72 (0.17) | 0.51x | 59.84 (0.26) | 1.00x | 222.00 (1.00) | **218.00 (0.00)** | **1.02x** | `a2f284914436cf24` (OK) |
| `app_modern_morphic` | 40.04 (0.38) | **39.82 (0.11)** | **1.01x** (1.03x) | 50.26 (1.32) | 0.80x | 39.90 (0.09) | 1.00x | 81.00 (0.00) | 81.00 (29.00)† | **1.00x** | `9fad1b89b5d60130` (OK) |
| `app_simdcsv` | 4.67 (0.20) | **4.68 (0.04)** | **1.00x** (0.99x) | 9.14 (0.13) | 0.51x | 4.76 (0.41) | 0.98x | 25.00 (0.00) | 24.00 (1.00) | 1.04x* | `8f4170f25a6dd2bd` (OK) |
| `app_rtree` | 10.64 (0.20) | **10.51 (0.15)** | **1.01x** (0.97x) | 10.59 (0.60) | 1.00x | 10.82 (0.26) | 0.98x | 36.00 (0.00) | **31.00 (1.00)** | **1.16x** | `f0e50e98e85f6d21` (OK) |

*\*Within Wasm's 1 ms clock step. †With 7 samples, IQR spans the 2nd and 6th sorted iterations (`29 ms`), indicating 2 Wasm iterations hit GC/host pauses while the median held at `81 ms`.*

---

## 5. Unified 6-Cell Per-Method Isolated Kernel Benchmarks

Median ms (IQR ms), 7 timed iterations after 1 warmup on the unified Core image corpus. All ratios are computed directly from the displayed 2-decimal medians (`baseline / cell`, `pin_none / auto` for "vs JIT", and `M7_auto / M8_auto` for "vs M7").

| Kernel | `native_baseline` | `native_m8` (`auto`) | `auto` vs Base (vs JIT; vs M7) | `native_m8_pin_m6` | `pin_m6` vs Base (vs JIT) | `native_m8_pin_none` | `pin_none` vs Base | `wasm_baseline` | `wasm_m8` | Wasm vs Base | Parity (6/6) |
|---|---:|---:|---|---:|---|---:|---:|---:|---:|---:|---|
| `kern_fzf_isPureAscii` | 3.09 (0.01) | **1.76 (0.00)** | **1.76x** (**1.78x** JIT; **1.47x** M7) | **1.46 (0.30)** | **2.12x** (**2.14x** JIT) | 3.13 (0.01) | 0.99x | 15.00 (1.00) | **4.00 (2.00)** | **3.75x**† | `876c9b16254e157d` |
| `kern_fzf_asciiBounds` | 3.17 (0.23) | 3.25 (0.01) | 0.98x (1.00x JIT; 1.01x M7) | 7.24 (0.01) | 0.44x (0.45x JIT) | 3.24 (0.28) | 0.98x | 13.00 (0.00) | 13.00 (0.00) | 1.00x | `50181e9eff2dc427` |
| `kern_fzf_calcScore` | 2.98 (0.01) | **2.65 (0.00)** | **1.12x** (1.05x JIT; 1.03x M7) | 8.40 (0.18) | 0.35x (0.33x JIT) | 2.78 (0.01) | 1.07x | 18.00 (1.00) | 18.00 (1.00) | 1.00x | `57b5bb1d24f0509f` |
| `kern_fzf_matchV2` | 2.00 (0.08) | 2.00 (0.00) | 1.00x (1.00x JIT; 1.00x M7) | 7.85 (0.02) | 0.25x (0.25x JIT) | 2.00 (0.00) | 1.00x | 10.00 (1.00) | 10.00 (0.00) | 1.00x | `21a1cc5b4a60fd75` |
| `kern_fzf_siftDown` | 3.36 (0.00) | 3.34 (0.00) | 1.01x (1.00x JIT; 1.02x M7) | 4.60 (0.01) | 0.73x (0.72x JIT) | 3.33 (0.01) | 1.01x | 18.00 (1.00) | 18.00 (0.00) | 1.00x | `5061e309b3ae7e36` |
| `kern_mm_premulWord` | 4.33 (0.00) | 4.33 (0.01) | 1.00x (1.07x JIT; 1.08x M7) | 5.15 (0.06) | 0.84x (0.90x JIT) | 4.64 (0.00) | 0.93x | 23.00 (0.00) | **17.00 (1.00)** | **1.35x** | `8b8bd64910710119` |
| `kern_mm_segDist` | 9.82 (0.01) | **5.95 (0.00)** | **1.65x** (**1.69x** JIT; **1.69x** M7) | **5.96 (0.01)** | **1.65x** (**1.68x** JIT) | 10.04 (0.00) | 0.98x | 20.00 (0.00) | **12.00 (1.00)** | **1.67x** | `d700a97043bec9f9` |
| `kern_mm_unpremul` | 7.11 (0.09) | 7.32 (0.03) | 0.97x (0.97x JIT; 0.97x M7) | 17.25 (0.03) | 0.41x (0.41x JIT) | 7.13 (0.06) | 1.00x | 26.00 (1.00) | 27.00 (1.00) | 0.96x* | `6e891c650b7aacc9` |
| `kern_mm_cornerCov` | 22.93 (0.03) | 22.52 (0.02) | 1.02x (1.00x JIT; 1.02x M7) | 25.77 (0.50) | 0.89x (0.87x JIT) | 22.43 (0.01) | 1.02x | 43.00 (1.00) | 43.00 (0.00) | 1.00x | `5fd952758f46175c` |
| `kern_mm_blendCorner` | 1.41 (0.01) | 1.45 (0.01) | 0.97x (0.98x JIT; 0.98x M7) | 5.53 (0.01) | 0.25x (0.26x JIT) | 1.42 (0.00) | 0.99x | 5.00 (0.00) | 5.00 (1.00) | 1.00x | `97cd020d87788d6c` |
| `kern_csv_integerFrom` | 3.15 (0.00) | **2.79 (0.00)** | **1.13x** (1.00x JIT; 1.02x M7) | 6.82 (0.01) | 0.46x (0.41x JIT) | **2.78 (0.00)** | **1.13x** | 23.00 (1.00) | 21.00 (1.00) | 1.10x* | `74314985e165f235` |
| `kern_csv_decodeUTF8` | 9.60 (0.02) | 9.93 (0.01) | 0.97x (1.00x JIT; 0.97x M7) | **9.07 (0.01)** | **1.06x** (**1.10x** JIT) | 9.94 (0.01) | 0.97x | 36.00 (1.00) | 38.00 (0.00) | 0.95x* | `82d7a8ba38ff5288` |
| `kern_csv_scan` | 3.02 (0.01) | 3.34 (0.01) | 0.90x (1.01x JIT; 0.94x M7) | 17.39 (0.01) | 0.17x (0.19x JIT) | 3.36 (0.01) | 0.90x | 20.00 (1.00) | 22.00 (0.00) | 0.91x | `f3daef637fd13789` |
| `kern_csv_integer` | 2.03 (0.01) | 2.04 (0.01) | 1.00x (1.04x JIT; 0.96x M7) | 4.94 (0.06) | 0.41x (0.43x JIT) | 2.12 (0.01) | 0.96x | 12.00 (1.00) | **9.00 (1.00)** | **1.33x** | `2993a4e76a68d705` |
| `kern_rt_hilbert16` | 8.64 (0.01) | **5.94 (0.00)** | **1.45x** (**1.44x** JIT; 1.01x M7) | **5.93 (0.01)** | **1.46x** (**1.44x** JIT) | 8.56 (1.64) | 1.01x | 42.00 (1.00) | **11.00 (0.00)** | **3.82x** | `9dc8b85a70060c2a` |
| `kern_rt_hilbertOrder` | 7.17 (0.00) | **5.16 (0.01)** | **1.39x** (**1.42x** JIT; 1.02x M7) | **5.15 (0.01)** | **1.39x** (**1.42x** JIT) | 7.33 (0.06) | 0.98x | 42.00 (1.00) | **10.00 (1.00)** | **4.20x** | `9dc8b85a70060c2a` |
| `kern_rt_gridKeysFor` | 3.87 (0.03) | 4.38 (0.08) | 0.88x (1.00x JIT; 1.01x M7) | 3.88 (0.01) | 1.00x (**1.13x** JIT) | 4.39 (0.01) | 0.88x | 8.00 (0.00) | 8.00 (0.00) | 1.00x | `9034cfc6e24d8438` |

*\*Within or near Wasm's 1–2 ms clock quantization. †Wasm `kern_fzf_isPureAscii` (`4.00 ms`, IQR `2.00 ms`) is `3.75x` median (`>=2.50x` accounting for IQR).*

---

## 6. Runtime Dispatch Telemetry (`LLVMIR_AOT_STATS=1` + `LLVMIR_JIT_STATS=1`)

Captured on a dedicated 1-iteration pass (`--stats`) across all 6 cells:

| Cell | AOT Table | AOT Matches | AOT OSR | AOT `prim_stay` | AOT `prim_bail` | `sel_flags` | JIT Compiled | JIT OSR | JIT `eager` | `aot_pin_declines` |
|---|---:|---:|---:|---:|---:|---|---:|---:|---:|---:|
| *(M6 `native_annotated` ref, Core+Tests)* | 179 | 2,670 | 51 | **2,354,128** | 16 | *(N/A)* | 2,426 | 13,966 | 1 | *(N/A)* |
| *(M6 `wasm_annotated` ref, Core+Tests)* | 179 | 6,189 | 1,401 | **1,166,875** | 28 | *(N/A)* | N/A | N/A | N/A | N/A |
| `native_baseline` (M8 bin, Core) | 161 | 2,950 | 0 | 690 | 14 | `0x0` | 2,652 | 18,884 | 2 | 13 |
| `native_m8` (`pin=auto`, Core) | 180 | 2,952 | 0 | **831** | 15 | **`0x7f3`** | 2,636 | 15,305 | 2 | **20** |
| `native_m8_pin_m6` (`pin=m6`, Core) | 180 | 4,698 | 41 | **6,572** | 15 | **`0x7f3`** | 2,623 | 12,682 | 0 | **1,740** |
| `native_m8_pin_none` (`pin=none`, Core) | 180 | 2,922 | 0 | **830** | 15 | **`0x7f3`** | 2,648 | 15,876 | 2 | **0** |
| `wasm_baseline` (M6 bin, Core) | 161 | 8,124 | 2,029 | 11,894 | 46 | *(M6 bridge)* | N/A | N/A | N/A | N/A |
| `wasm_m8` (Core) | 180 | 8,827 | 3,029 | **2,024** | 31 | **`0x7f3`** | N/A | N/A | N/A | N/A |

**Key Telemetry Observations:**
- **`sel_flags = 0x7f3` (`0b111_1111_0011`):** Identical lazy verification across all 4 M8 cells (Native `auto`/`m6`/`none` and `wasm_m8`), confirming all 9 active M7/M8 Layer B selectors (`#byteAt:`, `#basicAt:`, `#bitXor:`, `#min:`, `#max:`, `#between:and:`, `#sqrt`, `#squared`, `#asFloat`) verified cleanly with zero invalidation regressions.
- **`prim_stay` Collapse:**
  - **Strictly apples-to-apples (identical M8 Core image):** `wasm_m8` vs `wasm_baseline` cut `prim_stay` by **`5.88x`** (`11,894 -> 2,024`) while also lowering `prim_bail` (`46 -> 31`).
  - **Directional cross-milestone comparison (M6 ran on Core+Tests vs M8 on Core-only):** Native `native_m8_pin_m6` vs M6 `native_annotated` fell `2,354,128 -> 6,572` (**`-99.72%`**, **`358x`**) even with the 19th method (`fuzzyMatchV2MatrixAndBacktracePattern:`, `514 B`) now in Pass 3 AOT (`aot_pin_declines=1,740`, which `pin=auto` correctly leaves unpinned), and `wasm_m8` vs M6 `wasm_annotated` fell `1,166,875 -> 2,024` (**`-99.83%`**, **`577x`**).
- **P2 `aot_pin_declines` Progression on Native:** `0` (`pin=none`) -> `13` (`native_baseline`, core fast-loops) -> **`20`** (`native_m8` `auto`: 3 core fast-loops + 5 compact real-world methods `isPureAscii:`, `segmentDistanceX:`, `hilbertX:y:`, `hilbertX:y:order:`, `integer`, with `integerFrom:` now cleanly unpinned) -> `1,740` (`native_m8_pin_m6`, all 19 real-world methods pinned, including `fuzzyMatchV2MatrixAndBacktracePattern:` and `integerFrom:`).

---

## 7. Verification Matrix

| Gate | Scope | Result |
|---|---|---|
| **M8c CI Wiring & Codegen** | `.github/workflows/build.yml` (Linux LLVM-IR & macOS arm64 LLVM-IR jobs) + `yaml.safe_load` + local 4-target `opt -O3` / `llc -O3 -filetype=obj` check | **PASS** — Added `test_m7_known_sends.py` + Pass 3 AOT lowering + `verify_ir --mode pass3-aot` + `opt -passes=verify` + `opt -O3` + `llc -O3 -filetype=obj` on `aot_batteries_m6.json` (`15` workflow jobs YAML-valid; locally verified `.o` codegen across `x86_64/linux` `2.4M`, `aarch64/linux` `1.4M`, `wasm64/emscripten` w/ `-mattr=+simd128` `2.1M`, `aarch64/darwin` `1.4M`) |
| **Profile Drift Audit** | `check_aot_profile_drift.py --check-pragmas` on `src/llvmir/profiles/aot_batteries_m6.json` | **PASS** — `134/134` static curated (`100.00%`), **`19/19` pragma (`100.00%`)**, `0` drifted, `0` rejected (**`180/512`** slots) |
| **4-Target Pass 3 AOT IR** | `lower_pass3_aot.py` + `verify_ir.py --mode pass3-aot` + LLVM 23.1.7 `opt -passes=verify` + `opt -O3` + `llc -O3 -filetype=obj` | **PASS** — `x86_64/linux` (`--with-jit`), `aarch64/linux`, `wasm64/emscripten` (`--address32`, `heartbeat_refs=186, heartbeat_loads=93`), and `aarch64/darwin` (`--with-jit`): all `aot_fns=180, epoch_helpers_ok=2, safepoint_blocks=89, aot_events_calls=86, aot_table_entries=180`; Wasm & non-JIT native `flags` byte-identical to M6; `auto` pins exact **8 / 180** slots |
| **Python Verification & Unit Suites** | `verify_ir.py --self-test` (`66`) + `test_m4_aot_spec.py` (`13`) + `test_m5_aot_vectorize.py` (`2`) + `test_aot_profile_drift.py` (`19`) + `test_m7_known_sends.py` (`10`) | **110/110 PASS** (`0` failures, `0` errors; covers 1,024 B cap, 514 B lowering & `verify_ir` / `opt -passes=verify`, `IntegerArray` Layer A IR, C-vs-Python enum parity, exact 8/180 `auto` pin & `integerFrom:` unpin assertions) |
| **`llvm.st` SUnit & Auto-Inlining** | `LLVM-Compiler-Tests` tested on Pharo 12 and Pharo 15 + empirical clean Tonel load check in `img-annot` | **100/100 PASS** on Pharo 12 and Pharo 15 (0 deprecations, 0 new Undeclared); alphabetical `SimdCSV` load emits **0** fallback Transcript warnings and auto-materializes `integerFrom:` (`269 B`, 0 residual sends), `scan` (`378 B`), `keysFor:` (`275 B`) without manual `recompileInlineSelfMethods` |
| **6/6 Benchmark & Guard Parity** | `m6_real_world_bench.py` across all 6 Native + Wasm cells (4 apps + 17 kernels + 4 edges) | **25/25 PASS (6/6 identical)** — `edge_fzf_non_ascii` (`8b4371c84d92b1ff`), `edge_mm_segment_edges` (`346568fad391b8a5`), `edge_csv_overflow_utf8` (`59ae0ee2a7b7d1c8`), `edge_rtree_hilbert_overflow` (`95d4f7597be53149`) |
| **4-Repo SUnit (`auto` & `m6`)** | `pharo test` on `vm-native-m8` (`Fzf-Tests` 35, `ModernMorphic-Tests` 41 [39 executed + 2 font skips], `SimdCSV-Tests` 667 [663 executed + 4 gated slow skips], `RTree-Tests` 239) + Round-1 `SimdCSVNumbersTest>>#testSmallIntegerBoundaries` | **982/982 PASS** (976 executed + 6 gated skips; `0` failures, `0` errors) under **BOTH** `LLVMIR_AOT_PIN=auto` and `LLVMIR_AOT_PIN=m6`; Round-1 headless `SimdCSV-Tests` with new `SmallInteger minVal`/`maxVal+1` boundary test: **359 passed + 2 slow-gated skips = 361** (`0` failures, `0` errors) |

---

## 8. Evidence-Ranked M9 Next-Steps Table

Ranked strictly from the M8 empirical measurements:

| Priority | M9 Work Item | Empirical Evidence from M8 | Expected Outcome | Effort |
|---:|---|---|---|---|
| **P1** | **Per-Loop Unroll Code-Size Budget & Direct JIT->AOT PIC Call Stub** | While M8's `AOT_PIN_MAX_BC_LEN = 256` cap eliminated the `integerFrom:` P2 over-pinning regression (recovering `kern_csv_integerFrom` to `1.13x` and `app_simdcsv` to `1.00x`), `integerFrom:` still emits `115.8 KiB` (`118,561 B`) in `.o` due to `<llvmAotUnroll: 4>` across 3 inlined loops, and JIT->C->AOT dispatch overhead keeps pinned `integerFrom:` at `6.82 ms` (`0.46x` vs JIT `2.79 ms`). Adding a per-loop unroll budget plus a direct JIT->AOT PIC call stub will cut `.o` bloat and allow larger zero-send AOT methods to beat Pass 2 JIT. | Shrinks `aot_pass3` `.o` by `~80–100 KiB` and enables zero-send AOT wins on short-call kernels like `integerFrom:` & `decodeUTF8` (`1.06x` pinned) | **Low–Medium** |
| **P2** | **Local-Temp & InstVar Container Typing + `#Bitmap` (`WordArray`) Pixel Ops** | `unpremultiplyForm:` (`0.41x` pinned, `0.96x` Wasm), `blendCornerUnder:` (`0.25x` pinned, `1.00x` Wasm), and `scan` (`0.17x` pinned, `0.91x` Wasm) still emit un-inlined `#at:`/`#at:put:`/`#basicAt:` on local-temp `Bitmap` and instVar `source`. | Unlocks ModernMorphic pixel-blending and SimdCSV `scan` speedups on Wasm and Native AOT | **Medium** |
| **P3** | **`fuzzyMatchV2MatrixAndBacktracePattern:` Residual Send Elimination (`#codePoint`, `#hForSize:`, `#cForSize:`)** | Now that `fuzzyMatchV2MatrixAndBacktracePattern:` (`514 B`) is inside Pass 3 AOT (contributing to the combined `-4 ms` Wasm `app_fzf` gain), 22 residual sends remain (largely `Character>>#codePoint` and slab accessors). Inlining `#codePoint` (Layer B) + slab accesses unlocks the core Smith-Waterman DP loop on Wasm. | Substantial end-to-end Wasm `app_fzf` speedup beyond `1.02x` | **Medium** |
| **P4** | **Early-Exit & `whileTrue:` Loop Vectorization Canonicalization** | `isPureAscii:` (`3.75x` Wasm, `1.76x` Native) and `hilbertX:y:` (`3.82x–4.20x` Wasm, `1.39x–1.45x` Native) are now clean zero-send LLVM IR loops; hoisting bounds/epoch guards out of early-exit scanning loops unlocks AVX2/SIMD128 auto-vectorization. | Multi-byte SIMD acceleration on scanning & pixel loops | **High** |
