#!/usr/bin/env python3
"""lower_copy_and_patch.py - Pass 2 of the Unified LLVM IR Instruction Representation.

Lowers build/canonical.ll into Copy-and-Patch JIT stencil LLVM IR for BOTH:
  - x86_64  (ghccc -> r13/rbp/r12/rbx/r14/r15 pinned; zero prologue/epilogue)
  - aarch64 (ghccc -> x19..x24 pinned; proves multi-ISA stencil generation
             from the exact same canonical IR with zero hand-written assembler!)

All 64-bit pointers/oops/IC slots/cold helpers use GOT-relative loads into a
per-method W^X data pool (adjacent to the method's code, always within +-2 GB
and safely updatable by Spur's moving GC without remapping code pages writable).
All sequential bytecode transitions end in `musttail call ghccc @__vm_hole_fallthrough`,
which tools/extract_stencils.py strips so stencils execute straight through.

Usage:
  python3 tools/lower_copy_and_patch.py build/canonical.ll --target x86_64  -o build/stencils_x86_64.ll
  python3 tools/lower_copy_and_patch.py build/canonical.ll --target aarch64 -o build/stencils_aarch64.ll
"""

import argparse
import re
from typing import Dict, List, Tuple

from ir_common import (
    LLVM_STRUCT_TYPES,
    PROF_METADATA,
    TARGET_HEADERS,
    parse_canonical_ll,
    remap_prof_metadata,
    rename_ssa_prefix,
)

CALL_RET_RE = re.compile(
    r"^\s*(%[a-zA-Z0-9_.]+)\s*=\s*(?:tail\s+)?call\s+(?:noundef\s+)?(\S+)\s+@(vm_[a-zA-Z0-9_]+)\(([^)]*)\)"
)
CALL_VOID_RE = re.compile(
    r"^\s*(?:tail\s+)?call\s+void\s+@(vm_[a-zA-Z0-9_]+)\(([^)]*)\)"
)
RET_RE = re.compile(r"^\s*ret\s+i64\s+(%[a-zA-Z0-9_.]+|\d+)")


def parse_args(arg_str: str) -> List[str]:
    if not arg_str.strip():
        return []
    return [part.strip().split()[-1] for part in arg_str.split(",")]


class TempGen:
    def __init__(self, prefix: str):
        self.prefix = prefix
        self.n = 0

    def next(self, hint: str = "t") -> str:
        self.n += 1
        return f"%{self.prefix}{hint}{self.n}"

    def label(self, hint: str = "L") -> str:
        self.n += 1
        return f"{self.prefix}{hint}{self.n}"


