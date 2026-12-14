#!/usr/bin/env python3
"""lower_pass2.py - Pass 2 (Build-Time Copy-and-Patch Baseline JIT Stencils)
                    of the Unified LLVM IR Instruction Representation for
                    Pharo's native Spur64 StackInterpreter.

Lowers the EXACT SAME canonical.ll used by Pass 1 (compiled from
src/llvmir/src/bytecodes.c) into position-independent Copy-and-Patch stencils
for BOTH x86_64 (executable) and aarch64 (multi-ISA verification):

  - Same 6 pinned VM registers as Pass 1 (ghccc on x86_64: r13/rbp/r12/rbx/r14/rsi;
    standard x0..x5 on aarch64), enabling zero-cost mixed-tier interoperation.
  - ZERO C ABI calls inside any stencil: every cold path `musttail`s a permanent
    static ghccc thunk in interp_pass1.o (loaded RIP-relative from the RW pool),
    guaranteeing zero JIT code addresses ever reside on the C stack.
  - ZERO raw Spur64 heap oops inside RX code pages (strict W^X):
      * Literals read directly from live %method (`[rsi + 16 + idx*8]`)
      * cur_ip / caller_ip computed as `%method + const_bc_offset`
      * Mutable 2-way PIC slots live in the adjacent RW data/PIC arena
  - Constant FP-offset temp access (eliminating runtime numArgs branching on
    every pushTemp / popStoreTemp / storeTemp).
  - Constant-nargs fast StackPage returns via direct-mapped ReturnMap.
  - Hot superinstruction fusion (compare+branch, const+arith/cmp, temp+arith/cmp).
  - Trailing `musttail @__vm_hole_fallthrough` trimmed by extract_stencils.py so
    sequential stencils execute straight through with zero dispatch overhead.

Usage:
    python3 src/llvmir/tools/lower_pass2.py canonical.ll --target x86_64 -o stencils_x86_64.ll
    python3 src/llvmir/tools/lower_pass2.py canonical.ll --target aarch64 -o stencils_aarch64.ll
"""
import argparse
import os
import re
import sys
from typing import Dict, List, Optional, Set, Tuple

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

# Reuse canonical IR parser & constants directly from lower_pass1.py
from lower_pass1 import (
    BasicBlock,
    CALL_RET_RE,
    CALL_VOID_RE,
    CanonicalFunc,
    OFF_AC,
    OFF_ARGC_P,
    OFF_ARR_AP_CI,
    OFF_ARR_AT_CI,
    OFF_BARR_AP_CI,
    OFF_BARR_AT_CI,
    OFF_BARR_SZ_CI,
    OFF_BLK_CNTS,
    OFF_BSTR_AP_CI,
    OFF_BSTR_AT_CI,
    OFF_BSYM_EQ_CI,
    OFF_CHAR_EQ_ID,
    OFF_EQ_IDENT_TBL,
    OFF_FALSE,
    OFF_FREE_START_P,
    OFF_HIDDEN_ROOTS,
    OFF_JIT_BASERSP,
    OFF_JIT_MTBL,
    OFF_JIT_OUTENT,
    OFF_JIT_SCR0,
    OFF_JIT_SCR1,
    OFF_NEW_MASK,
    OFF_NEW_START,
    OFF_NIL,
    OFF_OLD_MASK,
    OFF_OUT_TOS,
    OFF_PERM_START,
    OFF_POINT_HDR,
    OFF_RETMAP,
    OFF_SCAV_THR_P,
    OFF_SPACE_MASK,
    OFF_SPL_SELS,
    OFF_STACK_LIM_P,
    OFF_TRUE,
    TempGen,
    clean_ir_line,
    emit_load_vm_field,
    get_block_successors as _p1_get_block_successors,
    parse_args,
    parse_canonical_ll,
    simulate_block_tos as _p1_simulate_block_tos,
)

P2_TERMINATING_INTRINSICS = {
    "vm_dispatch_next",
    "vm_branch_rel",
    "vm_branch_back_rel",
    "vm_branch_if_true",
    "vm_branch_if_false",
    "vm_branch_cond_i1",
    "vm_cmp_branch_or_push",
    "vm_send_selector",
    "vm_send_super",
    "vm_send_closure_value",
    "vm_send_pic",
    "vm_send_pic_special",
    "vm_return_method",
    "vm_return_block",
    "vm_cold_generic",
    "vm_cold_arith_mixed",
    "vm_cold_float_box",
    "vm_cold_marry_this_context",
    "vm_cold_marry_for_closure",
    "vm_cold_context_ivar",
}

TARGET_HEADERS = {
    "x86_64": (
        'target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"\n'
        'target triple = "x86_64-unknown-linux-gnu"\n'
    ),
    "aarch64": (
        'target datalayout = "e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128"\n'
        'target triple = "aarch64-unknown-linux-gnu"\n'
    ),
}

# Specialized FP offsets for args 0..3 (+16..+40) and temps 0..7 (-40..-96)
SPECIAL_FP_OFFS = [16, 24, 32, 40, -40, -48, -56, -64, -72, -80, -88, -96]


def fp_off_tag(off: int) -> str:
    return f"p{off}" if off >= 0 else f"m{-off}"


def get_block_successors(lines: List[str]) -> Tuple[bool, List[str]]:
    for raw in lines:
        m_ret = CALL_RET_RE.match(raw)
        if m_ret and m_ret.group(3) in P2_TERMINATING_INTRINSICS:
            return True, []
        m_void = CALL_VOID_RE.match(raw)
        if m_void and m_void.group(1) in P2_TERMINATING_INTRINSICS:
            return True, []
    return _p1_get_block_successors(lines)


def simulate_block_tos(lines: List[str], in_has_tos: bool) -> bool:
    has_tos = in_has_tos
    for raw in lines:
        m_ret = CALL_RET_RE.match(raw)
        if m_ret:
            name = m_ret.group(3)
            if name in P2_TERMINATING_INTRINSICS:
                return has_tos
            if name == "vm_stack_pop":
                has_tos = False
            continue
        m_void = CALL_VOID_RE.match(raw)
        if m_void:
            name = m_void.group(1)
            if name in ("vm_stack_push", "vm_stack_replace_top"):
                has_tos = True
            elif name in ("vm_stack_drop", "vm_stack_drop_dyn", "vm_stack_flush"):
                has_tos = False
    return has_tos


def make_hole_decls(cc_str: str, target: str) -> str:
    imm_decls = ""
    if target == "x86_64":
        imm_decls = """
; Direct inline imm32/disp32 relocation holes on x86-64 (zero u32_pool memory loads!):
@__vm_imm_imm0                       = external dso_local global i8, !absolute_symbol !4
@__vm_imm_imm1                       = external dso_local global i8, !absolute_symbol !4
@__vm_imm_cur_ip_off                 = external dso_local global i8, !absolute_symbol !5
@__vm_imm_caller_ip_off              = external dso_local global i8, !absolute_symbol !5
@__vm_imm_target_ip_off              = external dso_local global i8, !absolute_symbol !5
@__vm_imm_lit_off                    = external dso_local global i8, !absolute_symbol !5
"""
    return f"""
; Symbolic Copy-and-Patch relocation holes (RIP-relative into adjacent RW pool on x86-64;
; ADRP+LDR on AArch64; zero raw heap oops in RX code pages):
@__vm_hole_imm0                      = external dso_local global i32
@__vm_hole_imm1                      = external dso_local global i32
@__vm_hole_cur_ip_off                = external dso_local global i32
@__vm_hole_caller_ip_off             = external dso_local global i32
@__vm_hole_target_ip_off             = external dso_local global i32
@__vm_hole_lit_off                   = external dso_local global i32
@__vm_hole_pic0                      = external dso_local global [128 x i8]
@__vm_hole_self                      = external dso_local global i8
@__vm_hole_next_pc                   = external dso_local global i8
{imm_decls}
@__vm_hole_thunk_generic_s0          = external dso_local global ptr
@__vm_hole_thunk_generic_s1          = external dso_local global ptr
@__vm_hole_thunk_arith_mixed_s0      = external dso_local global ptr
@__vm_hole_thunk_arith_mixed_s1      = external dso_local global ptr
@__vm_hole_thunk_float_box           = external dso_local global ptr
@__vm_hole_thunk_marry_this_context  = external dso_local global ptr
@__vm_hole_thunk_marry_for_closure   = external dso_local global ptr
@__vm_hole_thunk_marry_fcl_s0        = external dso_local global ptr
@__vm_hole_thunk_marry_fcl_s1        = external dso_local global ptr
@__vm_hole_thunk_context_ivar        = external dso_local global ptr
@__vm_hole_thunk_overflow            = external dso_local global ptr
@__vm_hole_thunk_events              = external dso_local global ptr
@__vm_hole_thunk_return              = external dso_local global ptr
@__vm_hole_thunk_caller_return       = external dso_local global ptr
@__vm_hole_thunk_return_miss         = external dso_local global ptr
@__vm_hole_thunk_pic_miss            = external dso_local global ptr
@__vm_hole_thunk_mega_send_0         = external dso_local global ptr
@__vm_hole_thunk_mega_send_1         = external dso_local global ptr
@__vm_hole_thunk_mega_send_2         = external dso_local global ptr
@__vm_hole_send_0                    = external dso_local global ptr
@__vm_hole_send_1                    = external dso_local global ptr
@__vm_hole_send_2                    = external dso_local global ptr
@__vm_hole_send_dyn                  = external dso_local global ptr
@__vm_hole_send_super                = external dso_local global ptr
@__vm_hole_closure_0                 = external dso_local global ptr
@__vm_hole_closure_1                 = external dso_local global ptr

declare {cc_str}i64 @__vm_hole_fallthrough(ptr, ptr, ptr, ptr, i64, i64)
declare {cc_str}i64 @__vm_hole_target(ptr, ptr, ptr, ptr, i64, i64)
declare {cc_str}i64 @__vm_hole_cold(ptr, ptr, ptr, ptr, i64, i64)
"""


def emit_imm32(
    b_lines: List[str],
    tg: TempGen,
    target: str,
    name: str,
    dst: Optional[str] = None,
) -> str:
    res = dst or tg.next("imm")
    if target == "x86_64":
        b_lines.append(f"  {res} = ptrtoint ptr @__vm_imm_{name} to i32")
    else:
        b_lines.append(f"  {res} = load i32, ptr @__vm_hole_{name}, align 4")
    return res


def emit_imm64_signed(b_lines: List[str], tg: TempGen, target: str, name: str) -> str:
    if target == "x86_64":
        v64 = tg.next("s64")
        b_lines.append(f"  {v64} = ptrtoint ptr @__vm_imm_{name} to i64")
        return v64
    v32 = tg.next("s32")
    v64 = tg.next("s64")
    b_lines.append(f"  {v32} = load i32, ptr @__vm_hole_{name}, align 4")
    b_lines.append(f"  {v64} = sext i32 {v32} to i64")
    return v64


def emit_imm64_nonneg(b_lines: List[str], tg: TempGen, target: str, name: str) -> str:
    if target == "x86_64":
        v64 = tg.next("u64")
        b_lines.append(f"  {v64} = ptrtoint ptr @__vm_imm_{name} to i64")
        return v64
    v32 = tg.next("u32")
    v64 = tg.next("u64")
    b_lines.append(f"  {v32} = load i32, ptr @__vm_hole_{name}, align 4")
    b_lines.append(f"  {v64} = zext i32 {v32} to i64")
    return v64


def emit_cur_ip(b_lines: List[str], tg: TempGen, target: str, hole_name: str = "cur_ip_off") -> str:
    mp = tg.next("mip")
    off64 = emit_imm64_nonneg(b_lines, tg, target, hole_name)
    res = tg.next("cip")
    b_lines.append(f"  {mp} = inttoptr i64 %method to ptr")
    b_lines.append(f"  {res} = getelementptr inbounds i8, ptr {mp}, i64 {off64}")
    return res


def emit_indirect_tail_thunk(
    b_lines: List[str],
    tg: TempGen,
    cc_str: str,
    thunk_hole: str,
    ip_var: str,
    sp_var: str,
    fp_var: str,
    tos_var: str,
    m_var: str,
) -> None:
    fn = tg.next("thfn")
    res = tg.next("thr")
    b_lines.append(f"  {fn} = load ptr, ptr {thunk_hole}, align 8")
    b_lines.append(
        f"  {res} = musttail call {cc_str}i64 {fn}(ptr %vm, ptr {ip_var}, ptr {sp_var}, ptr {fp_var}, i64 {tos_var}, i64 {m_var})"
    )
    b_lines.append(f"  ret i64 {res}")


def emit_fallthrough(
    b_lines: List[str],
    tg: TempGen,
    cc_str: str,
    sp_var: str,
    tos_var: str,
    has_tos: bool,
) -> None:
    r = tg.next("ft")
    tos_arg = tos_var if has_tos else "poison"
    b_lines.append(
        f"  {r} = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr {sp_var}, ptr %fp, i64 {tos_arg}, i64 %method)"
    )
    b_lines.append(f"  ret i64 {r}")


def emit_jump_target(
    b_lines: List[str],
    tg: TempGen,
    cc_str: str,
    sp_var: str,
    tos_var: str,
    has_tos: bool,
) -> None:
    r = tg.next("jt")
    tos_arg = tos_var if has_tos else "poison"
    b_lines.append(
        f"  {r} = musttail call {cc_str}i64 @__vm_hole_target(ptr %vm, ptr %ip, ptr {sp_var}, ptr %fp, i64 {tos_arg}, i64 %method)"
    )
    b_lines.append(f"  ret i64 {r}")


A64_RSB_CALL_CONSTRAINTS = (
    "={x22},={x23},={x24},={x25},={x16},={x21},{x16},{x20},{x21},{x22},{x23},{x24},{x25},"
    "~{x0},~{x1},~{x2},~{x3},~{x4},~{x5},~{x6},~{x7},~{x8},~{x9},~{x10},~{x11},"
    "~{x12},~{x13},~{x14},~{x15},~{x17},~{x19},~{x26},~{x27},~{x28},"
    "~{q0},~{q1},~{q2},~{q3},~{q4},~{q5},~{q6},~{q7},~{q8},~{q9},~{q10},~{q11},"
    "~{q12},~{q13},~{q14},~{q15},~{q16},~{q17},~{q18},~{q19},~{q20},~{q21},"
    "~{q22},~{q23},~{q24},~{q25},~{q26},~{q27},~{q28},~{q29},~{q30},~{q31},"
    "~{nzcv},~{memory}"
)

X64_RSB_CALL_CONSTRAINTS = (
    "={r12},={rbx},={r14},={rsi},={rbp},*m,{r13},{rbp},{r12},{rbx},{r14},{rsi},"
    "~{rax},~{rcx},~{rdx},~{rdi},~{r8},~{r9},~{r10},~{r11},~{r15},"
    "~{xmm0},~{xmm1},~{xmm2},~{xmm3},~{xmm4},~{xmm5},~{xmm6},~{xmm7},"
    "~{xmm8},~{xmm9},~{xmm10},~{xmm11},~{xmm12},~{xmm13},~{xmm14},~{xmm15},"
    "~{dirflag},~{fpsr},~{flags},~{memory}"
)


X64_RSB_CALL_REG_CONSTRAINTS = (
    "={r12},={rbx},={r14},={rsi},={rax},={rbp},{rax},{r13},{rbp},{r12},{rbx},{r14},{rsi},"
    "~{rcx},~{rdx},~{rdi},~{r8},~{r9},~{r10},~{r11},~{r15},"
    "~{xmm0},~{xmm1},~{xmm2},~{xmm3},~{xmm4},~{xmm5},~{xmm6},~{xmm7},"
    "~{xmm8},~{xmm9},~{xmm10},~{xmm11},~{xmm12},~{xmm13},~{xmm14},~{xmm15},"
    "~{dirflag},~{fpsr},~{flags},~{memory}"
)


def emit_rsb_call(
    b_lines: List[str],
    tg: TempGen,
    target: str,
    p_ent: str,
    cip: str,
    cur_sp: str,
    rcvr: str,
    cm: str,
    indirect_reg: bool = False,
) -> Tuple[str, str, str, str]:
    """Emit a hardware-RSB-predicted indirect call into a callee's Entry-1 prologue
    or quick-primitive stub, preserving the 6 pinned VM registers."""
    res = tg.next("res")
    osp = tg.next("osp")
    ofp = tg.next("ofp")
    otos = tg.next("otos")
    om = tg.next("om")
    if target == "x86_64" and not indirect_reg:
        b_lines.append(
            f'  {res} = call {{ ptr, ptr, i64, i64, ptr }} asm sideeffect "callq *$5", '
            f'"{X64_RSB_CALL_CONSTRAINTS}"'
            f"(ptr elementtype(ptr) {p_ent}, ptr %vm, ptr {cip}, ptr {cur_sp}, ptr %fp, i64 {rcvr}, i64 {cm})"
        )
        rty = "{ ptr, ptr, i64, i64, ptr }"
    elif target == "x86_64":
        ent = tg.next("ent")
        b_lines.append(f"  {ent} = load ptr, ptr {p_ent}, align 8")
        b_lines.append(
            f'  {res} = call {{ ptr, ptr, i64, i64, i64, ptr }} asm sideeffect "callq *$6", '
            f'"{X64_RSB_CALL_REG_CONSTRAINTS}"'
            f"(ptr {ent}, ptr %vm, ptr {cip}, ptr {cur_sp}, ptr %fp, i64 {rcvr}, i64 {cm})"
        )
        rty = "{ ptr, ptr, i64, i64, i64, ptr }"
    else:
        ent = tg.next("ent")
        b_lines.append(f"  {ent} = load ptr, ptr {p_ent}, align 8")
        b_lines.append(
            f'  {res} = call {{ ptr, ptr, i64, i64, ptr, ptr }} asm sideeffect '
            f'"str x30, [sp, #-16]!\\0A\\09blr $6\\0A\\09ldr x30, [sp], #16", '
            f'"{A64_RSB_CALL_CONSTRAINTS}"'
            f"(ptr {ent}, ptr %vm, ptr {cip}, ptr {cur_sp}, ptr %fp, i64 {rcvr}, i64 {cm})"
        )
        rty = "{ ptr, ptr, i64, i64, ptr, ptr }"
    b_lines.append(f"  {osp} = extractvalue {rty} {res}, 0")
    b_lines.append(f"  {ofp} = extractvalue {rty} {res}, 1")
    b_lines.append(f"  {otos} = extractvalue {rty} {res}, 2")
    b_lines.append(f"  {om} = extractvalue {rty} {res}, 3")
    return osp, ofp, otos, om


