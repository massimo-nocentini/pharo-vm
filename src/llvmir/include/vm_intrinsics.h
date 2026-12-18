/* vm_intrinsics.h - Canonical @vm_* intrinsics for Pharo Spur64 SistaV1 bytecodes.
 *
 * src/llvmir/src/bytecodes.c is compiled ONCE at build time via:
 *   clang -O2 -fno-inline-functions -emit-llvm -S
 * producing canonical.ll, where these external declarations survive as explicit
 * LLVM IR intrinsic calls (`call ... @vm_*`), cleanly separating Spur64 bytecode
 * semantics from backend lowering:
 *
 *   - Pass 1 (`llvm.st` `LLVMPass1NativeCompiler` / `LLVMPass1WasmCompiler`): lowers canonical.ll to a native x86-64 / AArch64
 *     ghccc + musttail threaded interpreter with TOS=0/1 register caching
 *     and zero-C-call hot paths (all slow paths tail-call cold thunks).
 *   - Future Pass 2: Copy-and-Patch JIT stencils against the same Spur64 frames.
 *   - Future Pass 3: Whole-method AOT / superinstruction fusion.
 */
#ifndef PHARO_LLVMIR_VM_INTRINSICS_H
#define PHARO_LLVMIR_VM_INTRINSICS_H

#include "spur64_types.h"

/* -------------------------------------------------------------------------
 * Expression stack (abstracted for TOS=0 in-memory vs TOS=1 in-register)
 * ------------------------------------------------------------------------- */
extern Oop  vm_stack_pop(void);
extern Oop  vm_stack_peek(uint32_t depth);
extern Oop  vm_stack_peek_dyn(uint32_t depth); /* after vm_stack_flush(): reads sp[depth] */
extern void vm_stack_push(Oop value);
extern void vm_stack_replace_top(Oop value);
extern void vm_stack_drop(uint32_t count);
extern void vm_stack_drop_dyn(uint32_t count); /* after vm_stack_flush(): sp += count*8 */
extern void vm_stack_flush(void);

/* -------------------------------------------------------------------------
 * Bytecode stream immediates & method literal frame
 * ------------------------------------------------------------------------- */
extern uint32_t vm_imm_slot(void);            /* constant embedded slot from opcode */
extern uint32_t vm_imm_u8(uint32_t offset);   /* unsigned byte at ip[offset] */
extern int32_t  vm_imm_i8(uint32_t offset);   /* signed byte at ip[offset] */
extern Oop      vm_read_literal(uint32_t idx);
extern uint64_t vm_read_method_header(void);
extern Oop      vm_get_method(void);

/* -------------------------------------------------------------------------
 * Real StackPage frame access (FoxIFReceiver, args, temps, context, flags)
 * ------------------------------------------------------------------------- */
extern Oop      vm_get_receiver(void);
extern Oop      vm_get_temp(uint32_t idx);       /* compile-time/slot-known idx */
extern void     vm_set_temp(uint32_t idx, Oop val);
extern Oop      vm_get_temp_dyn(uint32_t idx);   /* dynamic u8 idx */
extern void     vm_set_temp_dyn(uint32_t idx, Oop val);
extern uint32_t vm_frame_has_context(void);
extern Oop      vm_frame_context(void);

/* -------------------------------------------------------------------------
 * Spur64 Heap & VM Global Accessors (pinned %vm hot state)
 * ------------------------------------------------------------------------- */
extern Oop      vm_nil(void);
extern Oop      vm_true(void);
extern Oop      vm_false(void);
extern Oop      vm_hidden_roots(void);
extern Oop      vm_special_selector(uint32_t idx);
extern uint32_t vm_special_nargs(uint32_t idx);
extern uint32_t vm_needs_write_barrier(Oop rcvr, uint32_t header_lo, Oop val);
extern uint64_t *vm_at_cache_entry(Oop rcvr, uint32_t is_put);
extern Oop      vm_alloc_eden_try(uint64_t bytes, uint64_t headroom); /* 0 if scavenge needed */
extern uint64_t vm_point_header(void);                                /* cached Spur64 Point header (0 if invalid) */

/* Direct Spur64 memory accessors (compiled directly into typed loads/stores) */
extern uint64_t vm_mem_ldq(Oop base, int64_t byte_off);
extern uint32_t vm_mem_ldw(Oop base, int64_t byte_off);
extern uint32_t vm_mem_ldbu(Oop base, int64_t byte_off);
extern void     vm_mem_stq(Oop base, int64_t byte_off, uint64_t val);
extern void     vm_mem_stb(Oop base, int64_t byte_off, uint32_t val);