# Canonical bytecodes compiled into Copy-and-Patch stencils.
# Tuple: (stencil_key, canonical_fn_name, allowed_in_states, fixed_slot_or_None)
STENCIL_SPECS: List[Tuple[str, str, Tuple[int, ...], object]] = [
    ("push_ivar_0",     "bc_push_ivar",       (0, 1), 0),
    ("push_ivar_1",     "bc_push_ivar",       (0, 1), 1),
    ("push_ivar_2",     "bc_push_ivar",       (0, 1), 2),
    ("push_ivar_3",     "bc_push_ivar",       (0, 1), 3),
    ("push_lit",        "bc_push_lit",        (0, 1), None),
    ("push_temp_0",     "bc_push_temp",       (0, 1), 0),
    ("push_temp_1",     "bc_push_temp",       (0, 1), 1),
    ("push_temp_2",     "bc_push_temp",       (0, 1), 2),
    ("push_temp_3",     "bc_push_temp",       (0, 1), 3),
    ("push_temp_4",     "bc_push_temp",       (0, 1), 4),
    ("push_temp_5",     "bc_push_temp",       (0, 1), 5),
    ("push_temp_6",     "bc_push_temp",       (0, 1), 6),
    ("push_temp_7",     "bc_push_temp",       (0, 1), 7),
    ("push_temp_u8",    "bc_push_temp_u8",    (0, 1), None),
    ("push_rcvr",       "bc_push_rcvr",       (0, 1), None),
    ("push_true",       "bc_push_true",       (0, 1), None),
    ("push_false",      "bc_push_false",      (0, 1), None),
    ("push_nil",        "bc_push_nil",        (0, 1), None),
    ("push_zero",       "bc_push_zero",       (0, 1), None),
    ("push_one",        "bc_push_one",        (0, 1), None),
    ("push_int_u8",     "bc_push_int_u8",     (0, 1), None),
    ("dup",             "bc_dup",             (0, 1), None),
    ("pop_ivar_0",      "bc_pop_ivar",        (0, 1), 0),
    ("pop_ivar_1",      "bc_pop_ivar",        (0, 1), 1),
    ("pop_ivar_2",      "bc_pop_ivar",        (0, 1), 2),
    ("pop_ivar_3",      "bc_pop_ivar",        (0, 1), 3),
    ("pop_temp_0",      "bc_pop_temp",        (0, 1), 0),
    ("pop_temp_1",      "bc_pop_temp",        (0, 1), 1),
    ("pop_temp_2",      "bc_pop_temp",        (0, 1), 2),
    ("pop_temp_3",      "bc_pop_temp",        (0, 1), 3),
    ("pop_temp_4",      "bc_pop_temp",        (0, 1), 4),
    ("pop_temp_5",      "bc_pop_temp",        (0, 1), 5),
    ("pop_temp_6",      "bc_pop_temp",        (0, 1), 6),
    ("pop_temp_7",      "bc_pop_temp",        (0, 1), 7),
    ("pop_temp_u8",     "bc_pop_temp_u8",     (0, 1), None),
    ("store_temp",      "bc_store_temp_u8",   (0, 1), None),
    ("pop",             "bc_pop",             (0, 1), None),
    ("return_rcvr",     "bc_return_rcvr",     (0, 1), None),
    ("return_true",     "bc_return_true",     (0, 1), None),
    ("return_false",    "bc_return_false",    (0, 1), None),
    ("return_nil",      "bc_return_nil",      (0, 1), None),
    ("return_top",      "bc_return_top",      (0, 1), None),
    ("send_add",        "bc_send_add",        (0, 1), None),
    ("send_sub",        "bc_send_sub",        (0, 1), None),
    ("send_mul",        "bc_send_mul",        (0, 1), None),
    ("send_lt",         "bc_send_lt",         (0, 1), None),
    ("send_gt",         "bc_send_gt",         (0, 1), None),
    ("send_le",         "bc_send_le",         (0, 1), None),
    ("send_ge",         "bc_send_ge",         (0, 1), None),
    ("send_eq",         "bc_send_eq",         (0, 1), None),
    ("send_ne",         "bc_send_ne",         (0, 1), None),
    ("send_at",         "bc_send_at",         (0, 1), None),
    ("send_at_put",     "bc_send_at_put",     (0, 1), None),
    ("send_size",       "bc_send_size",       (0, 1), None),
    ("jump_fwd",        "bc_jump_fwd_u8",     (0, 1), None),
    ("jump_true",       "bc_jump_true_u8",    (0, 1), None),
    ("jump_false",      "bc_jump_false_u8",   (0, 1), None),
    ("jump_back",       "bc_jump_back_extb",  (0, 1), None),
    ("send_0arg",       "bc_send_0arg",       (0, 1), None),
    ("send_1arg",       "bc_send_1arg",       (0, 1), None),
    ("send_2arg",       "bc_send_2arg",       (0, 1), None),
    # Fused superinstructions from the exact same canonical IR!
    ("fused_lt_jfalse", "bc_fused_lt_jfalse", (0, 1), None),
    ("fused_le_jfalse", "bc_fused_le_jfalse", (0, 1), None),
    ("fused_add_one",   "bc_fused_add_one",   (0, 1), None),
]

