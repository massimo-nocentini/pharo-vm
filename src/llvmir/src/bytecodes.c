/* bytecodes.c - SINGLE SOURCE OF TRUTH for Pharo Spur64 SistaV1 bytecodes.
 *
 * Compiled ONCE at build time with:
 *   clang -O2 -fno-inline-functions -emit-llvm -S
 * into canonical.ll, then lowered automatically by Pass 1 (lower_pass1.py)
 * into a native x86-64 ghccc + musttail threaded interpreter with TOS=0/1
 * register caching directly inside Pharo's StackInterpreter.
 *
 * Design invariants:
 *   1. Real Spur64 object headers, forwarding checks, SmallInteger/Character/
 *      SmallFloat64 tagging, immutability bit, and remembered-set write barriers.
 *   2. Real StackInterpreter StackPage frames (FoxCallerSavedIP / FoxSavedFP /
 *      FoxMethod / FoxThisContext / FoxIFrameFlags / FoxIFReceiver), 100%
 *      compatible with Spur GC stack marking, Context marriage, and debugger.
 *   3. Speculative guards peek the stack and check all preconditions BEFORE
 *      mutating stack or heap, so any cold fallback (vm_cold_generic,
 *      vm_cold_arith_mixed, etc.) sees the exact original stack state.
 */
#include "vm_intrinsics.h"

/* =========================================================================
 * Pushes (0..83)
 * ========================================================================= */
Oop bc_push_ivar(void) {
    uint32_t idx = vm_imm_slot();
    Oop rcvr = vm_get_receiver();
    vm_stack_push((Oop)vm_mem_ldq(rcvr, SPUR_BASE_HEADER_SIZE + (int64_t)idx * 8));
    return vm_dispatch_next(1);
}

Oop bc_push_lit_var(void) {
    uint32_t idx = vm_imm_slot();
    Oop lv = vm_read_literal(idx);
    if (UNLIKELY(!OOP_IS_PTR(lv) || (vm_mem_ldw(lv, 0) & SPUR_FWD_MASK) == 0U)) {
        return vm_cold_generic();
    }
    vm_stack_push((Oop)vm_mem_ldq(lv, 16)); /* Association value = slot 1 -> +16 */
    return vm_dispatch_next(1);
}

Oop bc_push_lit(void) {
    uint32_t idx = vm_imm_slot();
    vm_stack_push(vm_read_literal(idx));
    return vm_dispatch_next(1);
}

Oop bc_push_temp(void) {
    uint32_t idx = vm_imm_slot();
    vm_stack_push(vm_get_temp(idx));
    return vm_dispatch_next(1);
}

Oop bc_push_rcvr(void) {
    vm_stack_push(vm_get_receiver());
    return vm_dispatch_next(1);
}

Oop bc_push_true(void) {
    vm_stack_push(vm_true());
    return vm_dispatch_next(1);
}

Oop bc_push_false(void) {
    vm_stack_push(vm_false());
    return vm_dispatch_next(1);
}

Oop bc_push_nil(void) {
    uint32_t nb = vm_peek_next_op();
    if (nb == 216U) {
        /* Dead pushNil; pop -> skip both! */
        return vm_dispatch_next(2);
    }
    if (nb == 118U && vm_has_tos()) {
        /* Fused pushNil; == (+ cmp_branch_or_push!) */
        Oop r = vm_stack_peek(0);
        if (r == vm_nil()) {
            vm_stack_drop(1);
            return vm_cmp_branch_or_push(1U, 2);
        }
        if (LIKELY(!spur64_is_forwarded(r))) {
            vm_stack_drop(1);
            return vm_cmp_branch_or_push(0U, 2);
        }
    }
    vm_stack_push(vm_nil());
    return vm_dispatch_next(1);
}

Oop bc_push_zero(void) {
    vm_stack_push(SMI_FROM(0));
    return vm_dispatch_next(1);
}

Oop bc_push_one(void) {
    /* Fused pushOne + add/sub superinstruction when TOS is cached and next byte is 96 (+) or 97 (-) */
    uint32_t fop = vm_try_fuse_push_one_add();
    if (fop != 0U) {
        Oop v = vm_stack_peek(0);
        if (LIKELY((v & 1) != 0)) {
            Oop res;
            Oop delta = (fop == 96U) ? (Oop)8 : (Oop)-8;
            if (LIKELY(!__builtin_add_overflow(v, delta, &res))) {
                vm_stack_replace_top(res);
                return vm_dispatch_next(2);
            }
        }
    }
    vm_stack_push(SMI_FROM(1));
    return vm_dispatch_next(1);
}

Oop bc_push_this_context(void) {
    if (vm_frame_has_context()) {
        vm_stack_push(vm_frame_context());
        return vm_dispatch_next(1);
    }
    return vm_cold_marry_this_context();
}

Oop bc_dup(void) {
    Oop v = vm_stack_peek(0);
    vm_stack_push(v);
    return vm_dispatch_next(1);
}

/* =========================================================================
 * Returns (88..94) & ExtNop (95)
 * ========================================================================= */
Oop bc_return_rcvr(void) {
    return vm_return_method(vm_get_receiver());
}

Oop bc_return_true(void) {
    return vm_return_method(vm_true());
}

Oop bc_return_false(void) {
    return vm_return_method(vm_false());
}

Oop bc_return_nil(void) {
    return vm_return_method(vm_nil());
}

Oop bc_return_top(void) {
    Oop v = vm_stack_peek(0);
    return vm_return_method(v);
}

Oop bc_return_nil_block(void) {
    return vm_return_block(vm_nil());
}

Oop bc_return_top_block(void) {
    Oop v = vm_stack_peek(0);
    return vm_return_block(v);
}

Oop bc_ext_nop(void) {
    return vm_dispatch_next(1);
}

/* =========================================================================
 * Special Arithmetic & Comparison Bytecodes (96..111)
 * ========================================================================= */
Oop bc_send_add(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (LIKELY((r & a & 1) != 0)) {
        Oop s;
        if (UNLIKELY(__builtin_add_overflow(r, (Oop)((UOop)a - 1ULL), &s))) {
            return vm_cold_generic();
        }
        vm_stack_drop(2);
        vm_stack_push(s);
        return vm_dispatch_next(1);
    }
    if (OOP_IS_SFLOAT(r) && OOP_IS_SFLOAT(a)) {
        double d = spur64_sfloat_val(r) + spur64_sfloat_val(a);
        vm_stack_drop(2);
        return spur64_finish_float(d);
    }
    return vm_cold_arith_mixed();
}

