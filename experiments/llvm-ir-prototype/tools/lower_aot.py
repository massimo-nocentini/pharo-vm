#!/usr/bin/env python3
"""lower_aot.py - Pass 3 of the Unified LLVM IR Instruction Representation.

Offline Whole-Method AOT compiler (both native x86-64 and WebAssembly wasm32):
Reads `build/canonical.ll` (SINGLE SOURCE OF TRUTH) and `build/methods.json`,
stitches the canonical instruction LLVM IR for every bytecode of each method into
one unified LLVM IR function (turning bytecode jumps into real SSA CFG branches,
promoting expression-stack slots and temps to SSA registers via `opt -O3`), while
preserving uniform VMFrame activation records and full cross-tier interoperability!

Usage:
  python3 tools/lower_aot.py build/canonical.ll build/methods.json --target x86_64 -o build/aot_x86_64.ll
  python3 tools/lower_aot.py build/canonical.ll build/methods.json --target wasm32 -o build/aot_wasm32.ll
"""

import argparse
import json
import re
from typing import Dict, List

from ir_common import (
    LLVM_RUNTIME_DECLS,
    LLVM_STRUCT_TYPES,
    OPCODE_TABLE,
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


def lower_method_aot(m: dict, funcs: dict, meta: Dict[str, str], target: str) -> str:
    cc = "ghccc" if target in ("x86_64", "aarch64") else ""
    cc_str = f"{cc} " if cc else ""
    mname = m["name"]
    bc: List[int] = m["bytecodes"]
    n_temps = max(m["num_temps"], m["num_args"])

    # Decode bytecode stream into (pc, op, blen, imm_val)
    insns = []
    pc = 0
    while pc < len(bc):
        op = bc[pc]
        bc_fn, imm_mode, slot_val, blen = OPCODE_TABLE[op]
        if imm_mode == "slot":
            imm = slot_val
        elif imm_mode == "u8":
            imm = bc[pc + 1]
        elif imm_mode == "extb":
            hi = bc[pc + 1]
            if hi >= 128:
                hi -= 256
            imm = (hi << 8) + bc[pc + 3]
        else:
            imm = 0
        insns.append((pc, op, bc_fn, blen, imm))
        pc += blen

    # Identify static stack depth at each PC so expression-stack slots become pure allocas
    # that LLVM mem2reg promotes 100% into SSA registers!
    # We use a local alloca array `[16 x i64]` + static stack depth per PC (computed by worklist).
    depth_at: Dict[int, int] = {0: 0}
    work = [0]
    insn_by_pc = {x[0]: x for x in insns}

    STACK_DELTA = {
        "bc_push_ivar": 1, "bc_push_lit": 1, "bc_push_lit_u8": 1,
        "bc_push_temp": 1, "bc_push_temp_u8": 1, "bc_push_rcvr": 1,
        "bc_push_true": 1, "bc_push_false": 1, "bc_push_nil": 1,
        "bc_push_zero": 1, "bc_push_one": 1, "bc_push_int_u8": 1, "bc_dup": 1,
        "bc_pop_ivar": -1, "bc_pop_temp": -1, "bc_pop_temp_u8": -1,
        "bc_store_temp_u8": 0, "bc_pop": -1,
        "bc_return_rcvr": 0, "bc_return_true": 0, "bc_return_false": 0,
        "bc_return_nil": 0, "bc_return_top": -1,
        "bc_send_add": -1, "bc_send_sub": -1, "bc_send_mul": -1,
        "bc_send_lt": -1, "bc_send_gt": -1, "bc_send_le": -1,
        "bc_send_ge": -1, "bc_send_eq": -1, "bc_send_ne": -1,
        "bc_send_at": -1, "bc_send_at_put": -2, "bc_send_size": 0,
        "bc_jump_fwd_u8": 0, "bc_jump_true_u8": -1, "bc_jump_false_u8": -1,
        "bc_jump_back_extb": 0,
        "bc_send_0arg": 0, "bc_send_1arg": -1, "bc_send_2arg": -2,
    }

    while work:
        cur = work.pop()
        if cur not in insn_by_pc:
            continue
        _pc, op, bc_fn, blen, imm = insn_by_pc[cur]
        d_out = depth_at[cur] + STACK_DELTA[bc_fn]
        succs = []
        if bc_fn in ("bc_jump_fwd_u8", "bc_jump_back_extb"):
            succs.append(cur + blen + imm)
        elif bc_fn in ("bc_jump_true_u8", "bc_jump_false_u8"):
            succs.append(cur + blen + imm)
            succs.append(cur + blen)
        elif bc_fn.startswith("bc_return"):
            pass
        else:
            succs.append(cur + blen)
        for s in succs:
            if s < len(bc) and s not in depth_at:
                depth_at[s] = d_out
                work.append(s)

    tg = TempGen(f"a_{mname}_")
    out: List[str] = []
    out.append(
        f"define dso_local {cc_str}i64 @aot_{mname}(ptr %vm, ptr %ip_in, ptr %sp, ptr %fp, i64 %tos_in, ptr %method) nounwind {{"
    )
    out.append("entry:")
    # Promote local expression stack and local temps to SSA via allocas!
    # Args (0..num_args-1) are loaded once from uniform VMFrame; locals are SSA-allocated.
    for i in range(16):
        out.append(f"  %stk.{i} = alloca i64, align 8")
    for i in range(n_temps):
        out.append(f"  %tmp.{i} = alloca i64, align 8")
    # Load receiver and incoming arguments from uniform VMFrame
    out.append("  %rcvr.p = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 6")
    out.append("  %rcvr.val = load i64, ptr %rcvr.p, align 8")
    for i in range(m["num_args"]):
        out.append(f"  %argp.{i} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 8, i64 {i}")
        out.append(f"  %argv.{i} = load i64, ptr %argp.{i}, align 8")
        out.append(f"  store i64 %argv.{i}, ptr %tmp.{i}, align 8")
    for i in range(m["num_args"], n_temps):
        out.append(f"  store i64 8, ptr %tmp.{i}, align 8")
    out.append("  br label %pc_0_entry")

    for cur_pc, op, bc_fn, blen, imm in insns:
        if cur_pc not in depth_at:
            continue
        sp_depth = depth_at[cur_pc]
        prefix = f"pc_{cur_pc}_"
        cf = funcs[bc_fn]
        lines = rename_ssa_prefix(cf.lines, prefix)
        out.append(f"{prefix}entry:")
        just_term = False

        for raw in lines:
            ln = remap_prof_metadata(raw, meta)
            if just_term and RET_RE.match(ln):
                just_term = False
                continue
            if re.match(r"^[a-zA-Z0-9_.]+:\s*$", ln):
                just_term = False
                out.append(ln)
                continue

            m_ret = CALL_RET_RE.match(ln)
            m_void = CALL_VOID_RE.match(ln) if not m_ret else None
            if m_ret:
                dst, _rty, name, arg_str = m_ret.groups()
                args = parse_args(arg_str)
                if name in ("vm_imm_slot", "vm_imm_u8", "vm_imm_i16_extb"):
                    out.append(f"  {dst} = add i32 {imm}, 0")
                elif name == "vm_stack_pop":
                    sp_depth -= 1
                    assert sp_depth >= 0
                    out.append(f"  {dst} = load i64, ptr %stk.{sp_depth}, align 8")
                elif name == "vm_stack_peek":
                    idx = sp_depth - 1 - int(args[0])
                    assert idx >= 0
                    out.append(f"  {dst} = load i64, ptr %stk.{idx}, align 8")
                elif name == "vm_get_receiver":
                    out.append(f"  {dst} = add i64 %rcvr.val, 0")
                elif name == "vm_get_temp":
                    # Static temp index -> pure SSA alloca load!
                    if bc_fn == "bc_push_temp" or bc_fn == "bc_push_temp_u8":
                        out.append(f"  {dst} = load i64, ptr %tmp.{imm}, align 8")
                    else:
                        idx64 = tg.next("ti"); tp = tg.next("tp")
                        out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                        out.append(f"  {tp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 8, i64 {idx64}")
                        out.append(f"  {dst} = load i64, ptr {tp}, align 8")
                elif name == "vm_get_ivar":
                    rptr = tg.next("rp"); ivp = tg.next("ivp")
                    out.append(f"  {rptr} = inttoptr i64 %rcvr.val to ptr")
                    out.append(f"  {ivp} = getelementptr inbounds %struct.VMObject, ptr {rptr}, i32 0, i32 2, i64 {imm}")
                    out.append(f"  {dst} = load i64, ptr {ivp}, align 8")
                elif name == "vm_read_literal":
                    lp = tg.next("lp")
                    out.append(f"  {lp} = getelementptr inbounds %struct.CompiledMethod, ptr %method, i32 0, i32 14, i64 {imm}")
                    out.append(f"  {dst} = load i64, ptr {lp}, align 8")
                elif name in ("vm_cold_add", "vm_cold_sub", "vm_cold_mul", "vm_cold_at", "vm_cold_at_put"):
                    callee = "@" + name.replace("vm_cold_", "vm_slow_")
                    call_args = ", ".join(["ptr %vm"] + [f"i64 {a}" for a in args])
                    out.append(f"  {dst} = call i64 {callee}({call_args})")
                elif name == "vm_dispatch_next":
                    out.append(f"  br label %pc_{cur_pc + blen}_entry")
                    just_term = True
                elif name == "vm_branch_rel":
                    out.append(f"  br label %pc_{cur_pc + blen + imm}_entry")
                    just_term = True
                elif name in ("vm_branch_if_true", "vm_branch_if_false"):
                    target_oop = "24" if name == "vm_branch_if_true" else "16"
                    cmpv = tg.next("cmp")
                    out.append(f"  {cmpv} = icmp eq i64 {args[0]}, {target_oop}")
                    out.append(f"  br i1 {cmpv}, label %pc_{cur_pc + blen + imm}_entry, label %pc_{cur_pc + blen}_entry")
                    just_term = True
                elif name == "vm_return_value":
                    val = args[0]
                    # Uniform return: if caller_fp == null return directly, else tail-call caller_resume!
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
                    r = tg.next("rv")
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
                    just_term = True
                elif name == "vm_send_ic":
                    nargs = int(args[1])
                    # Pop nargs + receiver from SSA stack
                    arg_vals = []
                    for _ in range(nargs):
                        sp_depth -= 1
                        av = tg.next("av")
                        out.append(f"  {av} = load i64, ptr %stk.{sp_depth}, align 8")
                        arg_vals.append(av)
                    arg_vals.reverse()
                    sp_depth -= 1
                    rcvr = tg.next("rcvr")
                    out.append(f"  {rcvr} = load i64, ptr %stk.{sp_depth}, align 8")

                    # Compute receiver class
                    tag = tg.next("tag"); issmi = tg.next("smi")
                    ls = tg.label("s"); lp = tg.label("p"); lc = tg.label("c")
                    out.append(f"  {tag} = and i64 {rcvr}, 7")
                    out.append(f"  {issmi} = icmp eq i64 {tag}, 1")
                    out.append(f"  br i1 {issmi}, label %{ls}, label %{lp}, !prof !0")
                    out.append(f"{ls}:")
                    out.append(f"  br label %{lc}")
                    out.append(f"{lp}:")
                    rptr = tg.next("rp"); clsp = tg.next("cp"); clso = tg.next("co")
                    out.append(f"  {rptr} = inttoptr i64 {rcvr} to ptr")
                    out.append(f"  {clsp} = getelementptr inbounds %struct.VMObject, ptr {rptr}, i32 0, i32 0")
                    out.append(f"  {clso} = load i32, ptr {clsp}, align 4")
                    out.append(f"  br label %{lc}")
                    out.append(f"{lc}:")
                    rcls = tg.next("rcls")
                    out.append(f"  {rcls} = phi i32 [ 1, %{ls} ], [ {clso}, %{lp} ]")

                    # Monomorphic IC check
                    icp = tg.next("icp"); iccp = tg.next("iccp"); icc = tg.next("icc"); hit = tg.next("hit")
                    lh = tg.label("h"); lm = tg.label("m")
                    out.append(f"  {icp} = getelementptr inbounds %struct.CompiledMethod, ptr %method, i32 0, i32 15, i64 {imm}")
                    out.append(f"  {iccp} = getelementptr inbounds %struct.ICSlot, ptr {icp}, i32 0, i32 0")
                    out.append(f"  {icc} = load i32, ptr {iccp}, align 4")
                    out.append(f"  {hit} = icmp eq i32 {icc}, {rcls}")
                    out.append(f"  br i1 {hit}, label %{lh}, label %{lm}, !prof !0")
                    out.append(f"{lm}:")
                    selp = tg.next("sp"); selo = tg.next("so"); seli = tg.next("si"); mm = tg.next("mm")
                    out.append(f"  {selp} = getelementptr inbounds %struct.CompiledMethod, ptr %method, i32 0, i32 14, i64 {imm}")
                    out.append(f"  {selo} = load i64, ptr {selp}, align 8")
                    out.append(f"  {seli} = trunc i64 {selo} to i32")
                    out.append(f"  {mm} = call ptr @vm_ic_miss(ptr %vm, ptr {icp}, i32 {rcls}, i32 {seli})")
                    out.append(f"  br label %{lh}")
                    out.append(f"{lh}:")
                    cmp_ = tg.next("cmp"); cm = tg.next("cm")
                    cep = tg.next("cep"); ce = tg.next("ce")
                    cbcp = tg.next("cbcp"); cbc = tg.next("cbc")
                    mbcp = tg.next("mbcp"); mbc = tg.next("mbc"); nip = tg.next("nip")
                    nfp = tg.next("nfp")
                    out.append(f"  {cmp_} = getelementptr inbounds %struct.ICSlot, ptr {icp}, i32 0, i32 2")
                    out.append(f"  {cm} = load ptr, ptr {cmp_}")
                    out.append(f"  {cep} = getelementptr inbounds %struct.ICSlot, ptr {icp}, i32 0, i32 3")
                    out.append(f"  {ce} = load ptr, ptr {cep}")
                    out.append(f"  {cbcp} = getelementptr inbounds %struct.CompiledMethod, ptr {cm}, i32 0, i32 1")
                    out.append(f"  {cbc} = load ptr, ptr {cbcp}")
                    out.append(f"  {mbcp} = getelementptr inbounds %struct.CompiledMethod, ptr %method, i32 0, i32 1")
                    out.append(f"  {mbc} = load ptr, ptr {mbcp}")
                    out.append(f"  {nip} = getelementptr inbounds i8, ptr {mbc}, i64 {cur_pc + blen}")
                    out.append(f"  {nfp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i64 1")
                    # Notice: caller_resume = @aot_return_trampoline (returns %val directly back to this call!)
                    for fidx, fty, fval in [
                        (0, "ptr", "%fp"), (1, "ptr", nip), (2, "ptr", "@aot_return_trampoline"),
                        (3, "ptr", "%method"), (4, "ptr", "%sp"), (5, "ptr", cm), (6, "i64", rcvr),
                    ]:
                        ff = tg.next("ff")
                        out.append(f"  {ff} = getelementptr inbounds %struct.VMFrame, ptr {nfp}, i32 0, i32 {fidx}")
                        out.append(f"  store {fty} {fval}, ptr {ff}")
                    for a_i, av in enumerate(arg_vals):
                        tp = tg.next("tp")
                        out.append(f"  {tp} = getelementptr inbounds %struct.VMFrame, ptr {nfp}, i32 0, i32 8, i64 {a_i}")
                        out.append(f"  store i64 {av}, ptr {tp}, align 8")
                    call_r = tg.next("callr")
                    out.append(
                        f"  {call_r} = call {cc_str}i64 {ce}(ptr %vm, ptr {cbc}, ptr %sp, ptr {nfp}, i64 0, ptr {cm})"
                    )
                    out.append(f"  store i64 {call_r}, ptr %stk.{sp_depth}, align 8")
                    sp_depth += 1
                    out.append(f"  br label %pc_{cur_pc + blen}_entry")
                    just_term = True
                else:
                    raise ValueError(f"Unhandled AOT returning intrinsic: {name}")
            elif m_void:
                name, arg_str = m_void.groups()
                args = parse_args(arg_str)
                if name == "vm_stack_push":
                    out.append(f"  store i64 {args[0]}, ptr %stk.{sp_depth}, align 8")
                    sp_depth += 1
                elif name == "vm_set_temp":
                    out.append(f"  store i64 {args[1]}, ptr %tmp.{imm}, align 8")
                elif name == "vm_set_ivar":
                    rptr = tg.next("rp"); ivp = tg.next("ivp")
                    out.append(f"  {rptr} = inttoptr i64 %rcvr.val to ptr")
                    out.append(f"  {ivp} = getelementptr inbounds %struct.VMObject, ptr {rptr}, i32 0, i32 2, i64 {imm}")
                    out.append(f"  store i64 {args[1]}, ptr {ivp}, align 8")
                elif name == "vm_safepoint":
                    cp = tg.next("cp"); cv = tg.next("cv"); nv = tg.next("nv"); z = tg.next("z")
                    lp = tg.label("sp"); lo = tg.label("so")
                    mbcp = tg.next("mbcp"); mbc = tg.next("mbc"); cip = tg.next("cip")
                    out.append(f"  {cp} = getelementptr inbounds %struct.VMState, ptr %vm, i32 0, i32 6")
                    out.append(f"  {cv} = load i64, ptr {cp}, align 8")
                    out.append(f"  {nv} = add i64 {cv}, -1")
                    out.append(f"  store i64 {nv}, ptr {cp}, align 8")
                    out.append(f"  {z} = icmp eq i64 {nv}, 0")
                    out.append(f"  br i1 {z}, label %{lp}, label %{lo}, !prof !1")
                    out.append(f"{lp}:")
                    out.append(f"  {mbcp} = getelementptr inbounds %struct.CompiledMethod, ptr %method, i32 0, i32 1")
                    out.append(f"  {mbc} = load ptr, ptr {mbcp}")
                    out.append(f"  {cip} = getelementptr inbounds i8, ptr {mbc}, i64 {cur_pc}")
                    out.append(f"  call void @vm_safepoint_poll(ptr %vm, ptr %fp, ptr {cip})")
                    out.append(f"  br label %{lo}")
                    out.append(f"{lo}:")
                else:
                    raise ValueError(f"Unhandled AOT void intrinsic: {name}")
            else:
                out.append(ln)

    out.append("}")
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("canonical_ll")
    ap.add_argument("methods_json")
    ap.add_argument("--target", choices=["x86_64", "wasm32"], required=True)
    ap.add_argument("-o", "--output", required=True)
    args = ap.parse_args()

    funcs, meta = parse_canonical_ll(args.canonical_ll)
    methods = json.load(open(args.methods_json, "r", encoding="utf-8"))
    cc = "ghccc" if args.target == "x86_64" else ""
    cc_str = f"{cc} " if cc else ""

    parts = [
        f"; Generated by Pass 3 (lower_aot.py --target {args.target})",
        TARGET_HEADERS[args.target],
        LLVM_STRUCT_TYPES,
        LLVM_RUNTIME_DECLS,
        f"""
; Uniform-ABI return trampoline so any callee (interp, JIT, or AOT) can return directly into an AOT caller
define internal {cc_str}i64 @aot_return_trampoline(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %val, ptr %method) nounwind {{
  ret i64 %val
}}
""",
    ]

    for m in methods:
        parts.append(lower_method_aot(m, funcs, meta, args.target))

    parts.append(PROF_METADATA)
    with open(args.output, "w", encoding="utf-8") as f:
        f.write("\n".join(parts))


if __name__ == "__main__":
    main()