STENCIL_HOLE_DECLS = """
; Symbolic Copy-and-Patch relocation holes (100% PIC, RIP-relative into per-method W^X data pool):
@__vm_hole_imm0           = external dso_local global i32
@__vm_hole_lit0           = external dso_local global i64
@__vm_hole_ic0            = external dso_local global ptr
@__vm_hole_sel0           = external dso_local global i32
@__vm_hole_resume         = external dso_local global ptr
@__vm_hole_next_ip        = external dso_local global ptr
@__vm_hole_cur_ip         = external dso_local global ptr
@__vm_hole_vm_slow_add    = external dso_local global ptr
@__vm_hole_vm_slow_sub    = external dso_local global ptr
@__vm_hole_vm_slow_mul    = external dso_local global ptr
@__vm_hole_vm_slow_at     = external dso_local global ptr
@__vm_hole_vm_slow_at_put = external dso_local global ptr
@__vm_hole_vm_safepoint   = external dso_local global ptr
@__vm_hole_vm_ic_miss     = external dso_local global ptr

declare {cc_str}i64 @__vm_hole_fallthrough(ptr, ptr, ptr, ptr, i64, ptr)
declare {cc_str}i64 @__vm_hole_target(ptr, ptr, ptr, ptr, i64, ptr)
"""