Oop bc_send_sub(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (LIKELY((r & a & 1) != 0)) {
        Oop s;
        if (UNLIKELY(__builtin_sub_overflow(r, (Oop)((UOop)a - 1ULL), &s))) {
            return vm_cold_generic();
        }
        vm_stack_drop(2);
        vm_stack_push(s);
        return vm_dispatch_next(1);
    }
    if (OOP_IS_SFLOAT(r) && OOP_IS_SFLOAT(a)) {
        double d = spur64_sfloat_val(r) - spur64_sfloat_val(a);
        vm_stack_drop(2);
        return spur64_finish_float(d);
    }
    return vm_cold_arith_mixed();
}

#define DEFINE_CMP_BC(NAME, OP)                                     \
Oop NAME(void) {                                                    \
    Oop a = vm_stack_peek(0);                                       \
    Oop r = vm_stack_peek(1);                                       \
    if (LIKELY((r & a & 1) != 0)) {                                 \
        vm_stack_drop(2);                                           \
        return vm_cmp_branch_or_push((uint32_t)(r OP a), 1);        \
    }                                                               \
    if (OOP_IS_SFLOAT(r) && OOP_IS_SFLOAT(a)) {                     \
        double x = spur64_sfloat_val(r);                            \
        double y = spur64_sfloat_val(a);                            \
        vm_stack_drop(2);                                           \
        return vm_cmp_branch_or_push((uint32_t)(x OP y), 1);        \
    }                                                               \
    return vm_cold_arith_mixed();                                   \
}

DEFINE_CMP_BC(bc_send_lt, <)
DEFINE_CMP_BC(bc_send_gt, >)
DEFINE_CMP_BC(bc_send_le, <=)
DEFINE_CMP_BC(bc_send_ge, >=)
DEFINE_CMP_BC(bc_send_eq, ==)
DEFINE_CMP_BC(bc_send_ne, !=)
#undef DEFINE_CMP_BC

Oop bc_send_mul(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (LIKELY((r & a & 1) != 0)) {
        int64_t rv = r >> 3;
        int64_t av = a >> 3;
        if (LIKELY((int64_t)(int32_t)rv == rv && (int64_t)(int32_t)av == av)) {
            int64_t prod = rv * av;
            if (LIKELY((((((uint64_t)prod >> 60) + 1ULL) & 15ULL) <= 1ULL))) {
                vm_stack_drop(2);
                vm_stack_push(SMI_FROM(prod));
                return vm_dispatch_next(1);
            }
        }
        return vm_cold_generic();
    }
    if (OOP_IS_SFLOAT(r) && OOP_IS_SFLOAT(a)) {
        double d = spur64_sfloat_val(r) * spur64_sfloat_val(a);
        vm_stack_drop(2);
        return spur64_finish_float(d);
    }
    return vm_cold_arith_mixed();
}

Oop bc_send_div(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if ((r & a & 1) != 0) {
        if (a > 1 && r > 0 && !((uint64_t)(r | a) >> 35)) {
            uint32_t n = (uint32_t)(r >> 3);
            uint32_t d = (uint32_t)(a >> 3);
            uint32_t q = n / d;
            if (q * d == n) {
                vm_stack_drop(2);
                vm_stack_push(SMI_FROM((int64_t)q));
                return vm_dispatch_next(1);
            }
        }
        return vm_cold_generic();
    }
    if (OOP_IS_SFLOAT(r) && OOP_IS_SFLOAT(a) && (UOop)a > 15ULL) {
        double d = spur64_sfloat_val(r) / spur64_sfloat_val(a);
        vm_stack_drop(2);
        return spur64_finish_float(d);
    }
    return vm_cold_arith_mixed();
}

Oop bc_send_mod(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (LIKELY((r & a & 1) != 0 && a > 1 && r > 0)) {
        uint64_t m = ((uint64_t)(r | a) >> 35)
            ? ((uint64_t)(r >> 3) % (uint64_t)(a >> 3))
            : (uint64_t)((uint32_t)(r >> 3) % (uint32_t)(a >> 3));
        vm_stack_drop(2);
        vm_stack_push((Oop)((m << 3) | SPUR_SMI_TAG));
        return vm_dispatch_next(1);
    }
    return vm_cold_generic();
}

Oop bc_send_bitshift(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (LIKELY((r & a & 1) != 0)) {
        int64_t n = a >> 3;
        int64_t v = r >> 3;
        if (n < 0) {
            if (LIKELY(n >= -61)) {
                vm_stack_drop(2);
                vm_stack_push(SMI_FROM(v >> (-n)));
                return vm_dispatch_next(1);
            }
        } else if (LIKELY(n <= 60)) {
            int64_t s = (int64_t)((uint64_t)v << n);
            if (LIKELY((s >> n) == v && (((((uint64_t)s >> 60) + 1ULL) & 15ULL) <= 1ULL))) {
                vm_stack_drop(2);
                vm_stack_push(SMI_FROM(s));
                return vm_dispatch_next(1);
            }
        }
    }
    return vm_cold_generic();
}

Oop bc_send_intdiv(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (LIKELY((r & a & 1) != 0 && a > 1 && r > 0)) {
        uint64_t q = ((uint64_t)(r | a) >> 35)
            ? ((uint64_t)(r >> 3) / (uint64_t)(a >> 3))
            : (uint64_t)((uint32_t)(r >> 3) / (uint32_t)(a >> 3));
        vm_stack_drop(2);
        vm_stack_push((Oop)((q << 3) | SPUR_SMI_TAG));
        return vm_dispatch_next(1);
    }
    return vm_cold_generic();
}

Oop bc_send_bitand(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (LIKELY((r & a & 1) != 0)) {
        vm_stack_drop(2);
        vm_stack_push(r & a);
        return vm_dispatch_next(1);
    }
    return vm_cold_generic();
}

Oop bc_send_bitor(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (LIKELY((r & a & 1) != 0)) {
        vm_stack_drop(2);
        vm_stack_push(r | a);
        return vm_dispatch_next(1);
    }
    return vm_cold_generic();
}

