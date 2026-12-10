#!/usr/bin/env python3
"""lower_interpreter.py - Pass 1 of the Unified LLVM IR Instruction Representation.

Lowers build/canonical.ll into:
  1. Threaded tail-call interpreter:
       - x86_64: ghccc (vm, ip, sp, fp, tos, method pinned in r13/rbp/r12/rbx/r14/r15)
                 + musttail indirect jumps + TOS=0/1 dual-state dispatch tables!
       - wasm32: standard ABI + musttail (return_call_indirect) + TOS=0/1 dispatch tables!
  2. Switch-loop baseline interpreter (from the exact same canonical.ll!) for
     apples-to-apples native & WebAssembly benchmarking.

Usage:
  python3 tools/lower_interpreter.py build/canonical.ll --target x86_64 --mode threaded -o build/interp_threaded_x86_64.ll
  python3 tools/lower_interpreter.py build/canonical.ll --target x86_64 --mode switch   -o build/interp_switch_x86_64.ll
  python3 tools/lower_interpreter.py build/canonical.ll --target wasm32 --mode threaded -o build/interp_threaded_wasm32.ll
  python3 tools/lower_interpreter.py build/canonical.ll --target wasm32 --mode switch   -o build/interp_switch_wasm32.ll
"""

import argparse
import re
from typing import Dict, List, Optional, Tuple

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

# Parse intrinsic calls in canonical.ll
CALL_RET_RE = re.compile(
    r"^\s*(%[a-zA-Z0-9_.]+)\s*=\s*(?:tail\s+)?call\s+(?:noundef\s+)?(\S+)\s+@(vm_[a-zA-Z0-9_]+)\(([^)]*)\)"
)
CALL_VOID_RE = re.compile(
    r"^\s*(?:tail\s+)?call\s+void\s+@(vm_[a-zA-Z0-9_]+)\(([^)]*)\)"
)
RET_RE = re.compile(r"^\s*ret\s+i64\s+(%[a-zA-Z0-9_.]+|\d+)")


def parse_args(arg_str: str) -> List[str]:
    """Extract operand values from LLVM IR call argument list."""
    if not arg_str.strip():
        return []
    vals = []
    for part in arg_str.split(","):
        toks = part.strip().split()
        vals.append(toks[-1])
    return vals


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


def emit_dispatch(out: List[str], tg: TempGen, cc: str, ip_var: str, sp_var: str,
                  fp_var: str, tos_var: str, m_var: str, out_tos: int) -> str:
    """Emit a musttail dispatch to dispatch_table_s{0,1}[*ip_var]."""
    tbl = "@vm_dispatch_s1" if out_tos == 1 else "@vm_dispatch_s0"
    b = tg.next("bc")
    b64 = tg.next("bcidx")
    slot = tg.next("slot")
    fn = tg.next("fn")
    res = tg.next("res")
    cc_str = f"{cc} " if cc else ""
    out.append(f"  {b} = load i8, ptr {ip_var}, align 1")
    out.append(f"  {b64} = zext i8 {b} to i64")
    out.append(f"  {slot} = getelementptr inbounds [256 x ptr], ptr {tbl}, i64 0, i64 {b64}")
    out.append(f"  {fn} = load ptr, ptr {slot}")
    out.append(
        f"  {res} = musttail call {cc_str}i64 {fn}(ptr %vm, ptr {ip_var}, ptr {sp_var}, ptr {fp_var}, i64 {tos_var}, ptr {m_var})"
    )
    out.append(f"  ret i64 {res}")
    return res


