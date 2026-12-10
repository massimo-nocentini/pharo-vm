/* wasm_main.c - WebAssembly verification & benchmark driver (run in Node 25).
 *
 * Tests and benchmarks 3 WebAssembly tiers compiled from ONE canonical LLVM IR
 * file (build/canonical.ll):
 *   1. Pass 1 (Wasm Switch):    switch-loop Wasm interpreter
 *   2. Pass 1 (Wasm musttail):  return_call_indirect threaded Wasm interpreter (TOS=0/1)
 *   3. Pass 3 (Wasm Offline AOT): whole-method LLVM IR -> Wasm -O3
 * Plus cross-tier interop (Wasm musttail interpreter <-> Wasm Offline AOT) with
 * uniform thisContext frame walking!
 */
#include "vm_types.h"
#include "../src/benchmarks.c"

#include <assert.h>
#include <emscripten.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static double now_sec(void) {
    return emscripten_get_now() * 1e-3;
}

static int64_t expected_bench_fib(int64_t n) {
    if (n < 2) return 1;
    return expected_bench_fib(n - 1) + expected_bench_fib(n - 2) + 1;
}

static void reset_sieve_flags(VMObject *flags) {
    for (uint32_t i = 0; i < flags->num_slots; i++) {
        flags->slots[i] = OOP_TRUE;
    }
}

static void check_correctness(VMState *vm, BenchSuite *s, const char *label, int tier) {
    /* tier: 0 = switch, 4 = switch-tos, 1 = threaded musttail, 3 = Offline AOT */
    int use_switch = (tier == 0) ? 1 : (tier == 4 ? 2 : 0);
    suite_set_tier(vm, tier);

    Oop r_fib = run_method(vm, &s->m_fib, use_switch, SMI_FROM(20), 0, NULL);
    assert(SMI_TO_I64(r_fib) == expected_bench_fib(20));

    reset_sieve_flags(s->sieve_flags);
    Oop sieve_args[2] = { (Oop)(uintptr_t)s->sieve_flags, SMI_FROM(8191) };
    Oop r_sieve = run_method(vm, &s->m_sieve, use_switch, (Oop)(uintptr_t)s->bench_rcvr, 2, sieve_args);
    assert(SMI_TO_I64(r_sieve) == 1899);

    Oop sum_args[1] = { SMI_FROM(10000) };
    Oop r_sum = run_method(vm, &s->m_sumLoop, use_switch, (Oop)(uintptr_t)s->bench_rcvr, 1, sum_args);
    assert(SMI_TO_I64(r_sum) == 50005000LL);

    Oop mix_args[1] = { SMI_FROM(7) };
    Oop r_mix = run_method(vm, &s->m_mixedTop, use_switch, (Oop)(uintptr_t)s->bench_rcvr, 1, mix_args);
    assert(SMI_TO_I64(r_mix) == 31);

    printf("  ok - %-24s (fib=21891, sieve=1899, sum=50005000, chain=31)\n", label);
}

typedef struct {
    const char *name;
    double fib_ms;
    double fib_msends;
    double sieve_ms;
    double sum_ms;
} WasmBenchResult;