/* =========================================================================
 * Special Array/String/Object/Closure Bytecodes (112..127)
 * ========================================================================= */
Oop bc_send_at(void) {
    Oop ix = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (LIKELY(OOP_IS_PTR(r) && OOP_IS_SMI(ix))) {
        uint64_t *c = vm_at_cache_entry(r, 0);
        if (LIKELY((Oop)c[1] == r)) { /* AtCacheOop = 1 */
            uint64_t i = (uint64_t)(ix >> 3) - 1ULL;
            if (LIKELY(i < c[2])) { /* AtCacheSize = 2 */
                uint64_t fmt = c[3]; /* AtCacheFmt = 3 */
                Oop v;
                if (fmt <= 4ULL) {
                    uint64_t ff = c[4]; /* AtCacheFixedFields = 4 */
                    v = (Oop)vm_mem_ldq(r, SPUR_BASE_HEADER_SIZE + (int64_t)((i + ff) * 8ULL));
                } else if ((fmt & ~7ULL) == 16ULL) {
                    v = SMI_FROM((int64_t)vm_mem_ldbu(r, SPUR_BASE_HEADER_SIZE + (int64_t)i));
                } else if ((fmt & ~7ULL) == 48ULL) {
                    v = CHAR_FROM((uint64_t)vm_mem_ldbu(r, SPUR_BASE_HEADER_SIZE + (int64_t)i));
                } else {
                    return vm_cold_generic();
                }
                vm_stack_drop(2);
                vm_stack_push(v);
                return vm_dispatch_next(1);
            }
            return vm_cold_generic();
        }
    }
    if (OOP_IS_PTR(r)) {
        return vm_send_selector(vm_special_selector(16), 1, 1);
    }
    return vm_cold_generic();
}

Oop bc_send_at_put(void) {
    Oop v = vm_stack_peek(0);
    Oop ix = vm_stack_peek(1);
    Oop r = vm_stack_peek(2);
    if (LIKELY(OOP_IS_PTR(r) && OOP_IS_SMI(ix))) {
        uint32_t h = vm_mem_ldw(r, 0);
        if (UNLIKELY((h & SPUR_IMMUTABLE_BIT) != 0U)) {
            return vm_cold_generic();
        }
        uint64_t *c = vm_at_cache_entry(r, 1);
        if (LIKELY((Oop)c[1] == r)) {
            uint64_t i = (uint64_t)(ix >> 3) - 1ULL;
            if (LIKELY(i < c[2])) {
                uint64_t fmt = c[3];
                if (fmt <= 4ULL) {
                    if (UNLIKELY(vm_needs_write_barrier(r, h, v) != 0U)) {
                        return vm_cold_generic();
                    }
                    uint64_t ff = c[4];
                    vm_mem_stq(r, SPUR_BASE_HEADER_SIZE + (int64_t)((i + ff) * 8ULL), (uint64_t)v);
                } else if ((fmt & ~7ULL) == 16ULL && OOP_IS_SMI(v) && ((uint64_t)(v >> 3) < 256ULL)) {
                    vm_mem_stb(r, SPUR_BASE_HEADER_SIZE + (int64_t)i, (uint32_t)(v >> 3));
                } else if ((fmt & ~7ULL) == 48ULL && OOP_IS_CHAR(v) && (((uint64_t)v >> 3) < 256ULL)) {
                    vm_mem_stb(r, SPUR_BASE_HEADER_SIZE + (int64_t)i, (uint32_t)((uint64_t)v >> 3));
                } else {
                    return vm_cold_generic();
                }
                vm_stack_drop(3);
                vm_stack_push(v);
                return vm_dispatch_next(1);
            }
            return vm_cold_generic();
        }
    }
    if (OOP_IS_PTR(r)) {
        return vm_send_selector(vm_special_selector(17), 2, 1);
    }
    return vm_cold_generic();
}

