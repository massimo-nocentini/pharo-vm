/* jit_stitcher.c - Zero-LLVM-at-runtime Copy-and-Patch Baseline JIT (x86-64).
 *
 * Uses build/stencils_x86_64.h (extracted at build time from canonical.ll) to
 * compile any Pharo SistaV1 CompiledMethod into native machine code in microseconds:
 *   1. Fuses hot bytecode pairs (send< + jumpIfFalse, send<= + jumpIfFalse, pushOne + send+).
 *   2. Computes TOS=0/1 register-caching state per bytecode.
 *   3. Allocates a 2-page contiguous W^X region: [RX code page | RW data pool page].
 *   4. Copies stencils consecutively (zero jumps between sequential bytecodes) and
 *      patches all RIP-relative data-pool and intra-method branch relocations.
 *   5. Seals the code page PROT_READ|PROT_EXEC; Spur moving GC updates literals
 *      directly in the RW data pool page without ever remapping code writable!
 */
#define _GNU_SOURCE
#include "vm_types.h"
#include "stencils_x86_64.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef struct {
    uint32_t pc;
    uint32_t byte_len;
    uint32_t target_pc;
    uint8_t  has_target;
    uint8_t  in_tos;
    uint8_t  out_tos;
    uint8_t  is_fused;
    uint16_t stencil_id;
    uint32_t imm0;
    uint32_t lit_idx;
    uint32_t ic_idx;
    uint32_t sel_id;
    uint32_t code_off;
    uint32_t code_end;
} JITInsn;

