/* bytecodes.c - SINGLE SOURCE OF TRUTH for Pharo SistaV1 bytecodes.
 *
 * Compiled ONCE at build time with `clang -O2 -emit-llvm -S` into
 * `build/canonical.ll`.  Every execution tier is lowered automatically
 * from that single LLVM IR file:
 *   - Pass 1: Threaded Interpreter (native x86-64 ghccc+musttail & Wasm musttail)
 *   - Pass 2: Copy-and-Patch Baseline JIT stencils (x86-64 & AArch64)
 *   - Pass 3: Offline Whole-Method AOT (native x86-64 & Wasm)
 */
#include "vm_intrinsics.h"

/* -------------------------------------------------------------------------
 * Pushes (receiver, ivars, literals, temps, special constants, dup)
 * ------------------------------------------------------------------------- */
Oop bc_push_ivar(void) {
    uint32_t idx = vm_imm_slot();
    vm_stack_push(vm_get_ivar(idx));
    return vm_dispatch_next(1);
}

Oop bc_push_lit(void) {
    uint32_t idx = vm_imm_slot();
    vm_stack_push(vm_read_literal(idx));
    return vm_dispatch_next(1);
}

Oop bc_push_lit_u8(void) {
    uint32_t idx = vm_imm_u8(1);
    vm_stack_push(vm_read_literal(idx));
    return vm_dispatch_next(2);
}

Oop bc_push_temp(void) {
    uint32_t idx = vm_imm_slot();
    vm_stack_push(vm_get_temp(idx));
    return vm_dispatch_next(1);
}

Oop bc_push_temp_u8(void) {
    uint32_t idx = vm_imm_u8(1);
    vm_stack_push(vm_get_temp(idx));
    return vm_dispatch_next(2);
}

Oop bc_push_rcvr(void) {
    vm_stack_push(vm_get_receiver());
    return vm_dispatch_next(1);
}

Oop bc_push_true(void) {
    vm_stack_push(OOP_TRUE);
    return vm_dispatch_next(1);
}

Oop bc_push_false(void) {
    vm_stack_push(OOP_FALSE);
    return vm_dispatch_next(1);
}

Oop bc_push_nil(void) {
    vm_stack_push(OOP_NIL);
    return vm_dispatch_next(1);
}

Oop bc_push_zero(void) {
    vm_stack_push(SMI_FROM(0));
    return vm_dispatch_next(1);
}

Oop bc_push_one(void) {
    vm_stack_push(SMI_FROM(1));
    return vm_dispatch_next(1);
}

Oop bc_push_int_u8(void) {
    uint32_t imm = vm_imm_u8(1);
    vm_stack_push(SMI_FROM((int64_t)imm));
    return vm_dispatch_next(2);
}

Oop bc_dup(void) {
    Oop v = vm_stack_peek(0);
    vm_stack_push(v);
    return vm_dispatch_next(1);
}

/* -------------------------------------------------------------------------
 * Stores & Pops
 * ------------------------------------------------------------------------- */
Oop bc_pop_ivar(void) {
    uint32_t idx = vm_imm_slot();
    Oop v = vm_stack_pop();
    vm_set_ivar(idx, v);
    return vm_dispatch_next(1);
}

Oop bc_pop_temp(void) {
    uint32_t idx = vm_imm_slot();
    Oop v = vm_stack_pop();
    vm_set_temp(idx, v);
    return vm_dispatch_next(1);
}

Oop bc_pop_temp_u8(void) {
    uint32_t idx = vm_imm_u8(1);
    Oop v = vm_stack_pop();
    vm_set_temp(idx, v);
    return vm_dispatch_next(2);
}

Oop bc_store_temp_u8(void) {
    uint32_t idx = vm_imm_u8(1);
    Oop v = vm_stack_peek(0);
    vm_set_temp(idx, v);
    return vm_dispatch_next(2);
}

Oop bc_pop(void) {
    (void)vm_stack_pop();
    return vm_dispatch_next(1);
}

/* -------------------------------------------------------------------------
 * Returns (uniform frame pop -> caller_resume across interp/JIT/AOT)
 * ------------------------------------------------------------------------- */
Oop bc_return_rcvr(void) {
    return vm_return_value(vm_get_receiver());
}

Oop bc_return_true(void) {
    return vm_return_value(OOP_TRUE);
}

Oop bc_return_false(void) {
    return vm_return_value(OOP_FALSE);
}

Oop bc_return_nil(void) {
    return vm_return_value(OOP_NIL);
}