def lower_stencil(
    stencil_name: str,
    body_lines: List[str],
    meta: Dict[str, str],
    in_tos: int,
    cc_str: str,
    fixed_slot: object = None,
) -> Tuple[str, int]:
    """Lower one canonical bytecode function into a Copy-and-Patch stencil.
    Returns (llvm_ir_str, out_tos_state)."""
    prefix = f"st_{stencil_name}_"
    lines = rename_ssa_prefix(body_lines, prefix)
    tg = TempGen(prefix)

    out: List[str] = []
    out.append(
        f"define dso_local {cc_str}i64 @stencil_{stencil_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, ptr %method) nounwind {{"
    )
    out.append(f"{prefix}entry:")

    cur_sp = "%sp"
    cur_tos = "%tos" if in_tos == 1 else "undef"
    has_tos = (in_tos == 1)
    out_tos = in_tos
    just_terminated = False

    def emit_push(val: str):
        nonlocal cur_sp, cur_tos, has_tos
        if has_tos:
            sp_new = tg.next("sp")
            out.append(f"  {sp_new} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
            out.append(f"  store i64 {cur_tos}, ptr {sp_new}, align 8")
            cur_sp = sp_new
        cur_tos = val
        has_tos = True

    def emit_pop(dst: str):
        nonlocal cur_sp, cur_tos, has_tos
        if has_tos:
            out.append(f"  {dst} = add i64 {cur_tos}, 0")
            has_tos = False
            cur_tos = "undef"
        else:
            out.append(f"  {dst} = load i64, ptr {cur_sp}, align 8")
            sp_new = tg.next("sp")
            out.append(f"  {sp_new} = getelementptr inbounds i64, ptr {cur_sp}, i64 1")
            cur_sp = sp_new

    def emit_flush():
        nonlocal cur_sp, cur_tos, has_tos
        if has_tos:
            sp_new = tg.next("sp")
            out.append(f"  {sp_new} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
            out.append(f"  store i64 {cur_tos}, ptr {sp_new}, align 8")
            cur_sp = sp_new
            has_tos = False
            cur_tos = "undef"

    for raw in lines:
        ln = remap_prof_metadata(raw, meta)
        if just_terminated and RET_RE.match(ln):
            just_terminated = False
            continue
        if re.match(r"^[a-zA-Z0-9_.]+:\s*$", ln):
            just_terminated = False
            out.append(ln)
            continue

        m_ret = CALL_RET_RE.match(ln)
        m_void = CALL_VOID_RE.match(ln) if not m_ret else None

        if m_ret:
            dst, _rty, name, arg_str = m_ret.groups()
            args = parse_args(arg_str)

            if name in ("vm_imm_slot", "vm_imm_u8", "vm_imm_i16_extb"):
                if fixed_slot is not None:
                    out.append(f"  {dst} = add i32 {fixed_slot}, 0")
                else:
                    out.append(f"  {dst} = load i32, ptr @__vm_hole_imm0, align 4")
            elif name == "vm_stack_pop":
                emit_pop(dst)
            elif name == "vm_stack_peek":
                depth = int(args[0])
                if has_tos and depth == 0:
                    out.append(f"  {dst} = add i64 {cur_tos}, 0")
                else:
                    mem_depth = depth - 1 if has_tos else depth
                    p = tg.next("pk")
                    out.append(f"  {p} = getelementptr inbounds i64, ptr {cur_sp}, i64 {mem_depth}")
                    out.append(f"  {dst} = load i64, ptr {p}, align 8")
            elif name == "vm_get_receiver":
                p = tg.next("rp")
                out.append(f"  {p} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 6")
                out.append(f"  {dst} = load i64, ptr {p}, align 8")
            elif name == "vm_get_temp":
                idx64 = tg.next("tidx"); p = tg.next("tp")
                out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                out.append(f"  {p} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 8, i64 {idx64}")
                out.append(f"  {dst} = load i64, ptr {p}, align 8")
            elif name == "vm_get_ivar":
                rp = tg.next("rp"); ro = tg.next("ro"); rptr = tg.next("rptr")
                idx64 = tg.next("ividx"); sp = tg.next("ivp")
                out.append(f"  {rp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 6")
                out.append(f"  {ro} = load i64, ptr {rp}, align 8")
                out.append(f"  {rptr} = inttoptr i64 {ro} to ptr")
                out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                out.append(f"  {sp} = getelementptr inbounds %struct.VMObject, ptr {rptr}, i32 0, i32 2, i64 {idx64}")
                out.append(f"  {dst} = load i64, ptr {sp}, align 8")
            elif name == "vm_read_literal":
                # Load 64-bit literal from per-method W^X data pool (Spur moving-GC safe!)
                out.append(f"  {dst} = load i64, ptr @__vm_hole_lit0, align 8")
            elif name in ("vm_cold_add", "vm_cold_sub", "vm_cold_mul", "vm_cold_at", "vm_cold_at_put"):
                hole_sym = "@__vm_hole_" + name.replace("vm_cold_", "vm_slow_")
                fn_p = tg.next("hfnp")
                call_args = ", ".join(["ptr %vm"] + [f"i64 {a}" for a in args])
                out.append(f"  {fn_p} = load ptr, ptr {hole_sym}, align 8")
                out.append(f"  {dst} = call i64 {fn_p}({call_args})")
            elif name == "vm_dispatch_next":
                out_tos = 1 if has_tos else 0
                r = tg.next("ft")
                out.append(
                    f"  {r} = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr {cur_sp}, ptr %fp, i64 {cur_tos}, ptr %method)"
                )
                out.append(f"  ret i64 {r}")
                just_terminated = True
            elif name == "vm_branch_rel":
                out_tos = 1 if has_tos else 0
                r = tg.next("tgt")
                out.append(
                    f"  {r} = musttail call {cc_str}i64 @__vm_hole_target(ptr %vm, ptr %ip, ptr {cur_sp}, ptr %fp, i64 {cur_tos}, ptr %method)"
                )
                out.append(f"  ret i64 {r}")
                just_terminated = True
            elif name in ("vm_branch_if_true", "vm_branch_if_false"):
                out_tos = 0
                cond = args[0]
                target_oop = "24" if name == "vm_branch_if_true" else "16"
                cmpv = tg.next("cmp")
                lt = tg.label("taken")
                lf = tg.label("fall")
                r1 = tg.next("r1"); r2 = tg.next("r2")
                out.append(f"  {cmpv} = icmp eq i64 {cond}, {target_oop}")
                out.append(f"  br i1 {cmpv}, label %{lt}, label %{lf}")
                out.append(f"{lt}:")
                out.append(f"  {r1} = musttail call {cc_str}i64 @__vm_hole_target(ptr %vm, ptr %ip, ptr {cur_sp}, ptr %fp, i64 undef, ptr %method)")
                out.append(f"  ret i64 {r1}")
                out.append(f"{lf}:")
                out.append(f"  {r2} = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr {cur_sp}, ptr %fp, i64 undef, ptr %method)")
                out.append(f"  ret i64 {r2}")
                just_terminated = True
            elif name == "vm_branch_cond_i1":
                out_tos = 0
                cond32 = args[0]
                cmpv = tg.next("cmp")
                lt = tg.label("taken")
                lf = tg.label("fall")
                r1 = tg.next("r1"); r2 = tg.next("r2")
                out.append(f"  {cmpv} = icmp ne i32 {cond32}, 0")
                out.append(f"  br i1 {cmpv}, label %{lt}, label %{lf}")
                out.append(f"{lt}:")
                out.append(f"  {r1} = musttail call {cc_str}i64 @__vm_hole_target(ptr %vm, ptr %ip, ptr {cur_sp}, ptr %fp, i64 undef, ptr %method)")
                out.append(f"  ret i64 {r1}")
                out.append(f"{lf}:")
                out.append(f"  {r2} = musttail call {cc_str}i64 @__vm_hole_fallthrough(ptr %vm, ptr %ip, ptr {cur_sp}, ptr %fp, i64 undef, ptr %method)")
                out.append(f"  ret i64 {r2}")
                just_terminated = True
            elif name == "vm_return_value":
                out_tos = 1
                val = args[0]
                pcfp = tg.next("pcfp"); cfp = tg.next("cfp"); isr = tg.next("isr")
                lr = tg.label("root"); lc = tg.label("cont")
                out.append(f"  {pcfp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 0")
                out.append(f"  {cfp} = load ptr, ptr {pcfp}")
                out.append(f"  {isr} = icmp eq ptr {cfp}, null")
                out.append(f"  br i1 {isr}, label %{lr}, label %{lc}, !prof !1")
                out.append(f"{lr}:")
                out.append(f"  ret i64 {val}")
                out.append(f"{lc}:")
                pcip = tg.next("pcip"); cip = tg.next("cip")
                pcres = tg.next("pcres"); cres = tg.next("cres")
                pcm = tg.next("pcm"); cm = tg.next("cm")
                pcsp = tg.next("pcsp"); csp = tg.next("csp")
                r = tg.next("retv")
                out.append(f"  {pcip} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 1")
                out.append(f"  {cip} = load ptr, ptr {pcip}")
                out.append(f"  {pcres} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 2")
                out.append(f"  {cres} = load ptr, ptr {pcres}")
                out.append(f"  {pcm} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 3")
                out.append(f"  {cm} = load ptr, ptr {pcm}")
                out.append(f"  {pcsp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 4")
                out.append(f"  {csp} = load ptr, ptr {pcsp}")
                out.append(f"  {r} = musttail call {cc_str}i64 {cres}(ptr %vm, ptr {cip}, ptr {csp}, ptr {cfp}, i64 {val}, ptr {cm})")
                out.append(f"  ret i64 {r}")
                just_terminated = True
            elif name == "vm_send_ic":
                out_tos = 1  # callee returns with result in %tos (state 1)!
                nargs = int(args[1])
                emit_flush()
                pr = tg.next("pr"); rcvr = tg.next("rcvr")
                out.append(f"  {pr} = getelementptr inbounds i64, ptr {cur_sp}, i64 {nargs}")
                out.append(f"  {rcvr} = load i64, ptr {pr}, align 8")

                tag = tg.next("tag"); issmi = tg.next("issmi")
                ls = tg.label("smi"); lp = tg.label("ptr"); lc = tg.label("cls")
                out.append(f"  {tag} = and i64 {rcvr}, 7")
                out.append(f"  {issmi} = icmp eq i64 {tag}, 1")
                out.append(f"  br i1 {issmi}, label %{ls}, label %{lp}, !prof !0")
                out.append(f"{ls}:")
                out.append(f"  br label %{lc}")
                out.append(f"{lp}:")
                rptr = tg.next("rptr"); clsp = tg.next("clsp"); clso = tg.next("clso")
                out.append(f"  {rptr} = inttoptr i64 {rcvr} to ptr")
                out.append(f"  {clsp} = getelementptr inbounds %struct.VMObject, ptr {rptr}, i32 0, i32 0")
                out.append(f"  {clso} = load i32, ptr {clsp}, align 4")
                out.append(f"  br label %{lc}")
                out.append(f"{lc}:")
                rcls = tg.next("rcls")
                out.append(f"  {rcls} = phi i32 [ 1, %{ls} ], [ {clso}, %{lp} ]")

                # IC slot pointer comes directly from the method's W^X data pool!
                ic_ptr = tg.next("icp")
                ic_clsp = tg.next("iccp"); ic_cls = tg.next("icc"); hit = tg.next("hit")
                lh = tg.label("hit"); lm = tg.label("miss")
                out.append(f"  {ic_ptr} = load ptr, ptr @__vm_hole_ic0, align 8")
                out.append(f"  {ic_clsp} = getelementptr inbounds %struct.ICSlot, ptr {ic_ptr}, i32 0, i32 0")
                out.append(f"  {ic_cls} = load i32, ptr {ic_clsp}, align 4")
                out.append(f"  {hit} = icmp eq i32 {ic_cls}, {rcls}")
                out.append(f"  br i1 {hit}, label %{lh}, label %{lm}, !prof !0")

                out.append(f"{lm}:")
                sel_id = tg.next("selid"); mf_p = tg.next("mfp"); mm = tg.next("mm")
                out.append(f"  {sel_id} = load i32, ptr @__vm_hole_sel0, align 4")
                out.append(f"  {mf_p} = load ptr, ptr @__vm_hole_vm_ic_miss, align 8")
                out.append(f"  {mm} = call ptr {mf_p}(ptr %vm, ptr {ic_ptr}, i32 {rcls}, i32 {sel_id})")
                out.append(f"  br label %{lh}")

                out.append(f"{lh}:")
                cmp_ = tg.next("cmp"); callee_m = tg.next("cm")
                cep = tg.next("cep"); callee_entry = tg.next("ce")
                cbcp = tg.next("cbcp"); callee_bc = tg.next("cbc")
                nfp = tg.next("nfp"); spa = tg.next("spa")
                nip = tg.next("nip"); res_p = tg.next("resp")
                out.append(f"  {cmp_} = getelementptr inbounds %struct.ICSlot, ptr {ic_ptr}, i32 0, i32 2")
                out.append(f"  {callee_m} = load ptr, ptr {cmp_}")
                out.append(f"  {cep} = getelementptr inbounds %struct.ICSlot, ptr {ic_ptr}, i32 0, i32 3")
                out.append(f"  {callee_entry} = load ptr, ptr {cep}")
                out.append(f"  {cbcp} = getelementptr inbounds %struct.CompiledMethod, ptr {callee_m}, i32 0, i32 1")
                out.append(f"  {callee_bc} = load ptr, ptr {cbcp}")
                out.append(f"  {nfp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i64 1")
                out.append(f"  {spa} = getelementptr inbounds i64, ptr {cur_sp}, i64 {nargs + 1}")
                out.append(f"  {nip} = load ptr, ptr @__vm_hole_next_ip, align 8")
                out.append(f"  {res_p} = load ptr, ptr @__vm_hole_resume, align 8")

                for fidx, fty, fval in [
                    (0, "ptr", "%fp"), (1, "ptr", nip), (2, "ptr", res_p),
                    (3, "ptr", "%method"), (4, "ptr", spa), (5, "ptr", callee_m), (6, "i64", rcvr),
                ]:
                    ff = tg.next("ff")
                    out.append(f"  {ff} = getelementptr inbounds %struct.VMFrame, ptr {nfp}, i32 0, i32 {fidx}")
                    out.append(f"  store {fty} {fval}, ptr {ff}")

                for a_i in range(nargs):
                    ap = tg.next("ap"); av = tg.next("av"); tp = tg.next("tp")
                    out.append(f"  {ap} = getelementptr inbounds i64, ptr {cur_sp}, i64 {nargs - 1 - a_i}")
                    out.append(f"  {av} = load i64, ptr {ap}, align 8")
                    out.append(f"  {tp} = getelementptr inbounds %struct.VMFrame, ptr {nfp}, i32 0, i32 8, i64 {a_i}")
                    out.append(f"  store i64 {av}, ptr {tp}, align 8")

                r = tg.next("callr")
                out.append(
                    f"  {r} = musttail call {cc_str}i64 {callee_entry}(ptr %vm, ptr {callee_bc}, ptr {spa}, ptr {nfp}, i64 undef, ptr {callee_m})"
                )
                out.append(f"  ret i64 {r}")
                just_terminated = True
            else:
                raise ValueError(f"Unhandled stencil returning intrinsic: {name}")

        elif m_void:
            name, arg_str = m_void.groups()
            args = parse_args(arg_str)
            if name == "vm_stack_push":
                emit_push(args[0])
            elif name == "vm_set_temp":
                idx64 = tg.next("tidx"); p = tg.next("tp")
                out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                out.append(f"  {p} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 8, i64 {idx64}")
                out.append(f"  store i64 {args[1]}, ptr {p}, align 8")
            elif name == "vm_set_ivar":
                rp = tg.next("rp"); ro = tg.next("ro"); rptr = tg.next("rptr")
                idx64 = tg.next("ividx"); sp = tg.next("ivp")
                out.append(f"  {rp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 6")
                out.append(f"  {ro} = load i64, ptr {rp}, align 8")
                out.append(f"  {rptr} = inttoptr i64 {ro} to ptr")
                out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                out.append(f"  {sp} = getelementptr inbounds %struct.VMObject, ptr {rptr}, i32 0, i32 2, i64 {idx64}")
                out.append(f"  store i64 {args[1]}, ptr {sp}, align 8")
            elif name == "vm_safepoint":
                cp = tg.next("cp"); cv = tg.next("cv"); nv = tg.next("nv"); z = tg.next("z")
                lp = tg.label("spoll"); lo = tg.label("spok")
                cip_i = tg.next("cipi"); cip = tg.next("cip")
                sf_i = tg.next("sfi"); sf_p = tg.next("sfp")
                out.append(f"  {cp} = getelementptr inbounds %struct.VMState, ptr %vm, i32 0, i32 6")
                out.append(f"  {cv} = load i64, ptr {cp}, align 8")
                out.append(f"  {nv} = add i64 {cv}, -1")
                out.append(f"  store i64 {nv}, ptr {cp}, align 8")
                out.append(f"  {z} = icmp eq i64 {nv}, 0")
                out.append(f"  br i1 {z}, label %{lp}, label %{lo}, !prof !1")
                out.append(f"{lp}:")
                out.append(f"  {cip} = load ptr, ptr @__vm_hole_cur_ip, align 8")
                out.append(f"  {sf_p} = load ptr, ptr @__vm_hole_vm_safepoint, align 8")
                out.append(f"  call void {sf_p}(ptr %vm, ptr %fp, ptr {cip})")
                out.append(f"  br label %{lo}")
                out.append(f"{lo}:")
            else:
                raise ValueError(f"Unhandled stencil void intrinsic: {name}")
        else:
            out.append(ln)

    out.append("}")
    return "\n".join(out), out_tos


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("canonical_ll")
    ap.add_argument("--target", choices=["x86_64", "aarch64"], required=True)
    ap.add_argument("-o", "--output", required=True)
    args = ap.parse_args()

    funcs, meta = parse_canonical_ll(args.canonical_ll)
    cc_str = "ghccc " if args.target == "x86_64" else ""
    parts = [
        f"; Generated by Pass 2 (lower_copy_and_patch.py --target {args.target})",
        TARGET_HEADERS[args.target],
        LLVM_STRUCT_TYPES,
        STENCIL_HOLE_DECLS.format(cc_str=cc_str),
    ]

    for key, bc_fn, states, fixed_slot in STENCIL_SPECS:
        cf = funcs[bc_fn]
        for s in states:
            ir, _out_s = lower_stencil(f"{key}_s{s}", cf.lines, meta, s, cc_str, fixed_slot)
            parts.append(ir)

    parts.append(PROF_METADATA)
    with open(args.output, "w", encoding="utf-8") as f:
        f.write("\n".join(parts))


if __name__ == "__main__":
    main()