static int choose_stencil(const CompiledMethod *m, uint32_t pc, uint8_t in_tos,
                          const uint8_t *is_jump_target, JITInsn *ins) {
    const uint8_t *bc = m->bytecodes;
    uint8_t op = bc[pc];
    memset(ins, 0, sizeof(*ins));
    ins->pc = pc;
    ins->in_tos = in_tos;

    /* Superinstruction fusion (only when second bytecode is not a jump target) */
    if (op == OP_SEND_LT && pc + 2 < m->bytecode_len &&
        bc[pc + 1] == OP_JUMP_FALSE_U8 && !is_jump_target[pc + 1]) {
        ins->byte_len = 3;
        ins->target_pc = pc + 3 + bc[pc + 2];
        ins->has_target = 1;
        ins->out_tos = 0;
        ins->is_fused = 1;
        ins->stencil_id = in_tos ? ST_X86_64_STENCIL_FUSED_LT_JFALSE_S1 : ST_X86_64_STENCIL_FUSED_LT_JFALSE_S0;
        return 1;
    }
    if (op == OP_SEND_LE && pc + 2 < m->bytecode_len &&
        bc[pc + 1] == OP_JUMP_FALSE_U8 && !is_jump_target[pc + 1]) {
        ins->byte_len = 3;
        ins->target_pc = pc + 3 + bc[pc + 2];
        ins->has_target = 1;
        ins->out_tos = 0;
        ins->is_fused = 1;
        ins->stencil_id = in_tos ? ST_X86_64_STENCIL_FUSED_LE_JFALSE_S1 : ST_X86_64_STENCIL_FUSED_LE_JFALSE_S0;
        return 1;
    }
    if (op == OP_PUSH_ONE && pc + 1 < m->bytecode_len &&
        bc[pc + 1] == OP_SEND_ADD && !is_jump_target[pc + 1]) {
        ins->byte_len = 2;
        ins->out_tos = 1;
        ins->is_fused = 1;
        ins->stencil_id = in_tos ? ST_X86_64_STENCIL_FUSED_ADD_ONE_S1 : ST_X86_64_STENCIL_FUSED_ADD_ONE_S0;
        return 1;
    }

    ins->byte_len = 1;
    switch (op) {
        case OP_PUSH_IVAR_0: case OP_PUSH_IVAR_1: case OP_PUSH_IVAR_2: case OP_PUSH_IVAR_3: {
            static const uint16_t s0[4] = { ST_X86_64_STENCIL_PUSH_IVAR_0_S0, ST_X86_64_STENCIL_PUSH_IVAR_1_S0,
                                            ST_X86_64_STENCIL_PUSH_IVAR_2_S0, ST_X86_64_STENCIL_PUSH_IVAR_3_S0 };
            static const uint16_t s1[4] = { ST_X86_64_STENCIL_PUSH_IVAR_0_S1, ST_X86_64_STENCIL_PUSH_IVAR_1_S1,
                                            ST_X86_64_STENCIL_PUSH_IVAR_2_S1, ST_X86_64_STENCIL_PUSH_IVAR_3_S1 };
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? s1[op & 3] : s0[op & 3];
            return 1;
        }
        case OP_PUSH_LIT_0: case OP_PUSH_LIT_1: case OP_PUSH_LIT_2: case OP_PUSH_LIT_3:
            ins->lit_idx = op & 3;
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_PUSH_LIT_S1 : ST_X86_64_STENCIL_PUSH_LIT_S0;
            return 1;
        case OP_PUSH_LIT_U8:
            ins->byte_len = 2;
            ins->lit_idx = bc[pc + 1];
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_PUSH_LIT_S1 : ST_X86_64_STENCIL_PUSH_LIT_S0;
            return 1;
        case OP_PUSH_TEMP_0: case OP_PUSH_TEMP_1: case OP_PUSH_TEMP_2: case OP_PUSH_TEMP_3:
        case OP_PUSH_TEMP_4: case OP_PUSH_TEMP_5: case OP_PUSH_TEMP_6: case OP_PUSH_TEMP_7: {
            static const uint16_t s0[8] = {
                ST_X86_64_STENCIL_PUSH_TEMP_0_S0, ST_X86_64_STENCIL_PUSH_TEMP_1_S0,
                ST_X86_64_STENCIL_PUSH_TEMP_2_S0, ST_X86_64_STENCIL_PUSH_TEMP_3_S0,
                ST_X86_64_STENCIL_PUSH_TEMP_4_S0, ST_X86_64_STENCIL_PUSH_TEMP_5_S0,
                ST_X86_64_STENCIL_PUSH_TEMP_6_S0, ST_X86_64_STENCIL_PUSH_TEMP_7_S0 };
            static const uint16_t s1[8] = {
                ST_X86_64_STENCIL_PUSH_TEMP_0_S1, ST_X86_64_STENCIL_PUSH_TEMP_1_S1,
                ST_X86_64_STENCIL_PUSH_TEMP_2_S1, ST_X86_64_STENCIL_PUSH_TEMP_3_S1,
                ST_X86_64_STENCIL_PUSH_TEMP_4_S1, ST_X86_64_STENCIL_PUSH_TEMP_5_S1,
                ST_X86_64_STENCIL_PUSH_TEMP_6_S1, ST_X86_64_STENCIL_PUSH_TEMP_7_S1 };
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? s1[op & 7] : s0[op & 7];
            return 1;
        }
        case OP_PUSH_TEMP_U8:
            ins->byte_len = 2;
            ins->imm0 = bc[pc + 1];
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_PUSH_TEMP_U8_S1 : ST_X86_64_STENCIL_PUSH_TEMP_U8_S0;
            return 1;
        case OP_PUSH_RCVR:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_PUSH_RCVR_S1 : ST_X86_64_STENCIL_PUSH_RCVR_S0;
            return 1;
        case OP_PUSH_TRUE:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_PUSH_TRUE_S1 : ST_X86_64_STENCIL_PUSH_TRUE_S0;
            return 1;
        case OP_PUSH_FALSE:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_PUSH_FALSE_S1 : ST_X86_64_STENCIL_PUSH_FALSE_S0;
            return 1;
        case OP_PUSH_NIL:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_PUSH_NIL_S1 : ST_X86_64_STENCIL_PUSH_NIL_S0;
            return 1;
        case OP_PUSH_ZERO:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_PUSH_ZERO_S1 : ST_X86_64_STENCIL_PUSH_ZERO_S0;
            return 1;
        case OP_PUSH_ONE:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_PUSH_ONE_S1 : ST_X86_64_STENCIL_PUSH_ONE_S0;
            return 1;
        case OP_PUSH_INT_U8:
            ins->byte_len = 2;
            ins->imm0 = bc[pc + 1];
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_PUSH_INT_U8_S1 : ST_X86_64_STENCIL_PUSH_INT_U8_S0;
            return 1;
        case OP_DUP:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_DUP_S1 : ST_X86_64_STENCIL_DUP_S0;
            return 1;
        case OP_POP_IVAR_0: case OP_POP_IVAR_1: case OP_POP_IVAR_2: case OP_POP_IVAR_3: {
            static const uint16_t s0[4] = { ST_X86_64_STENCIL_POP_IVAR_0_S0, ST_X86_64_STENCIL_POP_IVAR_1_S0,
                                            ST_X86_64_STENCIL_POP_IVAR_2_S0, ST_X86_64_STENCIL_POP_IVAR_3_S0 };
            static const uint16_t s1[4] = { ST_X86_64_STENCIL_POP_IVAR_0_S1, ST_X86_64_STENCIL_POP_IVAR_1_S1,
                                            ST_X86_64_STENCIL_POP_IVAR_2_S1, ST_X86_64_STENCIL_POP_IVAR_3_S1 };
            ins->out_tos = 0;
            ins->stencil_id = in_tos ? s1[op & 3] : s0[op & 3];
            return 1;
        }
        case OP_POP_TEMP_0: case OP_POP_TEMP_1: case OP_POP_TEMP_2: case OP_POP_TEMP_3:
        case OP_POP_TEMP_4: case OP_POP_TEMP_5: case OP_POP_TEMP_6: case OP_POP_TEMP_7: {
            static const uint16_t s0[8] = {
                ST_X86_64_STENCIL_POP_TEMP_0_S0, ST_X86_64_STENCIL_POP_TEMP_1_S0,
                ST_X86_64_STENCIL_POP_TEMP_2_S0, ST_X86_64_STENCIL_POP_TEMP_3_S0,
                ST_X86_64_STENCIL_POP_TEMP_4_S0, ST_X86_64_STENCIL_POP_TEMP_5_S0,
                ST_X86_64_STENCIL_POP_TEMP_6_S0, ST_X86_64_STENCIL_POP_TEMP_7_S0 };
            static const uint16_t s1[8] = {
                ST_X86_64_STENCIL_POP_TEMP_0_S1, ST_X86_64_STENCIL_POP_TEMP_1_S1,
                ST_X86_64_STENCIL_POP_TEMP_2_S1, ST_X86_64_STENCIL_POP_TEMP_3_S1,
                ST_X86_64_STENCIL_POP_TEMP_4_S1, ST_X86_64_STENCIL_POP_TEMP_5_S1,
                ST_X86_64_STENCIL_POP_TEMP_6_S1, ST_X86_64_STENCIL_POP_TEMP_7_S1 };
            ins->out_tos = 0;
            ins->stencil_id = in_tos ? s1[op & 7] : s0[op & 7];
            return 1;
        }
        case OP_POP_TEMP_U8:
            ins->byte_len = 2;
            ins->imm0 = bc[pc + 1];
            ins->out_tos = 0;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_POP_TEMP_U8_S1 : ST_X86_64_STENCIL_POP_TEMP_U8_S0;
            return 1;
        case OP_STORE_TEMP_U8:
            ins->byte_len = 2;
            ins->imm0 = bc[pc + 1];
            ins->out_tos = in_tos;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_STORE_TEMP_S1 : ST_X86_64_STENCIL_STORE_TEMP_S0;
            return 1;
        case OP_POP:
            ins->out_tos = 0;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_POP_S1 : ST_X86_64_STENCIL_POP_S0;
            return 1;
        case OP_RETURN_RCVR:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_RETURN_RCVR_S1 : ST_X86_64_STENCIL_RETURN_RCVR_S0;
            return 1;
        case OP_RETURN_TRUE:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_RETURN_TRUE_S1 : ST_X86_64_STENCIL_RETURN_TRUE_S0;
            return 1;
        case OP_RETURN_FALSE:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_RETURN_FALSE_S1 : ST_X86_64_STENCIL_RETURN_FALSE_S0;
            return 1;
        case OP_RETURN_NIL:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_RETURN_NIL_S1 : ST_X86_64_STENCIL_RETURN_NIL_S0;
            return 1;
        case OP_RETURN_TOP:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_RETURN_TOP_S1 : ST_X86_64_STENCIL_RETURN_TOP_S0;
            return 1;
        case OP_SEND_ADD:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_ADD_S1 : ST_X86_64_STENCIL_SEND_ADD_S0;
            return 1;
        case OP_SEND_SUB:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_SUB_S1 : ST_X86_64_STENCIL_SEND_SUB_S0;
            return 1;
        case OP_SEND_MUL:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_MUL_S1 : ST_X86_64_STENCIL_SEND_MUL_S0;
            return 1;
        case OP_SEND_LT:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_LT_S1 : ST_X86_64_STENCIL_SEND_LT_S0;
            return 1;
        case OP_SEND_GT:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_GT_S1 : ST_X86_64_STENCIL_SEND_GT_S0;
            return 1;
        case OP_SEND_LE:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_LE_S1 : ST_X86_64_STENCIL_SEND_LE_S0;
            return 1;
        case OP_SEND_GE:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_GE_S1 : ST_X86_64_STENCIL_SEND_GE_S0;
            return 1;
        case OP_SEND_EQ:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_EQ_S1 : ST_X86_64_STENCIL_SEND_EQ_S0;
            return 1;
        case OP_SEND_NE:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_NE_S1 : ST_X86_64_STENCIL_SEND_NE_S0;
            return 1;
        case OP_SEND_AT:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_AT_S1 : ST_X86_64_STENCIL_SEND_AT_S0;
            return 1;
        case OP_SEND_AT_PUT:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_AT_PUT_S1 : ST_X86_64_STENCIL_SEND_AT_PUT_S0;
            return 1;
        case OP_SEND_SIZE:
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_SIZE_S1 : ST_X86_64_STENCIL_SEND_SIZE_S0;
            return 1;
        case OP_JUMP_FWD_U8:
            ins->byte_len = 2;
            ins->target_pc = pc + 2 + bc[pc + 1];
            ins->has_target = 1;
            ins->out_tos = in_tos;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_JUMP_FWD_S1 : ST_X86_64_STENCIL_JUMP_FWD_S0;
            return 1;
        case OP_JUMP_TRUE_U8:
            ins->byte_len = 2;
            ins->target_pc = pc + 2 + bc[pc + 1];
            ins->has_target = 1;
            ins->out_tos = 0;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_JUMP_TRUE_S1 : ST_X86_64_STENCIL_JUMP_TRUE_S0;
            return 1;
        case OP_JUMP_FALSE_U8:
            ins->byte_len = 2;
            ins->target_pc = pc + 2 + bc[pc + 1];
            ins->has_target = 1;
            ins->out_tos = 0;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_JUMP_FALSE_S1 : ST_X86_64_STENCIL_JUMP_FALSE_S0;
            return 1;
        case OP_EXT_B: {
            int32_t delta = ((int32_t)(int8_t)bc[pc + 1] << 8) + (int32_t)bc[pc + 3];
            ins->byte_len = 4;
            ins->target_pc = (uint32_t)((int32_t)pc + 4 + delta);
            ins->has_target = 1;
            ins->out_tos = in_tos;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_JUMP_BACK_S1 : ST_X86_64_STENCIL_JUMP_BACK_S0;
            return 1;
        }
        case OP_SEND_0ARG_0: case OP_SEND_0ARG_1:
            ins->ic_idx = op & 1;
            ins->sel_id = (uint32_t)m->literals[ins->ic_idx];
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_0ARG_S1 : ST_X86_64_STENCIL_SEND_0ARG_S0;
            return 1;
        case OP_SEND_1ARG_0: case OP_SEND_1ARG_1:
            ins->ic_idx = op & 1;
            ins->sel_id = (uint32_t)m->literals[ins->ic_idx];
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_1ARG_S1 : ST_X86_64_STENCIL_SEND_1ARG_S0;
            return 1;
        case OP_SEND_2ARG_0:
            ins->ic_idx = 0;
            ins->sel_id = (uint32_t)m->literals[0];
            ins->out_tos = 1;
            ins->stencil_id = in_tos ? ST_X86_64_STENCIL_SEND_2ARG_S1 : ST_X86_64_STENCIL_SEND_2ARG_S0;
            return 1;
        default:
            fprintf(stderr, "jit_compile: unsupported opcode %u at pc=%u in %s\n", op, pc, m->name);
            return 0;
    }
}