def emit_send_pic(
    b_lines: List[str],
    tg: TempGen,
    cc_str: str,
    target: str,
    cur_sp: str,
    cur_tos: str,
    has_tos: bool,
    nargs_arg: str,
    is_special: bool,
) -> None:
    """Emit a 2-way Polymorphic Inline Cache (PIC) send stencil (x86_64 & aarch64).
    Direct PC-relative 2-way PIC + hardware RSB call (`callq *pic+16(%rip)` on x86_64,
    `blr x16` with shrink-wrapped `str/ldr x30, [sp, #-16]!` on AArch64) into
    callee's specialized Entry-1 prologue (or 2-3 insn quick-prim stub for 0-arg!).
    Way 1 + Miss are split into the method's cold tail via @__vm_hole_cold."""
    fixed_nargs: Optional[int] = int(nargs_arg) if nargs_arg.isdigit() else None

    # For nargs == 0: pass rcvr in %tos and leave cur_sp ABOVE rcvr (no memory flush!)
    # For nargs >= 1: flush TOS to memory, load rcvr from cur_sp[nargs] into %tos!
    if fixed_nargs == 0:
        if has_tos:
            rcvr = cur_tos
        else:
            rcvr = tg.next("rcvr")
            sp_pop = tg.next("sppop")
            b_lines.append(f"  {rcvr} = load i64, ptr {cur_sp}, align 8")
            b_lines.append(f"  {sp_pop} = getelementptr inbounds i64, ptr {cur_sp}, i64 1")
            cur_sp = sp_pop
    else:
        if has_tos:
            sp_fl = tg.next("spfl")
            b_lines.append(f"  {sp_fl} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
            b_lines.append(f"  store i64 {cur_tos}, ptr {sp_fl}, align 8")
            cur_sp = sp_fl
        if fixed_nargs is not None:
            pr = tg.next("pr")
            rcvr = tg.next("rcvr")
            b_lines.append(f"  {pr} = getelementptr inbounds i64, ptr {cur_sp}, i64 {fixed_nargs}")
            b_lines.append(f"  {rcvr} = load i64, ptr {pr}, align 8")
        else:
            na64_ld = tg.next("na64")
            pr = tg.next("pr")
            rcvr = tg.next("rcvr")
            b_lines.append(f"  {na64_ld} = zext i32 {nargs_arg} to i64")
            b_lines.append(f"  {pr} = getelementptr inbounds i64, ptr {cur_sp}, i64 {na64_ld}")
            b_lines.append(f"  {rcvr} = load i64, ptr {pr}, align 8")

    # Compute Spur64 classTag (1/2/4 for immediates, header & 0x3FFFFF for pointers)
    tag = tg.next("tag")
    tag32 = tg.next("tag32")
    is_imm = tg.next("isimm")
    l_ptr = tg.label("pptr")
    l_probe = tg.label("pprobe")
    entry_blk = tg.label("pent")
    b_lines.append(f"  br label %{entry_blk}")
    b_lines.append(f"{entry_blk}:")
    b_lines.append(f"  {tag} = and i64 {rcvr}, 7")
    b_lines.append(f"  {tag32} = trunc i64 {tag} to i32")
    b_lines.append(f"  {is_imm} = icmp ne i64 {tag}, 0")
    b_lines.append(f"  br i1 {is_imm}, label %{l_probe}, label %{l_ptr}")
    b_lines.append(f"{l_ptr}:")
    rp = tg.next("rp")
    rh = tg.next("rh")
    rci = tg.next("rci")
    b_lines.append(f"  {rp} = inttoptr i64 {rcvr} to ptr")
    b_lines.append(f"  {rh} = load i32, ptr {rp}, align 4")
    b_lines.append(f"  {rci} = and i32 {rh}, 4194303")
    b_lines.append(f"  br label %{l_probe}")

    # Way 0 probe (direct PC-relative into adjacent RW PIC slab!)
    b_lines.append(f"{l_probe}:")
    rtag = tg.next("rtag")
    c0 = tg.next("c0")
    h0 = tg.next("h0")
    l_hit0 = tg.label("phit0")
    l_cold = tg.label("pcold")
    b_lines.append(f"  {rtag} = phi i32 [ {tag32}, %{entry_blk} ], [ {rci}, %{l_ptr} ]")
    b_lines.append(f"  {c0} = load i32, ptr @__vm_hole_pic0, align 4")
    b_lines.append(f"  {h0} = icmp eq i32 {c0}, {rtag}")
    b_lines.append(f"  br i1 {h0}, label %{l_hit0}, label %{l_cold}, !prof !0")

    # Way 0 hit: hardware RSB call -> falls straight through!
    b_lines.append(f"{l_hit0}:")
    cip0 = emit_cur_ip(b_lines, tg, target, "caller_ip_off")
    p_cm0 = tg.next("pcm0")
    cm0 = tg.next("cm0")
    p_ent0 = tg.next("pent0")
    ft0 = tg.next("ft0")
    b_lines.append(f"  {p_cm0} = getelementptr inbounds i8, ptr @__vm_hole_pic0, i64 8")
    b_lines.append(f"  {cm0} = load i64, ptr {p_cm0}, align 8")
    b_lines.append(f"  {p_ent0} = getelementptr inbounds i8, ptr @__vm_hole_pic0, i64 16")
    osp0, ofp0, otos0, om0 = emit_rsb_call(b_lines, tg, target, p_ent0, cip0, cur_sp, rcvr, cm0)
    b_lines.append(
        f"  {ft0} = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr poison, ptr {osp0}, ptr {ofp0}, i64 {otos0}, i64 {om0})"
    )
    b_lines.append(f"  ret i64 {ft0}")

    b_lines.append(f"{l_cold}:")
    r_c = tg.next("rcold")
    b_lines.append(
        f"  {r_c} = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr %ip, ptr {cur_sp}, ptr %fp, i64 {rcvr}, i64 %method)"
    )
    b_lines.append(f"  ret i64 {r_c}")


def emit_prologue_stencil(
    stencil_name: str,
    cc_str: str,
    target: str,
    fixed_na: Optional[int],
    fixed_nn: Optional[int],
) -> str:
    """Emit specialized Entry-1 callee fast prologue stencil.
    Called from send_pic via hardware `callq *pic+16(%rip)` with:
      %vm, %ip=caller_ip, %sp=sp_after_rcvr, %fp=caller_fp, %tos=rcvr, %method=callee_m
    Pushes the exact 6-word StackPage frame + compile-time-known nil temps, checks
    stackLimit, and falls straight through into Entry 0 (PC 0 of the method)!"""
    tg = TempGen(f"pro_{stencil_name}_")
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]
    nil_v = emit_load_vm_field(b_lines, tg, "i64", OFF_NIL)

    if fixed_na == 0:
        # Store receiver into caller's receiver slot (fp + 16) for Spur GC stack marking!
        sp_r = tg.next("spr")
        b_lines.append(f"  {sp_r} = getelementptr inbounds i64, ptr %sp, i64 -1")
        b_lines.append(f"  store i64 %tos, ptr {sp_r}, align 8")
        sp_base = sp_r
    else:
        sp_base = "%sp"

    sp1 = tg.next("sp1")
    f40 = tg.next("f40")
    f32 = tg.next("f32")
    f24 = tg.next("f24")
    f16 = tg.next("f16")
    f8 = tg.next("f8")
    b_lines.append(f"  {sp1} = getelementptr inbounds i8, ptr {sp_base}, i64 -48")
    b_lines.append(f"  {f40} = getelementptr inbounds i8, ptr {sp1}, i64 40")
    b_lines.append(f"  store ptr %ip, ptr {f40}, align 8")
    b_lines.append(f"  {f32} = getelementptr inbounds i8, ptr {sp1}, i64 32")
    b_lines.append(f"  store ptr %fp, ptr {f32}, align 8")
    b_lines.append(f"  {f24} = getelementptr inbounds i8, ptr {sp1}, i64 24")
    b_lines.append(f"  store i64 %method, ptr {f24}, align 8")
    b_lines.append(f"  {f16} = getelementptr inbounds i8, ptr {sp1}, i64 16")
    b_lines.append(f"  store i64 {nil_v}, ptr {f16}, align 8")
    b_lines.append(f"  {f8} = getelementptr inbounds i8, ptr {sp1}, i64 8")
    if fixed_na is not None:
        b_lines.append(f"  store i64 {1 | (fixed_na << 8)}, ptr {f8}, align 8")
    else:
        fl64 = emit_imm64_nonneg(b_lines, tg, target, "imm0")
        b_lines.append(f"  store i64 {fl64}, ptr {f8}, align 8")
    b_lines.append(f"  store i64 %tos, ptr {sp1}, align 8")

    if fixed_nn == 0:
        sp2 = sp1
    elif fixed_nn is not None:
        for k in range(1, fixed_nn + 1):
            pk = tg.next(f"n{k}")
            b_lines.append(f"  {pk} = getelementptr inbounds i64, ptr {sp1}, i64 -{k}")
            b_lines.append(f"  store i64 {nil_v}, ptr {pk}, align 8")
        sp2 = tg.next("sp2")
        b_lines.append(f"  {sp2} = getelementptr inbounds i64, ptr {sp1}, i64 -{fixed_nn}")
    else:
        nn = emit_imm32(b_lines, tg, target, "imm1")
        l_nloop = tg.label("nloop")
        l_anils = tg.label("anils")
        l_ent = tg.label("nent")
        b_lines.append(f"  br label %{l_ent}")
        b_lines.append(f"{l_ent}:")
        b_lines.append(f"  br label %{l_nloop}")
        b_lines.append(f"{l_nloop}:")
        ni = tg.next("ni")
        sp_l = tg.next("spl")
        sp_l1 = tg.next("spl1")
        ni_dec = tg.next("nidec")
        n_more = tg.next("nmore")
        b_lines.append(f"  {ni} = phi i32 [ {nn}, %{l_ent} ], [ {ni_dec}, %{l_nloop} ]")
        b_lines.append(f"  {sp_l} = phi ptr [ {sp1}, %{l_ent} ], [ {sp_l1}, %{l_nloop} ]")
        b_lines.append(f"  {sp_l1} = getelementptr inbounds i64, ptr {sp_l}, i64 -1")
        b_lines.append(f"  store i64 {nil_v}, ptr {sp_l1}, align 8")
        b_lines.append(f"  {ni_dec} = add i32 {ni}, -1")
        b_lines.append(f"  {n_more} = icmp ne i32 {ni_dec}, 0")
        b_lines.append(f"  br i1 {n_more}, label %{l_nloop}, label %{l_anils}, !llvm.loop !2")
        b_lines.append(f"{l_anils}:")
        sp2 = sp_l1

    lim_p = emit_load_vm_field(b_lines, tg, "ptr", OFF_STACK_LIM_P)
    lim = tg.next("lim")
    ovf = tg.next("ovf")
    l_ovf = tg.label("ovf")
    l_go = tg.label("go")
    b_lines.append(f"  {lim} = load volatile ptr, ptr {lim_p}, align 8")
    b_lines.append(f"  {ovf} = icmp ult ptr {sp2}, {lim}")
    b_lines.append(f"  br i1 {ovf}, label %{l_ovf}, label %{l_go}, !prof !1")

    b_lines.append(f"{l_ovf}:")
    r_ov = tg.next("rov")
    b_lines.append(
        f"  {r_ov} = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr poison, ptr {sp2}, ptr {f32}, i64 poison, i64 %method)"
    )
    b_lines.append(f"  ret i64 {r_ov}")

    b_lines.append(f"{l_go}:")
    r_go = tg.next("rgo")
    # Keep %tos (rcvr) live into fallthrough so Entry 1 can skip PC-0 `push_rcvr`!
    b_lines.append(
        f"  {r_go} = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr poison, ptr {sp2}, ptr {f32}, i64 %tos, i64 %method)"
    )
    b_lines.append(f"  ret i64 {r_go}")
    b_lines.append("}")
    return "\n".join(b_lines)


def emit_prologue_cold_stencil(cc_str: str, target: str) -> str:
    tg = TempGen("pro_cold_")
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_jit_prologue_cold(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]
    new_ip = emit_cur_ip(b_lines, tg, target, "cur_ip_off")
    emit_indirect_tail_thunk(
        b_lines, tg, cc_str, "@__vm_hole_thunk_overflow",
        new_ip, "%sp", "%fp", "0", "%method",
    )
    b_lines.append("}")
    return "\n".join(b_lines)


def emit_send_pic_cold_stencil(
    stencil_name: str,
    cc_str: str,
    target: str,
    fixed_nargs: Optional[int],
    is_special: bool,
) -> str:
    """Cold companion for send_pic_* (x86_64 & aarch64): probes Ways 1..3 (4-way PIC!)
    converging to ONE shared RSB call block (passes verify_a64_stencils 100%!),
    else calls thunk_pic_miss. Entered with %sp already popped (na=0) or flushed
    (na>=1) and %tos = rcvr!"""
    tg = TempGen(f"picc_{stencil_name}_")
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]

    rcvr = "%tos"
    cur_sp = "%sp"
    tag = tg.next("tag")
    tag32 = tg.next("tag32")
    is_imm = tg.next("isimm")
    l_ptr = tg.label("pptr")
    l_w1 = tg.label("pw1")
    l_w2 = tg.label("pw2")
    l_w3 = tg.label("pw3")
    l_hit = tg.label("phit")
    l_call = tg.label("pcall")
    l_chk_mega = tg.label("pchkm")
    l_mega = tg.label("pmega")
    l_miss = tg.label("pmiss")
    use_mega = (fixed_nargs in (0, 1, 2))
    b_lines.append(f"  {tag} = and i64 {rcvr}, 7")
    b_lines.append(f"  {tag32} = trunc i64 {tag} to i32")
    b_lines.append(f"  {is_imm} = icmp ne i64 {tag}, 0")
    b_lines.append(f"  br i1 {is_imm}, label %{l_w1}, label %{l_ptr}")
    b_lines.append(f"{l_ptr}:")
    rp = tg.next("rp")
    rh = tg.next("rh")
    rci = tg.next("rci")
    b_lines.append(f"  {rp} = inttoptr i64 {rcvr} to ptr")
    b_lines.append(f"  {rh} = load i32, ptr {rp}, align 4")
    b_lines.append(f"  {rci} = and i32 {rh}, 4194303")
    b_lines.append(f"  br label %{l_w1}")

    b_lines.append(f"{l_w1}:")
    rtag = tg.next("rtag")
    s1 = tg.next("s1")
    c1 = tg.next("c1")
    h1 = tg.next("h1")
    b_lines.append(f"  {rtag} = phi i32 [ {tag32}, %0 ], [ {rci}, %{l_ptr} ]")
    b_lines.append(f"  {s1} = getelementptr inbounds i8, ptr @__vm_hole_pic0, i64 32")
    b_lines.append(f"  {c1} = load i32, ptr {s1}, align 4")
    b_lines.append(f"  {h1} = icmp eq i32 {c1}, {rtag}")
    b_lines.append(f"  br i1 {h1}, label %{l_hit}, label %{l_w2}, !prof !0")

    b_lines.append(f"{l_w2}:")
    s2 = tg.next("s2")
    c2 = tg.next("c2")
    h2 = tg.next("h2")
    b_lines.append(f"  {s2} = getelementptr inbounds i8, ptr @__vm_hole_pic0, i64 64")
    b_lines.append(f"  {c2} = load i32, ptr {s2}, align 4")
    b_lines.append(f"  {h2} = icmp eq i32 {c2}, {rtag}")
    b_lines.append(f"  br i1 {h2}, label %{l_hit}, label %{l_w3}")

    b_lines.append(f"{l_w3}:")
    s3 = tg.next("s3")
    c3 = tg.next("c3")
    h3 = tg.next("h3")
    b_lines.append(f"  {s3} = getelementptr inbounds i8, ptr @__vm_hole_pic0, i64 96")
    b_lines.append(f"  {c3} = load i32, ptr {s3}, align 4")
    b_lines.append(f"  {h3} = icmp eq i32 {c3}, {rtag}")
    b_lines.append(f"  br i1 {h3}, label %{l_hit}, label %{l_chk_mega if use_mega else l_miss}")

    def emit_load_sel(pfx: str) -> str:
        if is_special:
            sels = emit_load_vm_field(b_lines, tg, "i64", OFF_SPL_SELS)
            sp_p = tg.next(f"{pfx}sp")
            sidx64 = emit_imm64_nonneg(b_lines, tg, target, "lit_off")
            s16 = tg.next(f"{pfx}s16")
            soff = tg.next(f"{pfx}so")
            sep = tg.next(f"{pfx}sep")
            sv = tg.next(f"{pfx}sel")
            b_lines.append(f"  {sp_p} = inttoptr i64 {sels} to ptr")
            b_lines.append(f"  {s16} = shl i64 {sidx64}, 4")
            b_lines.append(f"  {soff} = add i64 {s16}, 8")
            b_lines.append(f"  {sep} = getelementptr inbounds i8, ptr {sp_p}, i64 {soff}")
            b_lines.append(f"  {sv} = load i64, ptr {sep}, align 8")
            return sv
        mp_m = tg.next(f"{pfx}mp")
        loff64 = emit_imm64_nonneg(b_lines, tg, target, "lit_off")
        lp = tg.next(f"{pfx}lp")
        sv = tg.next(f"{pfx}sel")
        b_lines.append(f"  {mp_m} = inttoptr i64 %method to ptr")
        b_lines.append(f"  {lp} = getelementptr inbounds i8, ptr {mp_m}, i64 {loff64}")
        b_lines.append(f"  {sv} = load i64, ptr {lp}, align 8")
        return sv

    b_lines.append(f"{l_hit}:")
    slot_p = tg.next("slotp")
    p_cm1 = tg.next("pcm1")
    cm1 = tg.next("cm1")
    p_ent1 = tg.next("pent1")
    b_lines.append(f"  {slot_p} = phi ptr [ {s1}, %{l_w1} ], [ {s2}, %{l_w2} ], [ {s3}, %{l_w3} ]")
    b_lines.append(f"  {p_cm1} = getelementptr inbounds i8, ptr {slot_p}, i64 8")
    b_lines.append(f"  {cm1} = load i64, ptr {p_cm1}, align 8")
    b_lines.append(f"  {p_ent1} = getelementptr inbounds i8, ptr {slot_p}, i64 16")
    if use_mega:
        b_lines.append(f"  br label %{l_call}")

        b_lines.append(f"{l_chk_mega}:")
        is_full = tg.next("isfull")
        b_lines.append(f"  {is_full} = icmp ne i32 {c3}, 0")
        b_lines.append(f"  br i1 {is_full}, label %{l_mega}, label %{l_miss}, !prof !0")

        b_lines.append(f"{l_mega}:")
        sel_mg = emit_load_sel("mg")
        p_ms0 = tg.next("pms0")
        rt_mg64 = tg.next("rtmg")
        p_ms1 = tg.next("pms1")
        b_lines.append(f"  {p_ms0} = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR0}")
        b_lines.append(f"  {rt_mg64} = zext i32 {rtag} to i64")
        b_lines.append(f"  store i64 {rt_mg64}, ptr {p_ms0}, align 8")
        b_lines.append(f"  {p_ms1} = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR1}")
        b_lines.append(f"  store ptr @__vm_hole_pic0, ptr {p_ms1}, align 8")
        b_lines.append(f"  br label %{l_call}")

        b_lines.append(f"{l_call}:")
        cm_call = tg.next("cmc")
        pent_call = tg.next("pentc")
        b_lines.append(f"  {cm_call} = phi i64 [ {cm1}, %{l_hit} ], [ {sel_mg}, %{l_mega} ]")
        b_lines.append(
            f"  {pent_call} = phi ptr [ {p_ent1}, %{l_hit} ], [ @__vm_hole_thunk_mega_send_{fixed_nargs}, %{l_mega} ]"
        )
    else:
        cm_call = cm1
        pent_call = p_ent1

    cip1 = emit_cur_ip(b_lines, tg, target, "caller_ip_off")
    ft1 = tg.next("ft1")
    osp1, ofp1, otos1, om1 = emit_rsb_call(b_lines, tg, target, pent_call, cip1, cur_sp, rcvr, cm_call, indirect_reg=True)
    b_lines.append(
        f"  {ft1} = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr poison, ptr {osp1}, ptr {ofp1}, i64 {otos1}, i64 {om1})"
    )
    b_lines.append(f"  ret i64 {ft1}")

    b_lines.append(f"{l_miss}:")
    sp_miss = cur_sp
    if fixed_nargs == 0:
        sp_miss = tg.next("spm")
        b_lines.append(f"  {sp_miss} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
        b_lines.append(f"  store i64 {rcvr}, ptr {sp_miss}, align 8")
    caller_ip_m = emit_cur_ip(b_lines, tg, target, "caller_ip_off")
    sel = emit_load_sel("ms")
    p_s0 = tg.next("ps0")
    rtag64 = tg.next("rt64")
    p_s1 = tg.next("ps1")
    acp = emit_load_vm_field(b_lines, tg, "ptr", OFF_ARGC_P)
    b_lines.append(f"  {p_s0} = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR0}")
    b_lines.append(f"  {rtag64} = zext i32 {rtag} to i64")
    b_lines.append(f"  store i64 {rtag64}, ptr {p_s0}, align 8")
    b_lines.append(f"  {p_s1} = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR1}")
    b_lines.append(f"  store ptr @__vm_hole_pic0, ptr {p_s1}, align 8")
    if fixed_nargs is not None:
        b_lines.append(f"  store i64 {fixed_nargs}, ptr {acp}, align 8")
    else:
        na64 = emit_imm64_nonneg(b_lines, tg, target, "imm0")
        b_lines.append(f"  store i64 {na64}, ptr {acp}, align 8")
    emit_indirect_tail_thunk(
        b_lines, tg, cc_str, "@__vm_hole_thunk_pic_miss",
        caller_ip_m, sp_miss, "%fp", sel, "%method",
    )
    b_lines.append("}")
    return "\n".join(b_lines)


def emit_send_pic_0_smi_s1_stencil(cc_str: str, target: str) -> str:
    """Ultra-lean 0-arg PIC send when %tos is statically guaranteed SmallInt (classTag == 1).
    Zero tag-extraction, zero taken branch before the hardware RSB call!
    Falls back to send_pic_0_cold if Way 0 is empty or holds another class."""
    tg = TempGen("picsmi_")
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_send_pic_0_smi_s1(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]

    tos32 = tg.next("t32")
    smi_b = tg.next("smib")
    not_smi = tg.next("nsmi")
    c0 = tg.next("c0")
    c0_m1 = tg.next("c0m1")
    miss_m = tg.next("missm")
    h0 = tg.next("h0")
    l_hit0 = tg.label("hit0")
    l_cold = tg.label("cold")
    # Belt-and-braces SmallInt tag + PIC way-0 == 1 check combined into ONE branch:
    # ((tos & 1) ^ 1) | (pic0.class_tag - 1) == 0  <=>  (tos is SMI) && (pic0.class_tag == 1).
    # Uses CBNZ/B.NE (CONDBR19 ±1 MB, never ±32 KB TBZ) on AArch64 so Case 2 trims cleanly
    # and keeps `ldr x30` as the final instruction for ReturnMap!
    b_lines.append(f"  {tos32} = trunc i64 %tos to i32")
    b_lines.append(f"  {smi_b} = and i32 {tos32}, 1")
    b_lines.append(f"  {not_smi} = xor i32 {smi_b}, 1")
    b_lines.append(f"  {c0} = load i32, ptr @__vm_hole_pic0, align 4")
    b_lines.append(f"  {c0_m1} = sub i32 {c0}, 1")
    b_lines.append(f"  {miss_m} = or i32 {c0_m1}, {not_smi}")
    b_lines.append(f"  {h0} = icmp eq i32 {miss_m}, 0")
    b_lines.append(f"  br i1 {h0}, label %{l_hit0}, label %{l_cold}, !prof !0")

    b_lines.append(f"{l_hit0}:")
    cip0 = emit_cur_ip(b_lines, tg, target, "caller_ip_off")
    p_cm0 = tg.next("pcm0")
    cm0 = tg.next("cm0")
    p_ent0 = tg.next("pent0")
    ft0 = tg.next("ft0")
    b_lines.append(f"  {p_cm0} = getelementptr inbounds i8, ptr @__vm_hole_pic0, i64 8")
    b_lines.append(f"  {cm0} = load i64, ptr {p_cm0}, align 8")
    b_lines.append(f"  {p_ent0} = getelementptr inbounds i8, ptr @__vm_hole_pic0, i64 16")
    osp0, ofp0, otos0, om0 = emit_rsb_call(b_lines, tg, target, p_ent0, cip0, "%sp", "%tos", cm0)
    b_lines.append(
        f"  {ft0} = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr poison, ptr {osp0}, ptr {ofp0}, i64 {otos0}, i64 {om0})"
    )
    b_lines.append(f"  ret i64 {ft0}")

    b_lines.append(f"{l_cold}:")
    rc = tg.next("rcold")
    b_lines.append(
        f"  {rc} = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)"
    )
    b_lines.append(f"  ret i64 {rc}")
    b_lines.append("}")
    return "\n".join(b_lines)


def emit_send_super_pic_stencil(
    stencil_name: str, cc_str: str, target: str, fixed_nargs: int, in_tos: int
) -> str:
    """Direct monomorphic hardware-RSB super send stencil (0..2 args, CompiledMethods only).
    Checks pic0.class_tag != 0 and receiver is unforwarded (classIndex != 8), then executes
    hardware callq/blr directly to pic0.target_entry (45 B vs 289 B, zero RSB wipe!)."""
    tg = TempGen(f"sup_{stencil_name}_")
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]
    if fixed_nargs == 0:
        if in_tos == 1:
            rcvr = "%tos"
            cur_sp = "%sp"
        else:
            rcvr = tg.next("rcvr")
            cur_sp = tg.next("sp0")
            b_lines.append(f"  {rcvr} = load i64, ptr %sp, align 8")
            b_lines.append(f"  {cur_sp} = getelementptr inbounds i64, ptr %sp, i64 1")
    else:
        if in_tos == 1:
            cur_sp = tg.next("spf")
            b_lines.append(f"  {cur_sp} = getelementptr inbounds i64, ptr %sp, i64 -1")
            b_lines.append(f"  store i64 %tos, ptr {cur_sp}, align 8")
        else:
            cur_sp = "%sp"
        p_r = tg.next("pr")
        rcvr = tg.next("rcvr")
        b_lines.append(f"  {p_r} = getelementptr inbounds i64, ptr {cur_sp}, i64 {fixed_nargs}")
        b_lines.append(f"  {rcvr} = load i64, ptr {p_r}, align 8")

    p_ent0 = tg.next("pent0")
    ent0 = tg.next("ent0")
    has_e0 = tg.next("he0")
    l_chk_fwd = tg.label("chkfwd")
    l_ptr = tg.label("ptr")
    l_hit = tg.label("hit")
    l_cold = tg.label("cold")
    b_lines.append(f"  {p_ent0} = getelementptr inbounds i8, ptr @__vm_hole_pic0, i64 16")
    b_lines.append(f"  {ent0} = load ptr, ptr {p_ent0}, align 8")
    b_lines.append(f"  {has_e0} = icmp ne ptr {ent0}, null")
    b_lines.append(f"  br i1 {has_e0}, label %{l_chk_fwd}, label %{l_cold}, !prof !0")

    b_lines.append(f"{l_chk_fwd}:")
    rtag = tg.next("rt")
    is_ptr = tg.next("isptr")
    b_lines.append(f"  {rtag} = and i64 {rcvr}, 7")
    b_lines.append(f"  {is_ptr} = icmp eq i64 {rtag}, 0")
    b_lines.append(f"  br i1 {is_ptr}, label %{l_ptr}, label %{l_hit}, !prof !0")

    b_lines.append(f"{l_ptr}:")
    rp = tg.next("rp")
    rh = tg.next("rh")
    rci = tg.next("rci")
    is_fwd = tg.next("isfwd")
    b_lines.append(f"  {rp} = inttoptr i64 {rcvr} to ptr")
    b_lines.append(f"  {rh} = load i32, ptr {rp}, align 4")
    b_lines.append(f"  {rci} = and i32 {rh}, 4194303")
    b_lines.append(f"  {is_fwd} = icmp eq i32 {rci}, 8")
    b_lines.append(f"  br i1 {is_fwd}, label %{l_cold}, label %{l_hit}, !prof !1")

    b_lines.append(f"{l_hit}:")
    cip0 = emit_cur_ip(b_lines, tg, target, "caller_ip_off")
    p_cm0 = tg.next("pcm0")
    cm0 = tg.next("cm0")
    ft0 = tg.next("ft0")
    b_lines.append(f"  {p_cm0} = getelementptr inbounds i8, ptr @__vm_hole_pic0, i64 8")
    b_lines.append(f"  {cm0} = load i64, ptr {p_cm0}, align 8")
    osp0, ofp0, otos0, om0 = emit_rsb_call(b_lines, tg, target, p_ent0, cip0, cur_sp, rcvr, cm0)
    b_lines.append(
        f"  {ft0} = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr poison, ptr {osp0}, ptr {ofp0}, i64 {otos0}, i64 {om0})"
    )
    b_lines.append(f"  ret i64 {ft0}")

    b_lines.append(f"{l_cold}:")
    rc = tg.next("rcold")
    b_lines.append(
        f"  {rc} = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr poison, ptr {cur_sp}, ptr %fp, i64 {rcvr}, i64 %method)"
    )
    b_lines.append(f"  ret i64 {rc}")
    b_lines.append("}")
    return "\n".join(b_lines)


