/* main.c - Native x86-64 verification & benchmark driver for the
 *          Unified LLVM IR Instruction Representation prototype.
 *
 * Tests and benchmarks all 4 tiers derived from ONE canonical LLVM IR file
 * (build/canonical.ll):
 *   1. Pass 1 (Switch):        switch-loop interpreter
 *   2. Pass 1 (Threaded):      ghccc + musttail threaded interpreter (TOS=0/1)
 *   3. Pass 2 (Copy-and-Patch): zero-LLVM runtime stencil JIT (TOS=0/1 + fusion + W^X)
 *   4. Pass 3 (Offline AOT):   whole-method LLVM IR -> opt -O3 native code
 *
 * Also verifies:
 *   - Copy-and-Patch compile latency in microseconds
 *   - Cross-tier interop (Interpreted -> Copy-and-Patch JIT -> AOT -> Interpreted)
 *   - Uniform thisContext-style frame walking across mixed tiers
 *   - Spur moving-GC object relocation updating W^X JIT data pools without remapping code
 */
#define _POSIX_C_SOURCE 200809L
#include "vm_types.h"
#include "stencils_x86_64.h"
#include "benchmarks.c"

#include <assert.h>
#include <stdio.h>
#include <time.h>

extern int  jit_compile_method(VMState *vm, CompiledMethod *m);
extern void jit_free_method(CompiledMethod *m);

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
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
    int use_switch = (tier == 0) ? 1 : (tier == 4 ? 2 : 0);
    suite_set_tier(vm, tier);

    /* 1. benchFib(20) == 21891 */
    Oop r_fib = run_method(vm, &s->m_fib, use_switch, SMI_FROM(20), 0, NULL);
    int64_t exp_fib = expected_bench_fib(20);
    if (SMI_TO_I64(r_fib) != exp_fib) {
        fprintf(stderr, "FAIL [%s] benchFib(20): got %lld, expected %lld\n",
                label, (long long)SMI_TO_I64(r_fib), (long long)exp_fib);
        exit(1);
    }

    /* 2. sieve(8191) == 1899 primes */
    reset_sieve_flags(s->sieve_flags);
    Oop sieve_args[2] = { (Oop)(uintptr_t)s->sieve_flags, SMI_FROM(8191) };
    Oop r_sieve = run_method(vm, &s->m_sieve, use_switch, (Oop)(uintptr_t)s->bench_rcvr, 2, sieve_args);
    if (SMI_TO_I64(r_sieve) != 1899) {
        fprintf(stderr, "FAIL [%s] sieve(8191): got %lld, expected 1899\n",
                label, (long long)SMI_TO_I64(r_sieve));
        exit(1);
    }

    /* 3. sumLoop(10000) == 50005000 */
    Oop sum_args[1] = { SMI_FROM(10000) };
    Oop r_sum = run_method(vm, &s->m_sumLoop, use_switch, (Oop)(uintptr_t)s->bench_rcvr, 1, sum_args);
    if (SMI_TO_I64(r_sum) != 50005000LL) {
        fprintf(stderr, "FAIL [%s] sumLoop(10000): got %lld, expected 50005000\n",
                label, (long long)SMI_TO_I64(r_sum));
        exit(1);
    }

    /* 4. Point ivar read/write: x=10, y=20, dx=5 -> x=15, y=35 */
    s->point_obj->slots[0] = SMI_FROM(10);
    s->point_obj->slots[1] = SMI_FROM(20);
    Oop pt_args[1] = { SMI_FROM(5) };
    Oop r_pt = run_method(vm, &s->m_pointStep, use_switch, (Oop)(uintptr_t)s->point_obj, 1, pt_args);
    if (SMI_TO_I64(r_pt) != 35 || SMI_TO_I64(s->point_obj->slots[0]) != 15) {
        fprintf(stderr, "FAIL [%s] pointStep: got %lld\n", label, (long long)SMI_TO_I64(r_pt));
        exit(1);
    }

    /* 5. Call chain mixedTop(7): ((7 + 1) * 2 + 10) + 5 = 31 */
    Oop mix_args[1] = { SMI_FROM(7) };
    Oop r_mix = run_method(vm, &s->m_mixedTop, use_switch, (Oop)(uintptr_t)s->bench_rcvr, 1, mix_args);
    if (SMI_TO_I64(r_mix) != 31) {
        fprintf(stderr, "FAIL [%s] mixedTop(7): got %lld, expected 31\n",
                label, (long long)SMI_TO_I64(r_mix));
        exit(1);
    }

    /* 6. Literal heap array access: gcLitRead(3) == 333 */
    Oop gc_args[1] = { SMI_FROM(3) };
    Oop r_gc = run_method(vm, &s->m_gcLitRead, use_switch, (Oop)(uintptr_t)s->bench_rcvr, 1, gc_args);
    if (SMI_TO_I64(r_gc) != 333) {
        fprintf(stderr, "FAIL [%s] gcLitRead(3): got %lld, expected 333\n",
                label, (long long)SMI_TO_I64(r_gc));
        exit(1);
    }

    printf("  ok - %-22s (fib=21891, sieve=1899, sum=50005000, ivar=35, chain=31, lit=333)\n", label);
}

