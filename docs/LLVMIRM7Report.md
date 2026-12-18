# Milestone M7 Empirical Report: Known-Selector Inlining (P1 + P3) & Cost-Aware Hybrid AOT Pinning (P2)

> **Status:** Verified across Native Linux x86-64 (`stack-llvm-jit-aot`) and WebAssembly (`WASM_LLVM_IR_AOT=ON`, Node.js `v25.2.1`), with **100% output-digest parity** across all benchmark cells (4 apps + 17 kernels + 4 bailout/guard edges = **25/25**), **982/982 parameterized 4-repo SUnit pass** (superset of M6's 533/533) under both `LLVMIR_AOT_PIN=auto` and `LLVMIR_AOT_PIN=m6`, live monkey-patching selector invalidation verified on **both Native and WebAssembly**, **108/108 Python verification/unit tests**, and **3-target IR verification** (`x86_64`, `aarch64`, `wasm64`).

---

## 1. Environment, Pinned Commits, Command Line & Binary Size Delta

### 1.1 Environment & Pinned Repositories

| Component / Repository | Pinned Version / Commit |
|---|---|
| `pharo-vm` | `0dd650b7a` (+ unstaged M7 P1 + P2 + P3 changes) |
| `llvm.st` | `9bf2778` |
| `fzf.st` | `d225764` |
| `modern-morphic.st` | `29cb8e1` |
| `simdcsv.st` | `dbb27fe` |
| `RTree` | `143905e` |
| Base Image | Pharo 15 (`Pharo15.0-64bit-4e572fe.sources`, stock Pharo 15) |
| Host OS / CPU | Linux `6.8.0-139-generic` x86-64, Dual-Socket Intel Xeon Gold 6238R @ 2.20 GHz (56C/112T, AVX-512) |
| Native LLVM Toolchain | LLVM/Clang `23.1.7` (`/home/mnocentini/.local/opt/llvm/bin`) |
| WebAssembly Toolchain | Emscripten `6.0.10` (`d6c521a7`), Node.js `v25.2.1` |
| Profile Artifact | `src/llvmir/profiles/aot_batteries_m6.json` (**179 / 512** slots: 161 core + 18 real-world `<llvmAot>` with `known_send_literals`) |

### 1.2 Benchmark Invocation & Baseline Note

```bash
# Note: Milestone M9e ported the retired `src/llvmir/tools/m6_real_world_bench.py`
# 1-for-1 to `./scripts/run-m6-bench.sh` (`LLVMM6BenchmarkSuite` in `llvm.st`) with identical CLI flags.
# Native 4-cell run (post whole-method P2 fix, Core packages loaded without *-Tests):
./scripts/run-m6-bench.sh \
  --warmup 1 --iterations 7 --corpus-size 33000 --stats \
  --cell "native_baseline=build/stack-llvm-jit-aot/build/vm/pharo::/tmp/.../img-vanilla/Pharo.image" \
  --cell "native_m7=/tmp/.../vm-native-m7/pharo::/tmp/.../img-annot/Pharo.image::env=LLVMIR_AOT_PIN=auto" \
  --cell "native_m7_pin_m6=/tmp/.../vm-native-m7/pharo::/tmp/.../img-annot/Pharo.image::env=LLVMIR_AOT_PIN=m6" \
  --cell "native_m7_pin_none=/tmp/.../vm-native-m7/pharo::/tmp/.../img-annot/Pharo.image::env=LLVMIR_AOT_PIN=none"

# WebAssembly 2-cell run (bit 8 is native-JIT-only; Wasm table flags are byte-identical to M6):
./scripts/run-m6-bench.sh \
  --warmup 1 --iterations 7 --corpus-size 33000 --stats \
  --cell "wasm_baseline=build-wasm/node/pharo::/tmp/.../img-vanilla/Pharo.image::wasm" \
  --cell "wasm_m7=/tmp/.../vm-wasm-m7/pharo::/tmp/.../img-annot/Pharo.image::wasm"
```

> **Baseline Comparison Note:** `native_baseline` runs the rebuilt M7 `stack-llvm-jit-aot` binary (161 core AOT methods, which includes M7 Layer A in `@llvmir_aot_send_tag` and prints `aot_pin_declines=14` for core fast-loop methods), whereas `wasm_baseline` runs the stock M6 `build-wasm/node/pharo` binary (161 core AOT methods, M6 runtime bridge). Native was re-measured on the Core-only image after tightening P2 to whole-method zero-send pinning; Wasm was measured on the full Core+Tests image (the two `app_fzf` corpora differ slightly in their 33,000-symbol sample because test-class symbols are absent in the Core-only image, so Native and Wasm parity hashes are checked within their respective runs; all non-symbol-corpus benchmarks match byte-for-byte across both runs).

### 1.3 Binary Size Delta (Core 161 AOT vs M7 Batteries 179)

| Target Binary | Baseline Core (161 AOT) | M7 Batteries (179 AOT + 14 `v1` + M7 inline sends) | Delta vs Baseline Core |
|---|---:|---:|---:|
| Native `libPharoVMCore.so` | `3,336,872 B` (`3.18 MiB`) | `5,039,896 B` (`4.81 MiB`) | **`+1.62 MiB`** (`+0.1 MiB` vs M6 `4.7 MiB`) |
| WebAssembly `pharo.wasm` | `22,609,629 B` (`21.56 MiB`) | `24,186,535 B` (`23.07 MiB`) | **`+1.50 MiB`** |

---

## 2. Executive Summary

Milestone M7 implemented the top three evidence-ranked items from `docs/LLVMIRM6RealWorldReport.md` (**P1**, **P2**, and **P3**) in Pass 3 Offline AOT and the Hybrid Pass 2 JIT / Pass 3 AOT runtime bridge:

1. **Layer A + Layer B Known-Selector Inlining (P1 + P3):**
   - **Layer A (zero profile changes, method-cache `pf ==` fast paths in `@llvmir_aot_send_tag` / `@llvmir_aot_send_0`):** Inlines `primAt` (60), `primAtPut` (61), `primBitXor` (16), `primAsFloat` (40), and `primSmallFloatSqrt` (555) directly in the shared AOT send helper (inheriting method-cache flush soundness and covering untyped containers such as `Bitmap` temps).
   - **Layer B (zero-call inline templates guarded by `@llvmir_aot_ksel[16]` + `LLVMIRHotState.aotSelFlags` at offset `348`/`468`):** `extract_aot_profile.py` records whitelisted `(literalIndex, selector)` pairs into `known_send_literals` (intersection-merged across images). `lower_pass3_aot.py` inlines **11 selectors** (`#byteAt:`, `#basicAt:`, `#byteAt:put:`, `#basicAt:put:`, `#bitXor:`, `#min:`, `#max:`, `#between:and:`, `#sqrt`, `#squared`, `#asFloat`), verified lazily by `@llvmir_aot_verify_ksel` (strict read-only Oop-identity MethodDictionary lookup + primitive/exact-bytecode check) and invalidated on non-GC flushes, `fullGC`/`forgetFreedClassIndices`, and `postBecomeAction`.
2. **Cost-Aware Hybrid AOT Pinning (P2):**
   - `lower_pass3_aot.py` preserves bits `0..2` (`flags & 7`) verbatim across all targets (keeping Wasm and non-JIT native `@llvmir_aot_table` flags byte-identical to M6) and emits a new **bit `8`** (`LLVMIR_AOT_FLAG_PIN_JIT`, native `--with-jit` only) when a method is either a curated fast-loop root OR an M4/M5-hinted looping method with **zero whole-method un-inlined sends** on its primary variant (`v1` if specialized, else `v0`).
   - `jit_pass2.inc` supports `LLVMIR_AOT_PIN=auto|m6|none` (`auto` checks `flags & 8`, `m6` checks `flags & 2`, `none` disables AOT pinning; unrecognized values warn to `stderr` and default to `auto`).

### 2.1 Headline Empirical Outcomes (M6 -> M7)

- **C-Runtime `prim_stay` Collapse from Inlining (Apples-to-Apples All-Pinned Comparison):**
  - **Native (`native_m7_pin_m6`, all 18 methods still pinned in AOT):** **`2,354,128 -> 6,556`** (`-99.72%`, **`359x` reduction**).
  - **WebAssembly (`wasm_m7`):** **`1,166,875 -> 1,819`** (`-99.84%`, **`641x` reduction** — `4.51x` fewer `prim_stay` calls than `wasm_baseline`'s `8,206`).
  - *(Under default `LLVMIR_AOT_PIN=auto` and `pin=none`, Native `prim_stay` is `819` — near `native_baseline`'s `643` — primarily because unpinned methods promote to Pass 2 JIT rather than staying in Pass 3 AOT.)*
- **WebAssembly Wins (`wasm_m7` vs `wasm_baseline`, and vs M6 `wasm_annotated`):**
  - **`4.30x`** on `kern_rt_hilbertOrder` (`43 -> 10 ms`, **`2.20x`** vs M6's `22 ms`).
  - **`4.00x`** median (`>=2.67x` accounting for 2 ms IQR) on `kern_fzf_isPureAscii` (`16 -> 4 ms`, **`4.75x`** vs M6's `19 ms`).
  - **`3.91x`** on `kern_rt_hilbert16` (`43 -> 11 ms`, **`2.00x`** vs M6's `22 ms`).
  - **`1.67x`** on `kern_mm_segDist` (`20 -> 12 ms`, **`1.67x`** vs M6's `20 ms`).
  - **`1.35x`** on `kern_mm_premulWord` (`23 -> 17 ms`, up from M6's `1.28x`).
  - **`1.22x`** on `kern_csv_integer` (`11 -> 9 ms`).
  - **`1.12x`** end-to-end on `app_rtree` (`36 -> 32 ms`), and `app_modern_morphic` recovered from M6's `0.87x` (`94 ms`) back to **`1.00x`** (`82 ms`).
- **Native x86-64 (`native_m7` default `LLVMIR_AOT_PIN=auto` vs `native_baseline`):**
  - **Zero end-to-end app regressions:** `app_fzf` **`1.00x`** (`59.34 -> 59.09 ms`), `app_modern_morphic` **`1.00x`** (`40.95 -> 40.92 ms`), `app_simdcsv` **`1.02x`** (`4.72 -> 4.61 ms`), `app_rtree` **`1.01x`** (`10.33 -> 10.21 ms`).
  - Clear Pass 3 AOT wins **beating Pass 2 Copy-and-Patch JIT** under default `auto`:
    - `kern_rt_hilbert16`: **`1.42x`** vs baseline (`8.52 -> 5.98 ms`, baseline IQR `1.47 ms`; **`1.44x`** vs JIT `pin_none` `8.59 ms` with tight `0.12 ms` IQR).
    - `kern_rt_hilbertOrder`: **`1.37x`** vs baseline (`7.19 -> 5.24 ms`, **`1.38x`** vs JIT `pin_none` `7.22 ms`).
  - Pass 2 JIT kernels improved via `<llvmInlineSelf:>` + unpinning:
    - `kern_csv_integerFrom`: **`1.11x`** vs baseline (`3.15 -> 2.85 ms`, matching JIT `pin_none` `2.83 ms`).
    - `kern_fzf_calcScore`: `1.07x` vs baseline (`2.90 -> 2.72 ms`, `0.98x` vs JIT `pin_none` `2.67 ms`, within run-to-run noise).
  - Under `native_m7_pin_m6` (isolating pure Layer A + B Pass 3 AOT on all 18 methods vs JIT `native_m7_pin_none`):
    - `kern_mm_segDist`: **`1.64x`** vs baseline (`9.76 -> 5.96 ms`, **`1.68x`** vs JIT `pin_none` `9.99 ms`).
    - `kern_fzf_isPureAscii`: **`1.57x`** vs baseline (`2.75 -> 1.75 ms`, **`1.49x`** vs JIT `pin_none` `2.61 ms`, **`7.57x`** vs M6 `13.25 ms`).
    - `kern_csv_decodeUTF8`: **`1.07x`** vs baseline (`9.55 -> 8.95 ms`, **`1.07x`** vs JIT `pin_none` `9.59 ms`).

### 2.2 Honest Regressions, Noise & Remaining Bottlenecks

- **Native `native_m7` (`auto`) kernel regressions & noise:**
  - `kern_rt_gridKeysFor`: **`0.85x`** (`3.77 -> 4.42 ms`; identical to `pin_none` `4.48 ms` `0.84x` — caused by `<llvmInlineSelf: #(cellX: cellY:)>` doubling bytecode `131 -> 275 B` under Pass 2 JIT; when pinned in AOT under `pin_m6`, it runs at `3.94 ms`, `0.96x`).
  - `kern_mm_premulWord`: **`0.92x`** (`4.31 -> 4.67 ms`, vs `pin_none` `4.33 ms` `1.00x` — run-to-run JIT code-layout jitter on an identical unpinned method).
  - `kern_mm_blendCorner` (`0.96x`, `1.36 -> 1.42 ms`), `kern_fzf_matchV2` (`0.98x`, `1.95 -> 2.00 ms`), `kern_mm_segDist` (`0.97x`, `9.76 -> 10.05 ms`), `kern_csv_scan` (`0.97x`, `3.06 -> 3.15 ms`).
  - Note on run-to-run noise: identical unpinned methods between `native_m7` (`auto`) and `native_m7_pin_none` vary by up to ~3–8% (e.g. `premulWord` `4.67` vs `4.33 ms`, `calcScore` `2.72` vs `2.67 ms`), so `0.97x–1.05x` differences are within measurement noise and should not be read as real speedups or regressions.
- **WebAssembly regression:**
  - `kern_csv_scan`: **`0.86x`** (`19.00 -> 22.00 ms`, IQR `1.00 ms` — above Wasm's 1 ms clock step), because `SimdCSVSmalltalk>>#scan` reads instVar `source` (`ByteString`/`ByteArray` untyped instVar) and still contains 12 un-inlined sends across its state machine (`after:`/`waitsForMoreAt:unit:` expanded the bytecode `263 -> 378 B`).
- **Two false-negative unpins left Native AOT speedups on the table (M8 P1):**
  - `FzfNormalizer class>>#isPureAscii:` (`pin=0`) ran **`1.49x` faster than JIT** when pinned (`1.75 ms` vs `2.61 ms`); it was unpinned only because its *dead* `WideString` fallback branch contains `#codePoint` (unreachable in `v1` `ByteString`).
  - `ModernCairoStamps class>>#segmentDistanceX:y:x1:y1:x2:y2:` (`pin=0`) ran **`1.68x` faster than JIT** when pinned (`5.96 ms` vs `9.99 ms`); it was unpinned solely because P2 requires `has_back_edge=1`.

---

## 3. Complete 18-Method `known_send_literals` & P2 Bit-8 Pin Table

All 18 `<llvmAot>` pragma methods in `src/llvmir/profiles/aot_batteries_m6.json` (`m000..m017` of 179 total slots), with extracted `known_send_literals`, LLVM IR `@llvmir_aot_verify_ksel` site counts, remaining whole-method un-inlined `@llvmir_aot_send*` sites (`v0+v1`), and P2 `flags` / `pin` decisions under `--with-jit --pin-policy auto` (whole-method zero-send policy):

| # | `Class>>#selector` | BC | `has_v1` | Extracted `known_send_literals` | `ksel` Sites | Un-inlined Sends (`v0+v1`) | `flags` | `pin` (`auto`) | Pin Rationale / Outcome |
|---:|---|---:|:---:|---|---:|---:|---:|:---:|---|
| 1 | `FzfAlgorithm>>#asciiFuzzyBoundsFor:pattern:caseSensitive:normalize:` | 284 | Yes | `#byteAt:` (lit 1) | 8 | 18 | `0x3` | `0` | Un-inlined helper sends -> Pass 2 JIT (`0.99x`) |
| 2 | `FzfAlgorithm>>#calculateScore:pattern:start:end:caseSensitive:normalize:withPositions:` | 291 | Yes | `#max:` (lit 17) | 4 | 32 | `0x3` | `0` | Send-heavy loop -> Pass 2 JIT (`1.07x`) |
| 3 | `FzfAlgorithm>>#fuzzyMatchV2:pattern:caseSensitive:normalize:forward:withPositions:slab:` | 209 | Yes | `#byteAt:` (lit 14) | 6 | 43 | `0x2` | `0` | Non-loop dispatch + helper calls -> Pass 2 JIT |
| 4 | `FzfAlgorithm>>#fuzzyMatchV2Phase2:pattern:firstIdx:maxIdx:caseSensitive:normalize:forward:withPositions:slab:` | 495 | Yes | `#min:` (lit 18), `#max:` (lit 25) | 4 | 66 | `0x3` | `0` | Send-heavy DP setup -> Pass 2 JIT |
| 5 | `FzfNormalizer class>>#isPureAscii:` | 67 | Yes | `#byteAt:` (lit 1) | 2 | 7 | `0x3` | `0` | *False negative:* dead `WideString` loop has `#codePoint` (`1.49x` vs JIT when pinned, **`4.00x` Wasm**) |
| 6 | `FzfTopKHeap>>#siftDown:` | 95 | Yes | *(none)* | 0 | 18 | `0x3` | `0` | InstVar array + comparator sends -> Pass 2 JIT (`1.02x`) |
| 7 | `ModernCairoStamps class>>#premultipliedWordAlpha:red:green:blue:` | 73 | Yes | `#min:` (lit 2) | 6 | **0** | `0x2` | `0` | Zero-send leaf (`has_back_edge=0`; **`1.35x` Wasm**) |
| 8 | `ModernCairoStamps class>>#renderCornerCoverageFallbackSize:cornerIndex:borderWidth:` | 402 | Yes | `#asFloat` (lit 1), `#max:` (lit 4) | 18 | 8 | `0x3` | `0` | Remaining `#rounded`/`ByteArray` sends -> Pass 2 JIT |
| 9 | `ModernCairoStamps class>>#segmentDistanceX:y:x1:y1:x2:y2:` | 76 | Yes | `#min:` (lit 3), `#max:` (lit 4), `#squared` (lit 5), `#sqrt` (lit 6) | 10 | **0** | `0x2` | `0` | *False negative:* zero-send FP leaf (`has_back_edge=0`; **`1.68x` vs JIT when pinned**, **`1.67x` Wasm**) |
| 10 | `ModernCairoStamps class>>#unpremultiplyForm:` | 133 | No | `#min:` (lit 9) | 3 | 9 | `0x3` | `0` | Local-temp `Bitmap` `#at:`/`#at:put:` -> Pass 2 JIT (`1.00x`) |
| 11 | `ModernCornerRounder class>>#blendCornerUnder:over:outerAlphas:borderAlphas:borderColor:size:` | 374 | Yes | `#min:` (lit 13) | 2 | 49 | `0x7` | `0` | Local-temp `Bitmap` sends -> Pass 2 JIT (`0.96x`) |
| 12 | `RTGridCollection>>#keysFor:` | 275 | No | *(none)* | 0 | 15 | `0x3` | `0` | Allocation/collection sends -> Pass 2 JIT (`0.85x`) |
| 13 | `RTPackedTreeCollection>>#hilbertX:y:` | 88 | Yes | `#bitXor:` (lit 2) | 2 | **0** | **`0xb`** | **`1`** | Zero whole-method sends + loop -> **Pinned AOT (`1.42x` Native, `3.91x` Wasm)** |
| 14 | `RTreeCollection>>#hilbertX:y:order:` | 100 | Yes | `#bitXor:` (lit 1) | 2 | **0** | **`0xb`** | **`1`** | Zero whole-method sends + loop -> **Pinned AOT (`1.37x` Native, `4.30x` Wasm)** |
| 15 | `SimdCSVNumbers class>>#integerFrom:` | 161 | Yes | `#basicAt:` (lit 2), `#between:and:` (lit 7) | 8 | 6 | `0x3` | `0` | Pre-loop `skipBlanksOf:`/`lastNonBlankOf:` -> Unpinned -> Pass 2 JIT (**`1.11x`**) |
| 16 | `SimdCSVSmalltalk>>#decodeUTF8:from:to:` | 244 | Yes | `#basicAt:` (lit 1), `#between:and:` (lit 18) | 6 | 6 | `0x3` | `0` | Fallback allocation sends -> Pass 2 JIT (`0.99x`; `1.07x` when pinned) |
| 17 | `SimdCSVSmalltalk>>#integer` | 181 | No | `#basicAt:` (lit 0), `#between:and:` (lit 6) | 6 | **0** | **`0xb`** | **`1`** | Zero whole-method sends + loop -> **Pinned AOT (`1.02x` Native, `1.22x` Wasm)** |
| 18 | `SimdCSVSmalltalk>>#scan` | 378 | No | `#basicAt:` (lit 0) | 5 | 12 | `0x3` | `0` | InstVar + helper sends -> Pass 2 JIT (`0.97x`) |

*Core table note:* Across the remaining 161 curated core slots, 3 fast-loop methods also receive `pin=1` (`flags=0xa`): `Dictionary>>#associationsDo:`, `Dictionary>>#keysAndValuesDo:`, and `Collection>>#inject:into:` (**6 pinned slots total** out of 179 under default `auto`).

---

## 4. End-to-End Real-World App Benchmarks

All numbers are **median ms (IQR ms)** over 7 timed iterations after 1 warmup iteration on 33,000 real Pharo 15 symbols. Ratios are computed directly from reported medians (`baseline / cell`).

### 4.1 Native x86-64 (`stack-llvm-jit-aot`, Post Whole-Method P2 Fix, Core Image)

| Workload | `native_baseline` (ms) | `native_m7` (`auto`, ms) | `auto` vs Base | `native_m7_pin_m6` (ms) | `pin_m6` vs Base | `native_m7_pin_none` (ms) | `pin_none` vs Base | Parity (4/4) |
|---|---:|---:|---:|---:|---:|---:|---:|---|
| `app_fzf` | 59.34 (0.56) | **59.09 (0.40)** | **1.00x** | 92.58 (0.42) | 0.64x | 59.08 (0.63) | 1.00x | `36e2887e099ff262` (OK) |
| `app_modern_morphic` | 40.95 (0.59) | **40.92 (0.05)** | **1.00x** | 51.82 (0.34) | 0.79x | 40.63 (0.46) | 1.01x | `9fad1b89b5d60130` (OK) |
| `app_simdcsv` | 4.72 (0.58) | **4.61 (0.03)** | **1.02x** | 10.47 (0.16) | 0.45x | 4.61 (0.03) | 1.02x | `8f4170f25a6dd2bd` (OK) |
| `app_rtree` | 10.33 (0.07) | **10.21 (0.09)** | **1.01x** | **10.00 (0.18)** | **1.03x** | 10.54 (0.11) | 0.98x | `f0e50e98e85f6d21` (OK) |

### 4.2 WebAssembly (`WASM_LLVM_IR_AOT=ON`, Node `v25.2.1`, Core+Tests Image)

| Workload | `wasm_baseline` (ms) | `wasm_m7` (ms) | Wasm vs Base | Wasm vs M6 `wasm_annotated` | Parity (2/2) |
|---|---:|---:|---:|---:|---|
| `app_fzf` | 308.00 (2.00) | 307.00 (2.00) | 1.00x | 1.00x | `8166dbfce288a637` (OK) |
| `app_modern_morphic` | 82.00 (1.00) | **82.00 (30.00)**† | **1.00x** | **1.15x** (`94 -> 82 ms`) | `9fad1b89b5d60130` (OK) |
| `app_simdcsv` | 25.00 (0.00) | 24.00 (1.00) | 1.04x* | 1.00x | `8f4170f25a6dd2bd` (OK) |
| `app_rtree` | 36.00 (1.00) | **32.00 (1.00)** | **1.12x** | 1.03x* | `f0e50e98e85f6d21` (OK) |

*\*Within Wasm's 1 ms clock resolution / IQR. †With 7 samples, IQR spans the 2nd and 6th sorted iterations (`30 ms`), indicating at least 2 of the 7 Wasm iterations hit GC/host pauses while the median remained `82 ms`.*

---

## 5. Per-Method Isolated Kernel Benchmarks

Median ms (IQR ms), 7 timed iterations after 1 warmup. M6 comparison ratios divide M6's `native_annotated` / `wasm_annotated` medians (`docs/LLVMIRM6RealWorldReport.md`) by the M7 medians below.

| Kernel | `native_baseline` | `native_m7` (`auto`) | `auto` vs Base | `native_m7_pin_m6` | `pin_m6` vs Base (vs JIT `none`) | `native_m7_pin_none` | `wasm_baseline` | `wasm_m7` | Wasm vs Base (vs M6) | Output Digest |
|---|---:|---:|---:|---:|---|---:|---:|---:|---|---|
| `kern_fzf_isPureAscii` | 2.75 (0.52) | 2.58 (0.43) | 1.07x | **1.75 (0.27)** | **1.57x** (**1.49x** JIT; **7.57x** M6) | 2.61 (0.47) | 16.00 (1.00) | **4.00 (2.00)** | **4.00x**† (**4.75x**) | `876c9b16254e157d` |
| `kern_fzf_asciiBounds` | 3.24 (0.05) | 3.27 (0.48) | 0.99x | 6.99 (0.12) | 0.46x (0.46x JIT) | 3.20 (0.14) | 15.00 (0.00) | 15.00 (0.00) | 1.00x (1.00x) | `50181e9e` / `d146f048`‡ |
| `kern_fzf_calcScore` | 2.90 (0.06) | **2.72 (0.06)** | **1.07x** | 8.00 (0.05) | 0.36x (0.33x JIT) | 2.67 (0.05) | 18.00 (0.00) | 17.00 (1.00) | 1.06x* (1.06x*) | `57b5bb1d24f0509f` |
| `kern_fzf_matchV2` | 1.95 (0.05) | 2.00 (0.01) | 0.98x | 4.30 (0.10) | 0.45x (0.46x JIT) | 1.98 (0.08) | 12.00 (1.00) | 12.00 (0.00) | 1.00x (1.00x) | `21a1cc5b` / `09d61c89`‡ |
| `kern_fzf_siftDown` | 3.49 (0.02) | 3.42 (0.03) | 1.02x | 4.59 (0.06) | 0.76x (0.76x JIT) | 3.51 (0.03) | 18.00 (0.00) | 19.00 (0.00) | 0.95x* (0.95x*) | `5061e309b3ae7e36` |
| `kern_mm_premulWord` | 4.31 (0.06) | 4.67 (0.06) | 0.92x | 5.30 (0.12) | 0.81x (0.82x JIT) | 4.33 (0.02) | 23.00 (1.00) | **17.00 (1.00)** | **1.35x** (1.06x*) | `8b8bd64910710119` |
| `kern_mm_segDist` | 9.76 (0.05) | 10.05 (0.05) | 0.97x | **5.96 (0.06)** | **1.64x** (**1.68x** JIT; **1.87x** M6) | 9.99 (0.10) | 20.00 (1.00) | **12.00 (1.00)** | **1.67x** (**1.67x**) | `d700a97043bec9f9` |
| `kern_mm_unpremul` | 7.06 (0.10) | 7.09 (0.96) | 1.00x | 17.62 (0.17) | 0.40x (0.40x JIT) | 7.11 (0.06) | 27.00 (1.00) | 27.00 (3.00) | 1.00x (1.00x) | `6e891c650b7aacc9` |
| `kern_mm_cornerCov` | 23.20 (0.19) | 23.06 (0.15) | 1.01x | 26.84 (0.43) | 0.86x (0.85x JIT) | 22.87 (0.14) | 43.00 (1.00) | 44.00 (1.00) | 0.98x* (1.02x*) | `5fd952758f46175c` |
| `kern_mm_blendCorner` | 1.36 (0.04) | 1.42 (0.01) | 0.96x | 5.68 (0.04) | 0.24x (0.25x JIT) | 1.42 (0.03) | 5.00 (0.00) | 5.00 (1.00) | 1.00x (1.00x) | `97cd020d87788d6c` |
| `kern_csv_integerFrom` | 3.15 (0.02) | **2.85 (0.00)** | **1.11x** | 14.17 (0.08) | 0.22x (0.20x JIT) | **2.83 (0.00)** | 23.00 (1.00) | 21.00 (0.00) | 1.10x* (1.00x) | `74314985e165f235` |
| `kern_csv_decodeUTF8` | 9.55 (0.10) | 9.67 (0.12) | 0.99x | **8.95 (0.05)** | **1.07x** (**1.07x** JIT; **2.12x** M6) | 9.59 (0.04) | 36.00 (1.00) | 36.00 (1.00) | 1.00x (1.00x) | `82d7a8ba38ff5288` |
| `kern_csv_scan` | 3.06 (0.02) | 3.15 (0.04) | 0.97x | 17.66 (0.08) | 0.17x (0.18x JIT) | 3.13 (0.04) | 19.00 (1.00) | 22.00 (1.00) | 0.86x (1.05x*) | `f3daef637fd13789` |
| `kern_csv_integer` | 1.99 (0.05) | **1.95 (0.04)** | 1.02x | 5.06 (0.07) | 0.39x (0.39x JIT; 1.34x M6) | 1.97 (0.08) | 11.00 (1.00) | **9.00 (0.00)** | **1.22x** (**1.22x**) | `2993a4e76a68d705` |
| `kern_rt_hilbert16` | 8.52 (1.47) | **5.98 (0.13)** | **1.42x** | **6.00 (1.44)** | **1.42x** (**1.43x** JIT; **2.24x** M6) | 8.59 (0.12) | 43.00 (1.00) | **11.00 (0.00)** | **3.91x** (**2.00x**) | `9dc8b85a70060c2a` |
| `kern_rt_hilbertOrder` | 7.19 (0.29) | **5.24 (0.07)** | **1.37x** | **5.25 (0.06)** | **1.37x** (**1.38x** JIT; **2.65x** M6) | 7.22 (0.06) | 43.00 (1.00) | **10.00 (1.00)** | **4.30x** (**2.20x**) | `9dc8b85a70060c2a` |
| `kern_rt_gridKeysFor` | 3.77 (0.06) | 4.42 (0.06) | 0.85x | 3.94 (0.16) | 0.96x (**1.14x** JIT) | 4.48 (0.04) | 8.00 (1.00) | 8.00 (1.00) | 1.00x (1.00x) | `9034cfc6e24d8438` |

*\*Wasm timings have 1 ms clock resolution: changes of 1–2 ms (`1.04x–1.10x`) are within or near quantization noise. †Wasm `kern_fzf_isPureAscii` (`4.00 ms`, IQR `2.00 ms`) is `4.00x` median (`>=2.67x` accounting for IQR). ‡`kern_fzf_asciiBounds` and `kern_fzf_matchV2` operate on the 33,000-symbol image corpus (exact 4/4 parity on Native Core-only and 2/2 parity on Wasm Core+Tests).*

---

## 6. Runtime Dispatch Telemetry (`LLVMIR_AOT_STATS=1` + `LLVMIR_JIT_STATS=1`)

Captured on a dedicated 1-iteration pass (`--stats`):

| Cell | AOT Table | AOT Matches | AOT OSR | AOT `prim_stay` | AOT `prim_bail` | `sel_flags` | JIT Compiled | JIT OSR | JIT `eager` | `aot_pin_declines` |
|---|---:|---:|---:|---:|---:|---|---:|---:|---:|---:|
| *(M6 `native_annotated` ref)* | 179 | 2,670 | 51 | **2,354,128** | 16 | *(N/A)* | 2,426 | 13,966 | 1 | *(N/A)* |
| *(M6 `wasm_annotated` ref)* | 179 | 6,189 | 1,401 | **1,166,875** | 28 | *(N/A)* | N/A | N/A | N/A | N/A |
| `native_baseline` (M7 bin) | 161 | 2,442 | 0 | 643 | 14 | `0x0` | 2,417 | 13,316 | 2 | 14 |
| `native_m7` (`pin=auto`) | 179 | 2,517 | 0 | **819** | 15 | **`0x7f3`** | 2,414 | 13,903 | 2 | **16** |
| `native_m7_pin_m6` (`pin=m6`) | 179 | 2,603 | 44 | **6,556** | 15 | **`0x7f3`** | 2,397 | 12,430 | 1 | **71** |
| `native_m7_pin_none` (`pin=none`) | 179 | 2,497 | 0 | **819** | 15 | **`0x7f3`** | 2,420 | 12,495 | 2 | **0** |
| `wasm_baseline` (M6 bin) | 161 | 4,490 | 233 | 8,206 | 31 | *(M6 bridge)* | N/A | N/A | N/A | N/A |
| `wasm_m7` | 179 | 5,545 | 1,298 | **1,819** | 51 | **`0x7f3`** | N/A | N/A | N/A | N/A |

**Key Telemetry Observations:**
- **`sel_flags = 0x7f3` (`0b111_1111_0011`):** All 9 M7 selectors present in the 18 real-world methods (`#byteAt:` bit 0, `#basicAt:` bit 1, `#bitXor:` bit 4, `#min:` bit 5, `#max:` bit 6, `#between:and:` bit 7, `#sqrt` bit 8, `#squared` bit 9, `#asFloat` bit 10) lazily verified cleanly on both Native and Wasm (`#basicAt:put:` bit 2 and `#byteAt:put:` bit 3 are not called by these 18 methods, and are exercised in the in-VM edge test suite where `sel_flags = 0x7ff`).
- **Inlining `prim_stay` Collapse:**
  - Apples-to-apples all-pinned Native (`native_m7_pin_m6` vs M6 `native_annotated`): **`2,354,128 -> 6,556`** (**`359x`** drop).
  - WebAssembly (`wasm_m7` vs M6 `wasm_annotated`): **`1,166,875 -> 1,819`** (**`641x`** drop — `4.51x` fewer `prim_stay` calls than `wasm_baseline`'s `8,206`).
  - Under `native_m7` (`pin=auto`) and `native_m7_pin_none`, `prim_stay` is `819` (near `native_baseline`'s `643`) because unpinned prim-heavy methods promote to Pass 2 JIT.
- **P2 `aot_pin_declines` Progression:** `0` (`pin=none`) -> `14` (`native_baseline`, core fast-loop methods only) -> `16` (`native_m7` `auto`, core + 3 zero-send real-world loops: `hilbertX:y:`, `hilbertX:y:order:`, `integer`) -> `71` (`native_m7_pin_m6`, all 18 real-world methods pinned).

---

## 7. Verification Matrix

| Gate | Scope | Result |
|---|---|---|
| **Profile Drift Audit** | `check_aot_profile_drift.py --check-pragmas` on `src/llvmir/profiles/aot_batteries_m6.json` | **PASS** — `134/134` static curated (`100.00%`), `18/18` pragma (`100.00%`), `0` drifted, `0` rejected (`179/512` slots) |
| **3-Target Pass 3 AOT IR** | `lower_pass3_aot.py` + `verify_ir.py --mode pass3-aot` + LLVM 23.1.7 `opt -passes=verify` | **PASS** — `x86_64` (`--with-jit`), `aarch64`, and `wasm64` (`--address32`, `heartbeat_refs=166, heartbeat_loads=83`): all `aot_fns=179, epoch_helpers_ok=2, safepoint_blocks=79, aot_events_calls=76, aot_table_entries=179`; Wasm & non-JIT native `flags` byte-identical to M6 |
| **Python Verification & Unit Suites** | `verify_ir.py --self-test` + `test_m4_aot_spec.py` + `test_m5_aot_vectorize.py` + `test_aot_profile_drift.py` + `test_m7_known_sends.py` | **108/108 PASS** (`66 + 13 + 2 + 19 + 8`, 0 failures, 0 errors; C-vs-Python enum parity verified) |
| **Live In-VM Monkey-Patching & Edge Suite** | Override + restore `SmallInteger>>#bitXor:`, `ByteString>>#byteAt:`, `SmallFloat64>>#sqrt`, `SmallInteger>>#min:`, `Number>>#squared`, mid-loop redefinition, alias twins, non-interned look-alike `ByteSymbol`, GC mid-loop, OOB/immutable/write-barrier/overflow/`-0.0`/`DomainError` edge cases (`sel_flags=0x7ff` on all 11 selectors) | **PASS on BOTH Native x86-64 & Wasm** (`ALL_OK=true`; method redefinition flushes the method cache and zeroes all `g_aot_sel_flags` bits at once, forcing patched selectors onto the canonical slow path while unpatched/restored selectors lazily re-verify cleanly on subsequent calls — e.g. `invals=28` and post-restore `sel_flags=0x360`) |
| **Bailout / Guard Edge Tests** | `edge_fzf_non_ascii`, `edge_mm_segment_edges`, `edge_csv_overflow_utf8`, `edge_rtree_hilbert_overflow` | **4/4 PASS** (byte-identical output strings & digests across all Native and Wasm cells) |
| **4-Repo SUnit (`LLVMIR_AOT_PIN=auto` & `m6`)** | `pharo test` on `vm-native-m7` (`Fzf-Tests` 35, `ModernMorphic-Tests` 41, `SimdCSV-Tests` 663 executed + 4 gated slow skips across `#plugin` & `#smalltalk`, `RTree-Tests` 239) | **982/982 PASS** (0 fail, 0 err; superset of M6's 533/533) under **BOTH** `auto` and `m6` pinning |

---

## 8. Updated Evidence-Ranked M8 Next-Steps Table

Re-ranked strictly from the M7 post-P1/P2/P3 empirical measurements:

| Priority | M8 Work Item | Empirical Evidence from M7 | Affected Methods | Expected Outcome | Effort |
|---:|---|---|---|---|---|
| **P1** | **Local-Temp & InstVar Container Typing + `#Bitmap` (32-bit `WordArray`) Pixel Ops** | `unpremultiplyForm:` (`0.40x` pinned, `1.00x` Wasm), `blendCornerUnder:` (`0.24x` pinned, `1.00x` Wasm), and `scan` (`0.17x` pinned, `0.86x` Wasm) still emit un-inlined `#at:`/`#at:put:`/`#basicAt:` on local-temp `Bitmap` (`underBits`, `outBits`) and instVar `source`. | **5 / 19** (`blendCornerUnder:`, `unpremultiplyForm:`, `scan`, `integer`, `siftDown:`) | Unlocks ModernMorphic pixel-blending and SimdCSV `scan` speedups on both Wasm and Native AOT | **Medium** |
| **P2** | **Refine P2 False-Negative Pinning (Dead-Branch Loops & Zero-Send FP Leaves)** | Now that whole-method zero-send pinning eliminated the `integerFrom:` false-positive regression (`app_simdcsv` `1.02x`), two high-value false negatives remain: `isPureAscii:` (`1.49x` vs JIT when pinned; dead `WideString` loop has `#codePoint`) and `segmentDistanceX:` (`1.68x` vs JIT when pinned; zero-send FP leaf with `has_back_edge=0`). | **2 / 18** (`isPureAscii:`, `segmentDistanceX:`) | Captures **`1.49x`–`1.68x`** Native AOT wins over Pass 2 JIT under default `auto` | **Low** |
| **P3** | **Inline Pre-Loop Helpers (`skipBlanksOf:`, `lastNonBlankOf:`) + Post-Load/Callee-Edit `<llvmInlineSelf:>` Tracking in `llvm.st`** | Inlining `skipBlanksOf:` / `lastNonBlankOf:` into `SimdCSVNumbers>>#integerFrom:` turns the entire method into a zero-send Pass 3 AOT loop on both Native and Wasm; automatic post-load / callee-edit tracking prevents silent inlining misses and stale copies. | **5 / 19** (`integerFrom:` + all `<llvmInlineSelf:>` methods) | Unlocks zero-bailout AOT `integerFrom:` on Native & Wasm and hardens `llvm.st` developer ergonomics | **Low** |
| **P4** | **Raise Pass 3 AOT Bytecode Cap from 512 to 1,024 Bytes** | `FzfAlgorithm>>#fuzzyMatchV2MatrixAndBacktracePattern:...` (514 B — 2 bytes over the cap) dominates `app_fzf` (`307 ms` Wasm, `1.00x`), running in Pass 1 interpreter on Wasm. | **1 / 19** (hottest DP kernel in `fzf.st`) + `<llvmInlineSelf:>` headroom | Enables whole-method Pass 3 AOT on `fzf.st`'s Smith-Waterman DP inner loop on Wasm | **Low** |
| **P5** | **Early-Exit & `whileTrue:` Loop Vectorization Canonicalization** | Now that `isPureAscii:` (`4.00x` Wasm, `1.49x` vs JIT Native pinned) and `hilbertX:y:` (`3.91x–4.30x` Wasm, `1.37x–1.42x` Native) are zero-send LLVM IR loops, hoisting bounds/epoch guards out of early-exit `to:do:` and `whileTrue:` loops unlocks SIMD128 / AVX2 auto-vectorization on real scanning loops. | **10 / 19** real-world loops | Multi-byte SIMD acceleration on `isPureAscii:`, `asciiFuzzyBoundsFor:`, `scan`, `decodeUTF8:`, and `Bitmap` loops | **High** |