def emit_send_super_pic_cold_stencil(
    stencil_name: str, cc_str: str, target: str, fixed_nargs: int
) -> str:
    """Cold miss companion for send_super_pic_{0,1,2}: routes to llvmir_rt_jit_pic_miss
    with jitScratch0 = 0x80000000 (SUPER_MISS_TAG) so pic_miss resolves superclass tag
    and populates pic->ways[0] using select_prim_stub / jm->jit_entry!"""
    tg = TempGen(f"supc_{stencil_name}_")
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]
    sp_miss = "%sp"
    if fixed_nargs == 0:
        sp_miss = tg.next("spm")
        b_lines.append(f"  {sp_miss} = getelementptr inbounds i64, ptr %sp, i64 -1")
        b_lines.append(f"  store i64 %tos, ptr {sp_miss}, align 8")
    caller_ip_m = emit_cur_ip(b_lines, tg, target, "caller_ip_off")
    mp_m = tg.next("mp")
    loff64 = emit_imm64_nonneg(b_lines, tg, target, "lit_off")
    lp = tg.next("lp")
    sel = tg.next("sel")
    b_lines.append(f"  {mp_m} = inttoptr i64 %method to ptr")
    b_lines.append(f"  {lp} = getelementptr inbounds i8, ptr {mp_m}, i64 {loff64}")
    b_lines.append(f"  {sel} = load i64, ptr {lp}, align 8")
    p_s0 = tg.next("ps0")
    p_s1 = tg.next("ps1")
    acp = emit_load_vm_field(b_lines, tg, "ptr", OFF_ARGC_P)
    b_lines.append(f"  {p_s0} = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR0}")
    b_lines.append(f"  store i64 2147483648, ptr {p_s0}, align 8")
    b_lines.append(f"  {p_s1} = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR1}")
    b_lines.append(f"  store ptr @__vm_hole_pic0, ptr {p_s1}, align 8")
    b_lines.append(f"  store i64 {fixed_nargs}, ptr {acp}, align 8")
    emit_indirect_tail_thunk(
        b_lines, tg, cc_str, "@__vm_hole_thunk_pic_miss",
        caller_ip_m, sp_miss, "%fp", sel, "%method",
    )
    b_lines.append("}")
    return "\n".join(b_lines)


def emit_fast_addsub_s1_stencil(stencil_name: str, cc_str: str, is_sub: bool) -> str:
    """34-byte SmallInt-only hot stencil for send_add_s1 / send_sub_s1.
    Splits SmallFloat64 + overflow + mixed types to @__vm_hole_cold (= full send_add/sub_s1)!"""
    intrinsic = "@llvm.ssub.with.overflow.i64" if is_sub else "@llvm.sadd.with.overflow.i64"
    return f"""define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
  %r = load i64, ptr %sp, align 8
  %both = and i64 %r, %tos
  %is_smi = and i64 %both, 1
  %ok_smi = icmp ne i64 %is_smi, 0
  br i1 %ok_smi, label %smi, label %cold1, !prof !0
smi:
  %a0 = add i64 %tos, -1
  %ov_res = call {{ i64, i1 }} {intrinsic}(i64 %r, i64 %a0)
  %s = extractvalue {{ i64, i1 }} %ov_res, 0
  %ov = extractvalue {{ i64, i1 }} %ov_res, 1
  br i1 %ov, label %cold2, label %done, !prof !1
done:
  %nsp = getelementptr inbounds i64, ptr %sp, i64 1
  %rf = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 %s, i64 %method)
  ret i64 %rf
cold1:
  %rc1 = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %rc1
cold2:
  %rc2 = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %rc2
}}"""


def emit_fast_mul_s1_stencil(stencil_name: str, cc_str: str) -> str:
    """Ultra-lean SmallInt-only hot stencil for send_mul_s1 (splits SmallFloat/mixed/Point to HOLE_COLD!)."""
    return f"""define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
  %r = load i64, ptr %sp, align 8
  %both = and i64 %r, %tos
  %is_smi = and i64 %both, 1
  %ok_smi = icmp ne i64 %is_smi, 0
  br i1 %ok_smi, label %smi, label %cold1, !prof !0
smi:
  %rv = ashr i64 %r, 3
  %av = ashr i64 %tos, 3
  %ov_res = call {{ i64, i1 }} @llvm.smul.with.overflow.i64(i64 %rv, i64 %av)
  %p = extractvalue {{ i64, i1 }} %ov_res, 0
  %ov = extractvalue {{ i64, i1 }} %ov_res, 1
  %p_hi = ashr i64 %p, 60
  %p_hi1 = add i64 %p_hi, 1
  %out_smi = icmp ugt i64 %p_hi1, 1
  %bad = or i1 %ov, %out_smi
  br i1 %bad, label %cold2, label %done, !prof !1
done:
  %psh = shl i64 %p, 3
  %res = or i64 %psh, 1
  %nsp = getelementptr inbounds i64, ptr %sp, i64 1
  %rf = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 %res, i64 %method)
  ret i64 %rf
cold1:
  %rc1 = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %rc1
cold2:
  %rc2 = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %rc2
}}"""


def emit_arith_cold_s1_stencil(stencil_name: str, cc_str: str, target: str, op_kind: str) -> str:
    """Cold companion for send_{add,sub,mul}_fast_s1:
    1. Handles SmallFloat64 x SmallFloat64 AND mixed SmallInt/SmallFloat64 inline (zero C call!).
    2. Dispatches non-numeric pointer receivers (Point>>+, Point>>-, Point>>*, Fraction, etc.)
       directly via hardware-RSB @llvmir_jit_mega_send_1 (zero C call, zero RSB wipe!).
    3. SmallInt overflow / BoxedFloat64 / immediate non-numeric -> @__vm_hole_thunk_arith_mixed_s1."""
    fop_map = {"add": ("fadd", 0), "sub": ("fsub", 1), "mul": ("fmul", 8)}
    fop, sp_idx = fop_map[op_kind]
    tg = TempGen(f"ac_{op_kind}_")
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]
    b_lines.append(f"""  %r = load i64, ptr %sp, align 8
  %rt = and i64 %r, 7
  %at = and i64 %tos, 7
  %r_smi = icmp eq i64 %rt, 1
  %a_smi = icmp eq i64 %at, 1
  %both_smi = and i1 %r_smi, %a_smi
  br i1 %both_smi, label %fb, label %chk_fp, !prof !1
chk_fp:
  %r_sf = icmp eq i64 %rt, 4
  %a_sf = icmp eq i64 %at, 4
  %r_num = or i1 %r_smi, %r_sf
  %a_num = or i1 %a_smi, %a_sf
  %both_num = and i1 %r_num, %a_num
  br i1 %both_num, label %dec_r, label %chk_ptr, !prof !0
dec_r:
  br i1 %r_sf, label %dec_r_sf, label %dec_r_smi, !prof !0
dec_r_sf:
  %r_rot0 = lshr i64 %r, 3
  %r_nz = icmp ugt i64 %r_rot0, 1
  %r_adj = add i64 %r_rot0, 8070450532247928832
  %r_rot1 = select i1 %r_nz, i64 %r_adj, i64 %r_rot0
  %r_lo = lshr i64 %r_rot1, 1
  %r_hi = shl i64 %r_rot1, 63
  %r_bits = or i64 %r_lo, %r_hi
  %xd_sf = bitcast i64 %r_bits to double
  br label %dec_a
dec_r_smi:
  %r_iv = ashr i64 %r, 3
  %xd_smi = sitofp i64 %r_iv to double
  br label %dec_a
dec_a:
  %xd = phi double [ %xd_sf, %dec_r_sf ], [ %xd_smi, %dec_r_smi ]
  br i1 %a_sf, label %dec_a_sf, label %dec_a_smi, !prof !0
dec_a_sf:
  %a_rot0 = lshr i64 %tos, 3
  %a_nz = icmp ugt i64 %a_rot0, 1
  %a_adj = add i64 %a_rot0, 8070450532247928832
  %a_rot1 = select i1 %a_nz, i64 %a_adj, i64 %a_rot0
  %a_lo = lshr i64 %a_rot1, 1
  %a_hi = shl i64 %a_rot1, 63
  %a_bits = or i64 %a_lo, %a_hi
  %yd_sf = bitcast i64 %a_bits to double
  br label %do_fp
dec_a_smi:
  %a_iv = ashr i64 %tos, 3
  %yd_smi = sitofp i64 %a_iv to double
  br label %do_fp
do_fp:
  %yd = phi double [ %yd_sf, %dec_a_sf ], [ %yd_smi, %dec_a_smi ]
  %res_d = {fop} double %xd, %yd
  %dbits = bitcast double %res_d to i64
  %dlo = shl i64 %dbits, 1
  %dhi = lshr i64 %dbits, 63
  %drot = or i64 %dlo, %dhi
  %disz = icmp ule i64 %drot, 1
  br i1 %disz, label %enc_z, label %enc_nz, !prof !1
enc_z:
  %ez0 = shl i64 %drot, 3
  %ez = or i64 %ez0, 4
  br label %finish_sf
enc_nz:
  %drot2 = sub i64 %drot, 8070450532247928832
  %dchk = add i64 %drot2, -2
  %dfits = icmp ult i64 %dchk, 2305843009213693950
  br i1 %dfits, label %enc_f, label %fb, !prof !0
enc_f:
  %ef0 = shl i64 %drot2, 3
  %ef = or i64 %ef0, 4
  br label %finish_sf
finish_sf:
  %sf_oop = phi i64 [ %ez, %enc_z ], [ %ef, %enc_f ]
  %nsp = getelementptr inbounds i64, ptr %sp, i64 1
  %rft = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 %sf_oop, i64 %method)
  ret i64 %rft
chk_ptr:
  %r_ptr = icmp eq i64 %rt, 0
  br i1 %r_ptr, label %ld_hdr, label %fb, !prof !0
ld_hdr:
  %rp = inttoptr i64 %r to ptr
  %hdr = load i32, ptr %rp, align 4
  %ci = and i32 %hdr, 4194303
  %nf0 = icmp ne i32 %ci, 0
  %nf8 = icmp ne i32 %ci, 8
  %ok_m = and i1 %nf0, %nf8
  br i1 %ok_m, label %do_mega, label %fb, !prof !0
do_mega:
  %sp_c = getelementptr inbounds i64, ptr %sp, i64 -1
  store i64 %tos, ptr %sp_c, align 8
  %p_s0 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR0}
  %ci64 = zext i32 %ci to i64
  store i64 %ci64, ptr %p_s0, align 8
  %p_s1 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR1}
  store ptr null, ptr %p_s1, align 8
  %p_spl = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPL_SELS}
  %spls = load i64, ptr %p_spl, align 8
  %splp = inttoptr i64 %spls to ptr
  %p_sel = getelementptr inbounds i8, ptr %splp, i64 {8 + sp_idx * 16}
  %sel = load i64, ptr %p_sel, align 8""")
    cip = emit_cur_ip(b_lines, tg, target)
    osp, ofp, otos, om = emit_rsb_call(
        b_lines, tg, target, "@__vm_hole_thunk_mega_send_1", cip, "%sp_c", "%r", "%sel", indirect_reg=True
    )
    b_lines.append(
        f"  %rmg = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr poison, ptr {osp}, ptr {ofp}, i64 {otos}, i64 {om})"
    )
    b_lines.append("  ret i64 %rmg")
    b_lines.append("fb:")
    cip_fb = emit_cur_ip(b_lines, tg, target)
    emit_indirect_tail_thunk(b_lines, tg, cc_str, "@__vm_hole_thunk_arith_mixed_s1", cip_fb, "%sp", "%fp", "%tos", "%method")
    b_lines.append("}")
    return "\n".join(b_lines)


def emit_fast_at_s1_stencil(stencil_name: str, cc_str: str) -> str:
    """Ultra-lean Array-only hot stencil for send_at_s1 (keeps tinyBenchmarks Sieve loop tiny!).
    ByteString, ByteArray, and megamorphic RSB dispatch (Dictionary/OrderedCollection/etc.)
    live in send_at_cold_s1 with zero C calls!"""
    return f"""define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
  %r = load i64, ptr %sp, align 8
  %rtag = and i64 %r, 7
  %ixtag = and i64 %tos, 1
  %ixbad = xor i64 %ixtag, 1
  %tbad = or i64 %rtag, %ixbad
  %tok = icmp eq i64 %tbad, 0
  br i1 %tok, label %ld_hdr, label %cold, !prof !0
ld_hdr:
  %rp = inttoptr i64 %r to ptr
  %hdr = load i32, ptr %rp, align 4
  %ci = and i32 %hdr, 4194303
  %p_aci = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARR_AT_CI}
  %aci = load i32, ptr %p_aci, align 4
  %is_arr = icmp eq i32 %ci, %aci
  br i1 %is_arr, label %arr_ns, label %cold, !prof !0
arr_ns:
  %p_ns = getelementptr inbounds i8, ptr %rp, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %is_ovf = icmp eq i8 %ns8, -1
  br i1 %is_ovf, label %arr_ovf, label %arr_sm
arr_ovf:
  %p_ovf = getelementptr inbounds i8, ptr %rp, i64 -8
  %raw_ovf = load i64, ptr %p_ovf, align 8
  %ns_big = and i64 %raw_ovf, 72057594037927935
  br label %arr_b
arr_sm:
  %ns_sm = zext i8 %ns8 to i64
  br label %arr_b
arr_b:
  %ns = phi i64 [ %ns_big, %arr_ovf ], [ %ns_sm, %arr_sm ]
  %i_raw = ashr i64 %tos, 3
  %i = add i64 %i_raw, -1
  %inb = icmp ult i64 %i, %ns
  br i1 %inb, label %arr_ld, label %cold, !prof !0
arr_ld:
  %el_off = shl i64 %i, 3
  %el_off8 = add i64 %el_off, 8
  %ep = getelementptr inbounds i8, ptr %rp, i64 %el_off8
  %val = load i64, ptr %ep, align 8
  %nsp = getelementptr inbounds i64, ptr %sp, i64 1
  %rf = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 %val, i64 %method)
  ret i64 %rf
cold:
  %rc = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %rc
}}"""


def emit_at_cold_s1_stencil(cc_str: str, target: str) -> str:
    """Cold companion for send_at_fast_s1:
    1. ByteString & ByteArray inline (Reflectivity-safe ClassIndex, zero atCache misses!).
    2. All other non-forwarded classes (Dictionary, OrderedCollection, etc.): direct RSB
       call to @llvmir_jit_mega_send_1!
    3. Array/ByteString/ByteArray misses (unpromoted, Reflectivity override, bounds): generic fallback."""
    tg = TempGen("atc_")
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_send_at_cold_s1(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]
    b_lines.append(f"""  %r = load i64, ptr %sp, align 8
  %rtag = and i64 %r, 7
  %r_ptr = icmp eq i64 %rtag, 0
  br i1 %r_ptr, label %ld_hdr, label %fb, !prof !0
ld_hdr:
  %rp = inttoptr i64 %r to ptr
  %hdr = load i32, ptr %rp, align 4
  %ci = and i32 %hdr, 4194303
  %ixtag = and i64 %tos, 1
  %ix_smi = icmp ne i64 %ixtag, 0
  %p_sci = getelementptr inbounds i8, ptr %vm, i64 {OFF_BSTR_AT_CI}
  %sci = load i32, ptr %p_sci, align 4
  %is_str = icmp eq i32 %ci, %sci
  %p_bci = getelementptr inbounds i8, ptr %vm, i64 {OFF_BARR_AT_CI}
  %bci = load i32, ptr %p_bci, align 4
  %is_ba = icmp eq i32 %ci, %bci
  %is_any_b = or i1 %is_str, %is_ba
  %do_b = and i1 %is_any_b, %ix_smi
  br i1 %do_b, label %b_ns, label %chk_mega, !prof !0
b_ns:
  %p_bns = getelementptr inbounds i8, ptr %rp, i64 7
  %bns8 = load i8, ptr %p_bns, align 1
  %b_ovf = icmp eq i8 %bns8, -1
  br i1 %b_ovf, label %b_ovfb, label %b_smb, !prof !1
b_ovfb:
  %p_bovf = getelementptr inbounds i8, ptr %rp, i64 -8
  %raw_bovf = load i64, ptr %p_bovf, align 8
  %bns_big = and i64 %raw_bovf, 72057594037927935
  br label %b_chk
b_smb:
  %bns_sm = zext i8 %bns8 to i64
  br label %b_chk
b_chk:
  %bns = phi i64 [ %bns_big, %b_ovfb ], [ %bns_sm, %b_smb ]
  %bns8x = shl i64 %bns, 3
  %bfmt0 = lshr i32 %hdr, 24
  %brem = and i32 %bfmt0, 7
  %brem64 = zext i32 %brem to i64
  %blen = sub i64 %bns8x, %brem64
  %bi_raw = ashr i64 %tos, 3
  %bi = add i64 %bi_raw, -1
  %b_inb = icmp ult i64 %bi, %blen
  br i1 %b_inb, label %b_ld, label %fb, !prof !0
b_ld:
  %boff = add i64 %bi, 8
  %bep = getelementptr inbounds i8, ptr %rp, i64 %boff
  %b8 = load i8, ptr %bep, align 1
  %b64 = zext i8 %b8 to i64
  %bsh = shl i64 %b64, 3
  %btag = select i1 %is_str, i64 2, i64 1
  %bval = or i64 %bsh, %btag
  %nsp_b = getelementptr inbounds i64, ptr %sp, i64 1
  %rf_b = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %nsp_b, ptr %fp, i64 %bval, i64 %method)
  ret i64 %rf_b
chk_mega:
  %nf0 = icmp ne i32 %ci, 0
  %nf8 = icmp ne i32 %ci, 8
  %n50 = icmp ne i32 %ci, 50
  %n51 = icmp ne i32 %ci, 51
  %n52 = icmp ne i32 %ci, 52
  %ok1 = and i1 %nf0, %nf8
  %ok2 = and i1 %n50, %n51
  %ok3 = and i1 %ok1, %ok2
  %ok_m = and i1 %ok3, %n52
  br i1 %ok_m, label %do_mega, label %fb, !prof !0
do_mega:
  %sp_c = getelementptr inbounds i64, ptr %sp, i64 -1
  store i64 %tos, ptr %sp_c, align 8
  %p_s0 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR0}
  %ci64 = zext i32 %ci to i64
  store i64 %ci64, ptr %p_s0, align 8
  %p_s1 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR1}
  store ptr null, ptr %p_s1, align 8
  %p_spl = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPL_SELS}
  %spls = load i64, ptr %p_spl, align 8
  %splp = inttoptr i64 %spls to ptr
  %p_sel = getelementptr inbounds i8, ptr %splp, i64 {8 + 16 * 16}
  %sel = load i64, ptr %p_sel, align 8""")
    cip = emit_cur_ip(b_lines, tg, target)
    osp, ofp, otos, om = emit_rsb_call(
        b_lines, tg, target, "@__vm_hole_thunk_mega_send_1", cip, "%sp_c", "%r", "%sel", indirect_reg=True
    )
    b_lines.append(
        f"  %rmg = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr poison, ptr {osp}, ptr {ofp}, i64 {otos}, i64 {om})"
    )
    b_lines.append("  ret i64 %rmg")
    b_lines.append("fb:")
    cip_fb = emit_cur_ip(b_lines, tg, target)
    emit_indirect_tail_thunk(b_lines, tg, cc_str, "@__vm_hole_thunk_generic_s1", cip_fb, "%sp", "%fp", "%tos", "%method")
    b_lines.append("}")
    return "\n".join(b_lines)


def emit_fast_at_put_s1_stencil(stencil_name: str, cc_str: str, pop_result: bool = False) -> str:
    """Ultra-lean Array-only hot stencil for send_at_put_s1 (and fused at:put:; pop!).
    Combines mutable-bit + ClassIndex check in ONE mask+compare (`hdr & 0xBFFFFF == classIdx`).
    ByteString, ByteArray, and megamorphic RSB dispatch live in send_at_put[_pop]_cold_s1!"""
    ret_tos = "poison" if pop_result else "%tos"
    return f"""define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
  %ix = load i64, ptr %sp, align 8
  %p_r = getelementptr inbounds i64, ptr %sp, i64 1
  %r = load i64, ptr %p_r, align 8
  %rtag = and i64 %r, 7
  %ixtag = and i64 %ix, 1
  %ixbad = xor i64 %ixtag, 1
  %tbad = or i64 %rtag, %ixbad
  %tok = icmp eq i64 %tbad, 0
  br i1 %tok, label %ld_hdr, label %cold, !prof !0
ld_hdr:
  %rp = inttoptr i64 %r to ptr
  %hdr = load i32, ptr %rp, align 4
  %mci = and i32 %hdr, 12582911
  %p_aci = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARR_AP_CI}
  %aci = load i32, ptr %p_aci, align 4
  %is_arr = icmp eq i32 %mci, %aci
  br i1 %is_arr, label %arr_ns, label %cold, !prof !0
arr_ns:
  %p_ns = getelementptr inbounds i8, ptr %rp, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %is_ovf = icmp eq i8 %ns8, -1
  br i1 %is_ovf, label %arr_ovf, label %arr_sm
arr_ovf:
  %p_ovf = getelementptr inbounds i8, ptr %rp, i64 -8
  %raw_ovf = load i64, ptr %p_ovf, align 8
  %ns_big = and i64 %raw_ovf, 72057594037927935
  br label %arr_b
arr_sm:
  %ns_sm = zext i8 %ns8 to i64
  br label %arr_b
arr_b:
  %ns = phi i64 [ %ns_big, %arr_ovf ], [ %ns_sm, %arr_sm ]
  %i_raw = ashr i64 %ix, 3
  %i = add i64 %i_raw, -1
  %inb = icmp ult i64 %i, %ns
  br i1 %inb, label %chk_wb, label %cold, !prof !0
chk_wb:
  %vtag = and i64 %tos, 7
  %vptr = icmp eq i64 %vtag, 0
  br i1 %vptr, label %wb_ptr, label %do_st
wb_ptr:
  %p_sm = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPACE_MASK}
  %sm = load i64, ptr %p_sm, align 8
  %p_nm = getelementptr inbounds i8, ptr %vm, i64 {OFF_NEW_MASK}
  %nm = load i64, ptr %p_nm, align 8
  %p_ps = getelementptr inbounds i8, ptr %vm, i64 {OFF_PERM_START}
  %ps = load i64, ptr %p_ps, align 8
  %rm_ = and i64 %r, %sm
  %r_new = icmp eq i64 %rm_, %nm
  %is_perm = icmp uge i64 %r, %ps
  %not_perm = xor i1 %is_perm, true
  %r_young = and i1 %r_new, %not_perm
  br i1 %r_young, label %do_st, label %wb_old, !prof !0
wb_old:
  %vm_ = and i64 %tos, %sm
  %c_new = icmp eq i64 %vm_, %nm
  %hrem = and i32 %hdr, 536870912
  %c_unrem = icmp eq i32 %hrem, 0
  %old_wb = and i1 %c_new, %c_unrem
  %need_wb = or i1 %is_perm, %old_wb
  br i1 %need_wb, label %cold, label %do_st, !prof !1
do_st:
  %el_off = shl i64 %i, 3
  %el_off8 = add i64 %el_off, 8
  %ep = getelementptr inbounds i8, ptr %rp, i64 %el_off8
  store i64 %tos, ptr %ep, align 8
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
  %rf = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 {ret_tos}, i64 %method)
  ret i64 %rf
cold:
  %rc = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %rc
}}"""


