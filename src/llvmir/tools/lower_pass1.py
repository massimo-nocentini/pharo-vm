#!/usr/bin/env python3
"""lower_pass1.py - Pass 1 of the Unified LLVM IR Instruction Representation
                    for Pharo's native Spur64 StackInterpreter.

Lowers canonical.ll (compiled from src/llvmir/src/bytecodes.c via clang -emit-llvm)
into a native x86-64 `ghccc + musttail` threaded interpreter with:
  - 6 VM registers permanently pinned in callee-free ghccc regs:
      %vm     (r13) -> LLVMIRHotState*
      %ip     (rbp) -> current bytecode pointer
      %sp     (r12) -> StackPage expression stack pointer (grows down)
      %fp     (rbx) -> StackPage frame pointer
      %tos    (r14) -> top-of-stack register cache (State 1)
      %method (rsi) -> current CompiledMethod / CompiledBlock oop
  - Dual 256-entry dispatch tables (@vm_dispatch_s0, @vm_dispatch_s1)
  - CFG-aware per-block abstract stack state propagation with automatic phi insertion
  - Zero C calls in hot handlers: every cold path tail-calls a shared ghccc thunk
  - Shared ghccc fast send / closure / compare-branch helpers for compact L1 I-cache

Usage:
    python3 src/llvmir/tools/lower_pass1.py canonical.ll -o interp_pass1.ll
"""
import argparse
import re
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Set, Tuple

# =========================================================================
# SistaV1 Opcode Dispatch Map (256 opcodes -> (canonical_fn, slot_imm))
# Unmapped opcodes automatically route to @llvmir_thunk_generic_s{0,1}.
# =========================================================================
def build_opcode_table() -> Dict[int, Tuple[str, int]]:
    t: Dict[int, Tuple[str, int]] = {}
    for i in range(16):
        t[i] = ("bc_push_ivar", i)
    for i in range(16):
        t[16 + i] = ("bc_push_lit_var", i)
    for i in range(32):
        t[32 + i] = ("bc_push_lit", i)
    for i in range(12):
        t[64 + i] = ("bc_push_temp", i)
    t[76] = ("bc_push_rcvr", 0)
    t[77] = ("bc_push_true", 0)
    t[78] = ("bc_push_false", 0)
    t[79] = ("bc_push_nil", 0)
    t[80] = ("bc_push_zero", 0)
    t[81] = ("bc_push_one", 0)
    t[82] = ("bc_push_this_context", 0)
    t[83] = ("bc_dup", 0)

    t[88] = ("bc_return_rcvr", 0)
    t[89] = ("bc_return_true", 0)
    t[90] = ("bc_return_false", 0)
    t[91] = ("bc_return_nil", 0)
    t[92] = ("bc_return_top", 0)
    t[93] = ("bc_return_nil_block", 0)
    t[94] = ("bc_return_top_block", 0)
    t[95] = ("bc_ext_nop", 0)

    t[96] = ("bc_send_add", 0)
    t[97] = ("bc_send_sub", 0)
    t[98] = ("bc_send_lt", 0)
    t[99] = ("bc_send_gt", 0)
    t[100] = ("bc_send_le", 0)
    t[101] = ("bc_send_ge", 0)
    t[102] = ("bc_send_eq", 0)
    t[103] = ("bc_send_ne", 0)
    t[104] = ("bc_send_mul", 0)
    t[105] = ("bc_send_div", 0)
    t[106] = ("bc_send_mod", 0)
    t[107] = ("bc_send_special", 107 - 96)
    t[108] = ("bc_send_bitshift", 0)
    t[109] = ("bc_send_intdiv", 0)
    t[110] = ("bc_send_bitand", 0)
    t[111] = ("bc_send_bitor", 0)
    t[112] = ("bc_send_at", 0)
    t[113] = ("bc_send_at_put", 0)
    t[114] = ("bc_send_size", 0)
    for op in (115, 116, 117, 123, 124, 125, 126, 127):
        t[op] = ("bc_send_special", op - 96)
    t[118] = ("bc_send_identical", 0)
    t[119] = ("bc_send_class", 0)
    t[120] = ("bc_send_not_identical", 0)
    t[121] = ("bc_send_value_0", 0)
    t[122] = ("bc_send_value_1", 0)

    for i in range(16):
        t[128 + i] = ("bc_send_lit_0", i)
        t[144 + i] = ("bc_send_lit_1", i)
        t[160 + i] = ("bc_send_lit_2", i)

    for i in range(8):
        t[176 + i] = ("bc_jump_short", i)
        t[184 + i] = ("bc_jump_true_short", i)
        t[192 + i] = ("bc_jump_false_short", i)
        t[200 + i] = ("bc_pop_store_ivar", i)
        t[208 + i] = ("bc_pop_store_temp", i)
    t[216] = ("bc_pop", 0)

    t[225] = ("bc_extb_jump", 0)
    t[226] = ("bc_push_ivar_u8", 0)
    t[227] = ("bc_push_lit_var_u8", 0)
    t[228] = ("bc_push_lit_u8", 0)
    t[229] = ("bc_push_temp_u8", 0)
    t[231] = ("bc_push_new_array", 0)
    t[232] = ("bc_push_int_u8", 0)
    t[233] = ("bc_push_char_u8", 0)
    t[234] = ("bc_send_ext", 0)
    t[235] = ("bc_send_super_ext", 0)
    t[237] = ("bc_jump_u8", 0)
    t[238] = ("bc_jump_true_u8", 0)
    t[239] = ("bc_jump_false_u8", 0)
    t[240] = ("bc_pop_store_ivar_u8", 0)
    t[242] = ("bc_pop_store_temp_u8", 0)
    t[243] = ("bc_store_ivar_u8", 0)
    t[245] = ("bc_store_temp_u8", 0)
    t[249] = ("bc_push_full_closure", 0)
    t[251] = ("bc_push_remote_temp", 0)
    t[252] = ("bc_store_remote_temp", 0)
    t[253] = ("bc_pop_store_remote_temp", 0)
    return t


OPCODE_TABLE = build_opcode_table()

# =========================================================================
# LLVMIRHotState byte offsets (must match spur64_types.h & runtime_bridge.inc)
# =========================================================================
OFF_NIL          = 0
OFF_TRUE         = 8
OFF_FALSE        = 16
OFF_MC           = 24
OFF_AC           = 32
OFF_STACK_LIM_P  = 40
OFF_HIDDEN_ROOTS = 48
OFF_SPL_SELS     = 56
OFF_FREE_START_P = 64
OFF_SCAV_THR_P   = 72
OFF_ARGC_P       = 80
OFF_SPACE_MASK   = 88
OFF_OLD_MASK     = 96
OFF_NEW_MASK     = 104
OFF_NEW_START    = 112
OFF_PERM_START   = 120
OFF_PRIM_FCL     = 128
OFF_PRIM_CLASS   = 136
OFF_PRIM_IDENT   = 144
OFF_PRIM_NEW     = 152
OFF_PRIM_AT      = 160
OFF_PRIM_SAT     = 168
OFF_PRIM_ATPUT   = 176
OFF_PRIM_SATPUT  = 184
OFF_OUT_IP       = 192
OFF_OUT_SP       = 200
OFF_OUT_FP       = 208
OFF_OUT_METHOD   = 216
OFF_OUT_TOS      = 224
# Pass 2 Copy-and-Patch JIT fields (only emitted when --jit is passed)
OFF_RETMAP       = 232
OFF_JIT_MTBL     = 240
OFF_JIT_SCR0     = 248
OFF_JIT_SCR1     = 256
OFF_JIT_OUTENT   = 264
OFF_BLK_CNTS     = 272
OFF_JIT_BASERSP  = 280
OFF_JIT_BASELR   = 288

TERMINATING_INTRINSICS = {
    "vm_dispatch_next",
    "vm_branch_rel",
    "vm_branch_back_rel",
    "vm_branch_if_true",
    "vm_branch_if_false",
    "vm_cmp_branch_or_push",
    "vm_send_selector",
    "vm_send_super",
    "vm_send_closure_value",
    "vm_return_method",
    "vm_return_block",
    "vm_cold_generic",
    "vm_cold_arith_mixed",
    "vm_cold_float_box",
    "vm_cold_marry_this_context",
    "vm_cold_marry_for_closure",
    "vm_cold_context_ivar",
}

# =========================================================================
# Canonical LLVM IR Parser
# =========================================================================
@dataclass
class BasicBlock:
    label: str
    lines: List[str] = field(default_factory=list)


@dataclass
class CanonicalFunc:
    name: str
    blocks: List[BasicBlock]


DEFINE_RE = re.compile(r"^define\s+.*@([a-zA-Z0-9_]+)\([^)]*\)[^{]*\{")
LABEL_RE = re.compile(r"^([a-zA-Z0-9_.]+):(?:\s*;.*)?$")
PROF_DEF_RE = re.compile(
    r'^!(\d+)\s*=\s*!\{!"branch_weights",\s*(?:!"expected",\s*)?i32\s+(-?\d+),\s*i32\s+(-?\d+)\}'
)
LLVM_DECL_RE = re.compile(r"^(declare\s+.*@llvm\.[a-zA-Z0-9_.]+\([^)]*\))")

CALL_RET_RE = re.compile(
    r"^\s*(%[a-zA-Z0-9_.]+)\s*=\s*(?:(?:tail|musttail)\s+)?call\s+(?:[a-z]+\s+)*(\S+)\s+@(vm_[a-zA-Z0-9_]+)\(([^)]*)\)"
)
CALL_VOID_RE = re.compile(
    r"^\s*(?:(?:tail|musttail)\s+)?call\s+(?:[a-z]+\s+)*void\s+@(vm_[a-zA-Z0-9_]+)\(([^)]*)\)"
)
BR_UNCOND_RE = re.compile(r"^\s*br\s+label\s+%([a-zA-Z0-9_.]+)")
BR_COND_RE = re.compile(
    r"^\s*br\s+i1\s+\S+,\s*label\s+%([a-zA-Z0-9_.]+),\s*label\s+%([a-zA-Z0-9_.]+)"
)
SWITCH_RE = re.compile(r"label\s+%([a-zA-Z0-9_.]+)")


def parse_canonical_ll(path: str) -> Tuple[Dict[str, CanonicalFunc], Dict[str, str], List[str]]:
    text = open(path, "r", encoding="utf-8").read()
    lines = text.splitlines()
    funcs: Dict[str, CanonicalFunc] = {}
    prof_map: Dict[str, str] = {}
    llvm_decls: List[str] = []
    seen_decls: Set[str] = set()

    i = 0
    while i < len(lines):
        ln = lines[i]
        mp = PROF_DEF_RE.match(ln)
        if mp:
            mid = mp.group(1)
            w1 = int(mp.group(2)) & 0xFFFFFFFF
            w2 = int(mp.group(3)) & 0xFFFFFFFF
            prof_map[f"!{mid}"] = "!0" if w1 >= w2 else "!1"
            i += 1
            continue
        md = LLVM_DECL_RE.match(ln)
        if md:
            decl = md.group(1)
            if decl not in seen_decls:
                seen_decls.add(decl)
                llvm_decls.append(decl)
            i += 1
            continue
        m = DEFINE_RE.match(ln)
        if m:
            fname = m.group(1)
            i += 1
            blocks: List[BasicBlock] = []
            cur = BasicBlock("0")
            while i < len(lines) and lines[i].strip() != "}":
                raw = lines[i]
                s = raw.strip()
                if not s or s.startswith(";"):
                    i += 1
                    continue
                ml = LABEL_RE.match(raw)
                if ml:
                    if cur.lines or blocks:
                        blocks.append(cur)
                    cur = BasicBlock(ml.group(1))
                else:
                    cur.lines.append(raw)
                i += 1
            blocks.append(cur)
            funcs[fname] = CanonicalFunc(fname, blocks)
        i += 1

    return funcs, prof_map, llvm_decls


def parse_args(arg_str: str) -> List[str]:
    if not arg_str.strip():
        return []
    out = []
    for part in arg_str.split(","):
        toks = part.strip().split()
        out.append(toks[-1])
    return out


def clean_ir_line(line: str, prefix: str, prof_map: Dict[str, str]) -> str:
    # Strip trailing comments
    if ";" in line:
        line = line.split(";", 1)[0].rstrip()
    # Remap !prof metadata, drop !llvm.loop / !tbaa / !dbg / attribute group #N
    def repl_prof(m):
        return f", !prof {prof_map.get(m.group(1), '!0')}"
    line = re.sub(r",\s*!prof\s+(![0-9]+)", repl_prof, line)
    line = re.sub(r",\s*!(?:llvm\.loop|tbaa|dbg|range|alias\.scope|noalias)\s+![0-9]+", "", line)
    line = re.sub(r"\s+#\d+\s*$", "", line)
    # Rename all local SSA identifiers and label refs `%name` -> `%{prefix}name`
    line = re.sub(r"%([a-zA-Z0-9_.]+)", lambda m: f"%{prefix}{m.group(1)}", line)
    return line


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


# =========================================================================
# Small helper emitters (LLVM IR)
# =========================================================================
def emit_load_vm_field(out: List[str], tg: TempGen, ty: str, off: int, dst: Optional[str] = None) -> str:
    p = tg.next("vmp")
    r = dst or tg.next("vmv")
    out.append(f"  {p} = getelementptr inbounds i8, ptr %vm, i64 {off}")
    out.append(f"  {r} = load {ty}, ptr {p}, align 8")
    return r


def emit_dispatch(
    out: List[str],
    tg: TempGen,
    ip_var: str,
    sp_var: str,
    fp_var: str,
    tos_var: str,
    m_var: str,
    out_tos: int,
) -> None:
    tbl = "@vm_dispatch_s1" if out_tos == 1 else "@vm_dispatch_s0"
    b = tg.next("bc")
    b64 = tg.next("bcidx")
    slot = tg.next("slot")
    fn = tg.next("fn")
    res = tg.next("res")
    out.append(f"  {b} = load i8, ptr {ip_var}, align 1")
    out.append(f"  {b64} = zext i8 {b} to i64")
    out.append(f"  {slot} = getelementptr inbounds [256 x ptr], ptr {tbl}, i64 0, i64 {b64}")
    out.append(f"  {fn} = load ptr, ptr {slot}, align 8")
    tos_arg = tos_var if out_tos == 1 else "poison"
    out.append(
        f"  {res} = musttail call ghccc i64 {fn}(ptr %vm, ptr {ip_var}, ptr {sp_var}, ptr {fp_var}, i64 {tos_arg}, i64 {m_var})"
    )
    out.append(f"  ret i64 {res}")


def emit_tail_call(
    out: List[str],
    tg: TempGen,
    target: str,
    ip_var: str,
    sp_var: str,
    fp_var: str,
    tos_var: str,
    m_var: str,
) -> None:
    res = tg.next("tc")
    out.append(
        f"  {res} = musttail call ghccc i64 {target}(ptr %vm, ptr {ip_var}, ptr {sp_var}, ptr {fp_var}, i64 {tos_var}, i64 {m_var})"
    )
    out.append(f"  ret i64 {res}")


# =========================================================================
# CFG-Aware Lowering of One Canonical Bytecode Function
# =========================================================================
def get_block_successors(lines: List[str]) -> Tuple[bool, List[str]]:
    """Scan a canonical block to see if it ends with a terminating intrinsic,
    or find its CFG successor labels."""
    for raw in lines:
        m_ret = CALL_RET_RE.match(raw)
        if m_ret and m_ret.group(3) in TERMINATING_INTRINSICS:
            return True, []
        m_void = CALL_VOID_RE.match(raw)
        if m_void and m_void.group(1) in TERMINATING_INTRINSICS:
            return True, []
    # Check terminator instruction
    last = lines[-1].strip() if lines else ""
    mc = BR_COND_RE.match(last)
    if mc:
        return False, [mc.group(1), mc.group(2)]
    mu = BR_UNCOND_RE.match(last)
    if mu:
        return False, [mu.group(1)]
    if any(ln.lstrip().startswith("switch ") for ln in lines):
        return False, SWITCH_RE.findall("\n".join(lines))
    return False, []


def simulate_block_tos(lines: List[str], in_has_tos: bool) -> bool:
    """Compute the outgoing `has_tos` boolean after executing a block's stack ops."""
    has_tos = in_has_tos
    for raw in lines:
        m_ret = CALL_RET_RE.match(raw)
        if m_ret:
            name = m_ret.group(3)
            if name in TERMINATING_INTRINSICS:
                return has_tos
            if name == "vm_stack_pop":
                has_tos = False
            continue
        m_void = CALL_VOID_RE.match(raw)
        if m_void:
            name = m_void.group(1)
            if name == "vm_stack_push" or name == "vm_stack_replace_top":
                has_tos = True
            elif name in ("vm_stack_drop", "vm_stack_drop_dyn", "vm_stack_flush"):
                has_tos = False
    return has_tos