static void check_cross_tier_and_gc(VMState *vm, BenchSuite *s) {
    /* Mix all 3 uniform-ABI tiers in ONE call stack:
     *   mixedTop  -> Pass 1 (ghccc+musttail interpreter)
     *   mixedMid  -> Pass 2 (Copy-and-Patch JIT)
     *   mixedLeaf -> Pass 3 (Offline AOT)
     * Set safepoint_countdown = 1 so mixedLeaf triggers vm_walk_frames() at its first back-edge! */
    vm_reset_ics(vm);
    s->m_mixedTop.active_entry  = vm->interp_enter_s0;
    s->m_mixedMid.active_entry  = s->m_mixedMid.jit_code;
    s->m_mixedLeaf.active_entry = s->m_mixedLeaf.aot_code;
    vm->safepoint_countdown = 1;
    vm->last_walk_depth = 0;

    Oop args[1] = { SMI_FROM(7) };
    Oop r = run_method(vm, &s->m_mixedTop, 0, (Oop)(uintptr_t)s->bench_rcvr, 1, args);
    if (SMI_TO_I64(r) != 31) {
        fprintf(stderr, "FAIL cross-tier interop: got %lld, expected 31\n", (long long)SMI_TO_I64(r));
        exit(1);
    }
    if (vm->last_walk_depth != 3 ||
        strcmp(vm->last_walk_names[0], "mixedLeaf") != 0 ||
        strcmp(vm->last_walk_names[1], "mixedMid") != 0 ||
        strcmp(vm->last_walk_names[2], "mixedTop") != 0) {
        fprintf(stderr, "FAIL thisContext frame walk: depth=%u [%s, %s, %s]\n",
                vm->last_walk_depth,
                vm->last_walk_depth > 0 ? vm->last_walk_names[0] : "-",
                vm->last_walk_depth > 1 ? vm->last_walk_names[1] : "-",
                vm->last_walk_depth > 2 ? vm->last_walk_names[2] : "-");
        exit(1);
    }
    printf("  ok - Cross-tier interop     (Interp->JIT->AOT = 31; thisContext walk: %s@%u -> %s@%u -> %s@%u)\n",
           vm->last_walk_names[0], vm->last_walk_pcs[0],
           vm->last_walk_names[1], vm->last_walk_pcs[1],
           vm->last_walk_names[2], vm->last_walk_pcs[2]);

    /* Also test JIT -> Interp -> JIT! */
    vm_reset_ics(vm);
    s->m_mixedTop.active_entry  = s->m_mixedTop.jit_code;
    s->m_mixedMid.active_entry  = vm->interp_enter_s0;
    s->m_mixedLeaf.active_entry = s->m_mixedLeaf.jit_code;
    vm->safepoint_countdown = 1;
    vm->last_walk_depth = 0;
    Oop r2 = run_method(vm, &s->m_mixedTop, 0, (Oop)(uintptr_t)s->bench_rcvr, 1, args);
    if (SMI_TO_I64(r2) != 31 || vm->last_walk_depth != 3) {
        fprintf(stderr, "FAIL JIT->Interp->JIT: r=%lld depth=%u\n", (long long)SMI_TO_I64(r2), vm->last_walk_depth);
        exit(1);
    }
    printf("  ok - Cross-tier interop     (JIT->Interp->JIT = 31; thisContext walk depth=%u)\n", vm->last_walk_depth);

    /* Test Spur Moving GC relocation with W^X Copy-and-Patch code page (never remapped writable!) */
    s->m_gcLitRead.active_entry = s->m_gcLitRead.jit_code;
    Oop gc_args[1] = { SMI_FROM(2) };
    Oop before = run_method(vm, &s->m_gcLitRead, 0, (Oop)(uintptr_t)s->bench_rcvr, 1, gc_args);
    VMObject *old_ptr = s->gc_array;
    s->gc_array = vm_gc_relocate_object(vm, s->gc_array);
    Oop after = run_method(vm, &s->m_gcLitRead, 0, (Oop)(uintptr_t)s->bench_rcvr, 1, gc_args);
    if (SMI_TO_I64(before) != 222 || SMI_TO_I64(after) != 222 || s->gc_array == old_ptr) {
        fprintf(stderr, "FAIL Spur GC relocate: before=%lld after=%lld\n",
                (long long)SMI_TO_I64(before), (long long)SMI_TO_I64(after));
        exit(1);
    }
    printf("  ok - Spur Moving GC W^X     (relocated literal %p -> %p; JIT still reads 222)\n",
           (void *)old_ptr, (void *)s->gc_array);
}