def emit_at_put_cold_s1_stencil(stencil_name: str, cc_str: str, target: str, pop_result: bool = False) -> str:
    """Cold companion for send_at_put[_pop]_fast_s1:
    1. ByteString & ByteArray inline (Reflectivity-safe ClassIndex + mutable bit, zero atCache misses!).
    2. All other non-forwarded classes (Dictionary, IdentityDictionary, OrderedCollection, etc.):
       direct hardware-RSB call to @llvmir_jit_mega_send_2!
    3. Array/ByteString/ByteArray misses (unpromoted, Reflectivity, immutability, WB, bounds): generic."""
    tg = TempGen(f"apc_{stencil_name}_")
    ret_tos = "poison" if pop_result else "%tos"
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]
    b_lines.append(f"""  %ix = load i64, ptr %sp, align 8
  %p_r = getelementptr inbounds i64, ptr %sp, i64 1
  %r = load i64, ptr %p_r, align 8
  %rtag = and i64 %r, 7
  %r_ptr = icmp eq i64 %rtag, 0
  br i1 %r_ptr, label %ld_hdr, label %fb, !prof !0
ld_hdr:
  %rp = inttoptr i64 %r to ptr
  %hdr = load i32, ptr %rp, align 4
  %ci = and i32 %hdr, 4194303
  %mci = and i32 %hdr, 12582911
  %ixtag = and i64 %ix, 1
  %ix_smi = icmp ne i64 %ixtag, 0
  %p_sci = getelementptr inbounds i8, ptr %vm, i64 {OFF_BSTR_AP_CI}
  %sci = load i32, ptr %p_sci, align 4
  %is_str = icmp eq i32 %mci, %sci
  %p_bci = getelementptr inbounds i8, ptr %vm, i64 {OFF_BARR_AP_CI}
  %bci = load i32, ptr %p_bci, align 4
  %is_ba = icmp eq i32 %mci, %bci
  %is_any_b = or i1 %is_str, %is_ba
  %do_b = and i1 %is_any_b, %ix_smi
  br i1 %do_b, label %b_chk_val, label %chk_mega, !prof !0
b_chk_val:
  %want_t = select i1 %is_str, i64 2, i64 1
  %vt_b = and i64 %tos, 7
  %vt_ok = icmp eq i64 %vt_b, %want_t
  %bval = lshr i64 %tos, 3
  %bv_ok = icmp ult i64 %bval, 256
  %v_ok = and i1 %vt_ok, %bv_ok
  br i1 %v_ok, label %b_ns, label %fb, !prof !0
b_ns:
  %p_bns = getelementptr inbounds i8, ptr %rp, i64 7
  %bns8 = load i8, ptr %p_bns, align 1
  %b_ovf = icmp eq i8 %bns8, -1
  br i1 %b_ovf, label %b_ovfb, label %b_smb, !prof !1
b_ovfb:
  %p_bovf = getelementptr inbounds i8, ptr %rp, i64 -8
  %raw_bovf = load i64, ptr %p_bovf, align 8
  %bns_big = and i64 %raw_bovf, 72057594037927935
  br label %b_chk
b_smb:
  %bns_sm = zext i8 %bns8 to i64
  br label %b_chk
b_chk:
  %bns = phi i64 [ %bns_big, %b_ovfb ], [ %bns_sm, %b_smb ]
  %bns8x = shl i64 %bns, 3
  %bfmt0 = lshr i32 %hdr, 24
  %brem = and i32 %bfmt0, 7
  %brem64 = zext i32 %brem to i64
  %blen = sub i64 %bns8x, %brem64
  %bi_raw = ashr i64 %ix, 3
  %bi = add i64 %bi_raw, -1
  %b_inb = icmp ult i64 %bi, %blen
  br i1 %b_inb, label %b_st, label %fb, !prof !0
b_st:
  %boff = add i64 %bi, 8
  %bep = getelementptr inbounds i8, ptr %rp, i64 %boff
  %b8 = trunc i64 %bval to i8
  store i8 %b8, ptr %bep, align 1
  %nsp_b = getelementptr inbounds i64, ptr %sp, i64 2
  %rf_b = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %nsp_b, ptr %fp, i64 {ret_tos}, i64 %method)
  ret i64 %rf_b
chk_mega:
  %nf0 = icmp ne i32 %ci, 0
  %nf8 = icmp ne i32 %ci, 8
  %n50 = icmp ne i32 %ci, 50
  %n51 = icmp ne i32 %ci, 51
  %n52 = icmp ne i32 %ci, 52
  %ok1 = and i1 %nf0, %nf8
  %ok2 = and i1 %n50, %n51
  %ok3 = and i1 %ok1, %ok2
  %ok_m = and i1 %ok3, %n52
  br i1 %ok_m, label %do_mega, label %fb, !prof !0
do_mega:
  %sp_c = getelementptr inbounds i64, ptr %sp, i64 -1
  store i64 %tos, ptr %sp_c, align 8
  %p_s0 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR0}
  %ci64 = zext i32 %ci to i64
  store i64 %ci64, ptr %p_s0, align 8
  %p_s1 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR1}
  store ptr null, ptr %p_s1, align 8
  %p_spl = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPL_SELS}
  %spls = load i64, ptr %p_spl, align 8
  %splp = inttoptr i64 %spls to ptr
  %p_sel = getelementptr inbounds i8, ptr %splp, i64 {8 + 17 * 16}
  %sel = load i64, ptr %p_sel, align 8""")
    cip = emit_cur_ip(b_lines, tg, target)
    osp, ofp, otos, om = emit_rsb_call(
        b_lines, tg, target, "@__vm_hole_thunk_mega_send_2", cip, "%sp_c", "%r", "%sel", indirect_reg=True
    )
    ft_tos = "poison" if pop_result else otos
    b_lines.append(
        f"  %rmg = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr poison, ptr {osp}, ptr {ofp}, i64 {ft_tos}, i64 {om})"
    )
    b_lines.append("  ret i64 %rmg")
    b_lines.append("fb:")
    cip_fb = emit_cur_ip(b_lines, tg, target)
    emit_indirect_tail_thunk(b_lines, tg, cc_str, "@__vm_hole_thunk_generic_s1", cip_fb, "%sp", "%fp", "%tos", "%method")
    b_lines.append("}")
    return "\n".join(b_lines)


def emit_fast_size_stencil(stencil_name: str, cc_str: str, in_tos: int) -> str:
    """Ultra-lean Array-only hot stencil for send_size (op 114).
    ByteString, ByteArray, and megamorphic RSB dispatch (OrderedCollection/ByteSymbol/Dictionary/etc.)
    live in send_size_cold_s{0,1}!"""
    if in_tos == 1:
        ld_r = ""
        r_v = "%tos"
        nsp_expr = "%sp"
        cold_tos = "%tos"
    else:
        ld_r = "  %r = load i64, ptr %sp, align 8\n"
        r_v = "%r"
        nsp_expr = "%nsp"
        cold_tos = "poison"
    nsp_ir = "" if in_tos == 1 else "  %nsp = getelementptr inbounds i64, ptr %sp, i64 1\n"
    return f"""define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
{ld_r}  %rt = and i64 {r_v}, 7
  %is_p = icmp eq i64 %rt, 0
  br i1 %is_p, label %ld_h, label %cold, !prof !0
ld_h:
  %rp = inttoptr i64 {r_v} to ptr
  %hdr = load i32, ptr %rp, align 4
  %ci = and i32 %hdr, 4194303
  %is_arr = icmp eq i32 %ci, 51
  br i1 %is_arr, label %arr_ns, label %cold, !prof !0
arr_ns:
  %p_ns = getelementptr inbounds i8, ptr %rp, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %is_ovf = icmp eq i8 %ns8, -1
  br i1 %is_ovf, label %arr_ovf, label %arr_sm
arr_ovf:
  %p_ovf = getelementptr inbounds i8, ptr %rp, i64 -8
  %raw_ovf = load i64, ptr %p_ovf, align 8
  %ns_big = and i64 %raw_ovf, 72057594037927935
  br label %done
arr_sm:
  %ns_sm = zext i8 %ns8 to i64
  br label %done
done:
  %ns = phi i64 [ %ns_big, %arr_ovf ], [ %ns_sm, %arr_sm ]
  %sh = shl i64 %ns, 3
  %res = or i64 %sh, 1
{nsp_ir}  %rf = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr {nsp_expr}, ptr %fp, i64 %res, i64 %method)
  ret i64 %rf
cold:
  %rc = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 {cold_tos}, i64 %method)
  ret i64 %rc
}}"""


def emit_size_cold_stencil(stencil_name: str, cc_str: str, target: str, in_tos: int) -> str:
    """Cold companion for send_size_fast_s{0,1}:
    1. ByteString (52) & verified ByteArray (vm->byteArraySizeClassIdx) inline byte length!
    2. All other non-forwarded classes (OrderedCollection, ByteSymbol, Dictionary, CompiledMethod):
       direct hardware-RSB call to @llvmir_jit_mega_send_0!
    3. Unpromoted ByteArray or forwarded/immediate: generic fallback."""
    tg = TempGen(f"szc_{stencil_name}_")
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]
    if in_tos == 1:
        r_v = "%tos"
        sp_post = "%sp"
        fb_th = "@__vm_hole_thunk_generic_s1"
        fb_tos = "%tos"
    else:
        b_lines.append("  %r = load i64, ptr %sp, align 8")
        b_lines.append("  %sp_p = getelementptr inbounds i64, ptr %sp, i64 1")
        r_v = "%r"
        sp_post = "%sp_p"
        fb_th = "@__vm_hole_thunk_generic_s0"
        fb_tos = "0"

    b_lines.append(f"""  %rt = and i64 {r_v}, 7
  %is_p = icmp eq i64 %rt, 0
  br i1 %is_p, label %ld_h, label %fb, !prof !0
ld_h:
  %rp = inttoptr i64 {r_v} to ptr
  %hdr = load i32, ptr %rp, align 4
  %ci = and i32 %hdr, 4194303
  %fmt0 = lshr i32 %hdr, 24
  %fmt = and i32 %fmt0, 31
  %is_bs = icmp eq i32 %ci, 52
  %p_bci = getelementptr inbounds i8, ptr %vm, i64 {OFF_BARR_SZ_CI}
  %bci = load i32, ptr %p_bci, align 4
  %is_ba = icmp eq i32 %ci, %bci
  %is_bcls = or i1 %is_bs, %is_ba
  %is_bfmt = icmp uge i32 %fmt, 16
  %do_b = and i1 %is_bcls, %is_bfmt
  br i1 %do_b, label %b_ns, label %chk_mega, !prof !0
b_ns:
  %p_ns = getelementptr inbounds i8, ptr %rp, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %is_ovf = icmp eq i8 %ns8, -1
  br i1 %is_ovf, label %b_ovf, label %b_sm, !prof !1
b_ovf:
  %p_ovf = getelementptr inbounds i8, ptr %rp, i64 -8
  %raw_ovf = load i64, ptr %p_ovf, align 8
  %ns_big = and i64 %raw_ovf, 72057594037927935
  br label %b_done
b_sm:
  %ns_sm = zext i8 %ns8 to i64
  br label %b_done
b_done:
  %ns = phi i64 [ %ns_big, %b_ovf ], [ %ns_sm, %b_sm ]
  %ns8x = shl i64 %ns, 3
  %rem = and i32 %fmt, 7
  %rem64 = zext i32 %rem to i64
  %blen = sub i64 %ns8x, %rem64
  %bsh = shl i64 %blen, 3
  %bres = or i64 %bsh, 1
  %rf_b = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr {sp_post}, ptr %fp, i64 %bres, i64 %method)
  ret i64 %rf_b
chk_mega:
  %nf0 = icmp ne i32 %ci, 0
  %nf8 = icmp ne i32 %ci, 8
  %n50 = icmp ne i32 %ci, 50
  %n52 = icmp ne i32 %ci, 52
  %ok1 = and i1 %nf0, %nf8
  %ok2 = and i1 %n50, %n52
  %ok_m = and i1 %ok1, %ok2
  br i1 %ok_m, label %do_mega, label %fb, !prof !0
do_mega:
  %p_s0 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR0}
  %ci64 = zext i32 %ci to i64
  store i64 %ci64, ptr %p_s0, align 8
  %p_s1 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR1}
  store ptr null, ptr %p_s1, align 8
  %p_spl = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPL_SELS}
  %spls = load i64, ptr %p_spl, align 8
  %splp = inttoptr i64 %spls to ptr
  %p_sel = getelementptr inbounds i8, ptr %splp, i64 {8 + 18 * 16}
  %sel = load i64, ptr %p_sel, align 8""")
    cip = emit_cur_ip(b_lines, tg, target)
    osp, ofp, otos, om = emit_rsb_call(
        b_lines, tg, target, "@__vm_hole_thunk_mega_send_0", cip, sp_post, r_v, "%sel", indirect_reg=True
    )
    b_lines.append(
        f"  %rmg = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr poison, ptr {osp}, ptr {ofp}, i64 {otos}, i64 {om})"
    )
    b_lines.append("  ret i64 %rmg")
    b_lines.append("fb:")
    cip_fb = emit_cur_ip(b_lines, tg, target)
    emit_indirect_tail_thunk(b_lines, tg, cc_str, fb_th, cip_fb, "%sp", "%fp", fb_tos, "%method")
    b_lines.append("}")
    return "\n".join(b_lines)


def emit_fused_temp_float_cold_stencil(
    stencil_name: str, cc_str: str, target: str, kind: str
) -> str:
    """Cold companion for fused_{add,sub}_temp_s1, fused_{le,lt}_temp_jfalse_s1, and
    fused_add_temps_store_s0: handles SmallFloat64 inline before falling back to
    @__vm_hole_thunk_generic_s{0,1}! Eliminates 320K+ Mandelbrot cold exits!"""
    tg = TempGen(f"ftf_{stencil_name}_")
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]
    if target == "x86_64":
        off0 = tg.next("off0")
        b_lines.append(f"  {off0} = ptrtoint ptr @__vm_imm_imm0 to i64")
    else:
        o32 = tg.next("o32")
        off0 = tg.next("off0")
        b_lines.append(f"  {o32} = load i32, ptr @__vm_hole_imm0, align 4")
        b_lines.append(f"  {off0} = sext i32 {o32} to i64")

    if kind == "add_temps_store":
        if target == "x86_64":
            off1 = tg.next("off1")
            b_lines.append(f"  {off1} = ptrtoint ptr @__vm_imm_imm1 to i64")
        else:
            o32b = tg.next("o32b")
            off1 = tg.next("off1")
            b_lines.append(f"  {o32b} = load i32, ptr @__vm_hole_imm1, align 4")
            b_lines.append(f"  {off1} = sext i32 {o32b} to i64")
        p_r = tg.next("pr")
        r_v = tg.next("rv")
        p_a = tg.next("pa")
        a_v = tg.next("av")
        b_lines.append(f"  {p_r} = getelementptr inbounds i8, ptr %fp, i64 {off0}")
        b_lines.append(f"  {r_v} = load i64, ptr {p_r}, align 8")
        b_lines.append(f"  {p_a} = getelementptr inbounds i8, ptr %fp, i64 {off1}")
        b_lines.append(f"  {a_v} = load i64, ptr {p_a}, align 8")
        fb_th = "@__vm_hole_thunk_generic_s0"
        fb_tos = "0"
    else:
        r_v = "%tos"
        p_a = tg.next("pa")
        a_v = tg.next("av")
        b_lines.append(f"  {p_a} = getelementptr inbounds i8, ptr %fp, i64 {off0}")
        b_lines.append(f"  {a_v} = load i64, ptr {p_a}, align 8")
        fb_th = "@__vm_hole_thunk_generic_s1"
        fb_tos = "%tos"

    # Check both are SmallFloat64: (r & 7) == 4 && (a & 7) == 4
    not_sf_lbl = "chk_ptr" if kind in ("add", "sub") else "fb"
    b_lines.append(f"""  %rt = and i64 {r_v}, 7
  %at = and i64 {a_v}, 7
  %r_sf = icmp eq i64 %rt, 4
  %a_sf = icmp eq i64 %at, 4
  %both_sf = and i1 %r_sf, %a_sf
  br i1 %both_sf, label %decode, label %{not_sf_lbl}, !prof !0
decode:
  %r_rot0 = lshr i64 {r_v}, 3
  %r_nz = icmp ugt i64 %r_rot0, 1
  %r_adj = add i64 %r_rot0, 8070450532247928832
  %r_rot1 = select i1 %r_nz, i64 %r_adj, i64 %r_rot0
  %r_lo = lshr i64 %r_rot1, 1
  %r_hi = shl i64 %r_rot1, 63
  %r_bits = or i64 %r_lo, %r_hi
  %xd = bitcast i64 %r_bits to double
  %a_rot0 = lshr i64 {a_v}, 3
  %a_nz = icmp ugt i64 %a_rot0, 1
  %a_adj = add i64 %a_rot0, 8070450532247928832
  %a_rot1 = select i1 %a_nz, i64 %a_adj, i64 %a_rot0
  %a_lo = lshr i64 %a_rot1, 1
  %a_hi = shl i64 %a_rot1, 63
  %a_bits = or i64 %a_lo, %a_hi
  %yd = bitcast i64 %a_bits to double""")

    if kind in ("add", "sub", "add_temps_store"):
        fop = "fsub" if kind == "sub" else "fadd"
        b_lines.append(f"""  %res_d = {fop} double %xd, %yd
  %dbits = bitcast double %res_d to i64
  %dlo = shl i64 %dbits, 1
  %dhi = lshr i64 %dbits, 63
  %drot = or i64 %dlo, %dhi
  %disz = icmp ule i64 %drot, 1
  br i1 %disz, label %enc_z, label %enc_nz, !prof !1
enc_z:
  %ez0 = shl i64 %drot, 3
  %ez = or i64 %ez0, 4
  br label %finish_sf
enc_nz:
  %drot2 = sub i64 %drot, 8070450532247928832
  %dchk = add i64 %drot2, -2
  %dfits = icmp ult i64 %dchk, 2305843009213693950
  br i1 %dfits, label %enc_f, label %fb, !prof !0
enc_f:
  %ef0 = shl i64 %drot2, 3
  %ef = or i64 %ef0, 4
  br label %finish_sf
finish_sf:
  %sf_oop = phi i64 [ %ez, %enc_z ], [ %ef, %enc_f ]""")
        if kind == "add_temps_store":
            b_lines.append(f"  store i64 %sf_oop, ptr {p_r}, align 8")
            b_lines.append(
                f"  %rft = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 poison, i64 %method)"
            )
        else:
            b_lines.append(
                f"  %rft = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %sf_oop, i64 %method)"
            )
        b_lines.append("  ret i64 %rft")
        if kind in ("add", "sub"):
            sp_idx = 0 if kind == "add" else 1
            b_lines.append(f"""chk_ptr:
  %r_ptr = icmp eq i64 %rt, 0
  br i1 %r_ptr, label %ld_hdr, label %fb, !prof !0
ld_hdr:
  %rp = inttoptr i64 {r_v} to ptr
  %hdr = load i32, ptr %rp, align 4
  %ci = and i32 %hdr, 4194303
  %nf0 = icmp ne i32 %ci, 0
  %nf8 = icmp ne i32 %ci, 8
  %ok_m = and i1 %nf0, %nf8
  br i1 %ok_m, label %do_mega, label %fb, !prof !0
do_mega:
  %sp_r = getelementptr inbounds i64, ptr %sp, i64 -1
  store i64 {r_v}, ptr %sp_r, align 8
  %sp_c = getelementptr inbounds i64, ptr %sp, i64 -2
  store i64 {a_v}, ptr %sp_c, align 8
  %p_s0 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR0}
  %ci64 = zext i32 %ci to i64
  store i64 %ci64, ptr %p_s0, align 8
  %p_s1 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR1}
  store ptr null, ptr %p_s1, align 8
  %p_spl = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPL_SELS}
  %spls = load i64, ptr %p_spl, align 8
  %splp = inttoptr i64 %spls to ptr
  %p_sel = getelementptr inbounds i8, ptr %splp, i64 {8 + sp_idx * 16}
  %sel = load i64, ptr %p_sel, align 8""")
            cip_m = emit_cur_ip(b_lines, tg, target, "caller_ip_off")
            osp, ofp, otos, om = emit_rsb_call(
                b_lines, tg, target, "@__vm_hole_thunk_mega_send_1", cip_m, "%sp_c", r_v, "%sel", indirect_reg=True
            )
            b_lines.append(
                f"  %rmg = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr poison, ptr {osp}, ptr {ofp}, i64 {otos}, i64 {om})"
            )
            b_lines.append("  ret i64 %rmg")
    else:
        # le_jfalse -> jump if NOT (x <= y) = !(ole) = ugt; lt_jfalse -> jump if NOT (x < y) = !(olt) = uge
        fpred = "ugt" if kind == "le_jfalse" else "uge"
        b_lines.append(f"""  %take = fcmp {fpred} double %xd, %yd
  br i1 %take, label %do_jmp, label %do_fall
do_jmp:
  %rjt = musttail call {cc_str}i64 @__vm_hole_target(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 poison, i64 %method)
  ret i64 %rjt
do_fall:
  %rft = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 poison, i64 %method)
  ret i64 %rft""")

    b_lines.append("fb:")
    cip = emit_cur_ip(b_lines, tg, target)
    emit_indirect_tail_thunk(b_lines, tg, cc_str, fb_th, cip, "%sp", "%fp", fb_tos, "%method")
    b_lines.append("}")
    return "\n".join(b_lines)


