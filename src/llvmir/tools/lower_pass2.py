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
    OFF_FALSE,
    OFF_FREE_START_P,
    OFF_HIDDEN_ROOTS,
    OFF_NEW_MASK,
    OFF_NEW_START,
    OFF_NIL,
    OFF_OLD_MASK,
    OFF_OUT_TOS,
    OFF_PERM_START,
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

# Pass 2 extra LLVMIRHotState offsets (checked via _Static_assert in runtime_bridge.inc)
OFF_RETMAP      = 232
OFF_JIT_MTBL    = 240
OFF_JIT_SCR0    = 248
OFF_JIT_SCR1    = 256
OFF_JIT_OUTENT  = 264
OFF_BLK_CNTS    = 272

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


def make_hole_decls(cc_str: str) -> str:
    return f"""
; Symbolic Copy-and-Patch relocation holes (RIP-relative into adjacent RW pool on x86-64;
; ADRP+LDR on AArch64; zero raw heap oops in RX code pages):
@__vm_hole_imm0                      = external dso_local global i32
@__vm_hole_imm1                      = external dso_local global i32
@__vm_hole_cur_ip_off                = external dso_local global i32
@__vm_hole_caller_ip_off             = external dso_local global i32
@__vm_hole_target_ip_off             = external dso_local global i32
@__vm_hole_lit_off                   = external dso_local global i32
@__vm_hole_pic0                      = external dso_local global ptr

@__vm_hole_thunk_generic_s0          = external dso_local global ptr
@__vm_hole_thunk_generic_s1          = external dso_local global ptr
@__vm_hole_thunk_arith_mixed_s0      = external dso_local global ptr
@__vm_hole_thunk_arith_mixed_s1      = external dso_local global ptr
@__vm_hole_thunk_float_box           = external dso_local global ptr
@__vm_hole_thunk_marry_this_context  = external dso_local global ptr
@__vm_hole_thunk_marry_for_closure   = external dso_local global ptr
@__vm_hole_thunk_context_ivar        = external dso_local global ptr
@__vm_hole_thunk_overflow            = external dso_local global ptr
@__vm_hole_thunk_events              = external dso_local global ptr
@__vm_hole_thunk_return              = external dso_local global ptr
@__vm_hole_thunk_caller_return       = external dso_local global ptr
@__vm_hole_thunk_return_miss         = external dso_local global ptr
@__vm_hole_thunk_pic_miss            = external dso_local global ptr
@__vm_hole_send_0                    = external dso_local global ptr
@__vm_hole_send_1                    = external dso_local global ptr
@__vm_hole_send_2                    = external dso_local global ptr
@__vm_hole_send_dyn                  = external dso_local global ptr
@__vm_hole_send_super                = external dso_local global ptr
@__vm_hole_closure_0                 = external dso_local global ptr
@__vm_hole_closure_1                 = external dso_local global ptr

declare {cc_str}i64 @__vm_hole_fallthrough(ptr, ptr, ptr, ptr, i64, i64)
declare {cc_str}i64 @__vm_hole_target(ptr, ptr, ptr, ptr, i64, i64)
"""


def emit_cur_ip(b_lines: List[str], tg: TempGen, hole_sym: str = "@__vm_hole_cur_ip_off") -> str:
    mp = tg.next("mip")
    off32 = tg.next("ipo")
    off64 = tg.next("ipo64")
    res = tg.next("cip")
    b_lines.append(f"  {mp} = inttoptr i64 %method to ptr")
    b_lines.append(f"  {off32} = load i32, ptr {hole_sym}, align 4")
    b_lines.append(f"  {off64} = zext i32 {off32} to i64")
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


