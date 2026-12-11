#!/usr/bin/env python3
"""lower_pass3_aot.py - Pass 3 (Offline Whole-Method AOT) of the Unified LLVM IR
                        Instruction Representation for Pharo's Spur64 StackVM.

Single shared whole-method AOT lowerer targeting BOTH:
  - WebAssembly (`--target wasm64 [--address32]`, for `WASM_LLVM_IR_AOT=ON`)
  - Native `StackVM` (`--target x86_64` and `--target aarch64`, `--os linux|darwin`,
    with optional `--with-jit` for seamless Pass 1 + Pass 2 + Pass 3 interop)

Reads the EXACT SAME build-time `canonical.ll` (compiled from `src/llvmir/src/bytecodes.c`)
and a curated method profile JSON (`src/llvmir/profiles/aot_core_profile.json`),
stitches the canonical instruction IR for every bytecode of each method into one
unified LLVM IR function where:
  - Bytecode jumps become real LLVM CFG branches (zero dispatch loop / br_table)
  - Expression stack slots and local temps become pure SSA allocas promoted 100%
    into native CPU registers / Wasm SSA locals by `opt -O3` (`mem2reg`)
  - Compare + jumpFalse/jumpTrue pairs lower directly into single conditional branches
  - Real StackInterpreter `StackPage` frames (`FoxCallerSavedIP`..`FoxIFReceiver`)
    are materialized at every send / cold safepoint, with full Spur64 moving-GC
    reload and live-image content-hash + byte-for-byte `memcmp` verification
  - Tag-7 (`0x7`, impossible Spur64 Oop) bailout sentinel unwinds cleanly to Pass 1
    (or Pass 2 JIT) on any non-AOT callee, `thisContext`, NLR, divorce, or `become:`.

Usage:
    python3 src/llvmir/tools/lower_pass3_aot.py canonical.ll profile.json \
        --target x86_64 --os linux [--with-jit] -o aot_pass3.ll
    python3 src/llvmir/tools/lower_pass3_aot.py canonical.ll profile.json \
        --target wasm64 [--address32] -o aot_pass3_wasm.ll
"""
import argparse
import json
import os
import re
import sys
from typing import Dict, List, Optional, Set, Tuple

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from lower_pass1 import (
    BasicBlock,
    CALL_RET_RE,
    CALL_VOID_RE,
    CanonicalFunc,
    OFF_AC,
    OFF_FALSE,
    OFF_FREE_START_P,
    OFF_HIDDEN_ROOTS,
    OFF_MC,
    OFF_NEW_MASK,
    OFF_NEW_START,
    OFF_NIL,
    OFF_OLD_MASK,
    OFF_OUT_FP,
    OFF_OUT_IP,
    OFF_OUT_METHOD,
    OFF_OUT_SP,
    OFF_OUT_TOS,
    OFF_PERM_START,
    OFF_PRIM_CLASS,
    OFF_PRIM_IDENT,
    OFF_PRIM_NEW,
    OFF_SCAV_THR_P,
    OFF_SPACE_MASK,
    OFF_SPL_SELS,
    OFF_STACK_LIM_P,
    OFF_TRUE,
    OPCODE_TABLE,
    TERMINATING_INTRINSICS,
    TempGen,
    clean_ir_line,
    get_block_successors,
    parse_args,
    parse_canonical_ll,
)

# Pass 3 AOT HotState offsets (must match spur64_types.h & runtime_bridge.inc)
OFF_AOT_OUT_ENTRY_NOJIT = 232
OFF_AOT_EPOCH_P_NOJIT   = 240
OFF_AOT_OUT_ENTRY_JIT   = 360
OFF_AOT_EPOCH_P_JIT     = 368

# Impossible Spur64 Oop tag (valid Spur64 tags are ONLY 0=ptr, 1=Smi, 2=Char, 4=SFloat)
AOT_BAILOUT_SENTINEL = 7
AOT_MAX_DEPTH = 64

SPECIAL_NARGS: Dict[int, int] = {
    0: 1, 1: 1, 2: 1, 3: 1, 4: 1, 5: 1, 6: 1, 7: 1,
    8: 1, 9: 1, 10: 1, 11: 1, 12: 1, 13: 1, 14: 1, 15: 1,
    16: 1, 17: 2, 18: 0, 19: 0, 20: 1, 21: 0, 22: 1, 23: 0,
    24: 1, 25: 0, 26: 1, 27: 1, 28: 0, 29: 1, 30: 0, 31: 0,
}

TARGET_HEADERS = {
    ("x86_64", "linux"): (
        'target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"\n'
        'target triple = "x86_64-unknown-linux-gnu"'
    ),
    ("x86_64", "darwin"): (
        'target datalayout = "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"\n'
        'target triple = "x86_64-apple-macos11.0"'
    ),
    ("aarch64", "linux"): (
        'target datalayout = "e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128"\n'
        'target triple = "aarch64-unknown-linux-gnu"'
    ),
    ("aarch64", "darwin"): (
        'target datalayout = "e-m:o-i64:64-i128:128-n32:64-S128"\n'
        'target triple = "arm64-apple-macos11.0"'
    ),
    ("wasm64", "emscripten"): (
        'target datalayout = "e-m:e-p:64:64-p10:8:8-p20:8:8-i64:64-i128:128-f128:64-n32:64-S128-ni:1:10:20"\n'
        'target triple = "wasm64-unknown-emscripten"'
    ),
}


class AddrHelper:
    """Unified address abstraction for i32 (--address32 Wasm) and ptr (64-bit Wasm / Native)."""

    def __init__(self, address32: bool):
        self.a32 = address32
        self.ty = "i32" if address32 else "ptr"

    def to_ptr(self, out: List[str], tg: TempGen, a: str, const_off: int = 0) -> str:
        if self.a32:
            a64 = tg.next("z64_")
            p0 = tg.next("p0")
            out.append(f"  {a64} = zext i32 {a} to i64")
            out.append(f"  {p0} = inttoptr i64 {a64} to ptr")
            if const_off == 0:
                return p0
            p = tg.next("p")
            out.append(f"  {p} = getelementptr i8, ptr {p0}, i64 {const_off}")
            return p
        if const_off == 0:
            return a
        p = tg.next("p")
        out.append(f"  {p} = getelementptr i8, ptr {a}, i64 {const_off}")
        return p

    def ptr_to_addr(self, out: List[str], tg: TempGen, p: str) -> str:
        if self.a32:
            pi = tg.next("pi")
            a = tg.next("a32")
            out.append(f"  {pi} = ptrtoint ptr {p} to i64")
            out.append(f"  {a} = trunc i64 {pi} to i32")
            return a
        return p

    def oop_to_addr(self, out: List[str], tg: TempGen, oop: str) -> str:
        if self.a32:
            a = tg.next("oa")
            out.append(f"  {a} = trunc i64 {oop} to i32")
            return a
        p = tg.next("op")
        out.append(f"  {p} = inttoptr i64 {oop} to ptr")
        return p

    def add_const(self, out: List[str], tg: TempGen, a: str, delta: int) -> str:
        if delta == 0:
            return a
        r = tg.next("aa")
        if self.a32:
            out.append(f"  {r} = add i32 {a}, {delta}")
        else:
            out.append(f"  {r} = getelementptr i8, ptr {a}, i64 {delta}")
        return r

    def add_i64(self, out: List[str], tg: TempGen, a: str, d64: str) -> str:
        r = tg.next("a6_")
        if self.a32:
            d32 = tg.next("d32")
            out.append(f"  {d32} = trunc i64 {d64} to i32")
            out.append(f"  {r} = add i32 {a}, {d32}")
        else:
            out.append(f"  {r} = getelementptr i8, ptr {a}, i64 {d64}")
        return r

    def add_i32(self, out: List[str], tg: TempGen, a: str, d32: str, signed: bool = False) -> str:
        r = tg.next("a3_")
        if self.a32:
            out.append(f"  {r} = add i32 {a}, {d32}")
        else:
            d64 = tg.next("d64")
            op = "sext" if signed else "zext"
            out.append(f"  {d64} = {op} i32 {d32} to i64")
            out.append(f"  {r} = getelementptr i8, ptr {a}, i64 {d64}")
        return r

    def ld(self, out: List[str], tg: TempGen, ty: str, a: str, const_off: int, align: int, dst: Optional[str] = None) -> str:
        p = self.to_ptr(out, tg, a, const_off)
        r = dst or tg.next("ld")
        out.append(f"  {r} = load {ty}, ptr {p}, align {align}")
        return r

    def ld_addr(self, out: List[str], tg: TempGen, a: str, const_off: int, dst: Optional[str] = None) -> str:
        p = self.to_ptr(out, tg, a, const_off)
        r = dst or tg.next("lda")
        if self.a32:
            out.append(f"  {r} = load i32, ptr {p}, align 4")
        else:
            out.append(f"  {r} = load ptr, ptr {p}, align 8")
        return r

    def st(self, out: List[str], tg: TempGen, ty: str, val: str, a: str, const_off: int, align: int) -> None:
        p = self.to_ptr(out, tg, a, const_off)
        out.append(f"  store {ty} {val}, ptr {p}, align {align}")

    def st_addr(self, out: List[str], tg: TempGen, val_a: str, a: str, const_off: int) -> None:
        p = self.to_ptr(out, tg, a, const_off)
        if self.a32:
            v64 = tg.next("va64")
            out.append(f"  {v64} = zext i32 {val_a} to i64")
            out.append(f"  store i64 {v64}, ptr {p}, align 8")
        else:
            out.append(f"  store ptr {val_a}, ptr {p}, align 8")


class DecodedInsn:
    def __init__(
        self,
        pc: int,
        op: int,
        blen: int,
        ext_a: int,
        ext_b: int,
        has_ext_a: bool,
        has_ext_b: bool,
        raw_bytes: List[int],
    ):
        self.pc = pc
        self.op = op
        self.blen = blen
        self.ext_a = ext_a
        self.ext_b = ext_b
        self.has_ext_a = has_ext_a
        self.has_ext_b = has_ext_b
        self.raw_bytes = raw_bytes
        self.next_pc = pc + blen

    @property
    def is_jump_false(self) -> bool:
        return (192 <= self.op <= 199) or self.op == 239

    @property
    def is_jump_true(self) -> bool:
        return (184 <= self.op <= 191) or self.op == 238

    def cond_jump_target(self) -> int:
        if 184 <= self.op <= 199:
            return self.next_pc + (self.op & 7) + 1
        assert self.op in (238, 239)
        b = self.raw_bytes[-1]
        off = b + ((self.ext_b << 8) if self.has_ext_b else 0)
        return self.next_pc + off

    def uncond_jump_target(self) -> int:
        if 176 <= self.op <= 183:
            return self.next_pc + (self.op & 7) + 1
        assert self.op == 237
        b = self.raw_bytes[-1]
        off = b + ((self.ext_b << 8) if self.has_ext_b else 0)
        return self.next_pc + off


def decode_method_bytecodes(bc: List[int]) -> Tuple[List[DecodedInsn], Dict[int, DecodedInsn]]:
    n = len(bc)
    insns: List[DecodedInsn] = []
    by_pc: Dict[int, DecodedInsn] = {}
    pc = 0
    while pc < n:
        start_pc = pc
        ext_a = 0
        ext_b = 0
        has_ext_a = False
        has_ext_b = False
        while pc < n and bc[pc] in (224, 225):
            if bc[pc] == 224:
                ext_a = (ext_a << 8) | bc[pc + 1]
                has_ext_a = True
            else:
                b1 = bc[pc + 1]
                if not has_ext_b and b1 >= 128:
                    b1 -= 256
                ext_b = (ext_b << 8) + b1
                has_ext_b = True
            pc += 2
        op = bc[pc]
        if op < 224:
            blen = (pc - start_pc) + 1
        elif op < 248:
            blen = (pc - start_pc) + 2
        else:
            blen = (pc - start_pc) + 3
        ins = DecodedInsn(start_pc, op, blen, ext_a, ext_b, has_ext_a, has_ext_b, bc[start_pc : start_pc + blen])
        insns.append(ins)
        by_pc[start_pc] = ins
        pc = start_pc + blen
    return insns, by_pc


def compute_stack_depths(
    insns: List[DecodedInsn], by_pc: Dict[int, DecodedInsn], bc_len: int
) -> Tuple[Dict[int, int], int]:
    depth_at: Dict[int, int] = {0: 0}
    max_depth = 0
    work = [0]
    while work:
        cur = work.pop()
        ins = by_pc[cur]
        d = depth_at[cur]
        op = ins.op
        succs: List[int] = []
        if 0 <= op <= 83:
            d_out = d + 1
            succs = [ins.next_pc]
        elif 88 <= op <= 91:
            d_out = d
            succs = []
        elif op == 92:
            d_out = d - 1
            succs = []
        elif op == 95:
            d_out = d
            succs = [ins.next_pc]
        elif 96 <= op <= 127:
            na = SPECIAL_NARGS[op - 96]
            d_out = d - na
            succs = [ins.next_pc]
        elif 128 <= op <= 143:
            d_out = d
            succs = [ins.next_pc]
        elif 144 <= op <= 159:
            d_out = d - 1
            succs = [ins.next_pc]
        elif 160 <= op <= 175:
            d_out = d - 2
            succs = [ins.next_pc]
        elif 176 <= op <= 183 or op == 237:
            d_out = d
            succs = [ins.uncond_jump_target()]
        elif 184 <= op <= 199 or op in (238, 239):
            d_out = d - 1
            succs = [ins.next_pc, ins.cond_jump_target()]
        elif 200 <= op <= 216 or op in (240, 242, 253):
            d_out = d - 1
            succs = [ins.next_pc]
        elif op in (226, 227, 228, 229, 232, 233, 251):
            d_out = d + 1
            succs = [ins.next_pc]
        elif op == 231:
            n_arr = ins.raw_bytes[-1]
            k = n_arr & 127
            d_out = (d - k + 1) if n_arr > 127 else (d + 1)
            succs = [ins.next_pc]
        elif op in (234, 235):
            b = ins.raw_bytes[-1]
            na = (b & 7) + ((ins.ext_a & 31) * 8 if ins.has_ext_a else 0)
            d_out = d - na
            succs = [ins.next_pc]
        elif op in (243, 245, 252):
            d_out = d
            succs = [ins.next_pc]
        elif op == 249:
            b2 = ins.raw_bytes[-1]
            nc = b2 & 63
            pop_n = nc + (1 if (b2 & 128) else 0)
            d_out = d - pop_n + 1
            succs = [ins.next_pc]
        else:
            raise ValueError(f"Unsupported opcode {op} at pc {cur}")

        if d > max_depth:
            max_depth = d
        if d_out > max_depth:
            max_depth = d_out
        assert d_out >= 0, f"Negative stack depth at pc {cur} (op={op})"
        for s in succs:
            assert 0 <= s < bc_len, f"Out-of-bounds target {s} from pc {cur}"
            if s in depth_at:
                assert depth_at[s] == d_out, f"Stack depth mismatch at pc {s}: {depth_at[s]} vs {d_out}"
            else:
                depth_at[s] = d_out
                work.append(s)
    return depth_at, max_depth