def lower_threaded_handler(
    fn_name: str,
    body_lines: List[str],
    meta: Dict[str, str],
    cc: str,
    in_tos: int,
    imm_mode: str,
    imm_val: int,
    opcode: int,
) -> str:
    """Lower one canonical bytecode function for threaded musttail execution."""
    prefix = f"h_{opcode}_s{in_tos}_"
    lines = rename_ssa_prefix(body_lines, prefix)
    tg = TempGen(prefix)
    cc_str = f"{cc} " if cc else ""

    out: List[str] = []
    out.append(
        f"define internal {cc_str}i64 @{fn_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, ptr %method) nounwind {{"
    )
    out.append(f"{prefix}entry:")

    cur_sp = "%sp"
    cur_tos = "%tos" if in_tos == 1 else "0"
    has_tos = (in_tos == 1)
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
            cur_tos = "0"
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
            cur_tos = "0"

    for raw in lines:
        ln = remap_prof_metadata(raw, meta)

        # Skip trailing `ret i64 %res` immediately after a lowered terminating intrinsic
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
            dst, rty, name, arg_str = m_ret.groups()
            args = parse_args(arg_str)

            if name == "vm_imm_slot":
                out.append(f"  {dst} = add i32 {imm_val}, 0")
            elif name == "vm_imm_u8":
                off = args[0]
                p = tg.next("ip")
                b = tg.next("b")
                out.append(f"  {p} = getelementptr inbounds i8, ptr %ip, i64 {off}")
                out.append(f"  {b} = load i8, ptr {p}, align 1")
                out.append(f"  {dst} = zext i8 {b} to i32")
            elif name == "vm_imm_i16_extb":
                p1 = tg.next("ip")
                p3 = tg.next("ip")
                hi = tg.next("hi")
                lo = tg.next("lo")
                hi32 = tg.next("hi32")
                lo32 = tg.next("lo32")
                sh = tg.next("sh")
                out.append(f"  {p1} = getelementptr inbounds i8, ptr %ip, i64 1")
                out.append(f"  {hi} = load i8, ptr {p1}, align 1")
                out.append(f"  {hi32} = sext i8 {hi} to i32")
                out.append(f"  {sh} = shl i32 {hi32}, 8")
                out.append(f"  {p3} = getelementptr inbounds i8, ptr %ip, i64 3")
                out.append(f"  {lo} = load i8, ptr {p3}, align 1")
                out.append(f"  {lo32} = zext i8 {lo} to i32")
                out.append(f"  {dst} = add i32 {sh}, {lo32}")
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
                p = tg.next("rcvrp")
                out.append(f"  {p} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 6")
                out.append(f"  {dst} = load i64, ptr {p}, align 8")
            elif name == "vm_get_temp":
                idx64 = tg.next("tidx")
                p = tg.next("tp")
                out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                out.append(f"  {p} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 8, i64 {idx64}")
                out.append(f"  {dst} = load i64, ptr {p}, align 8")
            elif name == "vm_get_ivar":
                rp = tg.next("rp")
                ro = tg.next("ro")
                rptr = tg.next("rptr")
                idx64 = tg.next("ividx")
                sp = tg.next("ivp")
                out.append(f"  {rp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 6")
                out.append(f"  {ro} = load i64, ptr {rp}, align 8")
                out.append(f"  {rptr} = inttoptr i64 {ro} to ptr")
                out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                out.append(f"  {sp} = getelementptr inbounds %struct.VMObject, ptr {rptr}, i32 0, i32 2, i64 {idx64}")
                out.append(f"  {dst} = load i64, ptr {sp}, align 8")
            elif name == "vm_read_literal":
                idx64 = tg.next("lidx")
                p = tg.next("lp")
                out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                out.append(f"  {p} = getelementptr inbounds %struct.CompiledMethod, ptr %method, i32 0, i32 14, i64 {idx64}")
                out.append(f"  {dst} = load i64, ptr {p}, align 8")
            elif name in ("vm_cold_add", "vm_cold_sub", "vm_cold_mul", "vm_cold_at", "vm_cold_at_put"):
                callee = "@" + name.replace("vm_cold_", "vm_slow_")
                call_args = ", ".join(["ptr %vm"] + [f"i64 {a}" for a in args])
                out.append(f"  {dst} = call i64 {callee}({call_args})")
            elif name == "vm_dispatch_next":
                blen = args[0]
                ip_next = tg.next("ipn")
                out.append(f"  {ip_next} = getelementptr inbounds i8, ptr %ip, i64 {blen}")
                emit_dispatch(out, tg, cc, ip_next, cur_sp, "%fp", cur_tos, "%method", 1 if has_tos else 0)
                just_terminated = True
            elif name == "vm_branch_rel":
                delta, blen = args[0], args[1]
                d64 = tg.next("d64")
                step = tg.next("step")
                ip_next = tg.next("ipn")
                out.append(f"  {d64} = sext i32 {delta} to i64")
                out.append(f"  {step} = add i64 {d64}, {blen}")
                out.append(f"  {ip_next} = getelementptr inbounds i8, ptr %ip, i64 {step}")
                emit_dispatch(out, tg, cc, ip_next, cur_sp, "%fp", cur_tos, "%method", 1 if has_tos else 0)
                just_terminated = True
            elif name in ("vm_branch_if_true", "vm_branch_if_false"):
                cond, delta, blen = args[0], args[1], args[2]
                target_oop = "24" if name == "vm_branch_if_true" else "16"
                cmpv = tg.next("cmp")
                d64 = tg.next("d64")
                step_taken = tg.next("st")
                step = tg.next("step")
                ip_next = tg.next("ipn")
                out.append(f"  {cmpv} = icmp eq i64 {cond}, {target_oop}")
                out.append(f"  {d64} = sext i32 {delta} to i64")
                out.append(f"  {step_taken} = add i64 {d64}, {blen}")
                out.append(f"  {step} = select i1 {cmpv}, i64 {step_taken}, i64 {blen}")
                out.append(f"  {ip_next} = getelementptr inbounds i8, ptr %ip, i64 {step}")
                emit_dispatch(out, tg, cc, ip_next, cur_sp, "%fp", cur_tos, "%method", 1 if has_tos else 0)
                just_terminated = True
            elif name == "vm_branch_cond_i1":
                cond32, delta, blen = args[0], args[1], args[2]
                cmpv = tg.next("cmp")
                d64 = tg.next("d64")
                step_taken = tg.next("st")
                step = tg.next("step")
                ip_next = tg.next("ipn")
                out.append(f"  {cmpv} = icmp ne i32 {cond32}, 0")
                out.append(f"  {d64} = sext i32 {delta} to i64")
                out.append(f"  {step_taken} = add i64 {d64}, {blen}")
                out.append(f"  {step} = select i1 {cmpv}, i64 {step_taken}, i64 {blen}")
                out.append(f"  {ip_next} = getelementptr inbounds i8, ptr %ip, i64 {step}")
                emit_dispatch(out, tg, cc, ip_next, cur_sp, "%fp", cur_tos, "%method", 1 if has_tos else 0)
                just_terminated = True
            elif name == "vm_return_value":
                val = args[0]
                p_cfp = tg.next("pcfp")
                cfp = tg.next("cfp")
                is_root = tg.next("isroot")
                l_root = tg.label("root")
                l_cont = tg.label("cont")
                out.append(f"  {p_cfp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 0")
                out.append(f"  {cfp} = load ptr, ptr {p_cfp}")
                out.append(f"  {is_root} = icmp eq ptr {cfp}, null")
                out.append(f"  br i1 {is_root}, label %{l_root}, label %{l_cont}, !prof !1")
                out.append(f"{l_root}:")
                out.append(f"  ret i64 {val}")
                out.append(f"{l_cont}:")
                p_cip = tg.next("pcip")
                cip = tg.next("cip")
                p_cres = tg.next("pcres")
                cres = tg.next("cres")
                p_cm = tg.next("pcm")
                cm = tg.next("cm")
                p_csp = tg.next("pcsp")
                csp = tg.next("csp")
                r = tg.next("retv")
                out.append(f"  {p_cip} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 1")
                out.append(f"  {cip} = load ptr, ptr {p_cip}")
                out.append(f"  {p_cres} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 2")
                out.append(f"  {cres} = load ptr, ptr {p_cres}")
                out.append(f"  {p_cm} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 3")
                out.append(f"  {cm} = load ptr, ptr {p_cm}")
                out.append(f"  {p_csp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 4")
                out.append(f"  {csp} = load ptr, ptr {p_csp}")
                out.append(
                    f"  {r} = musttail call {cc_str}i64 {cres}(ptr %vm, ptr {cip}, ptr {csp}, ptr {cfp}, i64 {val}, ptr {cm})"
                )
                out.append(f"  ret i64 {r}")
                just_terminated = True
            elif name == "vm_send_ic":
                lit_idx, nargs_s, blen_s = args[0], args[1], args[2]
                nargs = int(nargs_s)
                emit_flush()
                # Stack layout after flush: sp[0] = arg_{n-1}, ..., sp[n-1] = arg_0, sp[n] = receiver
                p_rcvr = tg.next("prcvr")
                rcvr = tg.next("rcvr")
                out.append(f"  {p_rcvr} = getelementptr inbounds i64, ptr {cur_sp}, i64 {nargs}")
                out.append(f"  {rcvr} = load i64, ptr {p_rcvr}, align 8")

                # Compute Spur class index (SmallInteger tag=1 -> class 1; else load header)
                is_smi = tg.next("issmi")
                tag = tg.next("tag")
                l_smi = tg.label("smi")
                l_ptr = tg.label("ptr")
                l_cls = tg.label("cls")
                out.append(f"  {tag} = and i64 {rcvr}, 7")
                out.append(f"  {is_smi} = icmp eq i64 {tag}, 1")
                out.append(f"  br i1 {is_smi}, label %{l_smi}, label %{l_ptr}, !prof !0")
                out.append(f"{l_smi}:")
                out.append(f"  br label %{l_cls}")
                out.append(f"{l_ptr}:")
                rptr = tg.next("rptr")
                cls_p = tg.next("clsp")
                cls_obj = tg.next("clsobj")
                out.append(f"  {rptr} = inttoptr i64 {rcvr} to ptr")
                out.append(f"  {cls_p} = getelementptr inbounds %struct.VMObject, ptr {rptr}, i32 0, i32 0")
                out.append(f"  {cls_obj} = load i32, ptr {cls_p}, align 4")
                out.append(f"  br label %{l_cls}")
                out.append(f"{l_cls}:")
                rcvr_cls = tg.next("rcls")
                out.append(f"  {rcvr_cls} = phi i32 [ 1, %{l_smi} ], [ {cls_obj}, %{l_ptr} ]")

                # Monomorphic IC lookup (slot index == lit_idx)
                ic_idx64 = tg.next("icidx")
                ic_ptr = tg.next("icp")
                ic_cls_p = tg.next("icclsp")
                ic_cls = tg.next("iccls")
                hit = tg.next("ichit")
                l_hit = tg.label("ichit")
                l_miss = tg.label("icmiss")
                l_call = tg.label("iccall")
                out.append(f"  {ic_idx64} = zext i32 {lit_idx} to i64")
                out.append(f"  {ic_ptr} = getelementptr inbounds %struct.CompiledMethod, ptr %method, i32 0, i32 15, i64 {ic_idx64}")
                out.append(f"  {ic_cls_p} = getelementptr inbounds %struct.ICSlot, ptr {ic_ptr}, i32 0, i32 0")
                out.append(f"  {ic_cls} = load i32, ptr {ic_cls_p}, align 4")
                out.append(f"  {hit} = icmp eq i32 {ic_cls}, {rcvr_cls}")
                out.append(f"  br i1 {hit}, label %{l_hit}, label %{l_miss}, !prof !0")

                out.append(f"{l_miss}:")
                lit_p = tg.next("selp")
                sel_oop = tg.next("seloop")
                sel_id = tg.next("selid")
                miss_m = tg.next("missm")
                out.append(f"  {lit_p} = getelementptr inbounds %struct.CompiledMethod, ptr %method, i32 0, i32 14, i64 {ic_idx64}")
                out.append(f"  {sel_oop} = load i64, ptr {lit_p}, align 8")
                out.append(f"  {sel_id} = trunc i64 {sel_oop} to i32")
                out.append(f"  {miss_m} = call ptr @vm_ic_miss(ptr %vm, ptr {ic_ptr}, i32 {rcvr_cls}, i32 {sel_id})")
                out.append(f"  br label %{l_hit}")

                out.append(f"{l_hit}:")
                cm_p = tg.next("cmp")
                callee_m = tg.next("calleem")
                ce_p = tg.next("cep")
                callee_entry = tg.next("calleeentry")
                callee_bc_p = tg.next("cbcp")
                callee_bc = tg.next("cbc")
                out.append(f"  {cm_p} = getelementptr inbounds %struct.ICSlot, ptr {ic_ptr}, i32 0, i32 2")
                out.append(f"  {callee_m} = load ptr, ptr {cm_p}")
                out.append(f"  {ce_p} = getelementptr inbounds %struct.ICSlot, ptr {ic_ptr}, i32 0, i32 3")
                out.append(f"  {callee_entry} = load ptr, ptr {ce_p}")
                out.append(f"  {callee_bc_p} = getelementptr inbounds %struct.CompiledMethod, ptr {callee_m}, i32 0, i32 1")
                out.append(f"  {callee_bc} = load ptr, ptr {callee_bc_p}")

                # Push uniform VMFrame (new_fp = fp + 1)
                new_fp = tg.next("nfp")
                next_ip = tg.next("nip")
                sp_after = tg.next("spa")
                res_p = tg.next("resp")
                resume_fn = tg.next("resfn")
                out.append(f"  {new_fp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i64 1")
                out.append(f"  {next_ip} = getelementptr inbounds i8, ptr %ip, i64 {blen_s}")
                out.append(f"  {sp_after} = getelementptr inbounds i64, ptr {cur_sp}, i64 {nargs + 1}")
                out.append(f"  {res_p} = getelementptr inbounds %struct.VMState, ptr %vm, i32 0, i32 5")
                out.append(f"  {resume_fn} = load ptr, ptr {res_p}")

                # Populate uniform frame header
                for fidx, fty, fval in [
                    (0, "ptr", "%fp"),
                    (1, "ptr", next_ip),
                    (2, "ptr", resume_fn),
                    (3, "ptr", "%method"),
                    (4, "ptr", sp_after),
                    (5, "ptr", callee_m),
                    (6, "i64", rcvr),
                ]:
                    fp_f = tg.next("fpf")
                    out.append(f"  {fp_f} = getelementptr inbounds %struct.VMFrame, ptr {new_fp}, i32 0, i32 {fidx}")
                    out.append(f"  store {fty} {fval}, ptr {fp_f}")

                # Copy args from value stack into new_fp->temps[0..nargs-1]
                for a_i in range(nargs):
                    src_off = nargs - 1 - a_i
                    ap = tg.next("ap")
                    av = tg.next("av")
                    tp = tg.next("tp")
                    out.append(f"  {ap} = getelementptr inbounds i64, ptr {cur_sp}, i64 {src_off}")
                    out.append(f"  {av} = load i64, ptr {ap}, align 8")
                    out.append(f"  {tp} = getelementptr inbounds %struct.VMFrame, ptr {new_fp}, i32 0, i32 8, i64 {a_i}")
                    out.append(f"  store i64 {av}, ptr {tp}, align 8")

                r = tg.next("callr")
                out.append(
                    f"  {r} = musttail call {cc_str}i64 {callee_entry}(ptr %vm, ptr {callee_bc}, ptr {sp_after}, ptr {new_fp}, i64 0, ptr {callee_m})"
                )
                out.append(f"  ret i64 {r}")
                just_terminated = True
            else:
                raise ValueError(f"Unhandled returning intrinsic: {name}")

        elif m_void:
            name, arg_str = m_void.groups()
            args = parse_args(arg_str)
            if name == "vm_stack_push":
                emit_push(args[0])
            elif name == "vm_set_temp":
                idx64 = tg.next("stidx")
                p = tg.next("stp")
                out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                out.append(f"  {p} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 8, i64 {idx64}")
                out.append(f"  store i64 {args[1]}, ptr {p}, align 8")
            elif name == "vm_set_ivar":
                rp = tg.next("rp")
                ro = tg.next("ro")
                rptr = tg.next("rptr")
                idx64 = tg.next("ividx")
                sp = tg.next("ivp")
                out.append(f"  {rp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 6")
                out.append(f"  {ro} = load i64, ptr {rp}, align 8")
                out.append(f"  {rptr} = inttoptr i64 {ro} to ptr")
                out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                out.append(f"  {sp} = getelementptr inbounds %struct.VMObject, ptr {rptr}, i32 0, i32 2, i64 {idx64}")
                out.append(f"  store i64 {args[1]}, ptr {sp}, align 8")
            elif name == "vm_safepoint":
                cp = tg.next("spcp")
                cv = tg.next("spcv")
                nv = tg.next("spnv")
                zero = tg.next("spz")
                l_poll = tg.label("spoll")
                l_ok = tg.label("spok")
                out.append(f"  {cp} = getelementptr inbounds %struct.VMState, ptr %vm, i32 0, i32 6")
                out.append(f"  {cv} = load i64, ptr {cp}, align 8")
                out.append(f"  {nv} = add i64 {cv}, -1")
                out.append(f"  store i64 {nv}, ptr {cp}, align 8")
                out.append(f"  {zero} = icmp eq i64 {nv}, 0")
                out.append(f"  br i1 {zero}, label %{l_poll}, label %{l_ok}, !prof !1")
                out.append(f"{l_poll}:")
                out.append(f"  call void @vm_safepoint_poll(ptr %vm, ptr %fp, ptr %ip)")
                out.append(f"  br label %{l_ok}")
                out.append(f"{l_ok}:")
            else:
                raise ValueError(f"Unhandled void intrinsic: {name}")
        else:
            out.append(ln)

    out.append("}")
    return "\n".join(out)