typedef struct {
    const char *name;
    double fib_ms;
    double fib_msends;
    double sieve_ms;
    double sum_ms;
} BenchResult;

static BenchResult run_bench_tier(VMState *vm, BenchSuite *s, const char *label, int tier) {
    int use_switch = (tier == 0) ? 1 : (tier == 4 ? 2 : 0);
    suite_set_tier(vm, tier);

    /* Warmup */
    run_method(vm, &s->m_fib, use_switch, SMI_FROM(18), 0, NULL);
    reset_sieve_flags(s->sieve_flags);
    Oop sieve_args[2] = { (Oop)(uintptr_t)s->sieve_flags, SMI_FROM(8191) };
    run_method(vm, &s->m_sieve, use_switch, (Oop)(uintptr_t)s->bench_rcvr, 2, sieve_args);
    Oop sum_warm[1] = { SMI_FROM(10000) };
    run_method(vm, &s->m_sumLoop, use_switch, (Oop)(uintptr_t)s->bench_rcvr, 1, sum_warm);

    /* 1. benchFib(30): 2,692,537 sends (Pharo tinyBenchmarks metric!) */
    const int64_t fib_n = 30;
    const int64_t fib_expected = expected_bench_fib(fib_n);
    double t0 = now_sec();
    Oop r_fib = run_method(vm, &s->m_fib, use_switch, SMI_FROM(fib_n), 0, NULL);
    double fib_s = now_sec() - t0;
    assert(SMI_TO_I64(r_fib) == fib_expected);

    /* 2. sieve(8191) x 500 iterations */
    const int sieve_iters = 500;
    t0 = now_sec();
    for (int it = 0; it < sieve_iters; it++) {
        reset_sieve_flags(s->sieve_flags);
        Oop r_s = run_method(vm, &s->m_sieve, use_switch, (Oop)(uintptr_t)s->bench_rcvr, 2, sieve_args);
        assert(SMI_TO_I64(r_s) == 1899);
    }
    double sieve_s = now_sec() - t0;

    /* 3. sumLoop(20_000_000) */
    const int64_t sum_n = 20000000LL;
    Oop sum_args[1] = { SMI_FROM(sum_n) };
    t0 = now_sec();
    Oop r_sum = run_method(vm, &s->m_sumLoop, use_switch, (Oop)(uintptr_t)s->bench_rcvr, 1, sum_args);
    double sum_s = now_sec() - t0;
    assert(SMI_TO_I64(r_sum) == (sum_n * (sum_n + 1)) / 2);

    BenchResult br;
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

    printf("=== Unified LLVM IR Instruction Representation Prototype (Native x86-64) ===\n");
    printf("Stencils: x86-64 = %d stencils (zero LLVM at runtime)\n\n", ST_X86_64_COUNT);

    /* Measure Copy-and-Patch compilation time across all 8 methods */
    double c0 = now_sec();
    size_t total_jit_bytes = 0;
    for (uint32_t i = 0; i < vm.num_methods; i++) {
        if (!jit_compile_method(&vm, vm.methods[i])) {
            fprintf(stderr, "FAIL: jit_compile_method(%s)\n", vm.methods[i]->name);
            return 1;
        }
        total_jit_bytes += vm.methods[i]->jit_code_size;
    }
    double compile_us = (now_sec() - c0) * 1e6;
    printf("[Copy-and-Patch JIT] Compiled %u SistaV1 methods (%zu bytes native code) in %.1f us (%.1f us/method)\n\n",
           vm.num_methods, total_jit_bytes, compile_us, compile_us / (double)vm.num_methods);

    printf("[Correctness & Uniform-Frame Checks]\n");
    check_correctness(&vm, &s, "Pass 1: Switch Interp",   0);
    check_correctness(&vm, &s, "Pass 1: Switch+TOS",      4);
    check_correctness(&vm, &s, "Pass 1: ghccc+musttail",  1);
    check_correctness(&vm, &s, "Pass 2: Copy-and-Patch",  2);
    check_correctness(&vm, &s, "Pass 3: Offline AOT -O3", 3);
    check_cross_tier_and_gc(&vm, &s);

    printf("\n[Native x86-64 Benchmarks]\n");
    BenchResult r0 = run_bench_tier(&vm, &s, "Pass 1: Switch Interp",   0);
    BenchResult r4 = run_bench_tier(&vm, &s, "Pass 1: Switch+TOS",      4);
    BenchResult r1 = run_bench_tier(&vm, &s, "Pass 1: ghccc+musttail",  1);
    BenchResult r2 = run_bench_tier(&vm, &s, "Pass 2: Copy-and-Patch",  2);
    BenchResult r3 = run_bench_tier(&vm, &s, "Pass 3: Offline AOT -O3", 3);

    BenchResult all[5] = { r0, r4, r1, r2, r3 };
    printf("%-25s | %10s (%8s) | %10s (%6s) | %10s (%6s)\n",
           "Tier (from canonical.ll)", "fib(30)", "Msend/s", "sieve x500", "speedup", "sumLoop 20M", "speedup");
    printf("--------------------------+-----------------------+---------------------+---------------------\n");
    for (int i = 0; i < 5; i++) {
        printf("%-25s | %7.2f ms (%5.1f M/s) | %7.2f ms (%5.2fx) | %7.2f ms (%5.2fx)\n",
               all[i].name,
               all[i].fib_ms, all[i].fib_msends,
               all[i].sieve_ms, r0.sieve_ms / all[i].sieve_ms,
               all[i].sum_ms, r0.sum_ms / all[i].sum_ms);
    }

    for (uint32_t i = 0; i < vm.num_methods; i++) jit_free_method(vm.methods[i]);
    vm_destroy(&vm);
    return 0;
}