def emit_send_pic(
    b_lines: List[str],
    tg: TempGen,
    cc_str: str,
    cur_sp: str,
    cur_tos: str,
    has_tos: bool,
    nargs_arg: str,
    is_special: bool,
) -> None:
    """Emit a 2-way Polymorphic Inline Cache (PIC) send stencil.
    Fast path: 2-way classTag check in 1 cache line -> inline quick prim OR
    real StackPage frame push + direct musttail jump to callee's JIT entry!
    Miss path: musttail to permanent static @llvmir_jit_thunk_pic_miss."""
    fixed_nargs: Optional[int] = int(nargs_arg) if nargs_arg.isdigit() else None

    # Flush TOS if State 1 (keeping rcvr in register when nargs == 0 && has_tos!)
    rcvr_reg: Optional[str] = None
    if has_tos:
        if fixed_nargs == 0:
            rcvr_reg = cur_tos
        sp_fl = tg.next("spfl")
        b_lines.append(f"  {sp_fl} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
        b_lines.append(f"  store i64 {cur_tos}, ptr {sp_fl}, align 8")
        cur_sp = sp_fl

    # Load receiver
    if rcvr_reg is not None:
        rcvr = rcvr_reg
    elif fixed_nargs is not None:
        if fixed_nargs == 0:
            rcvr = tg.next("rcvr")
            b_lines.append(f"  {rcvr} = load i64, ptr {cur_sp}, align 8")
        else:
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
    is_imm = tg.next("isimm")
    l_imm = tg.label("pimm")
    l_ptr = tg.label("pptr")
    l_probe = tg.label("pprobe")
    b_lines.append(f"  {tag} = and i64 {rcvr}, 7")
    b_lines.append(f"  {is_imm} = icmp ne i64 {tag}, 0")
    b_lines.append(f"  br i1 {is_imm}, label %{l_imm}, label %{l_ptr}")
    b_lines.append(f"{l_imm}:")
    tag32 = tg.next("tag32")
    b_lines.append(f"  {tag32} = trunc i64 {tag} to i32")
    b_lines.append(f"  br label %{l_probe}")
    b_lines.append(f"{l_ptr}:")
    rp = tg.next("rp")
    rh = tg.next("rh")
    rci = tg.next("rci")
    b_lines.append(f"  {rp} = inttoptr i64 {rcvr} to ptr")
    b_lines.append(f"  {rh} = load i32, ptr {rp}, align 4")
    b_lines.append(f"  {rci} = and i32 {rh}, 4194303")
    b_lines.append(f"  br label %{l_probe}")

    # 2-way PIC probe (64 bytes = 1 cache line in RW data/PIC pool)
    b_lines.append(f"{l_probe}:")
    rtag = tg.next("rtag")
    pic = tg.next("pic")
    c0 = tg.next("c0")
    h0 = tg.next("h0")
    l_w1 = tg.label("pw1")
    l_hit = tg.label("phit")
    l_miss = tg.label("pmiss")
    b_lines.append(f"  {rtag} = phi i32 [ {tag32}, %{l_imm} ], [ {rci}, %{l_ptr} ]")
    b_lines.append(f"  {pic} = load ptr, ptr @__vm_hole_pic0, align 8")
    b_lines.append(f"  {c0} = load i32, ptr {pic}, align 4")
    b_lines.append(f"  {h0} = icmp eq i32 {c0}, {rtag}")
    b_lines.append(f"  br i1 {h0}, label %{l_hit}, label %{l_w1}, !prof !0")

    b_lines.append(f"{l_w1}:")
    s1 = tg.next("s1")
    c1 = tg.next("c1")
    h1 = tg.next("h1")
    b_lines.append(f"  {s1} = getelementptr inbounds i8, ptr {pic}, i64 32")
    b_lines.append(f"  {c1} = load i32, ptr {s1}, align 4")
    b_lines.append(f"  {h1} = icmp eq i32 {c1}, {rtag}")
    b_lines.append(f"  br i1 {h1}, label %{l_hit}, label %{l_miss}, !prof !0")

    # PIC miss -> static cold thunk @llvmir_jit_thunk_pic_miss
    b_lines.append(f"{l_miss}:")
    caller_ip_m = emit_cur_ip(b_lines, tg, "@__vm_hole_caller_ip_off")
    if is_special:
        sels = emit_load_vm_field(b_lines, tg, "i64", OFF_SPL_SELS)
        sp_p = tg.next("splp")
        sidx = tg.next("sidx")
        sidx64 = tg.next("sidx64")
        s16 = tg.next("s16")
        soff = tg.next("soff")
        sep = tg.next("sep")
        sel = tg.next("sel")
        b_lines.append(f"  {sp_p} = inttoptr i64 {sels} to ptr")
        b_lines.append(f"  {sidx} = load i32, ptr @__vm_hole_lit_off, align 4")
        b_lines.append(f"  {sidx64} = zext i32 {sidx} to i64")
        b_lines.append(f"  {s16} = shl i64 {sidx64}, 4")
        b_lines.append(f"  {soff} = add i64 {s16}, 8")
        b_lines.append(f"  {sep} = getelementptr inbounds i8, ptr {sp_p}, i64 {soff}")
        b_lines.append(f"  {sel} = load i64, ptr {sep}, align 8")
    else:
        mp_m = tg.next("mpm")
        loff = tg.next("loff")
        loff64 = tg.next("loff64")
        lp = tg.next("lp")
        sel = tg.next("sel")
        b_lines.append(f"  {mp_m} = inttoptr i64 %method to ptr")
        b_lines.append(f"  {loff} = load i32, ptr @__vm_hole_lit_off, align 4")
        b_lines.append(f"  {loff64} = zext i32 {loff} to i64")
        b_lines.append(f"  {lp} = getelementptr inbounds i8, ptr {mp_m}, i64 {loff64}")
        b_lines.append(f"  {sel} = load i64, ptr {lp}, align 8")
    # Pass rtag in vm->jitScratch0, pic in vm->jitScratch1, nargs in *vm->argumentCountPtr
    p_s0 = tg.next("ps0")
    rtag64 = tg.next("rt64")
    p_s1 = tg.next("ps1")
    acp = emit_load_vm_field(b_lines, tg, "ptr", OFF_ARGC_P)
    b_lines.append(f"  {p_s0} = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR0}")
    b_lines.append(f"  {rtag64} = zext i32 {rtag} to i64")
    b_lines.append(f"  store i64 {rtag64}, ptr {p_s0}, align 8")
    b_lines.append(f"  {p_s1} = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR1}")
    b_lines.append(f"  store ptr {pic}, ptr {p_s1}, align 8")
    if fixed_nargs is not None:
        b_lines.append(f"  store i64 {fixed_nargs}, ptr {acp}, align 8")
    else:
        b_lines.append(f"  store i64 {na64_ld}, ptr {acp}, align 8")
    emit_indirect_tail_thunk(
        b_lines, tg, cc_str, "@__vm_hole_thunk_pic_miss",
        caller_ip_m, cur_sp, "%fp", sel, "%method",
    )

    # PIC hit!
    b_lines.append(f"{l_hit}:")
    slot = tg.next("slot")
    p_meta = tg.next("pmeta")
    meta = tg.next("meta")
    nn = tg.next("nn")
    b_lines.append(f"  {slot} = phi ptr [ {pic}, %{l_probe} ], [ {s1}, %{l_w1} ]")
    b_lines.append(f"  {p_meta} = getelementptr inbounds i8, ptr {slot}, i64 4")
    b_lines.append(f"  {meta} = load i32, ptr {p_meta}, align 4")
    b_lines.append(f"  {nn} = and i32 {meta}, 255")

    l_activate = tg.label("pact")
    if fixed_nargs == 0:
        # Quick primitives (256..519) ONLY exist for 0-arg methods!
        is_q = tg.next("isq")
        l_quick = tg.label("pquick")
        b_lines.append(f"  {is_q} = icmp eq i32 {nn}, 254")
        b_lines.append(f"  br i1 {is_q}, label %{l_quick}, label %{l_activate}, !prof !1")

        b_lines.append(f"{l_quick}:")
        qp = tg.next("qp")
        is_iv = tg.next("qiv")
        l_qiv = tg.label("pqiv")
        l_qc = tg.label("pqc")
        l_qct = tg.label("pqct")
        l_qcf = tg.label("pqcf")
        l_qcn = tg.label("pqcn")
        l_qcs = tg.label("pqcs")
        l_qret = tg.label("pqret")
        b_lines.append(f"  {qp} = lshr i32 {meta}, 16")
        b_lines.append(f"  {is_iv} = icmp uge i32 {qp}, 264")
        b_lines.append(f"  br i1 {is_iv}, label %{l_qiv}, label %{l_qc}, !prof !0")

        b_lines.append(f"{l_qiv}:")
        iv_i = tg.next("ivi")
        iv_64 = tg.next("iv64")
        iv_8 = tg.next("iv8")
        iv_off = tg.next("ivoff")
        qrp = tg.next("qrp")
        qivp = tg.next("qivp")
        qiv = tg.next("qivv")
        b_lines.append(f"  {iv_i} = sub i32 {qp}, 264")
        b_lines.append(f"  {iv_64} = zext i32 {iv_i} to i64")
        b_lines.append(f"  {iv_8} = shl i64 {iv_64}, 3")
        b_lines.append(f"  {iv_off} = add i64 {iv_8}, 8")
        b_lines.append(f"  {qrp} = inttoptr i64 {rcvr} to ptr")
        b_lines.append(f"  {qivp} = getelementptr inbounds i8, ptr {qrp}, i64 {iv_off}")
        b_lines.append(f"  {qiv} = load i64, ptr {qivp}, align 8")
        b_lines.append(f"  br label %{l_qret}")

        b_lines.append(f"{l_qc}:")
        is_self = tg.next("qself")
        b_lines.append(f"  {is_self} = icmp eq i32 {qp}, 256")
        b_lines.append(f"  br i1 {is_self}, label %{l_qret}, label %{l_qct}")

        b_lines.append(f"{l_qct}:")
        is_t = tg.next("qt")
        qv_t = emit_load_vm_field(b_lines, tg, "i64", OFF_TRUE)
        b_lines.append(f"  {is_t} = icmp eq i32 {qp}, 257")
        b_lines.append(f"  br i1 {is_t}, label %{l_qret}, label %{l_qcf}")

        b_lines.append(f"{l_qcf}:")
        is_f = tg.next("qf")
        qv_f = emit_load_vm_field(b_lines, tg, "i64", OFF_FALSE)
        b_lines.append(f"  {is_f} = icmp eq i32 {qp}, 258")
        b_lines.append(f"  br i1 {is_f}, label %{l_qret}, label %{l_qcn}")

        b_lines.append(f"{l_qcn}:")
        is_n = tg.next("qn")
        qv_n = emit_load_vm_field(b_lines, tg, "i64", OFF_NIL)
        b_lines.append(f"  {is_n} = icmp eq i32 {qp}, 259")
        b_lines.append(f"  br i1 {is_n}, label %{l_qret}, label %{l_qcs}")

        b_lines.append(f"{l_qcs}:")
        qs0 = tg.next("qs0")
        qs1 = tg.next("qs1")
        qs2 = tg.next("qs2")
        qv_s = tg.next("qvs")
        b_lines.append(f"  {qs0} = sub i32 {qp}, 261")
        b_lines.append(f"  {qs1} = sext i32 {qs0} to i64")
        b_lines.append(f"  {qs2} = shl i64 {qs1}, 3")
        b_lines.append(f"  {qv_s} = or i64 {qs2}, 1")
        b_lines.append(f"  br label %{l_qret}")

        b_lines.append(f"{l_qret}:")
        qval = tg.next("qval")
        sp_q = tg.next("spq")
        b_lines.append(
            f"  {qval} = phi i64 [ {qiv}, %{l_qiv} ], [ {rcvr}, %{l_qc} ], [ {qv_t}, %{l_qct} ], [ {qv_f}, %{l_qcf} ], [ {qv_n}, %{l_qcn} ], [ {qv_s}, %{l_qcs} ]"
        )
        b_lines.append(f"  {sp_q} = getelementptr inbounds i64, ptr {cur_sp}, i64 1")
        emit_fallthrough(b_lines, tg, cc_str, sp_q, qval, True)
    else:
        b_lines.append(f"  br label %{l_activate}")

    # Activate pure Smalltalk callee on real StackPage + direct jump to slot->target_entry!
    b_lines.append(f"{l_activate}:")
    p_cm = tg.next("pcm")
    cm = tg.next("cm")
    p_ent = tg.next("pent")
    ent = tg.next("ent")
    nil_v = emit_load_vm_field(b_lines, tg, "i64", OFF_NIL)
    caller_ip = emit_cur_ip(b_lines, tg, "@__vm_hole_caller_ip_off")

    sp1 = tg.next("sp1")
    f40 = tg.next("f40")
    f32 = tg.next("f32")
    f24 = tg.next("f24")
    f16 = tg.next("f16")
    f8 = tg.next("f8")
    b_lines.append(f"  {p_cm} = getelementptr inbounds i8, ptr {slot}, i64 8")
    b_lines.append(f"  {cm} = load i64, ptr {p_cm}, align 8")
    b_lines.append(f"  {p_ent} = getelementptr inbounds i8, ptr {slot}, i64 16")
    b_lines.append(f"  {ent} = load ptr, ptr {p_ent}, align 8")
    b_lines.append(f"  {sp1} = getelementptr inbounds i8, ptr {cur_sp}, i64 -48")
    b_lines.append(f"  {f40} = getelementptr inbounds i8, ptr {sp1}, i64 40")
    b_lines.append(f"  store ptr {caller_ip}, ptr {f40}, align 8")
    b_lines.append(f"  {f32} = getelementptr inbounds i8, ptr {sp1}, i64 32")
    b_lines.append(f"  store ptr %fp, ptr {f32}, align 8")
    b_lines.append(f"  {f24} = getelementptr inbounds i8, ptr {sp1}, i64 24")
    b_lines.append(f"  store i64 {cm}, ptr {f24}, align 8")
    b_lines.append(f"  {f16} = getelementptr inbounds i8, ptr {sp1}, i64 16")
    b_lines.append(f"  store i64 {nil_v}, ptr {f16}, align 8")
    b_lines.append(f"  {f8} = getelementptr inbounds i8, ptr {sp1}, i64 8")
    if fixed_nargs is not None:
        fl_const = 1 | (fixed_nargs << 8)
        b_lines.append(f"  store i64 {fl_const}, ptr {f8}, align 8")
    else:
        fl_sh = tg.next("flsh")
        fl_or = tg.next("flor")
        b_lines.append(f"  {fl_sh} = shl i64 {na64_ld}, 8")
        b_lines.append(f"  {fl_or} = or i64 {fl_sh}, 1")
        b_lines.append(f"  store i64 {fl_or}, ptr {f8}, align 8")
    b_lines.append(f"  store i64 {rcvr}, ptr {sp1}, align 8")

    has_nils = tg.next("hnils")
    l_nloop = tg.label("pnloop")
    l_anils = tg.label("panils")
    b_lines.append(f"  {has_nils} = icmp ne i32 {nn}, 0")
    b_lines.append(f"  br i1 {has_nils}, label %{l_nloop}, label %{l_anils}, !prof !1")
    b_lines.append(f"{l_nloop}:")
    ni = tg.next("ni")
    sp_l = tg.next("spl")
    sp_l1 = tg.next("spl1")
    ni_dec = tg.next("nidec")
    n_more = tg.next("nmore")
    b_lines.append(f"  {ni} = phi i32 [ {nn}, %{l_activate} ], [ {ni_dec}, %{l_nloop} ]")
    b_lines.append(f"  {sp_l} = phi ptr [ {sp1}, %{l_activate} ], [ {sp_l1}, %{l_nloop} ]")
    b_lines.append(f"  {sp_l1} = getelementptr inbounds i64, ptr {sp_l}, i64 -1")
    b_lines.append(f"  store i64 {nil_v}, ptr {sp_l1}, align 8")
    b_lines.append(f"  {ni_dec} = add i32 {ni}, -1")
    b_lines.append(f"  {n_more} = icmp ne i32 {ni_dec}, 0")
    b_lines.append(f"  br i1 {n_more}, label %{l_nloop}, label %{l_anils}")

    b_lines.append(f"{l_anils}:")
    sp2 = tg.next("sp2")
    b_lines.append(f"  {sp2} = phi ptr [ {sp1}, %{l_activate} ], [ {sp_l1}, %{l_nloop} ]")
    lim_p = emit_load_vm_field(b_lines, tg, "ptr", OFF_STACK_LIM_P)
    lim = tg.next("lim")
    ovf = tg.next("ovf")
    l_ovf = tg.label("povf")
    l_go = tg.label("pgo")
    b_lines.append(f"  {lim} = load volatile ptr, ptr {lim_p}, align 8")
    b_lines.append(f"  {ovf} = icmp ult ptr {sp2}, {lim}")
    b_lines.append(f"  br i1 {ovf}, label %{l_ovf}, label %{l_go}, !prof !1")

    b_lines.append(f"{l_ovf}:")
    cm_p = tg.next("cmp")
    ipo32 = tg.next("ipo32")
    ipo64 = tg.next("ipo64")
    new_ip = tg.next("nip")
    b_lines.append(f"  {cm_p} = inttoptr i64 {cm} to ptr")
    b_lines.append(f"  {ipo32} = lshr i32 {meta}, 16")
    b_lines.append(f"  {ipo64} = zext i32 {ipo32} to i64")
    b_lines.append(f"  {new_ip} = getelementptr inbounds i8, ptr {cm_p}, i64 {ipo64}")
    emit_indirect_tail_thunk(
        b_lines, tg, cc_str, "@__vm_hole_thunk_overflow",
        new_ip, sp2, f32, "0", cm,
    )

    b_lines.append(f"{l_go}:")
    r_go = tg.next("rgo")
    b_lines.append(
        f"  {r_go} = musttail call {cc_str}i64 {ent}(ptr %vm, ptr %ip, ptr {sp2}, ptr {f32}, i64 0, i64 {cm})"
    )
    b_lines.append(f"  ret i64 {r_go}")


# =========================================================================
# CFG-Aware Lowering of One Canonical Function into a Copy-and-Patch Stencil
# =========================================================================
def lower_stencil(
    stencil_name: str,
    cf: CanonicalFunc,
    prof_map: Dict[str, str],
    in_tos: int,
    cc_str: str,
    *,
    fixed_slot: Optional[int] = None,
    fixed_fp_off: Optional[int] = None,
    fixed_nargs: Optional[int] = None,
    flush_on_branch: bool = False,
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
                        b_lines.append(f"  {dst} = load i32, ptr @__vm_hole_imm0, align 4")
                elif name == "vm_imm_i32":
                    if fixed_fp_off is not None:
                        b_lines.append(f"  {dst} = add i32 {fixed_fp_off}, 0")
                    elif fixed_slot is not None:
                        b_lines.append(f"  {dst} = add i32 {fixed_slot}, 0")
                    else:
                        b_lines.append(f"  {dst} = load i32, ptr @__vm_hole_imm0, align 4")
                elif name == "vm_imm_u8":
                    off_arg = int(args[0])
                    if off_arg == 1:
                        if fixed_slot is not None:
                            b_lines.append(f"  {dst} = add i32 {fixed_slot}, 0")
                        else:
                            b_lines.append(f"  {dst} = load i32, ptr @__vm_hole_imm0, align 4")
                    elif off_arg == 2:
                        b_lines.append(f"  {dst} = load i32, ptr @__vm_hole_imm1, align 4")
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
                    off64 = tg.next("fpo64")
                    p = tg.next("fpp")
                    b_lines.append(f"  {off64} = sext i32 {args[0]} to i64")
                    b_lines.append(f"  {p} = getelementptr inbounds i8, ptr %fp, i64 {off64}")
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
                    l_chk = tg.label("wbchk")
                    l_done = tg.label("wbdone")
                    prev_lbl = cur_exit_lbl
                    b_lines.append(f"  {vtag} = and i64 {val_v}, 7")
                    b_lines.append(f"  {vptr} = icmp eq i64 {vtag}, 0")
                    b_lines.append(f"  br i1 {vptr}, label %{l_chk}, label %{l_done}, !prof !1")
                    b_lines.append(f"{l_chk}:")
                    perm_s = emit_load_vm_field(b_lines, tg, "i64", OFF_PERM_START)
                    is_perm = tg.next("wbperm")
                    smask = emit_load_vm_field(b_lines, tg, "i64", OFF_SPACE_MASK)
                    omask = emit_load_vm_field(b_lines, tg, "i64", OFF_OLD_MASK)
                    nmask = emit_load_vm_field(b_lines, tg, "i64", OFF_NEW_MASK)
                    nstart = emit_load_vm_field(b_lines, tg, "i64", OFF_NEW_START)
                    rm = tg.next("wbrm")
                    vm_ = tg.next("wbvm")
                    c_old = tg.next("wbold")
                    c_new = tg.next("wbnew")
                    c_ns = tg.next("wbns")
                    hrem = tg.next("wbhr")
                    c_unrem = tg.next("wbur")
                    a1 = tg.next("wba1")
                    a2 = tg.next("wba2")
                    a3 = tg.next("wba3")
                    need = tg.next("wbneed")
                    need32 = tg.next("wbn32")
                    b_lines.append(f"  {is_perm} = icmp uge i64 {rcvr_v}, {perm_s}")
                    b_lines.append(f"  {rm} = and i64 {rcvr_v}, {smask}")
                    b_lines.append(f"  {c_old} = icmp eq i64 {rm}, {omask}")
                    b_lines.append(f"  {vm_} = and i64 {val_v}, {smask}")
                    b_lines.append(f"  {c_new} = icmp eq i64 {vm_}, {nmask}")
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
                    b_lines.append(f"  {dst} = phi i32 [ 0, %{prev_lbl} ], [ {need32}, %{l_chk} ]")
                    cur_exit_lbl = l_done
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
                elif name == "vm_try_fuse_push_one_add":
                    # Already statically fused in Pass 2 stitcher; fold to 0 so opt -O3 removes it!
                    b_lines.append(f"  {dst} = add i32 0, 0")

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
                    tgt_ip = emit_cur_ip(b_lines, tg, "@__vm_hole_target_ip_off")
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
                    cip = emit_cur_ip(b_lines, tg)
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
                    emit_send_pic(b_lines, tg, cc_str, cur_sp, cur_tos, has_tos, args[0], is_special=False)
                    terminated = True
                elif name == "vm_send_pic_special":
                    emit_send_pic(b_lines, tg, cc_str, cur_sp, cur_tos, has_tos, args[0], is_special=True)
                    terminated = True
                elif name == "vm_send_selector":
                    # Fallback send from at:/at:put:/size/send_special -> Pass 1 send helper
                    sel_v, nargs_s = args[0], args[1]
                    emit_flush()
                    caller_ip = emit_cur_ip(b_lines, tg, "@__vm_hole_caller_ip_off")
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
                    caller_ip = emit_cur_ip(b_lines, tg, "@__vm_hole_caller_ip_off")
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
                    caller_ip = emit_cur_ip(b_lines, tg, "@__vm_hole_caller_ip_off")
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, f"@__vm_hole_closure_{nargs_s}",
                        caller_ip, cur_sp, "%fp", "0", "%method",
                    )
                    terminated = True
                elif name in ("vm_return_method", "vm_return_block"):
                    ret_val = args[0]
                    is_method_ret = (name == "vm_return_method")
                    cfp = tg.next("cfp")
                    l_fast = tg.label("rfast")
                    l_slow_base = tg.label("rsbase")
                    need_fl = is_method_ret or (fixed_nargs is None)
                    fl = ""
                    if need_fl:
                        flp = tg.next("flp")
                        fl = tg.next("fl")
                        b_lines.append(f"  {flp} = getelementptr inbounds i8, ptr %fp, i64 -24")
                        b_lines.append(f"  {fl} = load i32, ptr {flp}, align 4")
                    b_lines.append(f"  {cfp} = load ptr, ptr %fp, align 8")
                    if is_method_ret:
                        is_blk = tg.next("isblk")
                        l_slow_blk = tg.label("rsblk")
                        l_chk_base = tg.label("rcbase")
                        b_lines.append(f"  {is_blk} = icmp uge i32 {fl}, 16777216")
                        b_lines.append(f"  br i1 {is_blk}, label %{l_slow_blk}, label %{l_chk_base}, !prof !1")
                        b_lines.append(f"{l_slow_blk}:")
                        cip_b = emit_cur_ip(b_lines, tg)
                        if has_tos:
                            sp_fl = tg.next("spfl")
                            b_lines.append(f"  {sp_fl} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
                            b_lines.append(f"  store i64 {cur_tos}, ptr {sp_fl}, align 8")
                            emit_indirect_tail_thunk(
                                b_lines, tg, cc_str, "@__vm_hole_thunk_return",
                                cip_b, sp_fl, "%fp", ret_val, "%method",
                            )
                        else:
                            emit_indirect_tail_thunk(
                                b_lines, tg, cc_str, "@__vm_hole_thunk_return",
                                cip_b, cur_sp, "%fp", ret_val, "%method",
                            )
                        b_lines.append(f"{l_chk_base}:")
                    is_base = tg.next("isbase")
                    b_lines.append(f"  {is_base} = icmp eq ptr {cfp}, null")
                    b_lines.append(f"  br i1 {is_base}, label %{l_slow_base}, label %{l_fast}, !prof !1")
                    b_lines.append(f"{l_slow_base}:")
                    cip_c = emit_cur_ip(b_lines, tg)
                    if has_tos:
                        sp_fl2 = tg.next("spfl2")
                        b_lines.append(f"  {sp_fl2} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
                        b_lines.append(f"  store i64 {cur_tos}, ptr {sp_fl2}, align 8")
                        emit_indirect_tail_thunk(
                            b_lines, tg, cc_str, "@__vm_hole_thunk_caller_return",
                            cip_c, sp_fl2, "%fp", ret_val, "%method",
                        )
                    else:
                        emit_indirect_tail_thunk(
                            b_lines, tg, cc_str, "@__vm_hole_thunk_caller_return",
                            cip_c, cur_sp, "%fp", ret_val, "%method",
                        )

                    # Fast StackPage return via direct-mapped ReturnMap!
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
                    b_lines.append(f"  {cip_hi} = lshr i64 {cip_i}, 13")
                    b_lines.append(f"  {rh_} = xor i64 {cip_i}, {cip_hi}")
                    b_lines.append(f"  {rm_ix} = and i64 {rh_}, 8191")
                    b_lines.append(f"  {rm_bo} = shl i64 {rm_ix}, 4")
                    b_lines.append(f"  {rm_e} = getelementptr inbounds i8, ptr {rm}, i64 {rm_bo}")
                    b_lines.append(f"  {rm_ip} = load ptr, ptr {rm_e}, align 8")
                    b_lines.append(f"  {rm_hit} = icmp eq ptr {rm_ip}, {cip}")
                    b_lines.append(f"  br i1 {rm_hit}, label %{l_rmhit}, label %{l_rmmiss}, !prof !0")

                    b_lines.append(f"{l_rmhit}:")
                    res_p = tg.next("resp")
                    res_pc = tg.next("respc")
                    r_ret = tg.next("rret")
                    b_lines.append(f"  {res_p} = getelementptr inbounds i8, ptr {rm_e}, i64 8")
                    b_lines.append(f"  {res_pc} = load ptr, ptr {res_p}, align 8")
                    b_lines.append(
                        f"  {r_ret} = musttail call {cc_str}i64 {res_pc}(ptr %vm, ptr {cip}, ptr {new_sp}, ptr {cfp}, i64 {ret_val}, i64 {new_m})"
                    )
                    b_lines.append(f"  ret i64 {r_ret}")

                    b_lines.append(f"{l_rmmiss}:")
                    new_ip = tg.next("nip")
                    b_lines.append(f"  {new_ip} = getelementptr inbounds i8, ptr {cip}, i64 1")
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, "@__vm_hole_thunk_return_miss",
                        new_ip, new_sp, cfp, ret_val, new_m,
                    )
                    terminated = True
                elif name == "vm_cold_generic":
                    cip = emit_cur_ip(b_lines, tg)
                    th = "@__vm_hole_thunk_generic_s1" if has_tos else "@__vm_hole_thunk_generic_s0"
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, th, cip, cur_sp, "%fp",
                        cur_tos if has_tos else "0", "%method",
                    )
                    terminated = True
                elif name == "vm_cold_arith_mixed":
                    cip = emit_cur_ip(b_lines, tg)
                    th = "@__vm_hole_thunk_arith_mixed_s1" if has_tos else "@__vm_hole_thunk_arith_mixed_s0"
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, th, cip, cur_sp, "%fp",
                        cur_tos if has_tos else "0", "%method",
                    )
                    terminated = True
                elif name == "vm_cold_float_box":
                    assert not has_tos
                    cip = emit_cur_ip(b_lines, tg)
                    bits = tg.next("fbits")
                    b_lines.append(f"  {bits} = bitcast double {args[0]} to i64")
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, "@__vm_hole_thunk_float_box",
                        cip, cur_sp, "%fp", bits, "%method",
                    )
                    terminated = True
                elif name == "vm_cold_marry_this_context":
                    emit_flush()
                    cip = emit_cur_ip(b_lines, tg)
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, "@__vm_hole_thunk_marry_this_context",
                        cip, cur_sp, "%fp", "0", "%method",
                    )
                    terminated = True
                elif name == "vm_cold_marry_for_closure":
                    emit_flush()
                    cip = emit_cur_ip(b_lines, tg)
                    nc64 = tg.next("nc64")
                    b_lines.append(f"  {nc64} = zext i32 {args[0]} to i64")
                    emit_indirect_tail_thunk(
                        b_lines, tg, cc_str, "@__vm_hole_thunk_marry_for_closure",
                        cip, cur_sp, "%fp", nc64, "%method",
                    )
                    terminated = True
                elif name == "vm_cold_context_ivar":
                    emit_flush()
                    cip = emit_cur_ip(b_lines, tg)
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
                    off64 = tg.next("fpo64")
                    p = tg.next("fpp")
                    b_lines.append(f"  {off64} = sext i32 {args[0]} to i64")
                    b_lines.append(f"  {p} = getelementptr inbounds i8, ptr %fp, i64 {off64}")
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

    out: List[str] = [
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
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
        add(f"push_lit_var_{i}", "bc_push_lit_var", fixed_slot=i)
    add("push_lit_var_u8", "bc_push_lit_var_u8")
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
        add(f"pop_store_ivar_{i}", "bc_pop_store_ivar", fixed_slot=i)
    add("pop_store_ivar_u8", "bc_pop_store_ivar_u8")
    add("store_ivar_u8", "bc_store_ivar_u8")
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
    for op in ("lt", "gt", "le", "ge", "eq", "ne", "ident", "not_ident"):
        add(f"fused_{op}_jfalse", f"bc_fused_{op}_jfalse")
        add(f"fused_{op}_jtrue", f"bc_fused_{op}_jtrue")

    # Constant SmallInt +/- (specialized +1/-1/+2/-2 + generic imm32)
    add("fused_add_one", "bc_fused_add_imm", fixed_slot=8)
    add("fused_sub_one", "bc_fused_add_imm", fixed_slot=-8)
    add("fused_sub_two", "bc_fused_add_imm", fixed_slot=-16)
    add("fused_add_imm", "bc_fused_add_imm")
    add("fused_lt_imm_jfalse", "bc_fused_lt_imm_jfalse")
    add("fused_le_imm_jfalse", "bc_fused_le_imm_jfalse")

    # State-1 FP-temp fused ops (zero stack traffic on `k + prime` & `k <= size`!)
    add("fused_add_temp", "bc_fused_add_temp", states=(1,))
    add("fused_sub_temp", "bc_fused_sub_temp", states=(1,))
    add("fused_le_temp_jfalse", "bc_fused_le_temp_jfalse", states=(1,))
    add("fused_lt_temp_jfalse", "bc_fused_lt_temp_jfalse", states=(1,))

    return specs


def generate_pass2_ir(canonical_path: str, target: str) -> str:
    funcs, prof_map, llvm_decls = parse_canonical_ll(canonical_path)
    cc_str = "ghccc " if target == "x86_64" else ""

    parts: List[str] = [
        f"; Generated by src/llvmir/tools/lower_pass2.py --target {target}",
        TARGET_HEADERS[target],
    ]
    parts.extend(llvm_decls)
    parts.append(make_hole_decls(cc_str))

    for sp in build_stencil_specs():
        cf = funcs[sp["bc_fn"]]
        parts.append(
            lower_stencil(
                sp["name"],
                cf,
                prof_map,
                sp["in_tos"],
                cc_str,
                fixed_slot=sp.get("fixed_slot"),
                fixed_fp_off=sp.get("fixed_fp_off"),
                fixed_nargs=sp.get("fixed_nargs"),
                flush_on_branch=sp.get("flush_on_branch", False),
            )
        )

    parts.append("""
!0 = !{!"branch_weights", i32 2000, i32 1}
!1 = !{!"branch_weights", i32 1, i32 2000}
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