static WasmBenchResult run_bench_tier(VMState *vm, BenchSuite *s, const char *label, int tier) {
    int use_switch = (tier == 0) ? 1 : (tier == 4 ? 2 : 0);
    suite_set_tier(vm, tier);

    /* Warmup */
    run_method(vm, &s->m_fib, use_switch, SMI_FROM(16), 0, NULL);
    reset_sieve_flags(s->sieve_flags);
    Oop sieve_args[2] = { (Oop)(uintptr_t)s->sieve_flags, SMI_FROM(8191) };
    run_method(vm, &s->m_sieve, use_switch, (Oop)(uintptr_t)s->bench_rcvr, 2, sieve_args);

    /* 1. benchFib(28): 1,028,457 sends */
    const int64_t fib_n = 28;
    const int64_t fib_expected = expected_bench_fib(fib_n);
    double t0 = now_sec();
    Oop r_fib = run_method(vm, &s->m_fib, use_switch, SMI_FROM(fib_n), 0, NULL);
    double fib_s = now_sec() - t0;
    assert(SMI_TO_I64(r_fib) == fib_expected);

    /* 2. sieve(8191) x 200 iterations */
    const int sieve_iters = 200;
    t0 = now_sec();
    for (int it = 0; it < sieve_iters; it++) {
        reset_sieve_flags(s->sieve_flags);
        Oop r_s = run_method(vm, &s->m_sieve, use_switch, (Oop)(uintptr_t)s->bench_rcvr, 2, sieve_args);
        assert(SMI_TO_I64(r_s) == 1899);
    }
    double sieve_s = now_sec() - t0;

    /* 3. sumLoop(10_000_000) */
    const int64_t sum_n = 10000000LL;
    Oop sum_args[1] = { SMI_FROM(sum_n) };
    t0 = now_sec();
    Oop r_sum = run_method(vm, &s->m_sumLoop, use_switch, (Oop)(uintptr_t)s->bench_rcvr, 1, sum_args);
    double sum_s = now_sec() - t0;
    assert(SMI_TO_I64(r_sum) == (sum_n * (sum_n + 1)) / 2);

    WasmBenchResult br;
    br.name       = label;
    br.fib_ms     = fib_s * 1000.0;
    br.fib_msends = ((double)fib_expected / fib_s) / 1e6;
    br.sieve_ms   = sieve_s * 1000.0;
    br.sum_ms     = sum_s * 1000.0;
    return br;
}

int main(void) {
    VMState vm;
    BenchSuite s;
    vm_init(&vm);
    suite_init(&vm, &s);

    printf("=== Unified LLVM IR Instruction Representation Prototype (WebAssembly wasm32) ===\n\n");
    printf("[Correctness & Cross-Tier Checks]\n");
    check_correctness(&vm, &s, "Wasm Pass 1: Switch",       0);
    check_correctness(&vm, &s, "Wasm Pass 1: Switch+TOS",   4);
    check_correctness(&vm, &s, "Wasm Pass 1: musttail",     1);
    check_correctness(&vm, &s, "Wasm Pass 3: Offline AOT",  3);

    /* Cross-tier interop in Wasm: musttail interpreter -> Offline AOT -> musttail interpreter */
    vm_reset_ics(&vm);
    s.m_mixedTop.active_entry  = vm.interp_enter_s0;
    s.m_mixedMid.active_entry  = s.m_mixedMid.aot_code;
    s.m_mixedLeaf.active_entry = vm.interp_enter_s0;
    vm.safepoint_countdown = 1;
    vm.last_walk_depth = 0;
    Oop args[1] = { SMI_FROM(7) };
    Oop r = run_method(&vm, &s.m_mixedTop, 0, (Oop)(uintptr_t)s.bench_rcvr, 1, args);
    assert(SMI_TO_I64(r) == 31 && vm.last_walk_depth == 3);
    printf("  ok - Wasm Cross-tier        (musttail->AOT->musttail = 31; thisContext walk depth=%u)\n",
           vm.last_walk_depth);

    printf("\n[WebAssembly (Node/V8) Benchmarks]\n");
    WasmBenchResult r0 = run_bench_tier(&vm, &s, "Wasm Pass 1: Switch",       0);
    WasmBenchResult r4 = run_bench_tier(&vm, &s, "Wasm Pass 1: Switch+TOS",   4);
    WasmBenchResult r1 = run_bench_tier(&vm, &s, "Wasm Pass 1: musttail",     1);
    WasmBenchResult r3 = run_bench_tier(&vm, &s, "Wasm Pass 3: Offline AOT",  3);

    WasmBenchResult all[4] = { r0, r4, r1, r3 };
    printf("%-25s | %10s (%8s) | %10s (%6s) | %10s (%6s)\n",
           "Wasm Tier (canonical.ll)", "fib(28)", "Msend/s", "sieve x200", "speedup", "sumLoop 10M", "speedup");
    printf("--------------------------+-----------------------+---------------------+---------------------\n");
    for (int i = 0; i < 4; i++) {
        printf("%-25s | %7.2f ms (%5.1f M/s) | %7.2f ms (%5.2fx) | %7.2f ms (%5.2fx)\n",
               all[i].name,
               all[i].fib_ms, all[i].fib_msends,
               all[i].sieve_ms, r0.sieve_ms / all[i].sieve_ms,
               all[i].sum_ms, r0.sum_ms / all[i].sum_ms);
    }

    vm_destroy(&vm);
    return 0;
}