Oop bc_return_top(void) {
    Oop v = vm_stack_pop();
    return vm_return_value(v);
}

/* -------------------------------------------------------------------------
 * Special Arithmetic & Comparison Bytecodes (Spur 64-bit SmallInteger)
 * Exact same tagged overflow checks as src/emscripten/fastinterp/handlers.inc
 * ------------------------------------------------------------------------- */
Oop bc_send_add(void) {
    Oop a = vm_stack_pop();
    Oop r = vm_stack_pop();
    Oop res;
    if (LIKELY((r & a & 1) != 0)) {
        int64_t sum = (int64_t)((uint64_t)r + (uint64_t)a - 1ULL);
        if (LIKELY(((sum ^ r) & (sum ^ a)) >= 0)) {
            res = sum;
        } else {
            res = vm_cold_add(r, a);
        }
    } else {
        res = vm_cold_add(r, a);
    }
    vm_stack_push(res);
    return vm_dispatch_next(1);
}

Oop bc_send_sub(void) {
    Oop a = vm_stack_pop();
    Oop r = vm_stack_pop();
    Oop res;
    if (LIKELY((r & a & 1) != 0)) {
        int64_t diff = (int64_t)((uint64_t)r - (uint64_t)a + 1ULL);
        if (LIKELY(((r ^ a) & (r ^ diff)) >= 0)) {
            res = diff;
        } else {
            res = vm_cold_sub(r, a);
        }
    } else {
        res = vm_cold_sub(r, a);
    }
    vm_stack_push(res);
    return vm_dispatch_next(1);
}

Oop bc_send_mul(void) {
    Oop a = vm_stack_pop();
    Oop r = vm_stack_pop();
    Oop res;
    if (LIKELY((r & a & 1) != 0)) {
        int64_t rv = r >> 3;
        int64_t av = a >> 3;
        if (LIKELY((int64_t)(int32_t)rv == rv && (int64_t)(int32_t)av == av)) {
            int64_t prod = rv * av;
            res = (Oop)(((uint64_t)prod << 3) | 1ULL);
        } else {
            res = vm_cold_mul(r, a);
        }
    } else {
        res = vm_cold_mul(r, a);
    }
    vm_stack_push(res);
    return vm_dispatch_next(1);
}

Oop bc_send_lt(void) {
    Oop a = vm_stack_pop();
    Oop r = vm_stack_pop();
    vm_stack_push((r < a) ? OOP_TRUE : OOP_FALSE);
    return vm_dispatch_next(1);
}

Oop bc_send_gt(void) {
    Oop a = vm_stack_pop();
    Oop r = vm_stack_pop();
    vm_stack_push((r > a) ? OOP_TRUE : OOP_FALSE);
    return vm_dispatch_next(1);
}

Oop bc_send_le(void) {
    Oop a = vm_stack_pop();
    Oop r = vm_stack_pop();
    vm_stack_push((r <= a) ? OOP_TRUE : OOP_FALSE);
    return vm_dispatch_next(1);
}

Oop bc_send_ge(void) {
    Oop a = vm_stack_pop();
    Oop r = vm_stack_pop();
    vm_stack_push((r >= a) ? OOP_TRUE : OOP_FALSE);
    return vm_dispatch_next(1);
}

Oop bc_send_eq(void) {
    Oop a = vm_stack_pop();
    Oop r = vm_stack_pop();
    vm_stack_push((r == a) ? OOP_TRUE : OOP_FALSE);
    return vm_dispatch_next(1);
}

Oop bc_send_ne(void) {
    Oop a = vm_stack_pop();
    Oop r = vm_stack_pop();
    vm_stack_push((r != a) ? OOP_TRUE : OOP_FALSE);
    return vm_dispatch_next(1);
}

/* -------------------------------------------------------------------------
 * Special Array Bytecodes (1-based Spur Array at:, at:put:, size)
 * ------------------------------------------------------------------------- */
Oop bc_send_at(void) {
    Oop idx = vm_stack_pop();
    Oop rcvr = vm_stack_pop();
    Oop res;
    if (LIKELY(OOP_IS_PTR(rcvr) && OOP_IS_SMI(idx))) {
        const VMObject *obj = (const VMObject *)(uintptr_t)rcvr;
        uint64_t i = (uint64_t)(idx >> 3) - 1ULL;
        if (LIKELY(i < (uint64_t)obj->num_slots)) {
            res = obj->slots[i];
        } else {
            res = vm_cold_at(rcvr, idx);
        }
    } else {
        res = vm_cold_at(rcvr, idx);
    }
    vm_stack_push(res);
    return vm_dispatch_next(1);
}