def generate_threaded_ir(canonical_path: str, target: str) -> str:
    funcs, meta = parse_canonical_ll(canonical_path)
    cc = "ghccc" if target in ("x86_64", "aarch64") else ""
    cc_str = f"{cc} " if cc else ""

    parts: List[str] = [
        f"; Generated by Pass 1 (lower_interpreter.py --target {target} --mode threaded)",
        TARGET_HEADERS[target],
        LLVM_STRUCT_TYPES,
        LLVM_RUNTIME_DECLS,
    ]

    # Emit illegal-opcode trap handler
    parts.append(f"""
declare void @abort() noreturn
define internal {cc_str}i64 @vm_interp_illegal(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, ptr %method) nounwind {{
  call void @abort()
  unreachable
}}
""")

    s0_entries = ["ptr @vm_interp_illegal"] * 256
    s1_entries = ["ptr @vm_interp_illegal"] * 256

    handler_defs: List[str] = []
    for op, (bc_name, imm_mode, imm_val, _blen) in sorted(OPCODE_TABLE.items()):
        if op >= 256:
            continue
        cf = funcs[bc_name]
        for state in (0, 1):
            hname = f"vm_h_{op}_{bc_name}_s{state}"
            handler_defs.append(
                lower_threaded_handler(hname, cf.lines, meta, cc, state, imm_mode, imm_val, op)
            )
            if state == 0:
                s0_entries[op] = f"ptr @{hname}"
            else:
                s1_entries[op] = f"ptr @{hname}"

    parts.append("@vm_dispatch_s0 = internal constant [256 x ptr] [\n  " + ",\n  ".join(s0_entries) + "\n]\n")
    parts.append("@vm_dispatch_s1 = internal constant [256 x ptr] [\n  " + ",\n  ".join(s1_entries) + "\n]\n")
    parts.extend(handler_defs)

    # Entry & resume functions (callable in uniform ABI from JIT/AOT/C)
    parts.append(f"""
define dso_local {cc_str}i64 @vm_interp_enter_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, ptr %method) nounwind {{
  %bc = load i8, ptr %ip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot
  %r = musttail call {cc_str}i64 %fn(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 0, ptr %method)
  ret i64 %r
}}

define dso_local {cc_str}i64 @vm_interp_resume_s1(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, ptr %method) nounwind {{
  %bc = load i8, ptr %ip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %idx
  %fn = load ptr, ptr %slot
  %r = musttail call {cc_str}i64 %fn(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, ptr %method)
  ret i64 %r
}}

; Standard C-ABI trampoline to launch any uniform-ABI entry (interp, Copy-and-Patch JIT, or AOT)
define dso_local i64 @vm_trampoline_run(ptr %entry_fn, ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, ptr %method) nounwind {{
  %r = call {cc_str}i64 %entry_fn(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, ptr %method)
  ret i64 %r
}}
""")
    parts.append(PROF_METADATA)
    return "\n".join(parts)