def compute_temp_usage(insns: List[DecodedInsn], depth_at: Dict[int, int]) -> Tuple[Set[int], Set[int]]:
    """Return (read_temps, written_temps) across reachable instructions."""
    reads: Set[int] = set()
    writes: Set[int] = set()
    for ins in insns:
        if ins.pc not in depth_at:
            continue
        op = ins.op
        if 64 <= op <= 75:
            reads.add(op - 64)
        elif op == 229:
            reads.add(ins.raw_bytes[-1])
        elif 208 <= op <= 215:
            writes.add(op - 208)
        elif op in (242, 245):
            writes.add(ins.raw_bytes[-1])
        elif op in (251, 252, 253):
            reads.add(ins.raw_bytes[-1])
    return reads, writes


def temp_fp_offset(idx: int, num_args: int) -> int:
    """Exact StackInterpreter StackPage frame byte offset for temp/arg `idx`."""
    if idx < num_args:
        return 8 + (num_args - idx) * 8
    return -40 - (idx - num_args) * 8


def emit_shared_helpers(
    target: str,
    address32: bool,
    with_jit: bool,
) -> str:
    """Emit shared AOT send / closure / bailout helpers once per module."""
    ah = AddrHelper(address32)
    is_wasm = target == "wasm64"
    nw = "" if is_wasm else " nounwind"
    off_aot_epoch = OFF_AOT_EPOCH_P_JIT if with_jit else OFF_AOT_EPOCH_P_NOJIT
    out: List[str] = []

    def emit_load_vm(tg: TempGen, ty: str, off: int, dst: Optional[str] = None) -> str:
        p = tg.next("vmp")
        r = dst or tg.next("vmv")
        out.append(f"  {p} = getelementptr inbounds i8, ptr %vm, i64 {off}")
        out.append(f"  {r} = load {ty}, ptr {p}, align 8")
        return r

    # 1. Cold bailout wrappers (all push out_tos for State-1 helpers so Pass 1 ALWAYS resumes in State 0!)
    out.append(f"""
define internal void @llvmir_aot_bail_generic(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method) cold noinline{nw} {{
  call void @llvmir_rt_generic(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method)
  ret void
}}

define internal void @llvmir_aot_bail_marry_tc(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method) cold noinline{nw} {{
  call void @llvmir_rt_marry_this_context(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method)
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %osp = load ptr, ptr %p_sp, align 8
  %p_tos = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  %otos = load i64, ptr %p_tos, align 8
  %nsp = getelementptr inbounds i8, ptr %osp, i64 -8
  store i64 %otos, ptr %nsp, align 8
  store ptr %nsp, ptr %p_sp, align 8
  ret void
}}

define internal void @llvmir_aot_bail_marry_cl(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, i32 %nc) cold noinline{nw} {{
  call void @llvmir_rt_marry_for_closure(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, i32 %nc)
  ret void
}}

define internal void @llvmir_aot_bail_ctx_ivar(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, i32 %idx) cold noinline{nw} {{
  call void @llvmir_rt_context_ivar(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, i32 %idx)
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %osp = load ptr, ptr %p_sp, align 8
  %p_tos = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  %otos = load i64, ptr %p_tos, align 8
  %nsp = getelementptr inbounds i8, ptr %osp, i64 -8
  store i64 %otos, ptr %nsp, align 8
  store ptr %nsp, ptr %p_sp, align 8
  ret void
}}

; Mixed arithmetic / float comparison cold helper: stays in AOT if result returned without frame switch!
define internal i64 @llvmir_aot_arith_mixed(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method) cold noinline{nw} {{
  %p_ep = getelementptr inbounds i8, ptr %vm, i64 {off_aot_epoch}
  %ep = load ptr, ptr %p_ep, align 8
  %ep0 = load i64, ptr %ep, align 8
  %rc = call i32 @llvmir_rt_arith_mixed(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method)
  %is1 = icmp eq i32 %rc, 1
  br i1 %is1, label %chk_stay, label %bail
chk_stay:
  %p_ofp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %ofp = load ptr, ptr %p_ofp, align 8
  %same_fp = icmp eq ptr %ofp, %fp
  %ep1 = load i64, ptr %ep, align 8
  %same_ep = icmp eq i64 %ep0, %ep1
  %ok = and i1 %same_fp, %same_ep
  br i1 %ok, label %stay, label %bail_push
stay:
  %p_tos = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  %res = load i64, ptr %p_tos, align 8
  ret i64 %res
bail_push:
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %osp = load ptr, ptr %p_sp, align 8
  %p_tos2 = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  %otos = load i64, ptr %p_tos2, align 8
  %nsp = getelementptr inbounds i8, ptr %osp, i64 -8
  store i64 %otos, ptr %nsp, align 8
  store ptr %nsp, ptr %p_sp, align 8
  ret i64 {AOT_BAILOUT_SENTINEL}
bail:
  ret i64 {AOT_BAILOUT_SENTINEL}
}}

; BoxedFloat allocation cold helper: stays in AOT if fp/epoch unchanged!
define internal i64 @llvmir_aot_float_box(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, double %val) cold noinline{nw} {{
  %p_ep = getelementptr inbounds i8, ptr %vm, i64 {off_aot_epoch}
  %ep = load ptr, ptr %p_ep, align 8
  %ep0 = load i64, ptr %ep, align 8
  call void @llvmir_rt_float_box(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, double %val)
  %p_ofp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %ofp = load ptr, ptr %p_ofp, align 8
  %same_fp = icmp eq ptr %ofp, %fp
  %ep1 = load i64, ptr %ep, align 8
  %same_ep = icmp eq i64 %ep0, %ep1
  %ok = and i1 %same_fp, %same_ep
  br i1 %ok, label %stay, label %bail_push
stay:
  %p_tos = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  %res = load i64, ptr %p_tos, align 8
  ret i64 %res
bail_push:
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %osp = load ptr, ptr %p_sp, align 8
  %p_tos2 = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  %otos = load i64, ptr %p_tos2, align 8
  %nsp = getelementptr inbounds i8, ptr %osp, i64 -8
  store i64 %otos, ptr %nsp, align 8
  store ptr %nsp, ptr %p_sp, align 8
  ret i64 {AOT_BAILOUT_SENTINEL}
}}
""")

    # 2. Shared AOT Send Helper (@llvmir_aot_send_tag: 6-arg fast C ABI, zero stack-arg spills!)
    #    a_nargs_depth = (nargs << 8) | (depth & 255); a_super_tag = 0 for normal send, >0 for super send
    tg = TempGen("as_")
    out.append(
        f"define internal i64 @llvmir_aot_send_tag(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %sel, i64 %meta) noinline{nw} {{"
    )
    out.append("entry:")
    out.extend([
        "  %depth64 = and i64 %meta, 255",
        "  %depth = trunc i64 %depth64 to i32",
        "  %na0 = lshr i64 %meta, 8",
        "  %na64 = and i64 %na0, 255",
        "  %nargs = trunc i64 %na64 to i32",
        "  %sup0 = lshr i64 %meta, 16",
        "  %sup32 = trunc i64 %sup0 to i32",
        "  %cm_p = getelementptr inbounds i8, ptr %fp, i64 -8",
        "  %method = load i64, ptr %cm_p, align 8",
        "  %rp = getelementptr inbounds i64, ptr %sp, i64 %na64",
        "  %rcvr = load i64, ptr %rp, align 8",
        "  %is_sup = icmp ne i32 %sup32, 0",
        "  br i1 %is_sup, label %have_tag, label %chk_imm, !prof !1",
        "chk_imm:",
        "  %t0 = and i64 %rcvr, 7",
        "  %t0_32 = trunc i64 %t0 to i32",
        "  %is_imm = icmp ne i32 %t0_32, 0",
        "  br i1 %is_imm, label %have_tag, label %ld_cls",
        "ld_cls:",
    ])
    st_ra = ah.oop_to_addr(out, tg, "%rcvr")
    st_rh = ah.ld(out, tg, "i32", st_ra, 0, 4)
    out.extend([
        f"  %rci = and i32 {st_rh}, 4194303",
        "  br label %have_tag",
        "have_tag:",
        "  %ctag = phi i32 [ %sup32, %entry ], [ %t0_32, %chk_imm ], [ %rci, %ld_cls ]",
    ])
    vm_mc_p = emit_load_vm(tg, "ptr", OFF_MC)
    vm_mc = ah.ptr_to_addr(out, tg, vm_mc_p)
    out.extend([
        "  %sel32 = trunc i64 %sel to i32",
        "  %tsh = shl i32 %ctag, 3",
        "  %h = xor i32 %sel32, %tsh",
        "  %tag64 = zext i32 %ctag to i64",
    ])
    probe_es = []
    for p_idx in range(3):
        h_v = "%h" if p_idx == 0 else f"%h{p_idx}"
        if p_idx > 0:
            out.append(f"  {h_v} = lshr i32 %h, {p_idx}")
        out.append(f"  %m{p_idx} = and i32 {h_v}, 32760")
        out.append(f"  %o{p_idx} = shl nuw nsw i32 %m{p_idx}, 3")
        e_a = ah.add_i32(out, tg, vm_mc, f"%o{p_idx}")
        probe_es.append(e_a)
        s_v = ah.ld(out, tg, "i64", e_a, 8, 8)
        c_v = ah.ld(out, tg, "i64", e_a, 16, 8)
        out.append(f"  %ms{p_idx} = icmp eq i64 {s_v}, %sel")
        out.append(f"  %mc{p_idx} = icmp eq i64 {c_v}, %tag64")
        out.append(f"  %hit{p_idx} = and i1 %ms{p_idx}, %mc{p_idx}")
        nxt = f"probe{p_idx + 1}" if p_idx < 2 else "miss"
        prof = ", !prof !0" if p_idx == 0 else ""
        out.append(f"  br i1 %hit{p_idx}, label %hit, label %{nxt}{prof}")
        if p_idx < 2:
            out.append(f"probe{p_idx + 1}:")

    # Cache miss -> call C helper llvmir_rt_aot_send_miss (returns 1=prim or AOT ok in out_tos, 0=bailout)
    out.extend([
        "miss:",
        "  %sm_rc = call i32 @llvmir_rt_aot_send_miss(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, i64 %sel, i32 %ctag, i32 %nargs, i32 %depth)",
        "  %sm_is1 = icmp eq i32 %sm_rc, 1",
        "  br i1 %sm_is1, label %sm_ret_tos, label %bail",
        "sm_ret_tos:",
        f"  %sm_tp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}",
        "  %sm_tv = load i64, ptr %sm_tp, align 8",
        "  ret i64 %sm_tv",
        "hit:",
        f"  %ent = phi {ah.ty} [ {probe_es[0]}, %have_tag ], [ {probe_es[1]}, %probe1 ], [ {probe_es[2]}, %probe2 ]",
    ])
    pf_v = ah.ld(out, tg, "i64", "%ent", 32, 8)
    out.extend([
        f"  %is_pure = icmp eq i64 {pf_v}, 0",
        "  br i1 %is_pure, label %pure_method, label %check_quick, !prof !0",
        # Pure Smalltalk method: check if callee is AOT & depth < AOT_MAX_DEPTH
        "pure_method:",
    ])
    nn_v = ah.ld(out, tg, "i32", "%ent", 44, 4)
    out.extend([
        f"  %nn_bad = icmp eq i32 {nn_v}, 255",
        f"  %too_deep = icmp uge i32 %depth, {AOT_MAX_DEPTH}",
        "  %cant_aot0 = or i1 %nn_bad, %too_deep",
        "  br i1 %cant_aot0, label %exec_bail, label %chk_aot_fn, !prof !1",
        "chk_aot_fn:",
    ])
    if with_jit:
        # With Pass 2 JIT enabled, methodCache[+52] (hitCount) < -1 (0x80000000 | aidx)
        # marks Pass 3 AOT index (whereas -1 means Pass 2 JIT declined)!
        hc_v = ah.ld(out, tg, "i32", "%ent", 52, 4)
        out.extend([
            f"  %is_aot = icmp slt i32 {hc_v}, -1",
            "  br i1 %is_aot, label %load_aot_tbl, label %exec_bail, !prof !0",
            "load_aot_tbl:",
            f"  %aidx = and i32 {hc_v}, 2147483647",
            "  %aidx64 = zext i32 %aidx to i64",
            "  %afn_p = getelementptr inbounds %struct.LLVMIRAotEntry, ptr @llvmir_aot_table, i64 %aidx64, i32 5",
            "  %aot_fn = load ptr, ptr %afn_p, align 8",
            "  br label %push_aot_frame",
        ])
    else:
        aot_fn = ah.ld(out, tg, "ptr", "%ent", 56, 8, dst="%aot_fn")
        out.extend([
            "  %has_aot = icmp ne ptr %aot_fn, null",
            "  br i1 %has_aot, label %push_aot_frame, label %exec_bail, !prof !0",
        ])

    # Push exact real StackInterpreter StackPage frame for AOT callee!
    out.append("push_aot_frame:")
    nm_v = ah.ld(out, tg, "i64", "%ent", 24, 8)
    ipo_v = ah.ld(out, tg, "i32", "%ent", 40, 4)
    fl_v = ah.ld(out, tg, "i32", "%ent", 48, 4)
    nil_v = emit_load_vm(tg, "i64", OFF_NIL)
    out.extend([
        f"  %fl64 = zext i32 {fl_v} to i64",
        "  %sp1 = getelementptr inbounds i8, ptr %sp, i64 -48",
        "  %f40 = getelementptr inbounds i8, ptr %sp1, i64 40",
        "  store ptr %ip, ptr %f40, align 8",
        "  %f32 = getelementptr inbounds i8, ptr %sp1, i64 32",
        "  store ptr %fp, ptr %f32, align 8",
        "  %f24 = getelementptr inbounds i8, ptr %sp1, i64 24",
        f"  store i64 {nm_v}, ptr %f24, align 8",
        "  %f16 = getelementptr inbounds i8, ptr %sp1, i64 16",
        f"  store i64 {nil_v}, ptr %f16, align 8",
        "  %f8 = getelementptr inbounds i8, ptr %sp1, i64 8",
        "  store i64 %fl64, ptr %f8, align 8",
        "  store i64 %rcvr, ptr %sp1, align 8",
        f"  %has_nn = icmp ne i32 {nn_v}, 0",
        "  br i1 %has_nn, label %nn_loop, label %nn_done, !prof !1",
        "nn_loop:",
        f"  %nni = phi i32 [ {nn_v}, %push_aot_frame ], [ %nni_dec, %nn_loop ]",
        "  %nnsp = phi ptr [ %sp1, %push_aot_frame ], [ %nnsp1, %nn_loop ]",
        "  %nnsp1 = getelementptr inbounds i64, ptr %nnsp, i64 -1",
        f"  store i64 {nil_v}, ptr %nnsp1, align 8",
        "  %nni_dec = add i32 %nni, -1",
        "  %nn_more = icmp ne i32 %nni_dec, 0",
        "  br i1 %nn_more, label %nn_loop, label %nn_done",
        "nn_done:",
        "  %sp2 = phi ptr [ %sp1, %push_aot_frame ], [ %nnsp1, %nn_loop ]",
    ])
    limp_v = emit_load_vm(tg, "ptr", OFF_STACK_LIM_P)
    if is_wasm:
        out.extend([
            "  %hbc = load i32, ptr @ioHeartbeatPollCountdown, align 4",
            "  %hbd = sub nsw i32 %hbc, 1",
            "  store i32 %hbd, ptr @ioHeartbeatPollCountdown, align 4",
            "  %hbdue = icmp slt i32 %hbd, 0",
            f"  %lim = load ptr, ptr {limp_v}, align 8",
            "  %ovf = icmp ult ptr %sp2, %lim",
            "  %need_ovf = or i1 %hbdue, %ovf",
        ])
    else:
        out.extend([
            f"  %lim = load volatile ptr, ptr {limp_v}, align 8",
            "  %need_ovf = icmp ult ptr %sp2, %lim",
        ])
    out.extend([
        "  br i1 %need_ovf, label %do_ovf, label %call_aot, !prof !1",
        "do_ovf:",
        f"  %nmp = inttoptr i64 {nm_v} to ptr",
        f"  %ipo64 = zext i32 {ipo_v} to i64",
        "  %nip = getelementptr inbounds i8, ptr %nmp, i64 %ipo64",
        f"  call void @llvmir_rt_overflow(ptr %vm, ptr %nip, ptr %sp2, ptr %f32, i64 {nm_v})",
        f"  ret i64 {AOT_BAILOUT_SENTINEL}",
        "call_aot:",
        "  %ndepth = add nuw nsw i32 %depth, 1",
        f"  %ares = call i64 %aot_fn(ptr %vm, ptr %sp2, ptr %f32, i64 {nm_v}, i32 %ndepth)",
        "  ret i64 %ares",
        # Non-AOT pure Smalltalk callee -> activate via llvmir_rt_exec_method and bail out
        "exec_bail:",
    ])
    ent_ptr = ah.to_ptr(out, tg, "%ent", 0)
    out.extend([
        f"  call void @llvmir_rt_exec_method(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, ptr {ent_ptr}, i32 %nargs)",
        f"  ret i64 {AOT_BAILOUT_SENTINEL}",
        # Quick primitives (256..519: ^self, true, false, nil, -1..2, ^ivarN)
        "check_quick:",
        f"  %is_q = icmp ule i64 {pf_v}, 519",
        "  br i1 %is_q, label %do_quick, label %hot_prim",
        "do_quick:",
        f"  %q_iv = icmp uge i64 {pf_v}, 264",
        "  br i1 %q_iv, label %q_ldiv, label %q_const, !prof !0",
        "q_ldiv:",
        f"  %qidx = sub nsw i64 {pf_v}, 264",
        "  %qoff = shl nuw nsw i64 %qidx, 3",
    ])
    qra = ah.oop_to_addr(out, tg, "%rcvr")
    qp0 = ah.add_i64(out, tg, qra, "%qoff")
    qval = ah.ld(out, tg, "i64", qp0, 8, 8)
    out.extend([
        f"  ret i64 {qval}",
        "q_const:",
        f"  %q256 = icmp eq i64 {pf_v}, 256",
        f"  %q257 = icmp eq i64 {pf_v}, 257",
        f"  %q258 = icmp eq i64 {pf_v}, 258",
        f"  %q259 = icmp eq i64 {pf_v}, 259",
    ])
    qt_v = emit_load_vm(tg, "i64", OFF_TRUE)
    qf_v = emit_load_vm(tg, "i64", OFF_FALSE)
    qn_v = emit_load_vm(tg, "i64", OFF_NIL)
    out.extend([
        f"  %qs0 = sub nsw i64 {pf_v}, 261",
        "  %qs1 = shl nsw i64 %qs0, 3",
        "  %qs = or i64 %qs1, 1",
        f"  %qv3 = select i1 %q259, i64 {qn_v}, i64 %qs",
        f"  %qv2 = select i1 %q258, i64 {qf_v}, i64 %qv3",
        f"  %qv1 = select i1 %q257, i64 {qt_v}, i64 %qv2",
        "  %qv0 = select i1 %q256, i64 %rcvr, i64 %qv1",
        "  ret i64 %qv0",
        # Hot inline primitives: primitiveClass, primitiveIdentical, primitiveNew (Eden bump)
        "hot_prim:",
    ])
    hp_t_v = emit_load_vm(tg, "i64", OFF_TRUE)
    hp_f_v = emit_load_vm(tg, "i64", OFF_FALSE)
    hp_n_v = emit_load_vm(tg, "i64", OFF_NIL)
    # 1) primitiveClass (0 args)
    pcls_v = emit_load_vm(tg, "i64", OFF_PRIM_CLASS)
    out.extend([
        f"  %is_pcls0 = icmp eq i64 {pf_v}, {pcls_v}",
        "  %is_ac0 = icmp eq i32 %nargs, 0",
        "  %is_pcls = and i1 %is_pcls0, %is_ac0",
        "  br i1 %is_pcls, label %do_pcls, label %chk_pident",
        "do_pcls:",
        "  %rtag0 = and i64 %rcvr, 7",
        "  %rtag_imm = icmp ne i64 %rtag0, 0",
        "  br i1 %rtag_imm, label %pcls_have, label %pcls_ld",
        "pcls_ld:",
    ])
    pc_ra = ah.oop_to_addr(out, tg, "%rcvr")
    pc_rh = ah.ld(out, tg, "i32", pc_ra, 0, 4)
    out.extend([
        f"  %pc_rci = and i32 {pc_rh}, 4194303",
        "  %pc_rci64 = zext i32 %pc_rci to i64",
        "  br label %pcls_have",
        "pcls_have:",
        "  %pc_rtag = phi i64 [ %rtag0, %do_pcls ], [ %pc_rci64, %pcls_ld ]",
        "  %pc_fwd = icmp eq i64 %pc_rtag, 8",
        "  br i1 %pc_fwd, label %c_prim, label %pcls_lookup, !prof !1",
        "pcls_lookup:",
    ])
    hr_v = emit_load_vm(tg, "i64", OFF_HIDDEN_ROOTS)
    hra = ah.oop_to_addr(out, tg, hr_v)
    out.extend([
        "  %pc_maj = lshr i64 %pc_rtag, 10",
        "  %pc_maj8 = shl nuw nsw i64 %pc_maj, 3",
    ])
    pgp0 = ah.add_i64(out, tg, hra, "%pc_maj8")
    pg_oop = ah.ld(out, tg, "i64", pgp0, 8, 8)
    pga = ah.oop_to_addr(out, tg, pg_oop)
    out.extend([
        "  %pc_min = and i64 %pc_rtag, 1023",
        "  %pc_min8 = shl nuw nsw i64 %pc_min, 3",
    ])
    cp0 = ah.add_i64(out, tg, pga, "%pc_min8")
    clso = ah.ld(out, tg, "i64", cp0, 8, 8)
    out.extend([
        f"  ret i64 {clso}",
        # 2) primitiveIdentical (1 arg)
        "chk_pident:",
    ])
    pid_v = emit_load_vm(tg, "i64", OFF_PRIM_IDENT)
    out.extend([
        f"  %is_pid0 = icmp eq i64 {pf_v}, {pid_v}",
        "  %is_ac1 = icmp eq i32 %nargs, 1",
        "  %is_pid = and i1 %is_pid0, %is_ac1",
        "  br i1 %is_pid, label %do_pident, label %chk_pnew",
        "do_pident:",
        "  %id_a0 = load i64, ptr %sp, align 8",
        "  %id_at = and i64 %id_a0, 7",
        "  %id_aptr = icmp eq i64 %id_at, 0",
        "  br i1 %id_aptr, label %id_fwd, label %id_ok",
        "id_fwd:",
    ])
    ida_a = ah.oop_to_addr(out, tg, "%id_a0")
    ida_h = ah.ld(out, tg, "i32", ida_a, 0, 4)
    out.extend([
        f"  %id_af = and i32 {ida_h}, 4194295",
        "  %id_afwd = icmp eq i32 %id_af, 0",
        "  br i1 %id_afwd, label %c_prim, label %id_ok, !prof !1",
        "id_ok:",
        "  %id_eq = icmp eq i64 %id_a0, %rcvr",
        f"  %id_res = select i1 %id_eq, i64 {hp_t_v}, i64 {hp_f_v}",
        "  ret i64 %id_res",
        # 3) primitiveNew (0 args, Eden fast bump with classTable check)
        "chk_pnew:",
    ])
    pnew_v = emit_load_vm(tg, "i64", OFF_PRIM_NEW)
    out.extend([
        f"  %is_pn0 = icmp eq i64 {pf_v}, {pnew_v}",
        "  %pn_rt = and i64 %rcvr, 7",
        "  %pn_rptr = icmp eq i64 %pn_rt, 0",
        "  %is_pn1 = and i1 %is_pn0, %is_ac0",
        "  %is_pn = and i1 %is_pn1, %pn_rptr",
        "  br i1 %is_pn, label %try_pnew, label %c_prim",
        "try_pnew:",
    ])
    pn_ra = ah.oop_to_addr(out, tg, "%rcvr")
    pn_rh = ah.ld(out, tg, "i32", pn_ra, 0, 4)
    pn_ns = ah.ld(out, tg, "i8", pn_ra, 7, 1)
    out.extend([
        f"  %pn_f0 = lshr i32 {pn_rh}, 24",
        "  %pn_f = and i32 %pn_f0, 31",
        "  %pn_fp = icmp ule i32 %pn_f, 5",
        f"  %pn_nso = icmp ugt i8 {pn_ns}, 2",
        "  %pn_ok0 = and i1 %pn_fp, %pn_nso",
        "  br i1 %pn_ok0, label %try_pnew2, label %c_prim, !prof !0",
        "try_pnew2:",
    ])
    pn_spec = ah.ld(out, tg, "i64", pn_ra, 24, 8)
    pn_cir = ah.ld(out, tg, "i32", pn_ra, 4, 4)
    out.extend([
        f"  %pn_st = and i64 {pn_spec}, 7",
        "  %pn_ssmi = icmp eq i64 %pn_st, 1",
        f"  %pn_ci = and i32 {pn_cir}, 4194303",
        "  %pn_cinz = icmp ne i32 %pn_ci, 0",
        f"  %pn_sf0 = lshr i64 {pn_spec}, 19",
        "  %pn_sf = and i64 %pn_sf0, 31",
        "  %pn_sfok = icmp ule i64 %pn_sf, 1",
        f"  %pn_nf0 = lshr i64 {pn_spec}, 3",
        "  %pn_nf = and i64 %pn_nf0, 65535",
        "  %pn_nsm = icmp ult i64 %pn_nf, 64",
        "  %pn_sfnz = icmp ne i64 %pn_sf, 0",
        "  %pn_nfnz = icmp ne i64 %pn_nf, 0",
        "  %pn_scons = icmp eq i1 %pn_sfnz, %pn_nfnz",
        "  %pn_ok1 = and i1 %pn_ssmi, %pn_cinz",
        "  %pn_ok2 = and i1 %pn_sfok, %pn_nsm",
        "  %pn_ok3 = and i1 %pn_ok1, %pn_ok2",
        "  %pn_ok = and i1 %pn_ok3, %pn_scons",
        "  br i1 %pn_ok, label %pnew_cls, label %c_prim, !prof !0",
        "pnew_cls:",
    ])
    nhr_v = emit_load_vm(tg, "i64", OFF_HIDDEN_ROOTS)
    nhra = ah.oop_to_addr(out, tg, nhr_v)
    out.extend([
        "  %pn_ci64 = zext i32 %pn_ci to i64",
        "  %pn_maj = lshr i64 %pn_ci64, 10",
        "  %pn_maj8 = shl nuw nsw i64 %pn_maj, 3",
    ])
    npg0 = ah.add_i64(out, tg, nhra, "%pn_maj8")
    npg = ah.ld(out, tg, "i64", npg0, 8, 8)
    out.extend([
        f"  %pn_pgok = icmp ne i64 {npg}, {hp_n_v}",
        "  br i1 %pn_pgok, label %pnew_cls2, label %c_prim, !prof !0",
        "pnew_cls2:",
    ])
    npga = ah.oop_to_addr(out, tg, npg)
    out.extend([
        "  %pn_min = and i64 %pn_ci64, 1023",
        "  %pn_min8 = shl nuw nsw i64 %pn_min, 3",
    ])
    ncp0 = ah.add_i64(out, tg, npga, "%pn_min8")
    ncls = ah.ld(out, tg, "i64", ncp0, 8, 8)
    fsp_v = emit_load_vm(tg, "ptr", OFF_FREE_START_P)
    stp_v = emit_load_vm(tg, "ptr", OFF_SCAV_THR_P)
    out.extend([
        f"  %pn_m = icmp eq i64 {ncls}, %rcvr",
        "  br i1 %pn_m, label %pnew_alloc, label %c_prim, !prof !0",
        "pnew_alloc:",
        "  %pn_nnz = icmp ne i64 %pn_nf, 0",
        "  %pn_nal = select i1 %pn_nnz, i64 %pn_nf, i64 1",
        "  %pn_nby0 = shl nuw nsw i64 %pn_nal, 3",
        "  %pn_nby = add nuw nsw i64 %pn_nby0, 8",
        f"  %pn_fs = load i64, ptr {fsp_v}, align 8",
        f"  %pn_sthr = load i64, ptr {stp_v}, align 8",
        "  %pn_nfs = add i64 %pn_fs, %pn_nby",
        "  %pn_fits = icmp ule i64 %pn_nfs, %pn_sthr",
        "  br i1 %pn_fits, label %pnew_do, label %c_prim, !prof !0",
        "pnew_do:",
        f"  store i64 %pn_nfs, ptr {fsp_v}, align 8",
        "  %pn_h0 = shl i64 %pn_nf, 56",
        "  %pn_h1 = shl i64 %pn_sf, 24",
        "  %pn_h2 = or i64 %pn_h0, %pn_h1",
        "  %pn_hdr = or i64 %pn_h2, %pn_ci64",
    ])
    obja = ah.oop_to_addr(out, tg, "%pn_fs")
    ah.st(out, tg, "i64", "%pn_hdr", obja, 0, 8)
    out.extend([
        "  br i1 %pn_nnz, label %pnew_zero, label %pnew_done",
        "pnew_zero:",
        "  %pzi = phi i64 [ 0, %pnew_do ], [ %pzi1, %pnew_zero ]",
        "  %pzo = shl nuw nsw i64 %pzi, 3",
    ])
    pzp = ah.add_i64(out, tg, obja, "%pzo")
    ah.st(out, tg, "i64", hp_n_v, pzp, 8, 8)
    out.extend([
        "  %pzi1 = add nuw nsw i64 %pzi, 1",
        "  %pzdone = icmp eq i64 %pzi1, %pn_nf",
        "  br i1 %pzdone, label %pnew_done, label %pnew_zero",
        "pnew_done:",
        "  ret i64 %pn_fs",
        # General C primitive -> call llvmir_rt_aot_prim (returns 1=stay with result in out_tos, 0=bail)
        "c_prim:",
    ])
    ent_ptr2 = ah.to_ptr(out, tg, "%ent", 0)
    out.extend([
        f"  %cp_rc = call i32 @llvmir_rt_aot_prim(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, ptr {ent_ptr2}, i32 %nargs)",
        "  %cp_ok = icmp ne i32 %cp_rc, 0",
        "  br i1 %cp_ok, label %cp_stay, label %bail, !prof !0",
        "cp_stay:",
        f"  %cp_tp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}",
        "  %cp_tv = load i64, ptr %cp_tp, align 8",
        "  ret i64 %cp_tv",
        "bail:",
        f"  ret i64 {AOT_BAILOUT_SENTINEL}",
        "}",
    ])

    # Ultra-fast 6-arg register-only 0-arg send helper (100% in x86-64/AArch64 regs, zero stack args!)
    tg0 = TempGen("as0_")
    out.extend([
        "",
        f"define internal i64 @llvmir_aot_send_0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %sel, i32 %depth) noinline{nw} {{",
        "entry:",
        "  %rcvr = load i64, ptr %sp, align 8",
        "  %t0 = and i64 %rcvr, 7",
        "  %t0_32 = trunc i64 %t0 to i32",
        "  %is_imm = icmp ne i32 %t0_32, 0",
        "  br i1 %is_imm, label %probe0, label %ld_cls, !prof !0",
        "ld_cls:",
    ])
    ra0 = ah.oop_to_addr(out, tg0, "%rcvr")
    rh0 = ah.ld(out, tg0, "i32", ra0, 0, 4)
    out.extend([
        f"  %rci = and i32 {rh0}, 4194303",
        "  br label %probe0",
        "probe0:",
        "  %ctag = phi i32 [ %t0_32, %entry ], [ %rci, %ld_cls ]",
    ])
    mc0_p = emit_load_vm(tg0, "ptr", OFF_MC)
    mc0 = ah.ptr_to_addr(out, tg0, mc0_p)
    out.extend([
        "  %sel32 = trunc i64 %sel to i32",
        "  %tsh = shl i32 %ctag, 3",
        "  %h = xor i32 %sel32, %tsh",
        "  %m0 = and i32 %h, 32760",
        "  %o0 = shl nuw nsw i32 %m0, 3",
        "  %tag64 = zext i32 %ctag to i64",
    ])
    e0_a = ah.add_i32(out, tg0, mc0, "%o0")
    s0_v = ah.ld(out, tg0, "i64", e0_a, 8, 8)
    c0_v = ah.ld(out, tg0, "i64", e0_a, 16, 8)
    out.extend([
        f"  %ms0 = icmp eq i64 {s0_v}, %sel",
        f"  %mc0_ok = icmp eq i64 {c0_v}, %tag64",
        "  %hit0 = and i1 %ms0, %mc0_ok",
        "  br i1 %hit0, label %chk_fast, label %slow, !prof !0",
        "chk_fast:",
    ])
    pf0_v = ah.ld(out, tg0, "i64", e0_a, 32, 8)
    out.extend([
        f"  %is_pure = icmp eq i64 {pf0_v}, 0",
        "  br i1 %is_pure, label %chk_pure0, label %chk_q0, !prof !0",
        "chk_q0:",
        f"  %is_q0 = icmp ule i64 {pf0_v}, 519",
        "  br i1 %is_q0, label %do_q0, label %slow, !prof !0",
        "do_q0:",
        f"  %q0_iv = icmp uge i64 {pf0_v}, 264",
        "  br i1 %q0_iv, label %q0_ldiv, label %q0_const, !prof !0",
        "q0_ldiv:",
        f"  %q0_idx = sub nsw i64 {pf0_v}, 264",
        "  %q0_off = shl nuw nsw i64 %q0_idx, 3",
    ])
    q0_ra = ah.oop_to_addr(out, tg0, "%rcvr")
    q0_p0 = ah.add_i64(out, tg0, q0_ra, "%q0_off")
    q0_val = ah.ld(out, tg0, "i64", q0_p0, 8, 8)
    out.extend([
        f"  ret i64 {q0_val}",
        "q0_const:",
        f"  %q0_256 = icmp eq i64 {pf0_v}, 256",
        f"  %q0_257 = icmp eq i64 {pf0_v}, 257",
        f"  %q0_258 = icmp eq i64 {pf0_v}, 258",
        f"  %q0_259 = icmp eq i64 {pf0_v}, 259",
    ])
    q0_t = emit_load_vm(tg0, "i64", OFF_TRUE)
    q0_f = emit_load_vm(tg0, "i64", OFF_FALSE)
    q0_n = emit_load_vm(tg0, "i64", OFF_NIL)
    out.extend([
        f"  %q0_s0 = sub nsw i64 {pf0_v}, 261",
        "  %q0_s1 = shl nsw i64 %q0_s0, 3",
        "  %q0_s = or i64 %q0_s1, 1",
        f"  %q0_v3 = select i1 %q0_259, i64 {q0_n}, i64 %q0_s",
        f"  %q0_v2 = select i1 %q0_258, i64 {q0_f}, i64 %q0_v3",
        f"  %q0_v1 = select i1 %q0_257, i64 {q0_t}, i64 %q0_v2",
        "  %q0_v0 = select i1 %q0_256, i64 %rcvr, i64 %q0_v1",
        "  ret i64 %q0_v0",
        "chk_pure0:",
    ])
    nn0_v = ah.ld(out, tg0, "i32", e0_a, 44, 4)
    out.extend([
        f"  %is_nn0 = icmp eq i32 {nn0_v}, 0",
        f"  %ok_dep = icmp ult i32 %depth, {AOT_MAX_DEPTH}",
        "  %ok2 = and i1 %is_nn0, %ok_dep",
        "  br i1 %ok2, label %chk_fn, label %slow, !prof !0",
        "chk_fn:",
    ])
    if with_jit:
        hc0_v = ah.ld(out, tg0, "i32", e0_a, 52, 4)
        out.extend([
            f"  %is_aot0 = icmp slt i32 {hc0_v}, -1",
            "  br i1 %is_aot0, label %ld_fn0, label %slow, !prof !0",
            "ld_fn0:",
            f"  %aidx0 = and i32 {hc0_v}, 2147483647",
            "  %aidx0_64 = zext i32 %aidx0 to i64",
            "  %afn0_p = getelementptr inbounds %struct.LLVMIRAotEntry, ptr @llvmir_aot_table, i64 %aidx0_64, i32 5",
            "  %aot_fn0 = load ptr, ptr %afn0_p, align 8",
            "  br label %push_fast",
        ])
    else:
        ah.ld(out, tg0, "ptr", e0_a, 56, 8, dst="%aot_fn0")
        out.extend([
            "  %has_fn0 = icmp ne ptr %aot_fn0, null",
            "  br i1 %has_fn0, label %push_fast, label %slow, !prof !0",
        ])
    out.append("push_fast:")
    nm0_v = ah.ld(out, tg0, "i64", e0_a, 24, 8)
    nil0_v = emit_load_vm(tg0, "i64", OFF_NIL)
    limp0_v = emit_load_vm(tg0, "ptr", OFF_STACK_LIM_P)
    out.extend([
        "  %sp1 = getelementptr inbounds i8, ptr %sp, i64 -48",
        "  %f40 = getelementptr inbounds i8, ptr %sp1, i64 40",
        "  store ptr %ip, ptr %f40, align 8",
        "  %f32 = getelementptr inbounds i8, ptr %sp1, i64 32",
        "  store ptr %fp, ptr %f32, align 8",
        "  %f24 = getelementptr inbounds i8, ptr %sp1, i64 24",
        f"  store i64 {nm0_v}, ptr %f24, align 8",
        "  %f16 = getelementptr inbounds i8, ptr %sp1, i64 16",
        f"  store i64 {nil0_v}, ptr %f16, align 8",
        "  %f8 = getelementptr inbounds i8, ptr %sp1, i64 8",
        "  store i64 1, ptr %f8, align 8",
        "  store i64 %rcvr, ptr %sp1, align 8",
    ])
    if is_wasm:
        out.extend([
            "  %hbc0 = load i32, ptr @ioHeartbeatPollCountdown, align 4",
            "  %hbd0 = sub nsw i32 %hbc0, 1",
            "  store i32 %hbd0, ptr @ioHeartbeatPollCountdown, align 4",
            "  %hbdue0 = icmp slt i32 %hbd0, 0",
            f"  %lim0 = load ptr, ptr {limp0_v}, align 8",
            "  %ovf0 = icmp ult ptr %sp1, %lim0",
            "  %need_ovf0 = or i1 %hbdue0, %ovf0",
        ])
    else:
        out.extend([
            f"  %lim0 = load volatile ptr, ptr {limp0_v}, align 8",
            "  %need_ovf0 = icmp ult ptr %sp1, %lim0",
        ])
    out.extend([
        "  br i1 %need_ovf0, label %ovf_fast, label %go_fast, !prof !1",
        "go_fast:",
        "  %ndep0 = add nuw nsw i32 %depth, 1",
        f"  %res0 = tail call i64 %aot_fn0(ptr %vm, ptr %sp1, ptr %f32, i64 {nm0_v}, i32 %ndep0)",
        "  ret i64 %res0",
        "ovf_fast:",
    ])
    ipo0_v = ah.ld(out, tg0, "i32", e0_a, 40, 4)
    out.extend([
        f"  %nmp0 = inttoptr i64 {nm0_v} to ptr",
        f"  %ipo0_64 = zext i32 {ipo0_v} to i64",
        "  %nip0 = getelementptr inbounds i8, ptr %nmp0, i64 %ipo0_64",
        f"  call void @llvmir_rt_overflow(ptr %vm, ptr %nip0, ptr %sp1, ptr %f32, i64 {nm0_v})",
        f"  ret i64 {AOT_BAILOUT_SENTINEL}",
        "slow:",
        "  %dep64 = zext i32 %depth to i64",
        "  %sres = tail call i64 @llvmir_aot_send_tag(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %sel, i64 %dep64)",
        "  ret i64 %sres",
        "}",
    ])

    # Wrapper @llvmir_aot_closure_val (6 args -> tail-calls @llvmir_aot_send_tag!)
    tg2 = TempGen("asd_")
    out.extend([
        "",
        f"define internal i64 @llvmir_aot_closure_val(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i32 %nargs, i32 %depth){nw} {{",
        "entry:",
        f"  %splp = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPL_SELS}",
        "  %spl = load i64, ptr %splp, align 8",
        "  %is1 = icmp ne i32 %nargs, 0",
        "  %soff = select i1 %is1, i64 424, i64 408",
    ])
    spla = ah.oop_to_addr(out, tg2, "%spl")
    selp = ah.add_i64(out, tg2, spla, "%soff")
    sel_cl = ah.ld(out, tg2, "i64", selp, 0, 8)
    out.extend([
        "  %na64 = zext i32 %nargs to i64",
        "  %na_sh = shl nuw nsw i64 %na64, 8",
        "  %d64 = zext i32 %depth to i64",
        "  %meta = or i64 %na_sh, %d64",
        f"  %res = tail call i64 @llvmir_aot_send_tag(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 {sel_cl}, i64 %meta)",
        "  ret i64 %res",
        "}",
    ])
    return "\n".join(out)