def emit_fast_ord_cmp_stencil(stencil_name: str, cc_str: str, in_tos: int, icmp_pred: str) -> str:
    """Ultra-lean SmallInt-only hot stencil for fused <, >, <=, >= + jfalse/jtrue (~28 B).
    Routes SmallFloat64 / non-SMI operands to the full cold companion stencil!"""
    if in_tos == 1:
        load_args = "  %r = load i64, ptr %sp, align 8\n"
        a_v = "%tos"
        drop_n = 1
        cold_tos = "%tos"
    else:
        load_args = (
            "  %a = load i64, ptr %sp, align 8\n"
            "  %p_r = getelementptr inbounds i64, ptr %sp, i64 1\n"
            "  %r = load i64, ptr %p_r, align 8\n"
        )
        a_v = "%a"
        drop_n = 2
        cold_tos = "poison"

    return f"""define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
{load_args}  %both = and i64 %r, {a_v}
  %smi = and i64 %both, 1
  %ok = icmp ne i64 %smi, 0
  br i1 %ok, label %fast, label %cold, !prof !0
fast:
  %take = icmp {icmp_pred} i64 %r, {a_v}
  %nsp = getelementptr inbounds i64, ptr %sp, i64 {drop_n}
  br i1 %take, label %do_jmp, label %do_fall
do_jmp:
  %rjt = musttail call {cc_str}i64 @__vm_hole_target(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 poison, i64 %method)
  ret i64 %rjt
do_fall:
  %rft = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 poison, i64 %method)
  ret i64 %rft
cold:
  %rc = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 {cold_tos}, i64 %method)
  ret i64 %rc
}}"""


def emit_fused_push_ivar_send_pic_0_stencil(stencil_name: str, cc_str: str, target: str, in_tos: int) -> str:
    """Fused pushIvar(0..15) + 0-arg PIC send (`self ivar msg`): eliminates intermediate
    stack traffic and stencil boundary on OpalCompiler's hottest ivar->unary-send idiom!"""
    tg = TempGen(f"fisp_{stencil_name}_")
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]
    if in_tos == 1:
        cur_sp = tg.next("spf")
        b_lines.append(f"  {cur_sp} = getelementptr inbounds i64, ptr %sp, i64 -1")
        b_lines.append(f"  store i64 %tos, ptr {cur_sp}, align 8")
    else:
        cur_sp = "%sp"
    p_self = tg.next("pself")
    self_v = tg.next("self")
    self_p = tg.next("selfp")
    off64 = emit_imm64_nonneg(b_lines, tg, target, "imm0")
    p_iv = tg.next("piv")
    iv_v = tg.next("iv")
    b_lines.append(f"  {p_self} = getelementptr inbounds i8, ptr %fp, i64 -32")
    b_lines.append(f"  {self_v} = load i64, ptr {p_self}, align 8")
    b_lines.append(f"  {self_p} = inttoptr i64 {self_v} to ptr")
    b_lines.append(f"  {p_iv} = getelementptr inbounds i8, ptr {self_p}, i64 {off64}")
    b_lines.append(f"  {iv_v} = load i64, ptr {p_iv}, align 8")
    emit_send_pic(b_lines, tg, cc_str, target, cur_sp, iv_v, True, "0", is_special=False)
    b_lines.append("}")
    return "\n".join(b_lines)


def emit_fast_eq_stencil(stencil_name: str, cc_str: str, in_tos: int, mode: str, negate: bool = False) -> str:
    """Ultra-lean SmallInt-only hot stencil for send_eq/ne and fused eq/ne + jfalse/jtrue.
    Splits SmallFloat64 + Reflectivity-safe Character/Object/ByteSymbol/mega_send to @__vm_hole_cold!"""
    if in_tos == 1:
        load_args = "  %r = load i64, ptr %sp, align 8\n"
        a_v = "%tos"
        drop_n = 1
        cold_tos = "%tos"
    else:
        load_args = (
            "  %a = load i64, ptr %sp, align 8\n"
            "  %p_r = getelementptr inbounds i64, ptr %sp, i64 1\n"
            "  %r = load i64, ptr %p_r, align 8\n"
        )
        a_v = "%a"
        drop_n = 2
        cold_tos = "poison"

    if mode == "push":
        cmp_p = "ne" if negate else "eq"
        body = f"""  %eq = icmp {cmp_p} i64 %r, {a_v}
  %p_t = getelementptr inbounds i8, ptr %vm, i64 {OFF_TRUE}
  %tv = load i64, ptr %p_t, align 8
  %p_f = getelementptr inbounds i8, ptr %vm, i64 {OFF_FALSE}
  %fv = load i64, ptr %p_f, align 8
  %bv = select i1 %eq, i64 %tv, i64 %fv
  %nsp = getelementptr inbounds i64, ptr %sp, i64 {drop_n}
  %rf = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 %bv, i64 %method)
  ret i64 %rf"""
    else:
        if negate:
            pred = "eq" if mode == "jfalse" else "ne"
        else:
            pred = "ne" if mode == "jfalse" else "eq"
        body = f"""  %take = icmp {pred} i64 %r, {a_v}
  %nsp = getelementptr inbounds i64, ptr %sp, i64 {drop_n}
  br i1 %take, label %do_jmp, label %do_fall
do_jmp:
  %rjt = musttail call {cc_str}i64 @__vm_hole_target(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 poison, i64 %method)
  ret i64 %rjt
do_fall:
  %rft = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 poison, i64 %method)
  ret i64 %rft"""

    return f"""define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
{load_args}  %both = and i64 %r, {a_v}
  %smi = and i64 %both, 1
  %ok = icmp ne i64 %smi, 0
  br i1 %ok, label %fast, label %cold, !prof !0
fast:
{body}
cold:
  %rc = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 {cold_tos}, i64 %method)
  ret i64 %rc
}}"""


def emit_eq_cold_stencil(stencil_name: str, cc_str: str, target: str, in_tos: int, mode: str, negate: bool = False) -> str:
    """Cold companion for send_eq/ne and fused eq/ne + jfalse/jtrue:
    1. SmallFloat64 == / ~= SmallFloat64
    2. Character == / ~= Character (Reflectivity-safe vm->charEqIsIdent bit 0 / bit 1)
    3. For =: verified eqIdentClasses[rtag & 255] == rtag & ByteSymbol == ByteSymbol
    4. Direct hardware-RSB mega_send_1 (#= or #~=) for all other non-Float pointer classes
    5. Otherwise -> @__vm_hole_thunk_arith_mixed_s{in_tos}"""
    tg = TempGen(f"eqc_{stencil_name}_")
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]
    if in_tos == 1:
        b_lines.append("  %r = load i64, ptr %sp, align 8")
        a_v = "%tos"
        drop_n = 1
        th = "@__vm_hole_thunk_arith_mixed_s1"
        fb_tos = "%tos"
    else:
        b_lines.append("  %a = load i64, ptr %sp, align 8")
        b_lines.append("  %p_r = getelementptr inbounds i64, ptr %sp, i64 1")
        b_lines.append("  %r = load i64, ptr %p_r, align 8")
        a_v = "%a"
        drop_n = 2
        th = "@__vm_hole_thunk_arith_mixed_s0"
        fb_tos = "0"

    ch_mask = 2 if negate else 1
    sf_pred = "une" if negate else "oeq"
    id_pred = "ne" if negate else "eq"
    sel_off = (8 + 7 * 16) if negate else (8 + 6 * 16)

    b_lines.append(f"""  %rt = and i64 %r, 7
  %at = and i64 {a_v}, 7
  ; 1. Fast Character = / ~= Character (Reflectivity-safe vm->charEqIsIdent)
  %r_ch = icmp eq i64 %rt, 2
  %a_ch = icmp eq i64 %at, 2
  %both_ch = and i1 %r_ch, %a_ch
  br i1 %both_ch, label %chk_cheq, label %chk_sf
chk_cheq:
  %p_ce = getelementptr inbounds i8, ptr %vm, i64 {OFF_CHAR_EQ_ID}
  %ce = load i32, ptr %p_ce, align 4
  %ce_b = and i32 %ce, {ch_mask}
  %ce_ok = icmp ne i32 %ce_b, 0
  br i1 %ce_ok, label %ret_ident, label %fb, !prof !0
chk_sf:
  %r_sf = icmp eq i64 %rt, 4
  %a_sf = icmp eq i64 %at, 4
  %both_sf = and i1 %r_sf, %a_sf
  br i1 %both_sf, label %do_sf, label %chk_tbl
do_sf:
  %r_rot0 = lshr i64 %r, 3
  %r_nz = icmp ugt i64 %r_rot0, 1
  %r_adj = add i64 %r_rot0, 8070450532247928832
  %r_rot1 = select i1 %r_nz, i64 %r_adj, i64 %r_rot0
  %r_lo = lshr i64 %r_rot1, 1
  %r_hi = shl i64 %r_rot1, 63
  %r_bits = or i64 %r_lo, %r_hi
  %xd = bitcast i64 %r_bits to double
  %a_rot0 = lshr i64 {a_v}, 3
  %a_nz = icmp ugt i64 %a_rot0, 1
  %a_adj = add i64 %a_rot0, 8070450532247928832
  %a_rot1 = select i1 %a_nz, i64 %a_adj, i64 %a_rot0
  %a_lo = lshr i64 %a_rot1, 1
  %a_hi = shl i64 %a_rot1, 63
  %a_bits = or i64 %a_lo, %a_hi
  %yd = bitcast i64 %a_bits to double
  %sf_eq = fcmp {sf_pred} double %xd, %yd
  br label %finish_bool
chk_tbl:
  ; Extract rtag (1..7 for imm, header & 0x3FFFFF for ptr); reject forwarded r (rtag==0 || rtag==8)
  %r_imm = icmp ne i64 %rt, 0
  %rt32 = trunc i64 %rt to i32
  br i1 %r_imm, label %have_rtag, label %ld_rci
ld_rci:
  %rp = inttoptr i64 %r to ptr
  %rh = load i32, ptr %rp, align 4
  %rci = and i32 %rh, 4194303
  %rfwd_m = and i32 %rh, 4194295
  %r_fwd = icmp eq i32 %rfwd_m, 0
  br i1 %r_fwd, label %fb, label %have_rtag, !prof !1
have_rtag:
  %rtag = phi i32 [ %rt32, %chk_tbl ], [ %rci, %ld_rci ]""")
    if negate:
        b_lines.append("  br label %chk_mega")
    else:
        b_lines.append(f"""  ; Check Reflectivity-safe eqIdentClasses[rtag & 255] == rtag
  %p_et = getelementptr inbounds i8, ptr %vm, i64 {OFF_EQ_IDENT_TBL}
  %et = load ptr, ptr %p_et, align 8
  %eix32 = and i32 %rtag, 255
  %eix = zext i32 %eix32 to i64
  %ep = getelementptr inbounds i32, ptr %et, i64 %eix
  %ev = load i32, ptr %ep, align 4
  %e_hit = icmp eq i32 %ev, %rtag
  br i1 %e_hit, label %chk_afwd, label %chk_bsym
chk_afwd:
  %a_ptr = icmp eq i64 %at, 0
  br i1 %a_ptr, label %ld_afwd, label %ret_ident
ld_afwd:
  %ap = inttoptr i64 {a_v} to ptr
  %ah = load i32, ptr %ap, align 4
  %afm = and i32 %ah, 4194295
  %a_fwd = icmp eq i32 %afm, 0
  br i1 %a_fwd, label %fb, label %ret_ident, !prof !1
chk_bsym:
  %p_bs = getelementptr inbounds i8, ptr %vm, i64 {OFF_BSYM_EQ_CI}
  %bs_ci = load i32, ptr %p_bs, align 4
  %is_bs = icmp eq i32 %rtag, %bs_ci
  %a_is_p = icmp eq i64 %at, 0
  %bs_go = and i1 %is_bs, %a_is_p
  br i1 %bs_go, label %chk_a_bs, label %chk_mega
chk_a_bs:
  %ap2 = inttoptr i64 {a_v} to ptr
  %ah2 = load i32, ptr %ap2, align 4
  %aci2 = and i32 %ah2, 4194303
  %a_is_bs = icmp eq i32 %aci2, %bs_ci
  br i1 %a_is_bs, label %ret_ident, label %chk_mega""")
    b_lines.append("""chk_mega:
  %r_is_p = icmp eq i64 %rt, 0
  %not_bf = icmp ne i32 %rtag, 34
  %go_mega = and i1 %r_is_p, %not_bf
  br i1 %go_mega, label %do_mega, label %fb, !prof !0
do_mega:""")
    if in_tos == 1:
        b_lines.append("  %sp_c = getelementptr inbounds i64, ptr %sp, i64 -1")
        b_lines.append("  store i64 %tos, ptr %sp_c, align 8")
        sp_call = "%sp_c"
    else:
        sp_call = "%sp"
    b_lines.append(f"""  %p_ms0 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR0}
  %rt_m64 = zext i32 %rtag to i64
  store i64 %rt_m64, ptr %p_ms0, align 8
  %p_ms1 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR1}
  store ptr null, ptr %p_ms1, align 8
  %p_spl = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPL_SELS}
  %spls = load i64, ptr %p_spl, align 8
  %splp = inttoptr i64 %spls to ptr
  %p_sel = getelementptr inbounds i8, ptr %splp, i64 {sel_off}
  %sel = load i64, ptr %p_sel, align 8""")
    cip_m = emit_cur_ip(b_lines, tg, target)
    osp, ofp, otos, om = emit_rsb_call(
        b_lines, tg, target, "@__vm_hole_thunk_mega_send_1", cip_m, sp_call, "%r", "%sel", indirect_reg=False
    )
    if mode == "push":
        b_lines.append(
            f"  %rmg = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr poison, ptr {osp}, ptr {ofp}, i64 {otos}, i64 {om})"
        )
        b_lines.append("  ret i64 %rmg")
    else:
        want_jmp_off = OFF_FALSE if mode == "jfalse" else OFF_TRUE
        want_ft_off = OFF_TRUE if mode == "jfalse" else OFF_FALSE
        b_lines.append(f"""  %p_wj = getelementptr inbounds i8, ptr %vm, i64 {want_jmp_off}
  %wj = load i64, ptr %p_wj, align 8
  %is_wj = icmp eq i64 {otos}, %wj
  br i1 %is_wj, label %mg_jmp, label %mg_chk_ft
mg_jmp:
  %rmj = musttail call {cc_str}i64 @__vm_hole_target(ptr %vm, ptr poison, ptr {osp}, ptr {ofp}, i64 poison, i64 {om})
  ret i64 %rmj
mg_chk_ft:
  %p_wf = getelementptr inbounds i8, ptr %vm, i64 {want_ft_off}
  %wf = load i64, ptr %p_wf, align 8
  %is_wf = icmp eq i64 {otos}, %wf
  br i1 %is_wf, label %mg_ft, label %mg_mbb, !prof !0
mg_ft:
  %rmf = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr poison, ptr {osp}, ptr {ofp}, i64 poison, i64 {om})
  ret i64 %rmf
mg_mbb:""")
        om_p = tg.next("omp")
        if target == "x86_64":
            off_j = emit_imm64_nonneg(b_lines, tg, target, "cur_ip_off")
        else:
            p_oj = tg.next("poj")
            oj32 = tg.next("oj32")
            off_j = tg.next("offj")
            b_lines.append(f'  {p_oj} = call ptr asm sideeffect "", "=r,0"(ptr @__vm_hole_cur_ip_off)')
            b_lines.append(f"  {oj32} = load i32, ptr {p_oj}, align 4")
            b_lines.append(f"  {off_j} = zext i32 {oj32} to i64")
        off_j1 = tg.next("offj1")
        cip_j = tg.next("cipj")
        b_lines.append(f"  {om_p} = inttoptr i64 {om} to ptr")
        b_lines.append(f"  {off_j1} = add i64 {off_j}, 1")
        b_lines.append(f"  {cip_j} = getelementptr inbounds i8, ptr {om_p}, i64 {off_j1}")
        emit_indirect_tail_thunk(b_lines, tg, cc_str, "@__vm_hole_thunk_generic_s1", cip_j, osp, ofp, otos, om)

    b_lines.append(f"""ret_ident:
  %id_eq = icmp {id_pred} i64 %r, {a_v}
  br label %finish_bool
finish_bool:
  %eq_res = phi i1 [ %sf_eq, %do_sf ], [ %id_eq, %ret_ident ]
  %nsp = getelementptr inbounds i64, ptr %sp, i64 {drop_n}""")

    if mode == "push":
        b_lines.append(f"""  %p_t = getelementptr inbounds i8, ptr %vm, i64 {OFF_TRUE}
  %tv = load i64, ptr %p_t, align 8
  %p_f = getelementptr inbounds i8, ptr %vm, i64 {OFF_FALSE}
  %fv = load i64, ptr %p_f, align 8
  %bv = select i1 %eq_res, i64 %tv, i64 %fv
  %rft = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 %bv, i64 %method)
  ret i64 %rft""")
    elif mode == "jfalse":
        b_lines.append(f"""  br i1 %eq_res, label %do_fall, label %do_jmp
do_jmp:
  %rjt = musttail call {cc_str}i64 @__vm_hole_target(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 poison, i64 %method)
  ret i64 %rjt
do_fall:
  %rft = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 poison, i64 %method)
  ret i64 %rft""")
    else:
        b_lines.append(f"""  br i1 %eq_res, label %do_jmp, label %do_fall
do_jmp:
  %rjt = musttail call {cc_str}i64 @__vm_hole_target(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 poison, i64 %method)
  ret i64 %rjt
do_fall:
  %rft = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr %nsp, ptr %fp, i64 poison, i64 %method)
  ret i64 %rft""")

    b_lines.append("fb:")
    cip = emit_cur_ip(b_lines, tg, target)
    emit_indirect_tail_thunk(b_lines, tg, cc_str, th, cip, "%sp", "%fp", fb_tos, "%method")
    b_lines.append("}")
    return "\n".join(b_lines)


def emit_remote_temp_fp_stencils(cc_str: str, target: str) -> str:
    """Specialized FP-offset + slot-offset remote temp stencils (eliminating runtime numArgs
    branching and 10-byte movabsq immediates on every push/store/popStoreRemoteTemp!).
    imm0 = signed FP offset to TempVector slot, imm1 = byte offset (8 + ri * 8) inside TempVector."""
    parts: List[str] = []
    for in_tos in (0, 1):
        tg = TempGen(f"prtf_{in_tos}_")
        b = [f"define dso_local {cc_str}i64 @stencil_push_remote_temp_fp_s{in_tos}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"]
        fp_off = emit_imm64_signed(b, tg, target, "imm0")
        el_off = emit_imm64_nonneg(b, tg, target, "imm1")
        if in_tos == 1:
            b.append("  %sp1 = getelementptr inbounds i64, ptr %sp, i64 -1")
            b.append("  store i64 %tos, ptr %sp1, align 8")
            out_sp = "%sp1"
        else:
            out_sp = "%sp"
        b.append(f"  %tvp = getelementptr inbounds i8, ptr %fp, i64 {fp_off}")
        b.append("  %tv = load i64, ptr %tvp, align 8")
        b.append("  %tvo = inttoptr i64 %tv to ptr")
        b.append(f"  %ep = getelementptr inbounds i8, ptr %tvo, i64 {el_off}")
        b.append("  %val = load i64, ptr %ep, align 8")
        b.append(f"  %rf = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr {out_sp}, ptr %fp, i64 %val, i64 %method)")
        b.append("  ret i64 %rf")
        b.append("}")
        parts.append("\n".join(b))

    for pop_flag, base_name in ((False, "store_remote_temp_fp"), (True, "pop_store_remote_temp_fp")):
        for in_tos in (0, 1):
            tg = TempGen(f"srtf_{base_name}_{in_tos}_")
            b = [f"define dso_local {cc_str}i64 @stencil_{base_name}_s{in_tos}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"]
            fp_off = emit_imm64_signed(b, tg, target, "imm0")
            el_off = emit_imm64_nonneg(b, tg, target, "imm1")
            if in_tos == 1:
                val_v = "%tos"
                out_sp = "%sp"
                out_tos = "poison" if pop_flag else "%tos"
                th = "@__vm_hole_thunk_generic_s1"
                fb_tos = "%tos"
            else:
                b.append("  %val = load i64, ptr %sp, align 8")
                val_v = "%val"
                out_sp = "%sp_pop" if pop_flag else "%sp"
                out_tos = "poison"
                th = "@__vm_hole_thunk_generic_s0"
                fb_tos = "0"
            b.append(f"  %tvp = getelementptr inbounds i8, ptr %fp, i64 {fp_off}")
            b.append("  %tv = load i64, ptr %tvp, align 8")
            b.append("  %tvo = inttoptr i64 %tv to ptr")
            b.append(f"  %vt = and i64 {val_v}, 7")
            b.append("  %v_imm = icmp ne i64 %vt, 0")
            b.append("  br i1 %v_imm, label %do_st, label %chk_wb, !prof !0")
            b.append("chk_wb:")
            b.append(f"  %p_sm = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPACE_MASK}")
            b.append("  %sm = load i64, ptr %p_sm, align 8")
            b.append(f"  %p_om = getelementptr inbounds i8, ptr %vm, i64 {OFF_OLD_MASK}")
            b.append("  %om = load i64, ptr %p_om, align 8")
            b.append(f"  %p_ps = getelementptr inbounds i8, ptr %vm, i64 {OFF_PERM_START}")
            b.append("  %ps = load i64, ptr %p_ps, align 8")
            b.append("  %tm = and i64 %tv, %sm")
            b.append("  %is_old = icmp eq i64 %tm, %om")
            b.append("  %is_perm = icmp uge i64 %tv, %ps")
            b.append("  %slow_wb = or i1 %is_old, %is_perm")
            b.append("  br i1 %slow_wb, label %fb, label %do_st, !prof !1")
            b.append("do_st:")
            b.append(f"  %ep = getelementptr inbounds i8, ptr %tvo, i64 {el_off}")
            b.append(f"  store i64 {val_v}, ptr %ep, align 8")
            if in_tos == 0 and pop_flag:
                b.append("  %sp_pop = getelementptr inbounds i64, ptr %sp, i64 1")
            b.append(f"  %rf = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr {out_sp}, ptr %fp, i64 {out_tos}, i64 %method)")
            b.append("  ret i64 %rf")
            b.append("fb:")
            cip = emit_cur_ip(b, tg, target)
            emit_indirect_tail_thunk(b, tg, cc_str, th, cip, "%sp", "%fp", fb_tos, "%method")
            b.append("}")
            parts.append("\n".join(b))
    return "\n\n".join(parts)


def emit_return_nlr_stencil(stencil_name: str, cc_str: str, target: str, val_kind: str, in_tos: int) -> str:
    """Dedicated Non-Local Return stencil emitted ONLY for ops 88..92 inside CompiledBlocks!
    Always invokes @__vm_hole_thunk_return (which resets sp/x30 and handles NLR / BlockCannotReturn)."""
    tg = TempGen(f"nlr_{stencil_name}_")
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]
    sp_v = "%sp"
    if val_kind == "top":
        if in_tos == 1:
            rv = "%tos"
            sp_v = tg.next("spfl")
            b_lines.append(f"  {sp_v} = getelementptr inbounds i64, ptr %sp, i64 -1")
            b_lines.append(f"  store i64 %tos, ptr {sp_v}, align 8")
        else:
            rv = tg.next("rv")
            b_lines.append(f"  {rv} = load i64, ptr %sp, align 8")
    else:
        if in_tos == 1:
            sp_v = tg.next("spfl")
            b_lines.append(f"  {sp_v} = getelementptr inbounds i64, ptr %sp, i64 -1")
            b_lines.append(f"  store i64 %tos, ptr {sp_v}, align 8")
        if val_kind == "rcvr":
            p_r = tg.next("pr")
            rv = tg.next("rv")
            b_lines.append(f"  {p_r} = getelementptr inbounds i8, ptr %fp, i64 -32")
            b_lines.append(f"  {rv} = load i64, ptr {p_r}, align 8")
        elif val_kind == "true":
            rv = emit_load_vm_field(b_lines, tg, "i64", OFF_TRUE)
        elif val_kind == "false":
            rv = emit_load_vm_field(b_lines, tg, "i64", OFF_FALSE)
        else:
            rv = emit_load_vm_field(b_lines, tg, "i64", OFF_NIL)
    cip = emit_cur_ip(b_lines, tg, target)
    emit_indirect_tail_thunk(b_lines, tg, cc_str, "@__vm_hole_thunk_return", cip, sp_v, "%fp", rv, "%method")
    b_lines.append("}")
    return "\n".join(b_lines)