def generate_switch_ir(canonical_path: str, target: str) -> str:
    """Emit a single-function switch-loop interpreter from the exact same canonical.ll
    (for direct apples-to-apples comparison against threaded musttail & Copy-and-Patch)."""
    funcs, meta = parse_canonical_ll(canonical_path)
    parts: List[str] = [
        f"; Generated by Pass 1 (lower_interpreter.py --target {target} --mode switch)",
        TARGET_HEADERS[target],
        LLVM_STRUCT_TYPES,
        LLVM_RUNTIME_DECLS,
        "declare void @abort() noreturn",
    ]

    tg = TempGen("sw_")
    out: List[str] = []
    out.append(
        "define dso_local i64 @vm_switch_interpret(ptr %vm, ptr %ip0, ptr %sp0, ptr %fp0, i64 %tos0, ptr %m0) nounwind {"
    )
    out.append("entry:")
    out.append("  %ip.slot = alloca ptr")
    out.append("  %sp.slot = alloca ptr")
    out.append("  %fp.slot = alloca ptr")
    out.append("  %m.slot  = alloca ptr")
    out.append("  store ptr %ip0, ptr %ip.slot")
    out.append("  store ptr %sp0, ptr %sp.slot")
    out.append("  store ptr %fp0, ptr %fp.slot")
    out.append("  store ptr %m0,  ptr %m.slot")
    out.append("  br label %dispatch")
    out.append("dispatch:")
    out.append("  %ip = load ptr, ptr %ip.slot")
    out.append("  %sp = load ptr, ptr %sp.slot")
    out.append("  %fp = load ptr, ptr %fp.slot")
    out.append("  %method = load ptr, ptr %m.slot")
    out.append("  %bc = load i8, ptr %ip, align 1")

    cases = []
    for op in sorted(OPCODE_TABLE.keys()):
        if op < 256:
            cases.append(f"    i8 {op}, label %op_{op}_entry")
    out.append("  switch i8 %bc, label %illegal [\n" + "\n".join(cases) + "\n  ]")
    out.append("illegal:")
    out.append("  call void @abort()")
    out.append("  unreachable")

    # Emit each opcode case body directly from canonical.ll (in-memory stack, uniform frame)
    for op, (bc_name, imm_mode, imm_val, _blen) in sorted(OPCODE_TABLE.items()):
        if op >= 256:
            continue
        cf = funcs[bc_name]
        prefix = f"op_{op}_"
        lines = rename_ssa_prefix(cf.lines, prefix)
        out.append(f"{prefix}entry:")
        cur_sp = "%sp"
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
                if name == "vm_imm_slot":
                    out.append(f"  {dst} = add i32 {imm_val}, 0")
                elif name == "vm_imm_u8":
                    p = tg.next("p"); b = tg.next("b")
                    out.append(f"  {p} = getelementptr inbounds i8, ptr %ip, i64 {args[0]}")
                    out.append(f"  {b} = load i8, ptr {p}, align 1")
                    out.append(f"  {dst} = zext i8 {b} to i32")
                elif name == "vm_imm_i16_extb":
                    p1 = tg.next("p"); p3 = tg.next("p"); hi = tg.next("b"); lo = tg.next("b")
                    hi32 = tg.next("h"); lo32 = tg.next("l"); sh = tg.next("s")
                    out.append(f"  {p1} = getelementptr inbounds i8, ptr %ip, i64 1")
                    out.append(f"  {hi} = load i8, ptr {p1}, align 1")
                    out.append(f"  {hi32} = sext i8 {hi} to i32")
                    out.append(f"  {sh} = shl i32 {hi32}, 8")
                    out.append(f"  {p3} = getelementptr inbounds i8, ptr %ip, i64 3")
                    out.append(f"  {lo} = load i8, ptr {p3}, align 1")
                    out.append(f"  {lo32} = zext i8 {lo} to i32")
                    out.append(f"  {dst} = add i32 {sh}, {lo32}")
                elif name == "vm_stack_pop":
                    out.append(f"  {dst} = load i64, ptr {cur_sp}, align 8")
                    spn = tg.next("sp")
                    out.append(f"  {spn} = getelementptr inbounds i64, ptr {cur_sp}, i64 1")
                    cur_sp = spn
                elif name == "vm_stack_peek":
                    p = tg.next("pk")
                    out.append(f"  {p} = getelementptr inbounds i64, ptr {cur_sp}, i64 {args[0]}")
                    out.append(f"  {dst} = load i64, ptr {p}, align 8")
                elif name == "vm_get_receiver":
                    p = tg.next("rp")
                    out.append(f"  {p} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 6")
                    out.append(f"  {dst} = load i64, ptr {p}, align 8")
                elif name == "vm_get_temp":
                    idx64 = tg.next("ti"); p = tg.next("tp")
                    out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                    out.append(f"  {p} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 8, i64 {idx64}")
                    out.append(f"  {dst} = load i64, ptr {p}, align 8")
                elif name == "vm_get_ivar":
                    rp = tg.next("rp"); ro = tg.next("ro"); rptr = tg.next("rptr")
                    idx64 = tg.next("ii"); sp = tg.next("ip")
                    out.append(f"  {rp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 6")
                    out.append(f"  {ro} = load i64, ptr {rp}, align 8")
                    out.append(f"  {rptr} = inttoptr i64 {ro} to ptr")
                    out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                    out.append(f"  {sp} = getelementptr inbounds %struct.VMObject, ptr {rptr}, i32 0, i32 2, i64 {idx64}")
                    out.append(f"  {dst} = load i64, ptr {sp}, align 8")
                elif name == "vm_read_literal":
                    idx64 = tg.next("li"); p = tg.next("lp")
                    out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                    out.append(f"  {p} = getelementptr inbounds %struct.CompiledMethod, ptr %method, i32 0, i32 14, i64 {idx64}")
                    out.append(f"  {dst} = load i64, ptr {p}, align 8")
                elif name in ("vm_cold_add", "vm_cold_sub", "vm_cold_mul", "vm_cold_at", "vm_cold_at_put"):
                    callee = "@" + name.replace("vm_cold_", "vm_slow_")
                    call_args = ", ".join(["ptr %vm"] + [f"i64 {a}" for a in args])
                    out.append(f"  {dst} = call i64 {callee}({call_args})")
                elif name == "vm_dispatch_next":
                    ipn = tg.next("ipn")
                    out.append(f"  {ipn} = getelementptr inbounds i8, ptr %ip, i64 {args[0]}")
                    out.append(f"  store ptr {ipn}, ptr %ip.slot")
                    out.append(f"  store ptr {cur_sp}, ptr %sp.slot")
                    out.append("  br label %dispatch")
                    just_term = True
                elif name == "vm_branch_rel":
                    d64 = tg.next("d"); step = tg.next("s"); ipn = tg.next("ipn")
                    out.append(f"  {d64} = sext i32 {args[0]} to i64")
                    out.append(f"  {step} = add i64 {d64}, {args[1]}")
                    out.append(f"  {ipn} = getelementptr inbounds i8, ptr %ip, i64 {step}")
                    out.append(f"  store ptr {ipn}, ptr %ip.slot")
                    out.append(f"  store ptr {cur_sp}, ptr %sp.slot")
                    out.append("  br label %dispatch")
                    just_term = True
                elif name in ("vm_branch_if_true", "vm_branch_if_false"):
                    target_oop = "24" if name == "vm_branch_if_true" else "16"
                    cmpv = tg.next("c"); d64 = tg.next("d"); st = tg.next("st"); step = tg.next("s"); ipn = tg.next("ipn")
                    out.append(f"  {cmpv} = icmp eq i64 {args[0]}, {target_oop}")
                    out.append(f"  {d64} = sext i32 {args[1]} to i64")
                    out.append(f"  {st} = add i64 {d64}, {args[2]}")
                    out.append(f"  {step} = select i1 {cmpv}, i64 {st}, i64 {args[2]}")
                    out.append(f"  {ipn} = getelementptr inbounds i8, ptr %ip, i64 {step}")
                    out.append(f"  store ptr {ipn}, ptr %ip.slot")
                    out.append(f"  store ptr {cur_sp}, ptr %sp.slot")
                    out.append("  br label %dispatch")
                    just_term = True
                elif name == "vm_return_value":
                    val = args[0]
                    pcfp = tg.next("pcfp"); cfp = tg.next("cfp"); isr = tg.next("isr")
                    l_r = tg.label("root"); l_c = tg.label("cont")
                    out.append(f"  {pcfp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 0")
                    out.append(f"  {cfp} = load ptr, ptr {pcfp}")
                    out.append(f"  {isr} = icmp eq ptr {cfp}, null")
                    out.append(f"  br i1 {isr}, label %{l_r}, label %{l_c}, !prof !1")
                    out.append(f"{l_r}:")
                    out.append(f"  ret i64 {val}")
                    out.append(f"{l_c}:")
                    pcip = tg.next("pcip"); cip = tg.next("cip")
                    pcm = tg.next("pcm"); cm = tg.next("cm")
                    pcsp = tg.next("pcsp"); csp = tg.next("csp"); sp_push = tg.next("spp")
                    out.append(f"  {pcip} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 1")
                    out.append(f"  {cip} = load ptr, ptr {pcip}")
                    out.append(f"  {pcm} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 3")
                    out.append(f"  {cm} = load ptr, ptr {pcm}")
                    out.append(f"  {pcsp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 4")
                    out.append(f"  {csp} = load ptr, ptr {pcsp}")
                    out.append(f"  {sp_push} = getelementptr inbounds i64, ptr {csp}, i64 -1")
                    out.append(f"  store i64 {val}, ptr {sp_push}, align 8")
                    out.append(f"  store ptr {cip}, ptr %ip.slot")
                    out.append(f"  store ptr {sp_push}, ptr %sp.slot")
                    out.append(f"  store ptr {cfp}, ptr %fp.slot")
                    out.append(f"  store ptr {cm}, ptr %m.slot")
                    out.append("  br label %dispatch")
                    just_term = True
                elif name == "vm_send_ic":
                    lit_idx, nargs_s, blen_s = args[0], args[1], args[2]
                    nargs = int(nargs_s)
                    pr = tg.next("pr"); rcvr = tg.next("r")
                    out.append(f"  {pr} = getelementptr inbounds i64, ptr {cur_sp}, i64 {nargs}")
                    out.append(f"  {rcvr} = load i64, ptr {pr}, align 8")
                    tag = tg.next("tag"); issmi = tg.next("smi")
                    l_s = tg.label("s"); l_p = tg.label("p"); l_c = tg.label("c")
                    out.append(f"  {tag} = and i64 {rcvr}, 7")
                    out.append(f"  {issmi} = icmp eq i64 {tag}, 1")
                    out.append(f"  br i1 {issmi}, label %{l_s}, label %{l_p}, !prof !0")
                    out.append(f"{l_s}:")
                    out.append(f"  br label %{l_c}")
                    out.append(f"{l_p}:")
                    rptr = tg.next("rp"); clsp = tg.next("cp"); clso = tg.next("co")
                    out.append(f"  {rptr} = inttoptr i64 {rcvr} to ptr")
                    out.append(f"  {clsp} = getelementptr inbounds %struct.VMObject, ptr {rptr}, i32 0, i32 0")
                    out.append(f"  {clso} = load i32, ptr {clsp}, align 4")
                    out.append(f"  br label %{l_c}")
                    out.append(f"{l_c}:")
                    rcls = tg.next("rcls")
                    out.append(f"  {rcls} = phi i32 [ 1, %{l_s} ], [ {clso}, %{l_p} ]")
                    ic_idx64 = tg.next("ii"); icp = tg.next("icp"); iccp = tg.next("iccp"); icc = tg.next("icc"); hit = tg.next("hit")
                    l_h = tg.label("h"); l_m = tg.label("m")
                    out.append(f"  {ic_idx64} = zext i32 {lit_idx} to i64")
                    out.append(f"  {icp} = getelementptr inbounds %struct.CompiledMethod, ptr %method, i32 0, i32 15, i64 {ic_idx64}")
                    out.append(f"  {iccp} = getelementptr inbounds %struct.ICSlot, ptr {icp}, i32 0, i32 0")
                    out.append(f"  {icc} = load i32, ptr {iccp}, align 4")
                    out.append(f"  {hit} = icmp eq i32 {icc}, {rcls}")
                    out.append(f"  br i1 {hit}, label %{l_h}, label %{l_m}, !prof !0")
                    out.append(f"{l_m}:")
                    selp = tg.next("sp"); selo = tg.next("so"); seli = tg.next("si"); mm = tg.next("mm")
                    out.append(f"  {selp} = getelementptr inbounds %struct.CompiledMethod, ptr %method, i32 0, i32 14, i64 {ic_idx64}")
                    out.append(f"  {selo} = load i64, ptr {selp}, align 8")
                    out.append(f"  {seli} = trunc i64 {selo} to i32")
                    out.append(f"  {mm} = call ptr @vm_ic_miss(ptr %vm, ptr {icp}, i32 {rcls}, i32 {seli})")
                    out.append(f"  br label %{l_h}")
                    out.append(f"{l_h}:")
                    cmp_ = tg.next("cmp"); cm = tg.next("cm"); bcp = tg.next("bcp"); bc = tg.next("bc")
                    nfp = tg.next("nfp"); nip = tg.next("nip"); spa = tg.next("spa")
                    out.append(f"  {cmp_} = getelementptr inbounds %struct.ICSlot, ptr {icp}, i32 0, i32 2")
                    out.append(f"  {cm} = load ptr, ptr {cmp_}")
                    out.append(f"  {bcp} = getelementptr inbounds %struct.CompiledMethod, ptr {cm}, i32 0, i32 1")
                    out.append(f"  {bc} = load ptr, ptr {bcp}")
                    out.append(f"  {nfp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i64 1")
                    out.append(f"  {nip} = getelementptr inbounds i8, ptr %ip, i64 {blen_s}")
                    out.append(f"  {spa} = getelementptr inbounds i64, ptr {cur_sp}, i64 {nargs + 1}")
                    for fidx, fty, fval in [
                        (0, "ptr", "%fp"), (1, "ptr", nip), (2, "ptr", "null"),
                        (3, "ptr", "%method"), (4, "ptr", spa), (5, "ptr", cm), (6, "i64", rcvr),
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
                    out.append(f"  store ptr {bc}, ptr %ip.slot")
                    out.append(f"  store ptr {spa}, ptr %sp.slot")
                    out.append(f"  store ptr {nfp}, ptr %fp.slot")
                    out.append(f"  store ptr {cm}, ptr %m.slot")
                    out.append("  br label %dispatch")
                    just_term = True
                else:
                    raise ValueError(f"Unhandled switch intrinsic: {name}")
            elif m_void:
                name, arg_str = m_void.groups()
                args = parse_args(arg_str)
                if name == "vm_stack_push":
                    spn = tg.next("sp")
                    out.append(f"  {spn} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
                    out.append(f"  store i64 {args[0]}, ptr {spn}, align 8")
                    cur_sp = spn
                elif name == "vm_set_temp":
                    idx64 = tg.next("ti"); p = tg.next("tp")
                    out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                    out.append(f"  {p} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 8, i64 {idx64}")
                    out.append(f"  store i64 {args[1]}, ptr {p}, align 8")
                elif name == "vm_set_ivar":
                    rp = tg.next("rp"); ro = tg.next("ro"); rptr = tg.next("rptr")
                    idx64 = tg.next("ii"); sp = tg.next("ip")
                    out.append(f"  {rp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 6")
                    out.append(f"  {ro} = load i64, ptr {rp}, align 8")
                    out.append(f"  {rptr} = inttoptr i64 {ro} to ptr")
                    out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                    out.append(f"  {sp} = getelementptr inbounds %struct.VMObject, ptr {rptr}, i32 0, i32 2, i64 {idx64}")
                    out.append(f"  store i64 {args[1]}, ptr {sp}, align 8")
                elif name == "vm_safepoint":
                    cp = tg.next("cp"); cv = tg.next("cv"); nv = tg.next("nv"); z = tg.next("z")
                    l_p = tg.label("sp"); l_o = tg.label("so")
                    out.append(f"  {cp} = getelementptr inbounds %struct.VMState, ptr %vm, i32 0, i32 6")
                    out.append(f"  {cv} = load i64, ptr {cp}, align 8")
                    out.append(f"  {nv} = add i64 {cv}, -1")
                    out.append(f"  store i64 {nv}, ptr {cp}, align 8")
                    out.append(f"  {z} = icmp eq i64 {nv}, 0")
                    out.append(f"  br i1 {z}, label %{l_p}, label %{l_o}, !prof !1")
                    out.append(f"{l_p}:")
                    out.append(f"  call void @vm_safepoint_poll(ptr %vm, ptr %fp, ptr %ip)")
                    out.append(f"  br label %{l_o}")
                    out.append(f"{l_o}:")
                else:
                    raise ValueError(f"Unhandled switch void intrinsic: {name}")
            else:
                out.append(ln)

    out.append("}")
    parts.append("\n".join(out))
    parts.append(PROF_METADATA)
    return "\n".join(parts)


def generate_switch_tos_ir(canonical_path: str, target: str) -> str:
    """Emit a single-loop switch (Wasm br_table) interpreter with automatic TOS=0/1
    register caching (mirroring src/emscripten/fastinterp/interpret.inc's hotH0 loop,
    generated automatically from canonical.ll!)."""
    funcs, meta = parse_canonical_ll(canonical_path)
    parts: List[str] = [
        f"; Generated by Pass 1 (lower_interpreter.py --target {target} --mode switch-tos)",
        TARGET_HEADERS[target],
        LLVM_STRUCT_TYPES,
        LLVM_RUNTIME_DECLS,
        "declare void @abort() noreturn",
    ]

    tg = TempGen("swt_")
    out: List[str] = []
    out.append(
        "define dso_local i64 @vm_switch_tos_interpret(ptr %vm, ptr %ip0, ptr %sp0, ptr %fp0, i64 %tos0, ptr %m0) nounwind {"
    )
    out.append("entry:")
    out.append("  %ip.slot  = alloca ptr")
    out.append("  %sp.slot  = alloca ptr")
    out.append("  %fp.slot  = alloca ptr")
    out.append("  %m.slot   = alloca ptr")
    out.append("  %tos.slot = alloca i64")
    out.append("  %st.slot  = alloca i32")
    out.append("  store ptr %ip0, ptr %ip.slot")
    out.append("  store ptr %sp0, ptr %sp.slot")
    out.append("  store ptr %fp0, ptr %fp.slot")
    out.append("  store ptr %m0,  ptr %m.slot")
    out.append("  store i64 %tos0, ptr %tos.slot")
    out.append("  store i32 0, ptr %st.slot")
    out.append("  br label %dispatch")
    out.append("dispatch:")
    out.append("  %ip = load ptr, ptr %ip.slot")
    out.append("  %sp = load ptr, ptr %sp.slot")
    out.append("  %fp = load ptr, ptr %fp.slot")
    out.append("  %method = load ptr, ptr %m.slot")
    out.append("  %tos = load i64, ptr %tos.slot")
    out.append("  %st = load i32, ptr %st.slot")
    out.append("  %bc8 = load i8, ptr %ip, align 1")
    out.append("  %bc32 = zext i8 %bc8 to i32")
    out.append("  %key = or i32 %bc32, %st")

    cases = []
    for op in sorted(OPCODE_TABLE.keys()):
        if op < 256:
            cases.append(f"    i32 {op}, label %op_{op}_s0_entry")
            cases.append(f"    i32 {op + 256}, label %op_{op}_s1_entry")
    out.append("  switch i32 %key, label %illegal [\n" + "\n".join(cases) + "\n  ]")
    out.append("illegal:")
    out.append("  call void @abort()")
    out.append("  unreachable")

    for op, (bc_name, imm_mode, imm_val, _blen) in sorted(OPCODE_TABLE.items()):
        if op >= 256:
            continue
        cf = funcs[bc_name]
        for in_tos in (0, 1):
            prefix = f"op_{op}_s{in_tos}_"
            lines = rename_ssa_prefix(cf.lines, prefix)
            out.append(f"{prefix}entry:")
            cur_sp = "%sp"
            cur_tos = "%tos" if in_tos == 1 else "0"
            has_tos = (in_tos == 1)
            just_term = False

            def emit_push(val: str):
                nonlocal cur_sp, cur_tos, has_tos
                if has_tos:
                    spn = tg.next("sp")
                    out.append(f"  {spn} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
                    out.append(f"  store i64 {cur_tos}, ptr {spn}, align 8")
                    cur_sp = spn
                cur_tos = val
                has_tos = True

            def emit_pop(dst: str):
                nonlocal cur_sp, cur_tos, has_tos
                if has_tos:
                    out.append(f"  {dst} = add i64 {cur_tos}, 0")
                    has_tos = False
                    cur_tos = "0"
                else:
                    out.append(f"  {dst} = load i64, ptr {cur_sp}, align 8")
                    spn = tg.next("sp")
                    out.append(f"  {spn} = getelementptr inbounds i64, ptr {cur_sp}, i64 1")
                    cur_sp = spn

            def emit_flush():
                nonlocal cur_sp, cur_tos, has_tos
                if has_tos:
                    spn = tg.next("sp")
                    out.append(f"  {spn} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
                    out.append(f"  store i64 {cur_tos}, ptr {spn}, align 8")
                    cur_sp = spn
                    has_tos = False
                    cur_tos = "0"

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
                    if name == "vm_imm_slot":
                        out.append(f"  {dst} = add i32 {imm_val}, 0")
                    elif name == "vm_imm_u8":
                        p = tg.next("p"); b = tg.next("b")
                        out.append(f"  {p} = getelementptr inbounds i8, ptr %ip, i64 {args[0]}")
                        out.append(f"  {b} = load i8, ptr {p}, align 1")
                        out.append(f"  {dst} = zext i8 {b} to i32")
                    elif name == "vm_imm_i16_extb":
                        p1 = tg.next("p"); p3 = tg.next("p"); hi = tg.next("b"); lo = tg.next("b")
                        hi32 = tg.next("h"); lo32 = tg.next("l"); sh = tg.next("s")
                        out.append(f"  {p1} = getelementptr inbounds i8, ptr %ip, i64 1")
                        out.append(f"  {hi} = load i8, ptr {p1}, align 1")
                        out.append(f"  {hi32} = sext i8 {hi} to i32")
                        out.append(f"  {sh} = shl i32 {hi32}, 8")
                        out.append(f"  {p3} = getelementptr inbounds i8, ptr %ip, i64 3")
                        out.append(f"  {lo} = load i8, ptr {p3}, align 1")
                        out.append(f"  {lo32} = zext i8 {lo} to i32")
                        out.append(f"  {dst} = add i32 {sh}, {lo32}")
                    elif name == "vm_stack_pop":
                        emit_pop(dst)
                    elif name == "vm_stack_peek":
                        depth = int(args[0])
                        if has_tos and depth == 0:
                            out.append(f"  {dst} = add i64 {cur_tos}, 0")
                        else:
                            md = depth - 1 if has_tos else depth
                            p = tg.next("pk")
                            out.append(f"  {p} = getelementptr inbounds i64, ptr {cur_sp}, i64 {md}")
                            out.append(f"  {dst} = load i64, ptr {p}, align 8")
                    elif name == "vm_get_receiver":
                        p = tg.next("rp")
                        out.append(f"  {p} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 6")
                        out.append(f"  {dst} = load i64, ptr {p}, align 8")
                    elif name == "vm_get_temp":
                        idx64 = tg.next("ti"); p = tg.next("tp")
                        out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                        out.append(f"  {p} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 8, i64 {idx64}")
                        out.append(f"  {dst} = load i64, ptr {p}, align 8")
                    elif name == "vm_get_ivar":
                        rp = tg.next("rp"); ro = tg.next("ro"); rptr = tg.next("rptr")
                        idx64 = tg.next("ii"); sp = tg.next("ip")
                        out.append(f"  {rp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 6")
                        out.append(f"  {ro} = load i64, ptr {rp}, align 8")
                        out.append(f"  {rptr} = inttoptr i64 {ro} to ptr")
                        out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                        out.append(f"  {sp} = getelementptr inbounds %struct.VMObject, ptr {rptr}, i32 0, i32 2, i64 {idx64}")
                        out.append(f"  {dst} = load i64, ptr {sp}, align 8")
                    elif name == "vm_read_literal":
                        idx64 = tg.next("li"); p = tg.next("lp")
                        out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                        out.append(f"  {p} = getelementptr inbounds %struct.CompiledMethod, ptr %method, i32 0, i32 14, i64 {idx64}")
                        out.append(f"  {dst} = load i64, ptr {p}, align 8")
                    elif name in ("vm_cold_add", "vm_cold_sub", "vm_cold_mul", "vm_cold_at", "vm_cold_at_put"):
                        callee = "@" + name.replace("vm_cold_", "vm_slow_")
                        call_args = ", ".join(["ptr %vm"] + [f"i64 {a}" for a in args])
                        out.append(f"  {dst} = call i64 {callee}({call_args})")
                    elif name == "vm_dispatch_next":
                        ipn = tg.next("ipn")
                        out.append(f"  {ipn} = getelementptr inbounds i8, ptr %ip, i64 {args[0]}")
                        out.append(f"  store ptr {ipn}, ptr %ip.slot")
                        out.append(f"  store ptr {cur_sp}, ptr %sp.slot")
                        out.append(f"  store i64 {cur_tos}, ptr %tos.slot")
                        out.append(f"  store i32 {256 if has_tos else 0}, ptr %st.slot")
                        out.append("  br label %dispatch")
                        just_term = True
                    elif name == "vm_branch_rel":
                        d64 = tg.next("d"); step = tg.next("s"); ipn = tg.next("ipn")
                        out.append(f"  {d64} = sext i32 {args[0]} to i64")
                        out.append(f"  {step} = add i64 {d64}, {args[1]}")
                        out.append(f"  {ipn} = getelementptr inbounds i8, ptr %ip, i64 {step}")
                        out.append(f"  store ptr {ipn}, ptr %ip.slot")
                        out.append(f"  store ptr {cur_sp}, ptr %sp.slot")
                        out.append(f"  store i64 {cur_tos}, ptr %tos.slot")
                        out.append(f"  store i32 {256 if has_tos else 0}, ptr %st.slot")
                        out.append("  br label %dispatch")
                        just_term = True
                    elif name in ("vm_branch_if_true", "vm_branch_if_false"):
                        target_oop = "24" if name == "vm_branch_if_true" else "16"
                        cmpv = tg.next("c"); d64 = tg.next("d"); st = tg.next("st"); step = tg.next("s"); ipn = tg.next("ipn")
                        out.append(f"  {cmpv} = icmp eq i64 {args[0]}, {target_oop}")
                        out.append(f"  {d64} = sext i32 {args[1]} to i64")
                        out.append(f"  {st} = add i64 {d64}, {args[2]}")
                        out.append(f"  {step} = select i1 {cmpv}, i64 {st}, i64 {args[2]}")
                        out.append(f"  {ipn} = getelementptr inbounds i8, ptr %ip, i64 {step}")
                        out.append(f"  store ptr {ipn}, ptr %ip.slot")
                        out.append(f"  store ptr {cur_sp}, ptr %sp.slot")
                        out.append(f"  store i64 0, ptr %tos.slot")
                        out.append("  store i32 0, ptr %st.slot")
                        out.append("  br label %dispatch")
                        just_term = True
                    elif name == "vm_return_value":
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
                        pcm = tg.next("pcm"); cm = tg.next("cm")
                        pcsp = tg.next("pcsp"); csp = tg.next("csp")
                        out.append(f"  {pcip} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 1")
                        out.append(f"  {cip} = load ptr, ptr {pcip}")
                        out.append(f"  {pcm} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 3")
                        out.append(f"  {cm} = load ptr, ptr {pcm}")
                        out.append(f"  {pcsp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 4")
                        out.append(f"  {csp} = load ptr, ptr {pcsp}")
                        out.append(f"  store ptr {cip}, ptr %ip.slot")
                        out.append(f"  store ptr {csp}, ptr %sp.slot")
                        out.append(f"  store ptr {cfp}, ptr %fp.slot")
                        out.append(f"  store ptr {cm}, ptr %m.slot")
                        out.append(f"  store i64 {val}, ptr %tos.slot")
                        out.append("  store i32 256, ptr %st.slot")
                        out.append("  br label %dispatch")
                        just_term = True
                    elif name == "vm_send_ic":
                        lit_idx, nargs_s, blen_s = args[0], args[1], args[2]
                        nargs = int(nargs_s)
                        emit_flush()
                        pr = tg.next("pr"); rcvr = tg.next("r")
                        out.append(f"  {pr} = getelementptr inbounds i64, ptr {cur_sp}, i64 {nargs}")
                        out.append(f"  {rcvr} = load i64, ptr {pr}, align 8")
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
                        ic_idx64 = tg.next("ii"); icp = tg.next("icp"); iccp = tg.next("iccp"); icc = tg.next("icc"); hit = tg.next("hit")
                        lh = tg.label("h"); lm = tg.label("m")
                        out.append(f"  {ic_idx64} = zext i32 {lit_idx} to i64")
                        out.append(f"  {icp} = getelementptr inbounds %struct.CompiledMethod, ptr %method, i32 0, i32 15, i64 {ic_idx64}")
                        out.append(f"  {iccp} = getelementptr inbounds %struct.ICSlot, ptr {icp}, i32 0, i32 0")
                        out.append(f"  {icc} = load i32, ptr {iccp}, align 4")
                        out.append(f"  {hit} = icmp eq i32 {icc}, {rcls}")
                        out.append(f"  br i1 {hit}, label %{lh}, label %{lm}, !prof !0")
                        out.append(f"{lm}:")
                        selp = tg.next("sp"); selo = tg.next("so"); seli = tg.next("si"); mm = tg.next("mm")
                        out.append(f"  {selp} = getelementptr inbounds %struct.CompiledMethod, ptr %method, i32 0, i32 14, i64 {ic_idx64}")
                        out.append(f"  {selo} = load i64, ptr {selp}, align 8")
                        out.append(f"  {seli} = trunc i64 {selo} to i32")
                        out.append(f"  {mm} = call ptr @vm_ic_miss(ptr %vm, ptr {icp}, i32 {rcls}, i32 {seli})")
                        out.append(f"  br label %{lh}")
                        out.append(f"{lh}:")
                        cmp_ = tg.next("cmp"); cm = tg.next("cm"); bcp = tg.next("bcp"); bc = tg.next("bc")
                        nfp = tg.next("nfp"); nip = tg.next("nip"); spa = tg.next("spa")
                        out.append(f"  {cmp_} = getelementptr inbounds %struct.ICSlot, ptr {icp}, i32 0, i32 2")
                        out.append(f"  {cm} = load ptr, ptr {cmp_}")
                        out.append(f"  {bcp} = getelementptr inbounds %struct.CompiledMethod, ptr {cm}, i32 0, i32 1")
                        out.append(f"  {bc} = load ptr, ptr {bcp}")
                        out.append(f"  {nfp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i64 1")
                        out.append(f"  {nip} = getelementptr inbounds i8, ptr %ip, i64 {blen_s}")
                        out.append(f"  {spa} = getelementptr inbounds i64, ptr {cur_sp}, i64 {nargs + 1}")
                        for fidx, fty, fval in [
                            (0, "ptr", "%fp"), (1, "ptr", nip), (2, "ptr", "null"),
                            (3, "ptr", "%method"), (4, "ptr", spa), (5, "ptr", cm), (6, "i64", rcvr),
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
                        out.append(f"  store ptr {bc}, ptr %ip.slot")
                        out.append(f"  store ptr {spa}, ptr %sp.slot")
                        out.append(f"  store ptr {nfp}, ptr %fp.slot")
                        out.append(f"  store ptr {cm}, ptr %m.slot")
                        out.append("  store i64 0, ptr %tos.slot")
                        out.append("  store i32 0, ptr %st.slot")
                        out.append("  br label %dispatch")
                        just_term = True
                    else:
                        raise ValueError(f"Unhandled switch-tos intrinsic: {name}")
                elif m_void:
                    name, arg_str = m_void.groups()
                    args = parse_args(arg_str)
                    if name == "vm_stack_push":
                        emit_push(args[0])
                    elif name == "vm_set_temp":
                        idx64 = tg.next("ti"); p = tg.next("tp")
                        out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                        out.append(f"  {p} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 8, i64 {idx64}")
                        out.append(f"  store i64 {args[1]}, ptr {p}, align 8")
                    elif name == "vm_set_ivar":
                        rp = tg.next("rp"); ro = tg.next("ro"); rptr = tg.next("rptr")
                        idx64 = tg.next("ii"); sp = tg.next("ip")
                        out.append(f"  {rp} = getelementptr inbounds %struct.VMFrame, ptr %fp, i32 0, i32 6")
                        out.append(f"  {ro} = load i64, ptr {rp}, align 8")
                        out.append(f"  {rptr} = inttoptr i64 {ro} to ptr")
                        out.append(f"  {idx64} = zext i32 {args[0]} to i64")
                        out.append(f"  {sp} = getelementptr inbounds %struct.VMObject, ptr {rptr}, i32 0, i32 2, i64 {idx64}")
                        out.append(f"  store i64 {args[1]}, ptr {sp}, align 8")
                    elif name == "vm_safepoint":
                        cp = tg.next("cp"); cv = tg.next("cv"); nv = tg.next("nv"); z = tg.next("z")
                        lp = tg.label("sp"); lo = tg.label("so")
                        out.append(f"  {cp} = getelementptr inbounds %struct.VMState, ptr %vm, i32 0, i32 6")
                        out.append(f"  {cv} = load i64, ptr {cp}, align 8")
                        out.append(f"  {nv} = add i64 {cv}, -1")
                        out.append(f"  store i64 {nv}, ptr {cp}, align 8")
                        out.append(f"  {z} = icmp eq i64 {nv}, 0")
                        out.append(f"  br i1 {z}, label %{lp}, label %{lo}, !prof !1")
                        out.append(f"{lp}:")
                        out.append(f"  call void @vm_safepoint_poll(ptr %vm, ptr %fp, ptr %ip)")
                        out.append(f"  br label %{lo}")
                        out.append(f"{lo}:")
                    else:
                        raise ValueError(f"Unhandled switch-tos void intrinsic: {name}")
                else:
                    out.append(ln)

    out.append("}")
    parts.append("\n".join(out))
    parts.append(PROF_METADATA)
    return "\n".join(parts)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("canonical_ll")
    ap.add_argument("--target", choices=["x86_64", "aarch64", "wasm32"], required=True)
    ap.add_argument("--mode", choices=["threaded", "switch", "switch-tos"], required=True)
    ap.add_argument("-o", "--output", required=True)
    args = ap.parse_args()

    if args.mode == "threaded":
        ir = generate_threaded_ir(args.canonical_ll, args.target)
    elif args.mode == "switch-tos":
        ir = generate_switch_tos_ir(args.canonical_ll, args.target)
    else:
        ir = generate_switch_ir(args.canonical_ll, args.target)

    with open(args.output, "w", encoding="utf-8") as f:
        f.write(ir)


if __name__ == "__main__":
    main()