def lower_handler(
    fn_name: str,
    cf: CanonicalFunc,
    prof_map: Dict[str, str],
    in_tos: int,
    imm_val: int,
    opcode: int,
    jit: bool = False,
) -> str:
    prefix = f"h_{opcode}_s{in_tos}_"
    tg = TempGen(prefix)

    block_map: Dict[str, BasicBlock] = {b.label: b for b in cf.blocks}
    entry_lbl = cf.blocks[0].label

    # Pass A: Reachability + CFG predecessors + entry has_tos per block
    reachable: Set[str] = set()
    block_in_tos: Dict[str, bool] = {entry_lbl: (in_tos == 1)}
    succs_map: Dict[str, List[str]] = {}
    preds_map: Dict[str, List[str]] = {b.label: [] for b in cf.blocks}

    worklist = [entry_lbl]
    while worklist:
        lbl = worklist.pop(0)
        if lbl in reachable:
            continue
        reachable.add(lbl)
        b = block_map[lbl]
        is_term, succs = get_block_successors(b.lines)
        succs_map[lbl] = succs
        out_tos = simulate_block_tos(b.lines, block_in_tos[lbl])
        for s in succs:
            if lbl not in preds_map[s]:
                preds_map[s].append(lbl)
            if s not in block_in_tos:
                block_in_tos[s] = out_tos
            else:
                assert block_in_tos[s] == out_tos, (
                    f"{fn_name}: inconsistent TOS state at block {s}: {block_in_tos[s]} vs {out_tos}"
                )
            if s not in reachable:
                worklist.append(s)

    # Emit blocks in canonical order (RPO from Clang -O2)
    ordered_blocks = [b for b in cf.blocks if b.label in reachable]

    # Pre-allocate phi SSA names for join blocks that have >1 predecessor
    # We'll patch phi incoming values & exit labels once all blocks are lowered.
    block_exit_state: Dict[str, Tuple[str, str, bool, str]] = {}  # lbl -> (sp, tos, has_tos, exit_ir_lbl)
    block_sp_phi: Dict[str, str] = {}
    block_tos_phi: Dict[str, str] = {}

    emitted_blocks: List[Tuple[str, List[str]]] = []  # (orig_lbl, lines)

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
            # Join block or loop header: reserve phi placeholders to patch after all blocks emit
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

        def emit_temp_addr(idx_expr: str, is_const_idx: Optional[int]) -> str:
            nonlocal cur_exit_lbl
            # numArgs = *(uint8_t*)(fp - 24 + 1) = *(uint8_t*)(fp - 23)
            p_na = tg.next("pna")
            na8 = tg.next("na8")
            na32 = tg.next("na32")
            b_lines.append(f"  {p_na} = getelementptr inbounds i8, ptr %fp, i64 -23")
            b_lines.append(f"  {na8} = load i8, ptr {p_na}, align 1")
            b_lines.append(f"  {na32} = zext i8 {na8} to i32")
            idx_val = str(is_const_idx) if is_const_idx is not None else idx_expr
            is_arg = tg.next("isarg")
            na64 = tg.next("na64")
            idx64 = tg.next("i64")
            diff = tg.next("diff")
            diff8 = tg.next("diff8")
            off_arg = tg.next("offa")
            off_tmp = tg.next("offt")
            off_sel = tg.next("offs")
            addr = tg.next("taddr")
            # if idx < na: fp + 8 + (na - idx)*8  else: fp - 40 + (na - idx)*8
            b_lines.append(f"  {is_arg} = icmp ult i32 {idx_val}, {na32}")
            b_lines.append(f"  {na64} = zext i32 {na32} to i64")
            if is_const_idx is not None:
                b_lines.append(f"  {diff} = sub i64 {na64}, {is_const_idx}")
            else:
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
                    b_lines.append(f"  {dst} = add i32 {imm_val}, 0")
                elif name == "vm_imm_u8":
                    p = tg.next("ip")
                    bv = tg.next("b")
                    b_lines.append(f"  {p} = getelementptr inbounds i8, ptr %ip, i64 {args[0]}")
                    b_lines.append(f"  {bv} = load i8, ptr {p}, align 1")
                    b_lines.append(f"  {dst} = zext i8 {bv} to i32")
                elif name == "vm_imm_i8":
                    p = tg.next("ip")
                    bv = tg.next("b")
                    b_lines.append(f"  {p} = getelementptr inbounds i8, ptr %ip, i64 {args[0]}")
                    b_lines.append(f"  {bv} = load i8, ptr {p}, align 1")
                    b_lines.append(f"  {dst} = sext i8 {bv} to i32")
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
                    assert not has_tos, f"{fn_name}: vm_stack_peek_dyn requires flushed stack"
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
                elif name == "vm_get_temp":
                    cval = int(args[0]) if args[0].isdigit() else None
                    addr = emit_temp_addr(args[0], cval)
                    b_lines.append(f"  {dst} = load i64, ptr {addr}, align 8")
                elif name == "vm_get_temp_dyn":
                    addr = emit_temp_addr(args[0], None)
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
                    # atCache base + (((rcvr >> 1) & 0xFC) * 8) + (is_put ? 256*8 : 0)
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
                    # (!((v) & 7) && (r >= permSpaceStart || ((r & spaceMask) == oldMask && (v & spaceMask) == newMask && v >= newStart && !(h & (1<<29)))))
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
                    if has_tos:
                        p1 = tg.next("fip")
                        nb = tg.next("fnb")
                        eq = tg.next("feq")
                        b_lines.append(f"  {p1} = getelementptr inbounds i8, ptr %ip, i64 1")
                        b_lines.append(f"  {nb} = load i8, ptr {p1}, align 1")
                        b_lines.append(f"  {eq} = icmp eq i8 {nb}, 96")
                        b_lines.append(f"  {dst} = zext i1 {eq} to i32")
                    else:
                        b_lines.append(f"  {dst} = add i32 0, 0")

                # ----- Terminating intrinsics -----
                elif name == "vm_dispatch_next":
                    blen_v = args[0]
                    if blen_v.startswith("%"):
                        blen64 = tg.next("bl64")
                        b_lines.append(f"  {blen64} = zext i32 {blen_v} to i64")
                        blen_v = blen64
                    ip_next = tg.next("ipn")
                    b_lines.append(f"  {ip_next} = getelementptr inbounds i8, ptr %ip, i64 {blen_v}")
                    emit_dispatch(b_lines, tg, ip_next, cur_sp, "%fp", cur_tos, "%method", 1 if has_tos else 0)
                    terminated = True
                elif name == "vm_branch_rel":
                    d64 = tg.next("d64")
                    step = tg.next("step")
                    ip_next = tg.next("ipn")
                    b_lines.append(f"  {d64} = sext i32 {args[0]} to i64")
                    b_lines.append(f"  {step} = add i64 {d64}, {args[1]}")
                    b_lines.append(f"  {ip_next} = getelementptr inbounds i8, ptr %ip, i64 {step}")
                    emit_dispatch(b_lines, tg, ip_next, cur_sp, "%fp", cur_tos, "%method", 1 if has_tos else 0)
                    terminated = True
                elif name == "vm_branch_back_rel":
                    d64 = tg.next("d64")
                    step = tg.next("step")
                    ip_next = tg.next("ipn")
                    lim_p = emit_load_vm_field(b_lines, tg, "ptr", OFF_STACK_LIM_P)
                    lim = tg.next("lim")
                    hit_ev = tg.next("hev")
                    l_ev = tg.label("ev")
                    l_go = tg.label("go")
                    b_lines.append(f"  {d64} = sext i32 {args[0]} to i64")
                    b_lines.append(f"  {step} = add i64 {d64}, {args[1]}")
                    b_lines.append(f"  {ip_next} = getelementptr inbounds i8, ptr %ip, i64 {step}")
                    b_lines.append(f"  {lim} = load volatile ptr, ptr {lim_p}, align 8")
                    b_lines.append(f"  {hit_ev} = icmp ult ptr {cur_sp}, {lim}")
                    b_lines.append(f"  br i1 {hit_ev}, label %{l_ev}, label %{l_go}, !prof !1")
                    b_lines.append(f"{l_ev}:")
                    if has_tos:
                        sp_fl = tg.next("spfl")
                        b_lines.append(f"  {sp_fl} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
                        b_lines.append(f"  store i64 {cur_tos}, ptr {sp_fl}, align 8")
                        emit_tail_call(b_lines, tg, "@llvmir_thunk_events", ip_next, sp_fl, "%fp", "0", "%method")
                    else:
                        emit_tail_call(b_lines, tg, "@llvmir_thunk_events", ip_next, cur_sp, "%fp", "0", "%method")
                    b_lines.append(f"{l_go}:")
                    emit_dispatch(b_lines, tg, ip_next, cur_sp, "%fp", cur_tos, "%method", 1 if has_tos else 0)
                    terminated = True
                elif name in ("vm_branch_if_true", "vm_branch_if_false"):
                    cond, delta, blen = args[0], args[1], args[2]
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
                    # Taken branch: drop 1, advance ip by blen + delta, dispatch S0
                    b_lines.append(f"{l_take}:")
                    sp_after = cur_sp
                    if not has_tos:
                        sp_after = tg.next("spdrop")
                        b_lines.append(f"  {sp_after} = getelementptr inbounds i64, ptr {cur_sp}, i64 1")
                    d64 = tg.next("d64")
                    step = tg.next("step")
                    ip_t = tg.next("ipt")
                    b_lines.append(f"  {d64} = sext i32 {delta} to i64")
                    b_lines.append(f"  {step} = add i64 {d64}, {blen}")
                    b_lines.append(f"  {ip_t} = getelementptr inbounds i8, ptr %ip, i64 {step}")
                    emit_dispatch(b_lines, tg, ip_t, sp_after, "%fp", "0", "%method", 0)
                    # Check other boolean (false/true) vs #mustBeBoolean
                    b_lines.append(f"{l_chk2}:")
                    eq_other = tg.next("eqo")
                    b_lines.append(f"  {eq_other} = icmp eq i64 {cond}, {other_v}")
                    b_lines.append(f"  br i1 {eq_other}, label %{l_fall}, label %{l_mbb}, !prof !0")
                    b_lines.append(f"{l_fall}:")
                    sp_after2 = cur_sp
                    if not has_tos:
                        sp_after2 = tg.next("spdrop2")
                        b_lines.append(f"  {sp_after2} = getelementptr inbounds i64, ptr {cur_sp}, i64 1")
                    ip_f = tg.next("ipf")
                    b_lines.append(f"  {ip_f} = getelementptr inbounds i8, ptr %ip, i64 {blen}")
                    emit_dispatch(b_lines, tg, ip_f, sp_after2, "%fp", "0", "%method", 0)
                    # Non-boolean: stack untouched -> cold generic
                    b_lines.append(f"{l_mbb}:")
                    if has_tos:
                        emit_tail_call(b_lines, tg, "@llvmir_thunk_generic_s1", "%ip", cur_sp, "%fp", cur_tos, "%method")
                    else:
                        emit_tail_call(b_lines, tg, "@llvmir_thunk_generic_s0", "%ip", cur_sp, "%fp", "0", "%method")
                    terminated = True
                elif name == "vm_cmp_branch_or_push":
                    cond32 = args[0]
                    is_t = tg.next("cmpt")
                    l_t = tg.label("ct")
                    l_f = tg.label("cf")
                    b_lines.append(f"  {is_t} = icmp ne i32 {cond32}, 0")
                    b_lines.append(f"  br i1 {is_t}, label %{l_t}, label %{l_f}")
                    b_lines.append(f"{l_t}:")
                    emit_tail_call(b_lines, tg, "@llvmir_cmp_true", "%ip", cur_sp, "%fp", "poison", "%method")
                    b_lines.append(f"{l_f}:")
                    emit_tail_call(b_lines, tg, "@llvmir_cmp_false", "%ip", cur_sp, "%fp", "poison", "%method")
                    terminated = True
                elif name == "vm_send_selector":
                    sel_v, nargs_s, blen_s = args[0], args[1], args[2]
                    emit_flush()
                    caller_ip = "%ip"
                    if blen_s != "1":
                        caller_ip = tg.next("cip")
                        b_lines.append(f"  {caller_ip} = getelementptr inbounds i8, ptr %ip, i64 {int(blen_s) - 1}")
                    if nargs_s in ("0", "1", "2"):
                        emit_tail_call(b_lines, tg, f"@llvmir_send_{nargs_s}", caller_ip, cur_sp, "%fp", sel_v, "%method")
                    else:
                        acp = emit_load_vm_field(b_lines, tg, "ptr", OFF_ARGC_P)
                        na64 = tg.next("na64")
                        b_lines.append(f"  {na64} = zext i32 {nargs_s} to i64")
                        b_lines.append(f"  store i64 {na64}, ptr {acp}, align 8")
                        emit_tail_call(b_lines, tg, "@llvmir_send_dyn", caller_ip, cur_sp, "%fp", sel_v, "%method")
                    terminated = True
                elif name == "vm_send_super":
                    sel_v, sup_tag, nargs_s, blen_s = args[0], args[1], args[2], args[3]
                    emit_flush()
                    caller_ip = "%ip"
                    if blen_s != "1":
                        caller_ip = tg.next("cip")
                        b_lines.append(f"  {caller_ip} = getelementptr inbounds i8, ptr %ip, i64 {int(blen_s) - 1}")
                    acp = emit_load_vm_field(b_lines, tg, "ptr", OFF_ARGC_P)
                    na64 = tg.next("na64")
                    b_lines.append(f"  {na64} = zext i32 {nargs_s} to i64")
                    b_lines.append(f"  store i64 {na64}, ptr {acp}, align 8")
                    # Stash super_tag in vm->out_tos (scratch slot)
                    stp = tg.next("stgp")
                    st64 = tg.next("stg64")
                    b_lines.append(f"  {stp} = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}")
                    b_lines.append(f"  {st64} = zext i32 {sup_tag} to i64")
                    b_lines.append(f"  store i64 {st64}, ptr {stp}, align 8")
                    emit_tail_call(b_lines, tg, "@llvmir_send_super", caller_ip, cur_sp, "%fp", sel_v, "%method")
                    terminated = True
                elif name == "vm_send_closure_value":
                    nargs_s = args[0]
                    emit_flush()
                    emit_tail_call(b_lines, tg, f"@llvmir_closure_{nargs_s}", "%ip", cur_sp, "%fp", "0", "%method")
                    terminated = True
                elif name in ("vm_return_method", "vm_return_block"):
                    ret_val = args[0]
                    is_method_ret = (name == "vm_return_method")
                    flp = tg.next("flp")
                    fl = tg.next("fl")
                    cfpp = tg.next("cfpp")
                    cfp = tg.next("cfp")
                    l_fast = tg.label("rfast")
                    l_slow_blk = tg.label("rsblk")
                    l_slow_base = tg.label("rsbase")
                    b_lines.append(f"  {flp} = getelementptr inbounds i8, ptr %fp, i64 -24")
                    b_lines.append(f"  {fl} = load i32, ptr {flp}, align 4")
                    b_lines.append(f"  {cfp} = load ptr, ptr %fp, align 8")
                    if is_method_ret:
                        is_blk = tg.next("isblk")
                        b_lines.append(f"  {is_blk} = icmp uge i32 {fl}, 16777216")
                        l_chk_base = tg.label("rcbase")
                        b_lines.append(f"  br i1 {is_blk}, label %{l_slow_blk}, label %{l_chk_base}, !prof !1")
                        b_lines.append(f"{l_slow_blk}:")
                        # Flush TOS if State 1 so stackTop matches StackInterpreter before HE_RETURN
                        if has_tos:
                            sp_fl = tg.next("spfl")
                            b_lines.append(f"  {sp_fl} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
                            b_lines.append(f"  store i64 {cur_tos}, ptr {sp_fl}, align 8")
                            emit_tail_call(b_lines, tg, "@llvmir_thunk_return", "%ip", sp_fl, "%fp", ret_val, "%method")
                        else:
                            emit_tail_call(b_lines, tg, "@llvmir_thunk_return", "%ip", cur_sp, "%fp", ret_val, "%method")
                        b_lines.append(f"{l_chk_base}:")
                    is_base = tg.next("isbase")
                    b_lines.append(f"  {is_base} = icmp eq ptr {cfp}, null")
                    b_lines.append(f"  br i1 {is_base}, label %{l_slow_base}, label %{l_fast}, !prof !1")
                    b_lines.append(f"{l_slow_base}:")
                    if has_tos:
                        sp_fl2 = tg.next("spfl2")
                        b_lines.append(f"  {sp_fl2} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
                        b_lines.append(f"  store i64 {cur_tos}, ptr {sp_fl2}, align 8")
                        emit_tail_call(b_lines, tg, "@llvmir_thunk_caller_return", "%ip", sp_fl2, "%fp", ret_val, "%method")
                    else:
                        emit_tail_call(b_lines, tg, "@llvmir_thunk_caller_return", "%ip", cur_sp, "%fp", ret_val, "%method")
                    b_lines.append(f"{l_fast}:")
                    # Fast StackPage return:
                    #   new_sp = fp + ((fl >> 8) & 255) * 8 + 24
                    #   new_ip = *(fp + 8) + 1
                    #   new_method = *(cfp - 8)
                    #   dispatch State 1 with tos = ret_val
                    sh = tg.next("sh")
                    na = tg.next("na")
                    na64 = tg.next("na64")
                    na8 = tg.next("na8")
                    sp_off = tg.next("spoff")
                    new_sp = tg.next("nsp")
                    cipp = tg.next("cipp")
                    cip = tg.next("cip")
                    new_ip = tg.next("nip")
                    cmp_ = tg.next("cmp")
                    new_m = tg.next("nm")
                    b_lines.append(f"  {sh} = lshr i32 {fl}, 8")
                    b_lines.append(f"  {na} = and i32 {sh}, 255")
                    b_lines.append(f"  {na64} = zext i32 {na} to i64")
                    b_lines.append(f"  {na8} = shl i64 {na64}, 3")
                    b_lines.append(f"  {sp_off} = add i64 {na8}, 24")
                    b_lines.append(f"  {new_sp} = getelementptr inbounds i8, ptr %fp, i64 {sp_off}")
                    b_lines.append(f"  {cipp} = getelementptr inbounds i8, ptr %fp, i64 8")
                    b_lines.append(f"  {cip} = load ptr, ptr {cipp}, align 8")
                    b_lines.append(f"  {new_ip} = getelementptr inbounds i8, ptr {cip}, i64 1")
                    b_lines.append(f"  {cmp_} = getelementptr inbounds i8, ptr {cfp}, i64 -8")
                    b_lines.append(f"  {new_m} = load i64, ptr {cmp_}, align 8")
                    if jit:
                        emit_tail_call(b_lines, tg, "@llvmir_jit_resume_s1", new_ip, new_sp, cfp, ret_val, new_m)
                    else:
                        emit_dispatch(b_lines, tg, new_ip, new_sp, cfp, ret_val, new_m, 1)
                    terminated = True
                elif name == "vm_cold_generic":
                    if has_tos:
                        emit_tail_call(b_lines, tg, "@llvmir_thunk_generic_s1", "%ip", cur_sp, "%fp", cur_tos, "%method")
                    else:
                        emit_tail_call(b_lines, tg, "@llvmir_thunk_generic_s0", "%ip", cur_sp, "%fp", "0", "%method")
                    terminated = True
                elif name == "vm_cold_arith_mixed":
                    if has_tos:
                        emit_tail_call(b_lines, tg, "@llvmir_thunk_arith_mixed_s1", "%ip", cur_sp, "%fp", cur_tos, "%method")
                    else:
                        emit_tail_call(b_lines, tg, "@llvmir_thunk_arith_mixed_s0", "%ip", cur_sp, "%fp", "0", "%method")
                    terminated = True
                elif name == "vm_cold_float_box":
                    assert not has_tos, f"{fn_name}: vm_cold_float_box expects stack dropped"
                    bits = tg.next("fbits")
                    b_lines.append(f"  {bits} = bitcast double {args[0]} to i64")
                    emit_tail_call(b_lines, tg, "@llvmir_thunk_float_box", "%ip", cur_sp, "%fp", bits, "%method")
                    terminated = True
                elif name == "vm_cold_marry_this_context":
                    emit_flush()
                    emit_tail_call(b_lines, tg, "@llvmir_thunk_marry_this_context", "%ip", cur_sp, "%fp", "0", "%method")
                    terminated = True
                elif name == "vm_cold_marry_for_closure":
                    emit_flush()
                    nc64 = tg.next("nc64")
                    b_lines.append(f"  {nc64} = zext i32 {args[0]} to i64")
                    emit_tail_call(b_lines, tg, "@llvmir_thunk_marry_for_closure", "%ip", cur_sp, "%fp", nc64, "%method")
                    terminated = True
                elif name == "vm_cold_context_ivar":
                    emit_flush()
                    i64 = tg.next("ci64")
                    b_lines.append(f"  {i64} = zext i32 {args[0]} to i64")
                    emit_tail_call(b_lines, tg, "@llvmir_thunk_context_ivar", "%ip", cur_sp, "%fp", i64, "%method")
                    terminated = True
                else:
                    raise ValueError(f"Unhandled returning intrinsic in {fn_name}: {name}")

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
                    assert not has_tos, f"{fn_name}: vm_stack_drop_dyn requires flushed stack"
                    cnt64 = tg.next("drpc")
                    sp_new = tg.next("sp")
                    b_lines.append(f"  {cnt64} = zext i32 {args[0]} to i64")
                    b_lines.append(f"  {sp_new} = getelementptr inbounds i64, ptr {cur_sp}, i64 {cnt64}")
                    cur_sp = sp_new
                elif name == "vm_stack_flush":
                    emit_flush()
                elif name == "vm_set_temp":
                    cval = int(args[0]) if args[0].isdigit() else None
                    addr = emit_temp_addr(args[0], cval)
                    b_lines.append(f"  store i64 {args[1]}, ptr {addr}, align 8")
                elif name == "vm_set_temp_dyn":
                    addr = emit_temp_addr(args[0], None)
                    b_lines.append(f"  store i64 {args[1]}, ptr {addr}, align 8")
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
                    raise ValueError(f"Unhandled void intrinsic in {fn_name}: {name}")
            else:
                b_lines.append(ln)

        block_exit_state[lbl] = (cur_sp, cur_tos, has_tos, cur_exit_lbl)
        emitted_blocks.append((lbl, b_lines))

    # Patch SP/TOS phi placeholders and rewrite any canonical phi incoming labels to exit_ir_lbl
    label_remap: Dict[str, str] = {
        f"{prefix}{lbl}": block_exit_state[lbl][3] for lbl in block_exit_state
    }
    phi_pair_re = re.compile(r"\[\s*([^,\]]+),\s*%([a-zA-Z0-9_.]+)\s*\]")

    out: List[str] = [
        f"define internal ghccc i64 @{fn_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{"
    ]
    for lbl, b_lines in emitted_blocks:
        live_preds = [p for p in preds_map[lbl] if p in reachable]
        for line in b_lines:
            if line.strip() == f"__SP_PHI__{lbl}__":
                pairs = ", ".join(
                    f"[ {block_exit_state[p][0]}, %{block_exit_state[p][3]} ]"
                    for p in live_preds
                )
                out.append(f"  {block_sp_phi[lbl]} = phi ptr {pairs}")
            elif line.strip() == f"__TOS_PHI__{lbl}__":
                pairs = ", ".join(
                    f"[ {block_exit_state[p][1]}, %{block_exit_state[p][3]} ]"
                    for p in live_preds
                )
                out.append(f"  {block_tos_phi[lbl]} = phi i64 {pairs}")
            elif " = phi " in line and not (
                "wbchk" in line or "allocok" in line
            ):
                # Remap canonical phi incoming labels to split-block exit labels
                def repl_phi(m):
                    val, plbl = m.group(1), m.group(2)
                    return f"[ {val}, %{label_remap.get(plbl, plbl)} ]"
                out.append(phi_pair_re.sub(repl_phi, line))
            else:
                out.append(line)
    out.append("}")
    return "\n".join(out)


# =========================================================================
# Shared ghccc Fast Helpers (compare-branch, send/methodCache, closure)
# and Cold Thunks (the ONLY functions that make C ABI calls!)
# =========================================================================
SHARED_RUNTIME_IR = f"""
; =========================================================================
; External C runtime helpers (defined in runtime_bridge.inc)
; =========================================================================
declare void @llvmir_rt_generic(ptr, ptr, ptr, ptr, i64) cold noinline nounwind
declare void @llvmir_rt_send_miss(ptr, ptr, ptr, ptr, i64, i64, i32, i32) cold noinline nounwind
declare void @llvmir_rt_exec_method(ptr, ptr, ptr, ptr, i64, ptr, i32) cold noinline nounwind
declare void @llvmir_rt_call_prim(ptr, ptr, ptr, ptr, i64, ptr, i32) cold noinline nounwind
declare void @llvmir_rt_overflow(ptr, ptr, ptr, ptr, i64) cold noinline nounwind
declare void @llvmir_rt_events(ptr, ptr, ptr, ptr, i64) cold noinline nounwind
declare void @llvmir_rt_return(ptr, ptr, ptr, ptr, i64, i64, i32) cold noinline nounwind
declare i32  @llvmir_rt_arith_mixed(ptr, ptr, ptr, ptr, i64) cold noinline nounwind
declare void @llvmir_rt_float_box(ptr, ptr, ptr, ptr, i64, double) cold noinline nounwind
declare void @llvmir_rt_marry_this_context(ptr, ptr, ptr, ptr, i64) cold noinline nounwind
declare void @llvmir_rt_marry_for_closure(ptr, ptr, ptr, ptr, i64, i32) cold noinline nounwind
declare void @llvmir_rt_context_ivar(ptr, ptr, ptr, ptr, i64, i32) cold noinline nounwind

; =========================================================================
; Cold ghccc Thunks (noinline cold: hot handlers NEVER spill or touch rsp!)
; =========================================================================
define internal ghccc i64 @llvmir_thunk_generic_s1(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) cold noinline nounwind {{
  %sp1 = getelementptr inbounds i64, ptr %sp, i64 -1
  store i64 %tos, ptr %sp1, align 8
  %r = musttail call ghccc i64 @llvmir_thunk_generic_s0(ptr %vm, ptr %ip, ptr %sp1, ptr %fp, i64 0, i64 %method)
  ret i64 %r
}}

define internal ghccc i64 @llvmir_thunk_generic_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) cold noinline nounwind {{
  call void @llvmir_rt_generic(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method)
  %p_ip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %nip = load ptr, ptr %p_ip, align 8
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %nsp = load ptr, ptr %p_sp, align 8
  %p_fp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %nfp = load ptr, ptr %p_fp, align 8
  %p_m = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %nm = load i64, ptr %p_m, align 8
  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %r
}}

define internal ghccc i64 @llvmir_thunk_overflow(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) cold noinline nounwind {{
  call void @llvmir_rt_overflow(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method)
  %p_ip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %nip = load ptr, ptr %p_ip, align 8
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %nsp = load ptr, ptr %p_sp, align 8
  %p_fp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %nfp = load ptr, ptr %p_fp, align 8
  %p_m = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %nm = load i64, ptr %p_m, align 8
  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %r
}}

define internal ghccc i64 @llvmir_thunk_events(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) cold noinline nounwind {{
  call void @llvmir_rt_events(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method)
  %p_ip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %nip = load ptr, ptr %p_ip, align 8
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %nsp = load ptr, ptr %p_sp, align 8
  %p_fp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %nfp = load ptr, ptr %p_fp, align 8
  %p_m = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %nm = load i64, ptr %p_m, align 8
  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %r
}}

define internal ghccc i64 @llvmir_thunk_return(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %retv, i64 %method) cold noinline nounwind {{
  call void @llvmir_rt_return(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, i64 %retv, i32 0)
  %p_ip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %nip = load ptr, ptr %p_ip, align 8
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %nsp = load ptr, ptr %p_sp, align 8
  %p_fp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %nfp = load ptr, ptr %p_fp, align 8
  %p_m = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %nm = load i64, ptr %p_m, align 8
  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %r
}}

define internal ghccc i64 @llvmir_thunk_caller_return(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %retv, i64 %method) cold noinline nounwind {{
  call void @llvmir_rt_return(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, i64 %retv, i32 1)
  %p_ip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %nip = load ptr, ptr %p_ip, align 8
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %nsp = load ptr, ptr %p_sp, align 8
  %p_fp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %nfp = load ptr, ptr %p_fp, align 8
  %p_m = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %nm = load i64, ptr %p_m, align 8
  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %r
}}

define internal ghccc i64 @llvmir_thunk_arith_mixed_s1(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) cold noinline nounwind {{
  %sp1 = getelementptr inbounds i64, ptr %sp, i64 -1
  store i64 %tos, ptr %sp1, align 8
  %r = musttail call ghccc i64 @llvmir_thunk_arith_mixed_s0(ptr %vm, ptr %ip, ptr %sp1, ptr %fp, i64 0, i64 %method)
  ret i64 %r
}}

define internal ghccc i64 @llvmir_thunk_arith_mixed_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) cold noinline nounwind {{
  %is_s1 = call i32 @llvmir_rt_arith_mixed(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method)
  %p_ip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %nip = load ptr, ptr %p_ip, align 8
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %nsp = load ptr, ptr %p_sp, align 8
  %p_fp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %nfp = load ptr, ptr %p_fp, align 8
  %p_m = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %nm = load i64, ptr %p_m, align 8
  %c = icmp ne i32 %is_s1, 0
  br i1 %c, label %ret_s1, label %ret_s0
ret_s1:
  %p_t = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  %ntos = load i64, ptr %p_t, align 8
  %bc1 = load i8, ptr %nip, align 1
  %idx1 = zext i8 %bc1 to i64
  %slot1 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %idx1
  %fn1 = load ptr, ptr %slot1, align 8
  %r1 = musttail call ghccc i64 %fn1(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 %ntos, i64 %nm)
  ret i64 %r1
ret_s0:
  %bc0 = load i8, ptr %nip, align 1
  %idx0 = zext i8 %bc0 to i64
  %slot0 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx0
  %fn0 = load ptr, ptr %slot0, align 8
  %r0 = musttail call ghccc i64 %fn0(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %r0
}}

define internal ghccc i64 @llvmir_thunk_float_box(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %dbits, i64 %method) cold noinline nounwind {{
  %d = bitcast i64 %dbits to double
  call void @llvmir_rt_float_box(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, double %d)
  %p_ip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %nip = load ptr, ptr %p_ip, align 8
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %nsp = load ptr, ptr %p_sp, align 8
  %p_fp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %nfp = load ptr, ptr %p_fp, align 8
  %p_m = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %nm = load i64, ptr %p_m, align 8
  %p_t = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  %ntos = load i64, ptr %p_t, align 8
  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 %ntos, i64 %nm)
  ret i64 %r
}}

define internal ghccc i64 @llvmir_thunk_marry_this_context(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) cold noinline nounwind {{
  call void @llvmir_rt_marry_this_context(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method)
  %p_ip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %nip = load ptr, ptr %p_ip, align 8
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %nsp = load ptr, ptr %p_sp, align 8
  %p_fp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %nfp = load ptr, ptr %p_fp, align 8
  %p_m = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %nm = load i64, ptr %p_m, align 8
  %p_t = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  %ntos = load i64, ptr %p_t, align 8
  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 %ntos, i64 %nm)
  ret i64 %r
}}

define internal ghccc i64 @llvmir_thunk_marry_for_closure(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %nc64, i64 %method) cold noinline nounwind {{
  %nc = trunc i64 %nc64 to i32
  call void @llvmir_rt_marry_for_closure(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, i32 %nc)
  %p_ip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %nip = load ptr, ptr %p_ip, align 8
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %nsp = load ptr, ptr %p_sp, align 8
  %p_fp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %nfp = load ptr, ptr %p_fp, align 8
  %p_m = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %nm = load i64, ptr %p_m, align 8
  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %r
}}

define internal ghccc i64 @llvmir_thunk_context_ivar(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %idx64, i64 %method) cold noinline nounwind {{
  %iv = trunc i64 %idx64 to i32
  call void @llvmir_rt_context_ivar(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, i32 %iv)
  %p_ip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %nip = load ptr, ptr %p_ip, align 8
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %nsp = load ptr, ptr %p_sp, align 8
  %p_fp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %nfp = load ptr, ptr %p_fp, align 8
  %p_m = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %nm = load i64, ptr %p_m, align 8
  %p_t = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  %ntos = load i64, ptr %p_t, align 8
  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 %ntos, i64 %nm)
  ret i64 %r
}}

; Cold send-miss thunk: vm->out_tos holds classTag, *vm->argumentCountPtr holds nargs, %tos holds selector
define internal ghccc i64 @llvmir_thunk_send_miss(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %sel, i64 %method) cold noinline nounwind {{
  %p_ct = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  %ct64 = load i64, ptr %p_ct, align 8
  %ct = trunc i64 %ct64 to i32
  %p_acp = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARGC_P}
  %acp = load ptr, ptr %p_acp, align 8
  %na64 = load i64, ptr %acp, align 8
  %na = trunc i64 %na64 to i32
  call void @llvmir_rt_send_miss(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, i64 %sel, i32 %ct, i32 %na)
  %p_ip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %nip = load ptr, ptr %p_ip, align 8
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %nsp = load ptr, ptr %p_sp, align 8
  %p_fp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %nfp = load ptr, ptr %p_fp, align 8
  %p_m = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %nm = load i64, ptr %p_m, align 8
  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %r
}}

; Cold primitive call thunk: %tos holds mc_entry (ptrtoint), *vm->argumentCountPtr holds nargs
define internal ghccc i64 @llvmir_thunk_call_prim(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %mc_int, i64 %method) cold noinline nounwind {{
  %mc = inttoptr i64 %mc_int to ptr
  %p_acp = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARGC_P}
  %acp = load ptr, ptr %p_acp, align 8
  %na64 = load i64, ptr %acp, align 8
  %na = trunc i64 %na64 to i32
  call void @llvmir_rt_call_prim(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, ptr %mc, i32 %na)
  %p_ip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %nip = load ptr, ptr %p_ip, align 8
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %nsp = load ptr, ptr %p_sp, align 8
  %p_fp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %nfp = load ptr, ptr %p_fp, align 8
  %p_m = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %nm = load i64, ptr %p_m, align 8
  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %r
}}

; Cold exec-method thunk (for failed closure activation with a real methodCache entry)
define internal ghccc i64 @llvmir_thunk_exec_method(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %mc_int, i64 %method) cold noinline nounwind {{
  %mc = inttoptr i64 %mc_int to ptr
  %p_acp = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARGC_P}
  %acp = load ptr, ptr %p_acp, align 8
  %na64 = load i64, ptr %acp, align 8
  %na = trunc i64 %na64 to i32
  call void @llvmir_rt_exec_method(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, ptr %mc, i32 %na)
  %p_ip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %nip = load ptr, ptr %p_ip, align 8
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %nsp = load ptr, ptr %p_sp, align 8
  %p_fp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %nfp = load ptr, ptr %p_fp, align 8
  %p_m = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %nm = load i64, ptr %p_m, align 8
  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %r
}}

; =========================================================================
; Shared Fast Compare-and-Branch Fusion Helpers (zero boolean push on if/loop!)
; =========================================================================
define internal ghccc i64 @llvmir_cmp_true(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
  %p1 = getelementptr inbounds i8, ptr %ip, i64 1
  %nb = load i8, ptr %p1, align 1
  %nbm = and i8 %nb, -8
  %is_sjf = icmp eq i8 %nbm, -64
  br i1 %is_sjf, label %skip2, label %chk_jf8, !prof !0
skip2:
  %ip2 = getelementptr inbounds i8, ptr %ip, i64 2
  %bc2 = load i8, ptr %ip2, align 1
  %i2 = zext i8 %bc2 to i64
  %s2 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %i2
  %f2 = load ptr, ptr %s2, align 8
  %r2 = musttail call ghccc i64 %f2(ptr %vm, ptr %ip2, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r2
chk_jf8:
  %is_jf8 = icmp eq i8 %nb, -17
  br i1 %is_jf8, label %skip3, label %chk_sjt
skip3:
  %ip3 = getelementptr inbounds i8, ptr %ip, i64 3
  %bc3 = load i8, ptr %ip3, align 1
  %i3 = zext i8 %bc3 to i64
  %s3 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %i3
  %f3 = load ptr, ptr %s3, align 8
  %r3 = musttail call ghccc i64 %f3(ptr %vm, ptr %ip3, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r3
chk_sjt:
  %is_sjt = icmp eq i8 %nbm, -72
  br i1 %is_sjt, label %take_sjt, label %chk_jt8
take_sjt:
  %k8 = and i8 %nb, 7
  %k64 = zext i8 %k8 to i64
  %off_sjt = add i64 %k64, 3
  %ip4 = getelementptr inbounds i8, ptr %ip, i64 %off_sjt
  %bc4 = load i8, ptr %ip4, align 1
  %i4 = zext i8 %bc4 to i64
  %s4 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %i4
  %f4 = load ptr, ptr %s4, align 8
  %r4 = musttail call ghccc i64 %f4(ptr %vm, ptr %ip4, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r4
chk_jt8:
  %is_jt8 = icmp eq i8 %nb, -18
  br i1 %is_jt8, label %take_jt8, label %push_true
take_jt8:
  %p2 = getelementptr inbounds i8, ptr %ip, i64 2
  %d8 = load i8, ptr %p2, align 1
  %d64 = zext i8 %d8 to i64
  %off_jt8 = add i64 %d64, 3
  %ip5 = getelementptr inbounds i8, ptr %ip, i64 %off_jt8
  %bc5 = load i8, ptr %ip5, align 1
  %i5 = zext i8 %bc5 to i64
  %s5 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %i5
  %f5 = load ptr, ptr %s5, align 8
  %r5 = musttail call ghccc i64 %f5(ptr %vm, ptr %ip5, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r5
push_true:
  %pt = getelementptr inbounds i8, ptr %vm, i64 {OFF_TRUE}
  %tv = load i64, ptr %pt, align 8
  %i1 = zext i8 %nb to i64
  %s1 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %i1
  %f1 = load ptr, ptr %s1, align 8
  %r1 = musttail call ghccc i64 %f1(ptr %vm, ptr %p1, ptr %sp, ptr %fp, i64 %tv, i64 %method)
  ret i64 %r1
}}

define internal ghccc i64 @llvmir_cmp_false(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
  %p1 = getelementptr inbounds i8, ptr %ip, i64 1
  %nb = load i8, ptr %p1, align 1
  %nbm = and i8 %nb, -8
  %is_sjf = icmp eq i8 %nbm, -64
  br i1 %is_sjf, label %take_sjf, label %chk_jf8, !prof !0
take_sjf:
  %k8 = and i8 %nb, 7
  %k64 = zext i8 %k8 to i64
  %off_sjf = add i64 %k64, 3
  %ip2 = getelementptr inbounds i8, ptr %ip, i64 %off_sjf
  %bc2 = load i8, ptr %ip2, align 1
  %i2 = zext i8 %bc2 to i64
  %s2 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %i2
  %f2 = load ptr, ptr %s2, align 8
  %r2 = musttail call ghccc i64 %f2(ptr %vm, ptr %ip2, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r2
chk_jf8:
  %is_jf8 = icmp eq i8 %nb, -17
  br i1 %is_jf8, label %take_jf8, label %chk_sjt
take_jf8:
  %p2 = getelementptr inbounds i8, ptr %ip, i64 2
  %d8 = load i8, ptr %p2, align 1
  %d64 = zext i8 %d8 to i64
  %off_jf8 = add i64 %d64, 3
  %ip3 = getelementptr inbounds i8, ptr %ip, i64 %off_jf8
  %bc3 = load i8, ptr %ip3, align 1
  %i3 = zext i8 %bc3 to i64
  %s3 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %i3
  %f3 = load ptr, ptr %s3, align 8
  %r3 = musttail call ghccc i64 %f3(ptr %vm, ptr %ip3, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r3
chk_sjt:
  %is_sjt = icmp eq i8 %nbm, -72
  br i1 %is_sjt, label %skip2, label %chk_jt8
skip2:
  %ip4 = getelementptr inbounds i8, ptr %ip, i64 2
  %bc4 = load i8, ptr %ip4, align 1
  %i4 = zext i8 %bc4 to i64
  %s4 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %i4
  %f4 = load ptr, ptr %s4, align 8
  %r4 = musttail call ghccc i64 %f4(ptr %vm, ptr %ip4, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r4
chk_jt8:
  %is_jt8 = icmp eq i8 %nb, -18
  br i1 %is_jt8, label %skip3, label %push_false
skip3:
  %ip5 = getelementptr inbounds i8, ptr %ip, i64 3
  %bc5 = load i8, ptr %ip5, align 1
  %i5 = zext i8 %bc5 to i64
  %s5 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %i5
  %f5 = load ptr, ptr %s5, align 8
  %r5 = musttail call ghccc i64 %f5(ptr %vm, ptr %ip5, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r5
push_false:
  %pf = getelementptr inbounds i8, ptr %vm, i64 {OFF_FALSE}
  %fv = load i64, ptr %pf, align 8
  %i1 = zext i8 %nb to i64
  %s1 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %i1
  %f1 = load ptr, ptr %s1, align 8
  %r1 = musttail call ghccc i64 %f1(ptr %vm, ptr %p1, ptr %sp, ptr %fp, i64 %fv, i64 %method)
  ret i64 %r1
}}

; =========================================================================
; Fast FullBlockClosure Activation (shared by bytecodes 121/122 & send hit)
; Expects: %tos = mc_entry_int (0 for bytecodes 121/122), *argumentCountPtr = ac
; =========================================================================
define internal ghccc i64 @llvmir_activate_closure(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %mc_int, i64 %method) nounwind {{
  %p_acp = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARGC_P}
  %acp = load ptr, ptr %p_acp, align 8
  %ac = load i64, ptr %acp, align 8
  %rp = getelementptr inbounds i64, ptr %sp, i64 %ac
  %rcvr = load i64, ptr %rp, align 8
  %rptr = inttoptr i64 %rcvr to ptr

  ; Check numArgs == (ac << 3) | 1, numSlots != 255, compiledBlock is non-imm CompiledCode, blockRcvr not fwd
  %p_na = getelementptr inbounds i8, ptr %rptr, i64 24
  %c_na = load i64, ptr %p_na, align 8
  %exp_na0 = shl i64 %ac, 3
  %exp_na = or i64 %exp_na0, 1
  %ok_na = icmp eq i64 %c_na, %exp_na
  br i1 %ok_na, label %chk_ns, label %fail, !prof !0
chk_ns:
  %p_ns = getelementptr inbounds i8, ptr %rptr, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %ok_ns = icmp ne i8 %ns8, -1
  br i1 %ok_ns, label %chk_cb, label %fail, !prof !0
chk_cb:
  %p_cb = getelementptr inbounds i8, ptr %rptr, i64 16
  %cb = load i64, ptr %p_cb, align 8
  %cb_tag = and i64 %cb, 7
  %cb_ptr_ok = icmp eq i64 %cb_tag, 0
  br i1 %cb_ptr_ok, label %chk_cbfmt, label %fail, !prof !0
chk_cbfmt:
  %cb_ptr = inttoptr i64 %cb to ptr
  %cb_h = load i32, ptr %cb_ptr, align 4
  %cb_f0 = lshr i32 %cb_h, 24
  %cb_f = and i32 %cb_f0, 31
  %ok_cbf = icmp uge i32 %cb_f, 24
  br i1 %ok_cbf, label %chk_br, label %fail, !prof !0
chk_br:
  %p_br = getelementptr inbounds i8, ptr %rptr, i64 32
  %br = load i64, ptr %p_br, align 8
  %br_tag = and i64 %br, 7
  %br_is_ptr = icmp eq i64 %br_tag, 0
  br i1 %br_is_ptr, label %chk_brfwd, label %do_activate
chk_brfwd:
  %br_ptr = inttoptr i64 %br to ptr
  %br_h = load i32, ptr %br_ptr, align 4
  %br_f = and i32 %br_h, 4194295
  %br_fwd = icmp eq i32 %br_f, 0
  br i1 %br_fwd, label %fail, label %do_activate, !prof !1

do_activate:
  %p_nil = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}
  %nil = load i64, ptr %p_nil, align 8
  %p_hd = getelementptr inbounds i8, ptr %cb_ptr, i64 8
  %hd = load i64, ptr %p_hd, align 8
  %ns64 = zext i8 %ns8 to i64
  %nc = sub i64 %ns64, 4

  ; Push 6-word real StackPage frame
  %sp1 = getelementptr inbounds i8, ptr %sp, i64 -48
  %f40 = getelementptr inbounds i8, ptr %sp1, i64 40
  store ptr %ip, ptr %f40, align 8
  %f32 = getelementptr inbounds i8, ptr %sp1, i64 32
  store ptr %fp, ptr %f32, align 8
  %f24 = getelementptr inbounds i8, ptr %sp1, i64 24
  store i64 %cb, ptr %f24, align 8
  %f16 = getelementptr inbounds i8, ptr %sp1, i64 16
  store i64 %nil, ptr %f16, align 8
  %ac_sh = shl i64 %ac, 8
  %fl0 = or i64 %ac_sh, 16777217
  %f8 = getelementptr inbounds i8, ptr %sp1, i64 8
  store i64 %fl0, ptr %f8, align 8
  store i64 %br, ptr %sp1, align 8

  ; Copy nc copied values onto stack
  %has_nc = icmp sgt i64 %nc, 0
  br i1 %has_nc, label %copy_loop, label %after_copy
copy_loop:
  %ci = phi i64 [ 0, %do_activate ], [ %ci_next, %copy_loop ]
  %sp_c = phi ptr [ %sp1, %do_activate ], [ %sp_c1, %copy_loop ]
  %ci8 = shl i64 %ci, 3
  %coff = add i64 %ci8, 40
  %cp = getelementptr inbounds i8, ptr %rptr, i64 %coff
  %cv = load i64, ptr %cp, align 8
  %sp_c1 = getelementptr inbounds i64, ptr %sp_c, i64 -1
  store i64 %cv, ptr %sp_c1, align 8
  %ci_next = add nuw nsw i64 %ci, 1
  %c_done = icmp eq i64 %ci_next, %nc
  br i1 %c_done, label %after_copy, label %copy_loop
after_copy:
  %sp2 = phi ptr [ %sp1, %do_activate ], [ %sp_c1, %copy_loop ]
  %nt0 = lshr i64 %hd, 21
  %nt = and i64 %nt0, 63
  %ac_nc = add i64 %ac, %nc
  %has_nils = icmp ult i64 %ac_nc, %nt
  br i1 %has_nils, label %nil_loop, label %after_nils
nil_loop:
  %ni = phi i64 [ %ac_nc, %after_copy ], [ %ni_next, %nil_loop ]
  %sp_n = phi ptr [ %sp2, %after_copy ], [ %sp_n1, %nil_loop ]
  %sp_n1 = getelementptr inbounds i64, ptr %sp_n, i64 -1
  store i64 %nil, ptr %sp_n1, align 8
  %ni_next = add nuw nsw i64 %ni, 1
  %n_done = icmp eq i64 %ni_next, %nt
  br i1 %n_done, label %after_nils, label %nil_loop
after_nils:
  %sp3 = phi ptr [ %sp2, %after_copy ], [ %sp_n1, %nil_loop ]
  %lbytes = and i64 %hd, 262136
  %ip_off = add i64 %lbytes, 16
  %new_ip = getelementptr inbounds i8, ptr %cb_ptr, i64 %ip_off

  ; Stack overflow / heartbeat interrupt check
  %p_limp = getelementptr inbounds i8, ptr %vm, i64 {OFF_STACK_LIM_P}
  %limp = load ptr, ptr %p_limp, align 8
  %lim = load volatile ptr, ptr %limp, align 8
  %ovf = icmp ult ptr %sp3, %lim
  br i1 %ovf, label %do_ovf, label %do_disp, !prof !1
do_ovf:
  %ro = musttail call ghccc i64 @llvmir_thunk_overflow(ptr %vm, ptr %new_ip, ptr %sp3, ptr %f32, i64 0, i64 %cb)
  ret i64 %ro
do_disp:
  %bc = load i8, ptr %new_ip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %rd = musttail call ghccc i64 %fn(ptr %vm, ptr %new_ip, ptr %sp3, ptr %f32, i64 0, i64 %cb)
  ret i64 %rd

fail:
  %has_mc = icmp ne i64 %mc_int, 0
  br i1 %has_mc, label %fail_exec, label %fail_send
fail_exec:
  %re = musttail call ghccc i64 @llvmir_thunk_exec_method(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %mc_int, i64 %method)
  ret i64 %re
fail_send:
  %p_spl = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPL_SELS}
  %spl = load i64, ptr %p_spl, align 8
  %splp = inttoptr i64 %spl to ptr
  %is1 = icmp ne i64 %ac, 0
  %sel_off = select i1 %is1, i64 424, i64 408
  %selp = getelementptr inbounds i8, ptr %splp, i64 %sel_off
  %sel = load i64, ptr %selp, align 8
  %p_ct = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  store i64 38, ptr %p_ct, align 8
  %rs = musttail call ghccc i64 @llvmir_thunk_send_miss(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %sel, i64 %method)
  ret i64 %rs
}}

define internal ghccc i64 @llvmir_closure_0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
  %rcvr = load i64, ptr %sp, align 8
  %tag = and i64 %rcvr, 7
  %is_ptr = icmp eq i64 %tag, 0
  br i1 %is_ptr, label %chk_cls, label %send_val, !prof !0
chk_cls:
  %rp = inttoptr i64 %rcvr to ptr
  %h = load i32, ptr %rp, align 4
  %ci = and i32 %h, 4194303
  %is_fcl = icmp eq i32 %ci, 38
  br i1 %is_fcl, label %go_fcl, label %send_val, !prof !0
go_fcl:
  %p_acp = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARGC_P}
  %acp = load ptr, ptr %p_acp, align 8
  store i64 0, ptr %acp, align 8
  %rf = musttail call ghccc i64 @llvmir_activate_closure(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %rf
send_val:
  %p_spl = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPL_SELS}
  %spl = load i64, ptr %p_spl, align 8
  %splp = inttoptr i64 %spl to ptr
  %selp = getelementptr inbounds i8, ptr %splp, i64 408
  %sel = load i64, ptr %selp, align 8
  %rs = musttail call ghccc i64 @llvmir_send_0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %sel, i64 %method)
  ret i64 %rs
}}

define internal ghccc i64 @llvmir_closure_1(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
  %rp1 = getelementptr inbounds i64, ptr %sp, i64 1
  %rcvr = load i64, ptr %rp1, align 8
  %tag = and i64 %rcvr, 7
  %is_ptr = icmp eq i64 %tag, 0
  br i1 %is_ptr, label %chk_cls, label %send_val, !prof !0
chk_cls:
  %rp = inttoptr i64 %rcvr to ptr
  %h = load i32, ptr %rp, align 4
  %ci = and i32 %h, 4194303
  %is_fcl = icmp eq i32 %ci, 38
  br i1 %is_fcl, label %go_fcl, label %send_val, !prof !0
go_fcl:
  %p_acp = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARGC_P}
  %acp = load ptr, ptr %p_acp, align 8
  store i64 1, ptr %acp, align 8
  %rf = musttail call ghccc i64 @llvmir_activate_closure(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %rf
send_val:
  %p_spl = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPL_SELS}
  %spl = load i64, ptr %p_spl, align 8
  %splp = inttoptr i64 %spl to ptr
  %selp = getelementptr inbounds i8, ptr %splp, i64 424
  %sel = load i64, ptr %selp, align 8
  %rs = musttail call ghccc i64 @llvmir_send_1(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %sel, i64 %method)
  ret i64 %rs
}}

; =========================================================================
; Hot Inlined Primitive Dispatch (reached when methodCache hit has pf > 519)
; Expects: %tos = mc_entry_int, *argumentCountPtr = nargs
; =========================================================================
define internal ghccc i64 @llvmir_send_hot_prim(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %mc_int, i64 %method) nounwind {{
  %mc = inttoptr i64 %mc_int to ptr
  %p_pf = getelementptr inbounds i8, ptr %mc, i64 32
  %pf = load i64, ptr %p_pf, align 8
  %p_acp = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARGC_P}
  %acp = load ptr, ptr %p_acp, align 8
  %ac = load i64, ptr %acp, align 8
  %p_rcvr = getelementptr inbounds i64, ptr %sp, i64 %ac
  %rcvr = load i64, ptr %p_rcvr, align 8

  ; Receiver's actual class tag (important for super sends)
  %rtag0 = and i64 %rcvr, 7
  %rtag_imm = icmp ne i64 %rtag0, 0
  br i1 %rtag_imm, label %have_rtag, label %load_rtag
load_rtag:
  %rptr = inttoptr i64 %rcvr to ptr
  %rh = load i32, ptr %rptr, align 4
  %rci = and i32 %rh, 4194303
  %rci64 = zext i32 %rci to i64
  br label %have_rtag
have_rtag:
  %rtag = phi i64 [ %rtag0, %0 ], [ %rci64, %load_rtag ]

  ; 1. primitiveFullClosureValue
  %p_fcl = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_FCL}
  %fcl = load i64, ptr %p_fcl, align 8
  %is_fcl_p = icmp eq i64 %pf, %fcl
  %is_fcl_c = icmp eq i64 %rtag, 38
  %is_fcl = and i1 %is_fcl_p, %is_fcl_c
  br i1 %is_fcl, label %do_fcl, label %chk_class
do_fcl:
  %rf = musttail call ghccc i64 @llvmir_activate_closure(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %mc_int, i64 %method)
  ret i64 %rf

chk_class:
  ; 2. primitiveClass (0 args)
  %p_cls = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_CLASS}
  %cls_fn = load i64, ptr %p_cls, align 8
  %is_cls0 = icmp eq i64 %pf, %cls_fn
  %is_ac0 = icmp eq i64 %ac, 0
  %is_cls = and i1 %is_cls0, %is_ac0
  br i1 %is_cls, label %do_class, label %chk_ident
do_class:
  %p_hr = getelementptr inbounds i8, ptr %vm, i64 {OFF_HIDDEN_ROOTS}
  %hr = load i64, ptr %p_hr, align 8
  %hrp = inttoptr i64 %hr to ptr
  %maj = lshr i64 %rtag, 10
  %maj8 = shl i64 %maj, 3
  %majoff = add i64 %maj8, 8
  %pagep = getelementptr inbounds i8, ptr %hrp, i64 %majoff
  %page = load i64, ptr %pagep, align 8
  %pageptr = inttoptr i64 %page to ptr
  %min = and i64 %rtag, 1023
  %min8 = shl i64 %min, 3
  %minoff = add i64 %min8, 8
  %clsp = getelementptr inbounds i8, ptr %pageptr, i64 %minoff
  %clso = load i64, ptr %clsp, align 8
  %sp_c = getelementptr inbounds i64, ptr %sp, i64 1
  %ip_c = getelementptr inbounds i8, ptr %ip, i64 1
  %bc_c = load i8, ptr %ip_c, align 1
  %bi_c = zext i8 %bc_c to i64
  %sl_c = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %bi_c
  %fn_c = load ptr, ptr %sl_c, align 8
  %rc = musttail call ghccc i64 %fn_c(ptr %vm, ptr %ip_c, ptr %sp_c, ptr %fp, i64 %clso, i64 %method)
  ret i64 %rc

chk_ident:
  ; 3. primitiveIdentical (1 arg)
  %p_id = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_IDENT}
  %id_fn = load i64, ptr %p_id, align 8
  %is_id0 = icmp eq i64 %pf, %id_fn
  %is_ac1 = icmp eq i64 %ac, 1
  %is_id = and i1 %is_id0, %is_ac1
  br i1 %is_id, label %do_ident, label %chk_new
do_ident:
  %arg0 = load i64, ptr %sp, align 8
  %atag = and i64 %arg0, 7
  %a_ptr = icmp eq i64 %atag, 0
  br i1 %a_ptr, label %id_chk_fwd, label %id_ok
id_chk_fwd:
  %aptr = inttoptr i64 %arg0 to ptr
  %ah = load i32, ptr %aptr, align 4
  %af = and i32 %ah, 4194295
  %afwd = icmp eq i32 %af, 0
  br i1 %afwd, label %call_prim, label %id_ok, !prof !1
id_ok:
  %eq = icmp eq i64 %arg0, %rcvr
  %p_tv = getelementptr inbounds i8, ptr %vm, i64 {OFF_TRUE}
  %tv = load i64, ptr %p_tv, align 8
  %p_fv = getelementptr inbounds i8, ptr %vm, i64 {OFF_FALSE}
  %fv = load i64, ptr %p_fv, align 8
  %bv = select i1 %eq, i64 %tv, i64 %fv
  %sp_i = getelementptr inbounds i64, ptr %sp, i64 2
  %ip_i = getelementptr inbounds i8, ptr %ip, i64 1
  %bc_i = load i8, ptr %ip_i, align 1
  %bi_i = zext i8 %bc_i to i64
  %sl_i = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %bi_i
  %fn_i = load ptr, ptr %sl_i, align 8
  %ri = musttail call ghccc i64 %fn_i(ptr %vm, ptr %ip_i, ptr %sp_i, ptr %fp, i64 %bv, i64 %method)
  ret i64 %ri

chk_new:
  ; 4. primitiveNew (0 args, fixed-size pointer object in eden)
  %p_new = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_NEW}
  %new_fn = load i64, ptr %p_new, align 8
  %is_new0 = icmp eq i64 %pf, %new_fn
  %is_new1 = and i1 %is_new0, %is_ac0
  %r_is_ptr = icmp eq i64 %rtag0, 0
  %is_new = and i1 %is_new1, %r_is_ptr
  br i1 %is_new, label %try_new, label %chk_at
try_new:
  %nrp = inttoptr i64 %rcvr to ptr
  %nr_hdr = load i32, ptr %nrp, align 4
  %nr_fmt0 = lshr i32 %nr_hdr, 24
  %nr_fmt = and i32 %nr_fmt0, 31
  %nr_is_ptr = icmp ule i32 %nr_fmt, 5
  %n_ns_p = getelementptr inbounds i8, ptr %nrp, i64 7
  %n_ns = load i8, ptr %n_ns_p, align 1
  %n_ns_ok0 = icmp ugt i8 %n_ns, 2
  %n_ns_ok = and i1 %nr_is_ptr, %n_ns_ok0
  br i1 %n_ns_ok, label %try_new2, label %call_prim, !prof !0
try_new2:
  %p_spec = getelementptr inbounds i8, ptr %nrp, i64 24
  %spec = load i64, ptr %p_spec, align 8
  %spec_t = and i64 %spec, 7
  %spec_smi = icmp eq i64 %spec_t, 1
  %p_ci = getelementptr inbounds i8, ptr %nrp, i64 4
  %ci_raw = load i32, ptr %p_ci, align 4
  %ci_new = and i32 %ci_raw, 4194303
  %ci_nz = icmp ne i32 %ci_new, 0
  %sp_fmt0 = lshr i64 %spec, 19
  %sp_fmt = and i64 %sp_fmt0, 31
  %sp_ok = icmp ule i64 %sp_fmt, 1
  %n_f0 = lshr i64 %spec, 3
  %n_f = and i64 %n_f0, 65535
  %n_small = icmp ult i64 %n_f, 64
  %ok1 = and i1 %spec_smi, %ci_nz
  %ok2 = and i1 %sp_ok, %n_small
  %ok_all = and i1 %ok1, %ok2
  br i1 %ok_all, label %try_new_cls, label %call_prim, !prof !0
try_new_cls:
  ; Verify rcvr is actually registered in Spur classTable at ci_new
  %p_hrn = getelementptr inbounds i8, ptr %vm, i64 {OFF_HIDDEN_ROOTS}
  %hrn = load i64, ptr %p_hrn, align 8
  %hrnp = inttoptr i64 %hrn to ptr
  %ci64 = zext i32 %ci_new to i64
  %nmaj = lshr i64 %ci64, 10
  %nmaj8 = shl i64 %nmaj, 3
  %nmajoff = add i64 %nmaj8, 8
  %npagep = getelementptr inbounds i8, ptr %hrnp, i64 %nmajoff
  %npage = load i64, ptr %npagep, align 8
  %p_nilc = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}
  %nilc = load i64, ptr %p_nilc, align 8
  %npage_ok = icmp ne i64 %npage, %nilc
  br i1 %npage_ok, label %try_new_cls2, label %call_prim, !prof !0
try_new_cls2:
  %npageptr = inttoptr i64 %npage to ptr
  %nmin = and i64 %ci64, 1023
  %nmin8 = shl i64 %nmin, 3
  %nminoff = add i64 %nmin8, 8
  %nclsp = getelementptr inbounds i8, ptr %npageptr, i64 %nminoff
  %ncls = load i64, ptr %nclsp, align 8
  %cls_match = icmp eq i64 %ncls, %rcvr
  br i1 %cls_match, label %try_new3, label %call_prim, !prof !0
try_new3:
  %n_nz = icmp ne i64 %n_f, 0
  %n_alloc = select i1 %n_nz, i64 %n_f, i64 1
  %by0 = shl i64 %n_alloc, 3
  %by = add i64 %by0, 8
  %p_fsp = getelementptr inbounds i8, ptr %vm, i64 {OFF_FREE_START_P}
  %fsp = load ptr, ptr %p_fsp, align 8
  %fs = load i64, ptr %fsp, align 8
  %p_stp = getelementptr inbounds i8, ptr %vm, i64 {OFF_SCAV_THR_P}
  %stp = load ptr, ptr %p_stp, align 8
  %st = load i64, ptr %stp, align 8
  %nfs = add i64 %fs, %by
  %fits = icmp ule i64 %nfs, %st
  br i1 %fits, label %do_new, label %call_prim, !prof !0
do_new:
  store i64 %nfs, ptr %fsp, align 8
  %objp = inttoptr i64 %fs to ptr
  %h_ns = shl i64 %n_f, 56
  %h_fmt = shl i64 %sp_fmt, 24
  %h_ci = zext i32 %ci_new to i64
  %h0 = or i64 %h_ns, %h_fmt
  %h1 = or i64 %h0, %h_ci
  store i64 %h1, ptr %objp, align 8
  %has_f = icmp ne i64 %n_f, 0
  br i1 %has_f, label %new_loop_pre, label %new_done
new_loop_pre:
  %p_niln = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}
  %niln = load i64, ptr %p_niln, align 8
  br label %new_loop
new_loop:
  %nli = phi i64 [ 0, %new_loop_pre ], [ %nli_next, %new_loop ]
  %nli8 = shl i64 %nli, 3
  %nloff = add i64 %nli8, 8
  %nlp = getelementptr inbounds i8, ptr %objp, i64 %nloff
  store i64 %niln, ptr %nlp, align 8
  %nli_next = add nuw nsw i64 %nli, 1
  %nl_done = icmp eq i64 %nli_next, %n_f
  br i1 %nl_done, label %new_done, label %new_loop
new_done:
  %sp_n = getelementptr inbounds i64, ptr %sp, i64 1
  %ip_n = getelementptr inbounds i8, ptr %ip, i64 1
  %bc_n = load i8, ptr %ip_n, align 1
  %bi_n = zext i8 %bc_n to i64
  %sl_n = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %bi_n
  %fn_n = load ptr, ptr %sl_n, align 8
  %rn = musttail call ghccc i64 %fn_n(ptr %vm, ptr %ip_n, ptr %sp_n, ptr %fp, i64 %fs, i64 %method)
  ret i64 %rn

chk_at:
  ; 5. primitiveAt / primitiveStringAt (1 arg, installs atCache on opcode 112)
  %p_at = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_AT}
  %at_fn = load i64, ptr %p_at, align 8
  %p_sat = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_SAT}
  %sat_fn = load i64, ptr %p_sat, align 8
  %is_at = icmp eq i64 %pf, %at_fn
  %is_sat = icmp eq i64 %pf, %sat_fn
  %is_any_at = or i1 %is_at, %is_sat
  %at_ok0 = and i1 %is_any_at, %is_ac1
  %at_ok1 = and i1 %at_ok0, %r_is_ptr
  br i1 %at_ok1, label %try_at, label %chk_atput
try_at:
  %at_ix = load i64, ptr %sp, align 8
  %at_ixt = and i64 %at_ix, 7
  %at_smi = icmp eq i64 %at_ixt, 1
  br i1 %at_smi, label %try_at2, label %call_prim, !prof !0
try_at2:
  %arp = inttoptr i64 %rcvr to ptr
  %ahdr = load i32, ptr %arp, align 4
  %afmt0 = lshr i32 %ahdr, 24
  %afmt = and i32 %afmt0, 31
  %ans_p = getelementptr inbounds i8, ptr %arp, i64 7
  %ans8 = load i8, ptr %ans_p, align 1
  %ans_ovf = icmp eq i8 %ans8, -1
  br i1 %ans_ovf, label %at_ovf_ns, label %at_sm_ns, !prof !1
at_ovf_ns:
  %ans_p2 = getelementptr inbounds i8, ptr %arp, i64 -8
  %ans_raw = load i64, ptr %ans_p2, align 8
  %ans_big = and i64 %ans_raw, 72057594037927935
  br label %at_have_ns
at_sm_ns:
  %ans_sm = zext i8 %ans8 to i64
  br label %at_have_ns
at_have_ns:
  %ans = phi i64 [ %ans_big, %at_ovf_ns ], [ %ans_sm, %at_sm_ns ]
  %ai0 = ashr i64 %at_ix, 3
  %ai = sub i64 %ai0, 1
  %is_arr = icmp eq i32 %afmt, 2
  %is_arr_at = and i1 %is_arr, %is_at
  %arr_inb = icmp ult i64 %ai, %ans
  %arr_go = and i1 %is_arr_at, %arr_inb
  br i1 %arr_go, label %do_at_arr, label %try_at_byte
do_at_arr:
  ; Install atCache if opcode == 112 (cannot collide with 2-byte bc_send_ext/super_ext
  ; because 112 & 7 == 0 whereas ac == 1 here requires b & 7 == 1).
  %cur_op1 = load i8, ptr %ip, align 1
  %is112_a = icmp eq i8 %cur_op1, 112
  br i1 %is112_a, label %inst_at_arr, label %ld_at_arr
inst_at_arr:
  %p_ac1 = getelementptr inbounds i8, ptr %vm, i64 {OFF_AC}
  %ac1 = load ptr, ptr %p_ac1, align 8
  %sh1 = lshr i64 %rcvr, 1
  %ix1 = and i64 %sh1, 252
  %bo1 = shl i64 %ix1, 3
  %ce1 = getelementptr inbounds i8, ptr %ac1, i64 %bo1
  %ce1_1 = getelementptr inbounds i8, ptr %ce1, i64 8
  store i64 %rcvr, ptr %ce1_1, align 8
  %ce1_2 = getelementptr inbounds i8, ptr %ce1, i64 16
  store i64 %ans, ptr %ce1_2, align 8
  %ce1_3 = getelementptr inbounds i8, ptr %ce1, i64 24
  store i64 2, ptr %ce1_3, align 8
  %ce1_4 = getelementptr inbounds i8, ptr %ce1, i64 32
  store i64 0, ptr %ce1_4, align 8
  br label %ld_at_arr
ld_at_arr:
  %ai8 = shl i64 %ai, 3
  %aoff = add i64 %ai8, 8
  %aelp = getelementptr inbounds i8, ptr %arp, i64 %aoff
  %av = load i64, ptr %aelp, align 8
  %sp_a = getelementptr inbounds i64, ptr %sp, i64 2
  %ip_a = getelementptr inbounds i8, ptr %ip, i64 1
  %bc_a = load i8, ptr %ip_a, align 1
  %bi_a = zext i8 %bc_a to i64
  %sl_a = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %bi_a
  %fn_a = load ptr, ptr %sl_a, align 8
  %ra = musttail call ghccc i64 %fn_a(ptr %vm, ptr %ip_a, ptr %sp_a, ptr %fp, i64 %av, i64 %method)
  ret i64 %ra

try_at_byte:
  %afmt_hi = and i32 %afmt, -8
  %is_bfmt = icmp eq i32 %afmt_hi, 16
  br i1 %is_bfmt, label %chk_at_b_inb, label %at_fallback
chk_at_b_inb:
  %ans8x = shl i64 %ans, 3
  %afmt_lo = and i32 %afmt, 7
  %afmt_lo64 = zext i32 %afmt_lo to i64
  %blen = sub i64 %ans8x, %afmt_lo64
  %b_inb = icmp ult i64 %ai, %blen
  br i1 %b_inb, label %do_at_byte, label %at_fallback
do_at_byte:
  %cur_op2 = load i8, ptr %ip, align 1
  %is112_b = icmp eq i8 %cur_op2, 112
  br i1 %is112_b, label %inst_at_b, label %ld_at_b
inst_at_b:
  %p_ac2 = getelementptr inbounds i8, ptr %vm, i64 {OFF_AC}
  %ac2 = load ptr, ptr %p_ac2, align 8
  %sh2 = lshr i64 %rcvr, 1
  %ix2 = and i64 %sh2, 252
  %bo2 = shl i64 %ix2, 3
  %ce2 = getelementptr inbounds i8, ptr %ac2, i64 %bo2
  %ce2_1 = getelementptr inbounds i8, ptr %ce2, i64 8
  store i64 %rcvr, ptr %ce2_1, align 8
  %ce2_2 = getelementptr inbounds i8, ptr %ce2, i64 16
  store i64 %blen, ptr %ce2_2, align 8
  %afmt64 = zext i32 %afmt to i64
  %afmt_c = add i64 %afmt64, 32
  %cfmt = select i1 %is_at, i64 %afmt64, i64 %afmt_c
  %ce2_3 = getelementptr inbounds i8, ptr %ce2, i64 24
  store i64 %cfmt, ptr %ce2_3, align 8
  %ce2_4 = getelementptr inbounds i8, ptr %ce2, i64 32
  store i64 0, ptr %ce2_4, align 8
  br label %ld_at_b
ld_at_b:
  %boff = add i64 %ai, 8
  %belp = getelementptr inbounds i8, ptr %arp, i64 %boff
  %b8 = load i8, ptr %belp, align 1
  %b64 = zext i8 %b8 to i64
  %bsh = shl i64 %b64, 3
  %btag = select i1 %is_at, i64 1, i64 2
  %bv2 = or i64 %bsh, %btag
  %sp_b = getelementptr inbounds i64, ptr %sp, i64 2
  %ip_b = getelementptr inbounds i8, ptr %ip, i64 1
  %bc_b = load i8, ptr %ip_b, align 1
  %bi_b = zext i8 %bc_b to i64
  %sl_b = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %bi_b
  %fn_b = load ptr, ptr %sl_b, align 8
  %rb = musttail call ghccc i64 %fn_b(ptr %vm, ptr %ip_b, ptr %sp_b, ptr %fp, i64 %bv2, i64 %method)
  ret i64 %rb
at_fallback:
  %cur_op3 = load i8, ptr %ip, align 1
  %is112_f = icmp eq i8 %cur_op3, 112
  br i1 %is112_f, label %to_gen, label %call_prim

chk_atput:
  ; 6. primitiveAtPut / primitiveStringAtPut (2 args, installs atCache on opcode 113)
  %p_ap = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_ATPUT}
  %ap_fn = load i64, ptr %p_ap, align 8
  %p_sap = getelementptr inbounds i8, ptr %vm, i64 {OFF_PRIM_SATPUT}
  %sap_fn = load i64, ptr %p_sap, align 8
  %is_ap = icmp eq i64 %pf, %ap_fn
  %is_sap = icmp eq i64 %pf, %sap_fn
  %is_any_ap = or i1 %is_ap, %is_sap
  %is_ac2 = icmp eq i64 %ac, 2
  %ap_ok0 = and i1 %is_any_ap, %is_ac2
  %ap_ok1 = and i1 %ap_ok0, %r_is_ptr
  br i1 %ap_ok1, label %try_ap, label %call_prim
try_ap:
  %ap_ix_p = getelementptr inbounds i64, ptr %sp, i64 1
  %ap_ix = load i64, ptr %ap_ix_p, align 8
  %ap_v = load i64, ptr %sp, align 8
  %ap_ixt = and i64 %ap_ix, 7
  %ap_smi = icmp eq i64 %ap_ixt, 1
  %prp = inttoptr i64 %rcvr to ptr
  %phdr = load i32, ptr %prp, align 4
  %pimm = and i32 %phdr, 8388608
  %p_mut = icmp eq i32 %pimm, 0
  %ap_ok2 = and i1 %ap_smi, %p_mut
  br i1 %ap_ok2, label %try_ap2, label %call_prim, !prof !0
try_ap2:
  %pfmt0 = lshr i32 %phdr, 24
  %pfmt = and i32 %pfmt0, 31
  %pns_p = getelementptr inbounds i8, ptr %prp, i64 7
  %pns8 = load i8, ptr %pns_p, align 1
  %pns_ovf = icmp eq i8 %pns8, -1
  br i1 %pns_ovf, label %ap_ovf_ns, label %ap_sm_ns, !prof !1
ap_ovf_ns:
  %pns_p2 = getelementptr inbounds i8, ptr %prp, i64 -8
  %pns_raw = load i64, ptr %pns_p2, align 8
  %pns_big = and i64 %pns_raw, 72057594037927935
  br label %ap_have_ns
ap_sm_ns:
  %pns_sm = zext i8 %pns8 to i64
  br label %ap_have_ns
ap_have_ns:
  %pns = phi i64 [ %pns_big, %ap_ovf_ns ], [ %pns_sm, %ap_sm_ns ]
  %pi0 = ashr i64 %ap_ix, 3
  %pi = sub i64 %pi0, 1
  %p_is_arr = icmp eq i32 %pfmt, 2
  %p_arr_ap = and i1 %p_is_arr, %is_ap
  %p_inb = icmp ult i64 %pi, %pns
  %p_arr_go = and i1 %p_arr_ap, %p_inb
  br i1 %p_arr_go, label %ap_arr_wb, label %try_ap_byte
ap_arr_wb:
  ; Write barrier check before storing ap_v into rcvr
  %vtag_ap = and i64 %ap_v, 7
  %v_is_ptr = icmp eq i64 %vtag_ap, 0
  br i1 %v_is_ptr, label %ap_wb_chk, label %do_ap_arr
ap_wb_chk:
  %p_ps = getelementptr inbounds i8, ptr %vm, i64 {OFF_PERM_START}
  %ps_v = load i64, ptr %p_ps, align 8
  %is_pm = icmp uge i64 %rcvr, %ps_v
  br i1 %is_pm, label %ap_fallback, label %ap_wb_chk2, !prof !1
ap_wb_chk2:
  %p_sm = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPACE_MASK}
  %sm_v = load i64, ptr %p_sm, align 8
  %p_om = getelementptr inbounds i8, ptr %vm, i64 {OFF_OLD_MASK}
  %om_v = load i64, ptr %p_om, align 8
  %p_nm = getelementptr inbounds i8, ptr %vm, i64 {OFF_NEW_MASK}
  %nm_v = load i64, ptr %p_nm, align 8
  %p_ns_s = getelementptr inbounds i8, ptr %vm, i64 {OFF_NEW_START}
  %ns_sv = load i64, ptr %p_ns_s, align 8
  %rm_ap = and i64 %rcvr, %sm_v
  %vm_ap = and i64 %ap_v, %sm_v
  %c1 = icmp eq i64 %rm_ap, %om_v
  %c2 = icmp eq i64 %vm_ap, %nm_v
  %c3 = icmp uge i64 %ap_v, %ns_sv
  %hr_ap = and i32 %phdr, 536870912
  %c4 = icmp eq i32 %hr_ap, 0
  %ca = and i1 %c1, %c2
  %cb_ = and i1 %c3, %c4
  %need_wb = and i1 %ca, %cb_
  br i1 %need_wb, label %ap_fallback, label %do_ap_arr, !prof !1
do_ap_arr:
  %cur_op4 = load i8, ptr %ip, align 1
  %is113_a = icmp eq i8 %cur_op4, 113
  br i1 %is113_a, label %inst_ap_arr, label %st_ap_arr
inst_ap_arr:
  %p_ac3 = getelementptr inbounds i8, ptr %vm, i64 {OFF_AC}
  %ac3 = load ptr, ptr %p_ac3, align 8
  %sh3 = lshr i64 %rcvr, 1
  %ix3 = and i64 %sh3, 252
  %bo3 = shl i64 %ix3, 3
  %bo3p = add i64 %bo3, 2048
  %ce3 = getelementptr inbounds i8, ptr %ac3, i64 %bo3p
  %ce3_1 = getelementptr inbounds i8, ptr %ce3, i64 8
  store i64 %rcvr, ptr %ce3_1, align 8
  %ce3_2 = getelementptr inbounds i8, ptr %ce3, i64 16
  store i64 %pns, ptr %ce3_2, align 8
  %ce3_3 = getelementptr inbounds i8, ptr %ce3, i64 24
  store i64 2, ptr %ce3_3, align 8
  %ce3_4 = getelementptr inbounds i8, ptr %ce3, i64 32
  store i64 0, ptr %ce3_4, align 8
  br label %st_ap_arr
st_ap_arr:
  %pi8 = shl i64 %pi, 3
  %poff = add i64 %pi8, 8
  %pelp = getelementptr inbounds i8, ptr %prp, i64 %poff
  store i64 %ap_v, ptr %pelp, align 8
  %sp_p1 = getelementptr inbounds i64, ptr %sp, i64 3
  %ip_p1 = getelementptr inbounds i8, ptr %ip, i64 1
  %bc_p1 = load i8, ptr %ip_p1, align 1
  %bi_p1 = zext i8 %bc_p1 to i64
  %sl_p1 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %bi_p1
  %fn_p1 = load ptr, ptr %sl_p1, align 8
  %rp1_r = musttail call ghccc i64 %fn_p1(ptr %vm, ptr %ip_p1, ptr %sp_p1, ptr %fp, i64 %ap_v, i64 %method)
  ret i64 %rp1_r

try_ap_byte:
  %pfmt_hi = and i32 %pfmt, -8
  %p_bfmt = icmp eq i32 %pfmt_hi, 16
  br i1 %p_bfmt, label %chk_ap_b, label %ap_fallback
chk_ap_b:
  %pns8x = shl i64 %pns, 3
  %pfmt_lo = and i32 %pfmt, 7
  %pfmt_lo64 = zext i32 %pfmt_lo to i64
  %pblen = sub i64 %pns8x, %pfmt_lo64
  %pb_inb = icmp ult i64 %pi, %pblen
  %want_vt = select i1 %is_ap, i64 1, i64 2
  %vt_ap = and i64 %ap_v, 7
  %vt_ok = icmp eq i64 %vt_ap, %want_vt
  %bv_val = lshr i64 %ap_v, 3
  %bv_ok = icmp ult i64 %bv_val, 256
  %pb_ok0 = and i1 %pb_inb, %vt_ok
  %pb_ok = and i1 %pb_ok0, %bv_ok
  br i1 %pb_ok, label %do_ap_byte, label %ap_fallback
do_ap_byte:
  %cur_op5 = load i8, ptr %ip, align 1
  %is113_b = icmp eq i8 %cur_op5, 113
  br i1 %is113_b, label %inst_ap_b, label %st_ap_b
inst_ap_b:
  %p_ac4 = getelementptr inbounds i8, ptr %vm, i64 {OFF_AC}
  %ac4 = load ptr, ptr %p_ac4, align 8
  %sh4 = lshr i64 %rcvr, 1
  %ix4 = and i64 %sh4, 252
  %bo4 = shl i64 %ix4, 3
  %bo4p = add i64 %bo4, 2048
  %ce4 = getelementptr inbounds i8, ptr %ac4, i64 %bo4p
  %ce4_1 = getelementptr inbounds i8, ptr %ce4, i64 8
  store i64 %rcvr, ptr %ce4_1, align 8
  %ce4_2 = getelementptr inbounds i8, ptr %ce4, i64 16
  store i64 %pblen, ptr %ce4_2, align 8
  %pfmt64 = zext i32 %pfmt to i64
  %pfmt_c = add i64 %pfmt64, 32
  %pcfmt = select i1 %is_ap, i64 %pfmt64, i64 %pfmt_c
  %ce4_3 = getelementptr inbounds i8, ptr %ce4, i64 24
  store i64 %pcfmt, ptr %ce4_3, align 8
  %ce4_4 = getelementptr inbounds i8, ptr %ce4, i64 32
  store i64 0, ptr %ce4_4, align 8
  br label %st_ap_b
st_ap_b:
  %pboff = add i64 %pi, 8
  %pbelp = getelementptr inbounds i8, ptr %prp, i64 %pboff
  %pb8 = trunc i64 %bv_val to i8
  store i8 %pb8, ptr %pbelp, align 1
  %sp_p2 = getelementptr inbounds i64, ptr %sp, i64 3
  %ip_p2 = getelementptr inbounds i8, ptr %ip, i64 1
  %bc_p2 = load i8, ptr %ip_p2, align 1
  %bi_p2 = zext i8 %bc_p2 to i64
  %sl_p2 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %bi_p2
  %fn_p2 = load ptr, ptr %sl_p2, align 8
  %rp2_r = musttail call ghccc i64 %fn_p2(ptr %vm, ptr %ip_p2, ptr %sp_p2, ptr %fp, i64 %ap_v, i64 %method)
  ret i64 %rp2_r

ap_fallback:
  %cur_op6 = load i8, ptr %ip, align 1
  %is113_f = icmp eq i8 %cur_op6, 113
  br i1 %is113_f, label %to_gen, label %call_prim

to_gen:
  %rg = musttail call ghccc i64 @llvmir_thunk_generic_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %rg

call_prim:
  %rcp = musttail call ghccc i64 @llvmir_thunk_call_prim(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %mc_int, i64 %method)
  ret i64 %rcp
}}
"""


def emit_send_helper(name: str, fixed_nargs: Optional[int], is_super: bool = False, jit: bool = False) -> str:
    """Emit a specialized 3-probe methodCache send helper (0, 1, 2, dyn, or super)."""
    linkage = "dso_local" if jit else "internal"
    out: List[str] = [
        f"define {linkage} ghccc i64 @{name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %sel, i64 %method) nounwind {{"
    ]
    if fixed_nargs is not None:
        if fixed_nargs == 0:
            out.append("  %rcvr = load i64, ptr %sp, align 8")
        else:
            out.append(f"  %p_rcvr = getelementptr inbounds i64, ptr %sp, i64 {fixed_nargs}")
            out.append("  %rcvr = load i64, ptr %p_rcvr, align 8")
    else:
        out.append(f"  %p_acp = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARGC_P}")
        out.append("  %acp = load ptr, ptr %p_acp, align 8")
        out.append("  %nargs = load i64, ptr %acp, align 8")
        out.append("  %p_rcvr = getelementptr inbounds i64, ptr %sp, i64 %nargs")
        out.append("  %rcvr = load i64, ptr %p_rcvr, align 8")

    if is_super:
        out.append(f"  %p_st = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}")
        out.append("  %ctag = load i64, ptr %p_st, align 8")
        out.append("  br label %probe")
    else:
        out.append("  %tag0 = and i64 %rcvr, 7")
        out.append("  %is_imm = icmp ne i64 %tag0, 0")
        out.append("  br i1 %is_imm, label %probe, label %load_cls")
        out.append("load_cls:")
        out.append("  %rptr = inttoptr i64 %rcvr to ptr")
        out.append("  %rh = load i32, ptr %rptr, align 4")
        out.append("  %rci = and i32 %rh, 4194303")
        out.append("  %rci64 = zext i32 %rci to i64")
        out.append("  br label %probe")

    out.append("probe:")
    if not is_super:
        out.append("  %ctag = phi i64 [ %tag0, %0 ], [ %rci64, %load_cls ]")
    # 3-probe hash: h = (uint32_t)sel ^ ((uint32_t)ctag << 3)
    out.append("  %sel32 = trunc i64 %sel to i32")
    out.append("  %ct32 = trunc i64 %ctag to i32")
    out.append("  %ctsh = shl i32 %ct32, 3")
    out.append("  %h = xor i32 %sel32, %ctsh")
    out.append(f"  %p_mc = getelementptr inbounds i8, ptr %vm, i64 {OFF_MC}")
    out.append("  %mc_base = load ptr, ptr %p_mc, align 8")

    for p_idx in range(3):
        if p_idx == 0:
            h_var = "%h"
        else:
            h_var = f"%h{p_idx}"
            out.append(f"  {h_var} = lshr i32 %h, {p_idx}")
        out.append(f"  %m{p_idx} = and i32 {h_var}, 32760")
        out.append(f"  %m64_{p_idx} = zext i32 %m{p_idx} to i64")
        out.append(f"  %bo{p_idx} = shl i64 %m64_{p_idx}, 3")
        out.append(f"  %e{p_idx} = getelementptr inbounds i8, ptr %mc_base, i64 %bo{p_idx}")
        out.append(f"  %es{p_idx}_p = getelementptr inbounds i8, ptr %e{p_idx}, i64 8")
        out.append(f"  %es{p_idx} = load i64, ptr %es{p_idx}_p, align 8")
        out.append(f"  %ec{p_idx}_p = getelementptr inbounds i8, ptr %e{p_idx}, i64 16")
        out.append(f"  %ec{p_idx} = load i64, ptr %ec{p_idx}_p, align 8")
        out.append(f"  %ms{p_idx} = icmp eq i64 %es{p_idx}, %sel")
        out.append(f"  %mc{p_idx} = icmp eq i64 %ec{p_idx}, %ctag")
        out.append(f"  %hit{p_idx} = and i1 %ms{p_idx}, %mc{p_idx}")
        nxt = f"probe{p_idx + 1}" if p_idx < 2 else "miss"
        prof = ", !prof !0" if p_idx == 0 else ""
        out.append(f"  br i1 %hit{p_idx}, label %hit, label %{nxt}{prof}")
        if p_idx < 2:
            out.append(f"probe{p_idx + 1}:")

    # Miss -> cold send_miss thunk
    out.append("miss:")
    if fixed_nargs is not None:
        out.append(f"  %p_acpm = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARGC_P}")
        out.append("  %acpm = load ptr, ptr %p_acpm, align 8")
        out.append(f"  store i64 {fixed_nargs}, ptr %acpm, align 8")
    out.append(f"  %p_ctm = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}")
    out.append("  store i64 %ctag, ptr %p_ctm, align 8")
    out.append("  %rmiss = musttail call ghccc i64 @llvmir_thunk_send_miss(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %sel, i64 %method)")
    out.append("  ret i64 %rmiss")

    # Hit!
    out.append("hit:")
    out.append("  %entry = phi ptr [ %e0, %probe ], [ %e1, %probe1 ], [ %e2, %probe2 ]")
    out.append("  %p_pf = getelementptr inbounds i8, ptr %entry, i64 32")
    out.append("  %pf = load i64, ptr %p_pf, align 8")
    out.append("  %is_pure = icmp eq i64 %pf, 0")
    out.append("  br i1 %is_pure, label %activate_method, label %check_quick, !prof !0")

    # Fast pure-Smalltalk method activation on real StackPage
    out.append("activate_method:")
    out.append("  %p_nn = getelementptr inbounds i8, ptr %entry, i64 44")
    out.append("  %nn = load i32, ptr %p_nn, align 4")
    out.append("  %is_special_m = icmp eq i32 %nn, 255")
    out.append("  br i1 %is_special_m, label %to_call_prim, label %push_frame, !prof !1")
    out.append("push_frame:")
    out.append("  %p_nm = getelementptr inbounds i8, ptr %entry, i64 24")
    out.append("  %nm = load i64, ptr %p_nm, align 8")
    out.append("  %p_ipo = getelementptr inbounds i8, ptr %entry, i64 40")
    out.append("  %ipo32 = load i32, ptr %p_ipo, align 4")
    out.append("  %p_fl = getelementptr inbounds i8, ptr %entry, i64 48")
    out.append("  %fl32 = load i32, ptr %p_fl, align 4")
    out.append(f"  %p_nil = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}")
    out.append("  %nil = load i64, ptr %p_nil, align 8")
    out.append("  %sp1 = getelementptr inbounds i8, ptr %sp, i64 -48")
    out.append("  %f40 = getelementptr inbounds i8, ptr %sp1, i64 40")
    out.append("  store ptr %ip, ptr %f40, align 8")
    out.append("  %f32 = getelementptr inbounds i8, ptr %sp1, i64 32")
    out.append("  store ptr %fp, ptr %f32, align 8")
    out.append("  %f24 = getelementptr inbounds i8, ptr %sp1, i64 24")
    out.append("  store i64 %nm, ptr %f24, align 8")
    out.append("  %f16 = getelementptr inbounds i8, ptr %sp1, i64 16")
    out.append("  store i64 %nil, ptr %f16, align 8")
    out.append("  %fl64 = zext i32 %fl32 to i64")
    out.append("  %f8 = getelementptr inbounds i8, ptr %sp1, i64 8")
    out.append("  store i64 %fl64, ptr %f8, align 8")
    out.append("  store i64 %rcvr, ptr %sp1, align 8")
    out.append("  %has_nils = icmp ne i32 %nn, 0")
    out.append("  br i1 %has_nils, label %nil_loop, label %after_nils, !prof !1")
    out.append("nil_loop:")
    out.append("  %ni = phi i32 [ %nn, %push_frame ], [ %ni_dec, %nil_loop ]")
    out.append("  %sp_l = phi ptr [ %sp1, %push_frame ], [ %sp_l1, %nil_loop ]")
    out.append("  %sp_l1 = getelementptr inbounds i64, ptr %sp_l, i64 -1")
    out.append("  store i64 %nil, ptr %sp_l1, align 8")
    out.append("  %ni_dec = add i32 %ni, -1")
    out.append("  %n_more = icmp ne i32 %ni_dec, 0")
    out.append("  br i1 %n_more, label %nil_loop, label %after_nils, !llvm.loop !2")
    out.append("after_nils:")
    out.append("  %sp2 = phi ptr [ %sp1, %push_frame ], [ %sp_l1, %nil_loop ]")
    out.append("  %nm_ptr = inttoptr i64 %nm to ptr")
    out.append("  %ipo64 = zext i32 %ipo32 to i64")
    out.append("  %new_ip = getelementptr inbounds i8, ptr %nm_ptr, i64 %ipo64")
    out.append(f"  %p_limp = getelementptr inbounds i8, ptr %vm, i64 {OFF_STACK_LIM_P}")
    out.append("  %limp = load ptr, ptr %p_limp, align 8")
    out.append("  %lim = load volatile ptr, ptr %limp, align 8")
    out.append("  %ovf = icmp ult ptr %sp2, %lim")
    out.append("  br i1 %ovf, label %do_ovf, label %do_disp, !prof !1")
    out.append("do_ovf:")
    out.append("  %ro = musttail call ghccc i64 @llvmir_thunk_overflow(ptr %vm, ptr %new_ip, ptr %sp2, ptr %f32, i64 0, i64 %nm)")
    out.append("  ret i64 %ro")
    out.append("do_disp:")
    if jit:
        # Check Pass 2 JIT entry in methodCache[+56] (same 64-byte cache line!)
        out.append("  %p_je = getelementptr inbounds i8, ptr %entry, i64 56")
        out.append("  %je = load ptr, ptr %p_je, align 8")
        out.append("  %has_je = icmp ne ptr %je, null")
        out.append("  br i1 %has_je, label %go_jit, label %chk_tierup, !prof !0")
        out.append("go_jit:")
        out.append("  %rj = musttail call ghccc i64 %je(ptr %vm, ptr %new_ip, ptr %sp2, ptr %f32, i64 0, i64 %nm)")
        out.append("  ret i64 %rj")
        out.append("chk_tierup:")
        out.append("  %p_hc = getelementptr inbounds i8, ptr %entry, i64 52")
        out.append("  %hc = load i32, ptr %p_hc, align 4")
        out.append("  %hc_dec = add i32 %hc, -1")
        out.append("  store i32 %hc_dec, ptr %p_hc, align 4")
        out.append("  %do_comp = icmp eq i32 %hc_dec, 0")
        out.append("  br i1 %do_comp, label %go_compile, label %go_p1, !prof !1")
        out.append("go_compile:")
        out.append("  %mc_ic = ptrtoint ptr %entry to i64")
        out.append("  %rc_ = musttail call ghccc i64 @llvmir_jit_thunk_compile(ptr %vm, ptr %new_ip, ptr %sp2, ptr %f32, i64 %mc_ic, i64 %nm)")
        out.append("  ret i64 %rc_")
        out.append("go_p1:")
    out.append("  %bc = load i8, ptr %new_ip, align 1")
    out.append("  %bidx = zext i8 %bc to i64")
    out.append("  %dslot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %bidx")
    out.append("  %dfn = load ptr, ptr %dslot, align 8")
    out.append("  %rd = musttail call ghccc i64 %dfn(ptr %vm, ptr %new_ip, ptr %sp2, ptr %f32, i64 0, i64 %nm)")
    out.append("  ret i64 %rd")

    # Quick primitives (256..519: ^self, ^true, ^false, ^nil, ^-1..2, ^ivarN)
    out.append("check_quick:")
    out.append("  %is_quick = icmp ule i64 %pf, 519")
    out.append("  br i1 %is_quick, label %do_quick, label %to_hot_prim")
    out.append("do_quick:")
    out.append("  %is_ivar = icmp uge i64 %pf, 264")
    out.append("  br i1 %is_ivar, label %quick_ivar, label %quick_const, !prof !0")
    out.append("quick_ivar:")
    out.append("  %iv_i = sub i64 %pf, 264")
    out.append("  %iv_8 = shl i64 %iv_i, 3")
    out.append("  %iv_off = add i64 %iv_8, 8")
    out.append("  %qrp = inttoptr i64 %rcvr to ptr")
    out.append("  %qivp = getelementptr inbounds i8, ptr %qrp, i64 %iv_off")
    out.append("  %qiv = load i64, ptr %qivp, align 8")
    out.append("  br label %quick_ret")
    out.append("quick_const:")
    out.append("  %is_self = icmp eq i64 %pf, 256")
    out.append("  br i1 %is_self, label %quick_ret, label %qc_t")
    out.append("qc_t:")
    out.append("  %is_t = icmp eq i64 %pf, 257")
    out.append(f"  %p_qt = getelementptr inbounds i8, ptr %vm, i64 {OFF_TRUE}")
    out.append("  %qt = load i64, ptr %p_qt, align 8")
    out.append("  br i1 %is_t, label %quick_ret, label %qc_f")
    out.append("qc_f:")
    out.append("  %is_f = icmp eq i64 %pf, 258")
    out.append(f"  %p_qf = getelementptr inbounds i8, ptr %vm, i64 {OFF_FALSE}")
    out.append("  %qf = load i64, ptr %p_qf, align 8")
    out.append("  br i1 %is_f, label %quick_ret, label %qc_n")
    out.append("qc_n:")
    out.append("  %is_n = icmp eq i64 %pf, 259")
    out.append(f"  %p_qn = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}")
    out.append("  %qn = load i64, ptr %p_qn, align 8")
    out.append("  br i1 %is_n, label %quick_ret, label %qc_smi")
    out.append("qc_smi:")
    out.append("  %qs0 = sub i64 %pf, 261")
    out.append("  %qs1 = shl i64 %qs0, 3")
    out.append("  %qs = or i64 %qs1, 1")
    out.append("  br label %quick_ret")
    out.append("quick_ret:")
    out.append("  %qval = phi i64 [ %qiv, %quick_ivar ], [ %rcvr, %quick_const ], [ %qt, %qc_t ], [ %qf, %qc_f ], [ %qn, %qc_n ], [ %qs, %qc_smi ]")
    out.append("  %sp_q = getelementptr inbounds i64, ptr %sp, i64 1")
    out.append("  %ip_q = getelementptr inbounds i8, ptr %ip, i64 1")
    if jit:
        out.append("  %rq = musttail call ghccc i64 @llvmir_jit_resume_s1(ptr %vm, ptr %ip_q, ptr %sp_q, ptr %fp, i64 %qval, i64 %method)")
        out.append("  ret i64 %rq")
    else:
        out.append("  %bc_q = load i8, ptr %ip_q, align 1")
        out.append("  %bi_q = zext i8 %bc_q to i64")
        out.append("  %sl_q = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %bi_q")
        out.append("  %fn_q = load ptr, ptr %sl_q, align 8")
        out.append("  %rq = musttail call ghccc i64 %fn_q(ptr %vm, ptr %ip_q, ptr %sp_q, ptr %fp, i64 %qval, i64 %method)")
        out.append("  ret i64 %rq")

    # Hot primitives / C primitives
    out.append("to_hot_prim:")
    if fixed_nargs is not None:
        out.append(f"  %p_acph = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARGC_P}")
        out.append("  %acph = load ptr, ptr %p_acph, align 8")
        out.append(f"  store i64 {fixed_nargs}, ptr %acph, align 8")
    out.append("  %mc_i1 = ptrtoint ptr %entry to i64")
    out.append("  %rhp = musttail call ghccc i64 @llvmir_send_hot_prim(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %mc_i1, i64 %method)")
    out.append("  ret i64 %rhp")

    out.append("to_call_prim:")
    if fixed_nargs is not None:
        out.append(f"  %p_acpc = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARGC_P}")
        out.append("  %acpc = load ptr, ptr %p_acpc, align 8")
        out.append(f"  store i64 {fixed_nargs}, ptr %acpc, align 8")
    out.append("  %mc_i2 = ptrtoint ptr %entry to i64")
    out.append("  %rcp = musttail call ghccc i64 @llvmir_thunk_call_prim(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %mc_i2, i64 %method)")
    out.append("  ret i64 %rcp")

    out.append("}")
    return "\n".join(out)


JIT_EXPORTED_SHARED_FNS = (
    "llvmir_thunk_generic_s0",
    "llvmir_thunk_generic_s1",
    "llvmir_thunk_arith_mixed_s0",
    "llvmir_thunk_arith_mixed_s1",
    "llvmir_thunk_float_box",
    "llvmir_thunk_marry_this_context",
    "llvmir_thunk_marry_for_closure",
    "llvmir_thunk_context_ivar",
    "llvmir_thunk_overflow",
    "llvmir_thunk_events",
    "llvmir_thunk_return",
    "llvmir_thunk_caller_return",
    "llvmir_closure_0",
    "llvmir_closure_1",
)

JIT_BRIDGE_IR = f"""
; =========================================================================
; Pass 2 Copy-and-Patch JIT Runtime Bridge Thunks (permanent in interp_pass1.o)
; =========================================================================
declare i32 @llvmir_rt_jit_compile(ptr, ptr, ptr, ptr, i64, ptr) cold noinline nounwind
declare i32 @llvmir_rt_jit_compile_block(ptr, ptr, ptr, ptr, i64) cold noinline nounwind
declare i32 @llvmir_rt_jit_pic_miss(ptr, ptr, ptr, ptr, i64, i64) cold noinline nounwind
declare ptr @llvmir_rt_jit_return_miss(ptr, ptr, i64) cold noinline nounwind

; Fast State-1 resume helper: if caller_ip (= ip - 1) is in ReturnMap, jump straight
; back into the JITted caller; otherwise dispatch Pass 1 vm_dispatch_s1.
define internal ghccc i64 @llvmir_jit_resume_s1(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
  %cip = getelementptr inbounds i8, ptr %ip, i64 -1
  %p_rm = getelementptr inbounds i8, ptr %vm, i64 {OFF_RETMAP}
  %rm = load ptr, ptr %p_rm, align 8
  %cip_i = ptrtoint ptr %cip to i64
  %cip_hi = lshr i64 %cip_i, 13
  %rh = xor i64 %cip_i, %cip_hi
  %ix = and i64 %rh, 8191
  %bo = shl i64 %ix, 4
  %re = getelementptr inbounds i8, ptr %rm, i64 %bo
  %re_ip = load ptr, ptr %re, align 8
  %hit = icmp eq ptr %re_ip, %cip
  br i1 %hit, label %go_jit, label %go_p1, !prof !0
go_jit:
  %p_rpc = getelementptr inbounds i8, ptr %re, i64 8
  %rpc = load ptr, ptr %p_rpc, align 8
  %rj = musttail call ghccc i64 %rpc(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %rj
go_p1:
  %bc = load i8, ptr %ip, align 1
  %bi = zext i8 %bc to i64
  %sl = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %bi
  %fn = load ptr, ptr %sl, align 8
  %r1 = musttail call ghccc i64 %fn(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %r1
}}

define dso_local ghccc i64 @llvmir_jit_thunk_return_miss(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) cold noinline nounwind {{
  %res = call ptr @llvmir_rt_jit_return_miss(ptr %vm, ptr %ip, i64 %method)
  %ok = icmp ne ptr %res, null
  br i1 %ok, label %go_jit, label %go_p1
go_jit:
  %rj = musttail call ghccc i64 %res(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %rj
go_p1:
  %bc = load i8, ptr %ip, align 1
  %bi = zext i8 %bc to i64
  %sl = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %bi
  %fn = load ptr, ptr %sl, align 8
  %r1 = musttail call ghccc i64 %fn(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %r1
}}

define internal ghccc i64 @llvmir_jit_thunk_compile(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %mc_int, i64 %method) cold noinline nounwind {{
  %mc = inttoptr i64 %mc_int to ptr
  %ok = call i32 @llvmir_rt_jit_compile(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, ptr %mc)
  %is_ok = icmp ne i32 %ok, 0
  br i1 %is_ok, label %go_jit, label %go_p1
go_jit:
  %p_je = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_OUTENT}
  %je = load ptr, ptr %p_je, align 8
  %rj = musttail call ghccc i64 %je(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %rj
go_p1:
  %bc = load i8, ptr %ip, align 1
  %bi = zext i8 %bc to i64
  %sl = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %bi
  %fn = load ptr, ptr %sl, align 8
  %r1 = musttail call ghccc i64 %fn(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r1
}}

define internal ghccc i64 @llvmir_jit_thunk_compile_block(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) cold noinline nounwind {{
  %ok = call i32 @llvmir_rt_jit_compile_block(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method)
  %is_ok = icmp ne i32 %ok, 0
  br i1 %is_ok, label %go_jit, label %go_p1
go_jit:
  %p_je = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_OUTENT}
  %je = load ptr, ptr %p_je, align 8
  %rj = musttail call ghccc i64 %je(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %rj
go_p1:
  %bc = load i8, ptr %ip, align 1
  %bi = zext i8 %bc to i64
  %sl = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %bi
  %fn = load ptr, ptr %sl, align 8
  %r1 = musttail call ghccc i64 %fn(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r1
}}

define dso_local ghccc i64 @llvmir_jit_thunk_pic_miss(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %sel, i64 %method) cold noinline nounwind {{
  %mode = call i32 @llvmir_rt_jit_pic_miss(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, i64 %sel)
  %p_ip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %nip = load ptr, ptr %p_ip, align 8
  %p_sp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %nsp = load ptr, ptr %p_sp, align 8
  %p_fp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %nfp = load ptr, ptr %p_fp, align 8
  %p_m = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %nm = load i64, ptr %p_m, align 8
  switch i32 %mode, label %m_p1_s0 [
    i32 1, label %m_p1_s1
    i32 2, label %m_jit_s0
    i32 3, label %m_jit_s1
  ]
m_jit_s0:
  %p_je0 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_OUTENT}
  %je0 = load ptr, ptr %p_je0, align 8
  %rj0 = musttail call ghccc i64 %je0(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %rj0
m_jit_s1:
  %p_je1 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_OUTENT}
  %je1 = load ptr, ptr %p_je1, align 8
  %p_t1 = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  %nt1 = load i64, ptr %p_t1, align 8
  %rj1 = musttail call ghccc i64 %je1(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 %nt1, i64 %nm)
  ret i64 %rj1
m_p1_s1:
  %p_t2 = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  %nt2 = load i64, ptr %p_t2, align 8
  %bc1 = load i8, ptr %nip, align 1
  %bi1 = zext i8 %bc1 to i64
  %sl1 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %bi1
  %fn1 = load ptr, ptr %sl1, align 8
  %r1 = musttail call ghccc i64 %fn1(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 %nt2, i64 %nm)
  ret i64 %r1
m_p1_s0:
  %bc0 = load i8, ptr %nip, align 1
  %bi0 = zext i8 %bc0 to i64
  %sl0 = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %bi0
  %fn0 = load ptr, ptr %sl0, align 8
  %r0 = musttail call ghccc i64 %fn0(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %r0
}}

; Installed in PIC slot target_entry while callee is not yet compiled.
; Called from send_pic via hardware `call` BEFORE frame push (its asm wrapper
; resets %rsp = vm->jitBaseRsp!). Pushes the real StackPage frame, checks
; stackLimit, checks jitMethodTable (in case callee compiled via another site),
; ticks tier-up counter, or dispatches Pass 1 at callee's first bytecode.
define dso_local ghccc i64 @llvmir_jit_callee_tierup_stub(ptr %vm, ptr %caller_ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %method) nounwind {{
  %mp = inttoptr i64 %method to ptr
  %p_hd = getelementptr inbounds i8, ptr %mp, i64 8
  %hd = load i64, ptr %p_hd, align 8
  %lbytes = and i64 %hd, 262136
  %ip_off = add i64 %lbytes, 16
  %new_ip = getelementptr inbounds i8, ptr %mp, i64 %ip_off
  %na_sh = lshr i64 %hd, 27
  %na = and i64 %na_sh, 15
  %nt_sh = lshr i64 %hd, 21
  %nt = and i64 %nt_sh, 63
  %has_ex = icmp ugt i64 %nt, %na
  %diff = sub i64 %nt, %na
  %nn64 = select i1 %has_ex, i64 %diff, i64 0
  %nn = trunc i64 %nn64 to i32
  %is_na0 = icmp eq i64 %na, 0
  br i1 %is_na0, label %push_rcvr, label %frame_base
push_rcvr:
  %sp_r = getelementptr inbounds i64, ptr %sp, i64 -1
  store i64 %rcvr, ptr %sp_r, align 8
  br label %frame_base
frame_base:
  %sp0 = phi ptr [ %sp_r, %push_rcvr ], [ %sp, %0 ]
  %p_nil = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}
  %nil = load i64, ptr %p_nil, align 8
  %sp1 = getelementptr inbounds i8, ptr %sp0, i64 -48
  %f40 = getelementptr inbounds i8, ptr %sp1, i64 40
  store ptr %caller_ip, ptr %f40, align 8
  %f32 = getelementptr inbounds i8, ptr %sp1, i64 32
  store ptr %fp, ptr %f32, align 8
  %f24 = getelementptr inbounds i8, ptr %sp1, i64 24
  store i64 %method, ptr %f24, align 8
  %f16 = getelementptr inbounds i8, ptr %sp1, i64 16
  store i64 %nil, ptr %f16, align 8
  %na_fl = shl i64 %na, 8
  %fl = or i64 %na_fl, 1
  %f8 = getelementptr inbounds i8, ptr %sp1, i64 8
  store i64 %fl, ptr %f8, align 8
  store i64 %rcvr, ptr %sp1, align 8
  %has_nils = icmp ne i32 %nn, 0
  br i1 %has_nils, label %nil_loop, label %after_nils, !prof !1
nil_loop:
  %ni = phi i32 [ %nn, %frame_base ], [ %ni_dec, %nil_loop ]
  %sp_l = phi ptr [ %sp1, %frame_base ], [ %sp_l1, %nil_loop ]
  %sp_l1 = getelementptr inbounds i64, ptr %sp_l, i64 -1
  store i64 %nil, ptr %sp_l1, align 8
  %ni_dec = add i32 %ni, -1
  %n_more = icmp ne i32 %ni_dec, 0
  br i1 %n_more, label %nil_loop, label %after_nils, !llvm.loop !2
after_nils:
  %sp2 = phi ptr [ %sp1, %frame_base ], [ %sp_l1, %nil_loop ]
  %p_limp = getelementptr inbounds i8, ptr %vm, i64 {OFF_STACK_LIM_P}
  %limp = load ptr, ptr %p_limp, align 8
  %lim = load volatile ptr, ptr %limp, align 8
  %ovf = icmp ult ptr %sp2, %lim
  br i1 %ovf, label %do_ovf, label %chk_mtbl, !prof !1
do_ovf:
  %ro = musttail call ghccc i64 @llvmir_thunk_overflow(ptr %vm, ptr %new_ip, ptr %sp2, ptr %f32, i64 0, i64 %method)
  ret i64 %ro
chk_mtbl:
  %p_mt = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_MTBL}
  %mt = load ptr, ptr %p_mt, align 8
  %sh = lshr i64 %method, 4
  %ix = and i64 %sh, 4095
  %bo = shl i64 %ix, 4
  %me = getelementptr inbounds i8, ptr %mt, i64 %bo
  %mm = load i64, ptr %me, align 8
  %hit = icmp eq i64 %mm, %method
  br i1 %hit, label %go_jit, label %chk_cnt, !prof !0
go_jit:
  %p_mc = getelementptr inbounds i8, ptr %me, i64 8
  %mc = load ptr, ptr %p_mc, align 8
  %rj = musttail call ghccc i64 %mc(ptr %vm, ptr %new_ip, ptr %sp2, ptr %f32, i64 0, i64 %method)
  ret i64 %rj
chk_cnt:
  %p_bc = getelementptr inbounds i8, ptr %vm, i64 {OFF_BLK_CNTS}
  %bcnt = load ptr, ptr %p_bc, align 8
  %cix = and i64 %sh, 1023
  %cp = getelementptr inbounds i32, ptr %bcnt, i64 %cix
  %cv = load i32, ptr %cp, align 4
  %cv1 = add i32 %cv, 1
  store i32 %cv1, ptr %cp, align 4
  %hot = icmp eq i32 %cv1, 16
  br i1 %hot, label %do_comp, label %go_p1, !prof !1
do_comp:
  %rc = musttail call ghccc i64 @llvmir_jit_thunk_compile_block(ptr %vm, ptr %new_ip, ptr %sp2, ptr %f32, i64 0, i64 %method)
  ret i64 %rc
go_p1:
  %b = load i8, ptr %new_ip, align 1
  %bi = zext i8 %b to i64
  %sl = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %bi
  %fn = load ptr, ptr %sl, align 8
  %r1 = musttail call ghccc i64 %fn(ptr %vm, ptr %new_ip, ptr %sp2, ptr %f32, i64 0, i64 %method)
  ret i64 %r1
}}
"""


def transform_shared_runtime_for_jit(ir: str) -> str:
    # 1. Export thunks/closure helpers referenced by Pass 2 stencils
    for fn in JIT_EXPORTED_SHARED_FNS:
        old = f"define internal ghccc i64 @{fn}("
        new = f"define dso_local ghccc i64 @{fn}("
        assert old in ir, f"missing {old}"
        ir = ir.replace(old, new, 1)

    # 2. Allow llvmir_thunk_overflow and llvmir_thunk_events to resume directly in JIT (OSR)
    for th in ("llvmir_thunk_overflow", "llvmir_thunk_events"):
        marker = f"define dso_local ghccc i64 @{th}("
        i = ir.index(marker)
        j = ir.index("\n}\n", i)
        seg = ir[i:j]
        old_tail = (
            "  %bc = load i8, ptr %nip, align 1\n"
            "  %idx = zext i8 %bc to i64\n"
            "  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx\n"
            "  %fn = load ptr, ptr %slot, align 8\n"
            "  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)\n"
            "  ret i64 %r"
        )
        new_tail = (
            f"  %p_je = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_OUTENT}\n"
            "  %je = load ptr, ptr %p_je, align 8\n"
            "  %has_je = icmp ne ptr %je, null\n"
            "  br i1 %has_je, label %go_jit, label %go_p1, !prof !0\n"
            "go_jit:\n"
            "  %rj = musttail call ghccc i64 %je(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)\n"
            "  ret i64 %rj\n"
            "go_p1:\n" + old_tail
        )
        assert old_tail in seg, f"{th} tail mismatch"
        ir = ir[:i] + seg.replace(old_tail, new_tail, 1) + ir[j:]

    # 3. Allow llvmir_thunk_call_prim to resume directly into JIT caller after leaf C primitive!
    marker = "define internal ghccc i64 @llvmir_thunk_call_prim("
    i = ir.index(marker)
    j = ir.index("\n}\n", i)
    seg = ir[i:j]
    old_tail = (
        "  %bc = load i8, ptr %nip, align 1\n"
        "  %idx = zext i8 %bc to i64\n"
        "  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx\n"
        "  %fn = load ptr, ptr %slot, align 8\n"
        "  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)\n"
        "  ret i64 %r"
    )
    new_tail = (
        f"  %p_je = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_OUTENT}\n"
        "  %je = load ptr, ptr %p_je, align 8\n"
        "  %has_je = icmp ne ptr %je, null\n"
        "  br i1 %has_je, label %go_jit, label %go_p1\n"
        "go_jit:\n"
        f"  %p_ot = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}\n"
        "  %ot = load i64, ptr %p_ot, align 8\n"
        "  %rj = musttail call ghccc i64 %je(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 %ot, i64 %nm)\n"
        "  ret i64 %rj\n"
        "go_p1:\n" + old_tail
    )
    assert old_tail in seg, "call_prim tail mismatch"
    ir = ir[:i] + seg.replace(old_tail, new_tail, 1) + ir[j:]

    # 4. Enter JIT for CompiledBlocks inside llvmir_activate_closure!
    marker = "define internal ghccc i64 @llvmir_activate_closure("
    i = ir.index(marker)
    j = ir.index("\n}\n", i)
    seg = ir[i:j]
    old_disp = (
        "do_disp:\n"
        "  %bc = load i8, ptr %new_ip, align 1\n"
        "  %idx = zext i8 %bc to i64\n"
        "  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx\n"
        "  %fn = load ptr, ptr %slot, align 8\n"
        "  %rd = musttail call ghccc i64 %fn(ptr %vm, ptr %new_ip, ptr %sp3, ptr %f32, i64 0, i64 %cb)\n"
        "  ret i64 %rd"
    )
    new_disp = (
        "do_disp:\n"
        f"  %p_mt = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_MTBL}\n"
        "  %mt = load ptr, ptr %p_mt, align 8\n"
        "  %cb_sh = lshr i64 %cb, 4\n"
        "  %cb_ix = and i64 %cb_sh, 4095\n"
        "  %cb_bo = shl i64 %cb_ix, 4\n"
        "  %cb_me = getelementptr inbounds i8, ptr %mt, i64 %cb_bo\n"
        "  %cb_mm = load i64, ptr %cb_me, align 8\n"
        "  %cb_hit = icmp eq i64 %cb_mm, %cb\n"
        "  br i1 %cb_hit, label %cb_jit, label %cb_cnt, !prof !0\n"
        "cb_jit:\n"
        "  %p_cbj = getelementptr inbounds i8, ptr %cb_me, i64 8\n"
        "  %cbj = load ptr, ptr %p_cbj, align 8\n"
        "  %rcbj = musttail call ghccc i64 %cbj(ptr %vm, ptr %new_ip, ptr %sp3, ptr %f32, i64 0, i64 %cb)\n"
        "  ret i64 %rcbj\n"
        "cb_cnt:\n"
        f"  %p_bcnt = getelementptr inbounds i8, ptr %vm, i64 {OFF_BLK_CNTS}\n"
        "  %bcnt = load ptr, ptr %p_bcnt, align 8\n"
        "  %bc_ix = and i64 %cb_sh, 1023\n"
        "  %bc_p = getelementptr inbounds i32, ptr %bcnt, i64 %bc_ix\n"
        "  %bc_v = load i32, ptr %bc_p, align 4\n"
        "  %bc_v1 = add i32 %bc_v, 1\n"
        "  store i32 %bc_v1, ptr %bc_p, align 4\n"
        "  %bc_hot = icmp eq i32 %bc_v1, 16\n"
        "  br i1 %bc_hot, label %cb_comp, label %cb_p1, !prof !1\n"
        "cb_comp:\n"
        "  %rcbc = musttail call ghccc i64 @llvmir_jit_thunk_compile_block(ptr %vm, ptr %new_ip, ptr %sp3, ptr %f32, i64 0, i64 %cb)\n"
        "  ret i64 %rcbc\n"
        "cb_p1:\n"
        "  %bc = load i8, ptr %new_ip, align 1\n"
        "  %idx = zext i8 %bc to i64\n"
        "  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx\n"
        "  %fn = load ptr, ptr %slot, align 8\n"
        "  %rd = musttail call ghccc i64 %fn(ptr %vm, ptr %new_ip, ptr %sp3, ptr %f32, i64 0, i64 %cb)\n"
        "  ret i64 %rd"
    )
    assert old_disp in seg, "activate_closure do_disp mismatch"
    ir = ir[:i] + seg.replace(old_disp, new_disp, 1) + ir[j:]

    # 5. Route all 7 inline hot-primitive exits in llvmir_send_hot_prim through llvmir_jit_resume_s1!
    marker = "define internal ghccc i64 @llvmir_send_hot_prim("
    i = ir.index(marker)
    j = ir.index("\n}\n", i)
    seg = ir[i:j]
    for sfx, val_var in (
        ("c", "%clso"),
        ("i", "%bv"),
        ("n", "%fs"),
        ("a", "%av"),
        ("b", "%bv2"),
        ("p1", "%ap_v"),
        ("p2", "%ap_v"),
    ):
        ret_var = f"%r{sfx}" if sfx not in ("p1", "p2") else f"%r{sfx}_r"
        old_ex = (
            f"  %bc_{sfx} = load i8, ptr %ip_{sfx}, align 1\n"
            f"  %bi_{sfx} = zext i8 %bc_{sfx} to i64\n"
            f"  %sl_{sfx} = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %bi_{sfx}\n"
            f"  %fn_{sfx} = load ptr, ptr %sl_{sfx}, align 8\n"
            f"  {ret_var} = musttail call ghccc i64 %fn_{sfx}(ptr %vm, ptr %ip_{sfx}, ptr %sp_{sfx}, ptr %fp, i64 {val_var}, i64 %method)\n"
            f"  ret i64 {ret_var}"
        )
        new_ex = (
            f"  {ret_var} = musttail call ghccc i64 @llvmir_jit_resume_s1(ptr %vm, ptr %ip_{sfx}, ptr %sp_{sfx}, ptr %fp, i64 {val_var}, i64 %method)\n"
            f"  ret i64 {ret_var}"
        )
        assert old_ex in seg, f"hot_prim exit {sfx} mismatch"
        seg = seg.replace(old_ex, new_ex, 1)
    ir = ir[:i] + seg + ir[j:]

    return ir + JIT_BRIDGE_IR


PASS1_TARGETS = {
    ("x86_64", "linux"): (
        'e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128',
        'x86_64-pc-linux-gnu',
    ),
    ("x86_64", "darwin"): (
        'e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128',
        'x86_64-apple-darwin',
    ),
    ("aarch64", "linux"): (
        'e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128',
        'aarch64-unknown-linux-gnu',
    ),
    ("aarch64", "darwin"): (
        'e-m:o-i64:64-i128:128-n32:64-S128-Fn32',
        'arm64-apple-darwin',
    ),
}


def generate_pass1_ir(
    canonical_path: str,
    jit: bool = False,
    arch: str = "x86_64",
    target_os: str = "linux",
) -> str:
    funcs, prof_map, llvm_decls = parse_canonical_ll(canonical_path)
    cc = "preserve_nonecc" if arch == "aarch64" else "ghccc"
    datalayout, triple = PASS1_TARGETS[(arch, target_os)]

    parts: List[str] = [
        f"; Generated by src/llvmir/tools/lower_pass1.py (Pass 1: native {arch}/{target_os} {cc} + musttail + TOS=0/1)",
        f'target datalayout = "{datalayout}"',
        f'target triple = "{triple}"',
        "",
    ]
    parts.extend(llvm_decls)
    parts.append(transform_shared_runtime_for_jit(SHARED_RUNTIME_IR) if jit else SHARED_RUNTIME_IR)
    parts.append(emit_send_helper("llvmir_send_0", 0, jit=jit))
    parts.append(emit_send_helper("llvmir_send_1", 1, jit=jit))
    parts.append(emit_send_helper("llvmir_send_2", 2, jit=jit))
    parts.append(emit_send_helper("llvmir_send_dyn", None, jit=jit))
    parts.append(emit_send_helper("llvmir_send_super", None, is_super=True, jit=jit))

    s0_entries = ["ptr @llvmir_thunk_generic_s0"] * 256
    s1_entries = ["ptr @llvmir_thunk_generic_s1"] * 256
    handler_defs: List[str] = []

    for op in sorted(OPCODE_TABLE.keys()):
        bc_name, imm_val = OPCODE_TABLE[op]
        if bc_name not in funcs:
            raise KeyError(f"Canonical function @{bc_name} (for opcode {op}) not found in {canonical_path}")
        cf = funcs[bc_name]
        for state in (0, 1):
            hname = f"vm_h_{op}_{bc_name}_s{state}"
            handler_defs.append(lower_handler(hname, cf, prof_map, state, imm_val, op, jit=jit))
            if state == 0:
                s0_entries[op] = f"ptr @{hname}"
            else:
                s1_entries[op] = f"ptr @{hname}"

    parts.append("@vm_dispatch_s0 = internal constant [256 x ptr] [\n  " + ",\n  ".join(s0_entries) + "\n]\n")
    parts.append("@vm_dispatch_s1 = internal constant [256 x ptr] [\n  " + ",\n  ".join(s1_entries) + "\n]\n")
    parts.extend(handler_defs)

    # C-ABI entry trampoline (invoked once by interpret() in runtime_bridge.inc)
    if jit and arch == "aarch64":
        parts.append(f"""
define internal ghccc i64 @llvmir_enter_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) noinline nounwind {{
  %sp_now = call i64 asm sideeffect "mov $0, sp", "=r"()
  %lr_now = call i64 asm sideeffect "mov $0, x30", "=r"()
  %p_br = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_BASERSP}
  store i64 %sp_now, ptr %p_br, align 8
  %p_lr = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_BASELR}
  store i64 %lr_now, ptr %p_lr, align 8
  %bc = load i8, ptr %ip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r
}}

define dso_local i64 @llvmir_trampoline_run(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
  %p_br = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_BASERSP}
  %old_br = load i64, ptr %p_br, align 8
  %p_lr = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_BASELR}
  %old_lr = load i64, ptr %p_lr, align 8
  %r = call ghccc i64 @llvmir_enter_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  store i64 %old_br, ptr %p_br, align 8
  store i64 %old_lr, ptr %p_lr, align 8
  ret i64 %r
}}

!0 = !{{!"branch_weights", i32 2000, i32 1}}
!1 = !{{!"branch_weights", i32 1, i32 2000}}
!2 = distinct !{{!2, !3}}
!3 = !{{!"llvm.loop.vectorize.enable", i1 false}}
""")
    elif jit:
        parts.append(f"""
define internal ghccc i64 @llvmir_enter_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) noinline nounwind {{
  %rsp_now = call i64 asm sideeffect "movq %rsp, $0", "=r"()
  %p_br = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_BASERSP}
  store i64 %rsp_now, ptr %p_br, align 8
  %bc = load i8, ptr %ip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r
}}

define dso_local i64 @llvmir_trampoline_run(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
  %p_br = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_BASERSP}
  %old_br = load i64, ptr %p_br, align 8
  %r = call ghccc i64 @llvmir_enter_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  store i64 %old_br, ptr %p_br, align 8
  ret i64 %r
}}

!0 = !{{!"branch_weights", i32 2000, i32 1}}
!1 = !{{!"branch_weights", i32 1, i32 2000}}
!2 = distinct !{{!2, !3}}
!3 = !{{!"llvm.loop.vectorize.enable", i1 false}}
""")
    else:
        parts.append("""
define internal ghccc i64 @llvmir_enter_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {
  %bc = load i8, ptr %ip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r
}

define dso_local i64 @llvmir_trampoline_run(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {
  %r = call ghccc i64 @llvmir_enter_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %r
}

!0 = !{!"branch_weights", i32 2000, i32 1}
!1 = !{!"branch_weights", i32 1, i32 2000}
!2 = distinct !{!2, !3}
!3 = !{!"llvm.loop.vectorize.enable", i1 false}
""")

    full_ir = "\n".join(parts)
    if cc != "ghccc":
        full_ir = re.sub(r"\bghccc\b", cc, full_ir)

    if jit:
        # Wrap every JIT-callable thunk/helper with a naked asm stub that resets
        # the hardware stack pointer (and x30 on AArch64) to vm->jitBaseRsp(/jitBaseLr)
        # before jumping to the _impl function. Guarantees 0 JIT return addresses
        # on the C stack (or in x30) during any C/GC/Pass1/arena-flush execution!
        wrapped_fns = list(JIT_EXPORTED_SHARED_FNS) + [
            "llvmir_jit_thunk_return_miss",
            "llvmir_jit_thunk_pic_miss",
            "llvmir_jit_callee_tierup_stub",
            "llvmir_send_0",
            "llvmir_send_1",
            "llvmir_send_2",
            "llvmir_send_dyn",
            "llvmir_send_super",
        ]
        for fn in wrapped_fns:
            full_ir = re.sub(rf"@{fn}\b", f"@{fn}_impl", full_ir)

        is_darwin = (target_os == "darwin")
        sym_prefix = "_" if is_darwin else ""
        asm_lines: List[str] = [".text"]

        if arch == "aarch64":
            for fn in wrapped_fns:
                sfn = f"{sym_prefix}{fn}"
                asm_lines.append(".p2align 4")
                asm_lines.append(f".globl {sfn}")
                if not is_darwin:
                    asm_lines.append(f".type {sfn},@function")
                asm_lines.extend([
                    f"{sfn}:",
                    f"  ldp x16, x30, [x20, #{OFF_JIT_BASERSP}]",
                    "  mov sp, x16",
                    f"  b {sfn}_impl",
                ])
                if not is_darwin:
                    asm_lines.append(f".size {sfn}, .-{sfn}")

            # Ultra-fast 0-arg quick primitive stubs (256..295: ^self, consts, ^ivar0..31)
            # Called from send_pic_0 via hardware `blr x16`; restore caller %method (x25)
            # from [x23, #-8], write result in %tos (x24), and `ret`!
            quick_names = [
                ("llvmir_jit_quick_self",  []),
                ("llvmir_jit_quick_true",  [f"  ldr x24, [x20, #{OFF_TRUE}]"]),
                ("llvmir_jit_quick_false", [f"  ldr x24, [x20, #{OFF_FALSE}]"]),
                ("llvmir_jit_quick_nil",   [f"  ldr x24, [x20, #{OFF_NIL}]"]),
                ("llvmir_jit_quick_m1",    ["  mov x24, #-7"]),
                ("llvmir_jit_quick_0",     ["  mov x24, #1"]),
                ("llvmir_jit_quick_1",     ["  mov x24, #9"]),
                ("llvmir_jit_quick_2",     ["  mov x24, #17"]),
            ]
            for k in range(32):
                quick_names.append((f"llvmir_jit_quick_ivar_{k}", [f"  ldr x24, [x24, #{8 + k * 8}]"]))

            for qname, body_insns in quick_names:
                sqname = f"{sym_prefix}{qname}"
                asm_lines.append(".p2align 4")
                asm_lines.append(f".globl {sqname}")
                if not is_darwin:
                    asm_lines.append(f".type {sqname},@function")
                asm_lines.extend([
                    f"{sqname}:",
                    "  ldur x25, [x23, #-8]",
                    *body_insns,
                    "  ret",
                ])
                if not is_darwin:
                    asm_lines.append(f".size {sqname}, .-{sqname}")
        else:
            for fn in wrapped_fns:
                sfn = f"{sym_prefix}{fn}"
                asm_lines.append(".p2align 4")
                asm_lines.append(f".globl {sfn}")
                if not is_darwin:
                    asm_lines.append(f".type {sfn},@function")
                asm_lines.extend([
                    f"{sfn}:",
                    f"  movq {OFF_JIT_BASERSP}(%r13), %rsp",
                    f"  jmp {sfn}_impl",
                ])
                if not is_darwin:
                    asm_lines.append(f".size {sfn}, .-{sfn}")

            # Ultra-fast 0-arg quick primitive stubs (256..295: ^self, consts, ^ivar0..31)
            # Called from send_pic_0 via hardware `callq`; restore caller %method from -8(%rbx) and `retq`!
            quick_names = [
                ("llvmir_jit_quick_self",  []),
                ("llvmir_jit_quick_true",  [f"  movq {OFF_TRUE}(%r13), %r14"]),
                ("llvmir_jit_quick_false", [f"  movq {OFF_FALSE}(%r13), %r14"]),
                ("llvmir_jit_quick_nil",   [f"  movq {OFF_NIL}(%r13), %r14"]),
                ("llvmir_jit_quick_m1",    ["  movq $-7, %r14"]),
                ("llvmir_jit_quick_0",     ["  movl $1, %r14d"]),
                ("llvmir_jit_quick_1",     ["  movl $9, %r14d"]),
                ("llvmir_jit_quick_2",     ["  movl $17, %r14d"]),
            ]
            for k in range(32):
                quick_names.append((f"llvmir_jit_quick_ivar_{k}", [f"  movq {8 + k * 8}(%r14), %r14"]))

            for qname, body_insns in quick_names:
                sqname = f"{sym_prefix}{qname}"
                asm_lines.append(".p2align 4")
                asm_lines.append(f".globl {sqname}")
                if not is_darwin:
                    asm_lines.append(f".type {sqname},@function")
                asm_lines.extend([
                    f"{sqname}:",
                    "  movq -8(%rbx), %rsi",
                    *body_insns,
                    "  retq",
                ])
                if not is_darwin:
                    asm_lines.append(f".size {sqname}, .-{sqname}")

        qtbl_sym = f"{sym_prefix}llvmir_jit_quick_stubs"
        if is_darwin:
            asm_lines.extend([
                ".section __DATA,__const",
                ".p2align 3",
                f".globl {qtbl_sym}",
                f"{qtbl_sym}:",
            ])
        else:
            asm_lines.extend([
                ".section .data.rel.ro,\"aw\",@progbits",
                ".p2align 3",
                f".globl {qtbl_sym}",
                f".type {qtbl_sym},@object",
                f"{qtbl_sym}:",
            ])
        for qname, _ in quick_names:
            asm_lines.append(f"  .quad {sym_prefix}{qname}")
        if not is_darwin:
            asm_lines.append(f".size {qtbl_sym}, .-{qtbl_sym}")
        asm_lines.append(".text")

        mod_asm_block = "\n".join(
            'module asm "' + line.replace("\\", "\\5C").replace('"', "\\22") + '"'
            for line in asm_lines
        )
        full_ir = full_ir + "\n" + mod_asm_block + "\n"

    return full_ir


def main() -> None:
    ap = argparse.ArgumentParser(description="Pass 1 LLVM IR lowering for Pharo Spur64 StackInterpreter")
    ap.add_argument("canonical_ll", help="Input canonical LLVM IR (.ll)")
    ap.add_argument("--arch", choices=["x86_64", "aarch64"], default="x86_64", help="Target ISA")
    ap.add_argument("--os", choices=["linux", "darwin"], default="linux", help="Target OS ABI")
    ap.add_argument("--jit", action="store_true", help="Enable Pass 2 Copy-and-Patch JIT bridge hooks")
    ap.add_argument("-o", "--output", required=True, help="Output Pass 1 LLVM IR (.ll)")
    args = ap.parse_args()

    ir_text = generate_pass1_ir(args.canonical_ll, jit=args.jit, arch=args.arch, target_os=args.os)
    try:
        prev = open(args.output, "r", encoding="utf-8").read()
    except OSError:
        prev = None
    if prev != ir_text:
        open(args.output, "w", encoding="utf-8").write(ir_text)


if __name__ == "__main__":
    main()
