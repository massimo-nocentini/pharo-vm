#!/usr/bin/env python3
"""lower_pass1_wasm.py - Pass 1 WebAssembly Backend of the Unified LLVM IR
                         Instruction Representation for Pharo's Emscripten StackVM.

Lowers the EXACT SAME canonical.ll (compiled from src/llvmir/src/bytecodes.c)
into a single-loop reducible WebAssembly `br_table` interpreter with:
  - Single loop header (`dispatch:`) handling both TOS=0 (cases 0..255) and
    TOS=1 (cases 256..511) in one WebAssembly `br_table` (zero irreducible CFG)
  - 6 hot VM registers kept in Wasm SSA locals (`%ip`, `%sp`, `%fpb`, `%tos`,
    `%method`, `%bc`) with biased `%fpb = %fp - 128` so all StackPage frame
    slots and short temps 0..11 fold non-negative constant offsets directly
    into WebAssembly `load`/`store offset=N`
  - Under `--address32` (32-bit linear memory, `MEMORY64=2`), `%ip`, `%sp`,
    `%fpb`, `%vm_mc`, `%vm_limp` and all address arithmetic are native `i32`
    SSA locals, eliminating 64-bit address arithmetic and `i32.wrap_i64`
    conversions when paired with Emscripten's `--memory64-lowering` and
    `wasm-narrow.mjs`
  - Compact grouped slot-masked handlers for lit/send/jump/store families to
    keep the Wasm function small for V8 TurboFan / SpiderMonkey Ion
  - Shared in-function hot send (3-probe 4096x8-word methodCache + quick prims
    + inline hot prims), FullBlockClosure activation, fast StackPage return,
    and compare-and-branch fusion
  - Synchronous Emscripten heartbeat polling (`--ioHeartbeatPollCountdown < 0`)
    on every method activation, closure activation, and backward jump
  - Outlined `cold` C runtime helper calls (`llvmir_rt_*` in runtime_bridge.inc)
    keeping all hot paths call-free and compatible with WASM_SJLJ (`wasm`,
    `wasm-legacy`, `emscripten`), `MEMORY64=1`/`2`, and `WASM_TUNE=NARROW`.

Usage:
    python3 src/llvmir/tools/lower_pass1_wasm.py [--address32] canonical.ll -o interp_pass1_wasm.ll
"""
import argparse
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
    OFF_CLEAN_CL_CI,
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
    OFF_POINT_HDR,
    OFF_PRIM_AT,
    OFF_PRIM_ATPUT,
    OFF_PRIM_CLASS,
    OFF_PRIM_FCL,
    OFF_PRIM_IDENT,
    OFF_PRIM_IDHASH,
    OFF_PRIM_NEW,
    OFF_PRIM_NEW_ARG,
    OFF_PRIM_SAT,
    OFF_PRIM_SATPUT,
    OFF_PRIM_SIZE,
    OFF_SCAV_THR_P,
    OFF_SPACE_MASK,
    OFF_SPL_SELS,
    OFF_STACK_LIM_P,
    OFF_TRUE,
    OPCODE_TABLE,
    TempGen,
    clean_ir_line,
    get_block_successors,
    parse_args,
    parse_canonical_ll,
    simulate_block_tos,
)

FP_BIAS = 128

WASM64_DATALAYOUT = (
    "e-m:e-p:64:64-p10:8:8-p20:8:8-i64:64-i128:128-f128:64-n32:64-S128-ni:1:10:20"
)
WASM64_TRIPLE = "wasm64-unknown-emscripten"

# Families grouped into one shared case block per TOS state (extracting slot from %bc)
# to keep the single Wasm function compact while folding constant offsets for
# push_ivar (0..15), push_temp (64..75), and pop_store_temp (208..215).
GROUPED_FAMILIES: List[Tuple[str, str, List[int], str]] = [
    ("push_lit_var", "bc_push_lit_var", list(range(16, 32)), "mask15"),
    ("push_lit", "bc_push_lit", list(range(32, 64)), "mask31"),
    ("send_special", "bc_send_special", [115, 116, 117, 123, 124, 125], "sub96"),
    ("send_lit_0", "bc_send_lit_0", list(range(128, 144)), "mask15"),
    ("send_lit_1", "bc_send_lit_1", list(range(144, 160)), "mask15"),
    ("send_lit_2", "bc_send_lit_2", list(range(160, 176)), "mask15"),
    ("jump_short", "bc_jump_short", list(range(176, 184)), "mask7"),
    ("jump_true_short", "bc_jump_true_short", list(range(184, 192)), "mask7"),
    ("jump_false_short", "bc_jump_false_short", list(range(192, 200)), "mask7"),
    ("pop_store_ivar", "bc_pop_store_ivar", list(range(200, 208)), "mask7"),
]


class MergeTarget:
    """Collects incoming SSA edges to a shared merge block and emits valid phis."""

    def __init__(self, name: str, params: List[Tuple[str, str]]):
        self.name = name
        self.params = params
        self.edges: List[Tuple[str, Dict[str, str]]] = []

    def branch_from(self, out: List[str], from_lbl: str, **vals: str) -> None:
        assert len(vals) == len(self.params), (
            f"MergeTarget {self.name}: expected {len(self.params)} vals, got {len(vals)}"
        )
        self.edges.append((from_lbl, vals))
        out.append(f"  br label %{self.name}")

    def emit_header(self, out: List[str]) -> bool:
        if not self.edges:
            return False
        out.append(f"{self.name}:")
        for var, ty in self.params:
            pairs = ", ".join(f"[ {vals[var]}, %{lbl} ]" for lbl, vals in self.edges)
            out.append(f"  %{var} = phi {ty} {pairs}")
        return True