def lower_method_aot(
    m: dict,
    funcs: Dict[str, CanonicalFunc],
    prof_map: Dict[str, str],
    target: str,
    address32: bool,
    with_jit: bool,
) -> Tuple[str, bool]:
    """Lower a single Pharo SistaV1 CompiledMethod from canonical.ll to whole-method LLVM IR."""
    ah = AddrHelper(address32)
    is_wasm = target == "wasm64"
    nw = "" if is_wasm else " nounwind"
    mid = m["id"]
    header_oop = int(m["header_oop"], 16)
    num_args = int(m["num_args"])
    num_temps = int(m["num_temps"])
    bc_start = int(m["bc_start"])
    bc: List[int] = m["bytecodes"]
    bc_len = len(bc)
    num_nils = max(0, num_temps - num_args)

    insns, by_pc = decode_method_bytecodes(bc)
    depth_at, max_depth = compute_stack_depths(insns, by_pc, bc_len)
    read_temps, written_temps = compute_temp_usage(insns, depth_at)
    # Identify all loop-header OSR target PCs (targets of backward jumps), plus pc 0 if loops exist
    osr_pcs: List[int] = sorted({
        ins.uncond_jump_target()
        for ins in insns
        if ins.pc in depth_at and ins.op == 237 and ins.has_ext_b and ins.uncond_jump_target() < ins.next_pc
    })
    if osr_pcs and 0 in depth_at and 0 not in osr_pcs:
        osr_pcs = [0] + osr_pcs

    # Compute which PCs may execute on a married or base frame (only possible if entered via
    # OSR or after an in-AOT send / back-edge event check that can run Smalltalk code).
    may_be_married: Set[int] = set(osr_pcs)
    mb_work: List[int] = list(osr_pcs)
    for ins in insns:
        if ins.pc not in depth_at:
            continue
        op_i = ins.op
        if op_i == 237 and ins.has_ext_b:
            tgt = ins.uncond_jump_target()
            if tgt < ins.next_pc and tgt not in may_be_married:
                may_be_married.add(tgt)
                mb_work.append(tgt)
            continue
        if op_i not in OPCODE_TABLE:
            continue
        cf_i = funcs[OPCODE_TABLE[op_i][0]]
        has_send_or_ev = any(
            (
                (mr := CALL_RET_RE.match(raw))
                and mr.group(3) in ("vm_send_selector", "vm_send_super", "vm_send_closure_value", "vm_branch_back_rel")
            )
            for b in cf_i.blocks
            for raw in b.lines
        )
        if has_send_or_ev and ins.next_pc in depth_at and ins.next_pc not in may_be_married:
            may_be_married.add(ins.next_pc)
            mb_work.append(ins.next_pc)
    while mb_work:
        p = mb_work.pop()
        ins_p = by_pc.get(p)
        if ins_p is None:
            continue
        op_p = ins_p.op
        if 88 <= op_p <= 94:
            succs_p: List[int] = []
        elif op_p in (176, 177, 178, 179, 180, 181, 182, 183, 237):
            succs_p = [ins_p.uncond_jump_target()]
        elif 184 <= op_p <= 199 or op_p in (238, 239):
            succs_p = [ins_p.next_pc, ins_p.cond_jump_target()]
        else:
            succs_p = [ins_p.next_pc] if ins_p.next_pc in depth_at else []
        for sp_ in succs_p:
            if sp_ in depth_at and sp_ not in may_be_married:
                may_be_married.add(sp_)
                mb_work.append(sp_)

    tg = TempGen(f"a_{mid}_")
    out: List[str] = []
    out.append(f"; AOT method: {m['name']} (bc_len={bc_len}, args={num_args}, temps={num_temps}, osr={osr_pcs})")
    out.append(
        f"define internal i64 @llvmir_aot_fn_{mid}(ptr noalias %vm, ptr %sp_in, ptr %fp_in, i64 %method_in, i32 %depth_pc){nw} {{"
    )
    out.append("entry:")
    out.append("  %depth = and i32 %depth_pc, 255")
    out.append("  %osr_tag = lshr i32 %depth_pc, 8")
    # Pure SSA allocas promoted 100% into CPU registers / Wasm locals by opt -O3 mem2reg
    out.append("  %method.slot = alloca i64, align 8")
    out.append("  %rcvr.slot = alloca i64, align 8")
    for i in range(num_temps):
        out.append(f"  %tmp.{i} = alloca i64, align 8")
    for s in range(max_depth + 1):
        out.append(f"  %stk.{s} = alloca i64, align 8")

    # Convert %fp_in to hot address type & compute %sp_base = fp - 32 - num_nils * 8
    fp_a = ah.ptr_to_addr(out, tg, "%fp_in")
    sp_base_a = ah.add_const(out, tg, fp_a, -(32 + num_nils * 8))

    # Cache immutable VM hot constants once at entry
    out.append(f"  %p_vnil = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}")
    out.append("  %vm_nil = load i64, ptr %p_vnil, align 8")
    out.append(f"  %p_vtrue = getelementptr inbounds i8, ptr %vm, i64 {OFF_TRUE}")
    out.append("  %vm_true = load i64, ptr %p_vtrue, align 8")
    out.append(f"  %p_vfalse = getelementptr inbounds i8, ptr %vm, i64 {OFF_FALSE}")
    out.append("  %vm_false = load i64, ptr %p_vfalse, align 8")
    out.append(f"  %p_vlimp = getelementptr inbounds i8, ptr %vm, i64 {OFF_STACK_LIM_P}")
    out.append("  %vm_limp = load ptr, ptr %p_vlimp, align 8")

    # Initialize method & receiver (common to both normal entry and OSR entry)
    out.append("  store i64 %method_in, ptr %method.slot, align 8")
    rcvr0 = ah.ld(out, tg, "i64", fp_a, -32, 8)
    out.append(f"  store i64 {rcvr0}, ptr %rcvr.slot, align 8")
    out.append("  %is_osr = icmp ne i32 %osr_tag, 0")
    out.append("  br i1 %is_osr, label %osr_entry, label %normal_entry, !prof !1")
    out.append("normal_entry:")
    for i in range(num_args):
        av = ah.ld(out, tg, "i64", fp_a, temp_fp_offset(i, num_args), 8)
        out.append(f"  store i64 {av}, ptr %tmp.{i}, align 8")
    for i in range(num_args, num_temps):
        out.append(f"  store i64 %vm_nil, ptr %tmp.{i}, align 8")
    out.append("  br label %pc_0_entry")

    out.append("osr_entry:")
    out.append("  %start_pc = sub nuw nsw i32 %osr_tag, 1")
    if osr_pcs:
        for i in range(num_temps):
            ov = ah.ld(out, tg, "i64", fp_a, temp_fp_offset(i, num_args), 8)
            out.append(f"  store i64 {ov}, ptr %tmp.{i}, align 8")
        out.append("  switch i32 %start_pc, label %osr_miss [")
        for opc in osr_pcs:
            out.append(f"    i32 {opc}, label %osr_pc_{opc}")
        out.append("  ]")
        for opc in osr_pcs:
            out.append(f"osr_pc_{opc}:")
            od = depth_at[opc]
            for s in range(od):
                osv = ah.ld(out, tg, "i64", sp_base_a, -(s + 1) * 8, 8)
                out.append(f"  store i64 {osv}, ptr %stk.{s}, align 8")
            out.append(f"  br label %pc_{opc}_entry")
        out.append("osr_miss:")
    out.extend([
        "  %osr_mp = inttoptr i64 %method_in to ptr",
        f"  %osr_bo = add nuw nsw i32 %start_pc, {bc_start}",
        "  %osr_bo64 = zext i32 %osr_bo to i64",
        "  %osr_ip = getelementptr inbounds i8, ptr %osr_mp, i64 %osr_bo64",
        f"  %osr_oip_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}",
        "  store ptr %osr_ip, ptr %osr_oip_p, align 8",
        f"  %osr_osp_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}",
        "  store ptr %sp_in, ptr %osr_osp_p, align 8",
        f"  %osr_ofp_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}",
        "  store ptr %fp_in, ptr %osr_ofp_p, align 8",
        f"  %osr_om_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}",
        "  store i64 %method_in, ptr %osr_om_p, align 8",
        f"  ret i64 {AOT_BAILOUT_SENTINEL}",
    ])

    def emit_spill_temps(dst_lines: List[str]) -> None:
        for ti in sorted(written_temps):
            tv = tg.next("spt")
            dst_lines.append(f"  {tv} = load i64, ptr %tmp.{ti}, align 8")
            ah.st(dst_lines, tg, "i64", tv, fp_a, temp_fp_offset(ti, num_args), 8)

    def emit_spill_stack(dst_lines: List[str], depth: int) -> str:
        for s in range(depth):
            sv = tg.next("sps")
            dst_lines.append(f"  {sv} = load i64, ptr %stk.{s}, align 8")
            ah.st(dst_lines, tg, "i64", sv, sp_base_a, -(s + 1) * 8, 8)
        sp_cur_a = ah.add_const(dst_lines, tg, sp_base_a, -depth * 8)
        return ah.to_ptr(dst_lines, tg, sp_cur_a, 0)

    def emit_cur_ip_ptr(dst_lines: List[str], pc_byte_off: int) -> Tuple[str, str]:
        mv = tg.next("curm")
        dst_lines.append(f"  {mv} = load i64, ptr %method.slot, align 8")
        ma = ah.oop_to_addr(dst_lines, tg, mv)
        ip_p = ah.to_ptr(dst_lines, tg, ma, bc_start + pc_byte_off)
        return ip_p, mv

    def emit_reload(dst_lines: List[str], reload_stack_depth: int) -> None:
        nm = ah.ld(dst_lines, tg, "i64", fp_a, -8, 8)
        dst_lines.append(f"  store i64 {nm}, ptr %method.slot, align 8")
        nr = ah.ld(dst_lines, tg, "i64", fp_a, -32, 8)
        dst_lines.append(f"  store i64 {nr}, ptr %rcvr.slot, align 8")
        for ti in sorted(read_temps | written_temps):
            ntv = ah.ld(dst_lines, tg, "i64", fp_a, temp_fp_offset(ti, num_args), 8)
            dst_lines.append(f"  store i64 {ntv}, ptr %tmp.{ti}, align 8")
        for s in range(reload_stack_depth):
            nsv = ah.ld(dst_lines, tg, "i64", sp_base_a, -(s + 1) * 8, 8)
            dst_lines.append(f"  store i64 {nsv}, ptr %stk.{s}, align 8")

    def emit_load_vm(dst_lines: List[str], ty: str, off: int, dst: Optional[str] = None) -> str:
        p = tg.next("vmp")
        r = dst or tg.next("vmv")
        dst_lines.append(f"  {p} = getelementptr inbounds i8, ptr %vm, i64 {off}")
        dst_lines.append(f"  {r} = load {ty}, ptr {p}, align 8")
        return r

    # Emit LLVM IR for every reachable decoded SistaV1 instruction!
    for ins in insns:
        cur_pc = ins.pc
        if cur_pc not in depth_at:
            continue
        in_depth = depth_at[cur_pc]
        op = ins.op
        prefix = f"pc_{cur_pc}_"
        out.append(f"{prefix}entry:")

        # Handle extended pushInt (extB + 232) and extended jumps (extB + 237/238/239) cleanly!
        if op == 232 and ins.has_ext_b:
            val = ins.raw_bytes[-1] + (ins.ext_b << 8)
            smi = ((val << 3) | 1)
            out.append(f"  store i64 {smi}, ptr %stk.{in_depth}, align 8")
            out.append(f"  br label %pc_{ins.next_pc}_entry")
            continue

        if op == 237 and ins.has_ext_b:
            # SistaV1 extB + extUnconditionalJump (loop back-edge or long forward jump)
            target_pc = ins.uncond_jump_target()
            off = target_pc - ins.next_pc
            if off >= 0:
                out.append(f"  br label %pc_{target_pc}_entry")
            else:
                # Back-edge safepoint: check stackLimit (and Emscripten heartbeat on Wasm)
                sp_cur_a = ah.add_const(out, tg, sp_base_a, -in_depth * 8)
                sp_cur_p = ah.to_ptr(out, tg, sp_cur_a, 0)
                l_ev = tg.label("ev")
                l_stay = tg.label("ev_stay")
                l_bail = tg.label("ev_bail")
                if is_wasm:
                    hbc = tg.next("hbc")
                    hbd = tg.next("hbd")
                    hbdue = tg.next("hbdue")
                    lim = tg.next("lim")
                    ovf = tg.next("ovf")
                    chk = tg.next("evchk")
                    out.extend([
                        f"  {hbc} = load i32, ptr @ioHeartbeatPollCountdown, align 4",
                        f"  {hbd} = sub nsw i32 {hbc}, 1",
                        f"  store i32 {hbd}, ptr @ioHeartbeatPollCountdown, align 4",
                        f"  {hbdue} = icmp slt i32 {hbd}, 0",
                        f"  {lim} = load ptr, ptr %vm_limp, align 8",
                        f"  {ovf} = icmp ult ptr {sp_cur_p}, {lim}",
                        f"  {chk} = or i1 {hbdue}, {ovf}",
                        f"  br i1 {chk}, label %{l_ev}, label %pc_{target_pc}_entry, !prof !1",
                    ])
                else:
                    lim = tg.next("lim")
                    ovf = tg.next("ovf")
                    out.extend([
                        f"  {lim} = load volatile ptr, ptr %vm_limp, align 8",
                        f"  {ovf} = icmp ult ptr {sp_cur_p}, {lim}",
                        f"  br i1 {ovf}, label %{l_ev}, label %pc_{target_pc}_entry, !prof !1",
                    ])
                out.append(f"{l_ev}:")
                emit_spill_temps(out)
                ev_sp_p = emit_spill_stack(out, in_depth)
                ev_ip_p, ev_m = emit_cur_ip_ptr(out, target_pc)
                ev_rc = tg.next("evrc")
                ev_ok = tg.next("evok")
                out.append(
                    f"  {ev_rc} = call i32 @llvmir_rt_aot_events(ptr %vm, ptr {ev_ip_p}, ptr {ev_sp_p}, ptr %fp_in, i64 {ev_m}, i32 {bc_start + target_pc})"
                )
                out.append(f"  {ev_ok} = icmp ne i32 {ev_rc}, 0")
                out.append(f"  br i1 {ev_ok}, label %{l_stay}, label %{l_bail}, !prof !0")
                out.append(f"{l_stay}:")
                emit_reload(out, in_depth)
                out.append(f"  br label %pc_{target_pc}_entry")
                out.append(f"{l_bail}:")
                out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
            continue

        # Map opcode -> canonical @bc_* function in canonical.ll
        if op not in OPCODE_TABLE:
            raise ValueError(f"Opcode {op} at pc {cur_pc} in {m['name']} not in OPCODE_TABLE")
        cf_name, slot_imm = OPCODE_TABLE[op]
        cf = funcs[cf_name]

        # Special-case `bc_push_one` (op 81): its canonical IR contains a Pass-1-only
        # `if (vm_try_fuse_push_one_add())` branch that peeks TOS; in Pass 3 AOT, LLVM -O3
        # fuses `pushOne + add` automatically across SSA, so emit the non-fused push directly.
        if op == 81:
            out.append(f"  store i64 9, ptr %stk.{in_depth}, align 8")
            out.append(f"  br label %pc_{ins.next_pc}_entry")
            continue

        # Compute per-block static stack depth inside this canonical function!
        block_map: Dict[str, BasicBlock] = {b.label: b for b in cf.blocks}
        entry_lbl = cf.blocks[0].label
        block_in_depth: Dict[str, int] = {entry_lbl: in_depth}
        # Track flushed_sp_depth if vm_stack_flush was called in an ancestor block
        block_flushed_depth: Dict[str, Optional[int]] = {entry_lbl: None}
        q = [entry_lbl]
        reachable_cf: Set[str] = set()
        while q:
            lbl = q.pop(0)
            if lbl in reachable_cf:
                continue
            reachable_cf.add(lbl)
            cur_d = block_in_depth[lbl]
            cur_fl = block_flushed_depth[lbl]
            blk = block_map[lbl]
            for raw in blk.lines:
                mr = CALL_RET_RE.match(raw)
                if mr:
                    iname = mr.group(3)
                    if iname in TERMINATING_INTRINSICS:
                        break
                    if iname == "vm_stack_pop":
                        cur_d -= 1
                    continue
                mv = CALL_VOID_RE.match(raw)
                if mv:
                    iname = mv.group(1)
                    iargs = parse_args(mv.group(2))
                    if iname == "vm_stack_push":
                        cur_d += 1
                    elif iname == "vm_stack_drop":
                        cur_d -= int(iargs[0])
                    elif iname == "vm_stack_flush":
                        cur_fl = cur_d
                    elif iname == "vm_stack_drop_dyn":
                        if op == 231:
                            n_arr = ins.raw_bytes[-1]
                            if n_arr > 127:
                                cur_d -= (n_arr & 127)
                        elif op == 249:
                            b2 = ins.raw_bytes[-1]
                            nc = b2 & 63
                            cur_d -= nc + (1 if (b2 & 128) else 0)
                        else:
                            raise ValueError(f"vm_stack_drop_dyn in unexpected op {op}")
            is_term, succs = get_block_successors(blk.lines)
            if not is_term:
                for s in succs:
                    if s not in block_in_depth:
                        block_in_depth[s] = cur_d
                        block_flushed_depth[s] = cur_fl
                    q.append(s)

        out.append(f"  br label %{prefix}b_{entry_lbl}")

        for blk in cf.blocks:
            if blk.label not in reachable_cf:
                continue
            cur_d = block_in_depth[blk.label]
            flushed_d = block_flushed_depth[blk.label]
            cur_llvm_lbl = f"{prefix}b_{blk.label}"
            out.append(f"{cur_llvm_lbl}:")
            terminated = False

            for raw in blk.lines:
                if terminated:
                    break
                ln = clean_ir_line(raw, prefix, prof_map)
                if ln.lstrip().startswith("ret "):
                    continue

                m_ret = CALL_RET_RE.match(ln)
                m_void = CALL_VOID_RE.match(ln) if not m_ret else None

                if m_ret:
                    dst, rty, name, arg_str = m_ret.groups()
                    args = parse_args(arg_str)

                    if name == "vm_imm_slot":
                        out.append(f"  {dst} = add i32 {slot_imm}, 0")
                    elif name == "vm_imm_u8":
                        off_idx = int(args[0])
                        # Map canonical offset (1 or 2) into decoded raw_bytes (accounting for extA/extB)
                        ext_prefix_len = ins.blen - (1 if op < 224 else 2 if op < 248 else 3)
                        bval = ins.raw_bytes[ext_prefix_len + off_idx]
                        if ins.has_ext_a and off_idx == 1 and op in (226, 227, 228, 233, 240, 243, 249):
                            bval = bval + (ins.ext_a << 8)
                        out.append(f"  {dst} = add i32 {bval}, 0")
                    elif name == "vm_imm_i8":
                        off_idx = int(args[0])
                        ext_prefix_len = ins.blen - (1 if op < 224 else 2 if op < 248 else 3)
                        bval = ins.raw_bytes[ext_prefix_len + off_idx]
                        if bval >= 128:
                            bval -= 256
                        out.append(f"  {dst} = add i32 {bval}, 0")
                    elif name == "vm_try_fuse_push_one_add":
                        out.append(f"  {dst} = add i32 0, 0")
                    elif name == "vm_read_method_header":
                        out.append(f"  {dst} = add i64 {header_oop}, 0")
                    elif name == "vm_get_method":
                        out.append(f"  {dst} = load i64, ptr %method.slot, align 8")
                    elif name == "vm_get_receiver":
                        out.append(f"  {dst} = load i64, ptr %rcvr.slot, align 8")
                    elif name == "vm_read_literal":
                        mv = tg.next("lm")
                        out.append(f"  {mv} = load i64, ptr %method.slot, align 8")
                        ma = ah.oop_to_addr(out, tg, mv)
                        if op in (234, 235) and ins.has_ext_a:
                            # SistaV1 extA + extSend / extSendSuper: litIdx = (b >> 3) + (extA // 32) * 32
                            lit_c = (ins.raw_bytes[-1] >> 3) + ((ins.ext_a >> 5) << 5)
                            ah.ld(out, tg, "i64", ma, 16 + lit_c * 8, 8, dst=dst)
                        elif args[0].isdigit():
                            ah.ld(out, tg, "i64", ma, 16 + int(args[0]) * 8, 8, dst=dst)
                        else:
                            l64 = tg.next("li64")
                            l8 = tg.next("li8")
                            out.append(f"  {l64} = zext i32 {args[0]} to i64")
                            out.append(f"  {l8} = shl nuw nsw i64 {l64}, 3")
                            lp = ah.add_i64(out, tg, ma, l8)
                            ah.ld(out, tg, "i64", lp, 16, 8, dst=dst)
                    elif name in ("vm_get_temp", "vm_get_temp_dyn"):
                        if op in range(64, 76):
                            tidx = op - 64
                        elif op == 229:
                            tidx = ins.raw_bytes[-1]
                        elif op in (251, 252, 253):
                            tidx = ins.raw_bytes[-1]
                        else:
                            tidx = int(args[0])
                        out.append(f"  {dst} = load i64, ptr %tmp.{tidx}, align 8")
                    elif name == "vm_stack_peek":
                        k = int(args[0])
                        out.append(f"  {dst} = load i64, ptr %stk.{cur_d - 1 - k}, align 8")
                    elif name == "vm_stack_pop":
                        cur_d -= 1
                        out.append(f"  {dst} = load i64, ptr %stk.{cur_d}, align 8")
                    elif name == "vm_stack_peek_dyn":
                        assert flushed_d is not None
                        fsp_a = ah.add_const(out, tg, sp_base_a, -flushed_d * 8)
                        if op == 235 and ins.has_ext_a:
                            na_c = (ins.raw_bytes[-1] & 7) + ((ins.ext_a & 31) << 3)
                            ah.ld(out, tg, "i64", fsp_a, na_c * 8, 8, dst=dst)
                        else:
                            k64 = tg.next("pk64")
                            k8 = tg.next("pk8")
                            out.append(f"  {k64} = zext i32 {args[0]} to i64")
                            out.append(f"  {k8} = shl nuw nsw i64 {k64}, 3")
                            kp = ah.add_i64(out, tg, fsp_a, k8)
                            ah.ld(out, tg, "i64", kp, 0, 8, dst=dst)
                    elif name == "vm_frame_has_context":
                        bv = ah.ld(out, tg, "i8", fp_a, -22, 1)
                        out.append(f"  {dst} = zext i8 {bv} to i32")
                    elif name == "vm_frame_context":
                        ah.ld(out, tg, "i64", fp_a, -16, 8, dst=dst)
                    elif name == "vm_nil":
                        out.append(f"  {dst} = add i64 %vm_nil, 0")
                    elif name == "vm_true":
                        out.append(f"  {dst} = add i64 %vm_true, 0")
                    elif name == "vm_false":
                        out.append(f"  {dst} = add i64 %vm_false, 0")
                    elif name == "vm_hidden_roots":
                        emit_load_vm(out, "i64", OFF_HIDDEN_ROOTS, dst=dst)
                    elif name == "vm_special_selector":
                        spls = emit_load_vm(out, "i64", OFF_SPL_SELS)
                        spla = ah.oop_to_addr(out, tg, spls)
                        if args[0].isdigit():
                            ah.ld(out, tg, "i64", spla, 8 + int(args[0]) * 16, 8, dst=dst)
                        else:
                            s64 = tg.next("si64")
                            s16 = tg.next("si16")
                            out.append(f"  {s64} = zext i32 {args[0]} to i64")
                            out.append(f"  {s16} = shl nuw nsw i64 {s64}, 4")
                            sp_a = ah.add_i64(out, tg, spla, s16)
                            ah.ld(out, tg, "i64", sp_a, 8, 8, dst=dst)
                    elif name == "vm_special_nargs":
                        sp_idx = op - 96 if 96 <= op <= 127 else int(args[0])
                        out.append(f"  {dst} = add i32 {SPECIAL_NARGS[sp_idx]}, 0")
                    elif name == "vm_needs_write_barrier":
                        # Short-circuit write barrier: NewSpace receivers (~90% of stores) or
                        # immediate values skip the OldSpace/NewSpace/PermSpace check with 0 spills!
                        r_v, h_v, v_v = args[0], args[1], args[2]
                        smask = emit_load_vm(out, "i64", OFF_SPACE_MASK)
                        omask = emit_load_vm(out, "i64", OFF_OLD_MASK)
                        pstart = emit_load_vm(out, "i64", OFF_PERM_START)
                        ra = tg.next("wbra")
                        rold = tg.next("wbrold")
                        rperm = tg.next("wbrp")
                        chk_slow = tg.next("wbcs")
                        l_slow = tg.label("wbs")
                        l_dn = tg.label("wbd")
                        out.extend([
                            f"  {ra} = and i64 {r_v}, {smask}",
                            f"  {rold} = icmp eq i64 {ra}, {omask}",
                            f"  {rperm} = icmp uge i64 {r_v}, {pstart}",
                            f"  {chk_slow} = or i1 {rold}, {rperm}",
                            f"  br i1 {chk_slow}, label %{l_slow}, label %{l_dn}, !prof !1",
                            f"{l_slow}:",
                        ])
                        nmask = emit_load_vm(out, "i64", OFF_NEW_MASK)
                        nstart = emit_load_vm(out, "i64", OFF_NEW_START)
                        vt = tg.next("wbvt")
                        vp = tg.next("wbvp")
                        va = tg.next("wbva")
                        vnew = tg.next("wbvnew")
                        vlo = tg.next("wbvlo")
                        v_in_new = tg.next("wbvin")
                        rem = tg.next("wbrem")
                        notrem = tg.next("wbnr")
                        c1 = tg.next("wbc1")
                        c2 = tg.next("wbc2")
                        c3 = tg.next("wbc3")
                        c4 = tg.next("wbc4")
                        sres = tg.next("wbsr")
                        out.extend([
                            f"  {vt} = and i64 {v_v}, 7",
                            f"  {vp} = icmp eq i64 {vt}, 0",
                            f"  {va} = and i64 {v_v}, {smask}",
                            f"  {vnew} = icmp eq i64 {va}, {nmask}",
                            f"  {vlo} = icmp uge i64 {v_v}, {nstart}",
                            f"  {v_in_new} = and i1 {vnew}, {vlo}",
                            f"  {rem} = and i32 {h_v}, 536870912",
                            f"  {notrem} = icmp eq i32 {rem}, 0",
                            f"  {c1} = and i1 {vp}, {rold}",
                            f"  {c2} = and i1 {c1}, {v_in_new}",
                            f"  {c3} = and i1 {c2}, {notrem}",
                            f"  {c4} = or i1 {c3}, {rperm}",
                            f"  {sres} = zext i1 {c4} to i32",
                            f"  br label %{l_dn}",
                            f"{l_dn}:",
                            f"  {dst} = phi i32 [ 0, %{cur_llvm_lbl} ], [ {sres}, %{l_slow} ]",
                        ])
                        cur_llvm_lbl = l_dn
                    elif name == "vm_at_cache_entry":
                        r_v, is_put_s = args[0], args[1]
                        ac_p = emit_load_vm(out, "ptr", OFF_AC)
                        ac_a = ah.ptr_to_addr(out, tg, ac_p)
                        shr = tg.next("acsh")
                        msk = tg.next("acmk")
                        bo = tg.next("acbo")
                        out.append(f"  {shr} = lshr i64 {r_v}, 1")
                        out.append(f"  {msk} = and i64 {shr}, 252")
                        out.append(f"  {bo} = shl nuw nsw i64 {msk}, 3")
                        ep_a = ah.add_i64(out, tg, ac_a, bo)
                        off_put = 256 * 8 if int(is_put_s) != 0 else 0
                        p_res = ah.to_ptr(out, tg, ep_a, off_put)
                        out.append(f"  {dst} = getelementptr i8, ptr {p_res}, i64 0")
                    elif name == "vm_alloc_eden_try":
                        bytes_v, head_v = args[0], args[1]
                        fsp = emit_load_vm(out, "ptr", OFF_FREE_START_P)
                        stp = emit_load_vm(out, "ptr", OFF_SCAV_THR_P)
                        fs = tg.next("edfs")
                        st = tg.next("edst")
                        nfs = tg.next("ednfs")
                        chk = tg.next("edchk")
                        fits = tg.next("edfit")
                        l_ok = tg.label("edok")
                        l_dn = tg.label("eddn")
                        out.extend([
                            f"  {fs} = load i64, ptr {fsp}, align 8",
                            f"  {st} = load i64, ptr {stp}, align 8",
                            f"  {nfs} = add i64 {fs}, {bytes_v}",
                            f"  {chk} = add i64 {nfs}, {head_v}",
                            f"  {fits} = icmp ule i64 {chk}, {st}",
                            f"  br i1 {fits}, label %{l_ok}, label %{l_dn}, !prof !0",
                            f"{l_ok}:",
                            f"  store i64 {nfs}, ptr {fsp}, align 8",
                            f"  br label %{l_dn}",
                            f"{l_dn}:",
                            f"  {dst} = phi i64 [ {fs}, %{l_ok} ], [ 0, %{cur_llvm_lbl} ]",
                        ])
                        cur_llvm_lbl = l_dn
                    elif name in ("vm_mem_ldq", "vm_mem_ldw", "vm_mem_ldbu"):
                        base_v, off_v = args[0], args[1]
                        ba = ah.oop_to_addr(out, tg, base_v)
                        if re.match(r"^-?\d+$", off_v):
                            c_off = int(off_v)
                            if name == "vm_mem_ldq":
                                ah.ld(out, tg, "i64", ba, c_off, 8, dst=dst)
                            elif name == "vm_mem_ldw":
                                ah.ld(out, tg, "i32", ba, c_off, 4, dst=dst)
                            else:
                                bv = ah.ld(out, tg, "i8", ba, c_off, 1)
                                out.append(f"  {dst} = zext i8 {bv} to i32")
                        else:
                            pa = ah.add_i64(out, tg, ba, off_v)
                            if name == "vm_mem_ldq":
                                ah.ld(out, tg, "i64", pa, 0, 8, dst=dst)
                            elif name == "vm_mem_ldw":
                                ah.ld(out, tg, "i32", pa, 0, 4, dst=dst)
                            else:
                                bv = ah.ld(out, tg, "i8", pa, 0, 1)
                                out.append(f"  {dst} = zext i8 {bv} to i32")
                    # ---- Terminating Intrinsics ----
                    elif name == "vm_dispatch_next":
                        out.append(f"  br label %pc_{ins.next_pc}_entry")
                        terminated = True
                    elif name == "vm_branch_rel":
                        target_pc = ins.uncond_jump_target()
                        out.append(f"  br label %pc_{target_pc}_entry")
                        terminated = True
                    elif name == "vm_branch_back_rel":
                        target_pc = ins.uncond_jump_target()
                        sp_cur_a = ah.add_const(out, tg, sp_base_a, -cur_d * 8)
                        sp_cur_p = ah.to_ptr(out, tg, sp_cur_a, 0)
                        l_ev = tg.label("ev")
                        l_stay = tg.label("ev_stay")
                        l_bail = tg.label("ev_bail")
                        if is_wasm:
                            hbc = tg.next("hbc")
                            hbd = tg.next("hbd")
                            hbdue = tg.next("hbdue")
                            lim = tg.next("lim")
                            ovf = tg.next("ovf")
                            chk = tg.next("evchk")
                            out.extend([
                                f"  {hbc} = load i32, ptr @ioHeartbeatPollCountdown, align 4",
                                f"  {hbd} = sub nsw i32 {hbc}, 1",
                                f"  store i32 {hbd}, ptr @ioHeartbeatPollCountdown, align 4",
                                f"  {hbdue} = icmp slt i32 {hbd}, 0",
                                f"  {lim} = load ptr, ptr %vm_limp, align 8",
                                f"  {ovf} = icmp ult ptr {sp_cur_p}, {lim}",
                                f"  {chk} = or i1 {hbdue}, {ovf}",
                                f"  br i1 {chk}, label %{l_ev}, label %pc_{target_pc}_entry, !prof !1",
                            ])
                        else:
                            lim = tg.next("lim")
                            ovf = tg.next("ovf")
                            out.extend([
                                f"  {lim} = load volatile ptr, ptr %vm_limp, align 8",
                                f"  {ovf} = icmp ult ptr {sp_cur_p}, {lim}",
                                f"  br i1 {ovf}, label %{l_ev}, label %pc_{target_pc}_entry, !prof !1",
                            ])
                        out.append(f"{l_ev}:")
                        emit_spill_temps(out)
                        ev_sp_p = emit_spill_stack(out, cur_d)
                        ev_ip_p, ev_m = emit_cur_ip_ptr(out, target_pc)
                        ev_rc = tg.next("evrc")
                        ev_ok = tg.next("evok")
                        out.append(
                            f"  {ev_rc} = call i32 @llvmir_rt_aot_events(ptr %vm, ptr {ev_ip_p}, ptr {ev_sp_p}, ptr %fp_in, i64 {ev_m}, i32 {bc_start + target_pc})"
                        )
                        out.append(f"  {ev_ok} = icmp ne i32 {ev_rc}, 0")
                        out.append(f"  br i1 {ev_ok}, label %{l_stay}, label %{l_bail}, !prof !0")
                        out.append(f"{l_stay}:")
                        emit_reload(out, cur_d)
                        out.append(f"  br label %pc_{target_pc}_entry")
                        out.append(f"{l_bail}:")
                        out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
                        terminated = True
                    elif name in ("vm_branch_if_true", "vm_branch_if_false"):
                        cond_v = args[0]
                        target_pc = ins.cond_jump_target()
                        fall_pc = ins.next_pc
                        want_true = (name == "vm_branch_if_true")
                        match_v = "%vm_true" if want_true else "%vm_false"
                        other_v = "%vm_false" if want_true else "%vm_true"
                        c1 = tg.next("jc1")
                        c2 = tg.next("jc2")
                        l_chk = tg.label("jchk")
                        l_mbb = tg.label("jmbb")
                        out.append(f"  {c1} = icmp eq i64 {cond_v}, {match_v}")
                        out.append(f"  br i1 {c1}, label %pc_{target_pc}_entry, label %{l_chk}")
                        out.append(f"{l_chk}:")
                        out.append(f"  {c2} = icmp eq i64 {cond_v}, {other_v}")
                        out.append(f"  br i1 {c2}, label %pc_{fall_pc}_entry, label %{l_mbb}, !prof !0")
                        out.append(f"{l_mbb}:")
                        # mustBeBoolean: cond is STILL on top of expression stack (cur_d == in_depth)!
                        emit_spill_temps(out)
                        mbb_sp = emit_spill_stack(out, cur_d)
                        mbb_ip, mbb_m = emit_cur_ip_ptr(out, cur_pc)
                        out.append(
                            f"  call void @llvmir_aot_bail_generic(ptr %vm, ptr {mbb_ip}, ptr {mbb_sp}, ptr %fp_in, i64 {mbb_m})"
                        )
                        out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
                        terminated = True
                    elif name == "vm_cmp_branch_or_push":
                        cond_i32 = args[0]
                        c1 = tg.next("cmpb")
                        out.append(f"  {c1} = icmp ne i32 {cond_i32}, 0")
                        nxt_ins = by_pc.get(ins.next_pc)
                        if nxt_ins is not None and nxt_ins.is_jump_false:
                            out.append(
                                f"  br i1 {c1}, label %pc_{nxt_ins.next_pc}_entry, label %pc_{nxt_ins.cond_jump_target()}_entry"
                            )
                        elif nxt_ins is not None and nxt_ins.is_jump_true:
                            out.append(
                                f"  br i1 {c1}, label %pc_{nxt_ins.cond_jump_target()}_entry, label %pc_{nxt_ins.next_pc}_entry"
                            )
                        else:
                            bval = tg.next("cmpv")
                            out.append(f"  {bval} = select i1 {c1}, i64 %vm_true, i64 %vm_false")
                            out.append(f"  store i64 {bval}, ptr %stk.{cur_d}, align 8")
                            out.append(f"  br label %pc_{ins.next_pc}_entry")
                        terminated = True
                    elif name == "vm_send_selector":
                        sel_v, nargs_s, _blen_s = args[0], args[1], args[2]
                        # Compute constant nargs statically!
                        if 96 <= op <= 127:
                            na_c = SPECIAL_NARGS[op - 96]
                        elif 128 <= op <= 143:
                            na_c = 0
                        elif 144 <= op <= 159:
                            na_c = 1
                        elif 160 <= op <= 175:
                            na_c = 2
                        elif op == 234:
                            na_c = (ins.raw_bytes[-1] & 7) + ((ins.ext_a & 31) * 8 if ins.has_ext_a else 0)
                        else:
                            na_c = int(nargs_s)
                        surviving = cur_d - na_c - 1
                        assert surviving >= 0, f"send underflow at pc {cur_pc} in {m['name']}"
                        emit_spill_temps(out)
                        sd_sp = emit_spill_stack(out, cur_d)
                        sd_ip, sd_m = emit_cur_ip_ptr(out, cur_pc + ins.blen - 1)
                        res_v = tg.next("sres")
                        is_bail = tg.next("sbail")
                        l_b = tg.label("sb")
                        l_ok = tg.label("sok")
                        if na_c == 0:
                            out.append(
                                f"  {res_v} = call i64 @llvmir_aot_send_0(ptr %vm, ptr {sd_ip}, ptr {sd_sp}, ptr %fp_in, i64 {sel_v}, i32 %depth)"
                            )
                        else:
                            d64 = tg.next("sd64")
                            meta = tg.next("smeta")
                            out.append(f"  {d64} = zext i32 %depth to i64")
                            out.append(f"  {meta} = or i64 {d64}, {na_c << 8}")
                            out.append(
                                f"  {res_v} = call i64 @llvmir_aot_send_tag(ptr %vm, ptr {sd_ip}, ptr {sd_sp}, ptr %fp_in, i64 {sel_v}, i64 {meta})"
                            )
                        out.append(f"  {is_bail} = icmp eq i64 {res_v}, {AOT_BAILOUT_SENTINEL}")
                        out.append(f"  br i1 {is_bail}, label %{l_b}, label %{l_ok}, !prof !1")
                        out.append(f"{l_b}:")
                        out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
                        out.append(f"{l_ok}:")
                        emit_reload(out, surviving)
                        out.append(f"  store i64 {res_v}, ptr %stk.{surviving}, align 8")
                        out.append(f"  br label %pc_{ins.next_pc}_entry")
                        terminated = True
                    elif name == "vm_send_super":
                        sel_v, sup_tag_v, nargs_s, _blen_s = args[0], args[1], args[2], args[3]
                        na_c = (ins.raw_bytes[-1] & 7) + ((ins.ext_a & 31) * 8 if ins.has_ext_a else 0)
                        surviving = cur_d - na_c - 1
                        emit_spill_temps(out)
                        sd_sp = emit_spill_stack(out, cur_d)
                        sd_ip, _sd_m = emit_cur_ip_ptr(out, cur_pc + ins.blen - 1)
                        sup64 = tg.next("ssup64")
                        sup_sh = tg.next("ssupsh")
                        d64 = tg.next("ssd64")
                        m0 = tg.next("ssm0")
                        meta = tg.next("ssmeta")
                        res_v = tg.next("ssres")
                        is_bail = tg.next("ssbail")
                        l_b = tg.label("ssb")
                        l_ok = tg.label("ssok")
                        out.append(f"  {sup64} = zext i32 {sup_tag_v} to i64")
                        out.append(f"  {sup_sh} = shl nuw nsw i64 {sup64}, 16")
                        out.append(f"  {d64} = zext i32 %depth to i64")
                        out.append(f"  {m0} = or i64 {d64}, {na_c << 8}")
                        out.append(f"  {meta} = or i64 {m0}, {sup_sh}")
                        out.append(
                            f"  {res_v} = call i64 @llvmir_aot_send_tag(ptr %vm, ptr {sd_ip}, ptr {sd_sp}, ptr %fp_in, i64 {sel_v}, i64 {meta})"
                        )
                        out.append(f"  {is_bail} = icmp eq i64 {res_v}, {AOT_BAILOUT_SENTINEL}")
                        out.append(f"  br i1 {is_bail}, label %{l_b}, label %{l_ok}, !prof !1")
                        out.append(f"{l_b}:")
                        out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
                        out.append(f"{l_ok}:")
                        emit_reload(out, surviving)
                        out.append(f"  store i64 {res_v}, ptr %stk.{surviving}, align 8")
                        out.append(f"  br label %pc_{ins.next_pc}_entry")
                        terminated = True
                    elif name == "vm_send_closure_value":
                        na_c = int(args[0])
                        surviving = cur_d - na_c - 1
                        emit_spill_temps(out)
                        sd_sp = emit_spill_stack(out, cur_d)
                        sd_ip, sd_m = emit_cur_ip_ptr(out, cur_pc + ins.blen - 1)
                        res_v = tg.next("clres")
                        is_bail = tg.next("clbail")
                        l_b = tg.label("clb")
                        l_ok = tg.label("clok")
                        out.append(
                            f"  {res_v} = call i64 @llvmir_aot_closure_val(ptr %vm, ptr {sd_ip}, ptr {sd_sp}, ptr %fp_in, i32 {na_c}, i32 %depth)"
                        )
                        out.append(f"  {is_bail} = icmp eq i64 {res_v}, {AOT_BAILOUT_SENTINEL}")
                        out.append(f"  br i1 {is_bail}, label %{l_b}, label %{l_ok}, !prof !1")
                        out.append(f"{l_b}:")
                        out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
                        out.append(f"{l_ok}:")
                        emit_reload(out, surviving)
                        out.append(f"  store i64 {res_v}, ptr %stk.{surviving}, align 8")
                        out.append(f"  br label %pc_{ins.next_pc}_entry")
                        terminated = True
                    elif name == "vm_return_method":
                        ret_val = args[0]
                        if cur_pc not in may_be_married:
                            out.append(f"  ret i64 {ret_val}")
                        else:
                            hc_v = ah.ld(out, tg, "i8", fp_a, -22, 1)
                            r_unmar = tg.next("runmar")
                            l_rok = tg.label("ret_ok")
                            l_rslow = tg.label("ret_slow")
                            out.append(f"  {r_unmar} = icmp eq i8 {hc_v}, 0")
                            if osr_pcs:
                                r_cfp = ah.ld(out, tg, "ptr", fp_a, 0, 8)
                                r_notb = tg.next("rnotb")
                                r_fast = tg.next("rfast")
                                out.extend([
                                    f"  {r_notb} = icmp ne ptr {r_cfp}, null",
                                    f"  {r_fast} = and i1 {r_unmar}, {r_notb}",
                                    f"  br i1 {r_fast}, label %{l_rok}, label %{l_rslow}, !prof !0",
                                ])
                            else:
                                out.append(f"  br i1 {r_unmar}, label %{l_rok}, label %{l_rslow}, !prof !0")
                            out.extend([
                                f"{l_rok}:",
                                f"  ret i64 {ret_val}",
                                f"{l_rslow}:",
                            ])
                            emit_spill_temps(out)
                            ret_sp = emit_spill_stack(out, cur_d)
                            ret_ip, ret_m = emit_cur_ip_ptr(out, cur_pc)
                            out.append(
                                f"  call void @llvmir_rt_return(ptr %vm, ptr {ret_ip}, ptr {ret_sp}, ptr %fp_in, i64 {ret_m}, i64 {ret_val}, i32 0)"
                            )
                            out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
                        terminated = True
                    elif name == "vm_cold_generic":
                        emit_spill_temps(out)
                        cg_sp = emit_spill_stack(out, cur_d)
                        cg_ip, cg_m = emit_cur_ip_ptr(out, cur_pc)
                        out.append(
                            f"  call void @llvmir_aot_bail_generic(ptr %vm, ptr {cg_ip}, ptr {cg_sp}, ptr %fp_in, i64 {cg_m})"
                        )
                        out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
                        terminated = True
                    elif name == "vm_cold_arith_mixed":
                        emit_spill_temps(out)
                        ca_sp = emit_spill_stack(out, cur_d)
                        ca_ip, ca_m = emit_cur_ip_ptr(out, cur_pc)
                        res_v = tg.next("ares")
                        is_bail = tg.next("abail")
                        l_b = tg.label("ab")
                        l_ok = tg.label("aok")
                        surviving = cur_d - 2
                        out.append(
                            f"  {res_v} = call i64 @llvmir_aot_arith_mixed(ptr %vm, ptr {ca_ip}, ptr {ca_sp}, ptr %fp_in, i64 {ca_m})"
                        )
                        out.append(f"  {is_bail} = icmp eq i64 {res_v}, {AOT_BAILOUT_SENTINEL}")
                        out.append(f"  br i1 {is_bail}, label %{l_b}, label %{l_ok}, !prof !1")
                        out.append(f"{l_b}:")
                        out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
                        out.append(f"{l_ok}:")
                        emit_reload(out, surviving)
                        out.append(f"  store i64 {res_v}, ptr %stk.{surviving}, align 8")
                        out.append(f"  br label %pc_{ins.next_pc}_entry")
                        terminated = True
                    elif name == "vm_cold_float_box":
                        emit_spill_temps(out)
                        fb_sp = emit_spill_stack(out, cur_d)
                        fb_ip, fb_m = emit_cur_ip_ptr(out, cur_pc)
                        res_v = tg.next("fres")
                        is_bail = tg.next("fbail")
                        l_b = tg.label("fb")
                        l_ok = tg.label("fok")
                        out.append(
                            f"  {res_v} = call i64 @llvmir_aot_float_box(ptr %vm, ptr {fb_ip}, ptr {fb_sp}, ptr %fp_in, i64 {fb_m}, double {args[0]})"
                        )
                        out.append(f"  {is_bail} = icmp eq i64 {res_v}, {AOT_BAILOUT_SENTINEL}")
                        out.append(f"  br i1 {is_bail}, label %{l_b}, label %{l_ok}, !prof !1")
                        out.append(f"{l_b}:")
                        out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
                        out.append(f"{l_ok}:")
                        emit_reload(out, cur_d)
                        out.append(f"  store i64 {res_v}, ptr %stk.{cur_d}, align 8")
                        out.append(f"  br label %pc_{ins.next_pc}_entry")
                        terminated = True
                    elif name == "vm_cold_marry_this_context":
                        emit_spill_temps(out)
                        mt_sp = emit_spill_stack(out, cur_d)
                        mt_ip, mt_m = emit_cur_ip_ptr(out, cur_pc)
                        out.append(
                            f"  call void @llvmir_aot_bail_marry_tc(ptr %vm, ptr {mt_ip}, ptr {mt_sp}, ptr %fp_in, i64 {mt_m})"
                        )
                        out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
                        terminated = True
                    elif name == "vm_cold_marry_for_closure":
                        emit_spill_temps(out)
                        mc_sp = emit_spill_stack(out, cur_d)
                        mc_ip, mc_m = emit_cur_ip_ptr(out, cur_pc)
                        out.append(
                            f"  call void @llvmir_aot_bail_marry_cl(ptr %vm, ptr {mc_ip}, ptr {mc_sp}, ptr %fp_in, i64 {mc_m}, i32 {args[0]})"
                        )
                        out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
                        terminated = True
                    elif name == "vm_cold_context_ivar":
                        emit_spill_temps(out)
                        ci_sp = emit_spill_stack(out, cur_d)
                        ci_ip, ci_m = emit_cur_ip_ptr(out, cur_pc)
                        out.append(
                            f"  call void @llvmir_aot_bail_ctx_ivar(ptr %vm, ptr {ci_ip}, ptr {ci_sp}, ptr %fp_in, i64 {ci_m}, i32 {args[0]})"
                        )
                        out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
                        terminated = True
                    else:
                        raise ValueError(f"Unhandled AOT returning intrinsic: {name} in {m['name']} op={op}")

                elif m_void:
                    name, arg_str = m_void.groups()
                    args = parse_args(arg_str)
                    if name == "vm_stack_push":
                        out.append(f"  store i64 {args[0]}, ptr %stk.{cur_d}, align 8")
                        cur_d += 1
                    elif name == "vm_stack_replace_top":
                        out.append(f"  store i64 {args[0]}, ptr %stk.{cur_d - 1}, align 8")
                    elif name == "vm_stack_drop":
                        cur_d -= int(args[0])
                    elif name == "vm_stack_flush":
                        emit_spill_stack(out, cur_d)
                        flushed_d = cur_d
                    elif name == "vm_stack_drop_dyn":
                        if op == 231:
                            if ins.raw_bytes[-1] > 127:
                                cur_d -= (ins.raw_bytes[-1] & 127)
                        elif op == 249:
                            b2 = ins.raw_bytes[-1]
                            cur_d -= (b2 & 63) + (1 if (b2 & 128) else 0)
                        else:
                            raise ValueError(f"vm_stack_drop_dyn in unexpected op {op}")
                    elif name in ("vm_set_temp", "vm_set_temp_dyn"):
                        if 208 <= op <= 215:
                            tidx = op - 208
                        elif op in (242, 245):
                            tidx = ins.raw_bytes[-1]
                        else:
                            tidx = int(args[0])
                        out.append(f"  store i64 {args[1]}, ptr %tmp.{tidx}, align 8")
                    elif name in ("vm_mem_stq", "vm_mem_stb"):
                        base_v, off_v, val_v = args[0], args[1], args[2]
                        ba = ah.oop_to_addr(out, tg, base_v)
                        if re.match(r"^-?\d+$", off_v):
                            c_off = int(off_v)
                            if name == "vm_mem_stq":
                                ah.st(out, tg, "i64", val_v, ba, c_off, 8)
                            else:
                                bv = tg.next("stb")
                                out.append(f"  {bv} = trunc i32 {val_v} to i8")
                                ah.st(out, tg, "i8", bv, ba, c_off, 1)
                        else:
                            pa = ah.add_i64(out, tg, ba, off_v)
                            if name == "vm_mem_stq":
                                ah.st(out, tg, "i64", val_v, pa, 0, 8)
                            else:
                                bv = tg.next("stb")
                                out.append(f"  {bv} = trunc i32 {val_v} to i8")
                                ah.st(out, tg, "i8", bv, pa, 0, 1)
                    else:
                        raise ValueError(f"Unhandled AOT void intrinsic: {name} in {m['name']} op={op}")
                else:
                    # Rewrite internal CFG label targets `label %prefix...` -> `label %prefixb_...`
                    ln = re.sub(
                        rf"label %{re.escape(prefix)}([a-zA-Z0-9_.]+)",
                        rf"label %{prefix}b_\1",
                        ln,
                    )
                    # Rewrite phi predecessor labels `[ ..., %prefix... ]` -> `[ ..., %prefixb_... ]`
                    if " phi " in ln:
                        ln = re.sub(
                            rf",\s*%{re.escape(prefix)}([a-zA-Z0-9_.]+)\s*\]",
                            rf", %{prefix}b_\1 ]",
                            ln,
                        )
                    out.append(ln)

    out.append("}")

    # When native --with-jit is enabled, emit a tiny 2-instruction VM-CC Entry-0 stub
    # that delegates to @llvmir_aot_exec_e0 in interp_pass1.o!
    if with_jit and target in ("x86_64", "aarch64"):
        cc = "ghccc" if target == "x86_64" else "preserve_nonecc"
        out.append(f"""
define internal {cc} i64 @llvmir_aot_e0_{mid}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
  %r = musttail call {cc} i64 @llvmir_aot_exec_e0(ptr %vm, ptr @llvmir_aot_fn_{mid}, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %r
}}""")

    return "\n".join(out), bool(osr_pcs)