Oop bc_send_at_put(void) {
    Oop val = vm_stack_pop();
    Oop idx = vm_stack_pop();
    Oop rcvr = vm_stack_pop();
    Oop res;
    if (LIKELY(OOP_IS_PTR(rcvr) && OOP_IS_SMI(idx))) {
        VMObject *obj = (VMObject *)(uintptr_t)rcvr;
        uint64_t i = (uint64_t)(idx >> 3) - 1ULL;
        if (LIKELY(i < (uint64_t)obj->num_slots)) {
            obj->slots[i] = val;
            res = val;
        } else {
            res = vm_cold_at_put(rcvr, idx, val);
        }
    } else {
        res = vm_cold_at_put(rcvr, idx, val);
    }
    vm_stack_push(res);
    return vm_dispatch_next(1);
}

Oop bc_send_size(void) {
    Oop rcvr = vm_stack_pop();
    const VMObject *obj = (const VMObject *)(uintptr_t)rcvr;
    vm_stack_push(SMI_FROM((int64_t)obj->num_slots));
    return vm_dispatch_next(1);
}

/* -------------------------------------------------------------------------
 * Jumps (Forward, Conditional, and SistaV1 extB Back-Edge with Safepoint)
 * ------------------------------------------------------------------------- */
Oop bc_jump_fwd_u8(void) {
    int32_t delta = (int32_t)vm_imm_u8(1);
    return vm_branch_rel(delta, 2);
}

Oop bc_jump_true_u8(void) {
    int32_t delta = (int32_t)vm_imm_u8(1);
    Oop cond = vm_stack_pop();
    return vm_branch_if_true(cond, delta, 2);
}

Oop bc_jump_false_u8(void) {
    int32_t delta = (int32_t)vm_imm_u8(1);
    Oop cond = vm_stack_pop();
    return vm_branch_if_false(cond, delta, 2);
}

Oop bc_jump_back_extb(void) {
    int32_t delta = vm_imm_i16_extb();
    vm_safepoint();
    return vm_branch_rel(delta, 4);
}

/* -------------------------------------------------------------------------
 * Monomorphic Inline-Cached Message Sends (0, 1, 2 arguments)
 * ------------------------------------------------------------------------- */
Oop bc_send_0arg(void) {
    uint32_t lit_idx = vm_imm_slot();
    return vm_send_ic(lit_idx, 0, 1);
}

Oop bc_send_1arg(void) {
    uint32_t lit_idx = vm_imm_slot();
    return vm_send_ic(lit_idx, 1, 1);
}

Oop bc_send_2arg(void) {
    uint32_t lit_idx = vm_imm_slot();
    return vm_send_ic(lit_idx, 2, 1);
}

/* -------------------------------------------------------------------------
 * Fused Superinstructions (authored once in the same canonical IR!)
 *   - fused_lt_jfalse: send< + jumpIfFalse (zero boolean materialization)
 *   - fused_le_jfalse: send<= + jumpIfFalse
 *   - fused_add_one:   pushOne + send+ (adds tagged 1 = +8 directly!)
 * ------------------------------------------------------------------------- */
Oop bc_fused_lt_jfalse(void) {
    int32_t delta = (int32_t)vm_imm_u8(2);
    Oop a = vm_stack_pop();
    Oop r = vm_stack_pop();
    return vm_branch_cond_i1((uint32_t)(!(r < a)), delta, 3);
}

Oop bc_fused_le_jfalse(void) {
    int32_t delta = (int32_t)vm_imm_u8(2);
    Oop a = vm_stack_pop();
    Oop r = vm_stack_pop();
    return vm_branch_cond_i1((uint32_t)(!(r <= a)), delta, 3);
}

Oop bc_fused_add_one(void) {
    Oop r = vm_stack_pop();
    Oop res;
    if (LIKELY((r & 1) != 0)) {
        int64_t sum = (int64_t)((uint64_t)r + 8ULL);
        if (LIKELY(((sum ^ r) & (sum ^ (int64_t)9)) >= 0)) {
            res = sum;
        } else {
            res = vm_cold_add(r, SMI_FROM(1));
        }
    } else {
        res = vm_cold_add(r, SMI_FROM(1));
    }
    vm_stack_push(res);
    return vm_dispatch_next(2);
}