Oop bc_send_size(void) {
    Oop r = vm_stack_peek(0);
    if (LIKELY(OOP_IS_PTR(r))) {
        uint32_t h = vm_mem_ldw(r, 0);
        uint32_t ci = h & SPUR_CLASS_INDEX_MASK;
        if (ci == SPUR_CLASS_ARRAY_IDX) {
            uint64_t n = (uint64_t)vm_mem_ldbu(r, 7);
            if (UNLIKELY(n == 255ULL)) {
                n = (vm_mem_ldq(r, -8) << 8) >> 8;
            }
            vm_stack_drop(1);
            vm_stack_push((Oop)((n << 3) | SPUR_SMI_TAG));
            return vm_dispatch_next(1);
        }
        if (ci == SPUR_CLASS_BYTESTRING_IDX && ((h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK) >= SPUR_FMT_FIRST_BYTE) {
            uint64_t n = (uint64_t)vm_mem_ldbu(r, 7);
            if (UNLIKELY(n == 255ULL)) {
                n = (vm_mem_ldq(r, -8) << 8) >> 8;
            }
            uint64_t bytes = n * 8ULL - (uint64_t)((h >> SPUR_FORMAT_SHIFT) & 7U);
            vm_stack_drop(1);
            vm_stack_push((Oop)((bytes << 3) | SPUR_SMI_TAG));
            return vm_dispatch_next(1);
        }
        if (ci != SPUR_CLASS_BYTESTRING_IDX) {
            return vm_send_selector(vm_special_selector(18), 0, 1);
        }
    }
    return vm_cold_generic();
}

Oop bc_send_identical(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (UNLIKELY(spur64_is_forwarded(r) || spur64_is_forwarded(a))) {
        return vm_cold_generic();
    }
    vm_stack_drop(2);
    return vm_cmp_branch_or_push((uint32_t)(r == a), 1);
}

Oop bc_send_not_identical(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (UNLIKELY(spur64_is_forwarded(r) || spur64_is_forwarded(a))) {
        return vm_cold_generic();
    }
    vm_stack_drop(2);
    return vm_cmp_branch_or_push((uint32_t)(r != a), 1);
}

Oop bc_send_class(void) {
    Oop r = vm_stack_peek(0);
    uint32_t ci = (uint32_t)r & 7U;
    if (ci == 0U) {
        ci = vm_mem_ldw(r, 0) & SPUR_CLASS_INDEX_MASK;
    }
    if (UNLIKELY(ci == SPUR_FWD_PUN)) {
        return vm_cold_generic();
    }
    Oop roots = vm_hidden_roots();
    Oop page = (Oop)vm_mem_ldq(roots, SPUR_BASE_HEADER_SIZE + (int64_t)(ci >> SPUR_CLASS_TABLE_MAJOR_SHIFT) * 8);
    Oop cls = (Oop)vm_mem_ldq(page, SPUR_BASE_HEADER_SIZE + (int64_t)(ci & SPUR_CLASS_TABLE_MINOR_MASK) * 8);
    vm_stack_drop(1);
    vm_stack_push(cls);
    return vm_dispatch_next(1);
}

Oop bc_send_value_0(void) {
    return vm_send_closure_value(0, 1);
}

Oop bc_send_value_1(void) {
    return vm_send_closure_value(1, 1);
}

static inline __attribute__((always_inline)) int spur64_is_point_coord(Oop o) {
    if (LIKELY(((UOop)o & (SPUR_SMI_TAG | SPUR_SFLOAT_TAG)) != 0ULL)) {
        return 1;
    }
    return OOP_IS_PTR(o) && (vm_mem_ldw(o, 0) & SPUR_CLASS_INDEX_MASK) == SPUR_CLASS_FLOAT_IDX;
}

Oop bc_send_make_point(void) {
    Oop y = vm_stack_peek(0);
    Oop x = vm_stack_peek(1);
    if (UNLIKELY(!spur64_is_point_coord(x) || !spur64_is_point_coord(y))) {
        return vm_send_selector(vm_special_selector(11), 1, 1);
    }
    uint64_t phdr = vm_point_header();
    if (UNLIKELY(phdr == 0ULL)) {
        return vm_cold_generic();
    }
    Oop pt = vm_alloc_eden_try(24ULL, 0ULL);
    if (UNLIKELY(pt == 0)) {
        return vm_cold_generic();
    }
    vm_mem_stq(pt, 0, phdr);
    vm_mem_stq(pt, 8, (uint64_t)x);
    vm_mem_stq(pt, 16, (uint64_t)y);
    vm_stack_drop(1);
    vm_stack_replace_top(pt);
    return vm_dispatch_next(1);
}

Oop bc_send_point_x(void) {
    Oop r = vm_stack_peek(0);
    uint64_t phdr = vm_point_header();
    if (LIKELY(OOP_IS_PTR(r) && phdr != 0ULL
               && (vm_mem_ldw(r, 0) & SPUR_CLASS_INDEX_MASK) == ((uint32_t)phdr & SPUR_CLASS_INDEX_MASK))) {
        vm_stack_replace_top((Oop)vm_mem_ldq(r, 8));
        return vm_dispatch_next(1);
    }
    return vm_send_selector(vm_special_selector(30), 0, 1);
}

Oop bc_send_point_y(void) {
    Oop r = vm_stack_peek(0);
    uint64_t phdr = vm_point_header();
    if (LIKELY(OOP_IS_PTR(r) && phdr != 0ULL
               && (vm_mem_ldw(r, 0) & SPUR_CLASS_INDEX_MASK) == ((uint32_t)phdr & SPUR_CLASS_INDEX_MASK))) {
        vm_stack_replace_top((Oop)vm_mem_ldq(r, 16));
        return vm_dispatch_next(1);
    }
    return vm_send_selector(vm_special_selector(31), 0, 1);
}

Oop bc_send_special(void) {
    uint32_t sp_idx = vm_imm_slot();
    return vm_send_selector(vm_special_selector(sp_idx), vm_special_nargs(sp_idx), 1);
}

/* =========================================================================
 * Literal Sends (128..175)
 * ========================================================================= */
Oop bc_send_lit_0(void) {
    return vm_send_selector(vm_read_literal(vm_imm_slot()), 0, 1);
}

Oop bc_send_lit_1(void) {
    return vm_send_selector(vm_read_literal(vm_imm_slot()), 1, 1);
}

Oop bc_send_lit_2(void) {
    return vm_send_selector(vm_read_literal(vm_imm_slot()), 2, 1);
}

/* =========================================================================
 * Short Jumps (176..199), Stores & Pop (200..216)
 * ========================================================================= */
Oop bc_jump_short(void) {
    return vm_branch_rel((int32_t)vm_imm_slot() + 1, 1);
}

Oop bc_jump_true_short(void) {
    Oop b = vm_stack_peek(0);
    return vm_branch_if_true(b, (int32_t)vm_imm_slot() + 1, 1);
}

Oop bc_jump_false_short(void) {
    Oop b = vm_stack_peek(0);
    return vm_branch_if_false(b, (int32_t)vm_imm_slot() + 1, 1);
}

Oop bc_pop_store_ivar(void) {
    uint32_t idx = vm_imm_slot();
    Oop r = vm_get_receiver();
    Oop v = vm_stack_peek(0);
    uint32_t h = vm_mem_ldw(r, 0);
    if (UNLIKELY((h & SPUR_IMMUTABLE_BIT) != 0U) || UNLIKELY(vm_needs_write_barrier(r, h, v) != 0U)) {
        return vm_cold_generic();
    }
    vm_mem_stq(r, SPUR_BASE_HEADER_SIZE + (int64_t)idx * 8, (uint64_t)v);
    vm_stack_drop(1);
    return vm_dispatch_next(1);
}

Oop bc_pop_store_temp(void) {
    uint32_t idx = vm_imm_slot();
    Oop v = vm_stack_peek(0);
    vm_set_temp(idx, v);
    vm_stack_drop(1);
    return vm_dispatch_next(1);
}

Oop bc_pop(void) {
    vm_stack_drop(1);
    return vm_dispatch_next(1);
}

/* =========================================================================
 * Extended 2-Byte & 3-Byte SistaV1 Bytecodes (225..253)
 * ========================================================================= */
Oop bc_extb_jump(void) {
    /* Fast path for SistaV1 extB + extUnconditionalJump (loop back-edge or long jump) */
    if (LIKELY(vm_imm_u8(2) == 237U)) {
        int32_t off = (int32_t)vm_imm_u8(3) + (vm_imm_i8(1) * 256);
        if (off < 0) {
            return vm_branch_back_rel(off, 4);
        }
        return vm_branch_rel(off, 4);
    }
    return vm_cold_generic();
}

Oop bc_push_ivar_u8(void) {
    uint32_t idx = vm_imm_u8(1);
    Oop r = vm_get_receiver();
    if (UNLIKELY((vm_mem_ldw(r, 0) & SPUR_CLASS_INDEX_MASK) == SPUR_CLASS_CONTEXT_IDX) && idx <= 2U) {
        return vm_cold_context_ivar(idx);
    }
    vm_stack_push((Oop)vm_mem_ldq(r, SPUR_BASE_HEADER_SIZE + (int64_t)idx * 8));
    return vm_dispatch_next(2);
}

Oop bc_push_lit_var_u8(void) {
    uint32_t idx = vm_imm_u8(1);
    Oop lv = vm_read_literal(idx);
    if (UNLIKELY(!OOP_IS_PTR(lv) || (vm_mem_ldw(lv, 0) & SPUR_FWD_MASK) == 0U)) {
        return vm_cold_generic();
    }
    vm_stack_push((Oop)vm_mem_ldq(lv, 16));
    return vm_dispatch_next(2);
}

Oop bc_push_lit_u8(void) {
    uint32_t idx = vm_imm_u8(1);
    vm_stack_push(vm_read_literal(idx));
    return vm_dispatch_next(2);
}

Oop bc_push_temp_u8(void) {
    uint32_t idx = vm_imm_u8(1);
    vm_stack_push(vm_get_temp_dyn(idx));
    return vm_dispatch_next(2);
}

Oop bc_push_new_array(void) {
    uint32_t n = vm_imm_u8(1);
    uint32_t k = n & 127U;
    uint64_t bytes = 8ULL + (uint64_t)(k ? k : 1U) * 8ULL;
    vm_stack_flush();
    Oop obj = vm_alloc_eden_try(bytes, 0ULL);
    if (UNLIKELY(obj == 0)) {
        return vm_cold_generic();
    }
    vm_mem_stq(obj, 0, ((uint64_t)k << SPUR_NUM_SLOTS_SHIFT) | (2ULL << SPUR_FORMAT_SHIFT) | SPUR_CLASS_ARRAY_IDX);
    if (n > 127U) {
        for (uint32_t i = 0; i < k; i++) {
            Oop elem = vm_stack_peek_dyn(k - 1U - i);
            vm_mem_stq(obj, SPUR_BASE_HEADER_SIZE + (int64_t)i * 8, (uint64_t)elem);
        }
        vm_stack_drop_dyn(k);
    } else {
        Oop nil_val = vm_nil();
        for (uint32_t i = 0; i < k; i++) {
            vm_mem_stq(obj, SPUR_BASE_HEADER_SIZE + (int64_t)i * 8, (uint64_t)nil_val);
        }
    }
    vm_stack_push(obj);
    return vm_dispatch_next(2);
}

Oop bc_push_int_u8(void) {
    uint32_t imm = vm_imm_u8(1);
    vm_stack_push(SMI_FROM((int64_t)imm));
    return vm_dispatch_next(2);
}

Oop bc_push_char_u8(void) {
    uint32_t imm = vm_imm_u8(1);
    vm_stack_push(CHAR_FROM((uint64_t)imm));
    return vm_dispatch_next(2);
}

Oop bc_send_ext(void) {
    uint32_t b = vm_imm_u8(1);
    return vm_send_selector(vm_read_literal(b >> 3), b & 7U, 2);
}

Oop bc_send_super_ext(void) {
    uint32_t b = vm_imm_u8(1);
    uint64_t hd = vm_read_method_header();
    Oop method = vm_get_method();
    Oop nil_val = vm_nil();
    /* Last literal of CompiledMethod = method + 8 + (hd & 0x3FFF8) */
    Oop lit = (Oop)vm_mem_ldq(method, 8 + (int64_t)(hd & 0x3FFF8ULL));
    if (UNLIKELY(!OOP_IS_PTR(lit))) {
        return vm_cold_generic();
    }
    uint32_t lit_h = vm_mem_ldw(lit, 0);
    if (UNLIKELY((lit_h & SPUR_FWD_MASK) == 0U
        || ((lit_h >> SPUR_FORMAT_SHIFT) & SPUR_FORMAT_MASK) > 5U
        || vm_mem_ldbu(lit, 7) < 2U)) {
        return vm_cold_generic();
    }
    Oop cl = (Oop)vm_mem_ldq(lit, 16);
    if (UNLIKELY(cl == nil_val || !OOP_IS_PTR(cl)
        || (vm_mem_ldw(cl, 0) & SPUR_FWD_MASK) == 0U
        || vm_mem_ldbu(cl, 7) < 1U)) {
        return vm_cold_generic();
    }
    Oop sup = (Oop)vm_mem_ldq(cl, 8);
    if (UNLIKELY(sup == nil_val || !OOP_IS_PTR(sup)
        || (vm_mem_ldw(sup, 0) & SPUR_FWD_MASK) == 0U)) {
        return vm_cold_generic();
    }
    uint32_t sup_tag = vm_mem_ldw(sup, 4) & SPUR_CLASS_INDEX_MASK;
    if (UNLIKELY(sup_tag == 0U)) {
        return vm_cold_generic();
    }
    uint32_t nargs = b & 7U;
    vm_stack_flush();
    Oop rcvr = vm_stack_peek_dyn(nargs);
    if (UNLIKELY(spur64_is_forwarded(rcvr))) {
        return vm_cold_generic();
    }
    return vm_send_super(vm_read_literal(b >> 3), sup_tag, nargs, 2);
}

Oop bc_jump_u8(void) {
    return vm_branch_rel((int32_t)vm_imm_u8(1), 2);
}

Oop bc_jump_true_u8(void) {
    Oop b = vm_stack_peek(0);
    return vm_branch_if_true(b, (int32_t)vm_imm_u8(1), 2);
}

Oop bc_jump_false_u8(void) {
    Oop b = vm_stack_peek(0);
    return vm_branch_if_false(b, (int32_t)vm_imm_u8(1), 2);
}

Oop bc_pop_store_ivar_u8(void) {
    uint32_t idx = vm_imm_u8(1);
    Oop r = vm_get_receiver();
    Oop v = vm_stack_peek(0);
    uint32_t h = vm_mem_ldw(r, 0);
    if (UNLIKELY((h & SPUR_IMMUTABLE_BIT) != 0U)
        || UNLIKELY((h & SPUR_CLASS_INDEX_MASK) == SPUR_CLASS_CONTEXT_IDX)
        || UNLIKELY(vm_needs_write_barrier(r, h, v) != 0U)) {
        return vm_cold_generic();
    }
    vm_mem_stq(r, SPUR_BASE_HEADER_SIZE + (int64_t)idx * 8, (uint64_t)v);
    vm_stack_drop(1);
    return vm_dispatch_next(2);
}

Oop bc_store_ivar_u8(void) {
    uint32_t idx = vm_imm_u8(1);
    Oop r = vm_get_receiver();
    Oop v = vm_stack_peek(0);
    uint32_t h = vm_mem_ldw(r, 0);
    if (UNLIKELY((h & SPUR_IMMUTABLE_BIT) != 0U)
        || UNLIKELY((h & SPUR_CLASS_INDEX_MASK) == SPUR_CLASS_CONTEXT_IDX)
        || UNLIKELY(vm_needs_write_barrier(r, h, v) != 0U)) {
        return vm_cold_generic();
    }
    vm_mem_stq(r, SPUR_BASE_HEADER_SIZE + (int64_t)idx * 8, (uint64_t)v);
    return vm_dispatch_next(2);
}

Oop bc_pop_store_temp_u8(void) {
    uint32_t idx = vm_imm_u8(1);
    Oop v = vm_stack_peek(0);
    vm_set_temp_dyn(idx, v);
    vm_stack_drop(1);
    return vm_dispatch_next(2);
}

Oop bc_store_temp_u8(void) {
    uint32_t idx = vm_imm_u8(1);
    Oop v = vm_stack_peek(0);
    vm_set_temp_dyn(idx, v);
    return vm_dispatch_next(2);
}

Oop bc_push_full_closure(void) {
    uint32_t lit_idx = vm_imm_u8(1);
    uint32_t b = vm_imm_u8(2);
    uint32_t nc = b & 63U;
    uint32_t n = nc + 4U;
    uint64_t bytes = 8ULL + (uint64_t)n * 8ULL;
    Oop cb = vm_read_literal(lit_idx);
    if (UNLIKELY(!OOP_IS_PTR(cb) || (vm_mem_ldw(cb, 0) & SPUR_FWD_MASK) == 0U)) {
        return vm_cold_generic();
    }
    vm_stack_flush();
    Oop ctx;
    if ((b & 64U) != 0U) {
        ctx = vm_nil();
    } else if (vm_frame_has_context()) {
        ctx = vm_frame_context();
    } else {
        /* Marry frame first (with SP above copied values), then re-execute bytecode 249 */
        return vm_cold_marry_for_closure(nc);
    }
    Oop obj = vm_alloc_eden_try(bytes, 64ULL * 8ULL);
    if (UNLIKELY(obj == 0)) {
        return vm_cold_generic();
    }
    vm_mem_stq(obj, 0, ((uint64_t)n << SPUR_NUM_SLOTS_SHIFT) | (3ULL << SPUR_FORMAT_SHIFT) | SPUR_CLASS_FULL_CLOSURE_IDX);
    vm_mem_stq(obj, 8, (uint64_t)ctx);
    vm_mem_stq(obj, 16, (uint64_t)cb);
    uint64_t cb_hd = vm_mem_ldq(cb, 8);
    uint64_t num_args = (cb_hd >> SPUR_METHOD_ARG_SHIFT) & 15ULL;
    vm_mem_stq(obj, 24, (num_args << 3) | SPUR_SMI_TAG);
    if ((b & 128U) != 0U) {
        /* Receiver is on stack below copied values */
        for (uint32_t i = 0; i <= nc; i++) {
            Oop elem = vm_stack_peek_dyn(nc - i);
            vm_mem_stq(obj, 32 + (int64_t)i * 8, (uint64_t)elem);
        }
        vm_stack_drop_dyn(nc + 1U);
    } else {
        vm_mem_stq(obj, 32, (uint64_t)vm_get_receiver());
        for (uint32_t i = 0; i < nc; i++) {
            Oop elem = vm_stack_peek_dyn(nc - 1U - i);
            vm_mem_stq(obj, 40 + (int64_t)i * 8, (uint64_t)elem);
        }
        vm_stack_drop_dyn(nc);
    }
    vm_stack_push(obj);
    return vm_dispatch_next(3);
}

Oop bc_push_remote_temp(void) {
    uint32_t ri = vm_imm_u8(1);
    uint32_t n = vm_imm_u8(2);
    Oop tv = vm_get_temp_dyn(n);
    vm_stack_push((Oop)vm_mem_ldq(tv, SPUR_BASE_HEADER_SIZE + (int64_t)ri * 8));
    return vm_dispatch_next(3);
}

Oop bc_store_remote_temp(void) {
    uint32_t ri = vm_imm_u8(1);
    uint32_t n = vm_imm_u8(2);
    Oop tv = vm_get_temp_dyn(n);
    Oop v = vm_stack_peek(0);
    uint32_t h = vm_mem_ldw(tv, 0);
    if (UNLIKELY(vm_needs_write_barrier(tv, h, v) != 0U)) {
        return vm_cold_generic();
    }
    vm_mem_stq(tv, SPUR_BASE_HEADER_SIZE + (int64_t)ri * 8, (uint64_t)v);
    return vm_dispatch_next(3);
}

Oop bc_pop_store_remote_temp(void) {
    uint32_t ri = vm_imm_u8(1);
    uint32_t n = vm_imm_u8(2);
    Oop tv = vm_get_temp_dyn(n);
    Oop v = vm_stack_peek(0);
    uint32_t h = vm_mem_ldw(tv, 0);
    if (UNLIKELY(vm_needs_write_barrier(tv, h, v) != 0U)) {
        return vm_cold_generic();
    }
    vm_mem_stq(tv, SPUR_BASE_HEADER_SIZE + (int64_t)ri * 8, (uint64_t)v);
    vm_stack_drop(1);
    return vm_dispatch_next(3);
}

/* =========================================================================
 * Pass 2 Copy-and-Patch Canonical Helpers & Fused Superinstructions
 * (Compiled into the exact same canonical.ll; ignored by Pass 1)
 * ========================================================================= */
Oop bc_jit_flush_tos(void) {
    vm_stack_flush();
    return vm_dispatch_next(0);
}

Oop bc_jit_cold_fallback(void) {
    return vm_cold_generic();
}

Oop bc_jit_jump_fwd(void) {
    return vm_branch_rel(0, 0);
}

Oop bc_jit_jump_back(void) {
    return vm_branch_back_rel(0, 0);
}

Oop bc_jit_push_smi_imm(void) {
    vm_stack_push((Oop)(int64_t)vm_imm_i32());
    return vm_dispatch_next(0);
}

Oop bc_jit_push_temp_fp(void) {
    vm_stack_push(vm_get_temp_fp_off(vm_imm_i32()));
    return vm_dispatch_next(0);
}

Oop bc_jit_pop_store_temp_fp(void) {
    Oop v = vm_stack_peek(0);
    vm_set_temp_fp_off(vm_imm_i32(), v);
    vm_stack_drop(1);
    return vm_dispatch_next(0);
}

Oop bc_jit_store_temp_fp(void) {
    Oop v = vm_stack_peek(0);
    vm_set_temp_fp_off(vm_imm_i32(), v);
    return vm_dispatch_next(0);
}

Oop bc_jit_send_pic_0(void) { return vm_send_pic(0); }
Oop bc_jit_send_pic_1(void) { return vm_send_pic(1); }
Oop bc_jit_send_pic_2(void) { return vm_send_pic(2); }
Oop bc_jit_send_pic_n(void) { return vm_send_pic(vm_imm_u8(1)); }

Oop bc_jit_send_pic_special_0(void) { return vm_send_pic_special(0); }
Oop bc_jit_send_pic_special_1(void) { return vm_send_pic_special(1); }
Oop bc_jit_send_pic_special_2(void) { return vm_send_pic_special(2); }

/* Fused comparison + conditional branch superinstructions */
#define DEFINE_FUSED_CMP_BR(NAME, OP, INVERT)                       \
Oop NAME(void) {                                                    \
    Oop a = vm_stack_peek(0);                                       \
    Oop r = vm_stack_peek(1);                                       \
    if (LIKELY((r & a & 1) != 0)) {                                 \
        vm_stack_drop(2);                                           \
        return vm_branch_cond_i1((uint32_t)((r OP a) ^ (INVERT)));  \
    }                                                               \
    if (OOP_IS_SFLOAT(r) && OOP_IS_SFLOAT(a)) {                     \
        double x = spur64_sfloat_val(r);                            \
        double y = spur64_sfloat_val(a);                            \
        vm_stack_drop(2);                                           \
        return vm_branch_cond_i1((uint32_t)((x OP y) ^ (INVERT)));  \
    }                                                               \
    return vm_cold_arith_mixed();                                   \
}

DEFINE_FUSED_CMP_BR(bc_fused_lt_jfalse, <,  1U)
DEFINE_FUSED_CMP_BR(bc_fused_gt_jfalse, >,  1U)
DEFINE_FUSED_CMP_BR(bc_fused_le_jfalse, <=, 1U)
DEFINE_FUSED_CMP_BR(bc_fused_ge_jfalse, >=, 1U)
DEFINE_FUSED_CMP_BR(bc_fused_eq_jfalse, ==, 1U)
DEFINE_FUSED_CMP_BR(bc_fused_ne_jfalse, !=, 1U)

DEFINE_FUSED_CMP_BR(bc_fused_lt_jtrue,  <,  0U)
DEFINE_FUSED_CMP_BR(bc_fused_gt_jtrue,  >,  0U)
DEFINE_FUSED_CMP_BR(bc_fused_le_jtrue,  <=, 0U)
DEFINE_FUSED_CMP_BR(bc_fused_ge_jtrue,  >=, 0U)
DEFINE_FUSED_CMP_BR(bc_fused_eq_jtrue,  ==, 0U)
DEFINE_FUSED_CMP_BR(bc_fused_ne_jtrue,  !=, 0U)
#undef DEFINE_FUSED_CMP_BR

Oop bc_fused_ident_jfalse(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (UNLIKELY(spur64_is_forwarded(r) || spur64_is_forwarded(a))) {
        return vm_cold_generic();
    }
    vm_stack_drop(2);
    return vm_branch_cond_i1((uint32_t)(r != a));
}

Oop bc_fused_ident_jtrue(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (UNLIKELY(spur64_is_forwarded(r) || spur64_is_forwarded(a))) {
        return vm_cold_generic();
    }
    vm_stack_drop(2);
    return vm_branch_cond_i1((uint32_t)(r == a));
}

Oop bc_fused_not_ident_jfalse(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (UNLIKELY(spur64_is_forwarded(r) || spur64_is_forwarded(a))) {
        return vm_cold_generic();
    }
    vm_stack_drop(2);
    return vm_branch_cond_i1((uint32_t)(r == a));
}

Oop bc_fused_not_ident_jtrue(void) {
    Oop a = vm_stack_peek(0);
    Oop r = vm_stack_peek(1);
    if (UNLIKELY(spur64_is_forwarded(r) || spur64_is_forwarded(a))) {
        return vm_cold_generic();
    }
    vm_stack_drop(2);
    return vm_branch_cond_i1((uint32_t)(r != a));
}

/* Fused constant SmallInteger arithmetic & compare-branch */
Oop bc_fused_add_imm(void) {
    Oop v = vm_stack_peek(0);
    if (LIKELY((v & 1) != 0)) {
        Oop res;
        if (LIKELY(!__builtin_add_overflow(v, (Oop)(int64_t)vm_imm_i32(), &res))) {
            vm_stack_replace_top(res);
            return vm_dispatch_next(0);
        }
    }
    return vm_cold_generic();
}

Oop bc_fused_lt_imm_jfalse(void) {
    Oop r = vm_stack_peek(0);
    if (LIKELY((r & 1) != 0)) {
        Oop rhs = (Oop)(int64_t)vm_imm_i32();
        vm_stack_drop(1);
        return vm_branch_cond_i1((uint32_t)(r >= rhs));
    }
    return vm_cold_generic();
}

Oop bc_fused_le_imm_jfalse(void) {
    Oop r = vm_stack_peek(0);
    if (LIKELY((r & 1) != 0)) {
        Oop rhs = (Oop)(int64_t)vm_imm_i32();
        vm_stack_drop(1);
        return vm_branch_cond_i1((uint32_t)(r > rhs));
    }
    return vm_cold_generic();
}

/* Fused FP-temp arithmetic & compare-branch (State 1: zero stack traffic!) */
Oop bc_fused_add_temp(void) {
    Oop r = vm_stack_peek(0);
    Oop a = vm_get_temp_fp_off(vm_imm_i32());
    if (LIKELY((r & a & 1) != 0)) {
        Oop s;
        if (LIKELY(!__builtin_add_overflow(r, (Oop)((UOop)a - 1ULL), &s))) {
            vm_stack_replace_top(s);
            return vm_dispatch_next(0);
        }
    }
    return vm_cold_generic();
}

Oop bc_fused_sub_temp(void) {
    Oop r = vm_stack_peek(0);
    Oop a = vm_get_temp_fp_off(vm_imm_i32());
    if (LIKELY((r & a & 1) != 0)) {
        Oop s;
        if (LIKELY(!__builtin_sub_overflow(r, (Oop)((UOop)a - 1ULL), &s))) {
            vm_stack_replace_top(s);
            return vm_dispatch_next(0);
        }
    }
    return vm_cold_generic();
}

Oop bc_fused_le_temp_jfalse(void) {
    Oop r = vm_stack_peek(0);
    Oop a = vm_get_temp_fp_off(vm_imm_i32());
    if (LIKELY((r & a & 1) != 0)) {
        vm_stack_drop(1);
        return vm_branch_cond_i1((uint32_t)(r > a));
    }
    return vm_cold_generic();
}

Oop bc_fused_lt_temp_jfalse(void) {
    Oop r = vm_stack_peek(0);
    Oop a = vm_get_temp_fp_off(vm_imm_i32());
    if (LIKELY((r & a & 1) != 0)) {
        vm_stack_drop(1);
        return vm_branch_cond_i1((uint32_t)(r >= a));
    }
    return vm_cold_generic();
}

/* State-0 fused temp update superinstructions (`dst := src + 1`, `dst := src - 1`, `a := a + b`) */
Oop bc_fused_add1_temp_store(void) {
    Oop v = vm_get_temp_fp_off(vm_imm_i32());
    if (LIKELY((v & 1) != 0)) {
        Oop s;
        if (LIKELY(!__builtin_add_overflow(v, (Oop)8, &s))) {
            vm_set_temp_fp_off(vm_imm_i32_1(), s);
            return vm_dispatch_next(0);
        }
    }
    return vm_cold_generic();
}

Oop bc_fused_sub1_temp_store(void) {
    Oop v = vm_get_temp_fp_off(vm_imm_i32());
    if (LIKELY((v & 1) != 0)) {
        Oop s;
        if (LIKELY(!__builtin_add_overflow(v, (Oop)-8, &s))) {
            vm_set_temp_fp_off(vm_imm_i32_1(), s);
            return vm_dispatch_next(0);
        }
    }
    return vm_cold_generic();
}

Oop bc_fused_add_temps_store(void) {
    int64_t off_a = vm_imm_i32();
    Oop r = vm_get_temp_fp_off(off_a);
    Oop a = vm_get_temp_fp_off(vm_imm_i32_1());
    if (LIKELY((r & a & 1) != 0)) {
        Oop s;
        if (LIKELY(!__builtin_add_overflow(r, (Oop)((UOop)a - 1ULL), &s))) {
            vm_set_temp_fp_off(off_a, s);
            return vm_dispatch_next(0);
        }
    }
    return vm_cold_generic();
}

/* Fused nil-identity + conditional branch (`pushNil; ==/~~; jumpFalse/True`) */
Oop bc_fused_is_nil_jfalse(void) {
    Oop r = vm_stack_peek(0);
    Oop nil_v = vm_nil();
    if (r != nil_v && UNLIKELY(spur64_is_forwarded(r))) {
        return vm_cold_generic();
    }
    vm_stack_drop(1);
    return vm_branch_cond_i1((uint32_t)(r != nil_v));
}

Oop bc_fused_is_nil_jtrue(void) {
    Oop r = vm_stack_peek(0);
    Oop nil_v = vm_nil();
    if (r != nil_v && UNLIKELY(spur64_is_forwarded(r))) {
        return vm_cold_generic();
    }
    vm_stack_drop(1);
    return vm_branch_cond_i1((uint32_t)(r == nil_v));
}

/* Fused `ifNil:` / `ifNotNil:` (`dup; pushNil; ==/~~; jumpFalse/True`, leaves r on stack) */
Oop bc_fused_dup_is_nil_jfalse(void) {
    Oop r = vm_stack_peek(0);
    Oop nil_v = vm_nil();
    if (r != nil_v && UNLIKELY(spur64_is_forwarded(r))) {
        return vm_cold_generic();
    }
    vm_stack_flush();
    return vm_branch_cond_i1((uint32_t)(r != nil_v));
}

Oop bc_fused_dup_is_nil_jtrue(void) {
    Oop r = vm_stack_peek(0);
    Oop nil_v = vm_nil();
    if (r != nil_v && UNLIKELY(spur64_is_forwarded(r))) {
        return vm_cold_generic();
    }
    vm_stack_flush();
    return vm_branch_cond_i1((uint32_t)(r == nil_v));
}

/* Fused pushIvar/pushTemp + returnTop (method return, State 0) */
Oop bc_fused_push_ivar_ret_top(void) {
    int64_t byte_off = vm_imm_i32();
    Oop rcvr = vm_get_receiver();
    if (byte_off <= 24 && UNLIKELY((vm_mem_ldw(rcvr, 0) & SPUR_CLASS_INDEX_MASK) == SPUR_CLASS_CONTEXT_IDX)) {
        return vm_cold_generic();
    }
    Oop v = (Oop)vm_mem_ldq(rcvr, byte_off);
    return vm_return_method(v);
}

Oop bc_fused_push_temp_ret_top(void) {
    Oop v = vm_get_temp_fp_off(vm_imm_i32());
    return vm_return_method(v);
}

/* Fused pushRcvr/pushTemp + 0-arg PIC send (OpalCompiler #1 & #2 dynamic pairs!) */
Oop bc_fused_push_rcvr_send_pic_0(void) {
    vm_stack_push(vm_get_receiver());
    return vm_send_pic(0);
}

Oop bc_fused_push_temp_send_pic_0(void) {
    vm_stack_push(vm_get_temp_fp_off(vm_imm_i32()));
    return vm_send_pic(0);
}