static uint32_t pool_add(uint64_t *pool, uint32_t *len, uint32_t cap, uint64_t val) {
    if (*len >= cap) {
        fprintf(stderr, "jit_compile: data pool overflow\n");
        abort();
    }
    uint32_t idx = (*len)++;
    pool[idx] = val;
    return idx;
}

static uint32_t pool_find_or_add(uint64_t *pool, uint32_t *len, uint32_t cap, uint64_t val) {
    for (uint32_t i = 0; i < *len; i++) {
        if (pool[i] == val) return i;
    }
    return pool_add(pool, len, cap, val);
}

int jit_compile_method(VMState *vm, CompiledMethod *m) {
    (void)vm;
    if (m->bytecode_len == 0 || m->bytecode_len > 512) return 0;

    /* 1. Discover all jump targets so fusion never merges across a branch target */
    uint8_t is_target[512];
    memset(is_target, 0, sizeof(is_target));
    for (uint32_t pc = 0; pc < m->bytecode_len; ) {
        uint8_t op = m->bytecodes[pc];
        if (op == OP_JUMP_FWD_U8 || op == OP_JUMP_TRUE_U8 || op == OP_JUMP_FALSE_U8) {
            uint32_t t = pc + 2 + m->bytecodes[pc + 1];
            if (t < m->bytecode_len) is_target[t] = 1;
            pc += 2;
        } else if (op == OP_EXT_B) {
            int32_t d = ((int32_t)(int8_t)m->bytecodes[pc + 1] << 8) + (int32_t)m->bytecodes[pc + 3];
            uint32_t t = (uint32_t)((int32_t)pc + 4 + d);
            if (t < m->bytecode_len) is_target[t] = 1;
            pc += 4;
        } else if (op == OP_PUSH_LIT_U8 || op == OP_PUSH_TEMP_U8 || op == OP_PUSH_INT_U8 ||
                   op == OP_POP_TEMP_U8 || op == OP_STORE_TEMP_U8) {
            pc += 2;
        } else {
            pc += 1;
        }
    }

    /* 2. Compute TOS=0/1 state per bytecode and select stencils */
    int8_t tos_at_pc[512];
    memset(tos_at_pc, -1, sizeof(tos_at_pc));
    tos_at_pc[0] = 0;

    JITInsn insns[256];
    uint32_t n_insns = 0;
    uint32_t pc_to_code_off[512];
    memset(pc_to_code_off, 0, sizeof(pc_to_code_off));

    uint32_t total_code = 0;
    for (uint32_t pc = 0; pc < m->bytecode_len; ) {
        uint8_t in_s = (tos_at_pc[pc] >= 0) ? (uint8_t)tos_at_pc[pc] : 0;
        JITInsn *ins = &insns[n_insns];
        if (!choose_stencil(m, pc, in_s, is_target, ins)) return 0;

        const StencilDesc *sd = &x86_64_stencils[ins->stencil_id];
        ins->code_off = total_code;
        pc_to_code_off[pc] = total_code;
        total_code += sd->size;
        ins->code_end = total_code;
        n_insns++;

        uint32_t next_pc = pc + ins->byte_len;
        if (ins->has_target && ins->target_pc < m->bytecode_len && tos_at_pc[ins->target_pc] < 0) {
            tos_at_pc[ins->target_pc] = (int8_t)ins->out_tos;
        }
        uint8_t op = m->bytecodes[pc];
        int falls_through = (op != OP_JUMP_FWD_U8 && op != OP_EXT_B &&
                             op != OP_RETURN_RCVR && op != OP_RETURN_TRUE &&
                             op != OP_RETURN_FALSE && op != OP_RETURN_NIL && op != OP_RETURN_TOP);
        if (falls_through && next_pc < m->bytecode_len && tos_at_pc[next_pc] < 0) {
            tos_at_pc[next_pc] = (int8_t)ins->out_tos;
        }
        pc = next_pc;
    }

    /* 3. Allocate 2-page contiguous W^X region:
     *    Page 0 = code (sealed PROT_READ|PROT_EXEC)
     *    Page 1 = data pool (stays PROT_READ|PROT_WRITE for Spur moving GC!) */
    size_t page_sz = (size_t)sysconf(_SC_PAGESIZE);
    size_t code_pages = (total_code + page_sz - 1) / page_sz;
    if (code_pages == 0) code_pages = 1;
    size_t code_region_sz = code_pages * page_sz;
    size_t pool_region_sz = page_sz;

    uint8_t *region = (uint8_t *)mmap(NULL, code_region_sz + pool_region_sz,
                                      PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (region == MAP_FAILED) {
        perror("mmap");
        return 0;
    }
    uint8_t  *code = region;
    uint64_t *pool = (uint64_t *)(region + code_region_sz);
    uint32_t  pool_len = 0;
    uint32_t  pool_cap = (uint32_t)(pool_region_sz / sizeof(uint64_t));
    memset(m->jit_lit_pool_map, 0, sizeof(m->jit_lit_pool_map));

    /* 4. Copy stencils & patch all relocations */
    for (uint32_t i = 0; i < n_insns; i++) {
        const JITInsn *ins = &insns[i];
        const StencilDesc *sd = &x86_64_stencils[ins->stencil_id];
        if (sd->size > 0) {
            memcpy(code + ins->code_off, sd->code, sd->size);
        }

        for (uint16_t r_i = 0; r_i < sd->num_relocs; r_i++) {
            const StencilReloc *rel = &sd->relocs[r_i];
            uint8_t *patch_site = code + ins->code_off + rel->offset;

            if (rel->kind == RELOC_X64_REL32) {
                uint8_t *target_addr = NULL;
                if (rel->hole == HOLE_TARGET) {
                    target_addr = code + pc_to_code_off[ins->target_pc];
                } else if (rel->hole == HOLE_FALLTHROUGH) {
                    target_addr = code + ins->code_end;
                } else {
                    fprintf(stderr, "jit_compile: unexpected REL32 hole %d in %s\n", rel->hole, sd->name);
                    abort();
                }
                intptr_t disp = (intptr_t)target_addr - (intptr_t)patch_site + (intptr_t)rel->addend;
                int32_t disp32 = (int32_t)disp;
                memcpy(patch_site, &disp32, sizeof(disp32));
            } else if (rel->kind == RELOC_X64_PC32 || rel->kind == RELOC_X64_GOT_PC32) {
                uint32_t slot = 0;
                switch (rel->hole) {
                    case HOLE_IMM0:
                        slot = pool_find_or_add(pool, &pool_len, pool_cap, (uint64_t)ins->imm0);
                        break;
                    case HOLE_SEL0:
                        slot = pool_find_or_add(pool, &pool_len, pool_cap, (uint64_t)ins->sel_id);
                        break;
                    case HOLE_LIT0:
                        /* Dedicated slot per literal so Spur moving GC can update it cleanly */
                        if (m->jit_lit_pool_map[ins->lit_idx] == 0) {
                            slot = pool_add(pool, &pool_len, pool_cap, (uint64_t)m->literals[ins->lit_idx]);
                            m->jit_lit_pool_map[ins->lit_idx] = slot + 1;
                        } else {
                            slot = m->jit_lit_pool_map[ins->lit_idx] - 1;
                        }
                        break;
                    case HOLE_IC0:
                        slot = pool_find_or_add(pool, &pool_len, pool_cap, (uint64_t)(uintptr_t)&m->ics[ins->ic_idx]);
                        break;
                    case HOLE_RESUME:
                        slot = pool_add(pool, &pool_len, pool_cap, (uint64_t)(uintptr_t)(code + ins->code_end));
                        break;
                    case HOLE_NEXT_IP:
                        slot = pool_add(pool, &pool_len, pool_cap, (uint64_t)(uintptr_t)(m->bytecodes + ins->pc + ins->byte_len));
                        break;
                    case HOLE_CUR_IP:
                        slot = pool_add(pool, &pool_len, pool_cap, (uint64_t)(uintptr_t)(m->bytecodes + ins->pc));
                        break;
                    case HOLE_HELPER_SLOW_ADD:
                        slot = pool_find_or_add(pool, &pool_len, pool_cap, (uint64_t)(uintptr_t)&vm_slow_add);
                        break;
                    case HOLE_HELPER_SLOW_SUB:
                        slot = pool_find_or_add(pool, &pool_len, pool_cap, (uint64_t)(uintptr_t)&vm_slow_sub);
                        break;
                    case HOLE_HELPER_SLOW_MUL:
                        slot = pool_find_or_add(pool, &pool_len, pool_cap, (uint64_t)(uintptr_t)&vm_slow_mul);
                        break;
                    case HOLE_HELPER_SLOW_AT:
                        slot = pool_find_or_add(pool, &pool_len, pool_cap, (uint64_t)(uintptr_t)&vm_slow_at);
                        break;
                    case HOLE_HELPER_SLOW_AT_PUT:
                        slot = pool_find_or_add(pool, &pool_len, pool_cap, (uint64_t)(uintptr_t)&vm_slow_at_put);
                        break;
                    case HOLE_HELPER_SAFEPOINT:
                        slot = pool_find_or_add(pool, &pool_len, pool_cap, (uint64_t)(uintptr_t)&vm_safepoint_poll);
                        break;
                    case HOLE_HELPER_IC_MISS:
                        slot = pool_find_or_add(pool, &pool_len, pool_cap, (uint64_t)(uintptr_t)&vm_ic_miss);
                        break;
                    default:
                        fprintf(stderr, "jit_compile: unexpected PC32 hole %d in %s\n", rel->hole, sd->name);
                        abort();
                }
                intptr_t disp = (intptr_t)&pool[slot] - (intptr_t)patch_site + (intptr_t)rel->addend;
                int32_t disp32 = (int32_t)disp;
                memcpy(patch_site, &disp32, sizeof(disp32));
            } else {
                fprintf(stderr, "jit_compile: unexpected reloc kind %d in %s\n", rel->kind, sd->name);
                abort();
            }
        }
    }

    /* 5. Enforce W^X: seal code page RX while leaving data pool RW */
    if (mprotect(code, code_region_sz, PROT_READ | PROT_EXEC) != 0) {
        perror("mprotect");
        munmap(region, code_region_sz + pool_region_sz);
        return 0;
    }

    m->jit_code = code;
    m->jit_code_size = total_code;
    m->jit_data_pool = pool;
    m->jit_data_pool_len = pool_len;
    m->active_entry = code;
    return 1;
}

void jit_free_method(CompiledMethod *m) {
    if (!m->jit_code) return;
    size_t page_sz = (size_t)sysconf(_SC_PAGESIZE);
    size_t code_pages = (m->jit_code_size + page_sz - 1) / page_sz;
    if (code_pages == 0) code_pages = 1;
    munmap(m->jit_code, code_pages * page_sz + page_sz);
    m->jit_code = NULL;
    m->jit_code_size = 0;
    m->jit_data_pool = NULL;
    m->jit_data_pool_len = 0;
}