def emit_return_slow_stencil(
    stencil_name: str,
    cc_str: str,
    target: str,
    fixed_nargs: Optional[int],
    flush_tos: bool = False,
    is_block_ret: bool = False,
) -> str:
    """Cold companion for vm_return_method / vm_return_block (x86_64 & aarch64) when
    sp == vm->jitBaseRsp. Entered with %tos = ret_val; when flush_tos=True (return_top_s1
    or return_top_block_s1), pushes %tos onto %sp ONLY on the rare block/base slow path!"""
    tg = TempGen(f"rslow_{stencil_name}_")
    b_lines: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]

    need_fl = (not is_block_ret) or (fixed_nargs is None)
    fl = ""
    if need_fl:
        flp = tg.next("flp")
        fl = tg.next("fl")
        b_lines.append(f"  {flp} = getelementptr inbounds i8, ptr %fp, i64 -24")
        b_lines.append(f"  {fl} = load i32, ptr {flp}, align 4")
    cfp = tg.next("cfp")
    l_slow_base = tg.label("rsbase")
    l_fast = tg.label("rfast")
    b_lines.append(f"  {cfp} = load ptr, ptr %fp, align 8")
    if not is_block_ret:
        is_blk = tg.next("isblk")
        l_slow_blk = tg.label("rsblk")
        l_chk_base = tg.label("rcbase")
        b_lines.append(f"  {is_blk} = icmp uge i32 {fl}, 16777216")
        b_lines.append(f"  br i1 {is_blk}, label %{l_slow_blk}, label %{l_chk_base}, !prof !1")
        b_lines.append(f"{l_slow_blk}:")
        cip_b = emit_cur_ip(b_lines, tg, target)
        sp_b = "%sp"
        if flush_tos:
            sp_b = tg.next("spb")
            b_lines.append(f"  {sp_b} = getelementptr inbounds i64, ptr %sp, i64 -1")
            b_lines.append(f"  store i64 %tos, ptr {sp_b}, align 8")
        emit_indirect_tail_thunk(
            b_lines, tg, cc_str, "@__vm_hole_thunk_return",
            cip_b, sp_b, "%fp", "%tos", "%method",
        )
        b_lines.append(f"{l_chk_base}:")
    is_base = tg.next("isbase")
    b_lines.append(f"  {is_base} = icmp eq ptr {cfp}, null")
    b_lines.append(f"  br i1 {is_base}, label %{l_slow_base}, label %{l_fast}, !prof !1")
    b_lines.append(f"{l_slow_base}:")
    cip_c = emit_cur_ip(b_lines, tg, target)
    sp_c = "%sp"
    if flush_tos:
        sp_c = tg.next("spc")
        b_lines.append(f"  {sp_c} = getelementptr inbounds i64, ptr %sp, i64 -1")
        b_lines.append(f"  store i64 %tos, ptr {sp_c}, align 8")
    emit_indirect_tail_thunk(
        b_lines, tg, cc_str, "@__vm_hole_thunk_caller_return",
        cip_c, sp_c, "%fp", "%tos", "%method",
    )
    b_lines.append(f"{l_fast}:")
    if fixed_nargs is not None:
        new_sp = tg.next("nsp")
        b_lines.append(f"  {new_sp} = getelementptr inbounds i8, ptr %fp, i64 {fixed_nargs * 8 + 24}")
    else:
        sh = tg.next("sh")
        na = tg.next("na")
        na64 = tg.next("na64")
        na8 = tg.next("na8")
        sp_off = tg.next("spoff")
        new_sp = tg.next("nsp")
        b_lines.append(f"  {sh} = lshr i32 {fl}, 8")
        b_lines.append(f"  {na} = and i32 {sh}, 255")
        b_lines.append(f"  {na64} = zext i32 {na} to i64")
        b_lines.append(f"  {na8} = shl i64 {na64}, 3")
        b_lines.append(f"  {sp_off} = add i64 {na8}, 24")
        b_lines.append(f"  {new_sp} = getelementptr inbounds i8, ptr %fp, i64 {sp_off}")

    cipp = tg.next("cipp")
    cip = tg.next("cip")
    cmp_ = tg.next("cmp")
    new_m = tg.next("nm")
    rm = emit_load_vm_field(b_lines, tg, "ptr", OFF_RETMAP)
    cip_i = tg.next("cipi")
    cip_hi = tg.next("ciphi")
    rh_ = tg.next("rh")
    rm_ix = tg.next("rmix")
    rm_bo = tg.next("rmbo")
    rm_e = tg.next("rme")
    rm_ip = tg.next("rmip")
    rm_hit = tg.next("rmhit")
    l_rmhit = tg.label("rmhit")
    l_rmmiss = tg.label("rmmiss")
    b_lines.append(f"  {cipp} = getelementptr inbounds i8, ptr %fp, i64 8")
    b_lines.append(f"  {cip} = load ptr, ptr {cipp}, align 8")
    b_lines.append(f"  {cmp_} = getelementptr inbounds i8, ptr {cfp}, i64 -8")
    b_lines.append(f"  {new_m} = load i64, ptr {cmp_}, align 8")
    b_lines.append(f"  {cip_i} = ptrtoint ptr {cip} to i64")
    b_lines.append(f"  {cip_hi} = lshr i64 {cip_i}, 17")
    b_lines.append(f"  {rh_} = xor i64 {cip_i}, {cip_hi}")
    b_lines.append(f"  {rm_ix} = and i64 {rh_}, 131071")
    b_lines.append(f"  {rm_bo} = shl i64 {rm_ix}, 4")
    b_lines.append(f"  {rm_e} = getelementptr inbounds i8, ptr {rm}, i64 {rm_bo}")
    b_lines.append(f"  {rm_ip} = load ptr, ptr {rm_e}, align 8")
    b_lines.append(f"  {rm_hit} = icmp eq ptr {rm_ip}, {cip}")
    b_lines.append(f"  br i1 {rm_hit}, label %{l_rmhit}, label %{l_rmmiss}, !prof !0")

    b_lines.append(f"{l_rmhit}:")
    res_p = tg.next("resp")
    res_pc = tg.next("respc")
    hit_ip = tg.next("hip")
    r_ret = tg.next("rret")
    b_lines.append(f"  {res_p} = getelementptr inbounds i8, ptr {rm_e}, i64 8")
    b_lines.append(f"  {res_pc} = load ptr, ptr {res_p}, align 8")
    b_lines.append(f"  {hit_ip} = getelementptr inbounds i8, ptr {cip}, i64 1")
    b_lines.append(
        f"  {r_ret} = musttail call {cc_str}i64 {res_pc}(ptr %vm, ptr {hit_ip}, ptr {new_sp}, ptr {cfp}, i64 %tos, i64 {new_m})"
    )
    b_lines.append(f"  ret i64 {r_ret}")

    b_lines.append(f"{l_rmmiss}:")
    new_ip = tg.next("nip")
    b_lines.append(f"  {new_ip} = getelementptr inbounds i8, ptr {cip}, i64 1")
    emit_indirect_tail_thunk(
        b_lines, tg, cc_str, "@__vm_hole_thunk_return_miss",
        new_ip, new_sp, cfp, "%tos", new_m,
    )
    b_lines.append("}")
    return "\n".join(b_lines)