def emit_wasm_interpreter(
    funcs: Dict[str, CanonicalFunc],
    prof_map: Dict[str, str],
    llvm_decls: List[str],
    address32: bool = False,
    aot: bool = False,
    target_datalayout: str = WASM64_DATALAYOUT,
    target_triple: str = WASM64_TRIPLE,
) -> str:
    tg_top = TempGen("w_")
    # Address type for hot VM locals (%ip, %sp, %fpb, %vm_mc, %vm_limp, mc entries):
    #   address32=True  -> i32 (pure 32-bit Wasm address arithmetic; zero wrap_i64!)
    #   address32=False -> ptr (64-bit memory64 pointers)
    ATY = "i32" if address32 else "ptr"

    # ---- Address abstraction helpers (works identically for i32 and ptr!) ----
    def addr_to_ptr(out: List[str], tg: TempGen, a: str, const_off: int = 0) -> str:
        """Convert hot address `a` + non-negative `const_off` into a `ptr` for load/store."""
        if address32:
            a64 = tg.next("a64")
            p0 = tg.next("p0")
            out.append(f"  {a64} = zext i32 {a} to i64")
            out.append(f"  {p0} = inttoptr i64 {a64} to ptr")
            if const_off == 0:
                return p0
            p = tg.next("p")
            out.append(f"  {p} = getelementptr i8, ptr {p0}, i64 {const_off}")
            return p
        else:
            if const_off == 0:
                return a
            p = tg.next("p")
            out.append(f"  {p} = getelementptr i8, ptr {a}, i64 {const_off}")
            return p

    def ptr_to_addr(out: List[str], tg: TempGen, p: str) -> str:
        """Convert a `ptr` (e.g. loaded from C struct) into hot address type ATY."""
        if address32:
            pi = tg.next("pi")
            a = tg.next("a32")
            out.append(f"  {pi} = ptrtoint ptr {p} to i64")
            out.append(f"  {a} = trunc i64 {pi} to i32")
            return a
        return p

    def oop_to_addr(out: List[str], tg: TempGen, oop: str) -> str:
        """Convert an i64 Spur64 oop into hot address type ATY."""
        if address32:
            a = tg.next("oa")
            out.append(f"  {a} = trunc i64 {oop} to i32")
            return a
        p = tg.next("op")
        out.append(f"  {p} = inttoptr i64 {oop} to ptr")
        return p

    def addr_add_const(out: List[str], tg: TempGen, a: str, delta: int) -> str:
        if delta == 0:
            return a
        r = tg.next("aa")
        if address32:
            out.append(f"  {r} = add i32 {a}, {delta}")
        else:
            out.append(f"  {r} = getelementptr i8, ptr {a}, i64 {delta}")
        return r

    def addr_add_i32(out: List[str], tg: TempGen, a: str, d32: str, signed: bool = False) -> str:
        r = tg.next("ad")
        if address32:
            out.append(f"  {r} = add i32 {a}, {d32}")
        else:
            d64 = tg.next("ad64")
            op = "sext" if signed else "zext"
            out.append(f"  {d64} = {op} i32 {d32} to i64")
            out.append(f"  {r} = getelementptr i8, ptr {a}, i64 {d64}")
        return r

    def addr_add_i64(out: List[str], tg: TempGen, a: str, d64: str) -> str:
        r = tg.next("a6")
        if address32:
            d32 = tg.next("d32")
            out.append(f"  {d32} = trunc i64 {d64} to i32")
            out.append(f"  {r} = add i32 {a}, {d32}")
        else:
            out.append(f"  {r} = getelementptr i8, ptr {a}, i64 {d64}")
        return r

    def addr_ld(out: List[str], tg: TempGen, ty: str, a: str, const_off: int, align: int, dst: Optional[str] = None) -> str:
        p = addr_to_ptr(out, tg, a, const_off)
        r = dst or tg.next("ld")
        out.append(f"  {r} = load {ty}, ptr {p}, align {align}")
        return r

    def addr_ld_addr(out: List[str], tg: TempGen, a: str, const_off: int, dst: Optional[str] = None) -> str:
        """Load a pointer/address stored at (a + const_off) directly as ATY (i32 load in address32!)."""
        p = addr_to_ptr(out, tg, a, const_off)
        r = dst or tg.next("lda")
        if address32:
            # Little-endian 64-bit pointer with value < 4 GiB: low 32 bits ARE the 32-bit address!
            out.append(f"  {r} = load i32, ptr {p}, align 4")
        else:
            out.append(f"  {r} = load ptr, ptr {p}, align 8")
        return r

    def addr_st(out: List[str], tg: TempGen, ty: str, val: str, a: str, const_off: int, align: int) -> None:
        p = addr_to_ptr(out, tg, a, const_off)
        out.append(f"  store {ty} {val}, ptr {p}, align {align}")

    def addr_st_addr(out: List[str], tg: TempGen, val_a: str, a: str, const_off: int) -> None:
        """Store a 64-bit pointer/address slot at (a + const_off) from hot address `val_a`."""
        p = addr_to_ptr(out, tg, a, const_off)
        if address32:
            v64 = tg.next("va64")
            out.append(f"  {v64} = zext i32 {val_a} to i64")
            out.append(f"  store i64 {v64}, ptr {p}, align 8")
        else:
            out.append(f"  store ptr {val_a}, ptr {p}, align 8")

    def addr_is_null(out: List[str], tg: TempGen, a: str) -> str:
        r = tg.next("isnul")
        if address32:
            out.append(f"  {r} = icmp eq i32 {a}, 0")
        else:
            out.append(f"  {r} = icmp eq ptr {a}, null")
        return r

    def addr_ult(out: List[str], tg: TempGen, a: str, b: str) -> str:
        r = tg.next("ault")
        out.append(f"  {r} = icmp ult {ATY} {a}, {b}")
        return r

    def addr_keep(out: List[str], tg: TempGen, a: str) -> str:
        r = tg.next("kp")
        out.append(f'  {r} = call {ATY} asm "", "=r,0"({ATY} {a})')
        return r

    NULL_ADDR = "0" if address32 else "null"

    # Shared merge targets inside @llvmir_trampoline_run
    m_dispatch = MergeTarget(
        "dispatch",
        [
            ("ip", ATY),
            ("sp", ATY),
            ("fpb", ATY),
            ("tos", "i64"),
            ("method", "i64"),
            ("bc", "i32"),
        ],
    )
    m_cmp_true = MergeTarget(
        "hot_cmp_true",
        [("ct_ip", ATY), ("ct_sp", ATY), ("ct_fpb", ATY), ("ct_m", "i64"), ("ct_tos", "i64")],
    )
    m_cmp_false = MergeTarget(
        "hot_cmp_false",
        [("cf_ip", ATY), ("cf_sp", ATY), ("cf_fpb", ATY), ("cf_m", "i64"), ("cf_tos", "i64")],
    )
    m_ret_method = MergeTarget(
        "hot_ret_method",
        [
            ("rm_ip", ATY),
            ("rm_sp", ATY),
            ("rm_fpb", ATY),
            ("rm_m", "i64"),
            ("rm_val", "i64"),
            ("rm_htos", "i1"),
            ("rm_tos", "i64"),
        ],
    )
    m_ret_block = MergeTarget(
        "hot_ret_block",
        [
            ("rb_ip", ATY),
            ("rb_sp", ATY),
            ("rb_fpb", ATY),
            ("rb_m", "i64"),
            ("rb_val", "i64"),
            ("rb_htos", "i1"),
            ("rb_tos", "i64"),
        ],
    )
    m_send = MergeTarget(
        "hot_send",
        [
            ("sd_ip", ATY),
            ("sd_sp", ATY),
            ("sd_fpb", ATY),
            ("sd_m", "i64"),
            ("sd_sel", "i64"),
            ("sd_nargs", "i32"),
        ],
    )
    m_send_tag = MergeTarget(
        "hot_send_tag",
        [
            ("st_ip", ATY),
            ("st_sp", ATY),
            ("st_fpb", ATY),
            ("st_m", "i64"),
            ("st_sel", "i64"),
            ("st_nargs", "i32"),
            ("st_rcvr", "i64"),
            ("st_tag", "i32"),
        ],
    )
    m_closure = MergeTarget(
        "hot_closure",
        [
            ("cl_ip", ATY),
            ("cl_sp", ATY),
            ("cl_fpb", ATY),
            ("cl_m", "i64"),
            ("cl_nargs", "i32"),
            ("cl_rcvr", "i64"),
            ("cl_mc", ATY),
        ],
    )

    # Cold C-call exit merge targets
    m_cold_gen_s1 = MergeTarget(
        "cold_generic_s1",
        [("gs1_ip", ATY), ("gs1_sp", ATY), ("gs1_fpb", ATY), ("gs1_m", "i64"), ("gs1_tos", "i64")],
    )
    m_cold_gen_s0 = MergeTarget(
        "cold_generic_s0",
        [("gs0_ip", ATY), ("gs0_sp", ATY), ("gs0_fpb", ATY), ("gs0_m", "i64")],
    )
    m_cold_arith_s1 = MergeTarget(
        "cold_arith_s1",
        [("as1_ip", ATY), ("as1_sp", ATY), ("as1_fpb", ATY), ("as1_m", "i64"), ("as1_tos", "i64")],
    )
    m_cold_arith_s0 = MergeTarget(
        "cold_arith_s0",
        [("as0_ip", ATY), ("as0_sp", ATY), ("as0_fpb", ATY), ("as0_m", "i64")],
    )
    m_cold_fbox = MergeTarget(
        "cold_float_box",
        [("fb_ip", ATY), ("fb_sp", ATY), ("fb_fpb", ATY), ("fb_m", "i64"), ("fb_val", "double")],
    )
    m_cold_marry_tc = MergeTarget(
        "cold_marry_tc",
        [("mt_ip", ATY), ("mt_sp", ATY), ("mt_fpb", ATY), ("mt_m", "i64")],
    )
    m_cold_marry_cl = MergeTarget(
        "cold_marry_cl",
        [("mc_ip", ATY), ("mc_sp", ATY), ("mc_fpb", ATY), ("mc_m", "i64"), ("mc_nc", "i32")],
    )
    m_cold_ctx_ivar = MergeTarget(
        "cold_ctx_ivar",
        [("ci_ip", ATY), ("ci_sp", ATY), ("ci_fpb", ATY), ("ci_m", "i64"), ("ci_idx", "i32")],
    )
    m_cold_overflow = MergeTarget(
        "cold_overflow",
        [("ov_ip", ATY), ("ov_sp", ATY), ("ov_fpb", ATY), ("ov_m", "i64")],
    )
    m_cold_events = MergeTarget(
        "cold_events",
        [("ev_ip", ATY), ("ev_sp", ATY), ("ev_fpb", ATY), ("ev_m", "i64")],
    )
    m_cold_aot_enter = MergeTarget(
        "cold_aot_enter",
        [("ae_fn", "ptr"), ("ae_sp", "ptr"), ("ae_fp", "ptr"), ("ae_m", "i64"), ("ae_dpc", "i32"), ("ae_mc", "ptr")],
    )
    m_cold_return = MergeTarget(
        "cold_return",
        [
            ("cr_ip", ATY),
            ("cr_sp", ATY),
            ("cr_fpb", ATY),
            ("cr_m", "i64"),
            ("cr_val", "i64"),
            ("cr_is_caller", "i32"),
        ],
    )
    m_cold_send_miss = MergeTarget(
        "cold_send_miss",
        [
            ("sm_ip", ATY),
            ("sm_sp", ATY),
            ("sm_fpb", ATY),
            ("sm_m", "i64"),
            ("sm_sel", "i64"),
            ("sm_tag", "i32"),
            ("sm_nargs", "i32"),
        ],
    )
    m_cold_call_prim = MergeTarget(
        "cold_call_prim",
        [
            ("cp_ip", ATY),
            ("cp_sp", ATY),
            ("cp_fpb", ATY),
            ("cp_m", "i64"),
            ("cp_mc", ATY),
            ("cp_nargs", "i32"),
        ],
    )
    m_cold_exec_method = MergeTarget(
        "cold_exec_method",
        [
            ("em_ip", ATY),
            ("em_sp", ATY),
            ("em_fpb", ATY),
            ("em_m", "i64"),
            ("em_mc", ATY),
            ("em_nargs", "i32"),
        ],
    )

    def emit_load_vm(out: List[str], tg: TempGen, ty: str, off: int, dst: Optional[str] = None) -> str:
        p = tg.next("vmp")
        r = dst or tg.next("vmv")
        out.append(f"  {p} = getelementptr inbounds i8, ptr %vm, i64 {off}")
        out.append(f"  {r} = load {ty}, ptr {p}, align 8")
        return r

    def emit_load_vm_addr(out: List[str], tg: TempGen, off: int, dst: Optional[str] = None) -> str:
        p = tg.next("vmp")
        r = dst or tg.next("vma")
        out.append(f"  {p} = getelementptr inbounds i8, ptr %vm, i64 {off}")
        if address32:
            out.append(f"  {r} = load i32, ptr {p}, align 4")
        else:
            out.append(f"  {r} = load ptr, ptr {p}, align 8")
        return r

    def emit_fetch_dispatch(
        out: List[str],
        tg: TempGen,
        from_lbl: str,
        ip_v: str,
        sp_v: str,
        fpb_v: str,
        tos_v: str,
        m_v: str,
        out_tos: int,
    ) -> None:
        bc8 = addr_ld(out, tg, "i8", ip_v, 0, 1)
        bc32 = tg.next("nbc")
        bc_k = tg.next("nbck")
        out.append(f"  {bc32} = zext i8 {bc8} to i32")
        if out_tos == 1:
            bc_s1 = tg.next("nbcs1")
            out.append(f"  {bc_s1} = add nuw nsw i32 {bc32}, 256")
            # KEEP(bc): prevents LLVM from hoisting/threading load+switch into nested loops
            out.append(f'  {bc_k} = call i32 asm "", "=r,0"(i32 {bc_s1})')
            m_dispatch.branch_from(
                out, from_lbl, ip=ip_v, sp=sp_v, fpb=fpb_v, tos=tos_v, method=m_v, bc=bc_k
            )
        else:
            out.append(f'  {bc_k} = call i32 asm "", "=r,0"(i32 {bc32})')
            m_dispatch.branch_from(
                out, from_lbl, ip=ip_v, sp=sp_v, fpb=fpb_v, tos=tos_v, method=m_v, bc=bc_k
            )

    def emit_reload_and_dispatch(out: List[str], tg: TempGen, from_lbl: str, out_tos: int) -> None:
        nip = emit_load_vm_addr(out, tg, OFF_OUT_IP)
        nsp = emit_load_vm_addr(out, tg, OFF_OUT_SP)
        nfp = emit_load_vm_addr(out, tg, OFF_OUT_FP)
        nfpb = addr_add_const(out, tg, nfp, -FP_BIAS)
        nm = emit_load_vm(out, tg, "i64", OFF_OUT_METHOD)
        if out_tos == 1:
            ntos = emit_load_vm(out, tg, "i64", OFF_OUT_TOS)
            emit_fetch_dispatch(out, tg, from_lbl, nip, nsp, nfpb, ntos, nm, 1)
        else:
            emit_fetch_dispatch(out, tg, from_lbl, nip, nsp, nfpb, "0", nm, 0)

    # -----------------------------------------------------------------
    # Lower one (handler_tag, canonical_fn, in_tos, slot_spec)
    # -----------------------------------------------------------------
    def lower_case_handler(
        tag: str,
        cf: CanonicalFunc,
        in_tos: int,
        slot_spec,
    ) -> Tuple[str, List[str]]:
        prefix = f"h_{tag}_s{in_tos}_"
        tg = TempGen(prefix)

        block_map: Dict[str, BasicBlock] = {b.label: b for b in cf.blocks}
        entry_lbl = cf.blocks[0].label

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
            _is_term, succs = get_block_successors(b.lines)
            out_tos = simulate_block_tos(b.lines, block_in_tos[lbl])
            for s in succs:
                if lbl not in preds_map[s]:
                    preds_map[s].append(lbl)
                if s not in block_in_tos:
                    block_in_tos[s] = out_tos
                else:
                    assert block_in_tos[s] == out_tos, (
                        f"{tag}: inconsistent TOS at {s}: {block_in_tos[s]} vs {out_tos}"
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
                cur_tos = "%tos" if has_tos else "%tos"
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
                    cur_tos = "%tos"

            def emit_flush():
                nonlocal cur_sp, cur_tos, has_tos
                if has_tos:
                    sp_new = addr_add_const(b_lines, tg, cur_sp, -8)
                    addr_st(b_lines, tg, "i64", cur_tos, sp_new, 0, 8)
                    cur_sp = sp_new
                    has_tos = False

            def emit_push(val: str):
                nonlocal cur_sp, cur_tos, has_tos
                if has_tos:
                    sp_new = addr_add_const(b_lines, tg, cur_sp, -8)
                    addr_st(b_lines, tg, "i64", cur_tos, sp_new, 0, 8)
                    cur_sp = sp_new
                cur_tos = val
                has_tos = True

            def emit_pop(dst: str):
                nonlocal cur_sp, cur_tos, has_tos
                if has_tos:
                    b_lines.append(f"  {dst} = add i64 {cur_tos}, 0")
                    has_tos = False
                else:
                    addr_ld(b_lines, tg, "i64", cur_sp, 0, 8, dst)
                    cur_sp = addr_add_const(b_lines, tg, cur_sp, 8)

            def emit_drop(count: int):
                nonlocal cur_sp, cur_tos, has_tos
                rem = count
                if has_tos and rem > 0:
                    has_tos = False
                    rem -= 1
                if rem > 0:
                    cur_sp = addr_add_const(b_lines, tg, cur_sp, rem * 8)

            def emit_temp_base_off(idx_expr: str, const_idx: Optional[int]) -> Tuple[str, int]:
                """Return (base_addr: ATY, non_negative_const_off: int) for a frame temp/arg."""
                na8 = addr_ld(b_lines, tg, "i8", "%fpb", FP_BIAS - 23, 1)
                na32 = tg.next("na32")
                is_arg = tg.next("isarg")
                b_lines.append(f"  {na32} = zext i8 {na8} to i32")
                idx_val = str(const_idx) if const_idx is not None else idx_expr
                b_lines.append(f"  {is_arg} = icmp ult i32 {idx_val}, {na32}")
                if const_idx is not None and const_idx <= 11:
                    const_off = (FP_BIAS - 40) - 8 * const_idx  # 88 - 8*n >= 0
                    if address32:
                        na_b = tg.next("nab")
                        arg_add = tg.next("arga")
                        off_v = tg.next("offv")
                        base_a = tg.next("tbase")
                        b_lines.append(f"  {na_b} = shl nuw nsw i32 {na32}, 3")
                        b_lines.append(f"  {arg_add} = select i1 {is_arg}, i32 48, i32 0")
                        b_lines.append(f"  {off_v} = add nuw nsw i32 {na_b}, {arg_add}")
                        b_lines.append(f"  {base_a} = add i32 %fpb, {off_v}")
                        return base_a, const_off
                    else:
                        na64 = tg.next("na64")
                        na_b = tg.next("nab")
                        arg_add = tg.next("arga")
                        off_v = tg.next("offv")
                        base_p = tg.next("tbase")
                        b_lines.append(f"  {na64} = zext i32 {na32} to i64")
                        b_lines.append(f"  {na_b} = shl nuw nsw i64 {na64}, 3")
                        b_lines.append(f"  {arg_add} = select i1 {is_arg}, i64 48, i64 0")
                        b_lines.append(f"  {off_v} = add nuw nsw i64 {na_b}, {arg_add}")
                        b_lines.append(f"  {base_p} = getelementptr i8, ptr %fpb, i64 {off_v}")
                        return base_p, const_off
                else:
                    if address32:
                        diff = tg.next("diff")
                        diff8 = tg.next("diff8")
                        arg_add = tg.next("arga")
                        off_v = tg.next("offv")
                        base_a = tg.next("tbase")
                        b_lines.append(f"  {diff} = sub i32 {na32}, {idx_expr}")
                        b_lines.append(f"  {diff8} = shl i32 {diff}, 3")
                        b_lines.append(f"  {arg_add} = select i1 {is_arg}, i32 48, i32 0")
                        b_lines.append(f"  {off_v} = add i32 {diff8}, {arg_add}")
                        b_lines.append(f"  {base_a} = add i32 %fpb, {off_v}")
                        return base_a, FP_BIAS - 40
                    else:
                        na64 = tg.next("na64")
                        idx64 = tg.next("i64")
                        diff = tg.next("diff")
                        diff8 = tg.next("diff8")
                        arg_add = tg.next("arga")
                        off_v = tg.next("offv")
                        base_p = tg.next("tbase")
                        b_lines.append(f"  {na64} = zext i32 {na32} to i64")
                        b_lines.append(f"  {idx64} = zext i32 {idx_expr} to i64")
                        b_lines.append(f"  {diff} = sub nsw i64 {na64}, {idx64}")
                        b_lines.append(f"  {diff8} = shl nsw i64 {diff}, 3")
                        b_lines.append(f"  {arg_add} = select i1 {is_arg}, i64 48, i64 0")
                        b_lines.append(f"  {off_v} = add nsw i64 {diff8}, {arg_add}")
                        b_lines.append(f"  {base_p} = getelementptr i8, ptr %fpb, i64 {off_v}")
                        return base_p, FP_BIAS - 40

            def emit_mem_ptr(oop_v: str, off_v: str) -> str:
                """Build ptr for vm_mem_{ld,st}(oop_v, off_v), preserving non-negative const offsets."""
                if address32:
                    b32 = tg.next("mb32")
                    b_lines.append(f"  {b32} = trunc i64 {oop_v} to i32")
                    if off_v.lstrip("-").isdigit():
                        c = int(off_v)
                        if c >= 0:
                            return addr_to_ptr(b_lines, tg, b32, c)
                        a32 = tg.next("ma32")
                        b_lines.append(f"  {a32} = add i32 {b32}, {c}")
                        return addr_to_ptr(b_lines, tg, a32, 0)
                    # Dynamic (or foldable constant) i64 offset:
                    # keep gep on zext(b32) when tag is constant-slot push_ivar so LLVM folds offset=8+8*n!
                    if isinstance(slot_spec, int) and tag.startswith("op") and int(tag[2:]) < 16:
                        p0 = addr_to_ptr(b_lines, tg, b32, 0)
                        ep = tg.next("mep")
                        b_lines.append(f"  {ep} = getelementptr i8, ptr {p0}, i64 {off_v}")
                        return ep
                    o32 = tg.next("mo32")
                    a32 = tg.next("ma32")
                    b_lines.append(f"  {o32} = trunc i64 {off_v} to i32")
                    b_lines.append(f"  {a32} = add i32 {b32}, {o32}")
                    return addr_to_ptr(b_lines, tg, a32, 0)
                else:
                    bp = tg.next("mbp")
                    ep = tg.next("mep")
                    b_lines.append(f"  {bp} = inttoptr i64 {oop_v} to ptr")
                    b_lines.append(f"  {ep} = getelementptr i8, ptr {bp}, i64 {off_v}")
                    return ep

            # Special superinstruction: pushOne (op 81) + add (op 96) in State 1
            # (fuses `i + 1` in loops, eliminating one br_table dispatch just like fastinterp!)
            if tag == "op81" and in_tos == 1 and lbl == entry_lbl:
                p1_nb = addr_ld(b_lines, tg, "i8", "%ip", 1, 1)
                p1_is96 = tg.next("p1is96")
                p1_t1 = tg.next("p1t1")
                p1_smi = tg.next("p1smi")
                p1_go = tg.next("p1go")
                p1_lfast = tg.label("p1_add")
                p1_lslow = tg.label("p1_norm")
                b_lines.extend([
                    f"  {p1_is96} = icmp eq i8 {p1_nb}, 96",
                    f"  {p1_t1} = and i64 %tos, 1",
                    f"  {p1_smi} = icmp ne i64 {p1_t1}, 0",
                    f"  {p1_go} = and i1 {p1_is96}, {p1_smi}",
                    f"  br i1 {p1_go}, label %{p1_lfast}, label %{p1_lslow}",
                    f"{p1_lfast}:",
                ])
                p1_ov = tg.next("p1ov")
                p1_res = tg.next("p1res")
                p1_ovb = tg.next("p1ovb")
                p1_lok = tg.label("p1_ok")
                b_lines.extend([
                    f"  {p1_ov} = call {{ i64, i1 }} @llvm.sadd.with.overflow.i64(i64 %tos, i64 8)",
                    f"  {p1_res} = extractvalue {{ i64, i1 }} {p1_ov}, 0",
                    f"  {p1_ovb} = extractvalue {{ i64, i1 }} {p1_ov}, 1",
                    f"  br i1 {p1_ovb}, label %{p1_lslow}, label %{p1_lok}, !prof !1",
                    f"{p1_lok}:",
                ])
                p1_nip = addr_add_const(b_lines, tg, "%ip", 2)
                emit_fetch_dispatch(b_lines, tg, p1_lok, p1_nip, "%sp", "%fpb", p1_res, "%method", 1)
                b_lines.append(f"{p1_lslow}:")
                cur_exit_lbl = p1_lslow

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
                        if isinstance(slot_spec, int):
                            b_lines.append(f"  {dst} = add i32 {slot_spec}, 0")
                        elif slot_spec == "mask15":
                            b_lines.append(f"  {dst} = and i32 %bc, 15")
                        elif slot_spec == "mask31":
                            b_lines.append(f"  {dst} = and i32 %bc, 31")
                        elif slot_spec == "mask7":
                            b_lines.append(f"  {dst} = and i32 %bc, 7")
                        elif slot_spec == "sub96":
                            if in_tos == 1:
                                b_lines.append(f"  {dst} = sub i32 %bc, 352")
                            else:
                                b_lines.append(f"  {dst} = sub i32 %bc, 96")
                        else:
                            raise ValueError(f"Unknown slot_spec: {slot_spec}")
                    elif name == "vm_imm_u8":
                        bv = addr_ld(b_lines, tg, "i8", "%ip", int(args[0]), 1)
                        b_lines.append(f"  {dst} = zext i8 {bv} to i32")
                    elif name == "vm_imm_i8":
                        bv = addr_ld(b_lines, tg, "i8", "%ip", int(args[0]), 1)
                        b_lines.append(f"  {dst} = sext i8 {bv} to i32")
                    elif name == "vm_stack_pop":
                        emit_pop(dst)
                    elif name == "vm_stack_peek":
                        depth = int(args[0])
                        if has_tos and depth == 0:
                            b_lines.append(f"  {dst} = add i64 {cur_tos}, 0")
                        else:
                            mem_depth = depth - 1 if has_tos else depth
                            addr_ld(b_lines, tg, "i64", cur_sp, mem_depth * 8, 8, dst)
                    elif name == "vm_stack_peek_dyn":
                        assert not has_tos, f"{tag}: vm_stack_peek_dyn requires flushed stack"
                        if address32:
                            off32 = tg.next("pko")
                            b_lines.append(f"  {off32} = shl i32 {args[0]}, 3")
                            pa = addr_add_i32(b_lines, tg, cur_sp, off32)
                            addr_ld(b_lines, tg, "i64", pa, 0, 8, dst)
                        else:
                            idx64 = tg.next("pkd")
                            p = tg.next("pkp")
                            b_lines.append(f"  {idx64} = zext i32 {args[0]} to i64")
                            b_lines.append(f"  {p} = getelementptr inbounds i64, ptr {cur_sp}, i64 {idx64}")
                            b_lines.append(f"  {dst} = load i64, ptr {p}, align 8")
                    elif name == "vm_get_receiver":
                        addr_ld(b_lines, tg, "i64", "%fpb", FP_BIAS - 32, 8, dst)
                    elif name == "vm_get_method":
                        b_lines.append(f"  {dst} = add i64 %method, 0")
                    elif name == "vm_read_method_header":
                        ma = oop_to_addr(b_lines, tg, "%method")
                        addr_ld(b_lines, tg, "i64", ma, 8, 8, dst)
                    elif name == "vm_read_literal":
                        ma = oop_to_addr(b_lines, tg, "%method")
                        if address32:
                            off32 = tg.next("loff")
                            b_lines.append(f"  {off32} = shl i32 {args[0]}, 3")
                            base = addr_add_i32(b_lines, tg, ma, off32)
                            addr_ld(b_lines, tg, "i64", base, 16, 8, dst)
                        else:
                            idx64 = tg.next("lidx")
                            off = tg.next("loff")
                            base = tg.next("lbase")
                            lp = tg.next("lp")
                            b_lines.append(f"  {idx64} = zext i32 {args[0]} to i64")
                            b_lines.append(f"  {off} = shl nuw nsw i64 {idx64}, 3")
                            b_lines.append(f"  {base} = getelementptr inbounds i8, ptr {ma}, i64 {off}")
                            b_lines.append(f"  {lp} = getelementptr inbounds i8, ptr {base}, i64 16")
                            b_lines.append(f"  {dst} = load i64, ptr {lp}, align 8")
                    elif name == "vm_get_temp":
                        if not args[0].isdigit() and isinstance(slot_spec, int):
                            tbase, toff = emit_temp_base_off(args[0], slot_spec)
                        else:
                            tbase, toff = emit_temp_base_off(args[0], int(args[0]) if args[0].isdigit() else None)
                        addr_ld(b_lines, tg, "i64", tbase, toff, 8, dst)
                    elif name == "vm_get_temp_dyn":
                        tbase, toff = emit_temp_base_off(args[0], None)
                        addr_ld(b_lines, tg, "i64", tbase, toff, 8, dst)
                    elif name == "vm_frame_has_context":
                        bv = addr_ld(b_lines, tg, "i8", "%fpb", FP_BIAS - 22, 1)
                        b_lines.append(f"  {dst} = zext i8 {bv} to i32")
                    elif name == "vm_frame_context":
                        addr_ld(b_lines, tg, "i64", "%fpb", FP_BIAS - 16, 8, dst)
                    elif name == "vm_nil":
                        b_lines.append(f"  {dst} = add i64 %vm_nil, 0")
                    elif name == "vm_true":
                        b_lines.append(f"  {dst} = add i64 %vm_true, 0")
                    elif name == "vm_false":
                        b_lines.append(f"  {dst} = add i64 %vm_false, 0")
                    elif name == "vm_hidden_roots":
                        emit_load_vm(b_lines, tg, "i64", OFF_HIDDEN_ROOTS, dst)
                    elif name == "vm_special_selector":
                        sels = emit_load_vm_addr(b_lines, tg, OFF_SPL_SELS)
                        if address32:
                            i16 = tg.next("spl16")
                            b_lines.append(f"  {i16} = shl i32 {args[0]}, 4")
                            base = addr_add_i32(b_lines, tg, sels, i16)
                            addr_ld(b_lines, tg, "i64", base, 8, 8, dst)
                        else:
                            i64 = tg.next("spli")
                            i16 = tg.next("spl16")
                            base = tg.next("splb")
                            ep = tg.next("splep")
                            b_lines.append(f"  {i64} = zext i32 {args[0]} to i64")
                            b_lines.append(f"  {i16} = shl nuw nsw i64 {i64}, 4")
                            b_lines.append(f"  {base} = getelementptr inbounds i8, ptr {sels}, i64 {i16}")
                            b_lines.append(f"  {ep} = getelementptr inbounds i8, ptr {base}, i64 8")
                            b_lines.append(f"  {dst} = load i64, ptr {ep}, align 8")
                    elif name == "vm_special_nargs":
                        sels = emit_load_vm_addr(b_lines, tg, OFF_SPL_SELS)
                        if address32:
                            i16 = tg.next("spl16")
                            b_lines.append(f"  {i16} = shl i32 {args[0]}, 4")
                            base = addr_add_i32(b_lines, tg, sels, i16)
                            val = addr_ld(b_lines, tg, "i64", base, 16, 8)
                        else:
                            i64 = tg.next("spli")
                            i16 = tg.next("spl16")
                            base = tg.next("splb")
                            ep = tg.next("splep")
                            val = tg.next("splv")
                            b_lines.append(f"  {i64} = zext i32 {args[0]} to i64")
                            b_lines.append(f"  {i16} = shl nuw nsw i64 {i64}, 4")
                            b_lines.append(f"  {base} = getelementptr inbounds i8, ptr {sels}, i64 {i16}")
                            b_lines.append(f"  {ep} = getelementptr inbounds i8, ptr {base}, i64 16")
                            b_lines.append(f"  {val} = load i64, ptr {ep}, align 8")
                        sh = tg.next("splsh")
                        b_lines.append(f"  {sh} = lshr i64 {val}, 3")
                        b_lines.append(f"  {dst} = trunc i64 {sh} to i32")
                    elif name == "vm_at_cache_entry":
                        rcvr_v, is_put_s = args[0], args[1]
                        ac_base = emit_load_vm_addr(b_lines, tg, OFF_AC)
                        if address32:
                            r32 = tg.next("acr32")
                            rsh = tg.next("acsh")
                            ix = tg.next("acix")
                            boff = tg.next("acbo")
                            b_lines.append(f"  {r32} = trunc i64 {rcvr_v} to i32")
                            b_lines.append(f"  {rsh} = lshr i32 {r32}, 1")
                            b_lines.append(f"  {ix} = and i32 {rsh}, 252")
                            b_lines.append(f"  {boff} = shl nuw nsw i32 {ix}, 3")
                            a0 = addr_add_i32(b_lines, tg, ac_base, boff)
                            p_res = addr_to_ptr(b_lines, tg, a0, 2048 if is_put_s == "1" else 0)
                            b_lines.append(f"  {dst} = getelementptr i8, ptr {p_res}, i64 0")
                        else:
                            rsh = tg.next("acsh")
                            ix = tg.next("acix")
                            boff = tg.next("acbo")
                            b_lines.append(f"  {rsh} = lshr i64 {rcvr_v}, 1")
                            b_lines.append(f"  {ix} = and i64 {rsh}, 252")
                            b_lines.append(f"  {boff} = shl nuw nsw i64 {ix}, 3")
                            if is_put_s == "1":
                                p0 = tg.next("acp0")
                                b_lines.append(f"  {p0} = getelementptr inbounds i8, ptr {ac_base}, i64 {boff}")
                                b_lines.append(f"  {dst} = getelementptr inbounds i8, ptr {p0}, i64 2048")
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
                        smask = emit_load_vm(b_lines, tg, "i64", OFF_SPACE_MASK)
                        omask = emit_load_vm(b_lines, tg, "i64", OFF_OLD_MASK)
                        nmask = emit_load_vm(b_lines, tg, "i64", OFF_NEW_MASK)
                        nstart = emit_load_vm(b_lines, tg, "i64", OFF_NEW_START)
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
                        need32 = tg.next("wbn32")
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
                        if address32:
                            b_lines.append(f"  {need32} = zext i1 {a3} to i32")
                        else:
                            perm_s = emit_load_vm(b_lines, tg, "i64", OFF_PERM_START)
                            is_perm = tg.next("wbperm")
                            need = tg.next("wbneed")
                            b_lines.append(f"  {is_perm} = icmp uge i64 {rcvr_v}, {perm_s}")
                            b_lines.append(f"  {need} = or i1 {is_perm}, {a3}")
                            b_lines.append(f"  {need32} = zext i1 {need} to i32")
                        b_lines.append(f"  br label %{l_done}")
                        b_lines.append(f"{l_done}:")
                        b_lines.append(f"  {dst} = phi i32 [ 0, %{prev_lbl} ], [ {need32}, %{l_chk} ]")
                        cur_exit_lbl = l_done
                    elif name == "vm_point_header":
                        emit_load_vm(b_lines, tg, "i64", OFF_POINT_HDR, dst=dst)
                    elif name == "vm_alloc_eden_try":
                        bytes_v, head_v = args[0], args[1]
                        fsp = emit_load_vm(b_lines, tg, "ptr", OFF_FREE_START_P)
                        stp = emit_load_vm(b_lines, tg, "ptr", OFF_SCAV_THR_P)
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
                        ep = emit_mem_ptr(args[0], args[1])
                        b_lines.append(f"  {dst} = load i64, ptr {ep}, align 8")
                    elif name == "vm_mem_ldw":
                        ep = emit_mem_ptr(args[0], args[1])
                        b_lines.append(f"  {dst} = load i32, ptr {ep}, align 4")
                    elif name == "vm_mem_ldbu":
                        ep = emit_mem_ptr(args[0], args[1])
                        bv = tg.next("bv")
                        b_lines.append(f"  {bv} = load i8, ptr {ep}, align 1")
                        b_lines.append(f"  {dst} = zext i8 {bv} to i32")
                    elif name == "vm_try_fuse_push_one_add":
                        if has_tos:
                            nb = addr_ld(b_lines, tg, "i8", "%ip", 1, 1)
                            eq96 = tg.next("feq96")
                            eq97 = tg.next("feq97")
                            hit = tg.next("fhit")
                            nb32 = tg.next("fnb32")
                            b_lines.append(f"  {eq96} = icmp eq i8 {nb}, 96")
                            b_lines.append(f"  {eq97} = icmp eq i8 {nb}, 97")
                            b_lines.append(f"  {hit} = or i1 {eq96}, {eq97}")
                            b_lines.append(f"  {nb32} = zext i8 {nb} to i32")
                            b_lines.append(f"  {dst} = select i1 {hit}, i32 {nb32}, i32 0")
                        else:
                            b_lines.append(f"  {dst} = add i32 0, 0")
                    elif name == "vm_peek_next_op":
                        nb = addr_ld(b_lines, tg, "i8", "%ip", 1, 1)
                        b_lines.append(f"  {dst} = zext i8 {nb} to i32")
                    elif name == "vm_has_tos":
                        b_lines.append(f"  {dst} = add i32 {1 if has_tos else 0}, 0")

                    # ----- Terminating intrinsics -----
                    elif name == "vm_dispatch_next":
                        blen_v = args[0]
                        if blen_v.isdigit():
                            ip_next = addr_add_const(b_lines, tg, "%ip", int(blen_v))
                        else:
                            ip_next = addr_add_i32(b_lines, tg, "%ip", blen_v, signed=False)
                        emit_fetch_dispatch(
                            b_lines, tg, cur_exit_lbl, ip_next, cur_sp, "%fpb", cur_tos, "%method", 1 if has_tos else 0
                        )
                        terminated = True
                    elif name == "vm_branch_rel":
                        if address32:
                            step32 = tg.next("step32")
                            b_lines.append(f"  {step32} = add i32 {args[0]}, {args[1]}")
                            ip_next = addr_add_i32(b_lines, tg, "%ip", step32, signed=True)
                        else:
                            d64 = tg.next("d64")
                            step = tg.next("step")
                            b_lines.append(f"  {d64} = sext i32 {args[0]} to i64")
                            b_lines.append(f"  {step} = add i64 {d64}, {args[1]}")
                            ip_next = addr_add_i64(b_lines, tg, "%ip", step)
                        emit_fetch_dispatch(
                            b_lines, tg, cur_exit_lbl, ip_next, cur_sp, "%fpb", cur_tos, "%method", 1 if has_tos else 0
                        )
                        terminated = True
                    elif name == "vm_branch_back_rel":
                        if address32:
                            step32 = tg.next("step32")
                            b_lines.append(f"  {step32} = add i32 {args[0]}, {args[1]}")
                            ip_next = addr_add_i32(b_lines, tg, "%ip", step32, signed=True)
                        else:
                            d64 = tg.next("d64")
                            step = tg.next("step")
                            b_lines.append(f"  {d64} = sext i32 {args[0]} to i64")
                            b_lines.append(f"  {step} = add i64 {d64}, {args[1]}")
                            ip_next = addr_add_i64(b_lines, tg, "%ip", step)
                        hb_c = tg.next("hbc")
                        hb_d = tg.next("hbd")
                        hb_due = tg.next("hbdue")
                        hit_ev = tg.next("hev")
                        l_ev = tg.label("ev")
                        l_go = tg.label("go")
                        b_lines.append(f"  {hb_c} = load i32, ptr @ioHeartbeatPollCountdown, align 4")
                        b_lines.append(f"  {hb_d} = sub i32 {hb_c}, 1")
                        b_lines.append(f"  store i32 {hb_d}, ptr @ioHeartbeatPollCountdown, align 4")
                        b_lines.append(f"  {hb_due} = icmp slt i32 {hb_d}, 0")
                        lim = addr_ld_addr(b_lines, tg, "%vm_limp", 0)
                        ovf = addr_ult(b_lines, tg, cur_sp, lim)
                        b_lines.append(f"  {hit_ev} = or i1 {hb_due}, {ovf}")
                        b_lines.append(f"  br i1 {hit_ev}, label %{l_ev}, label %{l_go}, !prof !1")
                        b_lines.append(f"{l_ev}:")
                        if has_tos:
                            sp_fl = addr_add_const(b_lines, tg, cur_sp, -8)
                            addr_st(b_lines, tg, "i64", cur_tos, sp_fl, 0, 8)
                            m_cold_events.branch_from(
                                b_lines, l_ev, ev_ip=ip_next, ev_sp=sp_fl, ev_fpb="%fpb", ev_m="%method"
                            )
                        else:
                            m_cold_events.branch_from(
                                b_lines, l_ev, ev_ip=ip_next, ev_sp=cur_sp, ev_fpb="%fpb", ev_m="%method"
                            )
                        b_lines.append(f"{l_go}:")
                        emit_fetch_dispatch(
                            b_lines, tg, l_go, ip_next, cur_sp, "%fpb", cur_tos, "%method", 1 if has_tos else 0
                        )
                        cur_exit_lbl = l_go
                        terminated = True
                    elif name in ("vm_branch_if_true", "vm_branch_if_false"):
                        cond, delta, blen = args[0], args[1], args[2]
                        want_v = "%vm_true" if name == "vm_branch_if_true" else "%vm_false"
                        other_v = "%vm_false" if name == "vm_branch_if_true" else "%vm_true"
                        eq_want = tg.next("eqw")
                        l_take = tg.label("take")
                        l_chk2 = tg.label("chk2")
                        l_fall = tg.label("fall")
                        l_mbb = tg.label("mbb")
                        b_lines.append(f"  {eq_want} = icmp eq i64 {cond}, {want_v}")
                        b_lines.append(f"  br i1 {eq_want}, label %{l_take}, label %{l_chk2}")
                        b_lines.append(f"{l_take}:")
                        sp_after = cur_sp if has_tos else addr_add_const(b_lines, tg, cur_sp, 8)
                        if address32:
                            step32 = tg.next("step32")
                            b_lines.append(f"  {step32} = add i32 {delta}, {blen}")
                            ip_t = addr_add_i32(b_lines, tg, "%ip", step32, signed=True)
                        else:
                            d64 = tg.next("d64")
                            step = tg.next("step")
                            b_lines.append(f"  {d64} = sext i32 {delta} to i64")
                            b_lines.append(f"  {step} = add i64 {d64}, {blen}")
                            ip_t = addr_add_i64(b_lines, tg, "%ip", step)
                        emit_fetch_dispatch(b_lines, tg, l_take, ip_t, sp_after, "%fpb", cur_tos, "%method", 0)
                        b_lines.append(f"{l_chk2}:")
                        eq_other = tg.next("eqo")
                        b_lines.append(f"  {eq_other} = icmp eq i64 {cond}, {other_v}")
                        b_lines.append(f"  br i1 {eq_other}, label %{l_fall}, label %{l_mbb}, !prof !0")
                        b_lines.append(f"{l_fall}:")
                        sp_after2 = cur_sp if has_tos else addr_add_const(b_lines, tg, cur_sp, 8)
                        ip_f = addr_add_const(b_lines, tg, "%ip", int(blen))
                        emit_fetch_dispatch(b_lines, tg, l_fall, ip_f, sp_after2, "%fpb", cur_tos, "%method", 0)
                        b_lines.append(f"{l_mbb}:")
                        if has_tos:
                            m_cold_gen_s1.branch_from(
                                b_lines, l_mbb, gs1_ip="%ip", gs1_sp=cur_sp, gs1_fpb="%fpb", gs1_m="%method", gs1_tos=cur_tos
                            )
                        else:
                            m_cold_gen_s0.branch_from(
                                b_lines, l_mbb, gs0_ip="%ip", gs0_sp=cur_sp, gs0_fpb="%fpb", gs0_m="%method"
                            )
                        cur_exit_lbl = l_mbb
                        terminated = True
                    elif name == "vm_cmp_branch_or_push":
                        cond32 = args[0]
                        blen_i = int(args[1])
                        cmp_ip = addr_add_const(b_lines, tg, "%ip", blen_i - 1) if blen_i != 1 else "%ip"
                        is_t = tg.next("cmpt")
                        l_t = tg.label("ct")
                        l_f = tg.label("cf")
                        b_lines.append(f"  {is_t} = icmp ne i32 {cond32}, 0")
                        b_lines.append(f"  br i1 {is_t}, label %{l_t}, label %{l_f}")
                        b_lines.append(f"{l_t}:")
                        m_cmp_true.branch_from(
                            b_lines, l_t, ct_ip=cmp_ip, ct_sp=cur_sp, ct_fpb="%fpb", ct_m="%method", ct_tos=cur_tos
                        )
                        b_lines.append(f"{l_f}:")
                        m_cmp_false.branch_from(
                            b_lines, l_f, cf_ip=cmp_ip, cf_sp=cur_sp, cf_fpb="%fpb", cf_m="%method", cf_tos=cur_tos
                        )
                        cur_exit_lbl = l_f
                        terminated = True
                    elif name == "vm_send_selector":
                        sel_v, nargs_s, blen_s = args[0], args[1], args[2]
                        emit_flush()
                        caller_ip = addr_add_const(b_lines, tg, "%ip", int(blen_s) - 1)
                        m_send.branch_from(
                            b_lines, cur_exit_lbl,
                            sd_ip=caller_ip, sd_sp=cur_sp, sd_fpb="%fpb", sd_m="%method",
                            sd_sel=sel_v, sd_nargs=nargs_s,
                        )
                        terminated = True
                    elif name == "vm_send_super":
                        sel_v, sup_tag, nargs_s, blen_s = args[0], args[1], args[2], args[3]
                        emit_flush()
                        caller_ip = addr_add_const(b_lines, tg, "%ip", int(blen_s) - 1)
                        if address32:
                            na8 = tg.next("sna8")
                            b_lines.append(f"  {na8} = shl i32 {nargs_s}, 3")
                            rp = addr_add_i32(b_lines, tg, cur_sp, na8)
                            rcvr = addr_ld(b_lines, tg, "i64", rp, 0, 8)
                        else:
                            na64 = tg.next("sna64")
                            rp = tg.next("srp")
                            rcvr = tg.next("srcvr")
                            b_lines.append(f"  {na64} = zext i32 {nargs_s} to i64")
                            b_lines.append(f"  {rp} = getelementptr inbounds i64, ptr {cur_sp}, i64 {na64}")
                            b_lines.append(f"  {rcvr} = load i64, ptr {rp}, align 8")
                        m_send_tag.branch_from(
                            b_lines, cur_exit_lbl,
                            st_ip=caller_ip, st_sp=cur_sp, st_fpb="%fpb", st_m="%method",
                            st_sel=sel_v, st_nargs=nargs_s, st_rcvr=rcvr, st_tag=sup_tag,
                        )
                        terminated = True
                    elif name == "vm_send_closure_value":
                        nargs_i = int(args[0])
                        emit_flush()
                        rcvr = addr_ld(b_lines, tg, "i64", cur_sp, nargs_i * 8, 8)
                        rtag = tg.next("cltag")
                        is_ptr = tg.next("clisptr")
                        l_chk = tg.label("clchk")
                        l_go = tg.label("clgo")
                        l_sd = tg.label("clsd")
                        b_lines.append(f"  {rtag} = and i64 {rcvr}, 7")
                        b_lines.append(f"  {is_ptr} = icmp eq i64 {rtag}, 0")
                        b_lines.append(f"  br i1 {is_ptr}, label %{l_chk}, label %{l_sd}, !prof !0")
                        b_lines.append(f"{l_chk}:")
                        ra = oop_to_addr(b_lines, tg, rcvr)
                        rh = addr_ld(b_lines, tg, "i32", ra, 0, 4)
                        rci = tg.next("clrci")
                        is_fcl0 = tg.next("clisfcl0")
                        p_ccl = tg.next("clpccl")
                        ccl = tg.next("clccl")
                        is_ccl = tg.next("clisccl")
                        is_fcl = tg.next("clisfcl")
                        b_lines.append(f"  {rci} = and i32 {rh}, 4194303")
                        b_lines.append(f"  {is_fcl0} = icmp eq i32 {rci}, 38")
                        b_lines.append(f"  {p_ccl} = getelementptr inbounds i8, ptr %vm, i64 {OFF_CLEAN_CL_CI}")
                        b_lines.append(f"  {ccl} = load i32, ptr {p_ccl}, align 4")
                        b_lines.append(f"  {is_ccl} = icmp eq i32 {rci}, {ccl}")
                        b_lines.append(f"  {is_fcl} = or i1 {is_fcl0}, {is_ccl}")
                        b_lines.append(f"  br i1 {is_fcl}, label %{l_go}, label %{l_sd}, !prof !0")
                        b_lines.append(f"{l_go}:")
                        m_closure.branch_from(
                            b_lines, l_go,
                            cl_ip="%ip", cl_sp=cur_sp, cl_fpb="%fpb", cl_m="%method",
                            cl_nargs=str(nargs_i), cl_rcvr=rcvr, cl_mc=NULL_ADDR,
                        )
                        b_lines.append(f"{l_sd}:")
                        sels = emit_load_vm_addr(b_lines, tg, OFF_SPL_SELS)
                        selv = addr_ld(b_lines, tg, "i64", sels, 424 if nargs_i == 1 else 408, 8)
                        m_send.branch_from(
                            b_lines, l_sd,
                            sd_ip="%ip", sd_sp=cur_sp, sd_fpb="%fpb", sd_m="%method",
                            sd_sel=selv, sd_nargs=str(nargs_i),
                        )
                        cur_exit_lbl = l_sd
                        terminated = True
                    elif name == "vm_return_method":
                        m_ret_method.branch_from(
                            b_lines, cur_exit_lbl,
                            rm_ip="%ip", rm_sp=cur_sp, rm_fpb="%fpb", rm_m="%method",
                            rm_val=args[0], rm_htos="true" if has_tos else "false", rm_tos=cur_tos,
                        )
                        terminated = True
                    elif name == "vm_return_block":
                        m_ret_block.branch_from(
                            b_lines, cur_exit_lbl,
                            rb_ip="%ip", rb_sp=cur_sp, rb_fpb="%fpb", rb_m="%method",
                            rb_val=args[0], rb_htos="true" if has_tos else "false", rb_tos=cur_tos,
                        )
                        terminated = True
                    elif name == "vm_cold_generic":
                        if has_tos:
                            m_cold_gen_s1.branch_from(
                                b_lines, cur_exit_lbl,
                                gs1_ip="%ip", gs1_sp=cur_sp, gs1_fpb="%fpb", gs1_m="%method", gs1_tos=cur_tos,
                            )
                        else:
                            m_cold_gen_s0.branch_from(
                                b_lines, cur_exit_lbl,
                                gs0_ip="%ip", gs0_sp=cur_sp, gs0_fpb="%fpb", gs0_m="%method",
                            )
                        terminated = True
                    elif name == "vm_cold_arith_mixed":
                        if has_tos:
                            m_cold_arith_s1.branch_from(
                                b_lines, cur_exit_lbl,
                                as1_ip="%ip", as1_sp=cur_sp, as1_fpb="%fpb", as1_m="%method", as1_tos=cur_tos,
                            )
                        else:
                            m_cold_arith_s0.branch_from(
                                b_lines, cur_exit_lbl,
                                as0_ip="%ip", as0_sp=cur_sp, as0_fpb="%fpb", as0_m="%method",
                            )
                        terminated = True
                    elif name == "vm_cold_float_box":
                        assert not has_tos, f"{tag}: vm_cold_float_box expects stack dropped"
                        m_cold_fbox.branch_from(
                            b_lines, cur_exit_lbl,
                            fb_ip="%ip", fb_sp=cur_sp, fb_fpb="%fpb", fb_m="%method", fb_val=args[0],
                        )
                        terminated = True
                    elif name == "vm_cold_marry_this_context":
                        emit_flush()
                        m_cold_marry_tc.branch_from(
                            b_lines, cur_exit_lbl,
                            mt_ip="%ip", mt_sp=cur_sp, mt_fpb="%fpb", mt_m="%method",
                        )
                        terminated = True
                    elif name == "vm_cold_marry_for_closure":
                        emit_flush()
                        m_cold_marry_cl.branch_from(
                            b_lines, cur_exit_lbl,
                            mc_ip="%ip", mc_sp=cur_sp, mc_fpb="%fpb", mc_m="%method", mc_nc=args[0],
                        )
                        terminated = True
                    elif name == "vm_cold_context_ivar":
                        emit_flush()
                        m_cold_ctx_ivar.branch_from(
                            b_lines, cur_exit_lbl,
                            ci_ip="%ip", ci_sp=cur_sp, ci_fpb="%fpb", ci_m="%method", ci_idx=args[0],
                        )
                        terminated = True
                    else:
                        raise ValueError(f"Unhandled returning intrinsic in {tag}: {name}")

                elif m_void:
                    name, arg_str = m_void.groups()
                    args = parse_args(arg_str)
                    if name == "vm_stack_push":
                        emit_push(args[0])
                    elif name == "vm_stack_replace_top":
                        if has_tos:
                            cur_tos = args[0]
                        else:
                            cur_sp = addr_add_const(b_lines, tg, cur_sp, 8)
                            cur_tos = args[0]
                            has_tos = True
                    elif name == "vm_stack_drop":
                        emit_drop(int(args[0]))
                    elif name == "vm_stack_drop_dyn":
                        assert not has_tos, f"{tag}: vm_stack_drop_dyn requires flushed stack"
                        if address32:
                            c8 = tg.next("drp8")
                            b_lines.append(f"  {c8} = shl i32 {args[0]}, 3")
                            cur_sp = addr_add_i32(b_lines, tg, cur_sp, c8)
                        else:
                            cnt64 = tg.next("drpc")
                            sp_new = tg.next("sp")
                            b_lines.append(f"  {cnt64} = zext i32 {args[0]} to i64")
                            b_lines.append(f"  {sp_new} = getelementptr inbounds i64, ptr {cur_sp}, i64 {cnt64}")
                            cur_sp = sp_new
                    elif name == "vm_stack_flush":
                        emit_flush()
                    elif name == "vm_set_temp":
                        if not args[0].isdigit() and isinstance(slot_spec, int):
                            tbase, toff = emit_temp_base_off(args[0], slot_spec)
                        else:
                            tbase, toff = emit_temp_base_off(args[0], int(args[0]) if args[0].isdigit() else None)
                        addr_st(b_lines, tg, "i64", args[1], tbase, toff, 8)
                    elif name == "vm_set_temp_dyn":
                        tbase, toff = emit_temp_base_off(args[0], None)
                        addr_st(b_lines, tg, "i64", args[1], tbase, toff, 8)
                    elif name == "vm_mem_stq":
                        ep = emit_mem_ptr(args[0], args[1])
                        b_lines.append(f"  store i64 {args[2]}, ptr {ep}, align 8")
                    elif name == "vm_mem_stb":
                        ep = emit_mem_ptr(args[0], args[1])
                        b8 = tg.next("b8")
                        b_lines.append(f"  {b8} = trunc i32 {args[2]} to i8")
                        b_lines.append(f"  store i8 {b8}, ptr {ep}, align 1")
                    else:
                        raise ValueError(f"Unhandled void intrinsic in {tag}: {name}")
                else:
                    b_lines.append(ln)

            block_exit_state[lbl] = (cur_sp, cur_tos, has_tos, cur_exit_lbl)
            emitted_blocks.append((lbl, b_lines))

        label_remap: Dict[str, str] = {
            f"{prefix}{lbl}": block_exit_state[lbl][3] for lbl in block_exit_state
        }
        phi_pair_re = re.compile(r"\[\s*([^,\]]+),\s*%([a-zA-Z0-9_.]+)\s*\]")

        out_lines: List[str] = []
        for lbl, b_lines in emitted_blocks:
            live_preds = [p for p in preds_map[lbl] if p in reachable]
            for line in b_lines:
                if line.strip() == f"__SP_PHI__{lbl}__":
                    pairs = ", ".join(
                        f"[ {block_exit_state[p][0]}, %{block_exit_state[p][3]} ]"
                        for p in live_preds
                    )
                    out_lines.append(f"  {block_sp_phi[lbl]} = phi {ATY} {pairs}")
                elif line.strip() == f"__TOS_PHI__{lbl}__":
                    pairs = ", ".join(
                        f"[ {block_exit_state[p][1]}, %{block_exit_state[p][3]} ]"
                        for p in live_preds
                    )
                    out_lines.append(f"  {block_tos_phi[lbl]} = phi i64 {pairs}")
                elif " = phi " in line and not ("wbchk" in line or "allocok" in line):
                    def repl_phi(m):
                        val, plbl = m.group(1), m.group(2)
                        return f"[ {val}, %{label_remap.get(plbl, plbl)} ]"
                    out_lines.append(phi_pair_re.sub(repl_phi, line))
                else:
                    out_lines.append(line)

        return f"{prefix}{entry_lbl}", out_lines

    # -----------------------------------------------------------------
    # Lower all bytecode handlers (State 0 and State 1)
    # -----------------------------------------------------------------
    grouped_ops: Set[int] = set()
    for _fam, _cfn, ops, _spec in GROUPED_FAMILIES:
        grouped_ops.update(ops)

    switch_cases: List[Tuple[int, str]] = []
    handler_blocks: List[str] = []

    for in_tos in (0, 1):
        bias = 256 if in_tos == 1 else 0
        for fam, cfn_name, ops, spec in GROUPED_FAMILIES:
            assert cfn_name in funcs, f"Missing canonical function {cfn_name}"
            entry_lbl, lines = lower_case_handler(fam, funcs[cfn_name], in_tos, spec)
            handler_blocks.extend(lines)
            for op in ops:
                switch_cases.append((op + bias, entry_lbl))
        for op in sorted(OPCODE_TABLE.keys()):
            if op in grouped_ops:
                continue
            cfn_name, slot = OPCODE_TABLE[op]
            assert cfn_name in funcs, f"Missing canonical function {cfn_name}"
            entry_lbl, lines = lower_case_handler(f"op{op}", funcs[cfn_name], in_tos, slot)
            handler_blocks.extend(lines)
            switch_cases.append((op + bias, entry_lbl))

    switch_cases.sort(key=lambda x: x[0])

    # -----------------------------------------------------------------
    # Shared Hot Helpers (compare-branch, return, send, closure)
    # -----------------------------------------------------------------
    shared_blocks: List[str] = []

    # 1. Compare-and-branch fusion (hot_cmp_true / hot_cmp_false)
    if m_cmp_true.emit_header(shared_blocks):
        ct_nb = addr_ld(shared_blocks, tg_top, "i8", "%ct_ip", 1, 1)
        shared_blocks.extend([
            f"  %ct_nbm = and i8 {ct_nb}, -8",
            "  %ct_sjf = icmp eq i8 %ct_nbm, -64",
            "  br i1 %ct_sjf, label %ct_skip2, label %ct_chk_jf8, !prof !0",
            "ct_skip2:",
        ])
        ct_ip2 = addr_add_const(shared_blocks, tg_top, "%ct_ip", 2)
        emit_fetch_dispatch(shared_blocks, tg_top, "ct_skip2", ct_ip2, "%ct_sp", "%ct_fpb", "%ct_tos", "%ct_m", 0)
        shared_blocks.extend([
            "ct_chk_jf8:",
            f"  %ct_jf8 = icmp eq i8 {ct_nb}, -17",
            "  br i1 %ct_jf8, label %ct_skip3, label %ct_chk_sjt",
            "ct_skip3:",
        ])
        ct_ip3 = addr_add_const(shared_blocks, tg_top, "%ct_ip", 3)
        emit_fetch_dispatch(shared_blocks, tg_top, "ct_skip3", ct_ip3, "%ct_sp", "%ct_fpb", "%ct_tos", "%ct_m", 0)
        shared_blocks.extend([
            "ct_chk_sjt:",
            "  %ct_sjt = icmp eq i8 %ct_nbm, -72",
            "  br i1 %ct_sjt, label %ct_take_sjt, label %ct_chk_jt8",
            "ct_take_sjt:",
            f"  %ct_k8 = and i8 {ct_nb}, 7",
            "  %ct_k32 = zext i8 %ct_k8 to i32",
            "  %ct_osjt = add nuw nsw i32 %ct_k32, 3",
        ])
        ct_ip4 = addr_add_i32(shared_blocks, tg_top, "%ct_ip", "%ct_osjt")
        emit_fetch_dispatch(shared_blocks, tg_top, "ct_take_sjt", ct_ip4, "%ct_sp", "%ct_fpb", "%ct_tos", "%ct_m", 0)
        shared_blocks.extend([
            "ct_chk_jt8:",
            f"  %ct_jt8 = icmp eq i8 {ct_nb}, -18",
            "  br i1 %ct_jt8, label %ct_take_jt8, label %ct_push",
            "ct_take_jt8:",
        ])
        ct_d8 = addr_ld(shared_blocks, tg_top, "i8", "%ct_ip", 2, 1)
        shared_blocks.extend([
            f"  %ct_d32 = zext i8 {ct_d8} to i32",
            "  %ct_ojt8 = add nuw nsw i32 %ct_d32, 3",
        ])
        ct_ip5 = addr_add_i32(shared_blocks, tg_top, "%ct_ip", "%ct_ojt8")
        emit_fetch_dispatch(shared_blocks, tg_top, "ct_take_jt8", ct_ip5, "%ct_sp", "%ct_fpb", "%ct_tos", "%ct_m", 0)
        shared_blocks.append("ct_push:")
        ct_p1 = addr_add_const(shared_blocks, tg_top, "%ct_ip", 1)
        shared_blocks.extend([
            f"  %ct_bc32 = zext i8 {ct_nb} to i32",
            "  %ct_bcs1 = add nuw nsw i32 %ct_bc32, 256",
            '  %ct_bck = call i32 asm "", "=r,0"(i32 %ct_bcs1)',
        ])
        m_dispatch.branch_from(
            shared_blocks, "ct_push", ip=ct_p1, sp="%ct_sp", fpb="%ct_fpb", tos="%vm_true", method="%ct_m", bc="%ct_bck"
        )

    if m_cmp_false.emit_header(shared_blocks):
        cf_nb = addr_ld(shared_blocks, tg_top, "i8", "%cf_ip", 1, 1)
        shared_blocks.extend([
            f"  %cf_nbm = and i8 {cf_nb}, -8",
            "  %cf_sjf = icmp eq i8 %cf_nbm, -64",
            "  br i1 %cf_sjf, label %cf_take_sjf, label %cf_chk_jf8, !prof !0",
            "cf_take_sjf:",
            f"  %cf_k8 = and i8 {cf_nb}, 7",
            "  %cf_k32 = zext i8 %cf_k8 to i32",
            "  %cf_osjf = add nuw nsw i32 %cf_k32, 3",
        ])
        cf_ip2 = addr_add_i32(shared_blocks, tg_top, "%cf_ip", "%cf_osjf")
        emit_fetch_dispatch(shared_blocks, tg_top, "cf_take_sjf", cf_ip2, "%cf_sp", "%cf_fpb", "%cf_tos", "%cf_m", 0)
        shared_blocks.extend([
            "cf_chk_jf8:",
            f"  %cf_jf8 = icmp eq i8 {cf_nb}, -17",
            "  br i1 %cf_jf8, label %cf_take_jf8, label %cf_chk_sjt",
            "cf_take_jf8:",
        ])
        cf_d8 = addr_ld(shared_blocks, tg_top, "i8", "%cf_ip", 2, 1)
        shared_blocks.extend([
            f"  %cf_d32 = zext i8 {cf_d8} to i32",
            "  %cf_ojf8 = add nuw nsw i32 %cf_d32, 3",
        ])
        cf_ip3 = addr_add_i32(shared_blocks, tg_top, "%cf_ip", "%cf_ojf8")
        emit_fetch_dispatch(shared_blocks, tg_top, "cf_take_jf8", cf_ip3, "%cf_sp", "%cf_fpb", "%cf_tos", "%cf_m", 0)
        shared_blocks.extend([
            "cf_chk_sjt:",
            "  %cf_sjt = icmp eq i8 %cf_nbm, -72",
            "  br i1 %cf_sjt, label %cf_skip2, label %cf_chk_jt8",
            "cf_skip2:",
        ])
        cf_ip4 = addr_add_const(shared_blocks, tg_top, "%cf_ip", 2)
        emit_fetch_dispatch(shared_blocks, tg_top, "cf_skip2", cf_ip4, "%cf_sp", "%cf_fpb", "%cf_tos", "%cf_m", 0)
        shared_blocks.extend([
            "cf_chk_jt8:",
            f"  %cf_jt8 = icmp eq i8 {cf_nb}, -18",
            "  br i1 %cf_jt8, label %cf_skip3, label %cf_push",
            "cf_skip3:",
        ])
        cf_ip5 = addr_add_const(shared_blocks, tg_top, "%cf_ip", 3)
        emit_fetch_dispatch(shared_blocks, tg_top, "cf_skip3", cf_ip5, "%cf_sp", "%cf_fpb", "%cf_tos", "%cf_m", 0)
        shared_blocks.append("cf_push:")
        cf_p1 = addr_add_const(shared_blocks, tg_top, "%cf_ip", 1)
        shared_blocks.extend([
            f"  %cf_bc32 = zext i8 {cf_nb} to i32",
            "  %cf_bcs1 = add nuw nsw i32 %cf_bc32, 256",
            '  %cf_bck = call i32 asm "", "=r,0"(i32 %cf_bcs1)',
        ])
        m_dispatch.branch_from(
            shared_blocks, "cf_push", ip=cf_p1, sp="%cf_sp", fpb="%cf_fpb", tos="%vm_false", method="%cf_m", bc="%cf_bck"
        )

    # 2. Fast StackPage returns (hot_ret_method & hot_ret_block)
    if m_ret_method.emit_header(shared_blocks):
        rm_fl = addr_ld(shared_blocks, tg_top, "i32", "%rm_fpb", FP_BIAS - 24, 4)
        rm_cfp = addr_ld_addr(shared_blocks, tg_top, "%rm_fpb", FP_BIAS)
        shared_blocks.extend([
            f"  %rm_isblk = icmp uge i32 {rm_fl}, 16777216",
            "  br i1 %rm_isblk, label %rm_slow_blk, label %rm_chk_base, !prof !1",
            "rm_slow_blk:",
            "  br i1 %rm_htos, label %rm_sb_fl, label %rm_sb_go",
            "rm_sb_fl:",
        ])
        rm_sp_fl1 = addr_add_const(shared_blocks, tg_top, "%rm_sp", -8)
        addr_st(shared_blocks, tg_top, "i64", "%rm_tos", rm_sp_fl1, 0, 8)
        shared_blocks.extend([
            "  br label %rm_sb_go",
            "rm_sb_go:",
            f"  %rm_sp_sb = phi {ATY} [ %rm_sp, %rm_slow_blk ], [ {rm_sp_fl1}, %rm_sb_fl ]",
        ])
        m_cold_return.branch_from(
            shared_blocks, "rm_sb_go",
            cr_ip="%rm_ip", cr_sp="%rm_sp_sb", cr_fpb="%rm_fpb", cr_m="%rm_m", cr_val="%rm_val", cr_is_caller="0",
        )
        shared_blocks.append("rm_chk_base:")
        rm_isbase = addr_is_null(shared_blocks, tg_top, rm_cfp)
        shared_blocks.extend([
            f"  br i1 {rm_isbase}, label %rm_slow_base, label %rm_fast, !prof !1",
            "rm_slow_base:",
            "  br i1 %rm_htos, label %rm_sba_fl, label %rm_sba_go",
            "rm_sba_fl:",
        ])
        rm_sp_fl2 = addr_add_const(shared_blocks, tg_top, "%rm_sp", -8)
        addr_st(shared_blocks, tg_top, "i64", "%rm_tos", rm_sp_fl2, 0, 8)
        shared_blocks.extend([
            "  br label %rm_sba_go",
            "rm_sba_go:",
            f"  %rm_sp_sba = phi {ATY} [ %rm_sp, %rm_slow_base ], [ {rm_sp_fl2}, %rm_sba_fl ]",
        ])
        m_cold_return.branch_from(
            shared_blocks, "rm_sba_go",
            cr_ip="%rm_ip", cr_sp="%rm_sp_sba", cr_fpb="%rm_fpb", cr_m="%rm_m", cr_val="%rm_val", cr_is_caller="1",
        )
        shared_blocks.extend([
            "rm_fast:",
            f"  %rm_sh = lshr i32 {rm_fl}, 8",
            "  %rm_na = and i32 %rm_sh, 255",
            "  %rm_na8 = shl nuw nsw i32 %rm_na, 3",
            f"  %rm_spoff = add nuw nsw i32 %rm_na8, {FP_BIAS + 24}",
        ])
        rm_nsp = addr_add_i32(shared_blocks, tg_top, "%rm_fpb", "%rm_spoff")
        rm_cip = addr_ld_addr(shared_blocks, tg_top, "%rm_fpb", FP_BIAS + 8)
        rm_nip = addr_add_const(shared_blocks, tg_top, rm_cip, 1)
        rm_nfpb = addr_add_const(shared_blocks, tg_top, rm_cfp, -FP_BIAS)
        rm_nm = addr_ld(shared_blocks, tg_top, "i64", rm_nfpb, FP_BIAS - 8, 8)
        emit_fetch_dispatch(shared_blocks, tg_top, "rm_fast", rm_nip, rm_nsp, rm_nfpb, "%rm_val", rm_nm, 1)

    if m_ret_block.emit_header(shared_blocks):
        rb_fl = addr_ld(shared_blocks, tg_top, "i32", "%rb_fpb", FP_BIAS - 24, 4)
        rb_cfp = addr_ld_addr(shared_blocks, tg_top, "%rb_fpb", FP_BIAS)
        rb_isbase = addr_is_null(shared_blocks, tg_top, rb_cfp)
        shared_blocks.extend([
            f"  br i1 {rb_isbase}, label %rb_slow_base, label %rb_fast, !prof !1",
            "rb_slow_base:",
            "  br i1 %rb_htos, label %rb_sba_fl, label %rb_sba_go",
            "rb_sba_fl:",
        ])
        rb_sp_fl = addr_add_const(shared_blocks, tg_top, "%rb_sp", -8)
        addr_st(shared_blocks, tg_top, "i64", "%rb_tos", rb_sp_fl, 0, 8)
        shared_blocks.extend([
            "  br label %rb_sba_go",
            "rb_sba_go:",
            f"  %rb_sp_sba = phi {ATY} [ %rb_sp, %rb_slow_base ], [ {rb_sp_fl}, %rb_sba_fl ]",
        ])
        m_cold_return.branch_from(
            shared_blocks, "rb_sba_go",
            cr_ip="%rb_ip", cr_sp="%rb_sp_sba", cr_fpb="%rb_fpb", cr_m="%rb_m", cr_val="%rb_val", cr_is_caller="1",
        )
        shared_blocks.extend([
            "rb_fast:",
            f"  %rb_sh = lshr i32 {rb_fl}, 8",
            "  %rb_na = and i32 %rb_sh, 255",
            "  %rb_na8 = shl nuw nsw i32 %rb_na, 3",
            f"  %rb_spoff = add nuw nsw i32 %rb_na8, {FP_BIAS + 24}",
        ])
        rb_nsp = addr_add_i32(shared_blocks, tg_top, "%rb_fpb", "%rb_spoff")
        rb_cip = addr_ld_addr(shared_blocks, tg_top, "%rb_fpb", FP_BIAS + 8)
        rb_nip = addr_add_const(shared_blocks, tg_top, rb_cip, 1)
        rb_nfpb = addr_add_const(shared_blocks, tg_top, rb_cfp, -FP_BIAS)
        rb_nm = addr_ld(shared_blocks, tg_top, "i64", rb_nfpb, FP_BIAS - 8, 8)
        emit_fetch_dispatch(shared_blocks, tg_top, "rb_fast", rb_nip, rb_nsp, rb_nfpb, "%rb_val", rb_nm, 1)

    # 2b. Mixed arithmetic / comparison fast send dispatch (non-numeric -> hot_send, numeric -> C)
    if m_cold_arith_s1.emit_header(shared_blocks):
        as1_sp1 = addr_add_const(shared_blocks, tg_top, "%as1_sp", -8)
        addr_st(shared_blocks, tg_top, "i64", "%as1_tos", as1_sp1, 0, 8)
        m_cold_arith_s0.branch_from(
            shared_blocks, "cold_arith_s1",
            as0_ip="%as1_ip", as0_sp=as1_sp1, as0_fpb="%as1_fpb", as0_m="%as1_m",
        )

    if m_cold_arith_s0.emit_header(shared_blocks):
        as0_r = addr_ld(shared_blocks, tg_top, "i64", "%as0_sp", 8, 8)
        as0_a = addr_ld(shared_blocks, tg_top, "i64", "%as0_sp", 0, 8)
        shared_blocks.extend([
            f"  %as0_rt = and i64 {as0_r}, 7",
            "  %as0_r_p = icmp eq i64 %as0_rt, 0",
            "  br i1 %as0_r_p, label %as0_r_ptr, label %as0_r_imm",
            "as0_r_ptr:",
        ])
        as0_ra = oop_to_addr(shared_blocks, tg_top, as0_r)
        as0_rh = addr_ld(shared_blocks, tg_top, "i32", as0_ra, 0, 4)
        shared_blocks.extend([
            f"  %as0_rci = and i32 {as0_rh}, 4194303",
            "  %as0_r_nf0 = icmp ne i32 %as0_rci, 0",
            "  %as0_r_nf8 = icmp ne i32 %as0_rci, 8",
            "  %as0_r_nbf = icmp ne i32 %as0_rci, 34",
            "  %as0_r_nf = and i1 %as0_r_nf0, %as0_r_nf8",
            "  %as0_r_send = and i1 %as0_r_nf, %as0_r_nbf",
            "  br i1 %as0_r_send, label %as0_chk_op, label %as0_r_ptr_num, !prof !0",
            "as0_r_ptr_num:",
            "  %as0_r_isbf = icmp eq i32 %as0_rci, 34",
            "  br i1 %as0_r_isbf, label %as0_chk_a, label %as0_do_c, !prof !0",
            "as0_r_imm:",
            "  %as0_r_num0 = icmp eq i64 %as0_rt, 1",
            "  %as0_r_num1 = icmp eq i64 %as0_rt, 4",
            "  %as0_r_num = or i1 %as0_r_num0, %as0_r_num1",
            "  br i1 %as0_r_num, label %as0_chk_a, label %as0_chk_op, !prof !0",
            "as0_chk_a:",
            f"  %as0_at = and i64 {as0_a}, 7",
            "  %as0_a_p = icmp eq i64 %as0_at, 0",
            "  br i1 %as0_a_p, label %as0_a_ptr, label %as0_a_imm",
            "as0_a_ptr:",
        ])
        as0_aa = oop_to_addr(shared_blocks, tg_top, as0_a)
        as0_ah = addr_ld(shared_blocks, tg_top, "i32", as0_aa, 0, 4)
        shared_blocks.extend([
            f"  %as0_aci = and i32 {as0_ah}, 4194303",
            "  %as0_a_nf0 = icmp ne i32 %as0_aci, 0",
            "  %as0_a_nf8 = icmp ne i32 %as0_aci, 8",
            "  %as0_a_nbf = icmp ne i32 %as0_aci, 34",
            "  %as0_a_nf = and i1 %as0_a_nf0, %as0_a_nf8",
            "  %as0_a_send = and i1 %as0_a_nf, %as0_a_nbf",
            "  br i1 %as0_a_send, label %as0_chk_op, label %as0_do_c, !prof !0",
            "as0_a_imm:",
            "  %as0_a_num0 = icmp eq i64 %as0_at, 1",
            "  %as0_a_num1 = icmp eq i64 %as0_at, 4",
            "  %as0_a_num = or i1 %as0_a_num0, %as0_a_num1",
            "  br i1 %as0_a_num, label %as0_do_c, label %as0_chk_op, !prof !0",
            "as0_chk_op:",
        ])
        as0_op8 = addr_ld(shared_blocks, tg_top, "i8", "%as0_ip", 0, 1)
        shared_blocks.extend([
            f"  %as0_op = zext i8 {as0_op8} to i32",
            "  %as0_sidx = sub i32 %as0_op, 96",
            "  %as0_opok = icmp ult i32 %as0_sidx, 16",
            "  br i1 %as0_opok, label %as0_do_send, label %as0_do_c, !prof !0",
            "as0_do_send:",
        ])
        as0_spla = emit_load_vm_addr(shared_blocks, tg_top, OFF_SPL_SELS)
        shared_blocks.extend([
            "  %as0_so0 = shl nuw nsw i32 %as0_sidx, 4",
            "  %as0_so = add nuw nsw i32 %as0_so0, 8",
        ])
        as0_selp = addr_add_i32(shared_blocks, tg_top, as0_spla, "%as0_so")
        as0_sel = addr_ld(shared_blocks, tg_top, "i64", as0_selp, 0, 8)
        m_send.branch_from(
            shared_blocks, "as0_do_send",
            sd_ip="%as0_ip", sd_sp="%as0_sp", sd_fpb="%as0_fpb", sd_m="%as0_m",
            sd_sel=as0_sel, sd_nargs="1",
        )
        shared_blocks.append("as0_do_c:")
        as0_pip = addr_to_ptr(shared_blocks, tg_top, "%as0_ip", 0)
        as0_psp = addr_to_ptr(shared_blocks, tg_top, "%as0_sp", 0)
        as0_pfp = addr_to_ptr(shared_blocks, tg_top, "%as0_fpb", FP_BIAS)
        shared_blocks.extend([
            f"  %as0_is1 = call i32 @llvmir_rt_arith_mixed(ptr %vm, ptr {as0_pip}, ptr {as0_psp}, ptr {as0_pfp}, i64 %as0_m)",
            "  %as0_c = icmp ne i32 %as0_is1, 0",
            "  br i1 %as0_c, label %as0_ret_s1, label %as0_ret_s0",
            "as0_ret_s1:",
        ])
        emit_reload_and_dispatch(shared_blocks, tg_top, "as0_ret_s1", 1)
        shared_blocks.append("as0_ret_s0:")
        emit_reload_and_dispatch(shared_blocks, tg_top, "as0_ret_s0", 0)

    # 3. Hot Send (extract receiver & classTag -> hot_send_tag -> 3-probe methodCache)
    if m_send.emit_header(shared_blocks):
        shared_blocks.append("  %sd_na8 = shl nuw nsw i32 %sd_nargs, 3")
        sd_rp = addr_add_i32(shared_blocks, tg_top, "%sd_sp", "%sd_na8")
        sd_rcvr = addr_ld(shared_blocks, tg_top, "i64", sd_rp, 0, 8)
        shared_blocks.extend([
            f"  %sd_t0 = and i64 {sd_rcvr}, 7",
            "  %sd_t0_32 = trunc i64 %sd_t0 to i32",
            "  %sd_imm = icmp ne i32 %sd_t0_32, 0",
            "  br i1 %sd_imm, label %sd_imm_go, label %sd_ptr_tag",
            "sd_imm_go:",
        ])
        m_send_tag.branch_from(
            shared_blocks, "sd_imm_go",
            st_ip="%sd_ip", st_sp="%sd_sp", st_fpb="%sd_fpb", st_m="%sd_m",
            st_sel="%sd_sel", st_nargs="%sd_nargs", st_rcvr=sd_rcvr, st_tag="%sd_t0_32",
        )
        shared_blocks.append("sd_ptr_tag:")
        sd_ra = oop_to_addr(shared_blocks, tg_top, sd_rcvr)
        sd_rh = addr_ld(shared_blocks, tg_top, "i32", sd_ra, 0, 4)
        shared_blocks.append(f"  %sd_rci = and i32 {sd_rh}, 4194303")
        m_send_tag.branch_from(
            shared_blocks, "sd_ptr_tag",
            st_ip="%sd_ip", st_sp="%sd_sp", st_fpb="%sd_fpb", st_m="%sd_m",
            st_sel="%sd_sel", st_nargs="%sd_nargs", st_rcvr=sd_rcvr, st_tag="%sd_rci",
        )

    if m_send_tag.emit_header(shared_blocks):
        shared_blocks.extend([
            "  %st_sel32 = trunc i64 %st_sel to i32",
            "  %st_tsh = shl i32 %st_tag, 3",
            "  %st_h = xor i32 %st_sel32, %st_tsh",
            "  %st_tag64 = zext i32 %st_tag to i64",
            # Probe 0
            "  %st_m0 = and i32 %st_h, 32760",
            "  %st_o0 = shl nuw nsw i32 %st_m0, 3",
        ])
        st_e0_raw = addr_add_i32(shared_blocks, tg_top, "%vm_mc", "%st_o0")
        st_e0 = addr_keep(shared_blocks, tg_top, st_e0_raw)
        st_s0 = addr_ld(shared_blocks, tg_top, "i64", st_e0, 8, 8)
        st_c0 = addr_ld(shared_blocks, tg_top, "i64", st_e0, 16, 8)
        shared_blocks.extend([
            f"  %st_ms0 = icmp eq i64 {st_s0}, %st_sel",
            f"  %st_mc0 = icmp eq i64 {st_c0}, %st_tag64",
            "  %st_hit0 = and i1 %st_ms0, %st_mc0",
            "  br i1 %st_hit0, label %st_hit, label %st_p1, !prof !0",
            # Probe 1
            "st_p1:",
            "  %st_h1 = lshr i32 %st_h, 1",
            "  %st_m1 = and i32 %st_h1, 32760",
            "  %st_o1 = shl nuw nsw i32 %st_m1, 3",
        ])
        st_e1_raw = addr_add_i32(shared_blocks, tg_top, "%vm_mc", "%st_o1")
        st_e1 = addr_keep(shared_blocks, tg_top, st_e1_raw)
        st_s1 = addr_ld(shared_blocks, tg_top, "i64", st_e1, 8, 8)
        st_c1 = addr_ld(shared_blocks, tg_top, "i64", st_e1, 16, 8)
        shared_blocks.extend([
            f"  %st_ms1 = icmp eq i64 {st_s1}, %st_sel",
            f"  %st_mc1 = icmp eq i64 {st_c1}, %st_tag64",
            "  %st_hit1 = and i1 %st_ms1, %st_mc1",
            "  br i1 %st_hit1, label %st_hit, label %st_p2, !prof !0",
            # Probe 2
            "st_p2:",
            "  %st_h2 = lshr i32 %st_h, 2",
            "  %st_m2 = and i32 %st_h2, 32760",
            "  %st_o2 = shl nuw nsw i32 %st_m2, 3",
        ])
        st_e2_raw = addr_add_i32(shared_blocks, tg_top, "%vm_mc", "%st_o2")
        st_e2 = addr_keep(shared_blocks, tg_top, st_e2_raw)
        st_s2 = addr_ld(shared_blocks, tg_top, "i64", st_e2, 8, 8)
        st_c2 = addr_ld(shared_blocks, tg_top, "i64", st_e2, 16, 8)
        shared_blocks.extend([
            f"  %st_ms2 = icmp eq i64 {st_s2}, %st_sel",
            f"  %st_mc2 = icmp eq i64 {st_c2}, %st_tag64",
            "  %st_hit2 = and i1 %st_ms2, %st_mc2",
            "  br i1 %st_hit2, label %st_hit, label %st_miss, !prof !0",
            "st_miss:",
        ])
        m_cold_send_miss.branch_from(
            shared_blocks, "st_miss",
            sm_ip="%st_ip", sm_sp="%st_sp", sm_fpb="%st_fpb", sm_m="%st_m",
            sm_sel="%st_sel", sm_tag="%st_tag", sm_nargs="%st_nargs",
        )
        shared_blocks.extend([
            "st_hit:",
            f"  %st_e = phi {ATY} [ {st_e0}, %hot_send_tag ], [ {st_e1}, %st_p1 ], [ {st_e2}, %st_p2 ]",
        ])
        st_pf = addr_ld(shared_blocks, tg_top, "i64", "%st_e", 32, 8)
        shared_blocks.extend([
            f"  %st_is_norm = icmp eq i64 {st_pf}, 0",
            "  br i1 %st_is_norm, label %st_activate, label %st_prim, !prof !0",
            # Fast Smalltalk method activation
            "st_activate:",
        ])
        st_nn = addr_ld(shared_blocks, tg_top, "i32", "%st_e", 44, 4)
        shared_blocks.extend([
            f"  %st_nn_bad = icmp eq i32 {st_nn}, 255",
            "  br i1 %st_nn_bad, label %st_call_prim_f, label %st_act_go, !prof !1",
            "st_act_go:",
        ])
        st_nm = addr_ld(shared_blocks, tg_top, "i64", "%st_e", 24, 8)
        st_ipo = addr_ld(shared_blocks, tg_top, "i32", "%st_e", 40, 4)
        st_fl = addr_ld(shared_blocks, tg_top, "i32", "%st_e", 48, 4)
        shared_blocks.append(f"  %st_fl64 = zext i32 {st_fl} to i64")
        st_fp = addr_add_const(shared_blocks, tg_top, "%st_fpb", FP_BIAS)
        st_sp1 = addr_add_const(shared_blocks, tg_top, "%st_sp", -48)
        addr_st_addr(shared_blocks, tg_top, "%st_ip", st_sp1, 40)
        addr_st_addr(shared_blocks, tg_top, st_fp, st_sp1, 32)
        addr_st(shared_blocks, tg_top, "i64", st_nm, st_sp1, 24, 8)
        addr_st(shared_blocks, tg_top, "i64", "%vm_nil", st_sp1, 16, 8)
        addr_st(shared_blocks, tg_top, "i64", "%st_fl64", st_sp1, 8, 8)
        addr_st(shared_blocks, tg_top, "i64", "%st_rcvr", st_sp1, 0, 8)
        st_nfpb = addr_add_const(shared_blocks, tg_top, st_sp1, 32 - FP_BIAS)
        shared_blocks.extend([
            f"  %st_has_nn = icmp ne i32 {st_nn}, 0",
            "  br i1 %st_has_nn, label %st_nn_loop, label %st_act_done",
            "st_nn_loop:",
            f"  %st_nni = phi i32 [ {st_nn}, %st_act_go ], [ %st_nni_dec, %st_nn_loop ]",
            f"  %st_nnsp = phi {ATY} [ {st_sp1}, %st_act_go ], [ %st_nnsp1, %st_nn_loop ]",
        ])
        if address32:
            shared_blocks.append("  %st_nnsp1 = add i32 %st_nnsp, -8")
        else:
            shared_blocks.append("  %st_nnsp1 = getelementptr inbounds i64, ptr %st_nnsp, i64 -1")
        addr_st(shared_blocks, tg_top, "i64", "%vm_nil", "%st_nnsp1", 0, 8)
        shared_blocks.extend([
            "  %st_nni_dec = sub i32 %st_nni, 1",
            "  %st_nn_done = icmp eq i32 %st_nni_dec, 0",
            "  br i1 %st_nn_done, label %st_act_done, label %st_nn_loop",
            "st_act_done:",
            f"  %st_sp2 = phi {ATY} [ {st_sp1}, %st_act_go ], [ %st_nnsp1, %st_nn_loop ]",
        ])
        st_nma = oop_to_addr(shared_blocks, tg_top, st_nm)
        st_nip = addr_add_i32(shared_blocks, tg_top, st_nma, st_ipo)
        shared_blocks.extend([
            "  %st_hbc = load i32, ptr @ioHeartbeatPollCountdown, align 4",
            "  %st_hbd = sub i32 %st_hbc, 1",
            "  store i32 %st_hbd, ptr @ioHeartbeatPollCountdown, align 4",
            "  %st_hbdue = icmp slt i32 %st_hbd, 0",
        ])
        st_lim = addr_ld_addr(shared_blocks, tg_top, "%vm_limp", 0)
        st_ovf = addr_ult(shared_blocks, tg_top, "%st_sp2", st_lim)
        shared_blocks.extend([
            f"  %st_chk = or i1 %st_hbdue, {st_ovf}",
            "  br i1 %st_chk, label %st_do_ovf, label %st_act_disp, !prof !1",
            "st_do_ovf:",
        ])
        m_cold_overflow.branch_from(
            shared_blocks, "st_do_ovf",
            ov_ip=st_nip, ov_sp="%st_sp2", ov_fpb=st_nfpb, ov_m=st_nm,
        )
        shared_blocks.append("st_act_disp:")
        if aot:
            st_acnt = addr_ld(shared_blocks, tg_top, "i32", "%st_e", 52, 4)
            shared_blocks.extend([
                f"  %st_has_aot = icmp slt i32 {st_acnt}, 0",
                "  br i1 %st_has_aot, label %st_call_aot, label %st_act_p1, !prof !1",
                "st_call_aot:",
            ])
            st_aot_fn = addr_ld(shared_blocks, tg_top, "ptr", "%st_e", 56, 8)
            st_aot_sp = addr_to_ptr(shared_blocks, tg_top, "%st_sp2", 0)
            st_aot_fp = addr_to_ptr(shared_blocks, tg_top, st_nfpb, FP_BIAS)
            st_aot_mc = addr_to_ptr(shared_blocks, tg_top, "%st_e", 0)
            m_cold_aot_enter.branch_from(
                shared_blocks, "st_call_aot",
                ae_fn=st_aot_fn, ae_sp=st_aot_sp, ae_fp=st_aot_fp,
                ae_m=st_nm, ae_dpc="0", ae_mc=st_aot_mc,
            )
            shared_blocks.append("st_act_p1:")
            emit_fetch_dispatch(shared_blocks, tg_top, "st_act_p1", st_nip, "%st_sp2", st_nfpb, "0", st_nm, 0)
        else:
            emit_fetch_dispatch(shared_blocks, tg_top, "st_act_disp", st_nip, "%st_sp2", st_nfpb, "0", st_nm, 0)

        # Quick primitives (256..519) & inline hot primitives
        shared_blocks.extend([
            "st_prim:",
            f"  %st_is_quick = icmp ule i64 {st_pf}, 519",
            "  br i1 %st_is_quick, label %st_quick, label %st_hot_prim",
            "st_quick:",
            f"  %st_q_ivar = icmp uge i64 {st_pf}, 264",
            "  br i1 %st_q_ivar, label %st_q_ldiv, label %st_q_const, !prof !0",
            "st_q_ldiv:",
            f"  %st_qidx = sub nsw i64 {st_pf}, 264",
            "  %st_qidx32 = trunc i64 %st_qidx to i32",
            "  %st_qoff32 = shl nuw nsw i32 %st_qidx32, 3",
        ])
        st_qra = oop_to_addr(shared_blocks, tg_top, "%st_rcvr")
        st_qp0 = addr_add_i32(shared_blocks, tg_top, st_qra, "%st_qoff32")
        st_qval1 = addr_ld(shared_blocks, tg_top, "i64", st_qp0, 8, 8)
        st_qsp1 = addr_add_const(shared_blocks, tg_top, "%st_sp", 8)
        st_qip1 = addr_add_const(shared_blocks, tg_top, "%st_ip", 1)
        emit_fetch_dispatch(shared_blocks, tg_top, "st_q_ldiv", st_qip1, st_qsp1, "%st_fpb", st_qval1, "%st_m", 1)
        shared_blocks.extend([
            "st_q_const:",
            f"  %st_q256 = icmp eq i64 {st_pf}, 256",
            f"  %st_q257 = icmp eq i64 {st_pf}, 257",
            f"  %st_q258 = icmp eq i64 {st_pf}, 258",
            f"  %st_q259 = icmp eq i64 {st_pf}, 259",
            f"  %st_qsmi0 = sub nsw i64 {st_pf}, 261",
            "  %st_qsmi1 = shl nsw i64 %st_qsmi0, 3",
            "  %st_qsmi = or i64 %st_qsmi1, 1",
            "  %st_qv3 = select i1 %st_q259, i64 %vm_nil, i64 %st_qsmi",
            "  %st_qv2 = select i1 %st_q258, i64 %vm_false, i64 %st_qv3",
            "  %st_qv1 = select i1 %st_q257, i64 %vm_true, i64 %st_qv2",
            "  %st_qval2 = select i1 %st_q256, i64 %st_rcvr, i64 %st_qv1",
        ])
        st_qsp2 = addr_add_const(shared_blocks, tg_top, "%st_sp", 8)
        st_qip2 = addr_add_const(shared_blocks, tg_top, "%st_ip", 1)
        emit_fetch_dispatch(shared_blocks, tg_top, "st_q_const", st_qip2, st_qsp2, "%st_fpb", "%st_qval2", "%st_m", 1)

        # Inline hot primitives (using receiver's REAL classTag)
        shared_blocks.extend([
            "st_hot_prim:",
            "  %hp_rtag0 = and i64 %st_rcvr, 7",
            "  %hp_rtag_imm = icmp ne i64 %hp_rtag0, 0",
            "  br i1 %hp_rtag_imm, label %hp_have_rtag, label %hp_ld_rtag",
            "hp_ld_rtag:",
        ])
        hp_ra = oop_to_addr(shared_blocks, tg_top, "%st_rcvr")
        hp_rh = addr_ld(shared_blocks, tg_top, "i32", hp_ra, 0, 4)
        shared_blocks.extend([
            f"  %hp_rci = and i32 {hp_rh}, 4194303",
            "  %hp_rci64 = zext i32 %hp_rci to i64",
            "  br label %hp_have_rtag",
            "hp_have_rtag:",
            "  %hp_rtag = phi i64 [ %hp_rtag0, %st_hot_prim ], [ %hp_rci64, %hp_ld_rtag ]",
            # 1. primitiveFullClosureValue
            f"  %hp_fclp = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_FCL}",
            "  %hp_fcl = load i64, ptr %hp_fclp, align 8",
            f"  %hp_isfcl0 = icmp eq i64 {st_pf}, %hp_fcl",
            "  %hp_isfcl1a = icmp eq i64 %hp_rtag, 38",
            f"  %hp_cclp = getelementptr inbounds i8, ptr %vm, i64 {OFF_CLEAN_CL_CI}",
            "  %hp_ccl32 = load i32, ptr %hp_cclp, align 4",
            "  %hp_ccl64 = zext i32 %hp_ccl32 to i64",
            "  %hp_isfcl1b = icmp eq i64 %hp_rtag, %hp_ccl64",
            "  %hp_isfcl1 = or i1 %hp_isfcl1a, %hp_isfcl1b",
            "  %hp_isfcl = and i1 %hp_isfcl0, %hp_isfcl1",
            "  br i1 %hp_isfcl, label %hp_do_fcl, label %hp_chk_cls",
            "hp_do_fcl:",
        ])
        m_closure.branch_from(
            shared_blocks, "hp_do_fcl",
            cl_ip="%st_ip", cl_sp="%st_sp", cl_fpb="%st_fpb", cl_m="%st_m",
            cl_nargs="%st_nargs", cl_rcvr="%st_rcvr", cl_mc="%st_e",
        )
        shared_blocks.extend([
            # 2. primitiveClass (0 args)
            "hp_chk_cls:",
            f"  %hp_clsp = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_CLASS}",
            "  %hp_clsfn = load i64, ptr %hp_clsp, align 8",
            f"  %hp_iscls0 = icmp eq i64 {st_pf}, %hp_clsfn",
            "  %hp_isac0 = icmp eq i32 %st_nargs, 0",
            "  %hp_iscls = and i1 %hp_iscls0, %hp_isac0",
            "  br i1 %hp_iscls, label %hp_do_cls, label %hp_chk_ident",
            "hp_do_cls:",
        ])
        hp_hra = emit_load_vm_addr(shared_blocks, tg_top, OFF_HIDDEN_ROOTS)
        shared_blocks.extend([
            "  %hp_rtag32 = trunc i64 %hp_rtag to i32",
            "  %hp_maj = lshr i32 %hp_rtag32, 10",
            "  %hp_maj8 = shl nuw nsw i32 %hp_maj, 3",
        ])
        hp_pgp0 = addr_add_i32(shared_blocks, tg_top, hp_hra, "%hp_maj8")
        hp_pg = addr_ld_addr(shared_blocks, tg_top, hp_pgp0, 8)
        shared_blocks.extend([
            "  %hp_min = and i32 %hp_rtag32, 1023",
            "  %hp_min8 = shl nuw nsw i32 %hp_min, 3",
        ])
        hp_cp0 = addr_add_i32(shared_blocks, tg_top, hp_pg, "%hp_min8")
        hp_clso = addr_ld(shared_blocks, tg_top, "i64", hp_cp0, 8, 8)
        hp_csp = addr_add_const(shared_blocks, tg_top, "%st_sp", 8)
        hp_cip = addr_add_const(shared_blocks, tg_top, "%st_ip", 1)
        emit_fetch_dispatch(shared_blocks, tg_top, "hp_do_cls", hp_cip, hp_csp, "%st_fpb", hp_clso, "%st_m", 1)
        shared_blocks.extend([
            # 3. primitiveIdentical (1 arg)
            "hp_chk_ident:",
            f"  %hp_idp = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_IDENT}",
            "  %hp_idfn = load i64, ptr %hp_idp, align 8",
            f"  %hp_isid0 = icmp eq i64 {st_pf}, %hp_idfn",
            "  %hp_isac1 = icmp eq i32 %st_nargs, 1",
            "  %hp_isid = and i1 %hp_isid0, %hp_isac1",
            "  br i1 %hp_isid, label %hp_do_ident, label %hp_chk_new",
            "hp_do_ident:",
        ])
        hp_a0 = addr_ld(shared_blocks, tg_top, "i64", "%st_sp", 0, 8)
        shared_blocks.extend([
            f"  %hp_at = and i64 {hp_a0}, 7",
            "  %hp_aptr_b = icmp eq i64 %hp_at, 0",
            "  br i1 %hp_aptr_b, label %hp_id_fwd, label %hp_id_ok",
            "hp_id_fwd:",
        ])
        hp_aa = oop_to_addr(shared_blocks, tg_top, hp_a0)
        hp_ah = addr_ld(shared_blocks, tg_top, "i32", hp_aa, 0, 4)
        shared_blocks.extend([
            f"  %hp_af = and i32 {hp_ah}, 4194295",
            "  %hp_afwd = icmp eq i32 %hp_af, 0",
            "  br i1 %hp_afwd, label %st_call_prim_f, label %hp_id_ok, !prof !1",
            "hp_id_ok:",
            f"  %hp_eq = icmp eq i64 {hp_a0}, %st_rcvr",
            "  %hp_bv = select i1 %hp_eq, i64 %vm_true, i64 %vm_false",
        ])
        hp_isp = addr_add_const(shared_blocks, tg_top, "%st_sp", 16)
        hp_iip = addr_add_const(shared_blocks, tg_top, "%st_ip", 1)
        emit_fetch_dispatch(shared_blocks, tg_top, "hp_id_ok", hp_iip, hp_isp, "%st_fpb", "%hp_bv", "%st_m", 1)
        shared_blocks.extend([
            # 4. primitiveNew (0 args, Eden fast bump with classTable check)
            "hp_chk_new:",
            f"  %hp_newp = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_NEW}",
            "  %hp_newfn = load i64, ptr %hp_newp, align 8",
            f"  %hp_isnew0 = icmp eq i64 {st_pf}, %hp_newfn",
            "  %hp_isnew1 = and i1 %hp_isnew0, %hp_isac0",
            "  %hp_r_ptr = icmp eq i64 %hp_rtag0, 0",
            "  %hp_isnew = and i1 %hp_isnew1, %hp_r_ptr",
            "  br i1 %hp_isnew, label %hp_try_new, label %hp_chk_at",
            "hp_try_new:",
        ])
        hp_nra = oop_to_addr(shared_blocks, tg_top, "%st_rcvr")
        hp_nrh = addr_ld(shared_blocks, tg_top, "i32", hp_nra, 0, 4)
        hp_nns = addr_ld(shared_blocks, tg_top, "i8", hp_nra, 7, 1)
        shared_blocks.extend([
            f"  %hp_nrf0 = lshr i32 {hp_nrh}, 24",
            "  %hp_nrf = and i32 %hp_nrf0, 31",
            "  %hp_nr_isptr = icmp ule i32 %hp_nrf, 5",
            f"  %hp_nns_ok0 = icmp ugt i8 {hp_nns}, 2",
            "  %hp_nns_ok = and i1 %hp_nr_isptr, %hp_nns_ok0",
            "  br i1 %hp_nns_ok, label %hp_try_new2, label %st_call_prim_f, !prof !0",
            "hp_try_new2:",
        ])
        hp_spec = addr_ld(shared_blocks, tg_top, "i64", hp_nra, 24, 8)
        hp_ciraw = addr_ld(shared_blocks, tg_top, "i32", hp_nra, 4, 4)
        shared_blocks.extend([
            f"  %hp_spect = and i64 {hp_spec}, 7",
            "  %hp_spec_smi = icmp eq i64 %hp_spect, 1",
            f"  %hp_cinew = and i32 {hp_ciraw}, 4194303",
            "  %hp_cinz = icmp ne i32 %hp_cinew, 0",
            f"  %hp_spfmt0 = lshr i64 {hp_spec}, 19",
            "  %hp_spfmt = and i64 %hp_spfmt0, 31",
            "  %hp_spok = icmp ule i64 %hp_spfmt, 1",
            f"  %hp_nf0 = lshr i64 {hp_spec}, 3",
            "  %hp_nf = and i64 %hp_nf0, 65535",
            "  %hp_nsm = icmp ult i64 %hp_nf, 64",
            "  %hp_nok1 = and i1 %hp_spec_smi, %hp_cinz",
            "  %hp_nok2 = and i1 %hp_spok, %hp_nsm",
            "  %hp_nok = and i1 %hp_nok1, %hp_nok2",
            "  br i1 %hp_nok, label %hp_new_cls, label %st_call_prim_f, !prof !0",
            "hp_new_cls:",
        ])
        hp_nhra = emit_load_vm_addr(shared_blocks, tg_top, OFF_HIDDEN_ROOTS)
        shared_blocks.extend([
            "  %hp_ci64 = zext i32 %hp_cinew to i64",
            "  %hp_nmaj = lshr i32 %hp_cinew, 10",
            "  %hp_nmaj8 = shl nuw nsw i32 %hp_nmaj, 3",
        ])
        hp_npg0 = addr_add_i32(shared_blocks, tg_top, hp_nhra, "%hp_nmaj8")
        hp_npg = addr_ld(shared_blocks, tg_top, "i64", hp_npg0, 8, 8)
        shared_blocks.extend([
            f"  %hp_npg_ok = icmp ne i64 {hp_npg}, %vm_nil",
            "  br i1 %hp_npg_ok, label %hp_new_cls2, label %st_call_prim_f, !prof !0",
            "hp_new_cls2:",
        ])
        hp_npga = oop_to_addr(shared_blocks, tg_top, hp_npg)
        shared_blocks.extend([
            "  %hp_nmin = and i32 %hp_cinew, 1023",
            "  %hp_nmin8 = shl nuw nsw i32 %hp_nmin, 3",
        ])
        hp_ncp0 = addr_add_i32(shared_blocks, tg_top, hp_npga, "%hp_nmin8")
        hp_ncls = addr_ld(shared_blocks, tg_top, "i64", hp_ncp0, 8, 8)
        shared_blocks.extend([
            f"  %hp_nmatch = icmp eq i64 {hp_ncls}, %st_rcvr",
            "  br i1 %hp_nmatch, label %hp_new_alloc, label %st_call_prim_f, !prof !0",
            "hp_new_alloc:",
            "  %hp_nnz = icmp ne i64 %hp_nf, 0",
            "  %hp_nal = select i1 %hp_nnz, i64 %hp_nf, i64 1",
            "  %hp_nby0 = shl nuw nsw i64 %hp_nal, 3",
            "  %hp_nby = add nuw nsw i64 %hp_nby0, 8",
            f"  %hp_fspp = getelementptr inbounds i8, ptr %vm, i64 {OFF_FREE_START_P}",
            "  %hp_fsp = load ptr, ptr %hp_fspp, align 8",
            "  %hp_fs = load i64, ptr %hp_fsp, align 8",
            f"  %hp_stpp = getelementptr inbounds i8, ptr %vm, i64 {OFF_SCAV_THR_P}",
            "  %hp_stp = load ptr, ptr %hp_stpp, align 8",
            "  %hp_st = load i64, ptr %hp_stp, align 8",
            "  %hp_nfs = add i64 %hp_fs, %hp_nby",
            "  %hp_fits = icmp ule i64 %hp_nfs, %hp_st",
            "  br i1 %hp_fits, label %hp_do_new, label %st_call_prim_f, !prof !0",
            "hp_do_new:",
            "  store i64 %hp_nfs, ptr %hp_fsp, align 8",
        ])
        hp_obja = oop_to_addr(shared_blocks, tg_top, "%hp_fs")
        shared_blocks.extend([
            "  %hp_hns = shl i64 %hp_nf, 56",
            "  %hp_hfmt = shl i64 %hp_spfmt, 24",
            "  %hp_h0 = or i64 %hp_hns, %hp_hfmt",
            "  %hp_h1 = or i64 %hp_h0, %hp_ci64",
        ])
        addr_st(shared_blocks, tg_top, "i64", "%hp_h1", hp_obja, 0, 8)
        shared_blocks.extend([
            "  %hp_nf32 = trunc i64 %hp_nf to i32",
            "  %hp_hasf = icmp ne i32 %hp_nf32, 0",
            "  br i1 %hp_hasf, label %hp_new_loop, label %hp_new_done",
            "hp_new_loop:",
            "  %hp_nli = phi i32 [ 0, %hp_do_new ], [ %hp_nli1, %hp_new_loop ]",
            "  %hp_nli8 = shl nuw nsw i32 %hp_nli, 3",
        ])
        hp_nlp0 = addr_add_i32(shared_blocks, tg_top, hp_obja, "%hp_nli8")
        addr_st(shared_blocks, tg_top, "i64", "%vm_nil", hp_nlp0, 8, 8)
        shared_blocks.extend([
            "  %hp_nli1 = add nuw nsw i32 %hp_nli, 1",
            "  %hp_nld = icmp eq i32 %hp_nli1, %hp_nf32",
            "  br i1 %hp_nld, label %hp_new_done, label %hp_new_loop",
            "hp_new_done:",
        ])
        hp_nsp = addr_add_const(shared_blocks, tg_top, "%st_sp", 8)
        hp_nip = addr_add_const(shared_blocks, tg_top, "%st_ip", 1)
        emit_fetch_dispatch(shared_blocks, tg_top, "hp_new_done", hp_nip, hp_nsp, "%st_fpb", "%hp_fs", "%st_m", 1)

        # 5. primitiveAt / primitiveStringAt (1 arg, installs atCache on opcode 112)
        shared_blocks.extend([
            "hp_chk_at:",
            f"  %hp_atp = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_AT}",
            "  %hp_atfn = load i64, ptr %hp_atp, align 8",
            f"  %hp_satp = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_SAT}",
            "  %hp_satfn = load i64, ptr %hp_satp, align 8",
            f"  %hp_isat = icmp eq i64 {st_pf}, %hp_atfn",
            f"  %hp_issat = icmp eq i64 {st_pf}, %hp_satfn",
            "  %hp_anyat = or i1 %hp_isat, %hp_issat",
            "  %hp_at0 = and i1 %hp_anyat, %hp_isac1",
            "  %hp_at1 = and i1 %hp_at0, %hp_r_ptr",
            "  br i1 %hp_at1, label %hp_try_at, label %hp_chk_ap",
            "hp_try_at:",
        ])
        hp_atix = addr_ld(shared_blocks, tg_top, "i64", "%st_sp", 0, 8)
        shared_blocks.extend([
            f"  %hp_atixt = and i64 {hp_atix}, 7",
            "  %hp_atsmi = icmp eq i64 %hp_atixt, 1",
            "  br i1 %hp_atsmi, label %hp_try_at2, label %st_call_prim_f, !prof !0",
            "hp_try_at2:",
        ])
        hp_ara = oop_to_addr(shared_blocks, tg_top, "%st_rcvr")
        hp_ahdr = addr_ld(shared_blocks, tg_top, "i32", hp_ara, 0, 4)
        hp_ans8 = addr_ld(shared_blocks, tg_top, "i8", hp_ara, 7, 1)
        shared_blocks.extend([
            f"  %hp_afmt0 = lshr i32 {hp_ahdr}, 24",
            "  %hp_afmt = and i32 %hp_afmt0, 31",
            f"  %hp_ansovf = icmp eq i8 {hp_ans8}, -1",
            "  br i1 %hp_ansovf, label %hp_at_ovf, label %hp_at_sm, !prof !1",
            "hp_at_ovf:",
        ])
        hp_ara_m8 = addr_add_const(shared_blocks, tg_top, hp_ara, -8)
        hp_ansraw = addr_ld(shared_blocks, tg_top, "i64", hp_ara_m8, 0, 8)
        shared_blocks.extend([
            f"  %hp_ansbig = and i64 {hp_ansraw}, 72057594037927935",
            "  br label %hp_at_ns",
            "hp_at_sm:",
            f"  %hp_anssm = zext i8 {hp_ans8} to i64",
            "  br label %hp_at_ns",
            "hp_at_ns:",
            "  %hp_ans = phi i64 [ %hp_ansbig, %hp_at_ovf ], [ %hp_anssm, %hp_at_sm ]",
            f"  %hp_ai0 = ashr i64 {hp_atix}, 3",
            "  %hp_ai = sub i64 %hp_ai0, 1",
            "  %hp_isarr = icmp eq i32 %hp_afmt, 2",
            "  %hp_arrat = and i1 %hp_isarr, %hp_isat",
            "  %hp_arrinb = icmp ult i64 %hp_ai, %hp_ans",
            "  %hp_arrgo = and i1 %hp_arrat, %hp_arrinb",
            "  br i1 %hp_arrgo, label %hp_at_arr, label %hp_try_at_b",
            "hp_at_arr:",
        ])
        hp_op1 = addr_ld(shared_blocks, tg_top, "i8", "%st_ip", 0, 1)
        shared_blocks.extend([
            f"  %hp_112a = icmp eq i8 {hp_op1}, 112",
            "  br i1 %hp_112a, label %hp_inst_ata, label %hp_ld_ata",
            "hp_inst_ata:",
        ])
        hp_ac1 = emit_load_vm_addr(shared_blocks, tg_top, OFF_AC)
        shared_blocks.extend([
            "  %hp_r32_1 = trunc i64 %st_rcvr to i32",
            "  %hp_sh1 = lshr i32 %hp_r32_1, 1",
            "  %hp_ix1 = and i32 %hp_sh1, 252",
            "  %hp_bo1 = shl nuw nsw i32 %hp_ix1, 3",
        ])
        hp_ce1 = addr_add_i32(shared_blocks, tg_top, hp_ac1, "%hp_bo1")
        addr_st(shared_blocks, tg_top, "i64", "%st_rcvr", hp_ce1, 8, 8)
        addr_st(shared_blocks, tg_top, "i64", "%hp_ans", hp_ce1, 16, 8)
        addr_st(shared_blocks, tg_top, "i64", "2", hp_ce1, 24, 8)
        addr_st(shared_blocks, tg_top, "i64", "0", hp_ce1, 32, 8)
        shared_blocks.extend([
            "  br label %hp_ld_ata",
            "hp_ld_ata:",
        ])
        if address32:
            shared_blocks.extend([
                "  %hp_ai32 = trunc i64 %hp_ai to i32",
                "  %hp_ai8 = shl i32 %hp_ai32, 3",
            ])
            hp_ael0 = addr_add_i32(shared_blocks, tg_top, hp_ara, "%hp_ai8")
        else:
            shared_blocks.append("  %hp_ai8 = shl i64 %hp_ai, 3")
            hp_ael0 = addr_add_i64(shared_blocks, tg_top, hp_ara, "%hp_ai8")
        hp_av = addr_ld(shared_blocks, tg_top, "i64", hp_ael0, 8, 8)
        hp_asp = addr_add_const(shared_blocks, tg_top, "%st_sp", 16)
        hp_aip = addr_add_const(shared_blocks, tg_top, "%st_ip", 1)
        emit_fetch_dispatch(shared_blocks, tg_top, "hp_ld_ata", hp_aip, hp_asp, "%st_fpb", hp_av, "%st_m", 1)
        shared_blocks.extend([
            "hp_try_at_b:",
            "  %hp_afhi = and i32 %hp_afmt, -8",
            "  %hp_isbf = icmp eq i32 %hp_afhi, 16",
            "  br i1 %hp_isbf, label %hp_at_binb, label %hp_at_fb",
            "hp_at_binb:",
            "  %hp_ans8x = shl i64 %hp_ans, 3",
            "  %hp_aflo = and i32 %hp_afmt, 7",
            "  %hp_aflo64 = zext i32 %hp_aflo to i64",
            "  %hp_blen = sub i64 %hp_ans8x, %hp_aflo64",
            "  %hp_binb = icmp ult i64 %hp_ai, %hp_blen",
            "  br i1 %hp_binb, label %hp_at_byte, label %hp_at_fb",
            "hp_at_byte:",
        ])
        hp_op2 = addr_ld(shared_blocks, tg_top, "i8", "%st_ip", 0, 1)
        shared_blocks.extend([
            f"  %hp_112b = icmp eq i8 {hp_op2}, 112",
            "  br i1 %hp_112b, label %hp_inst_atb, label %hp_ld_atb",
            "hp_inst_atb:",
        ])
        hp_ac2 = emit_load_vm_addr(shared_blocks, tg_top, OFF_AC)
        shared_blocks.extend([
            "  %hp_r32_2 = trunc i64 %st_rcvr to i32",
            "  %hp_sh2 = lshr i32 %hp_r32_2, 1",
            "  %hp_ix2 = and i32 %hp_sh2, 252",
            "  %hp_bo2 = shl nuw nsw i32 %hp_ix2, 3",
            "  %hp_afmt64 = zext i32 %hp_afmt to i64",
            "  %hp_afmtc = add nuw nsw i64 %hp_afmt64, 32",
            "  %hp_cfmt = select i1 %hp_isat, i64 %hp_afmt64, i64 %hp_afmtc",
        ])
        hp_ce2 = addr_add_i32(shared_blocks, tg_top, hp_ac2, "%hp_bo2")
        addr_st(shared_blocks, tg_top, "i64", "%st_rcvr", hp_ce2, 8, 8)
        addr_st(shared_blocks, tg_top, "i64", "%hp_blen", hp_ce2, 16, 8)
        addr_st(shared_blocks, tg_top, "i64", "%hp_cfmt", hp_ce2, 24, 8)
        addr_st(shared_blocks, tg_top, "i64", "0", hp_ce2, 32, 8)
        shared_blocks.extend([
            "  br label %hp_ld_atb",
            "hp_ld_atb:",
        ])
        if address32:
            shared_blocks.append("  %hp_aib32 = trunc i64 %hp_ai to i32")
            hp_bel0 = addr_add_i32(shared_blocks, tg_top, hp_ara, "%hp_aib32")
        else:
            hp_bel0 = addr_add_i64(shared_blocks, tg_top, hp_ara, "%hp_ai")
        hp_b8 = addr_ld(shared_blocks, tg_top, "i8", hp_bel0, 8, 1)
        shared_blocks.extend([
            f"  %hp_b64 = zext i8 {hp_b8} to i64",
            "  %hp_bsh = shl nuw nsw i64 %hp_b64, 3",
            "  %hp_btag = select i1 %hp_isat, i64 1, i64 2",
            "  %hp_bv2 = or i64 %hp_bsh, %hp_btag",
        ])
        hp_bsp = addr_add_const(shared_blocks, tg_top, "%st_sp", 16)
        hp_bip = addr_add_const(shared_blocks, tg_top, "%st_ip", 1)
        emit_fetch_dispatch(shared_blocks, tg_top, "hp_ld_atb", hp_bip, hp_bsp, "%st_fpb", "%hp_bv2", "%st_m", 1)
        shared_blocks.append("hp_at_fb:")
        hp_op3 = addr_ld(shared_blocks, tg_top, "i8", "%st_ip", 0, 1)
        shared_blocks.extend([
            f"  %hp_112f = icmp eq i8 {hp_op3}, 112",
            "  br i1 %hp_112f, label %hp_to_gen, label %st_call_prim_f",
        ])

        # 6. primitiveAtPut / primitiveStringAtPut (2 args, installs atCache on opcode 113)
        shared_blocks.extend([
            "hp_chk_ap:",
            f"  %hp_app = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_ATPUT}",
            "  %hp_apfn = load i64, ptr %hp_app, align 8",
            f"  %hp_sapp = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_SATPUT}",
            "  %hp_sapfn = load i64, ptr %hp_sapp, align 8",
            f"  %hp_isap = icmp eq i64 {st_pf}, %hp_apfn",
            f"  %hp_issap = icmp eq i64 {st_pf}, %hp_sapfn",
            "  %hp_anyap = or i1 %hp_isap, %hp_issap",
            "  %hp_isac2 = icmp eq i32 %st_nargs, 2",
            "  %hp_ap0 = and i1 %hp_anyap, %hp_isac2",
            "  %hp_ap1 = and i1 %hp_ap0, %hp_r_ptr",
            "  br i1 %hp_ap1, label %hp_try_ap, label %hp_chk_size",
            "hp_try_ap:",
        ])
        hp_apix = addr_ld(shared_blocks, tg_top, "i64", "%st_sp", 8, 8)
        hp_apv = addr_ld(shared_blocks, tg_top, "i64", "%st_sp", 0, 8)
        hp_pra = oop_to_addr(shared_blocks, tg_top, "%st_rcvr")
        hp_phdr = addr_ld(shared_blocks, tg_top, "i32", hp_pra, 0, 4)
        shared_blocks.extend([
            f"  %hp_apixt = and i64 {hp_apix}, 7",
            "  %hp_apsmi = icmp eq i64 %hp_apixt, 1",
            f"  %hp_pimm = and i32 {hp_phdr}, 8388608",
            "  %hp_pmut = icmp eq i32 %hp_pimm, 0",
            "  %hp_ap2 = and i1 %hp_apsmi, %hp_pmut",
            "  br i1 %hp_ap2, label %hp_try_ap2, label %st_call_prim_f, !prof !0",
            "hp_try_ap2:",
        ])
        hp_pns8 = addr_ld(shared_blocks, tg_top, "i8", hp_pra, 7, 1)
        shared_blocks.extend([
            f"  %hp_pfmt0 = lshr i32 {hp_phdr}, 24",
            "  %hp_pfmt = and i32 %hp_pfmt0, 31",
            f"  %hp_pnsovf = icmp eq i8 {hp_pns8}, -1",
            "  br i1 %hp_pnsovf, label %hp_ap_ovf, label %hp_ap_sm, !prof !1",
            "hp_ap_ovf:",
        ])
        hp_pra_m8 = addr_add_const(shared_blocks, tg_top, hp_pra, -8)
        hp_pnsraw = addr_ld(shared_blocks, tg_top, "i64", hp_pra_m8, 0, 8)
        shared_blocks.extend([
            f"  %hp_pnsbig = and i64 {hp_pnsraw}, 72057594037927935",
            "  br label %hp_ap_ns",
            "hp_ap_sm:",
            f"  %hp_pnssm = zext i8 {hp_pns8} to i64",
            "  br label %hp_ap_ns",
            "hp_ap_ns:",
            "  %hp_pns = phi i64 [ %hp_pnsbig, %hp_ap_ovf ], [ %hp_pnssm, %hp_ap_sm ]",
            f"  %hp_pi0 = ashr i64 {hp_apix}, 3",
            "  %hp_pi = sub i64 %hp_pi0, 1",
            "  %hp_pisarr = icmp eq i32 %hp_pfmt, 2",
            "  %hp_parrap = and i1 %hp_pisarr, %hp_isap",
            "  %hp_pinb = icmp ult i64 %hp_pi, %hp_pns",
            "  %hp_pargo = and i1 %hp_parrap, %hp_pinb",
            "  br i1 %hp_pargo, label %hp_ap_wb, label %hp_try_ap_b",
            "hp_ap_wb:",
            f"  %hp_vtap = and i64 {hp_apv}, 7",
            "  %hp_visptr = icmp eq i64 %hp_vtap, 0",
            "  br i1 %hp_visptr, label %hp_ap_wb2, label %hp_do_apa",
            "hp_ap_wb2:",
        ])
        if not address32:
            shared_blocks.extend([
                f"  %hp_psp = getelementptr inbounds i8, ptr %vm, i64 {OFF_PERM_START}",
                "  %hp_psv = load i64, ptr %hp_psp, align 8",
                "  %hp_ispm = icmp uge i64 %st_rcvr, %hp_psv",
                "  br i1 %hp_ispm, label %hp_ap_fb, label %hp_ap_wb3, !prof !1",
                "hp_ap_wb3:",
            ])
        shared_blocks.extend([
            f"  %hp_smp = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPACE_MASK}",
            "  %hp_smv = load i64, ptr %hp_smp, align 8",
            f"  %hp_omp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OLD_MASK}",
            "  %hp_omv = load i64, ptr %hp_omp, align 8",
            f"  %hp_nmp = getelementptr inbounds i8, ptr %vm, i64 {OFF_NEW_MASK}",
            "  %hp_nmv = load i64, ptr %hp_nmp, align 8",
            f"  %hp_nssp = getelementptr inbounds i8, ptr %vm, i64 {OFF_NEW_START}",
            "  %hp_nssv = load i64, ptr %hp_nssp, align 8",
            "  %hp_rmap = and i64 %st_rcvr, %hp_smv",
            f"  %hp_vmap = and i64 {hp_apv}, %hp_smv",
            "  %hp_c1 = icmp eq i64 %hp_rmap, %hp_omv",
            "  %hp_c2 = icmp eq i64 %hp_vmap, %hp_nmv",
            f"  %hp_c3 = icmp uge i64 {hp_apv}, %hp_nssv",
            f"  %hp_hrap = and i32 {hp_phdr}, 536870912",
            "  %hp_c4 = icmp eq i32 %hp_hrap, 0",
            "  %hp_ca = and i1 %hp_c1, %hp_c2",
            "  %hp_cb = and i1 %hp_c3, %hp_c4",
            "  %hp_nwb = and i1 %hp_ca, %hp_cb",
            "  br i1 %hp_nwb, label %hp_ap_fb, label %hp_do_apa, !prof !1",
            "hp_do_apa:",
        ])
        hp_op4 = addr_ld(shared_blocks, tg_top, "i8", "%st_ip", 0, 1)
        shared_blocks.extend([
            f"  %hp_113a = icmp eq i8 {hp_op4}, 113",
            "  br i1 %hp_113a, label %hp_inst_apa, label %hp_st_apa",
            "hp_inst_apa:",
        ])
        hp_ac3 = emit_load_vm_addr(shared_blocks, tg_top, OFF_AC)
        shared_blocks.extend([
            "  %hp_r32_3 = trunc i64 %st_rcvr to i32",
            "  %hp_sh3 = lshr i32 %hp_r32_3, 1",
            "  %hp_ix3 = and i32 %hp_sh3, 252",
            "  %hp_bo3 = shl nuw nsw i32 %hp_ix3, 3",
            "  %hp_bo3p = add nuw nsw i32 %hp_bo3, 2048",
        ])
        hp_ce3 = addr_add_i32(shared_blocks, tg_top, hp_ac3, "%hp_bo3p")
        addr_st(shared_blocks, tg_top, "i64", "%st_rcvr", hp_ce3, 8, 8)
        addr_st(shared_blocks, tg_top, "i64", "%hp_pns", hp_ce3, 16, 8)
        addr_st(shared_blocks, tg_top, "i64", "2", hp_ce3, 24, 8)
        addr_st(shared_blocks, tg_top, "i64", "0", hp_ce3, 32, 8)
        shared_blocks.extend([
            "  br label %hp_st_apa",
            "hp_st_apa:",
        ])
        if address32:
            shared_blocks.extend([
                "  %hp_pi32 = trunc i64 %hp_pi to i32",
                "  %hp_pi8 = shl i32 %hp_pi32, 3",
            ])
            hp_pel0 = addr_add_i32(shared_blocks, tg_top, hp_pra, "%hp_pi8")
        else:
            shared_blocks.append("  %hp_pi8 = shl i64 %hp_pi, 3")
            hp_pel0 = addr_add_i64(shared_blocks, tg_top, hp_pra, "%hp_pi8")
        addr_st(shared_blocks, tg_top, "i64", hp_apv, hp_pel0, 8, 8)
        hp_psp1 = addr_add_const(shared_blocks, tg_top, "%st_sp", 24)
        hp_pip1 = addr_add_const(shared_blocks, tg_top, "%st_ip", 1)
        emit_fetch_dispatch(shared_blocks, tg_top, "hp_st_apa", hp_pip1, hp_psp1, "%st_fpb", hp_apv, "%st_m", 1)
        shared_blocks.extend([
            "hp_try_ap_b:",
            "  %hp_pfhi = and i32 %hp_pfmt, -8",
            "  %hp_pbf = icmp eq i32 %hp_pfhi, 16",
            "  br i1 %hp_pbf, label %hp_chk_apb, label %hp_ap_fb",
            "hp_chk_apb:",
            "  %hp_pns8x = shl i64 %hp_pns, 3",
            "  %hp_pflo = and i32 %hp_pfmt, 7",
            "  %hp_pflo64 = zext i32 %hp_pflo to i64",
            "  %hp_pblen = sub i64 %hp_pns8x, %hp_pflo64",
            "  %hp_pbinb = icmp ult i64 %hp_pi, %hp_pblen",
            "  %hp_wvt = select i1 %hp_isap, i64 1, i64 2",
            f"  %hp_vt2 = and i64 {hp_apv}, 7",
            "  %hp_vtok = icmp eq i64 %hp_vt2, %hp_wvt",
            f"  %hp_bvv = lshr i64 {hp_apv}, 3",
            "  %hp_bvok = icmp ult i64 %hp_bvv, 256",
            "  %hp_pbok0 = and i1 %hp_pbinb, %hp_vtok",
            "  %hp_pbok = and i1 %hp_pbok0, %hp_bvok",
            "  br i1 %hp_pbok, label %hp_do_apb, label %hp_ap_fb",
            "hp_do_apb:",
        ])
        hp_op5 = addr_ld(shared_blocks, tg_top, "i8", "%st_ip", 0, 1)
        shared_blocks.extend([
            f"  %hp_113b = icmp eq i8 {hp_op5}, 113",
            "  br i1 %hp_113b, label %hp_inst_apb, label %hp_st_apb",
            "hp_inst_apb:",
        ])
        hp_ac4 = emit_load_vm_addr(shared_blocks, tg_top, OFF_AC)
        shared_blocks.extend([
            "  %hp_r32_4 = trunc i64 %st_rcvr to i32",
            "  %hp_sh4 = lshr i32 %hp_r32_4, 1",
            "  %hp_ix4 = and i32 %hp_sh4, 252",
            "  %hp_bo4 = shl nuw nsw i32 %hp_ix4, 3",
            "  %hp_bo4p = add nuw nsw i32 %hp_bo4, 2048",
            "  %hp_pfmt64 = zext i32 %hp_pfmt to i64",
            "  %hp_pfmtc = add nuw nsw i64 %hp_pfmt64, 32",
            "  %hp_pcfmt = select i1 %hp_isap, i64 %hp_pfmt64, i64 %hp_pfmtc",
        ])
        hp_ce4 = addr_add_i32(shared_blocks, tg_top, hp_ac4, "%hp_bo4p")
        addr_st(shared_blocks, tg_top, "i64", "%st_rcvr", hp_ce4, 8, 8)
        addr_st(shared_blocks, tg_top, "i64", "%hp_pblen", hp_ce4, 16, 8)
        addr_st(shared_blocks, tg_top, "i64", "%hp_pcfmt", hp_ce4, 24, 8)
        addr_st(shared_blocks, tg_top, "i64", "0", hp_ce4, 32, 8)
        shared_blocks.extend([
            "  br label %hp_st_apb",
            "hp_st_apb:",
            "  %hp_pb8 = trunc i64 %hp_bvv to i8",
        ])
        if address32:
            shared_blocks.append("  %hp_pib32 = trunc i64 %hp_pi to i32")
            hp_pbel0 = addr_add_i32(shared_blocks, tg_top, hp_pra, "%hp_pib32")
        else:
            hp_pbel0 = addr_add_i64(shared_blocks, tg_top, hp_pra, "%hp_pi")
        addr_st(shared_blocks, tg_top, "i8", "%hp_pb8", hp_pbel0, 8, 1)
        hp_psp2 = addr_add_const(shared_blocks, tg_top, "%st_sp", 24)
        hp_pip2 = addr_add_const(shared_blocks, tg_top, "%st_ip", 1)
        emit_fetch_dispatch(shared_blocks, tg_top, "hp_st_apb", hp_pip2, hp_psp2, "%st_fpb", hp_apv, "%st_m", 1)
        shared_blocks.append("hp_ap_fb:")
        hp_op6 = addr_ld(shared_blocks, tg_top, "i8", "%st_ip", 0, 1)
        shared_blocks.extend([
            f"  %hp_113f = icmp eq i8 {hp_op6}, 113",
            "  br i1 %hp_113f, label %hp_to_gen, label %st_call_prim_f",
            # 7. primitiveSize (62, 0 args: pure indexable Array fmt 2, ByteString/ByteArray fmt 16..23, 32-bit fmt 10..11)
            "hp_chk_size:",
            f"  %hp_szp = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_SIZE}",
            "  %hp_szfn = load i64, ptr %hp_szp, align 8",
            f"  %hp_issz0 = icmp eq i64 {st_pf}, %hp_szfn",
            "  %hp_issz1 = and i1 %hp_issz0, %hp_isac0",
            "  %hp_issz = and i1 %hp_issz1, %hp_r_ptr",
            "  br i1 %hp_issz, label %hp_try_sz, label %hp_chk_idh",
            "hp_try_sz:",
        ])
        hp_sra = oop_to_addr(shared_blocks, tg_top, "%st_rcvr")
        hp_shdr = addr_ld(shared_blocks, tg_top, "i32", hp_sra, 0, 4)
        hp_sns8 = addr_ld(shared_blocks, tg_top, "i8", hp_sra, 7, 1)
        shared_blocks.extend([
            f"  %hp_sf0 = lshr i32 {hp_shdr}, 24",
            "  %hp_sfmt = and i32 %hp_sf0, 31",
            f"  %hp_sov = icmp eq i8 {hp_sns8}, -1",
            "  br i1 %hp_sov, label %hp_sz_ovb, label %hp_sz_smb, !prof !1",
            "hp_sz_ovb:",
        ])
        hp_sra_m8 = addr_add_const(shared_blocks, tg_top, hp_sra, -8)
        hp_sov_raw = addr_ld(shared_blocks, tg_top, "i64", hp_sra_m8, 0, 8)
        shared_blocks.extend([
            f"  %hp_sbig = and i64 {hp_sov_raw}, 72057594037927935",
            "  br label %hp_sz_have",
            "hp_sz_smb:",
            f"  %hp_ssm = zext i8 {hp_sns8} to i64",
            "  br label %hp_sz_have",
            "hp_sz_have:",
            "  %hp_sns = phi i64 [ %hp_sbig, %hp_sz_ovb ], [ %hp_ssm, %hp_sz_smb ]",
            "  %hp_sis2 = icmp eq i32 %hp_sfmt, 2",
            "  br i1 %hp_sis2, label %hp_sz_ret, label %hp_sz_chkb",
            "hp_sz_chkb:",
            "  %hp_sb0 = icmp uge i32 %hp_sfmt, 16",
            "  %hp_sb1 = icmp ule i32 %hp_sfmt, 23",
            "  %hp_sisb = and i1 %hp_sb0, %hp_sb1",
            "  br i1 %hp_sisb, label %hp_sz_dob, label %hp_sz_chkw",
            "hp_sz_dob:",
            "  %hp_sns8x = shl i64 %hp_sns, 3",
            "  %hp_slo7 = and i32 %hp_sfmt, 7",
            "  %hp_slo64 = zext i32 %hp_slo7 to i64",
            "  %hp_sblen = sub i64 %hp_sns8x, %hp_slo64",
            "  br label %hp_sz_ret",
            "hp_sz_chkw:",
            "  %hp_sw0 = icmp uge i32 %hp_sfmt, 10",
            "  %hp_sw1 = icmp ule i32 %hp_sfmt, 11",
            "  %hp_sisw = and i1 %hp_sw0, %hp_sw1",
            "  br i1 %hp_sisw, label %hp_sz_dow, label %st_call_prim_f",
            "hp_sz_dow:",
            "  %hp_sns2x = shl i64 %hp_sns, 1",
            "  %hp_slo1 = and i32 %hp_sfmt, 1",
            "  %hp_slo1_64 = zext i32 %hp_slo1 to i64",
            "  %hp_swlen = sub i64 %hp_sns2x, %hp_slo1_64",
            "  br label %hp_sz_ret",
            "hp_sz_ret:",
            "  %hp_sval = phi i64 [ %hp_sns, %hp_sz_have ], [ %hp_sblen, %hp_sz_dob ], [ %hp_swlen, %hp_sz_dow ]",
            "  %hp_ssh = shl i64 %hp_sval, 3",
            "  %hp_sres = or i64 %hp_ssh, 1",
        ])
        hp_sz_sp = addr_add_const(shared_blocks, tg_top, "%st_sp", 8)
        hp_sz_ip = addr_add_const(shared_blocks, tg_top, "%st_ip", 1)
        emit_fetch_dispatch(shared_blocks, tg_top, "hp_sz_ret", hp_sz_ip, hp_sz_sp, "%st_fpb", "%hp_sres", "%st_m", 1)
        # 8. primitiveIdentityHash (75, 0 args: pointer receiver with non-zero 22-bit hash)
        shared_blocks.extend([
            "hp_chk_idh:",
            f"  %hp_idhp = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_IDHASH}",
            "  %hp_idhfn = load i64, ptr %hp_idhp, align 8",
            f"  %hp_isidh0 = icmp eq i64 {st_pf}, %hp_idhfn",
            "  %hp_isidh1 = and i1 %hp_isidh0, %hp_isac0",
            "  %hp_isidh = and i1 %hp_isidh1, %hp_r_ptr",
            "  br i1 %hp_isidh, label %hp_try_idh, label %hp_chk_newa",
            "hp_try_idh:",
        ])
        hp_ihra = oop_to_addr(shared_blocks, tg_top, "%st_rcvr")
        hp_ihhi = addr_ld(shared_blocks, tg_top, "i32", hp_ihra, 4, 4)
        shared_blocks.extend([
            f"  %hp_ihv = and i32 {hp_ihhi}, 4194303",
            "  %hp_ihnz = icmp ne i32 %hp_ihv, 0",
            "  br i1 %hp_ihnz, label %hp_idh_ok, label %st_call_prim_f, !prof !0",
            "hp_idh_ok:",
            "  %hp_ih64 = zext i32 %hp_ihv to i64",
            "  %hp_ihsh = shl nuw nsw i64 %hp_ih64, 3",
            "  %hp_ihres = or i64 %hp_ihsh, 1",
        ])
        hp_ih_sp = addr_add_const(shared_blocks, tg_top, "%st_sp", 8)
        hp_ih_ip = addr_add_const(shared_blocks, tg_top, "%st_ip", 1)
        emit_fetch_dispatch(shared_blocks, tg_top, "hp_idh_ok", hp_ih_ip, hp_ih_sp, "%st_fpb", "%hp_ihres", "%st_m", 1)
        # 9. primitiveNewWithArg (71, 1 arg: Eden bump for Array fmt 2 & ByteString/ByteArray fmt 16)
        shared_blocks.extend([
            "hp_chk_newa:",
            f"  %hp_nap = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_NEW_ARG}",
            "  %hp_nafn = load i64, ptr %hp_nap, align 8",
            f"  %hp_isna0 = icmp eq i64 {st_pf}, %hp_nafn",
            "  %hp_isna1 = and i1 %hp_isna0, %hp_isac1",
            "  %hp_isna = and i1 %hp_isna1, %hp_r_ptr",
            "  br i1 %hp_isna, label %hp_try_newa, label %st_call_prim_f",
            "hp_try_newa:",
        ])
        hp_naszo = addr_ld(shared_blocks, tg_top, "i64", "%st_sp", 0, 8)
        shared_blocks.extend([
            f"  %hp_naszt = and i64 {hp_naszo}, 1",
            "  %hp_naszs = icmp ne i64 %hp_naszt, 0",
            f"  %hp_nasz = ashr i64 {hp_naszo}, 3",
            "  %hp_naszok = icmp ult i64 %hp_nasz, 255",
            "  %hp_naok0 = and i1 %hp_naszs, %hp_naszok",
            "  br i1 %hp_naok0, label %hp_na_cls, label %st_call_prim_f, !prof !0",
            "hp_na_cls:",
        ])
        hp_nara = oop_to_addr(shared_blocks, tg_top, "%st_rcvr")
        hp_narh = addr_ld(shared_blocks, tg_top, "i32", hp_nara, 0, 4)
        hp_nans = addr_ld(shared_blocks, tg_top, "i8", hp_nara, 7, 1)
        hp_naspec = addr_ld(shared_blocks, tg_top, "i64", hp_nara, 24, 8)
        hp_nacir = addr_ld(shared_blocks, tg_top, "i32", hp_nara, 4, 4)
        shared_blocks.extend([
            f"  %hp_nacf0 = lshr i32 {hp_narh}, 24",
            "  %hp_nacf = and i32 %hp_nacf0, 31",
            "  %hp_nacfok = icmp ule i32 %hp_nacf, 5",
            f"  %hp_nacnok = icmp ugt i8 {hp_nans}, 2",
            f"  %hp_naspt = and i64 {hp_naspec}, 7",
            "  %hp_nasps = icmp eq i64 %hp_naspt, 1",
            f"  %hp_naci = and i32 {hp_nacir}, 4194303",
            "  %hp_nacinz = icmp ne i32 %hp_naci, 0",
            f"  %hp_nanf0 = lshr i64 {hp_naspec}, 3",
            "  %hp_nanf = and i64 %hp_nanf0, 65535",
            "  %hp_nanfz = icmp eq i64 %hp_nanf, 0",
            f"  %hp_nasf0 = lshr i64 {hp_naspec}, 19",
            "  %hp_nasf = and i64 %hp_nasf0, 31",
            "  %hp_nais_arr = icmp eq i64 %hp_nasf, 2",
            "  %hp_nais_byt = icmp eq i64 %hp_nasf, 16",
            "  %hp_nasfok = or i1 %hp_nais_arr, %hp_nais_byt",
            "  %hp_nac1 = and i1 %hp_nacfok, %hp_nacnok",
            "  %hp_nac2 = and i1 %hp_nasps, %hp_nacinz",
            "  %hp_nac3 = and i1 %hp_nanfz, %hp_nasfok",
            "  %hp_nac12 = and i1 %hp_nac1, %hp_nac2",
            "  %hp_nacok = and i1 %hp_nac12, %hp_nac3",
            "  br i1 %hp_nacok, label %hp_na_ctbl, label %st_call_prim_f, !prof !0",
            "hp_na_ctbl:",
        ])
        hp_nahr = emit_load_vm(shared_blocks, tg_top, "i64", OFF_HIDDEN_ROOTS)
        hp_nahra = oop_to_addr(shared_blocks, tg_top, hp_nahr)
        shared_blocks.extend([
            "  %hp_naci64 = zext i32 %hp_naci to i64",
            "  %hp_namaj = lshr i32 %hp_naci, 10",
            "  %hp_namaj8 = shl nuw nsw i32 %hp_namaj, 3",
        ])
        hp_napgp = addr_add_i32(shared_blocks, tg_top, hp_nahra, "%hp_namaj8")
        hp_napg = addr_ld(shared_blocks, tg_top, "i64", hp_napgp, 8, 8)
        shared_blocks.extend([
            f"  %hp_napgok = icmp ne i64 {hp_napg}, %vm_nil",
            "  br i1 %hp_napgok, label %hp_na_ctbl2, label %st_call_prim_f, !prof !0",
            "hp_na_ctbl2:",
        ])
        hp_napga = oop_to_addr(shared_blocks, tg_top, hp_napg)
        shared_blocks.extend([
            "  %hp_namin = and i32 %hp_naci, 1023",
            "  %hp_namin8 = shl nuw nsw i32 %hp_namin, 3",
        ])
        hp_nacp = addr_add_i32(shared_blocks, tg_top, hp_napga, "%hp_namin8")
        hp_nacls = addr_ld(shared_blocks, tg_top, "i64", hp_nacp, 8, 8)
        hp_nafsp = emit_load_vm(shared_blocks, tg_top, "ptr", OFF_FREE_START_P)
        hp_nastp = emit_load_vm(shared_blocks, tg_top, "ptr", OFF_SCAV_THR_P)
        shared_blocks.extend([
            f"  %hp_nacm = icmp eq i64 {hp_nacls}, %st_rcvr",
            "  br i1 %hp_nacm, label %hp_na_alloc, label %st_call_prim_f, !prof !0",
            "hp_na_alloc:",
            "  %hp_nasz7 = add nuw nsw i64 %hp_nasz, 7",
            "  %hp_nabslots = lshr i64 %hp_nasz7, 3",
            "  %hp_naslots = select i1 %hp_nais_arr, i64 %hp_nasz, i64 %hp_nabslots",
            "  %hp_nabsh = shl nuw nsw i64 %hp_nabslots, 3",
            "  %hp_nabpad = sub i64 %hp_nabsh, %hp_nasz",
            "  %hp_nabfmt = or i64 16, %hp_nabpad",
            "  %hp_nafmt = select i1 %hp_nais_arr, i64 2, i64 %hp_nabfmt",
            "  %hp_nasnz = icmp ne i64 %hp_naslots, 0",
            "  %hp_naaslots = select i1 %hp_nasnz, i64 %hp_naslots, i64 1",
            "  %hp_naaby0 = shl nuw nsw i64 %hp_naaslots, 3",
            "  %hp_naaby = add nuw nsw i64 %hp_naaby0, 8",
            f"  %hp_nafs = load i64, ptr {hp_nafsp}, align 8",
            f"  %hp_nast = load i64, ptr {hp_nastp}, align 8",
            "  %hp_nanfs = add i64 %hp_nafs, %hp_naaby",
            "  %hp_nafits = icmp ule i64 %hp_nanfs, %hp_nast",
            "  br i1 %hp_nafits, label %hp_na_do, label %st_call_prim_f, !prof !0",
            "hp_na_do:",
            f"  store i64 %hp_nanfs, ptr {hp_nafsp}, align 8",
            "  %hp_nah0 = shl i64 %hp_naslots, 56",
            "  %hp_nah1 = shl i64 %hp_nafmt, 24",
            "  %hp_nah2 = or i64 %hp_nah0, %hp_nah1",
            "  %hp_nahdr = or i64 %hp_nah2, %hp_naci64",
        ])
        hp_naoa = oop_to_addr(shared_blocks, tg_top, "%hp_nafs")
        addr_st(shared_blocks, tg_top, "i64", "%hp_nahdr", hp_naoa, 0, 8)
        shared_blocks.extend([
            "  %hp_nafill = select i1 %hp_nais_arr, i64 %vm_nil, i64 0",
            "  br label %hp_na_zloop",
            "hp_na_zloop:",
            "  %hp_nzi = phi i64 [ 0, %hp_na_do ], [ %hp_nzi1, %hp_na_zloop ]",
            "  %hp_nzo = shl nuw nsw i64 %hp_nzi, 3",
        ])
        if address32:
            shared_blocks.append("  %hp_nzo32 = trunc i64 %hp_nzo to i32")
            hp_nazp = addr_add_i32(shared_blocks, tg_top, hp_naoa, "%hp_nzo32")
        else:
            hp_nazp = addr_add_i64(shared_blocks, tg_top, hp_naoa, "%hp_nzo")
        addr_st(shared_blocks, tg_top, "i64", "%hp_nafill", hp_nazp, 8, 8)
        shared_blocks.extend([
            "  %hp_nzi1 = add nuw nsw i64 %hp_nzi, 1",
            "  %hp_nzdone = icmp eq i64 %hp_nzi1, %hp_naaslots",
            "  br i1 %hp_nzdone, label %hp_na_done, label %hp_na_zloop",
            "hp_na_done:",
        ])
        hp_na_sp = addr_add_const(shared_blocks, tg_top, "%st_sp", 16)
        hp_na_ip = addr_add_const(shared_blocks, tg_top, "%st_ip", 1)
        emit_fetch_dispatch(shared_blocks, tg_top, "hp_na_done", hp_na_ip, hp_na_sp, "%st_fpb", "%hp_nafs", "%st_m", 1)
        shared_blocks.extend([
            "hp_to_gen:",
        ])
        m_cold_gen_s0.branch_from(
            shared_blocks, "hp_to_gen",
            gs0_ip="%st_ip", gs0_sp="%st_sp", gs0_fpb="%st_fpb", gs0_m="%st_m",
        )
        shared_blocks.append("st_call_prim_f:")
        m_cold_call_prim.branch_from(
            shared_blocks, "st_call_prim_f",
            cp_ip="%st_ip", cp_sp="%st_sp", cp_fpb="%st_fpb", cp_m="%st_m",
            cp_mc="%st_e", cp_nargs="%st_nargs",
        )

    # 4. Hot FullBlockClosure Activation
    if m_closure.emit_header(shared_blocks):
        shared_blocks.append("  %cl_ac64 = zext i32 %cl_nargs to i64")
        cl_ra = oop_to_addr(shared_blocks, tg_top, "%cl_rcvr")
        cl_cna = addr_ld(shared_blocks, tg_top, "i64", cl_ra, 24, 8)
        shared_blocks.extend([
            "  %cl_ena0 = shl nuw nsw i64 %cl_ac64, 3",
            "  %cl_ena = or i64 %cl_ena0, 1",
            f"  %cl_okna = icmp eq i64 {cl_cna}, %cl_ena",
            "  br i1 %cl_okna, label %cl_chk_ns, label %cl_fail, !prof !0",
            "cl_chk_ns:",
        ])
        cl_ns8 = addr_ld(shared_blocks, tg_top, "i8", cl_ra, 7, 1)
        shared_blocks.extend([
            f"  %cl_okns = icmp ne i8 {cl_ns8}, -1",
            "  br i1 %cl_okns, label %cl_chk_cb, label %cl_fail, !prof !0",
            "cl_chk_cb:",
        ])
        cl_cb = addr_ld(shared_blocks, tg_top, "i64", cl_ra, 16, 8)
        shared_blocks.extend([
            f"  %cl_cbt = and i64 {cl_cb}, 7",
            "  %cl_cbptr_ok = icmp eq i64 %cl_cbt, 0",
            "  br i1 %cl_cbptr_ok, label %cl_chk_cbf, label %cl_fail, !prof !0",
            "cl_chk_cbf:",
        ])
        cl_cba = oop_to_addr(shared_blocks, tg_top, cl_cb)
        cl_cbh = addr_ld(shared_blocks, tg_top, "i32", cl_cba, 0, 4)
        shared_blocks.extend([
            f"  %cl_cbf0 = lshr i32 {cl_cbh}, 24",
            "  %cl_cbf = and i32 %cl_cbf0, 31",
            "  %cl_okcbf = icmp uge i32 %cl_cbf, 24",
            "  br i1 %cl_okcbf, label %cl_chk_br, label %cl_fail, !prof !0",
            "cl_chk_br:",
        ])
        cl_br = addr_ld(shared_blocks, tg_top, "i64", cl_ra, 32, 8)
        shared_blocks.extend([
            f"  %cl_brt = and i64 {cl_br}, 7",
            "  %cl_br_ptr = icmp eq i64 %cl_brt, 0",
            "  br i1 %cl_br_ptr, label %cl_chk_brf, label %cl_act",
            "cl_chk_brf:",
        ])
        cl_bra = oop_to_addr(shared_blocks, tg_top, cl_br)
        cl_brh = addr_ld(shared_blocks, tg_top, "i32", cl_bra, 0, 4)
        shared_blocks.extend([
            f"  %cl_brf = and i32 {cl_brh}, 4194295",
            "  %cl_brfwd = icmp eq i32 %cl_brf, 0",
            "  br i1 %cl_brfwd, label %cl_fail, label %cl_act, !prof !1",
            "cl_act:",
        ])
        cl_hd = addr_ld(shared_blocks, tg_top, "i64", cl_cba, 8, 8)
        shared_blocks.extend([
            f"  %cl_ns32 = zext i8 {cl_ns8} to i32",
            "  %cl_nc = sub i32 %cl_ns32, 4",
            "  %cl_acsh = shl nuw nsw i64 %cl_ac64, 8",
            "  %cl_fl0 = or i64 %cl_acsh, 16777217",
        ])
        cl_fp = addr_add_const(shared_blocks, tg_top, "%cl_fpb", FP_BIAS)
        cl_sp1 = addr_add_const(shared_blocks, tg_top, "%cl_sp", -48)
        addr_st_addr(shared_blocks, tg_top, "%cl_ip", cl_sp1, 40)
        addr_st_addr(shared_blocks, tg_top, cl_fp, cl_sp1, 32)
        addr_st(shared_blocks, tg_top, "i64", cl_cb, cl_sp1, 24, 8)
        addr_st(shared_blocks, tg_top, "i64", "%vm_nil", cl_sp1, 16, 8)
        addr_st(shared_blocks, tg_top, "i64", "%cl_fl0", cl_sp1, 8, 8)
        addr_st(shared_blocks, tg_top, "i64", cl_br, cl_sp1, 0, 8)
        cl_nfpb = addr_add_const(shared_blocks, tg_top, cl_sp1, 32 - FP_BIAS)
        shared_blocks.extend([
            "  %cl_hasnc = icmp sgt i32 %cl_nc, 0",
            "  br i1 %cl_hasnc, label %cl_cp_loop, label %cl_after_cp",
            "cl_cp_loop:",
            "  %cl_ci = phi i32 [ 0, %cl_act ], [ %cl_ci1, %cl_cp_loop ]",
            f"  %cl_spc = phi {ATY} [ {cl_sp1}, %cl_act ], [ %cl_spc1, %cl_cp_loop ]",
            "  %cl_ci8 = shl nuw nsw i32 %cl_ci, 3",
        ])
        cl_cp0 = addr_add_i32(shared_blocks, tg_top, cl_ra, "%cl_ci8")
        cl_cv = addr_ld(shared_blocks, tg_top, "i64", cl_cp0, 40, 8)
        if address32:
            shared_blocks.append("  %cl_spc1 = add i32 %cl_spc, -8")
        else:
            shared_blocks.append("  %cl_spc1 = getelementptr inbounds i64, ptr %cl_spc, i64 -1")
        addr_st(shared_blocks, tg_top, "i64", cl_cv, "%cl_spc1", 0, 8)
        shared_blocks.extend([
            "  %cl_ci1 = add nuw nsw i32 %cl_ci, 1",
            "  %cl_cdone = icmp eq i32 %cl_ci1, %cl_nc",
            "  br i1 %cl_cdone, label %cl_after_cp, label %cl_cp_loop",
            "cl_after_cp:",
            f"  %cl_sp2 = phi {ATY} [ {cl_sp1}, %cl_act ], [ %cl_spc1, %cl_cp_loop ]",
            f"  %cl_nt0 = lshr i64 {cl_hd}, 21",
            "  %cl_nt64 = and i64 %cl_nt0, 63",
            "  %cl_nt = trunc i64 %cl_nt64 to i32",
            "  %cl_acnc = add i32 %cl_nargs, %cl_nc",
            "  %cl_hasnil = icmp ult i32 %cl_acnc, %cl_nt",
            "  br i1 %cl_hasnil, label %cl_nil_loop, label %cl_after_nil",
            "cl_nil_loop:",
            "  %cl_ni = phi i32 [ %cl_acnc, %cl_after_cp ], [ %cl_ni1, %cl_nil_loop ]",
            f"  %cl_spn = phi {ATY} [ %cl_sp2, %cl_after_cp ], [ %cl_spn1, %cl_nil_loop ]",
        ])
        if address32:
            shared_blocks.append("  %cl_spn1 = add i32 %cl_spn, -8")
        else:
            shared_blocks.append("  %cl_spn1 = getelementptr inbounds i64, ptr %cl_spn, i64 -1")
        addr_st(shared_blocks, tg_top, "i64", "%vm_nil", "%cl_spn1", 0, 8)
        shared_blocks.extend([
            "  %cl_ni1 = add nuw nsw i32 %cl_ni, 1",
            "  %cl_ndone = icmp eq i32 %cl_ni1, %cl_nt",
            "  br i1 %cl_ndone, label %cl_after_nil, label %cl_nil_loop",
            "cl_after_nil:",
            f"  %cl_sp3 = phi {ATY} [ %cl_sp2, %cl_after_cp ], [ %cl_spn1, %cl_nil_loop ]",
            f"  %cl_hd32 = trunc i64 {cl_hd} to i32",
            "  %cl_lby = and i32 %cl_hd32, 262136",
            "  %cl_ipo = add nuw nsw i32 %cl_lby, 16",
        ])
        cl_nip = addr_add_i32(shared_blocks, tg_top, cl_cba, "%cl_ipo")
        shared_blocks.extend([
            "  %cl_hbc = load i32, ptr @ioHeartbeatPollCountdown, align 4",
            "  %cl_hbd = sub i32 %cl_hbc, 1",
            "  store i32 %cl_hbd, ptr @ioHeartbeatPollCountdown, align 4",
            "  %cl_hbdue = icmp slt i32 %cl_hbd, 0",
        ])
        cl_lim = addr_ld_addr(shared_blocks, tg_top, "%vm_limp", 0)
        cl_ovf = addr_ult(shared_blocks, tg_top, "%cl_sp3", cl_lim)
        shared_blocks.extend([
            f"  %cl_chk = or i1 %cl_hbdue, {cl_ovf}",
            "  br i1 %cl_chk, label %cl_do_ovf, label %cl_disp, !prof !1",
            "cl_do_ovf:",
        ])
        m_cold_overflow.branch_from(
            shared_blocks, "cl_do_ovf",
            ov_ip=cl_nip, ov_sp="%cl_sp3", ov_fpb=cl_nfpb, ov_m=cl_cb,
        )
        shared_blocks.append("cl_disp:")
        emit_fetch_dispatch(shared_blocks, tg_top, "cl_disp", cl_nip, "%cl_sp3", cl_nfpb, "0", cl_cb, 0)
        shared_blocks.append("cl_fail:")
        cl_isnul = addr_is_null(shared_blocks, tg_top, "%cl_mc")
        shared_blocks.extend([
            f"  br i1 {cl_isnul}, label %cl_fail_send, label %cl_fail_exec",
            "cl_fail_exec:",
        ])
        m_cold_exec_method.branch_from(
            shared_blocks, "cl_fail_exec",
            em_ip="%cl_ip", em_sp="%cl_sp", em_fpb="%cl_fpb", em_m="%cl_m",
            em_mc="%cl_mc", em_nargs="%cl_nargs",
        )
        shared_blocks.append("cl_fail_send:")
        cl_spla = emit_load_vm_addr(shared_blocks, tg_top, OFF_SPL_SELS)
        shared_blocks.extend([
            "  %cl_is1 = icmp ne i32 %cl_nargs, 0",
            "  %cl_soff = select i1 %cl_is1, i32 424, i32 408",
        ])
        cl_selp = addr_add_i32(shared_blocks, tg_top, cl_spla, "%cl_soff")
        cl_sel = addr_ld(shared_blocks, tg_top, "i64", cl_selp, 0, 8)
        cl_fa = oop_to_addr(shared_blocks, tg_top, "%cl_rcvr")
        cl_fh = addr_ld(shared_blocks, tg_top, "i32", cl_fa, 0, 4)
        shared_blocks.append(f"  %cl_fci = and i32 {cl_fh}, 4194303")
        m_cold_send_miss.branch_from(
            shared_blocks, "cl_fail_send",
            sm_ip="%cl_ip", sm_sp="%cl_sp", sm_fpb="%cl_fpb", sm_m="%cl_m",
            sm_sel=cl_sel, sm_tag="%cl_fci", sm_nargs="%cl_nargs",
        )

    # -----------------------------------------------------------------
    # Dispatch Default (unhandled opcodes -> cold_generic_s0 / s1)
    # -----------------------------------------------------------------
    shared_blocks.extend([
        "dispatch_default:",
        "  %def_s1 = icmp uge i32 %bc, 256",
        "  br i1 %def_s1, label %def_go_s1, label %def_go_s0",
        "def_go_s1:",
    ])
    m_cold_gen_s1.branch_from(
        shared_blocks, "def_go_s1",
        gs1_ip="%ip", gs1_sp="%sp", gs1_fpb="%fpb", gs1_m="%method", gs1_tos="%tos",
    )
    shared_blocks.append("def_go_s0:")
    m_cold_gen_s0.branch_from(
        shared_blocks, "def_go_s0",
        gs0_ip="%ip", gs0_sp="%sp", gs0_fpb="%fpb", gs0_m="%method",
    )

    # -----------------------------------------------------------------
    # Cold C Runtime Exit Blocks (placed out-of-line at end of function)
    # -----------------------------------------------------------------
    cold_blocks: List[str] = []

    def cold_ptrs(out: List[str], ip_a: str, sp_a: str, fpb_a: str) -> Tuple[str, str, str]:
        p_ip = addr_to_ptr(out, tg_top, ip_a, 0)
        p_sp = addr_to_ptr(out, tg_top, sp_a, 0)
        p_fp = addr_to_ptr(out, tg_top, fpb_a, FP_BIAS)
        return p_ip, p_sp, p_fp

    if m_cold_gen_s1.emit_header(cold_blocks):
        gs1_sp1 = addr_add_const(cold_blocks, tg_top, "%gs1_sp", -8)
        addr_st(cold_blocks, tg_top, "i64", "%gs1_tos", gs1_sp1, 0, 8)
        m_cold_gen_s0.branch_from(
            cold_blocks, "cold_generic_s1",
            gs0_ip="%gs1_ip", gs0_sp=gs1_sp1, gs0_fpb="%gs1_fpb", gs0_m="%gs1_m",
        )

    if m_cold_gen_s0.emit_header(cold_blocks):
        pip, psp, pfp = cold_ptrs(cold_blocks, "%gs0_ip", "%gs0_sp", "%gs0_fpb")
        cold_blocks.append(f"  call void @llvmir_rt_generic(ptr %vm, ptr {pip}, ptr {psp}, ptr {pfp}, i64 %gs0_m)")
        emit_reload_and_dispatch(cold_blocks, tg_top, "cold_generic_s0", 0)

    if m_cold_fbox.emit_header(cold_blocks):
        pip, psp, pfp = cold_ptrs(cold_blocks, "%fb_ip", "%fb_sp", "%fb_fpb")
        cold_blocks.append(f"  call void @llvmir_rt_float_box(ptr %vm, ptr {pip}, ptr {psp}, ptr {pfp}, i64 %fb_m, double %fb_val)")
        emit_reload_and_dispatch(cold_blocks, tg_top, "cold_float_box", 1)

    if m_cold_marry_tc.emit_header(cold_blocks):
        pip, psp, pfp = cold_ptrs(cold_blocks, "%mt_ip", "%mt_sp", "%mt_fpb")
        cold_blocks.append(f"  call void @llvmir_rt_marry_this_context(ptr %vm, ptr {pip}, ptr {psp}, ptr {pfp}, i64 %mt_m)")
        emit_reload_and_dispatch(cold_blocks, tg_top, "cold_marry_tc", 1)

    if m_cold_marry_cl.emit_header(cold_blocks):
        pip, psp, pfp = cold_ptrs(cold_blocks, "%mc_ip", "%mc_sp", "%mc_fpb")
        cold_blocks.append(f"  call void @llvmir_rt_marry_for_closure(ptr %vm, ptr {pip}, ptr {psp}, ptr {pfp}, i64 %mc_m, i32 %mc_nc)")
        emit_reload_and_dispatch(cold_blocks, tg_top, "cold_marry_cl", 0)

    if m_cold_ctx_ivar.emit_header(cold_blocks):
        pip, psp, pfp = cold_ptrs(cold_blocks, "%ci_ip", "%ci_sp", "%ci_fpb")
        cold_blocks.append(f"  call void @llvmir_rt_context_ivar(ptr %vm, ptr {pip}, ptr {psp}, ptr {pfp}, i64 %ci_m, i32 %ci_idx)")
        emit_reload_and_dispatch(cold_blocks, tg_top, "cold_ctx_ivar", 1)

    if m_cold_overflow.emit_header(cold_blocks):
        pip, psp, pfp = cold_ptrs(cold_blocks, "%ov_ip", "%ov_sp", "%ov_fpb")
        cold_blocks.append(f"  call void @llvmir_rt_overflow(ptr %vm, ptr {pip}, ptr {psp}, ptr {pfp}, i64 %ov_m)")
        emit_reload_and_dispatch(cold_blocks, tg_top, "cold_overflow", 0)

    if m_cold_events.emit_header(cold_blocks):
        pip, psp, pfp = cold_ptrs(cold_blocks, "%ev_ip", "%ev_sp", "%ev_fpb")
        cold_blocks.append(f"  call void @llvmir_rt_events(ptr %vm, ptr {pip}, ptr {psp}, ptr {pfp}, i64 %ev_m)")
        if aot:
            cold_blocks.extend([
                "  %ev_aot_p = getelementptr inbounds i8, ptr %vm, i64 296",
                "  %ev_aot_fn = load ptr, ptr %ev_aot_p, align 8",
                "  %ev_has_aot = icmp ne ptr %ev_aot_fn, null",
                "  br i1 %ev_has_aot, label %ev_call_aot, label %ev_rel_p1, !prof !1",
                "ev_call_aot:",
                "  store ptr null, ptr %ev_aot_p, align 8",
                "  %ev_pc_p = getelementptr inbounds i8, ptr %vm, i64 312",
                "  %ev_pc = load i32, ptr %ev_pc_p, align 4",
                "  %ev_pc1 = add nuw nsw i32 %ev_pc, 1",
                "  %ev_dpc = shl i32 %ev_pc1, 8",
                f"  %ev_osp_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}",
                "  %ev_osp = load ptr, ptr %ev_osp_p, align 8",
                f"  %ev_ofp_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}",
                "  %ev_ofp = load ptr, ptr %ev_ofp_p, align 8",
                f"  %ev_om_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}",
                "  %ev_om = load i64, ptr %ev_om_p, align 8",
            ])
            m_cold_aot_enter.branch_from(
                cold_blocks, "ev_call_aot",
                ae_fn="%ev_aot_fn", ae_sp="%ev_osp", ae_fp="%ev_ofp",
                ae_m="%ev_om", ae_dpc="%ev_dpc", ae_mc="null",
            )
            cold_blocks.append("ev_rel_p1:")
            emit_reload_and_dispatch(cold_blocks, tg_top, "ev_rel_p1", 0)
        else:
            emit_reload_and_dispatch(cold_blocks, tg_top, "cold_events", 0)

    if m_cold_return.emit_header(cold_blocks):
        pip, psp, pfp = cold_ptrs(cold_blocks, "%cr_ip", "%cr_sp", "%cr_fpb")
        cold_blocks.append(
            f"  call void @llvmir_rt_return(ptr %vm, ptr {pip}, ptr {psp}, ptr {pfp}, i64 %cr_m, i64 %cr_val, i32 %cr_is_caller)"
        )
        emit_reload_and_dispatch(cold_blocks, tg_top, "cold_return", 0)

    if m_cold_send_miss.emit_header(cold_blocks):
        pip, psp, pfp = cold_ptrs(cold_blocks, "%sm_ip", "%sm_sp", "%sm_fpb")
        cold_blocks.append(
            f"  call void @llvmir_rt_send_miss(ptr %vm, ptr {pip}, ptr {psp}, ptr {pfp}, i64 %sm_m, i64 %sm_sel, i32 %sm_tag, i32 %sm_nargs)"
        )
        if aot:
            cold_blocks.extend([
                "  %sm_aot_p = getelementptr inbounds i8, ptr %vm, i64 296",
                "  %sm_aot_fn = load ptr, ptr %sm_aot_p, align 8",
                "  %sm_has_aot = icmp ne ptr %sm_aot_fn, null",
                "  br i1 %sm_has_aot, label %sm_call_aot, label %sm_rel_p1, !prof !1",
                "sm_call_aot:",
                "  store ptr null, ptr %sm_aot_p, align 8",
                f"  %sm_osp_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}",
                "  %sm_osp = load ptr, ptr %sm_osp_p, align 8",
                f"  %sm_ofp_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}",
                "  %sm_ofp = load ptr, ptr %sm_ofp_p, align 8",
                f"  %sm_om_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}",
                "  %sm_om = load i64, ptr %sm_om_p, align 8",
            ])
            m_cold_aot_enter.branch_from(
                cold_blocks, "sm_call_aot",
                ae_fn="%sm_aot_fn", ae_sp="%sm_osp", ae_fp="%sm_ofp",
                ae_m="%sm_om", ae_dpc="0", ae_mc="null",
            )
            cold_blocks.append("sm_rel_p1:")
            emit_reload_and_dispatch(cold_blocks, tg_top, "sm_rel_p1", 0)
        else:
            emit_reload_and_dispatch(cold_blocks, tg_top, "cold_send_miss", 0)

    if aot and m_cold_aot_enter.emit_header(cold_blocks):
        cold_blocks.extend([
            "  %ae_ok = call i32 @llvmir_rt_wasm_aot_enter(ptr %vm, ptr %ae_fn, ptr %ae_sp, ptr %ae_fp, i64 %ae_m, i32 %ae_dpc, ptr %ae_mc)",
            "  %ae_is1 = icmp ne i32 %ae_ok, 0",
            "  br i1 %ae_is1, label %ae_ret_s1, label %ae_ret_s0, !prof !0",
            "ae_ret_s1:",
        ])
        emit_reload_and_dispatch(cold_blocks, tg_top, "ae_ret_s1", 1)
        cold_blocks.append("ae_ret_s0:")
        emit_reload_and_dispatch(cold_blocks, tg_top, "ae_ret_s0", 0)

    if m_cold_call_prim.emit_header(cold_blocks):
        pip, psp, pfp = cold_ptrs(cold_blocks, "%cp_ip", "%cp_sp", "%cp_fpb")
        pmc = addr_to_ptr(cold_blocks, tg_top, "%cp_mc", 0)
        cold_blocks.append(
            f"  call void @llvmir_rt_call_prim(ptr %vm, ptr {pip}, ptr {psp}, ptr {pfp}, i64 %cp_m, ptr {pmc}, i32 %cp_nargs)"
        )
        emit_reload_and_dispatch(cold_blocks, tg_top, "cold_call_prim", 0)

    if m_cold_exec_method.emit_header(cold_blocks):
        pip, psp, pfp = cold_ptrs(cold_blocks, "%em_ip", "%em_sp", "%em_fpb")
        pmc = addr_to_ptr(cold_blocks, tg_top, "%em_mc", 0)
        cold_blocks.append(
            f"  call void @llvmir_rt_exec_method(ptr %vm, ptr {pip}, ptr {psp}, ptr {pfp}, i64 %em_m, ptr {pmc}, i32 %em_nargs)"
        )
        emit_reload_and_dispatch(cold_blocks, tg_top, "cold_exec_method", 0)

    # -----------------------------------------------------------------
    # Assemble Entry + Dispatch Loop Header + Switch + All Blocks
    # -----------------------------------------------------------------
    entry_lines: List[str] = ["entry:"]
    ip0_a = ptr_to_addr(entry_lines, tg_top, "%ip0")
    sp0_a = ptr_to_addr(entry_lines, tg_top, "%sp0")
    fp0_a = ptr_to_addr(entry_lines, tg_top, "%fp0")
    fpb0_a = addr_add_const(entry_lines, tg_top, fp0_a, -FP_BIAS)
    emit_load_vm(entry_lines, tg_top, "i64", OFF_NIL, "%vm_nil")
    emit_load_vm(entry_lines, tg_top, "i64", OFF_TRUE, "%vm_true")
    emit_load_vm(entry_lines, tg_top, "i64", OFF_FALSE, "%vm_false")
    emit_load_vm_addr(entry_lines, tg_top, OFF_MC, "%vm_mc")
    emit_load_vm_addr(entry_lines, tg_top, OFF_STACK_LIM_P, "%vm_limp")
    bc0_8 = addr_ld(entry_lines, tg_top, "i8", ip0_a, 0, 1)
    entry_lines.append(f"  %bc0 = zext i8 {bc0_8} to i32")
    entry_lines.append('  %bc0_k = call i32 asm "", "=r,0"(i32 %bc0)')
    m_dispatch.edges.insert(
        0,
        (
            "entry",
            {
                "ip": ip0_a,
                "sp": sp0_a,
                "fpb": fpb0_a,
                "tos": "0",
                "method": "%method0",
                "bc": "%bc0_k",
            },
        ),
    )
    entry_lines.append("  br label %dispatch")

    dispatch_lines: List[str] = []
    m_dispatch.emit_header(dispatch_lines)
    dispatch_lines.append("  switch i32 %bc, label %dispatch_default [")
    for case_val, lbl in switch_cases:
        dispatch_lines.append(f"    i32 {case_val}, label %{lbl}")
    dispatch_lines.append("  ]")

    module_out: List[str] = [
        "; Generated by src/llvmir/tools/lower_pass1_wasm.py from canonical.ll",
        f"; Phase 6: Unified LLVM IR Pass 1 WebAssembly br_table + TOS=0/1 interpreter (address32={address32})",
        f'target datalayout = "{target_datalayout}"',
        f'target triple = "{target_triple}"',
        "",
        "@ioHeartbeatPollCountdown = external global i32, align 4",
        "",
        "declare void @llvmir_rt_generic(ptr, ptr, ptr, ptr, i64) cold noinline",
        "declare void @llvmir_rt_send_miss(ptr, ptr, ptr, ptr, i64, i64, i32, i32) cold noinline",
        "declare void @llvmir_rt_exec_method(ptr, ptr, ptr, ptr, i64, ptr, i32) cold noinline",
        "declare void @llvmir_rt_call_prim(ptr, ptr, ptr, ptr, i64, ptr, i32) cold noinline",
        "declare void @llvmir_rt_overflow(ptr, ptr, ptr, ptr, i64) cold noinline",
        "declare void @llvmir_rt_events(ptr, ptr, ptr, ptr, i64) cold noinline",
        "declare void @llvmir_rt_return(ptr, ptr, ptr, ptr, i64, i64, i32) cold noinline",
        "declare i32  @llvmir_rt_arith_mixed(ptr, ptr, ptr, ptr, i64) cold noinline",
        "declare void @llvmir_rt_float_box(ptr, ptr, ptr, ptr, i64, double) cold noinline",
        "declare void @llvmir_rt_marry_this_context(ptr, ptr, ptr, ptr, i64) cold noinline",
        "declare void @llvmir_rt_marry_for_closure(ptr, ptr, ptr, ptr, i64, i32) cold noinline",
        "declare void @llvmir_rt_context_ivar(ptr, ptr, ptr, ptr, i64, i32) cold noinline",
        "",
    ]
    for decl in llvm_decls:
        module_out.append(decl)
    module_out.extend([
        "",
        "; Note: @llvmir_trampoline_run exits via longjmp/Emscripten SJLJ (never mark nounwind/noreturn).",
    ])
    if aot:
        module_out.extend([
            "declare i32 @llvmir_rt_wasm_aot_enter(ptr, ptr, ptr, ptr, i64, i32, ptr) cold noinline",
            "",
        ])
    module_out.extend([
        "define i64 @llvmir_trampoline_run(ptr %vm, ptr %ip0, ptr %sp0, ptr %fp0, i64 %tos0, i64 %method0) {",
    ])
    module_out.extend(entry_lines)
    module_out.extend(dispatch_lines)
    module_out.extend(handler_blocks)
    module_out.extend(shared_blocks)
    module_out.extend(cold_blocks)
    module_out.extend([
        "}",
        "",
        '!0 = !{!"branch_weights", i32 2000, i32 1}',
        '!1 = !{!"branch_weights", i32 1, i32 2000}',
        "",
    ])
    return "\n".join(module_out)


def main() -> None:
    ap = argparse.ArgumentParser(
        description="Lower canonical.ll to Pass 1 WebAssembly br_table + TOS=0/1 interpreter IR"
    )
    ap.add_argument("canonical_ll", help="Path to canonical.ll")
    ap.add_argument("-o", "--output", required=True, help="Output .ll path")
    ap.add_argument(
        "--address32",
        action="store_true",
        help="Target 32-bit linear memory (MEMORY64=2): native i32 hot address locals",
    )
    ap.add_argument(
        "--aot",
        action="store_true",
        help="Enable Pass 3 Offline Whole-Method AOT dispatch hooks",
    )
    args = ap.parse_args()

    funcs, prof_map, llvm_decls = parse_canonical_ll(args.canonical_ll)
    # Inherit target datalayout & triple from canonical.ll when produced by emcc -m64
    dl, tr = WASM64_DATALAYOUT, WASM64_TRIPLE
    can_dl = None
    can_tr = None
    with open(args.canonical_ll, "r", encoding="utf-8") as cf:
        for ln in cf:
            if ln.startswith('target datalayout = "'):
                can_dl = ln.split('"', 2)[1]
            elif ln.startswith('target triple = "'):
                can_tr = ln.split('"', 2)[1]
            elif ln.startswith("define "):
                break
    if can_dl and can_tr and "wasm64" in can_tr.lower():
        dl, tr = can_dl, can_tr
    ir = emit_wasm_interpreter(
        funcs,
        prof_map,
        llvm_decls,
        address32=args.address32,
        aot=args.aot,
        target_datalayout=dl,
        target_triple=tr,
    )
    with open(args.output, "w", encoding="utf-8") as f:
        f.write(ir)


if __name__ == "__main__":
    main()