def generate_aot_ir(
    canonical_ll: str,
    profile_json: str,
    target: str,
    target_os: str,
    address32: bool,
    with_jit: bool,
) -> str:
    funcs, prof_map, llvm_decls = parse_canonical_ll(canonical_ll)
    profile = json.load(open(profile_json, "r", encoding="utf-8"))
    methods = profile["methods"]
    is_wasm = target == "wasm64"
    nw = "" if is_wasm else " nounwind"
    hdr_key = ("wasm64", "emscripten") if is_wasm else (target, target_os)
    cc = "ghccc" if target == "x86_64" else "preserve_nonecc"

    parts: List[str] = [
        f"; Generated by src/llvmir/tools/lower_pass3_aot.py from {os.path.basename(canonical_ll)}",
        f"; Pass 3: Offline Whole-Method AOT ({target}/{target_os}, address32={address32}, with_jit={with_jit}, methods={len(methods)})",
        TARGET_HEADERS[hdr_key],
        "",
        "%struct.LLVMIRAotEntry = type { i64, i64, i32, i32, ptr, ptr, ptr }",
        "",
    ]

    if is_wasm:
        parts.append("@ioHeartbeatPollCountdown = external global i32, align 4")
    if with_jit and not is_wasm:
        parts.append(
            f"declare {cc} i64 @llvmir_aot_exec_e0(ptr, ptr, ptr, ptr, i64, i64) nounwind"
        )

    parts.extend([
        f"declare void @llvmir_rt_generic(ptr, ptr, ptr, ptr, i64) cold noinline{nw}",
        f"declare void @llvmir_rt_exec_method(ptr, ptr, ptr, ptr, i64, ptr, i32) cold noinline{nw}",
        f"declare void @llvmir_rt_overflow(ptr, ptr, ptr, ptr, i64) cold noinline{nw}",
        f"declare void @llvmir_rt_return(ptr, ptr, ptr, ptr, i64, i64, i32) cold noinline{nw}",
        f"declare i32  @llvmir_rt_arith_mixed(ptr, ptr, ptr, ptr, i64) cold noinline{nw}",
        f"declare void @llvmir_rt_float_box(ptr, ptr, ptr, ptr, i64, double) cold noinline{nw}",
        f"declare void @llvmir_rt_marry_this_context(ptr, ptr, ptr, ptr, i64) cold noinline{nw}",
        f"declare void @llvmir_rt_marry_for_closure(ptr, ptr, ptr, ptr, i64, i32) cold noinline{nw}",
        f"declare void @llvmir_rt_context_ivar(ptr, ptr, ptr, ptr, i64, i32) cold noinline{nw}",
        f"declare i32  @llvmir_rt_aot_events(ptr, ptr, ptr, ptr, i64, i32) cold noinline{nw}",
        f"declare i32  @llvmir_rt_aot_prim(ptr, ptr, ptr, ptr, i64, ptr, i32) cold noinline{nw}",
        f"declare i32  @llvmir_rt_aot_send_miss(ptr, ptr, ptr, ptr, i64, i64, i32, i32, i32) cold noinline{nw}",
        "",
    ])
    for decl in llvm_decls:
        parts.append(decl)
    parts.append("")

    # Emit exact bytecode constant arrays for byte-for-byte memcmp verification
    for m in methods:
        mid = m["id"]
        bc = m["bytecodes"]
        arr_elems = ", ".join(f"i8 {b}" for b in bc)
        parts.append(f"@llvmir_aot_bc_{mid} = private unnamed_addr constant [{len(bc)} x i8] [ {arr_elems} ], align 1")
    parts.append("")

    # Emit shared AOT runtime helpers
    parts.append(emit_shared_helpers(target, address32, with_jit))
    parts.append("")

    # Emit all AOT method functions
    has_osr_map: Dict[int, bool] = {}
    for m in methods:
        m_ir, has_osr = lower_method_aot(m, funcs, prof_map, target, address32, with_jit)
        has_osr_map[m["id"]] = has_osr
        parts.append(m_ir)
        parts.append("")

    # Emit exported AOT table (matched by FNV-1a 64-bit hash + header_oop + bc_len + memcmp!)
    tbl_entries: List[str] = []
    for m in methods:
        mid = m["id"]
        h64 = int(m["fnv1a_64"], 16)
        # Signed 64-bit representation for LLVM IR i64 literal
        h64_s = h64 - (1 << 64) if h64 >= (1 << 63) else h64
        hd = int(m["header_oop"], 16)
        hd_s = hd - (1 << 64) if hd >= (1 << 63) else hd
        blen = len(m["bytecodes"])
        mflags = 1 if has_osr_map[mid] else 0
        jit_e0_sym = f"@llvmir_aot_e0_{mid}" if (with_jit and not is_wasm) else "null"
        tbl_entries.append(
            f"  %struct.LLVMIRAotEntry {{ i64 {h64_s}, i64 {hd_s}, i32 {blen}, i32 {mflags}, ptr @llvmir_aot_bc_{mid}, ptr @llvmir_aot_fn_{mid}, ptr {jit_e0_sym} }}"
        )

    n_m = len(methods)
    parts.append(f"@llvmir_aot_table = dso_local constant [{n_m} x %struct.LLVMIRAotEntry] [")
    parts.append(",\n".join(tbl_entries))
    parts.append("], align 8")
    parts.append(f"@llvmir_aot_table_count = dso_local constant i32 {n_m}, align 4")
    parts.append("")
    parts.append('!0 = !{!"branch_weights", i32 2000, i32 1}')
    parts.append('!1 = !{!"branch_weights", i32 1, i32 2000}')
    parts.append("")
    return "\n".join(parts)