/* -------------------------------------------------------------------------
 * Control Flow, Sends, Closures & Returns (terminating continuations)
 * ------------------------------------------------------------------------- */
extern Oop vm_dispatch_next(uint32_t byte_len);
extern Oop vm_branch_rel(int32_t delta, uint32_t byte_len);
extern Oop vm_branch_back_rel(int32_t delta, uint32_t byte_len);
extern Oop vm_branch_if_true(Oop cond, int32_t delta, uint32_t byte_len);
extern Oop vm_branch_if_false(Oop cond, int32_t delta, uint32_t byte_len);
extern Oop vm_cmp_branch_or_push(uint32_t cond_bool, uint32_t byte_len);

/* Fast Pass 1 peephole intrinsics (folded to 0 in Pass 2 static stitcher) */
extern uint32_t vm_try_fuse_push_one_add(void); /* returns 96 (+) or 97 (-) iff State 1 & next byte matches */
extern uint32_t vm_peek_next_op(void);          /* unsigned byte at ip[1] in Pass 1; 0 in Pass 2 */
extern uint32_t vm_has_tos(void);               /* 1 iff TOS is cached in register (State 1), else 0 */

/* Message sends & closure activation (flush stack, dispatch via methodCache) */
extern Oop vm_send_selector(Oop selector, uint32_t nargs, uint32_t byte_len);
extern Oop vm_send_super(Oop selector, uint32_t super_class_tag, uint32_t nargs, uint32_t byte_len);
extern Oop vm_send_closure_value(uint32_t nargs, uint32_t byte_len);

/* Real StackPage returns */
extern Oop vm_return_method(Oop val);
extern Oop vm_return_block(Oop val);

/* -------------------------------------------------------------------------
 * Cold Slow-Path Continuations (lowered to musttail -> cold ghccc thunks!)
 * ------------------------------------------------------------------------- */
extern Oop vm_cold_generic(void);
extern Oop vm_cold_arith_mixed(void);
extern Oop vm_cold_float_box(double val);
extern Oop vm_cold_marry_this_context(void);
extern Oop vm_cold_marry_for_closure(uint32_t num_copied);
extern Oop vm_cold_context_ivar(uint32_t idx);

/* -------------------------------------------------------------------------
 * Pass 2 Copy-and-Patch Stencil Intrinsics (ignored by Pass 1)
 * ------------------------------------------------------------------------- */
extern int64_t vm_imm_i32(void);
extern int64_t vm_imm_i32_1(void);
extern Oop     vm_get_temp_fp_off(int64_t fp_off);
extern void    vm_set_temp_fp_off(int64_t fp_off, Oop val);
extern Oop     vm_branch_cond_i1(uint32_t take_branch);
extern Oop     vm_send_pic(uint32_t nargs);
extern Oop     vm_send_pic_special(uint32_t nargs);

#define LIKELY(x)   __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

/* Spur64 forwarding pointer check: non-immediate with classIndex == 8 (or 0) */
static inline __attribute__((always_inline)) int spur64_is_forwarded(Oop oop) {
    if (UNLIKELY(OOP_IS_PTR(oop))) {
        return UNLIKELY((vm_mem_ldw(oop, 0) & SPUR_FWD_MASK) == 0U);
    }
    return 0;
}

/* Spur64 SmallFloat64 result encode (fast path) or cold floatObjectOf fallback */
static inline __attribute__((always_inline)) Oop spur64_finish_float(double d) {
    uint64_t rot;
    __builtin_memcpy(&rot, &d, sizeof(rot));
    rot = (rot << 1) | (rot >> 63);
    if (UNLIKELY(rot <= 1ULL)) {
        vm_stack_push((Oop)((rot << 3) | SPUR_SFLOAT_TAG));
        return vm_dispatch_next(1);
    }
    rot -= (SPUR_SFLOAT_EXP_OFFSET << (SPUR_SFLOAT_MANTISSA_BITS + 1));
    if (LIKELY((rot - 2ULL) < ((1ULL << 61) - 2ULL))) {
        vm_stack_push((Oop)((rot << 3) | SPUR_SFLOAT_TAG));
        return vm_dispatch_next(1);
    }
    return vm_cold_float_box(d);
}

#endif /* PHARO_LLVMIR_VM_INTRINSICS_H */
