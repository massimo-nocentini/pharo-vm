/* vm_intrinsics.h - Canonical @vm.* intrinsics for the Single-Source-of-Truth
 *                   LLVM IR bytecode specification (src/bytecodes.c).
 *
 * When src/bytecodes.c is compiled with `clang -O2 -emit-llvm -S`, these
 * external declarations survive as explicit LLVM IR calls (`call ... @vm_*`)
 * inside each canonical bytecode function, cleanly separating Smalltalk
 * bytecode semantics from backend lowering:
 *
 *   - Pass 1 (tools/lower_interpreter.py): lowers @vm_* into direct uniform-frame
 *     operations + TOS=0/1 register caching + ghccc/musttail (native) or
 *     wasm32 musttail (WebAssembly) dispatch.
 *   - Pass 2 (tools/lower_copy_and_patch.py): lowers @vm_* into symbolic
 *     relocation holes (__vm_hole_imm0, __vm_hole_lit0, __vm_hole_target,
 *     __vm_hole_fallthrough, __vm_hole_ic, etc.) for x86-64 and AArch64 stencils.
 *   - Pass 3 (tools/lower_aot.py): inlines bytecode IR blocks into a single
 *     whole-method LLVM IR function, turning jumps into SSA CFG branches and
 *     lowering @vm_* for full LLVM cross-bytecode optimization (-O3).
 */
#ifndef PHARO_LLVM_PROTO_VM_INTRINSICS_H
#define PHARO_LLVM_PROTO_VM_INTRINSICS_H

#include "vm_types.h"

/* Stack operations (abstracted so backends choose TOS=0 in-memory vs TOS=1 in-register) */
extern Oop  vm_stack_pop(void);
extern Oop  vm_stack_peek(uint32_t depth);
extern void vm_stack_push(Oop value);
extern void vm_stack_drop(uint32_t count);

/* Immediate & literal operands (folded into bytecode stream in Pass 1,
 * relocation holes in Pass 2, compile-time constants in Pass 3) */
extern uint32_t vm_imm_u8(uint32_t offset);
extern int32_t  vm_imm_i16_extb(void);
extern uint32_t vm_imm_slot(void);       /* embedded 0..7 index from opcode low bits */
extern Oop      vm_read_literal(uint32_t lit_idx);

/* Uniform frame & receiver access */
extern Oop  vm_get_receiver(void);
extern Oop  vm_get_temp(uint32_t idx);
extern void vm_set_temp(uint32_t idx, Oop val);
extern Oop  vm_get_ivar(uint32_t idx);
extern void vm_set_ivar(uint32_t idx, Oop val);

/* Control flow & dispatch continuations */
extern Oop  vm_dispatch_next(uint32_t byte_len);
extern Oop  vm_branch_rel(int32_t delta, uint32_t byte_len);
extern Oop  vm_branch_if_true(Oop cond, int32_t delta, uint32_t byte_len);
extern Oop  vm_branch_if_false(Oop cond, int32_t delta, uint32_t byte_len);
extern Oop  vm_branch_cond_i1(uint32_t cond_bool, int32_t delta, uint32_t byte_len);

/* Uniform-frame monomorphic inline-cached send & return */
extern Oop  vm_send_ic(uint32_t lit_idx, uint32_t nargs, uint32_t byte_len);
extern Oop  vm_return_value(Oop value);

/* Safepoint & cold slow-path hooks */
extern void vm_safepoint(void);
extern Oop  vm_cold_add(Oop a, Oop b);
extern Oop  vm_cold_sub(Oop a, Oop b);
extern Oop  vm_cold_mul(Oop a, Oop b);
extern Oop  vm_cold_at(Oop rcvr, Oop idx);
extern Oop  vm_cold_at_put(Oop rcvr, Oop idx, Oop val);

#define LIKELY(x)   __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

#endif /* PHARO_LLVM_PROTO_VM_INTRINSICS_H */