def main() -> None:
    ap = argparse.ArgumentParser(description="Pass 3 Offline Whole-Method AOT lowerer (x86_64, aarch64, wasm64)")
    ap.add_argument("canonical_ll", help="Input canonical LLVM IR (.ll)")
    ap.add_argument("profile_json", help="Input curated AOT method profile JSON")
    ap.add_argument("--target", choices=["x86_64", "aarch64", "wasm64"], required=True, help="Target architecture")
    ap.add_argument("--os", choices=["linux", "darwin", "emscripten"], default="linux", help="Target OS ABI")
    ap.add_argument("--address32", action="store_true", help="Wasm MEMORY64=2: native i32 address locals")
    ap.add_argument("--with-jit", action="store_true", help="Native: also emit Pass 2 JIT Entry-0 wrappers")
    ap.add_argument("-o", "--output", required=True, help="Output AOT LLVM IR (.ll)")
    args = ap.parse_args()

    ir_text = generate_aot_ir(
        args.canonical_ll,
        args.profile_json,
        target=args.target,
        target_os=args.os,
        address32=args.address32,
        with_jit=args.with_jit,
    )
    try:
        prev = open(args.output, "r", encoding="utf-8").read()
    except OSError:
        prev = None
    if prev != ir_text:
        open(args.output, "w", encoding="utf-8").write(ir_text)


if __name__ == "__main__":
    main()