# =========================================================================
# CFG-Aware Lowering of One Canonical Function into a Copy-and-Patch Stencil
# =========================================================================
def lower_stencil(
    stencil_name: str,
    cf: CanonicalFunc,
    prof_map: Dict[str, str],
    in_tos: int,
    cc_str: str,
    target: str,
    *,
    fixed_slot: Optional[int] = None,
    fixed_fp_off: Optional[int] = None,
    fixed_nargs: Optional[int] = None,
    flush_on_branch: bool = False,
    split_cold_generic: bool = False,
) -> str:
    prefix = f"st_{stencil_name}_"
    tg = TempGen(prefix)

    block_map: Dict[str, BasicBlock] = {b.label: b for b in cf.blocks}
    entry_lbl = cf.blocks[0].label

    # Pass A: Reachability + CFG predecessors + entry has_tos per block
    reachable: Set[str] = set()
    block_in_tos: Dict[str, bool] = {entry_lbl: (in_tos == 1)}
    preds_map: Dict[str, List[str]] = {b.label: [] for b in cf.blocks}

    worklist = [entry_lbl]
    while worklist:
        lbl = worklist.pop(0)
        if lbl in reachable:
            continue
        reachable.add(lbl)
        b = block_map[lbl]
        _, succs = get_block_successors(b.lines)
        out_tos = simulate_block_tos(b.lines, block_in_tos[lbl])
        for s in succs:
            if lbl not in preds_map[s]:
                preds_map[s].append(lbl)
            if s not in block_in_tos:
                block_in_tos[s] = out_tos
            else:
                assert block_in_tos[s] == out_tos, (
                    f"{stencil_name}: inconsistent TOS at block {s}: {block_in_tos[s]} vs {out_tos}"
                )
            if s not in reachable:
                worklist.append(s)

    ordered_blocks = [b for b in cf.blocks if b.label in reachable]
    block_exit_state: Dict[str, Tuple[str, str, bool, str]] = {}
    block_sp_phi: Dict[str, str] = {}
    block_tos_phi: Dict[str, str] = {}
    emitted_blocks: List[Tuple[str, List[str]]] = []

    for b in ordered_blocks:
        lbl = b.label
        ir_lbl = f"{prefix}{lbl}"
        live_preds = [p for p in preds_map[lbl] if p in reachable]
        has_tos = block_in_tos[lbl]

        b_lines: List[str] = [f"{ir_lbl}:"]
        cur_exit_lbl = ir_lbl

        if lbl == entry_lbl:
            cur_sp = "%sp"
            cur_tos = "%tos" if has_tos else "0"
        elif len(live_preds) == 1 and live_preds[0] in block_exit_state:
            cur_sp, cur_tos, _, _ = block_exit_state[live_preds[0]]
        else:
            sp_phi = tg.next("spphi")
            block_sp_phi[lbl] = sp_phi
            b_lines.append(f"  __SP_PHI__{lbl}__")
            cur_sp = sp_phi
            if has_tos:
                tos_phi = tg.next("tosphi")
                block_tos_phi[lbl] = tos_phi
                b_lines.append(f"  __TOS_PHI__{lbl}__")
                cur_tos = tos_phi
            else:
                cur_tos = "0"

        def emit_flush():
            nonlocal cur_sp, cur_tos, has_tos
            if has_tos:
                sp_new = tg.next("sp")
                b_lines.append(f"  {sp_new} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
                b_lines.append(f"  store i64 {cur_tos}, ptr {sp_new}, align 8")
                cur_sp = sp_new
                has_tos = False
                cur_tos = "0"

        def emit_push(val: str):
            nonlocal cur_sp, cur_tos, has_tos
            if has_tos:
                sp_new = tg.next("sp")
                b_lines.append(f"  {sp_new} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
                b_lines.append(f"  store i64 {cur_tos}, ptr {sp_new}, align 8")
                cur_sp = sp_new
            cur_tos = val
            has_tos = True

        def emit_pop(dst: str):
            nonlocal cur_sp, cur_tos, has_tos
            if has_tos:
                b_lines.append(f"  {dst} = add i64 {cur_tos}, 0")
                has_tos = False
                cur_tos = "0"
            else:
                b_lines.append(f"  {dst} = load i64, ptr {cur_sp}, align 8")
                sp_new = tg.next("sp")
                b_lines.append(f"  {sp_new} = getelementptr inbounds i64, ptr {cur_sp}, i64 1")
                cur_sp = sp_new

        def emit_drop(count: int):
            nonlocal cur_sp, cur_tos, has_tos
            rem = count
            if has_tos and rem > 0:
                has_tos = False
                cur_tos = "0"
                rem -= 1
            if rem > 0:
                sp_new = tg.next("sp")
                b_lines.append(f"  {sp_new} = getelementptr inbounds i64, ptr {cur_sp}, i64 {rem}")
                cur_sp = sp_new

        def emit_dyn_temp_addr(idx_expr: str) -> str:
            # Used only by remote-temp bytecodes (op 251..253) where n is a dynamic u8 hole
            p_na = tg.next("pna")
            na8 = tg.next("na8")
            na32 = tg.next("na32")
            b_lines.append(f"  {p_na} = getelementptr inbounds i8, ptr %fp, i64 -23")
            b_lines.append(f"  {na8} = load i8, ptr {p_na}, align 1")
            b_lines.append(f"  {na32} = zext i8 {na8} to i32")
            is_arg = tg.next("isarg")
            na64 = tg.next("na64")
            idx64 = tg.next("i64")
            diff = tg.next("diff")
            diff8 = tg.next("diff8")
            off_arg = tg.next("offa")
            off_tmp = tg.next("offt")
            off_sel = tg.next("offs")
            addr = tg.next("taddr")
            b_lines.append(f"  {is_arg} = icmp ult i32 {idx_expr}, {na32}")
            b_lines.append(f"  {na64} = zext i32 {na32} to i64")
            b_lines.append(f"  {idx64} = zext i32 {idx_expr} to i64")
            b_lines.append(f"  {diff} = sub i64 {na64}, {idx64}")
            b_lines.append(f"  {diff8} = shl i64 {diff}, 3")
            b_lines.append(f"  {off_arg} = add i64 {diff8}, 8")
            b_lines.append(f"  {off_tmp} = add i64 {diff8}, -40")
            b_lines.append(f"  {off_sel} = select i1 {is_arg}, i64 {off_arg}, i64 {off_tmp}")
            b_lines.append(f"  {addr} = getelementptr inbounds i8, ptr %fp, i64 {off_sel}")
            return addr

        terminated = False
        for raw in b.lines:
            if terminated:
                break
            ln = clean_ir_line(raw, prefix, prof_map)
            m_ret = CALL_RET_RE.match(ln)
            m_void = CALL_VOID_RE.match(ln) if not m_ret else None

            if m_ret:
                dst, _rty, name, arg_str = m_ret.groups()
                args = parse_args(arg_str)

                if name == "vm_imm_slot":
                    if fixed_slot is not None:
                        b_lines.append(f"  {dst} = add i32 {fixed_slot}, 0")
                    else:
                        emit_imm32(b_lines, tg, target, "imm0", dst)
                elif name == "vm_imm_i32":
                    if fixed_fp_off is not None:
                        b_lines.append(f"  {dst} = add i64 {fixed_fp_off}, 0")
                    elif fixed_slot is not None:
                        b_lines.append(f"  {dst} = add i64 {fixed_slot}, 0")
                    elif target == "x86_64":
                        b_lines.append(f"  {dst} = ptrtoint ptr @__vm_imm_imm0 to i64")
                    else:
                        v32 = tg.next("i32v")
                        b_lines.append(f"  {v32} = load i32, ptr @__vm_hole_imm0, align 4")
                        b_lines.append(f"  {dst} = sext i32 {v32} to i64")
                elif name == "vm_imm_i32_1":
                    if target == "x86_64":
                        b_lines.append(f"  {dst} = ptrtoint ptr @__vm_imm_imm1 to i64")
                    else:
                        v32 = tg.next("i32v")
                        b_lines.append(f"  {v32} = load i32, ptr @__vm_hole_imm1, align 4")
                        b_lines.append(f"  {dst} = sext i32 {v32} to i64")
                elif name == "vm_imm_u8":
                    off_arg = int(args[0])
                    if off_arg == 1:
                        if fixed_slot is not None:
                            b_lines.append(f"  {dst} = add i32 {fixed_slot}, 0")
                        else:
                            emit_imm32(b_lines, tg, target, "imm0", dst)
                    elif off_arg == 2:
                        emit_imm32(b_lines, tg, target, "imm1", dst)
                    else:
                        raise ValueError(f"{stencil_name}: unexpected vm_imm_u8({off_arg})")
                elif name == "vm_stack_pop":
                    emit_pop(dst)
                elif name == "vm_stack_peek":
                    depth = int(args[0])
                    if has_tos and depth == 0:
                        b_lines.append(f"  {dst} = add i64 {cur_tos}, 0")
                    else:
                        mem_depth = depth - 1 if has_tos else depth
                        p = tg.next("pk")
                        b_lines.append(f"  {p} = getelementptr inbounds i64, ptr {cur_sp}, i64 {mem_depth}")
                        b_lines.append(f"  {dst} = load i64, ptr {p}, align 8")
                elif name == "vm_stack_peek_dyn":
                    assert not has_tos, f"{stencil_name}: vm_stack_peek_dyn requires flushed stack"
                    idx64 = tg.next("pkd")
                    p = tg.next("pkp")
                    b_lines.append(f"  {idx64} = zext i32 {args[0]} to i64")
                    b_lines.append(f"  {p} = getelementptr inbounds i64, ptr {cur_sp}, i64 {idx64}")
                    b_lines.append(f"  {dst} = load i64, ptr {p}, align 8")
                elif name == "vm_get_receiver":
                    p = tg.next("rp")
                    b_lines.append(f"  {p} = getelementptr inbounds i8, ptr %fp, i64 -32")
                    b_lines.append(f"  {dst} = load i64, ptr {p}, align 8")
                elif name == "vm_get_method":
                    b_lines.append(f"  {dst} = add i64 %method, 0")
                elif name == "vm_read_method_header":
                    mp = tg.next("mptr")
                    hp = tg.next("mhp")
                    b_lines.append(f"  {mp} = inttoptr i64 %method to ptr")
                    b_lines.append(f"  {hp} = getelementptr inbounds i8, ptr {mp}, i64 8")
                    b_lines.append(f"  {dst} = load i64, ptr {hp}, align 8")
                elif name == "vm_read_literal":
                    # Reads live from %method -> 100% Spur moving-GC & primitiveObjectAtPut safe!
                    mp = tg.next("mptr")
                    idx64 = tg.next("lidx")
                    off = tg.next("loff")
                    off16 = tg.next("loff16")
                    lp = tg.next("lp")
                    b_lines.append(f"  {mp} = inttoptr i64 %method to ptr")
                    b_lines.append(f"  {idx64} = zext i32 {args[0]} to i64")
                    b_lines.append(f"  {off} = shl i64 {idx64}, 3")
                    b_lines.append(f"  {off16} = add i64 {off}, 16")
                    b_lines.append(f"  {lp} = getelementptr inbounds i8, ptr {mp}, i64 {off16}")
                    b_lines.append(f"  {dst} = load i64, ptr {lp}, align 8")
                elif name == "vm_get_temp_fp_off":
                    p = tg.next("fpp")
                    b_lines.append(f"  {p} = getelementptr inbounds i8, ptr %fp, i64 {args[0]}")
                    b_lines.append(f"  {dst} = load i64, ptr {p}, align 8")
                elif name == "vm_get_temp_dyn":
                    addr = emit_dyn_temp_addr(args[0])
                    b_lines.append(f"  {dst} = load i64, ptr {addr}, align 8")
                elif name == "vm_frame_has_context":
                    p = tg.next("hcp")
                    bv = tg.next("hcb")
                    b_lines.append(f"  {p} = getelementptr inbounds i8, ptr %fp, i64 -22")
                    b_lines.append(f"  {bv} = load i8, ptr {p}, align 1")
                    b_lines.append(f"  {dst} = zext i8 {bv} to i32")
                elif name == "vm_frame_context":
                    p = tg.next("ctxp")
                    b_lines.append(f"  {p} = getelementptr inbounds i8, ptr %fp, i64 -16")
                    b_lines.append(f"  {dst} = load i64, ptr {p}, align 8")
                elif name == "vm_nil":
                    emit_load_vm_field(b_lines, tg, "i64", OFF_NIL, dst)
                elif name == "vm_true":
                    emit_load_vm_field(b_lines, tg, "i64", OFF_TRUE, dst)
                elif name == "vm_false":
                    emit_load_vm_field(b_lines, tg, "i64", OFF_FALSE, dst)
                elif name == "vm_hidden_roots":
                    emit_load_vm_field(b_lines, tg, "i64", OFF_HIDDEN_ROOTS, dst)
                elif name == "vm_special_selector":
                    sels = emit_load_vm_field(b_lines, tg, "i64", OFF_SPL_SELS)
                    sp_p = tg.next("splp")
                    i64 = tg.next("spli")
                    i16 = tg.next("spl16")
                    off = tg.next("sploff")
                    ep = tg.next("splep")
                    b_lines.append(f"  {sp_p} = inttoptr i64 {sels} to ptr")
                    b_lines.append(f"  {i64} = zext i32 {args[0]} to i64")
                    b_lines.append(f"  {i16} = shl i64 {i64}, 4")
                    b_lines.append(f"  {off} = add i64 {i16}, 8")
                    b_lines.append(f"  {ep} = getelementptr inbounds i8, ptr {sp_p}, i64 {off}")
                    b_lines.append(f"  {dst} = load i64, ptr {ep}, align 8")
                elif name == "vm_special_nargs":
                    sels = emit_load_vm_field(b_lines, tg, "i64", OFF_SPL_SELS)
                    sp_p = tg.next("splp")
                    i64 = tg.next("spli")
                    i16 = tg.next("spl16")
                    off = tg.next("sploff")
                    ep = tg.next("splep")
                    val = tg.next("splv")
                    sh = tg.next("splsh")
                    b_lines.append(f"  {sp_p} = inttoptr i64 {sels} to ptr")
                    b_lines.append(f"  {i64} = zext i32 {args[0]} to i64")
                    b_lines.append(f"  {i16} = shl i64 {i64}, 4")
                    b_lines.append(f"  {off} = add i64 {i16}, 16")
                    b_lines.append(f"  {ep} = getelementptr inbounds i8, ptr {sp_p}, i64 {off}")
                    b_lines.append(f"  {val} = load i64, ptr {ep}, align 8")
                    b_lines.append(f"  {sh} = lshr i64 {val}, 3")
                    b_lines.append(f"  {dst} = trunc i64 {sh} to i32")
                elif name == "vm_at_cache_entry":
                    rcvr_v, is_put_s = args[0], args[1]
                    ac_base = emit_load_vm_field(b_lines, tg, "ptr", OFF_AC)
                    rsh = tg.next("acsh")
                    ix = tg.next("acix")
                    boff = tg.next("acbo")
                    b_lines.append(f"  {rsh} = lshr i64 {rcvr_v}, 1")
                    b_lines.append(f"  {ix} = and i64 {rsh}, 252")
                    b_lines.append(f"  {boff} = shl i64 {ix}, 3")
                    if is_put_s == "1":
                        boff2 = tg.next("acbo2")
                        b_lines.append(f"  {boff2} = add i64 {boff}, 2048")
                        b_lines.append(f"  {dst} = getelementptr inbounds i8, ptr {ac_base}, i64 {boff2}")
                    else:
                        b_lines.append(f"  {dst} = getelementptr inbounds i8, ptr {ac_base}, i64 {boff}")
                elif name == "vm_needs_write_barrier":
                    rcvr_v, hdr_v, val_v = args[0], args[1], args[2]
                    vtag = tg.next("wbvt")
                    vptr = tg.next("wbvp")
                    l_ptr = tg.label("wbptr")
                    l_chk = tg.label("wbchk")
                    l_done = tg.label("wbdone")
                    prev_lbl = cur_exit_lbl
                    b_lines.append(f"  {vtag} = and i64 {val_v}, 7")
                    b_lines.append(f"  {vptr} = icmp eq i64 {vtag}, 0")
                    b_lines.append(f"  br i1 {vptr}, label %{l_ptr}, label %{l_done}, !prof !1")
                    b_lines.append(f"{l_ptr}:")
                    # Fast path: NewSpace receiver (below PermSpace) NEVER needs a write barrier!
                    smask = emit_load_vm_field(b_lines, tg, "i64", OFF_SPACE_MASK)
                    nmask = emit_load_vm_field(b_lines, tg, "i64", OFF_NEW_MASK)
                    perm_s = emit_load_vm_field(b_lines, tg, "i64", OFF_PERM_START)
                    rm = tg.next("wbrm")
                    r_is_new = tg.next("wbrn")
                    is_perm = tg.next("wbperm")
                    not_perm = tg.next("wbnp")
                    r_young = tg.next("wbry")
                    b_lines.append(f"  {rm} = and i64 {rcvr_v}, {smask}")
                    b_lines.append(f"  {r_is_new} = icmp eq i64 {rm}, {nmask}")
                    b_lines.append(f"  {is_perm} = icmp uge i64 {rcvr_v}, {perm_s}")
                    b_lines.append(f"  {not_perm} = xor i1 {is_perm}, true")
                    b_lines.append(f"  {r_young} = and i1 {r_is_new}, {not_perm}")
                    b_lines.append(f"  br i1 {r_young}, label %{l_done}, label %{l_chk}, !prof !0")
                    b_lines.append(f"{l_chk}:")
                    omask = emit_load_vm_field(b_lines, tg, "i64", OFF_OLD_MASK)
                    nstart = emit_load_vm_field(b_lines, tg, "i64", OFF_NEW_START)
                    vm_ = tg.next("wbvm")
                    c_new = tg.next("wbnew")
                    c_old = tg.next("wbold")
                    c_ns = tg.next("wbns")
                    hrem = tg.next("wbhr")
                    c_unrem = tg.next("wbur")
                    a1 = tg.next("wba1")
                    a2 = tg.next("wba2")
                    a3 = tg.next("wba3")
                    need = tg.next("wbneed")
                    need32 = tg.next("wbn32")
                    b_lines.append(f"  {vm_} = and i64 {val_v}, {smask}")
                    b_lines.append(f"  {c_new} = icmp eq i64 {vm_}, {nmask}")
                    b_lines.append(f"  {c_old} = icmp eq i64 {rm}, {omask}")
                    b_lines.append(f"  {c_ns} = icmp uge i64 {val_v}, {nstart}")
                    b_lines.append(f"  {hrem} = and i32 {hdr_v}, 536870912")
                    b_lines.append(f"  {c_unrem} = icmp eq i32 {hrem}, 0")
                    b_lines.append(f"  {a1} = and i1 {c_old}, {c_new}")
                    b_lines.append(f"  {a2} = and i1 {a1}, {c_ns}")
                    b_lines.append(f"  {a3} = and i1 {a2}, {c_unrem}")
                    b_lines.append(f"  {need} = or i1 {is_perm}, {a3}")
                    b_lines.append(f"  {need32} = zext i1 {need} to i32")
                    b_lines.append(f"  br label %{l_done}")
                    b_lines.append(f"{l_done}:")
                    b_lines.append(f"  {dst} = phi i32 [ 0, %{prev_lbl} ], [ 0, %{l_ptr} ], [ {need32}, %{l_chk} ]")
                    cur_exit_lbl = l_done
                elif name == "vm_point_header":
                    emit_load_vm_field(b_lines, tg, "i64", OFF_POINT_HDR, dst=dst)
                elif name == "vm_alloc_eden_try":
                    bytes_v, head_v = args[0], args[1]
                    fsp = emit_load_vm_field(b_lines, tg, "ptr", OFF_FREE_START_P)
                    stp = emit_load_vm_field(b_lines, tg, "ptr", OFF_SCAV_THR_P)
                    fs = tg.next("fs")
                    st = tg.next("st")
                    nfs = tg.next("nfs")
                    chk = tg.next("chk")
                    ok = tg.next("ok")
                    l_ok = tg.label("allocok")
                    l_done = tg.label("allocdone")
                    prev_lbl = cur_exit_lbl
                    b_lines.append(f"  {fs} = load i64, ptr {fsp}, align 8")
                    b_lines.append(f"  {st} = load i64, ptr {stp}, align 8")
                    b_lines.append(f"  {nfs} = add i64 {fs}, {bytes_v}")
                    if head_v != "0":
                        b_lines.append(f"  {chk} = add i64 {nfs}, {head_v}")
                    else:
                        chk = nfs
                    b_lines.append(f"  {ok} = icmp ule i64 {chk}, {st}")
                    b_lines.append(f"  br i1 {ok}, label %{l_ok}, label %{l_done}, !prof !0")
                    b_lines.append(f"{l_ok}:")
                    b_lines.append(f"  store i64 {nfs}, ptr {fsp}, align 8")
                    b_lines.append(f"  br label %{l_done}")
                    b_lines.append(f"{l_done}:")
                    b_lines.append(f"  {dst} = phi i64 [ {fs}, %{l_ok} ], [ 0, %{prev_lbl} ]")
                    cur_exit_lbl = l_done
                elif name == "vm_mem_ldq":
                    bp = tg.next("bp")
                    ep = tg.next("ep")
                    b_lines.append(f"  {bp} = inttoptr i64 {args[0]} to ptr")
                    b_lines.append(f"  {ep} = getelementptr inbounds i8, ptr {bp}, i64 {args[1]}")
                    b_lines.append(f"  {dst} = load i64, ptr {ep}, align 8")
                elif name == "vm_mem_ldw":
                    bp = tg.next("bp")
                    ep = tg.next("ep")
                    b_lines.append(f"  {bp} = inttoptr i64 {args[0]} to ptr")
                    b_lines.append(f"  {ep} = getelementptr inbounds i8, ptr {bp}, i64 {args[1]}")
                    b_lines.append(f"  {dst} = load i32, ptr {ep}, align 4")
                elif name == "vm_mem_ldbu":
                    bp = tg.next("bp")
                    ep = tg.next("ep")
                    bv = tg.next("bv")
                    b_lines.append(f"  {bp} = inttoptr i64 {args[0]} to ptr")
                    b_lines.append(f"  {ep} = getelementptr inbounds i8, ptr {bp}, i64 {args[1]}")
                    b_lines.append(f"  {bv} = load i8, ptr {ep}, align 1")
                    b_lines.append(f"  {dst} = zext i8 {bv} to i32")
                elif name in ("vm_try_fuse_push_one_add", "vm_peek_next_op"):
                    # Already statically fused in Pass 2 stitcher; fold to 0 so opt -O3 removes it!
                    b_lines.append(f"  {dst} = add i32 0, 0")
                elif name == "vm_has_tos":
                    b_lines.append(f"  {dst} = add i32 {1 if has_tos else 0}, 0")

                # ----- Terminating intrinsics -----
                elif name == "vm_dispatch_next":
                    emit_fallthrough(b_lines, tg, cc_str, cur_sp, cur_tos, has_tos)
                    terminated = True
                elif name == "vm_branch_rel":
                    if flush_on_branch:
                        emit_flush()
                    emit_jump_target(b_lines, tg, cc_str, cur_sp, cur_tos, has_tos)
                    terminated = True
                elif name == "vm_branch_back_rel":
                    if flush_on_branch:
                        emit_flush()
                    lim_p = emit_load_vm_field(b_lines, tg, "ptr", OFF_STACK_LIM_P)
                    lim = tg.next("lim")
                    hit_ev = tg.next("hev")
                    l_ev = tg.label("ev")
                    l_go = tg.label("go")
                    b_lines.append(f"  {lim} = load volatile ptr, ptr {lim_p}, align 8")
                    b_lines.append(f"  {hit_ev} = icmp ult ptr {cur_sp}, {lim}")
                    b_lines.append(f"  br i1 {hit_ev}, label %{l_ev}, label %{l_go}, !prof !1")
                    b_lines.append(f"{l_ev}:")
                    tgt_ip = emit_cur_ip(b_lines, tg, target, "target_ip_off")
                    if has_tos:
                        sp_fl = tg.next("spfl")
                        b_lines.append(f"  {sp_fl} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
                        b_lines.append(f"  store i64 {cur_tos}, ptr {sp_fl}, align 8")
                        emit_indirect_tail_thunk(
                            b_lines, tg, cc_str, "@__vm_hole_thunk_events",
                            tgt_ip, sp_fl, "%fp", "0", "%method",
                        )
                    else:
                        emit_indirect_tail_thunk(
                            b_lines, tg, cc_str, "@__vm_hole_thunk_events",
                            tgt_ip, cur_sp, "%fp", "0", "%method",
                        )
                    b_lines.append(f"{l_go}:")
                    emit_jump_target(b_lines, tg, cc_str, cur_sp, cur_tos, has_tos)
                    terminated = True
                elif name in ("vm_branch_if_true", "vm_branch_if_false"):
                    cond = args[0]
                    want_off = OFF_TRUE if name == "vm_branch_if_true" else OFF_FALSE
                    other_off = OFF_FALSE if name == "vm_branch_if_true" else OFF_TRUE
                    want_v = emit_load_vm_field(b_lines, tg, "i64", want_off)
                    other_v = emit_load_vm_field(b_lines, tg, "i64", other_off)
                    eq_want = tg.next("eqw")
                    l_take = tg.label("take")
                    l_chk2 = tg.label("chk2")
                    l_fall = tg.label("fall")
                    l_mbb = tg.label("mbb")
                    b_lines.append(f"  {eq_want} = icmp eq i64 {cond}, {want_v}")
                    b_lines.append(f"  br i1 {eq_want}, label %{l_take}, label %{l_chk2}")

                    b_lines.append(f"{l_take}:")
                    sp_after = cur_sp
                    if not has_tos:
                        sp_after = tg.next("spdrop")
                        b_lines.append(f"  {sp_after} = getelementptr inbounds i64, ptr {cur_sp}, i64 1")
                    emit_jump_target(b_lines, tg, cc_str, sp_after, "0", False)

                    b_lines.append(f"{l_chk2}:")
                    eq_other = tg.next("eqo")
                    b_lines.append(f"  {eq_other} = icmp eq i64 {cond}, {other_v}")
                    b_lines.append(f"  br i1 {eq_other}, label %{l_fall}, label %{l_mbb}, !prof !0")

                    b_lines.append(f"{l_fall}:")
                    sp_after2 = cur_sp
                    if not has_tos:
                        sp_after2 = tg.next("spdrop2")
                        b_lines.append(f"  {sp_after2} = getelementptr inbounds i64, ptr {cur_sp}, i64 1")
                    emit_fallthrough(b_lines, tg, cc_str, sp_after2, "0", False)

                    b_lines.append(f"{l_mbb}:")
                    cip = emit_cur_ip(b_lines, tg, target)
                    th = "@__vm_hole_thunk_generic_s1" if has_tos else "@__vm_hole_thunk_generic_s0"
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, th, cip, cur_sp, "%fp",
                        cur_tos if has_tos else "0", "%method",
                    )
                    terminated = True
                elif name == "vm_branch_cond_i1":
                    cond32 = args[0]
                    is_t = tg.next("bct")
                    l_t = tg.label("btake")
                    l_f = tg.label("bfall")
                    b_lines.append(f"  {is_t} = icmp ne i32 {cond32}, 0")
                    b_lines.append(f"  br i1 {is_t}, label %{l_t}, label %{l_f}")
                    b_lines.append(f"{l_t}:")
                    emit_jump_target(b_lines, tg, cc_str, cur_sp, "0", False)
                    b_lines.append(f"{l_f}:")
                    emit_fallthrough(b_lines, tg, cc_str, cur_sp, "0", False)
                    terminated = True
                elif name == "vm_cmp_branch_or_push":
                    # Unfused comparison in Pass 2: materialize true/false directly in %tos!
                    cond32 = args[0]
                    is_t = tg.next("cmpt")
                    tv = emit_load_vm_field(b_lines, tg, "i64", OFF_TRUE)
                    fv = emit_load_vm_field(b_lines, tg, "i64", OFF_FALSE)
                    bv = tg.next("cmpbv")
                    b_lines.append(f"  {is_t} = icmp ne i32 {cond32}, 0")
                    b_lines.append(f"  {bv} = select i1 {is_t}, i64 {tv}, i64 {fv}")
                    emit_push(bv)
                    emit_fallthrough(b_lines, tg, cc_str, cur_sp, cur_tos, has_tos)
                    terminated = True
                elif name == "vm_send_pic":
                    emit_send_pic(b_lines, tg, cc_str, target, cur_sp, cur_tos, has_tos, args[0], is_special=False)
                    terminated = True
                elif name == "vm_send_pic_special":
                    emit_send_pic(b_lines, tg, cc_str, target, cur_sp, cur_tos, has_tos, args[0], is_special=True)
                    terminated = True
                elif name == "vm_send_selector":
                    # Fallback send from at:/at:put:/size/send_special -> Pass 1 send helper
                    sel_v, nargs_s = args[0], args[1]
                    emit_flush()
                    caller_ip = emit_cur_ip(b_lines, tg, target, "caller_ip_off")
                    if nargs_s in ("0", "1", "2"):
                        emit_indirect_tail_thunk(
                            b_lines, tg, cc_str, f"@__vm_hole_send_{nargs_s}",
                            caller_ip, cur_sp, "%fp", sel_v, "%method",
                        )
                    else:
                        acp = emit_load_vm_field(b_lines, tg, "ptr", OFF_ARGC_P)
                        na64 = tg.next("na64")
                        b_lines.append(f"  {na64} = zext i32 {nargs_s} to i64")
                        b_lines.append(f"  store i64 {na64}, ptr {acp}, align 8")
                        emit_indirect_tail_thunk(
                            b_lines, tg, cc_str, "@__vm_hole_send_dyn",
                            caller_ip, cur_sp, "%fp", sel_v, "%method",
                        )
                    terminated = True
                elif name == "vm_send_super":
                    sel_v, sup_tag, nargs_s = args[0], args[1], args[2]
                    emit_flush()
                    caller_ip = emit_cur_ip(b_lines, tg, target, "caller_ip_off")
                    acp = emit_load_vm_field(b_lines, tg, "ptr", OFF_ARGC_P)
                    na64 = tg.next("na64")
                    b_lines.append(f"  {na64} = zext i32 {nargs_s} to i64")
                    b_lines.append(f"  store i64 {na64}, ptr {acp}, align 8")
                    stp = tg.next("stgp")
                    st64 = tg.next("stg64")
                    b_lines.append(f"  {stp} = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}")
                    b_lines.append(f"  {st64} = zext i32 {sup_tag} to i64")
                    b_lines.append(f"  store i64 {st64}, ptr {stp}, align 8")
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, "@__vm_hole_send_super",
                        caller_ip, cur_sp, "%fp", sel_v, "%method",
                    )
                    terminated = True
                elif name == "vm_send_closure_value":
                    nargs_s = args[0]
                    emit_flush()
                    caller_ip = emit_cur_ip(b_lines, tg, target, "caller_ip_off")
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, f"@__vm_hole_closure_{nargs_s}",
                        caller_ip, cur_sp, "%fp", "0", "%method",
                    )
                    terminated = True
                elif name in ("vm_return_method", "vm_return_block"):
                    ret_val = args[0]

                    # Hardware RSB fast return (x86_64 & aarch64) for BOTH method returns
                    # (88..92 in CompiledMethods) AND local block returns (93..94 in CompiledBlocks)!
                    # Note: CompiledBlock NLRs (88..92 inside a CompiledBlock) are compiled with
                    # dedicated `return_*_nlr_s*` stencils that always jump to thunk_return.
                    base_rsp = emit_load_vm_field(b_lines, tg, "i64", OFF_JIT_BASERSP)
                    cur_rsp = tg.next("crsp")
                    is_rsb = tg.next("isrsb")
                    l_rsb = tg.label("rrsb")
                    l_slow_chk = tg.label("rschk")
                    if target == "x86_64":
                        b_lines.append(f'  {cur_rsp} = call i64 asm "movq %rsp, $0", "=r"()')
                    else:
                        b_lines.append(f'  {cur_rsp} = call i64 asm "mov $0, sp", "=r"()')
                    b_lines.append(f"  {is_rsb} = icmp ne i64 {cur_rsp}, {base_rsp}")
                    b_lines.append(f"  br i1 {is_rsb}, label %{l_rsb}, label %{l_slow_chk}, !prof !0")

                    b_lines.append(f"{l_rsb}:")
                    cfp_r = tg.next("cfpr")
                    cfp_ok = tg.next("cfpok")
                    l_rsb_ok = tg.label("rrsb_ok")
                    b_lines.append(f"  {cfp_r} = load ptr, ptr %fp, align 8")
                    # Guard against base frames created in-place by C primitives that divorce
                    # caller frames while returning via RSB Mode 4/5: cfp == NULL always routes
                    # through emit_return_slow_stencil -> thunk_caller_return (which resets rsp/x30).
                    b_lines.append(f"  {cfp_ok} = icmp ne ptr {cfp_r}, null")
                    b_lines.append(f"  br i1 {cfp_ok}, label %{l_rsb_ok}, label %{l_slow_chk}, !prof !0")
                    b_lines.append(f"{l_rsb_ok}:")
                    if fixed_nargs is not None:
                        nsp_r = tg.next("nspr")
                        b_lines.append(f"  {nsp_r} = getelementptr inbounds i8, ptr %fp, i64 {fixed_nargs * 8 + 24}")
                    else:
                        flp_r = tg.next("flpr")
                        fl_r = tg.next("flr")
                        sh_r = tg.next("shr")
                        na_r = tg.next("nar")
                        na64_r = tg.next("na64r")
                        na8_r = tg.next("na8r")
                        spo_r = tg.next("spor")
                        nsp_r = tg.next("nspr")
                        b_lines.append(f"  {flp_r} = getelementptr inbounds i8, ptr %fp, i64 -24")
                        b_lines.append(f"  {fl_r} = load i32, ptr {flp_r}, align 4")
                        b_lines.append(f"  {sh_r} = lshr i32 {fl_r}, 8")
                        b_lines.append(f"  {na_r} = and i32 {sh_r}, 255")
                        b_lines.append(f"  {na64_r} = zext i32 {na_r} to i64")
                        b_lines.append(f"  {na8_r} = shl i64 {na64_r}, 3")
                        b_lines.append(f"  {spo_r} = add i64 {na8_r}, 24")
                        b_lines.append(f"  {nsp_r} = getelementptr inbounds i8, ptr %fp, i64 {spo_r}")
                    cmp_r = tg.next("cmpr")
                    nm_r = tg.next("nmr")
                    b_lines.append(f"  {cmp_r} = getelementptr inbounds i8, ptr {cfp_r}, i64 -8")
                    b_lines.append(f"  {nm_r} = load i64, ptr {cmp_r}, align 8")
                    if target == "x86_64":
                        b_lines.append(
                            f'  call void asm sideeffect "retq", "{{r13}},{{r12}},{{rbx}},{{r14}},{{rsi}},~{{memory}}"'
                            f"(ptr %vm, ptr {nsp_r}, ptr {cfp_r}, i64 {ret_val}, i64 {nm_r})"
                        )
                    else:
                        b_lines.append(
                            f'  call void asm sideeffect "ret", "{{x20}},{{x22}},{{x23}},{{x24}},{{x25}},~{{memory}}"'
                            f"(ptr %vm, ptr {nsp_r}, ptr {cfp_r}, i64 {ret_val}, i64 {nm_r})"
                        )
                    b_lines.append("  unreachable")

                    b_lines.append(f"{l_slow_chk}:")
                    sp_cold = cur_sp
                    if has_tos and not (stencil_name.startswith("return_top_")):
                        sp_cold = tg.next("spfl")
                        b_lines.append(f"  {sp_cold} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
                        b_lines.append(f"  store i64 {cur_tos}, ptr {sp_cold}, align 8")
                    rc_ret = tg.next("rcret")
                    b_lines.append(
                        f"  {rc_ret} = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr poison, ptr {sp_cold}, ptr %fp, i64 {ret_val}, i64 %method)"
                    )
                    b_lines.append(f"  ret i64 {rc_ret}")
                    terminated = True
                elif name == "vm_cold_generic":
                    if split_cold_generic:
                        assert has_tos == (in_tos == 1), f"{stencil_name}: split_cold_generic requires unmodified TOS state"
                        rc = tg.next("rcg")
                        tos_arg = cur_tos if has_tos else "poison"
                        b_lines.append(
                            f"  {rc} = musttail call {cc_str}i64 @__vm_hole_cold(ptr %vm, ptr poison, ptr {cur_sp}, ptr %fp, i64 {tos_arg}, i64 %method)"
                        )
                        b_lines.append(f"  ret i64 {rc}")
                    else:
                        cip = emit_cur_ip(b_lines, tg, target)
                        th = "@__vm_hole_thunk_generic_s1" if has_tos else "@__vm_hole_thunk_generic_s0"
                        emit_indirect_tail_thunk(
                            b_lines, tg, cc_str, th, cip, cur_sp, "%fp",
                            cur_tos if has_tos else "0", "%method",
                        )
                    terminated = True
                elif name == "vm_cold_arith_mixed":
                    cip = emit_cur_ip(b_lines, tg, target)
                    th = "@__vm_hole_thunk_arith_mixed_s1" if has_tos else "@__vm_hole_thunk_arith_mixed_s0"
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, th, cip, cur_sp, "%fp",
                        cur_tos if has_tos else "0", "%method",
                    )
                    terminated = True
                elif name == "vm_cold_float_box":
                    assert not has_tos
                    cip = emit_cur_ip(b_lines, tg, target)
                    bits = tg.next("fbits")
                    b_lines.append(f"  {bits} = bitcast double {args[0]} to i64")
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, "@__vm_hole_thunk_float_box",
                        cip, cur_sp, "%fp", bits, "%method",
                    )
                    terminated = True
                elif name == "vm_cold_marry_this_context":
                    emit_flush()
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, "@__vm_hole_thunk_marry_this_context",
                        "@__vm_hole_next_pc", cur_sp, "%fp", "0", "%method",
                    )
                    terminated = True
                elif name == "vm_cold_marry_for_closure":
                    emit_flush()
                    nc64 = tg.next("nc64")
                    b_lines.append(f"  {nc64} = zext i32 {args[0]} to i64")
                    th_fcl = "@__vm_hole_thunk_marry_fcl_s1" if in_tos == 1 else "@__vm_hole_thunk_marry_fcl_s0"
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, th_fcl,
                        "@__vm_hole_self", cur_sp, "%fp", nc64, "%method",
                    )
                    terminated = True
                elif name == "vm_cold_context_ivar":
                    emit_flush()
                    cip = emit_cur_ip(b_lines, tg, target)
                    p_npc = tg.next("pnpc")
                    b_lines.append(f"  {p_npc} = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR0}")
                    b_lines.append(f"  store ptr @__vm_hole_next_pc, ptr {p_npc}, align 8")
                    i64 = tg.next("ci64")
                    b_lines.append(f"  {i64} = zext i32 {args[0]} to i64")
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, "@__vm_hole_thunk_context_ivar",
                        cip, cur_sp, "%fp", i64, "%method",
                    )
                    terminated = True
                else:
                    raise ValueError(f"Unhandled returning intrinsic in {stencil_name}: {name}")

            elif m_void:
                name, arg_str = m_void.groups()
                args = parse_args(arg_str)
                if name == "vm_stack_push":
                    emit_push(args[0])
                elif name == "vm_stack_replace_top":
                    if has_tos:
                        cur_tos = args[0]
                    else:
                        sp_new = tg.next("sp")
                        b_lines.append(f"  {sp_new} = getelementptr inbounds i64, ptr {cur_sp}, i64 1")
                        cur_sp = sp_new
                        cur_tos = args[0]
                        has_tos = True
                elif name == "vm_stack_drop":
                    emit_drop(int(args[0]))
                elif name == "vm_stack_drop_dyn":
                    assert not has_tos
                    cnt64 = tg.next("drpc")
                    sp_new = tg.next("sp")
                    b_lines.append(f"  {cnt64} = zext i32 {args[0]} to i64")
                    b_lines.append(f"  {sp_new} = getelementptr inbounds i64, ptr {cur_sp}, i64 {cnt64}")
                    cur_sp = sp_new
                elif name == "vm_stack_flush":
                    emit_flush()
                elif name == "vm_set_temp_fp_off":
                    p = tg.next("fpp")
                    b_lines.append(f"  {p} = getelementptr inbounds i8, ptr %fp, i64 {args[0]}")
                    b_lines.append(f"  store i64 {args[1]}, ptr {p}, align 8")
                elif name == "vm_mem_stq":
                    bp = tg.next("bp")
                    ep = tg.next("ep")
                    b_lines.append(f"  {bp} = inttoptr i64 {args[0]} to ptr")
                    b_lines.append(f"  {ep} = getelementptr inbounds i8, ptr {bp}, i64 {args[1]}")
                    b_lines.append(f"  store i64 {args[2]}, ptr {ep}, align 8")
                elif name == "vm_mem_stb":
                    bp = tg.next("bp")
                    ep = tg.next("ep")
                    b8 = tg.next("b8")
                    b_lines.append(f"  {bp} = inttoptr i64 {args[0]} to ptr")
                    b_lines.append(f"  {ep} = getelementptr inbounds i8, ptr {bp}, i64 {args[1]}")
                    b_lines.append(f"  {b8} = trunc i32 {args[2]} to i8")
                    b_lines.append(f"  store i8 {b8}, ptr {ep}, align 1")
                else:
                    raise ValueError(f"Unhandled void intrinsic in {stencil_name}: {name}")
            else:
                b_lines.append(ln)

        block_exit_state[lbl] = (cur_sp, cur_tos, has_tos, cur_exit_lbl)
        emitted_blocks.append((lbl, b_lines))

    label_remap: Dict[str, str] = {
        f"{prefix}{lbl}": block_exit_state[lbl][3] for lbl in block_exit_state
    }
    phi_pair_re = re.compile(r"\[\s*([^,\]]+),\s*%([a-zA-Z0-9_.]+)\s*\]")

    extra_attrs = " optsize" if (stencil_name.startswith("push_full_closure_") or stencil_name.startswith("push_new_array_")) else ""
    out: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind{extra_attrs} {{"
    ]
    for lbl, b_lines in emitted_blocks:
        live_preds = [p for p in preds_map[lbl] if p in reachable]
        for line in b_lines:
            if line.strip() == f"__SP_PHI__{lbl}__":
                pairs = ", ".join(
                    f"[ {block_exit_state[p][0]}, %{block_exit_state[p][3]} ]" for p in live_preds
                )
                out.append(f"  {block_sp_phi[lbl]} = phi ptr {pairs}")
            elif line.strip() == f"__TOS_PHI__{lbl}__":
                pairs = ", ".join(
                    f"[ {block_exit_state[p][1]}, %{block_exit_state[p][3]} ]" for p in live_preds
                )
                out.append(f"  {block_tos_phi[lbl]} = phi i64 {pairs}")
            elif " = phi " in line and not ("wbchk" in line or "allocok" in line):
                def repl_phi(m):
                    val, plbl = m.group(1), m.group(2)
                    return f"[ {val}, %{label_remap.get(plbl, plbl)} ]"
                out.append(phi_pair_re.sub(repl_phi, line))
            else:
                out.append(line)
    out.append("}")
    return "\n".join(out)


def build_stencil_specs() -> List[dict]:
    specs: List[dict] = []

    def add(key: str, bc_fn: str, states=(0, 1), **kwargs):
        for s in states:
            specs.append({"name": f"{key}_s{s}", "bc_fn": bc_fn, "in_tos": s, **kwargs})

    # --- Pushes ---
    for i in range(16):
        add(f"push_ivar_{i}", "bc_push_ivar", fixed_slot=i)
    add("push_ivar_u8", "bc_push_ivar_u8")
    for i in range(8):
        add(f"push_lit_var_{i}", "bc_push_lit_var", fixed_slot=i, split_cold_generic=True)
    add("push_lit_var_u8", "bc_push_lit_var_u8", split_cold_generic=True)
    for i in range(16):
        add(f"push_lit_{i}", "bc_push_lit", fixed_slot=i)
    add("push_lit_u8", "bc_push_lit_u8")

    # Constant FP-offset temp pushes/stores (zero numArgs branching!)
    for off in SPECIAL_FP_OFFS:
        tag = fp_off_tag(off)
        add(f"push_temp_fp_{tag}", "bc_jit_push_temp_fp", fixed_fp_off=off)
        add(f"pop_store_temp_fp_{tag}", "bc_jit_pop_store_temp_fp", fixed_fp_off=off)
        add(f"store_temp_fp_{tag}", "bc_jit_store_temp_fp", fixed_fp_off=off)
    add("push_temp_fp_any", "bc_jit_push_temp_fp")
    add("pop_store_temp_fp_any", "bc_jit_pop_store_temp_fp")
    add("store_temp_fp_any", "bc_jit_store_temp_fp")

    add("push_rcvr", "bc_push_rcvr")
    add("push_true", "bc_push_true")
    add("push_false", "bc_push_false")
    add("push_nil", "bc_push_nil")
    add("push_zero", "bc_push_zero")
    add("push_one", "bc_push_one")
    add("push_smi_imm", "bc_jit_push_smi_imm")
    add("push_char_u8", "bc_push_char_u8")
    add("push_this_context", "bc_push_this_context")
    add("dup", "bc_dup")
    add("push_new_array", "bc_push_new_array")
    add("push_full_closure", "bc_push_full_closure")
    add("push_remote_temp", "bc_push_remote_temp")

    # --- Stores & Pop ---
    for i in range(8):
        add(f"pop_store_ivar_{i}", "bc_pop_store_ivar", fixed_slot=i, split_cold_generic=True)
    add("pop_store_ivar_u8", "bc_pop_store_ivar_u8", split_cold_generic=True)
    add("store_ivar_u8", "bc_store_ivar_u8", split_cold_generic=True)
    add("store_remote_temp", "bc_store_remote_temp")
    add("pop_store_remote_temp", "bc_pop_store_remote_temp")
    add("pop", "bc_pop")
    add("ext_nop", "bc_ext_nop")

    # --- Returns (specialized for numArgs = 0, 1, 2 + generic) ---
    for rkey, rfn in (
        ("return_rcvr", "bc_return_rcvr"),
        ("return_true", "bc_return_true"),
        ("return_false", "bc_return_false"),
        ("return_nil", "bc_return_nil"),
        ("return_top", "bc_return_top"),
        ("return_nil_block", "bc_return_nil_block"),
        ("return_top_block", "bc_return_top_block"),
    ):
        for na in (0, 1, 2):
            add(f"{rkey}_na{na}", rfn, fixed_nargs=na)
        add(f"{rkey}_nan", rfn, fixed_nargs=None)

    # --- Arithmetic, Comparisons & Special Primitives ---
    for key in (
        "send_add", "send_sub", "send_mul", "send_div", "send_mod",
        "send_make_point", "send_point_x", "send_point_y",
        "send_bitshift", "send_intdiv", "send_bitand", "send_bitor",
        "send_lt", "send_gt", "send_le", "send_ge", "send_eq", "send_ne",
        "send_at", "send_at_put", "send_size",
        "send_identical", "send_not_identical", "send_class",
        "send_value_0", "send_value_1", "send_super_ext",
    ):
        add(key, f"bc_{key}")

    # --- 2-Way PIC Message Sends ---
    add("send_pic_0", "bc_jit_send_pic_0")
    add("send_pic_1", "bc_jit_send_pic_1")
    add("send_pic_2", "bc_jit_send_pic_2")
    add("send_pic_n", "bc_jit_send_pic_n")
    add("send_pic_special_0", "bc_jit_send_pic_special_0")
    add("send_pic_special_1", "bc_jit_send_pic_special_1")
    add("send_pic_special_2", "bc_jit_send_pic_special_2")

    # --- Jumps ---
    add("jump_fwd", "bc_jit_jump_fwd", states=(0, 1), flush_on_branch=False)
    add("jump_fwd_flush", "bc_jit_jump_fwd", states=(1,), flush_on_branch=True)
    add("jump_back", "bc_jit_jump_back", states=(0,), flush_on_branch=False)
    add("jump_back_flush", "bc_jit_jump_back", states=(1,), flush_on_branch=True)
    add("jump_true", "bc_jump_true_u8")
    add("jump_false", "bc_jump_false_u8")

    # --- JIT Structural Helpers ---
    add("jit_flush_tos", "bc_jit_flush_tos", states=(1,))
    add("jit_cold_fallback", "bc_jit_cold_fallback", states=(0, 1))

    # --- Hot Fused Superinstructions ---
    for op in ("lt", "gt", "le", "ge"):
        add(f"fused_{op}_jfalse_cold", f"bc_fused_{op}_jfalse")
        add(f"fused_{op}_jtrue_cold", f"bc_fused_{op}_jtrue")
    for op in ("eq", "ne", "ident", "not_ident"):
        add(f"fused_{op}_jfalse", f"bc_fused_{op}_jfalse")
        add(f"fused_{op}_jtrue", f"bc_fused_{op}_jtrue")

    # Constant SmallInt +/- (specialized +1/-1/+2/-2 + generic imm32) -> split cold generic!
    add("fused_add_one", "bc_fused_add_imm", fixed_slot=8, split_cold_generic=True)
    add("fused_sub_one", "bc_fused_add_imm", fixed_slot=-8, split_cold_generic=True)
    add("fused_sub_two", "bc_fused_add_imm", fixed_slot=-16, split_cold_generic=True)
    add("fused_add_imm", "bc_fused_add_imm", split_cold_generic=True)
    add("fused_lt_imm_jfalse", "bc_fused_lt_imm_jfalse", split_cold_generic=True)
    add("fused_le_imm_jfalse", "bc_fused_le_imm_jfalse", split_cold_generic=True)

    # State-1 FP-temp fused ops (zero stack traffic on `k + prime` & `k <= size`!)
    add("fused_add_temp", "bc_fused_add_temp", states=(1,), split_cold_generic=True)
    add("fused_sub_temp", "bc_fused_sub_temp", states=(1,), split_cold_generic=True)
    add("fused_le_temp_jfalse", "bc_fused_le_temp_jfalse", states=(1,), split_cold_generic=True)
    add("fused_lt_temp_jfalse", "bc_fused_lt_temp_jfalse", states=(1,), split_cold_generic=True)

    # State-0 fused temp update superinstructions (`i := i + 1`, `i := i - 1`, `k := k + prime`)
    add("fused_add1_temp_store", "bc_fused_add1_temp_store", states=(0,), split_cold_generic=True)
    add("fused_sub1_temp_store", "bc_fused_sub1_temp_store", states=(0,), split_cold_generic=True)
    add("fused_add_temps_store", "bc_fused_add_temps_store", states=(0,), split_cold_generic=True)

    # Fused nil-identity + conditional branch & `ifNil:`/`ifNotNil:` (OpalCompiler hot idioms!)
    add("fused_is_nil_jfalse", "bc_fused_is_nil_jfalse", split_cold_generic=True)
    add("fused_is_nil_jtrue", "bc_fused_is_nil_jtrue", split_cold_generic=True)
    add("fused_dup_is_nil_jfalse", "bc_fused_dup_is_nil_jfalse", split_cold_generic=True)
    add("fused_dup_is_nil_jtrue", "bc_fused_dup_is_nil_jtrue", split_cold_generic=True)

    # Fused pushIvar/pushTemp + returnTop (method return, State 0)
    for na_tag, na_val in (("na0", 0), ("na1", 1), ("na2", 2), ("nan", None)):
        add(f"fused_push_ivar_ret_top_{na_tag}", "bc_fused_push_ivar_ret_top", states=(0,), fixed_nargs=na_val)
        add(f"fused_push_temp_ret_top_{na_tag}", "bc_fused_push_temp_ret_top", states=(0,), fixed_nargs=na_val)

    # Fused pushRcvr/pushTemp + 0-arg PIC send (OpalCompiler #1 & #2 dynamic pairs!)
    add("fused_push_rcvr_send_pic_0", "bc_fused_push_rcvr_send_pic_0")
    add("fused_push_temp_send_pic_0", "bc_fused_push_temp_send_pic_0")

    return specs


def generate_pass2_ir(canonical_path: str, target: str) -> str:
    funcs, prof_map, llvm_decls = parse_canonical_ll(canonical_path)
    cc_str = "ghccc " if target == "x86_64" else "preserve_nonecc "

    parts: List[str] = [
        f"; Generated by src/llvmir/tools/lower_pass2.py --target {target}",
        TARGET_HEADERS[target],
    ]
    parts.extend(llvm_decls)
    parts.append(make_hole_decls(cc_str, target))

    for sp in build_stencil_specs():
        cf = funcs[sp["bc_fn"]]
        parts.append(
            lower_stencil(
                sp["name"],
                cf,
                prof_map,
                sp["in_tos"],
                cc_str,
                target,
                fixed_slot=sp.get("fixed_slot"),
                fixed_fp_off=sp.get("fixed_fp_off"),
                fixed_nargs=sp.get("fixed_nargs"),
                flush_on_branch=sp.get("flush_on_branch", False),
                split_cold_generic=sp.get("split_cold_generic", False),
            )
        )

    # Specialized Entry-1 callee fast prologues (na in {0, 1, 2, n} x nn in {0..4, any}) + cold tail
    for na_val, na_tag in ((0, "na0"), (1, "na1"), (2, "na2"), (None, "nan")):
        for nn_val, nn_tag in ((0, "nn0"), (1, "nn1"), (2, "nn2"), (3, "nn3"), (4, "nn4"), (None, "nny")):
            parts.append(
                emit_prologue_stencil(f"jit_prologue_{na_tag}_{nn_tag}", cc_str, target, na_val, nn_val)
            )
    parts.append(emit_prologue_cold_stencil(cc_str, target))

    # Cold companions for x86_64 2-way PIC sends (Way 1 + Miss)
    for cname, na_v, is_sp in (
        ("send_pic_0_cold", 0, False),
        ("send_pic_1_cold", 1, False),
        ("send_pic_2_cold", 2, False),
        ("send_pic_n_cold", None, False),
        ("send_pic_special_0_cold", 0, True),
        ("send_pic_special_1_cold", 1, True),
        ("send_pic_special_2_cold", 2, True),
    ):
        parts.append(emit_send_pic_cold_stencil(cname, cc_str, target, na_v, is_sp))

    # Ultra-lean 0-arg PIC send for statically known SmallInt TOS
    parts.append(emit_send_pic_0_smi_s1_stencil(cc_str, target))

    # Direct monomorphic hardware-RSB super send stencils (0..2 args) + cold miss companions
    for na_v in (0, 1, 2):
        for s in (0, 1):
            parts.append(emit_send_super_pic_stencil(f"send_super_pic_{na_v}_s{s}", cc_str, target, na_v, s))
        parts.append(emit_send_super_pic_cold_stencil(f"send_super_pic_{na_v}_cold", cc_str, target, na_v))

    # Hot SmallInt-only split stencils + SmallFloat/mixed/RSB-mega cold companions for +, -, *
    parts.append(emit_fast_addsub_s1_stencil("send_add_fast_s1", cc_str, is_sub=False))
    parts.append(emit_fast_addsub_s1_stencil("send_sub_fast_s1", cc_str, is_sub=True))
    parts.append(emit_fast_mul_s1_stencil("send_mul_fast_s1", cc_str))
    parts.append(emit_arith_cold_s1_stencil("send_add_cold_s1", cc_str, target, "add"))
    parts.append(emit_arith_cold_s1_stencil("send_sub_cold_s1", cc_str, target, "sub"))
    parts.append(emit_arith_cold_s1_stencil("send_mul_cold_s1", cc_str, target, "mul"))

    # Hot pointer-Array split stencils + ByteString/ByteArray/mega_send cold companions!
    parts.append(emit_fast_at_s1_stencil("send_at_fast_s1", cc_str))
    parts.append(emit_at_cold_s1_stencil(cc_str, target))
    parts.append(emit_fast_at_put_s1_stencil("send_at_put_fast_s1", cc_str, pop_result=False))
    parts.append(emit_at_put_cold_s1_stencil("send_at_put_cold_s1", cc_str, target, pop_result=False))
    parts.append(emit_fast_at_put_s1_stencil("send_at_put_pop_fast_s1", cc_str, pop_result=True))
    parts.append(emit_at_put_cold_s1_stencil("send_at_put_pop_cold_s1", cc_str, target, pop_result=True))

    # Hot Array-only send_size split stencils + ByteString/ByteArray/mega_send_0 cold companions!
    for s in (0, 1):
        parts.append(emit_fast_size_stencil(f"send_size_fast_s{s}", cc_str, s))
        parts.append(emit_size_cold_stencil(f"send_size_cold_s{s}", cc_str, target, s))

    # Cold companions for vm_return_method and vm_return_block (sp == vm->jitBaseRsp)
    for na_val, na_tag in ((0, "na0"), (1, "na1"), (2, "na2"), (None, "nan")):
        parts.append(emit_return_slow_stencil(f"jit_return_slow_{na_tag}", cc_str, target, na_val, flush_tos=False, is_block_ret=False))
        parts.append(emit_return_slow_stencil(f"jit_return_slow_s1_{na_tag}", cc_str, target, na_val, flush_tos=True, is_block_ret=False))
        parts.append(emit_return_slow_stencil(f"jit_return_block_slow_{na_tag}", cc_str, target, na_val, flush_tos=False, is_block_ret=True))
        parts.append(emit_return_slow_stencil(f"jit_return_block_slow_s1_{na_tag}", cc_str, target, na_val, flush_tos=True, is_block_ret=True))

    # Dedicated Non-Local Return stencils for ops 88..92 inside CompiledBlocks!
    for vkind in ("rcvr", "true", "false", "nil", "top"):
        for s in (0, 1):
            parts.append(emit_return_nlr_stencil(f"return_{vkind}_nlr_s{s}", cc_str, target, vkind, s))

    # SmallFloat64 cold companions for fused FP-temp arithmetic & comparisons (float_math!)
    parts.append(emit_fused_temp_float_cold_stencil("fused_add_temp_cold_s1", cc_str, target, "add"))
    parts.append(emit_fused_temp_float_cold_stencil("fused_sub_temp_cold_s1", cc_str, target, "sub"))
    parts.append(emit_fused_temp_float_cold_stencil("fused_le_temp_jfalse_cold_s1", cc_str, target, "le_jfalse"))
    parts.append(emit_fused_temp_float_cold_stencil("fused_lt_temp_jfalse_cold_s1", cc_str, target, "lt_jfalse"))
    parts.append(emit_fused_temp_float_cold_stencil("fused_add_temps_store_cold_s0", cc_str, target, "add_temps_store"))

    # Fast SmallInt-only split stencils for fused <, >, <=, >= + jfalse/jtrue (~28 B hot vs 157 B!)
    for op, jf_pred, jt_pred in (
        ("lt", "sge", "slt"),
        ("gt", "sle", "sgt"),
        ("le", "sgt", "sle"),
        ("ge", "slt", "sge"),
    ):
        for s in (0, 1):
            parts.append(emit_fast_ord_cmp_stencil(f"fused_{op}_jfalse_fast_s{s}", cc_str, s, jf_pred))
            parts.append(emit_fast_ord_cmp_stencil(f"fused_{op}_jtrue_fast_s{s}", cc_str, s, jt_pred))

    # Fused pushIvar(0..15) + 0-arg PIC send (`self ivar msg`)
    for s in (0, 1):
        parts.append(emit_fused_push_ivar_send_pic_0_stencil(f"fused_push_ivar_send_pic_0_s{s}", cc_str, target, s))

    # Fast split equality & inequality stencils (SmallInt hot + SmallFloat/Character/Object/ByteSymbol/mega cold!)
    for s in (0, 1):
        parts.append(emit_fast_eq_stencil(f"send_eq_fast_s{s}", cc_str, s, "push", negate=False))
        parts.append(emit_eq_cold_stencil(f"send_eq_cold_s{s}", cc_str, target, s, "push", negate=False))
        parts.append(emit_fast_eq_stencil(f"fused_eq_jfalse_fast_s{s}", cc_str, s, "jfalse", negate=False))
        parts.append(emit_eq_cold_stencil(f"fused_eq_jfalse_cold_s{s}", cc_str, target, s, "jfalse", negate=False))
        parts.append(emit_fast_eq_stencil(f"fused_eq_jtrue_fast_s{s}", cc_str, s, "jtrue", negate=False))
        parts.append(emit_eq_cold_stencil(f"fused_eq_jtrue_cold_s{s}", cc_str, target, s, "jtrue", negate=False))
        parts.append(emit_fast_eq_stencil(f"send_ne_fast_s{s}", cc_str, s, "push", negate=True))
        parts.append(emit_eq_cold_stencil(f"send_ne_cold_s{s}", cc_str, target, s, "push", negate=True))
        parts.append(emit_fast_eq_stencil(f"fused_ne_jfalse_fast_s{s}", cc_str, s, "jfalse", negate=True))
        parts.append(emit_eq_cold_stencil(f"fused_ne_jfalse_cold_s{s}", cc_str, target, s, "jfalse", negate=True))
        parts.append(emit_fast_eq_stencil(f"fused_ne_jtrue_fast_s{s}", cc_str, s, "jtrue", negate=True))
        parts.append(emit_eq_cold_stencil(f"fused_ne_jtrue_cold_s{s}", cc_str, target, s, "jtrue", negate=True))

    # Specialized FP-offset + slot-offset remote temp stencils
    parts.append(emit_remote_temp_fp_stencils(cc_str, target))

    parts.append("""
!0 = !{!"branch_weights", i32 2000, i32 1}
!1 = !{!"branch_weights", i32 1, i32 2000}
!2 = distinct !{!2, !3}
!3 = !{!"llvm.loop.vectorize.enable", i1 false}
!4 = !{i64 -2147483648, i64 2147483647}
!5 = !{i64 0, i64 2147483647}
""")
    return "\n".join(parts)


def main() -> None:
    ap = argparse.ArgumentParser(description="Pass 2 Copy-and-Patch stencil lowering for Pharo Spur64")
    ap.add_argument("canonical_ll", help="Input canonical.ll")
    ap.add_argument("--target", choices=["x86_64", "aarch64"], default="x86_64")
    ap.add_argument("-o", "--output", required=True, help="Output stencil LLVM IR (.ll)")
    args = ap.parse_args()

    ir_text = generate_pass2_ir(args.canonical_ll, args.target)
    try:
        prev = open(args.output, "r", encoding="utf-8").read()
    except OSError:
        prev = None
    if prev != ir_text:
        open(args.output, "w", encoding="utf-8").write(ir_text)


if __name__ == "__main__":
    main()
