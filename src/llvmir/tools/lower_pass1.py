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
    t[107] = ("bc_send_make_point", 0)
    t[108] = ("bc_send_bitshift", 0)
    t[109] = ("bc_send_intdiv", 0)
    t[110] = ("bc_send_bitand", 0)
    t[111] = ("bc_send_bitor", 0)
    t[112] = ("bc_send_at", 0)
    t[113] = ("bc_send_at_put", 0)
    t[114] = ("bc_send_size", 0)
    for op in (115, 116, 117, 123, 124, 125):
        t[op] = ("bc_send_special", op - 96)
    t[118] = ("bc_send_identical", 0)
    t[119] = ("bc_send_class", 0)
    t[120] = ("bc_send_not_identical", 0)
    t[121] = ("bc_send_value_0", 0)
    t[122] = ("bc_send_value_1", 0)
    t[126] = ("bc_send_point_x", 0)
    t[127] = ("bc_send_point_y", 0)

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
OFF_POINT_HDR    = 232
OFF_PRIM_MKPT    = 240
OFF_PRIM_SIZE    = 248
OFF_PRIM_NEW_ARG = 256
OFF_PRIM_IDHASH  = 264
OFF_PRIM_FCL_NOCS = 272
OFF_AOT_FAST_FLAGS = 280
OFF_ASSOC_CI     = 284
OFF_CLEAN_CL_CI  = 288
# Pass 2 Copy-and-Patch JIT fields (only emitted when --jit is passed)
OFF_RETMAP       = 296
OFF_JIT_MTBL     = 304
OFF_JIT_SCR0     = 312
OFF_JIT_SCR1     = 320
OFF_JIT_OUTENT   = 328
OFF_BLK_CNTS     = 336
OFF_JIT_BASERSP  = 344
OFF_JIT_BASELR   = 352
OFF_ARR_AT_CI    = 360
OFF_BSTR_AT_CI   = 364
OFF_BARR_AT_CI   = 368
OFF_ARR_AP_CI    = 372
OFF_BSTR_AP_CI   = 376
OFF_BARR_AP_CI   = 380
OFF_EQ_IDENT_TBL = 384
OFF_BSYM_EQ_CI   = 392
OFF_BARR_SZ_CI   = 396
OFF_CHAR_EQ_ID   = 400
OFF_JIT_MEGA     = 408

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
                elif name == "vm_try_fuse_push_one_add":
                    if has_tos:
                        p1 = tg.next("fip")
                        nb = tg.next("fnb")
                        eq96 = tg.next("feq96")
                        eq97 = tg.next("feq97")
                        hit = tg.next("fhit")
                        nb32 = tg.next("fnb32")
                        b_lines.append(f"  {p1} = getelementptr inbounds i8, ptr %ip, i64 1")
                        b_lines.append(f"  {nb} = load i8, ptr {p1}, align 1")
                        b_lines.append(f"  {eq96} = icmp eq i8 {nb}, 96")
                        b_lines.append(f"  {eq97} = icmp eq i8 {nb}, 97")
                        b_lines.append(f"  {hit} = or i1 {eq96}, {eq97}")
                        b_lines.append(f"  {nb32} = zext i8 {nb} to i32")
                        b_lines.append(f"  {dst} = select i1 {hit}, i32 {nb32}, i32 0")
                    else:
                        b_lines.append(f"  {dst} = add i32 0, 0")
                elif name == "vm_peek_next_op":
                    p1 = tg.next("pip")
                    nb = tg.next("pnb")
                    b_lines.append(f"  {p1} = getelementptr inbounds i8, ptr %ip, i64 1")
                    b_lines.append(f"  {nb} = load i8, ptr {p1}, align 1")
                    b_lines.append(f"  {dst} = zext i8 {nb} to i32")
                elif name == "vm_has_tos":
                    b_lines.append(f"  {dst} = add i32 {1 if has_tos else 0}, 0")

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
                    if has_tos:
                        sp_chk = tg.next("spchk")
                        b_lines.append(f"  {sp_chk} = getelementptr inbounds i64, ptr {cur_sp}, i64 -1")
                        b_lines.append(f"  {hit_ev} = icmp ult ptr {sp_chk}, {lim}")
                    else:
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
                    blen_s = args[1]
                    cmp_ip = "%ip"
                    if blen_s != "1":
                        cmp_ip = tg.next("cmpip")
                        b_lines.append(f"  {cmp_ip} = getelementptr inbounds i8, ptr %ip, i64 {int(blen_s) - 1}")
                    is_t = tg.next("cmpt")
                    l_t = tg.label("ct")
                    l_f = tg.label("cf")
                    b_lines.append(f"  {is_t} = icmp ne i32 {cond32}, 0")
                    b_lines.append(f"  br i1 {is_t}, label %{l_t}, label %{l_f}")
                    b_lines.append(f"{l_t}:")
                    emit_tail_call(b_lines, tg, "@llvmir_cmp_true", cmp_ip, cur_sp, "%fp", "poison", "%method")
                    b_lines.append(f"{l_f}:")
                    emit_tail_call(b_lines, tg, "@llvmir_cmp_false", cmp_ip, cur_sp, "%fp", "poison", "%method")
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
  %fs_h = load i32, ptr %rptr, align 4
  %fs_ci = and i32 %fs_h, 4194303
  %fs_ci64 = zext i32 %fs_ci to i64
  %p_ct = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  store i64 %fs_ci64, ptr %p_ct, align 8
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
  %is_fcl0 = icmp eq i32 %ci, 38
  %p_ccl = getelementptr inbounds i8, ptr %vm, i64 {OFF_CLEAN_CL_CI}
  %ccl = load i32, ptr %p_ccl, align 4
  %is_ccl = icmp eq i32 %ci, %ccl
  %is_fcl = or i1 %is_fcl0, %is_ccl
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
  %is_fcl0 = icmp eq i32 %ci, 38
  %p_ccl = getelementptr inbounds i8, ptr %vm, i64 {OFF_CLEAN_CL_CI}
  %ccl = load i32, ptr %p_ccl, align 4
  %is_ccl = icmp eq i32 %ci, %ccl
  %is_fcl = or i1 %is_fcl0, %is_ccl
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
  %is_fcl_c0 = icmp eq i64 %rtag, 38
  %p_ccl = getelementptr inbounds i8, ptr %vm, i64 {OFF_CLEAN_CL_CI}
  %ccl32 = load i32, ptr %p_ccl, align 4
  %ccl64 = zext i32 %ccl32 to i64
  %is_ccl_c = icmp eq i64 %rtag, %ccl64
  %is_fcl_c = or i1 %is_fcl_c0, %is_ccl_c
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
  ; Pass 2 shared send thunks rely on this invariant too: %ip is always the exact
  ; address of the send bytecode's last byte (stored as frame caller_ip & RetMap key).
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


def emit_send_helper(name: str, fixed_nargs: Optional[int], is_super: bool = False, jit: bool = False, aot: bool = False) -> str:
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
        # Check Pass 2 JIT / Pass 3 AOT entry in methodCache[+56] (same 64-byte cache line!)
        out.append("  %p_je = getelementptr inbounds i8, ptr %entry, i64 56")
        out.append("  %je = load ptr, ptr %p_je, align 8")
        out.append("  %has_je = icmp ne ptr %je, null")
        if aot:
            out.append("  br i1 %has_je, label %go_jit_chk, label %chk_tierup, !prof !0")
            out.append("go_jit_chk:")
            # In hybrid JIT+AOT, w[13] < -1 encodes Pass 3 AOT: bit31=1, bits[24..30]=7-bit tierup cnt, bits[0..23]=aidx.
            # Decrement cnt on each Pass-1 call and promote to Pass 2 JIT once hot (keeping AOT if Pass 2 declines).
            out.append("  %p_ahc = getelementptr inbounds i8, ptr %entry, i64 52")
            out.append("  %ahc = load i32, ptr %p_ahc, align 4")
            out.append("  %is_aot_cnt = icmp slt i32 %ahc, -1")
            out.append("  br i1 %is_aot_cnt, label %aot_tick, label %go_jit, !prof !1")
            out.append("aot_tick:")
            out.append("  %acnt = and i32 %ahc, 2130706432")
            out.append("  %has_acnt = icmp ne i32 %acnt, 0")
            out.append("  br i1 %has_acnt, label %aot_dec, label %go_jit, !prof !1")
            out.append("aot_dec:")
            out.append("  %ahc_new = sub i32 %ahc, 16777216")
            out.append("  store i32 %ahc_new, ptr %p_ahc, align 4")
            out.append("  %acnt_new = and i32 %ahc_new, 2130706432")
            out.append("  %aot_promote = icmp eq i32 %acnt_new, 0")
            out.append("  br i1 %aot_promote, label %go_compile, label %go_jit, !prof !1")
        else:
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
    elif aot:
        # Check Pass 3 AOT entry in methodCache[+56] (same 64-byte cache line!)
        out.append("  %p_ae = getelementptr inbounds i8, ptr %entry, i64 56")
        out.append("  %ae = load ptr, ptr %p_ae, align 8")
        out.append("  %has_ae = icmp ne ptr %ae, null")
        out.append("  br i1 %has_ae, label %go_aot, label %go_p1, !prof !1")
        out.append("go_aot:")
        out.append("  %ra = musttail call ghccc i64 @llvmir_aot_exec_e0(ptr %vm, ptr %ae, ptr %sp2, ptr %f32, i64 0, i64 %nm)")
        out.append("  ret i64 %ra")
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
declare i32 @llvmir_rt_jit_prim_fallback(ptr, ptr, ptr, ptr, i64, i32) cold noinline nounwind
declare ptr @llvmir_rt_jit_return_miss(ptr, ptr, i64) cold noinline nounwind
declare ptr @llvmir_rt_jit_mega_fill(ptr, i64, i64, i32) cold noinline nounwind
declare void @llvmir_rt_marry_for_closure_leaf(ptr, ptr, ptr, i64, i32) cold noinline nounwind
declare i64 @llvmir_rt_marry_this_context_leaf(ptr, ptr, ptr, i64) cold noinline nounwind
declare i64 @llvmir_rt_context_ivar_leaf(ptr, ptr, ptr, ptr, i64, i32) cold noinline nounwind

; x86-64 stack-realigning ccc shims: JIT hardware RSB calls run at rsp = baseRsp - 8*depth,
; so odd call depths enter with rsp == 8 (mod 16). Calling C through a cold ccc "stackrealign"
; shim guarantees 16-byte SysV alignment on x86-64 (zero cost on hot paths; no-op on AArch64).
define internal ptr @llvmir_jit_mega_fill_aligned(ptr %vm, i64 %sel, i64 %ctag, i32 %na) cold noinline nounwind "stackrealign" {{
  %r = call ptr @llvmir_rt_jit_mega_fill(ptr %vm, i64 %sel, i64 %ctag, i32 %na)
  ret ptr %r
}}

define internal void @llvmir_jit_marry_fcl_aligned(ptr %vm, ptr %sp, ptr %fp, i64 %method, i32 %nc) cold noinline nounwind "stackrealign" {{
  call void @llvmir_rt_marry_for_closure_leaf(ptr %vm, ptr %sp, ptr %fp, i64 %method, i32 %nc)
  ret void
}}

define internal i64 @llvmir_jit_marry_ctx_aligned(ptr %vm, ptr %sp, ptr %fp, i64 %method) cold noinline nounwind "stackrealign" {{
  %r = call i64 @llvmir_rt_marry_this_context_leaf(ptr %vm, ptr %sp, ptr %fp, i64 %method)
  ret i64 %r
}}

define internal i64 @llvmir_jit_ctx_ivar_aligned(ptr %vm, ptr %cip, ptr %sp, ptr %fp, i64 %method, i32 %iv) cold noinline nounwind "stackrealign" {{
  %r = call i64 @llvmir_rt_context_ivar_leaf(ptr %vm, ptr %cip, ptr %sp, ptr %fp, i64 %method, i32 %iv)
  ret i64 %r
}}

; RSB-preserving Pass 2 JIT marry/context-ivar thunks (never drop to Pass 1 or wipe RSB!):
; marryFrameSP / instVarofContext use Spur's ee allocation reserve and never run GC synchronously.
define dso_local ghccc i64 @llvmir_jit_thunk_marry_fcl_s0(ptr %vm, ptr %restart_pc, ptr %sp, ptr %fp, i64 %nc64, i64 %method) cold noinline nounwind {{
  %nc = trunc i64 %nc64 to i32
  call void @llvmir_jit_marry_fcl_aligned(ptr %vm, ptr %sp, ptr %fp, i64 %method, i32 %nc)
  %r = musttail call ghccc i64 %restart_pc(ptr %vm, ptr poison, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r
}}

define dso_local ghccc i64 @llvmir_jit_thunk_marry_fcl_s1(ptr %vm, ptr %restart_pc, ptr %sp, ptr %fp, i64 %nc64, i64 %method) cold noinline nounwind {{
  %nc = trunc i64 %nc64 to i32
  call void @llvmir_jit_marry_fcl_aligned(ptr %vm, ptr %sp, ptr %fp, i64 %method, i32 %nc)
  %tos = load i64, ptr %sp, align 8
  %sp1 = getelementptr inbounds i64, ptr %sp, i64 1
  %r = musttail call ghccc i64 %restart_pc(ptr %vm, ptr poison, ptr %sp1, ptr %fp, i64 %tos, i64 %method)
  ret i64 %r
}}

define dso_local ghccc i64 @llvmir_jit_thunk_marry_ctx(ptr %vm, ptr %next_pc, ptr %sp, ptr %fp, i64 %unused, i64 %method) cold noinline nounwind {{
  %ctx = call i64 @llvmir_jit_marry_ctx_aligned(ptr %vm, ptr %sp, ptr %fp, i64 %method)
  %r = musttail call ghccc i64 %next_pc(ptr %vm, ptr poison, ptr %sp, ptr %fp, i64 %ctx, i64 %method)
  ret i64 %r
}}

define dso_local ghccc i64 @llvmir_jit_thunk_ctx_ivar(ptr %vm, ptr %cip, ptr %sp, ptr %fp, i64 %idx64, i64 %method) cold noinline nounwind {{
  %iv = trunc i64 %idx64 to i32
  %val = call i64 @llvmir_jit_ctx_ivar_aligned(ptr %vm, ptr %cip, ptr %sp, ptr %fp, i64 %method, i32 %iv)
  %p_npc = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR0}
  %npc = load ptr, ptr %p_npc, align 8
  %r = musttail call ghccc i64 %npc(ptr %vm, ptr poison, ptr %sp, ptr %fp, i64 %val, i64 %method)
  ret i64 %r
}}

; Fast State-1 resume helper: if caller_ip (= ip - 1) is in ReturnMap, jump straight
; back into the JITted caller; otherwise dispatch Pass 1 vm_dispatch_s1.
define internal ghccc i64 @llvmir_jit_resume_s1(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
  %cip = getelementptr inbounds i8, ptr %ip, i64 -1
  %p_rm = getelementptr inbounds i8, ptr %vm, i64 {OFF_RETMAP}
  %rm = load ptr, ptr %p_rm, align 8
  %cip_i = ptrtoint ptr %cip to i64
  %cip_hi = lshr i64 %cip_i, 17
  %rh = xor i64 %cip_i, %cip_hi
  %ix = and i64 %rh, 131071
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

define dso_local ghccc i64 @llvmir_jit_resume_p1_s1(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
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
  store ptr null, ptr %p_je, align 8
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
  store ptr null, ptr %p_je, align 8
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

define dso_local ghccc i64 @llvmir_jit_thunk_pic_miss_impl(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %sel, i64 %method) cold noinline nounwind {{
  %mode = call i32 @llvmir_rt_jit_pic_miss(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, i64 %sel)
  %m64 = zext i32 %mode to i64
  %r = musttail call ghccc i64 @llvmir_jit_prim_fallback_slow_dispatch(ptr %vm, ptr poison, ptr poison, ptr poison, i64 %m64, i64 poison)
  ret i64 %r
}}

define dso_local ghccc i64 @llvmir_jit_prim_fallback_slow_dispatch(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %mode64, i64 %method) cold noinline nounwind {{
  %mode = trunc i64 %mode64 to i32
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
    i32 5, label %m_jit_s1
  ]
m_jit_s0:
  %p_je0 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_OUTENT}
  %je0 = load ptr, ptr %p_je0, align 8
  store ptr null, ptr %p_je0, align 8
  %rj0 = musttail call ghccc i64 %je0(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %rj0
m_jit_s1:
  %p_je1 = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_OUTENT}
  %je1 = load ptr, ptr %p_je1, align 8
  store ptr null, ptr %p_je1, align 8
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
  %ix = and i64 %sh, 16383
  %bo = shl i64 %ix, 4
  %me = getelementptr inbounds i8, ptr %mt, i64 %bo
  %mm = load i64, ptr %me, align 8
  %hit = icmp eq i64 %mm, %method
  br i1 %hit, label %go_jit, label %chk_cnt, !prof !0
go_jit:
  %p_mc = getelementptr inbounds i8, ptr %me, i64 8
  %mc_raw = load i64, ptr %p_mc, align 8
  %mc_clr = and i64 %mc_raw, -4
  %mc = inttoptr i64 %mc_clr to ptr
  %rj = musttail call ghccc i64 %mc(ptr %vm, ptr %new_ip, ptr %sp2, ptr %f32, i64 0, i64 %method)
  ret i64 %rj
chk_cnt:
  %p_bc = getelementptr inbounds i8, ptr %vm, i64 {OFF_BLK_CNTS}
  %bcnt = load ptr, ptr %p_bc, align 8
  %cix = and i64 %sh, 4095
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

    # 2. Allow llvmir_thunk_overflow, llvmir_thunk_events, llvmir_thunk_generic_s0,
    #    llvmir_thunk_return, and llvmir_thunk_caller_return to resume directly in JIT!
    for th, pass_tos in (
        ("llvmir_thunk_overflow", False),
        ("llvmir_thunk_events", False),
        ("llvmir_thunk_generic_s0", False),
        ("llvmir_thunk_return", True),
        ("llvmir_thunk_caller_return", True),
    ):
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
        if pass_tos:
            tos_ir = (
                f"  %p_jtos = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}\n"
                "  %jtos = load i64, ptr %p_jtos, align 8\n"
            )
            tos_arg = "%jtos"
        else:
            tos_ir = ""
            tos_arg = "0"
        new_tail = (
            f"  %p_je = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_OUTENT}\n"
            "  %je = load ptr, ptr %p_je, align 8\n"
            "  %has_je = icmp ne ptr %je, null\n"
            "  br i1 %has_je, label %go_jit, label %go_p1, !prof !0\n"
            "go_jit:\n"
            "  store ptr null, ptr %p_je, align 8\n"
            + tos_ir +
            f"  %rj = musttail call ghccc i64 %je(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 {tos_arg}, i64 %nm)\n"
            "  ret i64 %rj\n"
            "go_p1:\n" + old_tail
        )
        assert old_tail in seg, f"{th} tail mismatch"
        ir = ir[:i] + seg.replace(old_tail, new_tail, 1) + ir[j:]

    # 2b. Allow llvmir_thunk_arith_mixed_s0 to enter JIT directly when mode == 2 (e.g. ByteString>>=)
    marker = "define dso_local ghccc i64 @llvmir_thunk_arith_mixed_s0("
    i = ir.index(marker)
    j = ir.index("\n}\n", i)
    seg = ir[i:j]
    old_am = (
        "  %c = icmp ne i32 %is_s1, 0\n"
        "  br i1 %c, label %ret_s1, label %ret_s0\n"
    )
    new_am = (
        "  switch i32 %is_s1, label %ret_s0 [\n"
        "    i32 1, label %ret_s1\n"
        "    i32 2, label %ret_jit0\n"
        "  ]\n"
        "ret_jit0:\n"
        f"  %p_je_am = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_OUTENT}\n"
        "  %je_am = load ptr, ptr %p_je_am, align 8\n"
        "  store ptr null, ptr %p_je_am, align 8\n"
        "  %rjam = musttail call ghccc i64 %je_am(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)\n"
        "  ret i64 %rjam\n"
    )
    assert old_am in seg, "arith_mixed_s0 branch mismatch"
    ir = ir[:i] + seg.replace(old_am, new_am, 1) + ir[j:]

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
        "  store ptr null, ptr %p_je, align 8\n"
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
        "  %cb_ix = and i64 %cb_sh, 16383\n"
        "  %cb_bo = shl i64 %cb_ix, 4\n"
        "  %cb_me = getelementptr inbounds i8, ptr %mt, i64 %cb_bo\n"
        "  %cb_mm = load i64, ptr %cb_me, align 8\n"
        "  %cb_hit = icmp eq i64 %cb_mm, %cb\n"
        "  br i1 %cb_hit, label %cb_jit, label %cb_cnt, !prof !0\n"
        "cb_jit:\n"
        "  %p_cbj = getelementptr inbounds i8, ptr %cb_me, i64 8\n"
        "  %cbj_raw = load i64, ptr %p_cbj, align 8\n"
        "  %cbj_clr = and i64 %cbj_raw, -4\n"
        "  %cbj = inttoptr i64 %cbj_clr to ptr\n"
        "  %rcbj = musttail call ghccc i64 %cbj(ptr %vm, ptr %new_ip, ptr %sp3, ptr %f32, i64 0, i64 %cb)\n"
        "  ret i64 %rcbj\n"
        "cb_cnt:\n"
        f"  %p_bcnt = getelementptr inbounds i8, ptr %vm, i64 {OFF_BLK_CNTS}\n"
        "  %bcnt = load ptr, ptr %p_bcnt, align 8\n"
        "  %bc_ix = and i64 %cb_sh, 4095\n"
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


def emit_jit_rsb_stubs(arch: str, cc: str) -> str:
    """Emit Single-Source-of-Truth direct hardware-RSB PIC primitive stubs and
    FullBlockClosure activation stubs (compiled natively for BOTH x86-64 and AArch64!).
    Appended AFTER wrapped_fns renaming so every fallback call targets the naked asm
    sp/x30-resetting wrapper (@llvmir_jit_prim_fallback_N / @llvmir_jit_pic_block_slow_N /
    @llvmir_thunk_overflow)."""
    if arch == "aarch64":
        ret_asm = 'call void asm sideeffect "ret", "{x20},{x22},{x23},{x24},{x25},~{memory}"'
    else:
        ret_asm = 'call void asm sideeffect "retq", "{r13},{r12},{rbx},{r14},{rsi},~{memory}"'

    def rsb_ret(sp_v: str, res_v: str, tag: str = "") -> str:
        return (
            f"  %p_cm{tag} = getelementptr inbounds i8, ptr %fp, i64 -8\n"
            f"  %cm{tag} = load i64, ptr %p_cm{tag}, align 8\n"
            f"  {ret_asm}(ptr %vm, ptr {sp_v}, ptr %fp, i64 {res_v}, i64 %cm{tag})\n"
            f"  unreachable"
        )

    def tail_fb(nargs: int, tag: str = "") -> str:
        return (
            f"  %rfb{tag} = musttail call {cc} i64 @llvmir_jit_prim_fallback_{nargs}"
            f"(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m)\n"
            f"  ret i64 %rfb{tag}"
        )

    out: List[str] = [
        "",
        "; =========================================================================",
        "; Direct Hardware-RSB PIC Primitive & FullBlockClosure Stubs (x86-64 & AArch64)",
        "; =========================================================================",
        f"declare {cc} i64 @llvmir_thunk_overflow(ptr, ptr, ptr, ptr, i64, i64) nounwind",
    ]
    for na in range(5):
        out.append(f"declare {cc} i64 @llvmir_jit_prim_fallback_{na}(ptr, ptr, ptr, ptr, i64, i64) cold noinline nounwind")
    for na in range(3):
        out.append(f"declare {cc} i64 @llvmir_jit_pic_block_slow_{na}(ptr, ptr, ptr, ptr, i64, i64) cold noinline nounwind")
    for na in range(3):
        out.append(f"declare {cc} i64 @llvmir_jit_mega_miss_{na}(ptr, ptr, ptr, ptr, i64, i64) cold noinline nounwind")

    # Note: llvmir_jit_prim_fallback_{0..4} are emitted as RSB-preserving asm wrappers
    # calling llvmir_rt_jit_prim_fallback directly and sharing llvmir_jit_prim_fallback_slow_dispatch!

    # -------------------------------------------------------------------------
    # 0-arg Direct RSB PIC Primitive Stubs
    # -------------------------------------------------------------------------
    # 1. primitiveClass (prim 111: class / species)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_class(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %tag = and i64 %rcvr, 7
  %is_imm = icmp ne i64 %tag, 0
  br i1 %is_imm, label %lookup, label %load_ci
load_ci:
  %rp = inttoptr i64 %rcvr to ptr
  %rh = load i32, ptr %rp, align 4
  %rci = and i32 %rh, 4194303
  %rci64 = zext i32 %rci to i64
  br label %lookup
lookup:
  %ci = phi i64 [ %tag, %0 ], [ %rci64, %load_ci ]
  %p_hr = getelementptr inbounds i8, ptr %vm, i64 {OFF_HIDDEN_ROOTS}
  %hr = load i64, ptr %p_hr, align 8
  %hrp = inttoptr i64 %hr to ptr
  %maj = lshr i64 %ci, 10
  %maj8 = shl i64 %maj, 3
  %majoff = add i64 %maj8, 8
  %pagep = getelementptr inbounds i8, ptr %hrp, i64 %majoff
  %page = load i64, ptr %pagep, align 8
  %pageptr = inttoptr i64 %page to ptr
  %min = and i64 %ci, 1023
  %min8 = shl i64 %min, 3
  %minoff = add i64 %min8, 8
  %clsp = getelementptr inbounds i8, ptr %pageptr, i64 %minoff
  %cls = load i64, ptr %clsp, align 8
{rsb_ret("%sp", "%cls")}
}}""")

    # 2. primitiveAsFloat (prim 40: SmallInteger>>asFloat -> direct SmallFloat64)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_as_float(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %is_smi = and i64 %rcvr, 1
  %ok = icmp ne i64 %is_smi, 0
  br i1 %ok, label %conv, label %slow, !prof !0
conv:
  %iv = ashr i64 %rcvr, 3
  %dv = sitofp i64 %iv to double
  %bits = bitcast double %dv to i64
  %lo = shl i64 %bits, 1
  %hi = lshr i64 %bits, 63
  %rot = or i64 %lo, %hi
  %is_zero = icmp ule i64 %rot, 1
  br i1 %is_zero, label %ret_z, label %non_zero, !prof !1
ret_z:
  %rz0 = shl i64 %rot, 3
  %rz = or i64 %rz0, 4
{rsb_ret("%sp", "%rz", "_z")}
non_zero:
  %rot2 = sub i64 %rot, 8070450532247928832
  %chk = add i64 %rot2, -2
  %fits = icmp ult i64 %chk, 2305843009213693950
  br i1 %fits, label %ret_f, label %slow, !prof !0
ret_f:
  %rf0 = shl i64 %rot2, 3
  %rf = or i64 %rf0, 4
{rsb_ret("%sp", "%rf", "_f")}
slow:
{tail_fb(0)}
}}""")

    # 3. primitiveHashMultiply (prim 159: SmallInteger>>hashMultiply)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_hash_multiply(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %is_smi = and i64 %rcvr, 1
  %ok = icmp ne i64 %is_smi, 0
  br i1 %ok, label %fast, label %slow, !prof !0
fast:
  %v = ashr i64 %rcvr, 3
  %m = mul i64 %v, 1664525
  %m28 = and i64 %m, 268435455
  %sh = shl i64 %m28, 3
  %res = or i64 %sh, 1
{rsb_ret("%sp", "%res")}
slow:
{tail_fb(0)}
}}""")

    # 4. primitiveImmediateAsInteger (prim 171: Character>>asciiValue / asInteger)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_imm_as_int(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %t = and i64 %rcvr, 7
  %is_ch = icmp eq i64 %t, 2
  br i1 %is_ch, label %do_ch, label %chk_smi, !prof !0
do_ch:
  %res_ch = xor i64 %rcvr, 3
{rsb_ret("%sp", "%res_ch", "_ch")}
chk_smi:
  %is_smi = icmp eq i64 %t, 1
  br i1 %is_smi, label %do_smi, label %slow, !prof !0
do_smi:
{rsb_ret("%sp", "%rcvr", "_smi")}
slow:
{tail_fb(0)}
}}""")

    # 5. primitiveIdentityHash (prim 75) & primitiveBehaviorHash (prim 175)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_id_hash(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %t = and i64 %rcvr, 7
  %is_ptr = icmp eq i64 %t, 0
  br i1 %is_ptr, label %ld_h, label %slow, !prof !0
ld_h:
  %rp = inttoptr i64 %rcvr to ptr
  %p_h = getelementptr inbounds i8, ptr %rp, i64 4
  %hraw = load i32, ptr %p_h, align 4
  %h = and i32 %hraw, 4194303
  %nz = icmp ne i32 %h, 0
  br i1 %nz, label %fast, label %slow, !prof !0
fast:
  %h64 = zext i32 %h to i64
  %hsh = shl i64 %h64, 3
  %res = or i64 %hsh, 1
{rsb_ret("%sp", "%res")}
slow:
{tail_fb(0)}
}}""")

    # 6. primitiveSize (prim 62: size / basicSize)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_size(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %t = and i64 %rcvr, 7
  %is_ptr = icmp eq i64 %t, 0
  br i1 %is_ptr, label %ld_hdr, label %slow, !prof !0
ld_hdr:
  %rp = inttoptr i64 %rcvr to ptr
  %hdr = load i32, ptr %rp, align 4
  %fmt0 = lshr i32 %hdr, 24
  %fmt = and i32 %fmt0, 31
  %p_ns = getelementptr inbounds i8, ptr %rp, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %is_ovf = icmp eq i8 %ns8, -1
  br i1 %is_ovf, label %ovf_ns, label %sm_ns, !prof !1
ovf_ns:
  %p_ovf = getelementptr inbounds i8, ptr %rp, i64 -8
  %raw_ovf = load i64, ptr %p_ovf, align 8
  %ns_big = and i64 %raw_ovf, 72057594037927935
  br label %have_ns
sm_ns:
  %ns_sm = zext i8 %ns8 to i64
  br label %have_ns
have_ns:
  %ns = phi i64 [ %ns_big, %ovf_ns ], [ %ns_sm, %sm_ns ]
  %is_arr = icmp eq i32 %fmt, 2
  %is_64 = icmp eq i32 %fmt, 9
  %is_word = or i1 %is_arr, %is_64
  br i1 %is_word, label %ret_len, label %chk_byte
chk_byte:
  %is_byte = icmp uge i32 %fmt, 16
  br i1 %is_byte, label %do_byte, label %chk_fixvar
do_byte:
  %ns8x = shl i64 %ns, 3
  %flo = and i32 %fmt, 7
  %flo64 = zext i32 %flo to i64
  %blen = sub i64 %ns8x, %flo64
  br label %ret_len
chk_fixvar:
  %is_f3 = icmp eq i32 %fmt, 3
  %is_f4 = icmp eq i32 %fmt, 4
  %is_fv = or i1 %is_f3, %is_f4
  br i1 %is_fv, label %do_fixvar, label %chk_long
do_fixvar:
  %ci = and i32 %hdr, 4194303
  %ci_ge32 = icmp uge i32 %ci, 32
  %ci_nctx = icmp ne i32 %ci, 36
  %ci_ok = and i1 %ci_ge32, %ci_nctx
  br i1 %ci_ok, label %fv_ctbl, label %slow, !prof !0
fv_ctbl:
  %p_hr = getelementptr inbounds i8, ptr %vm, i64 {OFF_HIDDEN_ROOTS}
  %hr = load i64, ptr %p_hr, align 8
  %hrp = inttoptr i64 %hr to ptr
  %ci64 = zext i32 %ci to i64
  %maj = lshr i64 %ci64, 10
  %maj8 = shl i64 %maj, 3
  %majoff = add i64 %maj8, 8
  %pagep = getelementptr inbounds i8, ptr %hrp, i64 %majoff
  %page = load i64, ptr %pagep, align 8
  %p_nil = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}
  %nil = load i64, ptr %p_nil, align 8
  %pg_ok = icmp ne i64 %page, %nil
  br i1 %pg_ok, label %fv_ctbl2, label %slow, !prof !0
fv_ctbl2:
  %pageptr = inttoptr i64 %page to ptr
  %min = and i64 %ci64, 1023
  %min8 = shl i64 %min, 3
  %minoff = add i64 %min8, 8
  %clsp = getelementptr inbounds i8, ptr %pageptr, i64 %minoff
  %cls = load i64, ptr %clsp, align 8
  %cls_ok = icmp ne i64 %cls, %nil
  br i1 %cls_ok, label %fv_spec, label %slow, !prof !0
fv_spec:
  %clsptr = inttoptr i64 %cls to ptr
  %p_spec = getelementptr inbounds i8, ptr %clsptr, i64 24
  %spec = load i64, ptr %p_spec, align 8
  %spec_t = and i64 %spec, 1
  %spec_smi = icmp ne i64 %spec_t, 0
  %ff0 = lshr i64 %spec, 3
  %ff = and i64 %ff0, 65535
  %ns_ge = icmp uge i64 %ns, %ff
  %fv_ok = and i1 %spec_smi, %ns_ge
  br i1 %fv_ok, label %fv_done, label %slow, !prof !0
fv_done:
  %fvlen = sub i64 %ns, %ff
  br label %ret_len
chk_long:
  %is_32 = icmp uge i32 %fmt, 10
  %lt_16 = icmp ult i32 %fmt, 16
  %is_mid = and i1 %is_32, %lt_16
  br i1 %is_mid, label %do_mid, label %slow, !prof !0
do_mid:
  %is_16 = icmp uge i32 %fmt, 12
  br i1 %is_16, label %do_short, label %do_32
do_short:
  %ns4x = shl i64 %ns, 2
  %srem = and i32 %fmt, 3
  %srem64 = zext i32 %srem to i64
  %slen = sub i64 %ns4x, %srem64
  br label %ret_len
do_32:
  %ns2x = shl i64 %ns, 1
  %lrem = and i32 %fmt, 1
  %lrem64 = zext i32 %lrem to i64
  %llen = sub i64 %ns2x, %lrem64
  br label %ret_len
ret_len:
  %len = phi i64 [ %ns, %have_ns ], [ %blen, %do_byte ], [ %fvlen, %fv_done ], [ %slen, %do_short ], [ %llen, %do_32 ]
  %lsh = shl i64 %len, 3
  %res = or i64 %lsh, 1
{rsb_ret("%sp", "%res")}
slow:
{tail_fb(0)}
}}""")

    # 6b. primitiveClone (prim 148, 0-arg: Object>>shallowCopy - Spur64 Eden clone!)
    clone_hdr_mask = 0xFF0000001F3FFFFF - (1 << 64)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_clone(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %rt = and i64 %rcvr, 7
  %is_ptr = icmp eq i64 %rt, 0
  br i1 %is_ptr, label %ld_hdr, label %ret_imm, !prof !0
ret_imm:
{rsb_ret("%sp", "%rcvr", "_imm")}
ld_hdr:
  %rp = inttoptr i64 %rcvr to ptr
  %hdr64 = load i64, ptr %rp, align 8
  %ci = and i64 %hdr64, 4194303
  %ci_ge32 = icmp uge i64 %ci, 32
  %ci_nctx = icmp ne i64 %ci, 36
  %fmt0 = lshr i64 %hdr64, 24
  %fmt = and i64 %fmt0, 31
  %f_ptr = icmp ule i64 %fmt, 4
  %f_ge9 = icmp uge i64 %fmt, 9
  %f_lt24 = icmp ult i64 %fmt, 24
  %f_bits = and i1 %f_ge9, %f_lt24
  %f_ok = or i1 %f_ptr, %f_bits
  %ns = lshr i64 %hdr64, 56
  %ns_ok = icmp ult i64 %ns, 64
  %ok1 = and i1 %ci_ge32, %ci_nctx
  %ok2 = and i1 %f_ok, %ns_ok
  %ok_all = and i1 %ok1, %ok2
  br i1 %ok_all, label %chk_eden, label %slow, !prof !0
chk_eden:
  %n_nz = icmp ne i64 %ns, 0
  %n_alloc = select i1 %n_nz, i64 %ns, i64 1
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
  br i1 %fits, label %do_copy, label %slow, !prof !0
do_copy:
  %objp = inttoptr i64 %fs to ptr
  br i1 %n_nz, label %copy_kind, label %fill_zero
fill_zero:
  %pz = getelementptr inbounds i8, ptr %objp, i64 8
  store i64 0, ptr %pz, align 8
  br label %commit
copy_kind:
  br i1 %f_ptr, label %ptr_loop, label %raw_loop
ptr_loop:
  %pi = phi i64 [ 0, %copy_kind ], [ %pi_n, %st_ptr ]
  %pi8 = shl i64 %pi, 3
  %poff = add i64 %pi8, 8
  %psrc = getelementptr inbounds i8, ptr %rp, i64 %poff
  %slot = load i64, ptr %psrc, align 8
  %stag = and i64 %slot, 7
  %sptr = icmp eq i64 %stag, 0
  br i1 %sptr, label %chk_fwd, label %st_ptr
chk_fwd:
  %sop = inttoptr i64 %slot to ptr
  %shdr = load i32, ptr %sop, align 4
  %sfwd = and i32 %shdr, 4194295
  %is_fwd = icmp eq i32 %sfwd, 0
  br i1 %is_fwd, label %slow, label %st_ptr, !prof !1
st_ptr:
  %pdst = getelementptr inbounds i8, ptr %objp, i64 %poff
  store i64 %slot, ptr %pdst, align 8
  %pi_n = add nuw nsw i64 %pi, 1
  %pdone = icmp eq i64 %pi_n, %ns
  br i1 %pdone, label %commit, label %ptr_loop, !llvm.loop !2
raw_loop:
  %ri = phi i64 [ 0, %copy_kind ], [ %ri_n, %raw_loop ]
  %ri8 = shl i64 %ri, 3
  %roff = add i64 %ri8, 8
  %rsrc = getelementptr inbounds i8, ptr %rp, i64 %roff
  %rw = load i64, ptr %rsrc, align 8
  %rdst = getelementptr inbounds i8, ptr %objp, i64 %roff
  store i64 %rw, ptr %rdst, align 8
  %ri_n = add nuw nsw i64 %ri, 1
  %rdone = icmp eq i64 %ri_n, %ns
  br i1 %rdone, label %commit, label %raw_loop, !llvm.loop !2
commit:
  %new_hdr = and i64 %hdr64, {clone_hdr_mask}
  store i64 %new_hdr, ptr %objp, align 8
  store i64 %nfs, ptr %fsp, align 8
{rsb_ret("%sp", "%fs", "_ok")}
slow:
{tail_fb(0)}
}}""")

    # 7. primitiveNew (prim 70: Behavior>>basicNew - Spur64 Eden allocation!)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_basic_new(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %rt = and i64 %rcvr, 7
  %rptr_ok = icmp eq i64 %rt, 0
  br i1 %rptr_ok, label %chk_beh, label %slow, !prof !0
chk_beh:
  %rp = inttoptr i64 %rcvr to ptr
  %rh = load i32, ptr %rp, align 4
  %rfmt0 = lshr i32 %rh, 24
  %rfmt = and i32 %rfmt0, 31
  %rf_ok = icmp ule i32 %rfmt, 5
  %p_rns = getelementptr inbounds i8, ptr %rp, i64 7
  %rns = load i8, ptr %p_rns, align 1
  %rns_ok = icmp ugt i8 %rns, 2
  %b_ok = and i1 %rf_ok, %rns_ok
  br i1 %b_ok, label %chk_spec, label %slow, !prof !0
chk_spec:
  %p_spec = getelementptr inbounds i8, ptr %rp, i64 24
  %spec = load i64, ptr %p_spec, align 8
  %spec_t = and i64 %spec, 7
  %spec_smi = icmp eq i64 %spec_t, 1
  %p_ci = getelementptr inbounds i8, ptr %rp, i64 4
  %ci_raw = load i32, ptr %p_ci, align 4
  %ci = and i32 %ci_raw, 4194303
  %ci_nz = icmp ne i32 %ci, 0
  %sp_fmt0 = lshr i64 %spec, 19
  %sp_fmt = and i64 %sp_fmt0, 31
  %sp_ok = icmp ule i64 %sp_fmt, 1
  %nf0 = lshr i64 %spec, 3
  %nf = and i64 %nf0, 65535
  %nf_ok = icmp ult i64 %nf, 255
  %ok1 = and i1 %spec_smi, %ci_nz
  %ok2 = and i1 %sp_ok, %nf_ok
  %ok_all = and i1 %ok1, %ok2
  br i1 %ok_all, label %chk_ctbl, label %slow, !prof !0
chk_ctbl:
  %p_hr = getelementptr inbounds i8, ptr %vm, i64 {OFF_HIDDEN_ROOTS}
  %hr = load i64, ptr %p_hr, align 8
  %hrp = inttoptr i64 %hr to ptr
  %ci64 = zext i32 %ci to i64
  %maj = lshr i64 %ci64, 10
  %maj8 = shl i64 %maj, 3
  %majoff = add i64 %maj8, 8
  %pagep = getelementptr inbounds i8, ptr %hrp, i64 %majoff
  %page = load i64, ptr %pagep, align 8
  %p_nil = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}
  %nil = load i64, ptr %p_nil, align 8
  %pg_ok = icmp ne i64 %page, %nil
  br i1 %pg_ok, label %chk_ctbl2, label %slow, !prof !0
chk_ctbl2:
  %pageptr = inttoptr i64 %page to ptr
  %min = and i64 %ci64, 1023
  %min8 = shl i64 %min, 3
  %minoff = add i64 %min8, 8
  %clsp = getelementptr inbounds i8, ptr %pageptr, i64 %minoff
  %cls = load i64, ptr %clsp, align 8
  %cmatch = icmp eq i64 %cls, %rcvr
  br i1 %cmatch, label %try_alloc, label %slow, !prof !0
try_alloc:
  %n_nz = icmp ne i64 %nf, 0
  %n_alloc = select i1 %n_nz, i64 %nf, i64 1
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
  br i1 %fits, label %do_alloc, label %slow, !prof !0
do_alloc:
  store i64 %nfs, ptr %fsp, align 8
  %objp = inttoptr i64 %fs to ptr
  %h_ns = shl i64 %nf, 56
  %h_fmt = shl i64 %sp_fmt, 24
  %h0 = or i64 %h_ns, %h_fmt
  %h1 = or i64 %h0, %ci64
  store i64 %h1, ptr %objp, align 8
  br i1 %n_nz, label %fill_loop, label %fill_zero
fill_zero:
  %pz = getelementptr inbounds i8, ptr %objp, i64 8
  store i64 0, ptr %pz, align 8
  br label %done
fill_loop:
  %fi = phi i64 [ 0, %do_alloc ], [ %fi_n, %fill_loop ]
  %fi8 = shl i64 %fi, 3
  %foff = add i64 %fi8, 8
  %fp_el = getelementptr inbounds i8, ptr %objp, i64 %foff
  store i64 %nil, ptr %fp_el, align 8
  %fi_n = add nuw nsw i64 %fi, 1
  %fdone = icmp eq i64 %fi_n, %nf
  br i1 %fdone, label %done, label %fill_loop, !llvm.loop !2
done:
{rsb_ret("%sp", "%fs")}
slow:
{tail_fb(0)}
}}""")

    # -------------------------------------------------------------------------
    # 1-arg Direct RSB PIC Primitive Stubs
    # -------------------------------------------------------------------------
    # 8. primitiveBitXor (prim 16: SmallInteger>>bitXor:)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_bitxor(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %arg = load i64, ptr %sp, align 8
  %both = and i64 %rcvr, %arg
  %smi = and i64 %both, 1
  %ok = icmp ne i64 %smi, 0
  br i1 %ok, label %fast, label %slow, !prof !0
fast:
  %xr = xor i64 %rcvr, %arg
  %res = or i64 %xr, 1
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp", "%res")}
slow:
{tail_fb(1)}
}}""")

    # 9. primitiveBitAnd (prim 14) & primitiveBitOr (prim 15) (non-negative SmallIntegers!)
    for pname, op in (("bitand", "and"), ("bitor", "or")):
        out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_{pname}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %arg = load i64, ptr %sp, align 8
  %both = and i64 %rcvr, %arg
  %smi = and i64 %both, 1
  %ok_smi = icmp ne i64 %smi, 0
  %comb = or i64 %rcvr, %arg
  %nonneg = icmp sge i64 %comb, 0
  %ok = and i1 %ok_smi, %nonneg
  br i1 %ok, label %fast, label %slow, !prof !0
fast:
  %res = {op} i64 %rcvr, %arg
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp", "%res")}
slow:
{tail_fb(1)}
}}""")

    # 10. primitiveBitShift (prim 17)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_bitshift(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %arg = load i64, ptr %sp, align 8
  %both = and i64 %rcvr, %arg
  %smi = and i64 %both, 1
  %ok = icmp ne i64 %smi, 0
  br i1 %ok, label %chk_dir, label %slow, !prof !0
chk_dir:
  %n = ashr i64 %arg, 3
  %v = ashr i64 %rcvr, 3
  %is_neg = icmp slt i64 %n, 0
  br i1 %is_neg, label %shr_path, label %shl_path
shr_path:
  %neg_ok = icmp sge i64 %n, -61
  br i1 %neg_ok, label %do_shr, label %slow, !prof !0
do_shr:
  %nn = sub i64 0, %n
  %rv = ashr i64 %v, %nn
  %rsh = shl i64 %rv, 3
  %res_r = or i64 %rsh, 1
  %nsp_r = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp_r", "%res_r", "_r")}
shl_path:
  %pos_ok = icmp sle i64 %n, 60
  br i1 %pos_ok, label %do_shl, label %slow, !prof !0
do_shl:
  %sv = shl i64 %v, %n
  %back = ashr i64 %sv, %n
  %no_ov1 = icmp eq i64 %back, %v
  %top = lshr i64 %sv, 60
  %top1 = add i64 %top, 1
  %topm = and i64 %top1, 15
  %no_ov2 = icmp ule i64 %topm, 1
  %no_ov = and i1 %no_ov1, %no_ov2
  br i1 %no_ov, label %ret_shl, label %slow, !prof !0
ret_shl:
  %ssh = shl i64 %sv, 3
  %res_l = or i64 %ssh, 1
  %nsp_l = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp_l", "%res_l", "_l")}
slow:
{tail_fb(1)}
}}""")

    # 11. SmallInt arithmetic & compare 1-arg prims (add=1, sub=2, mul=9, mod=11, div=12, cmp=3..8)
    for pname, intr in (("add", "@llvm.sadd.with.overflow.i64"), ("sub", "@llvm.ssub.with.overflow.i64")):
        out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_{pname}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %arg = load i64, ptr %sp, align 8
  %both = and i64 %rcvr, %arg
  %smi = and i64 %both, 1
  %ok = icmp ne i64 %smi, 0
  br i1 %ok, label %do_op, label %slow, !prof !0
do_op:
  %a0 = add i64 %arg, -1
  %ov = call {{ i64, i1 }} {intr}(i64 %rcvr, i64 %a0)
  %res = extractvalue {{ i64, i1 }} %ov, 0
  %ovf = extractvalue {{ i64, i1 }} %ov, 1
  br i1 %ovf, label %slow, label %done, !prof !1
done:
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp", "%res")}
slow:
{tail_fb(1)}
}}""")

    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_mul(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %arg = load i64, ptr %sp, align 8
  %both = and i64 %rcvr, %arg
  %smi = and i64 %both, 1
  %ok = icmp ne i64 %smi, 0
  br i1 %ok, label %do_mul, label %slow, !prof !0
do_mul:
  %rv = ashr i64 %rcvr, 3
  %av = ashr i64 %arg, 3
  %rv32 = trunc i64 %rv to i32
  %rv_e = sext i32 %rv32 to i64
  %av32 = trunc i64 %av to i32
  %av_e = sext i32 %av32 to i64
  %c1 = icmp eq i64 %rv, %rv_e
  %c2 = icmp eq i64 %av, %av_e
  %c12 = and i1 %c1, %c2
  br i1 %c12, label %mul_chk, label %slow, !prof !0
mul_chk:
  %prod = mul nsw i64 %rv, %av
  %top = lshr i64 %prod, 60
  %top1 = add i64 %top, 1
  %topm = and i64 %top1, 15
  %fits = icmp ule i64 %topm, 1
  br i1 %fits, label %done, label %slow, !prof !0
done:
  %psh = shl i64 %prod, 3
  %res = or i64 %psh, 1
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp", "%res")}
slow:
{tail_fb(1)}
}}""")

    for pname, divop in (("mod", "urem"), ("intdiv", "udiv")):
        out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_{pname}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %arg = load i64, ptr %sp, align 8
  %both = and i64 %rcvr, %arg
  %smi = and i64 %both, 1
  %ok_s = icmp ne i64 %smi, 0
  %ok_a = icmp sgt i64 %arg, 1
  %ok_r = icmp sgt i64 %rcvr, 0
  %ok1 = and i1 %ok_s, %ok_a
  %ok = and i1 %ok1, %ok_r
  br i1 %ok, label %fast, label %slow, !prof !0
fast:
  %rv = lshr i64 %rcvr, 3
  %av = lshr i64 %arg, 3
  %q = {divop} i64 %rv, %av
  %qsh = shl i64 %q, 3
  %res = or i64 %qsh, 1
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp", "%res")}
slow:
{tail_fb(1)}
}}""")

    for pname, pred in (("lt", "slt"), ("gt", "sgt"), ("le", "sle"), ("ge", "sge"), ("eq", "eq"), ("ne", "ne")):
        out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_{pname}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %arg = load i64, ptr %sp, align 8
  %both = and i64 %rcvr, %arg
  %smi = and i64 %both, 1
  %ok = icmp ne i64 %smi, 0
  br i1 %ok, label %fast, label %slow, !prof !0
fast:
  %c = icmp {pred} i64 %rcvr, %arg
  %p_t = getelementptr inbounds i8, ptr %vm, i64 {OFF_TRUE}
  %tv = load i64, ptr %p_t, align 8
  %p_f = getelementptr inbounds i8, ptr %vm, i64 {OFF_FALSE}
  %fv = load i64, ptr %p_f, align 8
  %res = select i1 %c, i64 %tv, i64 %fv
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp", "%res")}
slow:
{tail_fb(1)}
}}""")

    # 12. primitiveNewWithArg (prim 71: Behavior>>basicNew: / new:)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_basic_new_arg(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %arg = load i64, ptr %sp, align 8
  %at = and i64 %arg, 1
  %rt = and i64 %rcvr, 7
  %a_smi = icmp ne i64 %at, 0
  %r_ptr = icmp eq i64 %rt, 0
  %ok0 = and i1 %a_smi, %r_ptr
  br i1 %ok0, label %chk_n, label %slow, !prof !0
chk_n:
  %nel = ashr i64 %arg, 3
  %nel_ok = icmp ult i64 %nel, 2033
  br i1 %nel_ok, label %chk_beh, label %slow, !prof !0
chk_beh:
  %rp = inttoptr i64 %rcvr to ptr
  %rh = load i32, ptr %rp, align 4
  %rfmt0 = lshr i32 %rh, 24
  %rfmt = and i32 %rfmt0, 31
  %rf_ok = icmp ule i32 %rfmt, 5
  %p_rns = getelementptr inbounds i8, ptr %rp, i64 7
  %rns = load i8, ptr %p_rns, align 1
  %rns_ok = icmp ugt i8 %rns, 2
  %b_ok = and i1 %rf_ok, %rns_ok
  br i1 %b_ok, label %chk_spec, label %slow, !prof !0
chk_spec:
  %p_spec = getelementptr inbounds i8, ptr %rp, i64 24
  %spec = load i64, ptr %p_spec, align 8
  %spec_t = and i64 %spec, 7
  %spec_smi = icmp eq i64 %spec_t, 1
  %p_ci = getelementptr inbounds i8, ptr %rp, i64 4
  %ci_raw = load i32, ptr %p_ci, align 4
  %ci = and i32 %ci_raw, 4194303
  %ci_nz = icmp ne i32 %ci, 0
  %ok1 = and i1 %spec_smi, %ci_nz
  br i1 %ok1, label %chk_ctbl, label %slow, !prof !0
chk_ctbl:
  %p_hr = getelementptr inbounds i8, ptr %vm, i64 {OFF_HIDDEN_ROOTS}
  %hr = load i64, ptr %p_hr, align 8
  %hrp = inttoptr i64 %hr to ptr
  %ci64 = zext i32 %ci to i64
  %maj = lshr i64 %ci64, 10
  %maj8 = shl i64 %maj, 3
  %majoff = add i64 %maj8, 8
  %pagep = getelementptr inbounds i8, ptr %hrp, i64 %majoff
  %page = load i64, ptr %pagep, align 8
  %p_nil = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}
  %nil = load i64, ptr %p_nil, align 8
  %pg_ok = icmp ne i64 %page, %nil
  br i1 %pg_ok, label %chk_ctbl2, label %slow, !prof !0
chk_ctbl2:
  %pageptr = inttoptr i64 %page to ptr
  %min = and i64 %ci64, 1023
  %min8 = shl i64 %min, 3
  %minoff = add i64 %min8, 8
  %clsp = getelementptr inbounds i8, ptr %pageptr, i64 %minoff
  %cls = load i64, ptr %clsp, align 8
  %cmatch = icmp eq i64 %cls, %rcvr
  br i1 %cmatch, label %dispatch_fmt, label %slow, !prof !0
dispatch_fmt:
  %sp_fmt0 = lshr i64 %spec, 19
  %sp_fmt = and i64 %sp_fmt0, 31
  switch i64 %sp_fmt, label %slow [
    i64 2, label %fmt_arr
    i64 16, label %fmt_byte
    i64 3, label %fmt_fixvar
    i64 4, label %fmt_fixvar
  ]
fmt_arr:
  br label %try_alloc
fmt_fixvar:
  %ff0 = lshr i64 %spec, 3
  %ff = and i64 %ff0, 65535
  %fv_ns = add i64 %ff, %nel
  br label %try_alloc
fmt_byte:
  %nb7 = add i64 %nel, 7
  %b_ns = lshr i64 %nb7, 3
  %b_rem0 = sub i64 8, %nel
  %b_rem = and i64 %b_rem0, 7
  %b_fmt = add i64 16, %b_rem
  br label %try_alloc
try_alloc:
  %nslots = phi i64 [ %nel, %fmt_arr ], [ %fv_ns, %fmt_fixvar ], [ %b_ns, %fmt_byte ]
  %hfmt   = phi i64 [ 2, %fmt_arr ], [ %sp_fmt, %fmt_fixvar ], [ %b_fmt, %fmt_byte ]
  %fillv  = phi i64 [ %nil, %fmt_arr ], [ %nil, %fmt_fixvar ], [ 0, %fmt_byte ]
  %ns_ok = icmp ult i64 %nslots, 255
  br i1 %ns_ok, label %chk_eden, label %slow, !prof !0
chk_eden:
  %n_nz = icmp ne i64 %nslots, 0
  %n_alloc = select i1 %n_nz, i64 %nslots, i64 1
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
  br i1 %fits, label %do_alloc, label %slow, !prof !0
do_alloc:
  store i64 %nfs, ptr %fsp, align 8
  %objp = inttoptr i64 %fs to ptr
  %h_ns = shl i64 %nslots, 56
  %h_f = shl i64 %hfmt, 24
  %h0 = or i64 %h_ns, %h_f
  %h1 = or i64 %h0, %ci64
  store i64 %h1, ptr %objp, align 8
  %fval = select i1 %n_nz, i64 %fillv, i64 0
  br label %fill_loop
fill_loop:
  %fi = phi i64 [ 0, %do_alloc ], [ %fi_n, %fill_loop ]
  %fi8 = shl i64 %fi, 3
  %foff = add i64 %fi8, 8
  %fp_el = getelementptr inbounds i8, ptr %objp, i64 %foff
  store i64 %fval, ptr %fp_el, align 8
  %fi_n = add nuw nsw i64 %fi, 1
  %fdone = icmp eq i64 %fi_n, %n_alloc
  br i1 %fdone, label %done, label %fill_loop, !llvm.loop !2
done:
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp", "%fs")}
slow:
{tail_fb(1)}
}}""")

    # 13. primitiveAsCharacter (prim 170: Character class>>value: 1-arg)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_as_char(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %arg = load i64, ptr %sp, align 8
  %at = and i64 %arg, 1
  %a_smi = icmp ne i64 %at, 0
  br i1 %a_smi, label %chk_rng, label %slow, !prof !0
chk_rng:
  %code = ashr i64 %arg, 3
  %ok = icmp ule i64 %code, 1073741823
  br i1 %ok, label %fast, label %slow, !prof !0
fast:
  %res = xor i64 %arg, 3
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp", "%res")}
slow:
{tail_fb(1)}
}}""")

    # 13b. primitiveAsCharacter (prim 170: SmallInteger>>asCharacter 0-arg)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_smi_as_char(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %rt = and i64 %rcvr, 1
  %r_smi = icmp ne i64 %rt, 0
  br i1 %r_smi, label %chk_rng, label %slow, !prof !0
chk_rng:
  %code = ashr i64 %rcvr, 3
  %ok = icmp ule i64 %code, 1073741823
  br i1 %ok, label %fast, label %slow, !prof !0
fast:
  %res = xor i64 %rcvr, 3
{rsb_ret("%sp", "%res")}
slow:
{tail_fb(0)}
}}""")

    # 14. primitiveIdentical (prim 110) & primitiveNotIdentical (prim 169)
    for pname, pred in (("identical", "eq"), ("not_identical", "ne")):
        out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_{pname}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %arg = load i64, ptr %sp, align 8
  %at = and i64 %arg, 7
  %a_ptr = icmp eq i64 %at, 0
  br i1 %a_ptr, label %chk_fwd, label %fast
chk_fwd:
  %ap = inttoptr i64 %arg to ptr
  %ah = load i32, ptr %ap, align 4
  %af = and i32 %ah, 4194295
  %afwd = icmp eq i32 %af, 0
  br i1 %afwd, label %slow, label %fast, !prof !1
fast:
  %c = icmp {pred} i64 %rcvr, %arg
  %p_t = getelementptr inbounds i8, ptr %vm, i64 {OFF_TRUE}
  %tv = load i64, ptr %p_t, align 8
  %p_f = getelementptr inbounds i8, ptr %vm, i64 {OFF_FALSE}
  %fv = load i64, ptr %p_f, align 8
  %res = select i1 %c, i64 %tv, i64 %fv
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp", "%res")}
slow:
{tail_fb(1)}
}}""")

    # 15. primitiveAt (prim 60) & primitiveStringAt (prim 63)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_at(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %arg = load i64, ptr %sp, align 8
  %rt = and i64 %rcvr, 7
  %at = and i64 %arg, 1
  %r_ptr = icmp eq i64 %rt, 0
  %a_smi = icmp ne i64 %at, 0
  %ok = and i1 %r_ptr, %a_smi
  br i1 %ok, label %ld_hdr, label %slow, !prof !0
ld_hdr:
  %rp = inttoptr i64 %rcvr to ptr
  %hdr = load i32, ptr %rp, align 4
  %fmt0 = lshr i32 %hdr, 24
  %fmt = and i32 %fmt0, 31
  %p_ns = getelementptr inbounds i8, ptr %rp, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %is_ovf = icmp eq i8 %ns8, -1
  br i1 %is_ovf, label %ovf_ns, label %sm_ns, !prof !1
ovf_ns:
  %p_ovf = getelementptr inbounds i8, ptr %rp, i64 -8
  %raw_ovf = load i64, ptr %p_ovf, align 8
  %ns_big = and i64 %raw_ovf, 72057594037927935
  br label %have_ns
sm_ns:
  %ns_sm = zext i8 %ns8 to i64
  br label %have_ns
have_ns:
  %ns = phi i64 [ %ns_big, %ovf_ns ], [ %ns_sm, %sm_ns ]
  %ix0 = ashr i64 %arg, 3
  %ix = add i64 %ix0, -1
  %is_arr = icmp eq i32 %fmt, 2
  br i1 %is_arr, label %do_arr, label %chk_byte
do_arr:
  %inb_a = icmp ult i64 %ix, %ns
  br i1 %inb_a, label %ld_arr, label %slow, !prof !0
ld_arr:
  %slot_ix = phi i64 [ %ix, %do_arr ], [ %fv_ix, %fv_ok ]
  %ix8 = shl i64 %slot_ix, 3
  %aoff = add i64 %ix8, 8
  %ap = getelementptr inbounds i8, ptr %rp, i64 %aoff
  %av = load i64, ptr %ap, align 8
  %nsp_a = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp_a", "%av", "_a")}
chk_byte:
  %is_b = icmp uge i32 %fmt, 16
  br i1 %is_b, label %do_byte, label %chk_fixvar
do_byte:
  %ns8x = shl i64 %ns, 3
  %flo = and i32 %fmt, 7
  %flo64 = zext i32 %flo to i64
  %blen = sub i64 %ns8x, %flo64
  %is_cm = icmp uge i32 %fmt, 24
  br i1 %is_cm, label %do_cm, label %chk_bbnd
do_cm:
  %cm_ns_ok = icmp ne i64 %ns, 0
  br i1 %cm_ns_ok, label %do_cm2, label %slow, !prof !0
do_cm2:
  %p_mhd = getelementptr inbounds i8, ptr %rp, i64 8
  %mhd = load i64, ptr %p_mhd, align 8
  %mhd_t = and i64 %mhd, 1
  %mhd_smi = icmp ne i64 %mhd_t, 0
  %nl0 = lshr i64 %mhd, 3
  %nl = and i64 %nl0, 32767
  %nl1 = add nuw nsw i64 %nl, 1
  %min_ix = shl i64 %nl1, 3
  %ge_min = icmp uge i64 %ix, %min_ix
  %lt_cm = icmp ult i64 %ix, %blen
  %cm_b1 = and i1 %mhd_smi, %ge_min
  %cm_ok = and i1 %cm_b1, %lt_cm
  br i1 %cm_ok, label %ld_byte, label %slow, !prof !0
chk_bbnd:
  %inb_b = icmp ult i64 %ix, %blen
  br i1 %inb_b, label %ld_byte, label %slow, !prof !0
ld_byte:
  %boff = add i64 %ix, 8
  %bp = getelementptr inbounds i8, ptr %rp, i64 %boff
  %b8 = load i8, ptr %bp, align 1
  %b64 = zext i8 %b8 to i64
  %bsh = shl i64 %b64, 3
  %bv = or i64 %bsh, 1
  %nsp_b = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp_b", "%bv", "_b")}
chk_fixvar:
  %is_f3 = icmp eq i32 %fmt, 3
  %is_f4 = icmp eq i32 %fmt, 4
  %is_fv = or i1 %is_f3, %is_f4
  br i1 %is_fv, label %do_fixvar, label %chk_w32
do_fixvar:
  %ci = and i32 %hdr, 4194303
  %ci_ge32 = icmp uge i32 %ci, 32
  %ci_nctx = icmp ne i32 %ci, 36
  %ci_ok = and i1 %ci_ge32, %ci_nctx
  br i1 %ci_ok, label %fv_ctbl, label %slow, !prof !0
fv_ctbl:
  %p_hr = getelementptr inbounds i8, ptr %vm, i64 {OFF_HIDDEN_ROOTS}
  %hr = load i64, ptr %p_hr, align 8
  %hrp = inttoptr i64 %hr to ptr
  %ci64 = zext i32 %ci to i64
  %maj = lshr i64 %ci64, 10
  %maj8 = shl i64 %maj, 3
  %majoff = add i64 %maj8, 8
  %pagep = getelementptr inbounds i8, ptr %hrp, i64 %majoff
  %page = load i64, ptr %pagep, align 8
  %p_nil = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}
  %nil = load i64, ptr %p_nil, align 8
  %pg_ok = icmp ne i64 %page, %nil
  br i1 %pg_ok, label %fv_ctbl2, label %slow, !prof !0
fv_ctbl2:
  %pageptr = inttoptr i64 %page to ptr
  %min = and i64 %ci64, 1023
  %min8 = shl i64 %min, 3
  %minoff = add i64 %min8, 8
  %clsp = getelementptr inbounds i8, ptr %pageptr, i64 %minoff
  %cls = load i64, ptr %clsp, align 8
  %cls_ok = icmp ne i64 %cls, %nil
  br i1 %cls_ok, label %fv_spec, label %slow, !prof !0
fv_spec:
  %clsptr = inttoptr i64 %cls to ptr
  %p_spec = getelementptr inbounds i8, ptr %clsptr, i64 24
  %spec = load i64, ptr %p_spec, align 8
  %spec_t = and i64 %spec, 1
  %spec_smi = icmp ne i64 %spec_t, 0
  %ff0 = lshr i64 %spec, 3
  %ff = and i64 %ff0, 65535
  %ns_ge = icmp uge i64 %ns, %ff
  %stsz = sub i64 %ns, %ff
  %inb_fv = icmp ult i64 %ix, %stsz
  %fv_ok1 = and i1 %spec_smi, %ns_ge
  %fv_ok2 = and i1 %fv_ok1, %inb_fv
  br i1 %fv_ok2, label %fv_ok, label %slow, !prof !0
fv_ok:
  %fv_ix = add i64 %ix, %ff
  br label %ld_arr
chk_w32:
  %f32_hi = and i32 %fmt, -2
  %is_w32 = icmp eq i32 %f32_hi, 10
  br i1 %is_w32, label %do_w32, label %slow, !prof !0
do_w32:
  %ns2x = shl i64 %ns, 1
  %wrem = and i32 %fmt, 1
  %wrem64 = zext i32 %wrem to i64
  %wlen = sub i64 %ns2x, %wrem64
  %inb_w = icmp ult i64 %ix, %wlen
  br i1 %inb_w, label %ld_w32, label %slow, !prof !0
ld_w32:
  %wix4 = shl i64 %ix, 2
  %woff = add i64 %wix4, 8
  %wp = getelementptr inbounds i8, ptr %rp, i64 %woff
  %w32 = load i32, ptr %wp, align 4
  %w64 = zext i32 %w32 to i64
  %wsh = shl i64 %w64, 3
  %wv = or i64 %wsh, 1
  %nsp_w = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp_w", "%wv", "_w")}
slow:
{tail_fb(1)}
}}""")

    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_string_at(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %arg = load i64, ptr %sp, align 8
  %rt = and i64 %rcvr, 7
  %at = and i64 %arg, 1
  %r_ptr = icmp eq i64 %rt, 0
  %a_smi = icmp ne i64 %at, 0
  %ok = and i1 %r_ptr, %a_smi
  br i1 %ok, label %ld_hdr, label %slow, !prof !0
ld_hdr:
  %rp = inttoptr i64 %rcvr to ptr
  %hdr = load i32, ptr %rp, align 4
  %fmt0 = lshr i32 %hdr, 24
  %fmt = and i32 %fmt0, 31
  %fhi = and i32 %fmt, -8
  %is_b = icmp eq i32 %fhi, 16
  br i1 %is_b, label %ld_ns, label %slow, !prof !0
ld_ns:
  %p_ns = getelementptr inbounds i8, ptr %rp, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %is_ovf = icmp eq i8 %ns8, -1
  br i1 %is_ovf, label %ovf_ns, label %sm_ns, !prof !1
ovf_ns:
  %p_ovf = getelementptr inbounds i8, ptr %rp, i64 -8
  %raw_ovf = load i64, ptr %p_ovf, align 8
  %ns_big = and i64 %raw_ovf, 72057594037927935
  br label %have_ns
sm_ns:
  %ns_sm = zext i8 %ns8 to i64
  br label %have_ns
have_ns:
  %ns = phi i64 [ %ns_big, %ovf_ns ], [ %ns_sm, %sm_ns ]
  %ix0 = ashr i64 %arg, 3
  %ix = add i64 %ix0, -1
  %ns8x = shl i64 %ns, 3
  %flo = and i32 %fmt, 7
  %flo64 = zext i32 %flo to i64
  %blen = sub i64 %ns8x, %flo64
  %inb = icmp ult i64 %ix, %blen
  br i1 %inb, label %ld_b, label %slow, !prof !0
ld_b:
  %boff = add i64 %ix, 8
  %bp = getelementptr inbounds i8, ptr %rp, i64 %boff
  %b8 = load i8, ptr %bp, align 1
  %b64 = zext i8 %b8 to i64
  %bsh = shl i64 %b64, 3
  %cv = or i64 %bsh, 2
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp", "%cv")}
slow:
{tail_fb(1)}
}}""")

    # 16. primitiveObjectAt (prim 68: CompiledCode>>objectAt:)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_object_at(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %arg = load i64, ptr %sp, align 8
  %at = and i64 %arg, 1
  %rt = and i64 %rcvr, 7
  %a_smi = icmp ne i64 %at, 0
  %r_ptr = icmp eq i64 %rt, 0
  %ok = and i1 %a_smi, %r_ptr
  br i1 %ok, label %chk_b, label %slow, !prof !0
chk_b:
  %rp = inttoptr i64 %rcvr to ptr
  %p_hd = getelementptr inbounds i8, ptr %rp, i64 8
  %hd = load i64, ptr %p_hd, align 8
  %nl0 = lshr i64 %hd, 3
  %nl = and i64 %nl0, 32767
  %ix0 = ashr i64 %arg, 3
  %ix1 = add i64 %ix0, -1
  %inb = icmp ule i64 %ix1, %nl
  br i1 %inb, label %fast, label %slow, !prof !0
fast:
  %ix8 = shl i64 %ix1, 3
  %off = add i64 %ix8, 8
  %ep = getelementptr inbounds i8, ptr %rp, i64 %off
  %val = load i64, ptr %ep, align 8
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp", "%val")}
slow:
{tail_fb(1)}
}}""")

    # 17. primitiveStringCompareWith (prim 158, 1-arg: ByteString>>compareWith:)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_string_compare(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %arg = load i64, ptr %sp, align 8
  %rt = and i64 %rcvr, 7
  %at = and i64 %arg, 7
  %both = or i64 %rt, %at
  %both_ptr = icmp eq i64 %both, 0
  br i1 %both_ptr, label %chk_fmts, label %slow, !prof !0
chk_fmts:
  %p1 = inttoptr i64 %rcvr to ptr
  %h1 = load i32, ptr %p1, align 4
  %f10 = lshr i32 %h1, 24
  %f1 = and i32 %f10, 31
  %f1hi = and i32 %f1, -8
  %ok1 = icmp eq i32 %f1hi, 16
  %p2 = inttoptr i64 %arg to ptr
  %h2 = load i32, ptr %p2, align 4
  %f20 = lshr i32 %h2, 24
  %f2 = and i32 %f20, 31
  %f2hi = and i32 %f2, -8
  %ok2 = icmp eq i32 %f2hi, 16
  %fok = and i1 %ok1, %ok2
  br i1 %fok, label %ld_l1, label %slow, !prof !0
ld_l1:
  %p_ns1 = getelementptr inbounds i8, ptr %p1, i64 7
  %ns1_8 = load i8, ptr %p_ns1, align 1
  %ov1 = icmp eq i8 %ns1_8, -1
  br i1 %ov1, label %ov1_b, label %sm1_b, !prof !1
ov1_b:
  %po1 = getelementptr inbounds i8, ptr %p1, i64 -8
  %ro1 = load i64, ptr %po1, align 8
  %ns1_big = and i64 %ro1, 72057594037927935
  br label %ld_l2
sm1_b:
  %ns1_sm = zext i8 %ns1_8 to i64
  br label %ld_l2
ld_l2:
  %ns1 = phi i64 [ %ns1_big, %ov1_b ], [ %ns1_sm, %sm1_b ]
  %p_ns2 = getelementptr inbounds i8, ptr %p2, i64 7
  %ns2_8 = load i8, ptr %p_ns2, align 1
  %ov2 = icmp eq i8 %ns2_8, -1
  br i1 %ov2, label %ov2_b, label %sm2_b, !prof !1
ov2_b:
  %po2 = getelementptr inbounds i8, ptr %p2, i64 -8
  %ro2 = load i64, ptr %po2, align 8
  %ns2_big = and i64 %ro2, 72057594037927935
  br label %cmp_prep
sm2_b:
  %ns2_sm = zext i8 %ns2_8 to i64
  br label %cmp_prep
cmp_prep:
  %ns2 = phi i64 [ %ns2_big, %ov2_b ], [ %ns2_sm, %sm2_b ]
  %l1a = shl i64 %ns1, 3
  %f1lo = and i32 %f1, 7
  %f1lo64 = zext i32 %f1lo to i64
  %len1 = sub i64 %l1a, %f1lo64
  %l2a = shl i64 %ns2, 3
  %f2lo = and i32 %f2, 7
  %f2lo64 = zext i32 %f2lo to i64
  %len2 = sub i64 %l2a, %f2lo64
  %lt_len = icmp ult i64 %len1, %len2
  %minl = select i1 %lt_len, i64 %len1, i64 %len2
  %use_simd = icmp uge i64 %minl, 32
  br i1 %use_simd, label %slow, label %chk_has_b, !prof !1
chk_has_b:
  %has_b = icmp ne i64 %minl, 0
  br i1 %has_b, label %loop, label %eq_prefix
loop:
  %i = phi i64 [ 0, %chk_has_b ], [ %inext, %loop_next ]
  %off = add i64 %i, 8
  %bp1 = getelementptr inbounds i8, ptr %p1, i64 %off
  %bp2 = getelementptr inbounds i8, ptr %p2, i64 %off
  %c1_8 = load i8, ptr %bp1, align 1
  %c2_8 = load i8, ptr %bp2, align 1
  %same = icmp eq i8 %c1_8, %c2_8
  br i1 %same, label %loop_next, label %diff_byte
loop_next:
  %inext = add nuw nsw i64 %i, 1
  %more = icmp ult i64 %inext, %minl
  br i1 %more, label %loop, label %eq_prefix, !llvm.loop !2
diff_byte:
  %c1 = zext i8 %c1_8 to i64
  %c2 = zext i8 %c2_8 to i64
  %cdiff = sub i64 %c1, %c2
  br label %finish
eq_prefix:
  %ldiff = sub i64 %len1, %len2
  br label %finish
finish:
  %diff = phi i64 [ %cdiff, %diff_byte ], [ %ldiff, %eq_prefix ]
  %dsh = shl i64 %diff, 3
  %res = or i64 %dsh, 1
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp", "%res")}
slow:
{tail_fb(1)}
}}""")

    # -------------------------------------------------------------------------
    # 2-arg Direct RSB PIC Primitive Stubs
    # -------------------------------------------------------------------------
    # 18. primitiveAtPut (prim 61) & primitiveStringAtPut (prim 64)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_at_put(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %val = load i64, ptr %sp, align 8
  %p_ix = getelementptr inbounds i64, ptr %sp, i64 1
  %ix_o = load i64, ptr %p_ix, align 8
  %rt = and i64 %rcvr, 7
  %it = and i64 %ix_o, 1
  %r_ptr = icmp eq i64 %rt, 0
  %i_smi = icmp ne i64 %it, 0
  %ok0 = and i1 %r_ptr, %i_smi
  br i1 %ok0, label %ld_hdr, label %slow, !prof !0
ld_hdr:
  %rp = inttoptr i64 %rcvr to ptr
  %hdr = load i32, ptr %rp, align 4
  %imm = and i32 %hdr, 8388608
  %mut = icmp eq i32 %imm, 0
  br i1 %mut, label %ld_ns, label %slow, !prof !0
ld_ns:
  %fmt0 = lshr i32 %hdr, 24
  %fmt = and i32 %fmt0, 31
  %p_ns = getelementptr inbounds i8, ptr %rp, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %is_ovf = icmp eq i8 %ns8, -1
  br i1 %is_ovf, label %ovf_ns, label %sm_ns, !prof !1
ovf_ns:
  %p_ovf = getelementptr inbounds i8, ptr %rp, i64 -8
  %raw_ovf = load i64, ptr %p_ovf, align 8
  %ns_big = and i64 %raw_ovf, 72057594037927935
  br label %have_ns
sm_ns:
  %ns_sm = zext i8 %ns8 to i64
  br label %have_ns
have_ns:
  %ns = phi i64 [ %ns_big, %ovf_ns ], [ %ns_sm, %sm_ns ]
  %ix0 = ashr i64 %ix_o, 3
  %ix = add i64 %ix0, -1
  %is_arr = icmp eq i32 %fmt, 2
  br i1 %is_arr, label %do_arr, label %chk_byte
do_arr:
  %inb_a = icmp ult i64 %ix, %ns
  br i1 %inb_a, label %chk_wb, label %slow, !prof !0
chk_wb:
  %slot_ix = phi i64 [ %ix, %do_arr ], [ %fv_ix, %fv_ok ]
  %vt = and i64 %val, 7
  %vptr = icmp eq i64 %vt, 0
  br i1 %vptr, label %wb_ptr, label %st_arr, !prof !1
wb_ptr:
  %p_sm = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPACE_MASK}
  %sm = load i64, ptr %p_sm, align 8
  %p_om = getelementptr inbounds i8, ptr %vm, i64 {OFF_OLD_MASK}
  %om = load i64, ptr %p_om, align 8
  %p_ps = getelementptr inbounds i8, ptr %vm, i64 {OFF_PERM_START}
  %ps = load i64, ptr %p_ps, align 8
  %rm_ = and i64 %rcvr, %sm
  %is_old = icmp eq i64 %rm_, %om
  %is_perm = icmp uge i64 %rcvr, %ps
  %r_chk = or i1 %is_old, %is_perm
  br i1 %r_chk, label %wb_old, label %st_arr
wb_old:
  %p_nm = getelementptr inbounds i8, ptr %vm, i64 {OFF_NEW_MASK}
  %nm = load i64, ptr %p_nm, align 8
  %vm_ = and i64 %val, %sm
  %c_new = icmp eq i64 %vm_, %nm
  %hrem = and i32 %hdr, 536870912
  %c_unrem = icmp eq i32 %hrem, 0
  %old_wb = and i1 %c_new, %c_unrem
  %need_wb = or i1 %is_perm, %old_wb
  br i1 %need_wb, label %slow, label %st_arr, !prof !1
st_arr:
  %ix8 = shl i64 %slot_ix, 3
  %aoff = add i64 %ix8, 8
  %ap = getelementptr inbounds i8, ptr %rp, i64 %aoff
  store i64 %val, ptr %ap, align 8
  %nsp_a = getelementptr inbounds i64, ptr %sp, i64 3
{rsb_ret("%nsp_a", "%val", "_a")}
chk_byte:
  %fhi = and i32 %fmt, -8
  %is_b = icmp eq i32 %fhi, 16
  br i1 %is_b, label %do_byte, label %chk_fixvar
chk_fixvar:
  %is_f3 = icmp eq i32 %fmt, 3
  %is_f4 = icmp eq i32 %fmt, 4
  %is_fv = or i1 %is_f3, %is_f4
  br i1 %is_fv, label %do_fixvar, label %slow, !prof !0
do_fixvar:
  %ci = and i32 %hdr, 4194303
  %ci_ge32 = icmp uge i32 %ci, 32
  %ci_nctx = icmp ne i32 %ci, 36
  %ci_ok = and i1 %ci_ge32, %ci_nctx
  br i1 %ci_ok, label %fv_ctbl, label %slow, !prof !0
fv_ctbl:
  %p_hr = getelementptr inbounds i8, ptr %vm, i64 {OFF_HIDDEN_ROOTS}
  %hr = load i64, ptr %p_hr, align 8
  %hrp = inttoptr i64 %hr to ptr
  %ci64 = zext i32 %ci to i64
  %maj = lshr i64 %ci64, 10
  %maj8 = shl i64 %maj, 3
  %majoff = add i64 %maj8, 8
  %pagep = getelementptr inbounds i8, ptr %hrp, i64 %majoff
  %page = load i64, ptr %pagep, align 8
  %p_nil = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}
  %nil = load i64, ptr %p_nil, align 8
  %pg_ok = icmp ne i64 %page, %nil
  br i1 %pg_ok, label %fv_ctbl2, label %slow, !prof !0
fv_ctbl2:
  %pageptr = inttoptr i64 %page to ptr
  %min = and i64 %ci64, 1023
  %min8 = shl i64 %min, 3
  %minoff = add i64 %min8, 8
  %clsp = getelementptr inbounds i8, ptr %pageptr, i64 %minoff
  %cls = load i64, ptr %clsp, align 8
  %cls_ok = icmp ne i64 %cls, %nil
  br i1 %cls_ok, label %fv_spec, label %slow, !prof !0
fv_spec:
  %clsptr = inttoptr i64 %cls to ptr
  %p_spec = getelementptr inbounds i8, ptr %clsptr, i64 24
  %spec = load i64, ptr %p_spec, align 8
  %spec_t = and i64 %spec, 1
  %spec_smi = icmp ne i64 %spec_t, 0
  %ff0 = lshr i64 %spec, 3
  %ff = and i64 %ff0, 65535
  %ns_ge = icmp uge i64 %ns, %ff
  %stsz = sub i64 %ns, %ff
  %inb_fv = icmp ult i64 %ix, %stsz
  %fv_ok1 = and i1 %spec_smi, %ns_ge
  %fv_ok2 = and i1 %fv_ok1, %inb_fv
  br i1 %fv_ok2, label %fv_ok, label %slow, !prof !0
fv_ok:
  %fv_ix = add i64 %ix, %ff
  br label %chk_wb
do_byte:
  %ns8x = shl i64 %ns, 3
  %flo = and i32 %fmt, 7
  %flo64 = zext i32 %flo to i64
  %blen = sub i64 %ns8x, %flo64
  %inb_b = icmp ult i64 %ix, %blen
  %vtb = and i64 %val, 7
  %vsmi = icmp eq i64 %vtb, 1
  %bv = lshr i64 %val, 3
  %b_ok = icmp ult i64 %bv, 256
  %bok1 = and i1 %inb_b, %vsmi
  %bok = and i1 %bok1, %b_ok
  br i1 %bok, label %st_byte, label %slow, !prof !0
st_byte:
  %boff = add i64 %ix, 8
  %bp = getelementptr inbounds i8, ptr %rp, i64 %boff
  %b8 = trunc i64 %bv to i8
  store i8 %b8, ptr %bp, align 1
  %nsp_b = getelementptr inbounds i64, ptr %sp, i64 3
{rsb_ret("%nsp_b", "%val", "_b")}
slow:
{tail_fb(2)}
}}""")

    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_string_at_put(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %val = load i64, ptr %sp, align 8
  %p_ix = getelementptr inbounds i64, ptr %sp, i64 1
  %ix_o = load i64, ptr %p_ix, align 8
  %rt = and i64 %rcvr, 7
  %it = and i64 %ix_o, 1
  %vt = and i64 %val, 7
  %r_ptr = icmp eq i64 %rt, 0
  %i_smi = icmp ne i64 %it, 0
  %v_ch = icmp eq i64 %vt, 2
  %bv = lshr i64 %val, 3
  %b_ok = icmp ult i64 %bv, 256
  %ok1 = and i1 %r_ptr, %i_smi
  %ok2 = and i1 %v_ch, %b_ok
  %ok0 = and i1 %ok1, %ok2
  br i1 %ok0, label %ld_hdr, label %slow, !prof !0
ld_hdr:
  %rp = inttoptr i64 %rcvr to ptr
  %hdr = load i32, ptr %rp, align 4
  %imm = and i32 %hdr, 8388608
  %mut = icmp eq i32 %imm, 0
  %fmt0 = lshr i32 %hdr, 24
  %fmt = and i32 %fmt0, 31
  %fhi = and i32 %fmt, -8
  %is_b = icmp eq i32 %fhi, 16
  %ok_h = and i1 %mut, %is_b
  br i1 %ok_h, label %ld_ns, label %slow, !prof !0
ld_ns:
  %p_ns = getelementptr inbounds i8, ptr %rp, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %is_ovf = icmp eq i8 %ns8, -1
  br i1 %is_ovf, label %ovf_ns, label %sm_ns, !prof !1
ovf_ns:
  %p_ovf = getelementptr inbounds i8, ptr %rp, i64 -8
  %raw_ovf = load i64, ptr %p_ovf, align 8
  %ns_big = and i64 %raw_ovf, 72057594037927935
  br label %have_ns
sm_ns:
  %ns_sm = zext i8 %ns8 to i64
  br label %have_ns
have_ns:
  %ns = phi i64 [ %ns_big, %ovf_ns ], [ %ns_sm, %sm_ns ]
  %ix0 = ashr i64 %ix_o, 3
  %ix = add i64 %ix0, -1
  %ns8x = shl i64 %ns, 3
  %flo = and i32 %fmt, 7
  %flo64 = zext i32 %flo to i64
  %blen = sub i64 %ns8x, %flo64
  %inb = icmp ult i64 %ix, %blen
  br i1 %inb, label %st_b, label %slow, !prof !0
st_b:
  %boff = add i64 %ix, 8
  %bp = getelementptr inbounds i8, ptr %rp, i64 %boff
  %b8 = trunc i64 %bv to i8
  store i8 %b8, ptr %bp, align 1
  %nsp = getelementptr inbounds i64, ptr %sp, i64 3
{rsb_ret("%nsp", "%val")}
slow:
{tail_fb(2)}
}}""")

    # 19. MiscPrimitivePlugin>>primitiveStringHash (2-arg: stringHash:initialHash:)
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_string_hash(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %ih_o = load i64, ptr %sp, align 8
  %p_str = getelementptr inbounds i64, ptr %sp, i64 1
  %str_o = load i64, ptr %p_str, align 8
  %iht = and i64 %ih_o, 1
  %st = and i64 %str_o, 7
  %ih_ok = icmp ne i64 %iht, 0
  %s_ptr = icmp eq i64 %st, 0
  %ok0 = and i1 %ih_ok, %s_ptr
  br i1 %ok0, label %chk_fmt, label %slow, !prof !0
chk_fmt:
  %sp_ = inttoptr i64 %str_o to ptr
  %hdr = load i32, ptr %sp_, align 4
  %fmt0 = lshr i32 %hdr, 24
  %fmt = and i32 %fmt0, 31
  %fhi = and i32 %fmt, -8
  %is_b = icmp eq i32 %fhi, 16
  br i1 %is_b, label %ld_ns, label %slow, !prof !0
ld_ns:
  %p_ns = getelementptr inbounds i8, ptr %sp_, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %is_ovf = icmp eq i8 %ns8, -1
  br i1 %is_ovf, label %ovf_ns, label %sm_ns, !prof !1
ovf_ns:
  %p_ovf = getelementptr inbounds i8, ptr %sp_, i64 -8
  %raw_ovf = load i64, ptr %p_ovf, align 8
  %ns_big = and i64 %raw_ovf, 72057594037927935
  br label %have_ns
sm_ns:
  %ns_sm = zext i8 %ns8 to i64
  br label %have_ns
have_ns:
  %ns = phi i64 [ %ns_big, %ovf_ns ], [ %ns_sm, %sm_ns ]
  %ns8x = shl i64 %ns, 3
  %flo = and i32 %fmt, 7
  %flo64 = zext i32 %flo to i64
  %blen = sub i64 %ns8x, %flo64
  %h0_64 = ashr i64 %ih_o, 3
  %h0 = trunc i64 %h0_64 to i32
  %has_b = icmp ne i64 %blen, 0
  br i1 %has_b, label %loop, label %done
loop:
  %i = phi i64 [ 0, %have_ns ], [ %inext, %loop ]
  %h = phi i32 [ %h0, %have_ns ], [ %hnext, %loop ]
  %boff = add i64 %i, 8
  %bp = getelementptr inbounds i8, ptr %sp_, i64 %boff
  %b8 = load i8, ptr %bp, align 1
  %b32 = zext i8 %b8 to i32
  %h1 = add i32 %h, %b32
  %hnext = mul i32 %h1, 1664525
  %inext = add nuw nsw i64 %i, 1
  %more = icmp ult i64 %inext, %blen
  br i1 %more, label %loop, label %done, !llvm.loop !2
done:
  %hfin = phi i32 [ %h0, %have_ns ], [ %hnext, %loop ]
  %h28 = and i32 %hfin, 268435455
  %h64 = zext i32 %h28 to i64
  %hsh = shl i64 %h64, 3
  %res = or i64 %hsh, 1
  %nsp = getelementptr inbounds i64, ptr %sp, i64 3
{rsb_ret("%nsp", "%res")}
slow:
{tail_fb(2)}
}}""")

    # -------------------------------------------------------------------------
    # 3-arg Direct RSB PIC Primitive Stub: MiscPrimitivePlugin>>primitiveIndexOfAsciiInString
    # -------------------------------------------------------------------------
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_index_of_ascii(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %start_o = load i64, ptr %sp, align 8
  %p_str = getelementptr inbounds i64, ptr %sp, i64 1
  %str_o = load i64, ptr %p_str, align 8
  %p_ch = getelementptr inbounds i64, ptr %sp, i64 2
  %ch_o = load i64, ptr %p_ch, align 8
  %both_s = and i64 %start_o, %ch_o
  %smi_ok = and i64 %both_s, 1
  %st = and i64 %str_o, 7
  %ok1 = icmp ne i64 %smi_ok, 0
  %ok2 = icmp eq i64 %st, 0
  %ok0 = and i1 %ok1, %ok2
  br i1 %ok0, label %chk_start, label %slow, !prof !0
chk_start:
  %start = ashr i64 %start_o, 3
  %ch = ashr i64 %ch_o, 3
  %st_ok = icmp sge i64 %start, 1
  br i1 %st_ok, label %chk_fmt, label %slow, !prof !0
chk_fmt:
  %sp_ = inttoptr i64 %str_o to ptr
  %hdr = load i32, ptr %sp_, align 4
  %fmt0 = lshr i32 %hdr, 24
  %fmt = and i32 %fmt0, 31
  %fhi = and i32 %fmt, -8
  %is_b = icmp eq i32 %fhi, 16
  br i1 %is_b, label %ld_ns, label %slow, !prof !0
ld_ns:
  %p_ns = getelementptr inbounds i8, ptr %sp_, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %is_ovf = icmp eq i8 %ns8, -1
  br i1 %is_ovf, label %ovf_ns, label %sm_ns, !prof !1
ovf_ns:
  %p_ovf = getelementptr inbounds i8, ptr %sp_, i64 -8
  %raw_ovf = load i64, ptr %p_ovf, align 8
  %ns_big = and i64 %raw_ovf, 72057594037927935
  br label %have_ns
sm_ns:
  %ns_sm = zext i8 %ns8 to i64
  br label %have_ns
have_ns:
  %ns = phi i64 [ %ns_big, %ovf_ns ], [ %ns_sm, %sm_ns ]
  %ns8x = shl i64 %ns, 3
  %flo = and i32 %fmt, 7
  %flo64 = zext i32 %flo to i64
  %blen = sub i64 %ns8x, %flo64
  %pos0 = add i64 %start, -1
  %ch_in = icmp ult i64 %ch, 256
  %in_rng = icmp ult i64 %pos0, %blen
  %run = and i1 %ch_in, %in_rng
  br i1 %run, label %loop_pre, label %not_found
loop_pre:
  %rem_scan = sub i64 %blen, %pos0
  %use_simd_idx = icmp uge i64 %rem_scan, 32
  br i1 %use_simd_idx, label %slow, label %loop_go, !prof !1
loop_go:
  %ch8 = trunc i64 %ch to i8
  br label %loop
loop:
  %pos = phi i64 [ %pos0, %loop_go ], [ %pnext, %loop_next ]
  %boff = add i64 %pos, 8
  %bp = getelementptr inbounds i8, ptr %sp_, i64 %boff
  %b8 = load i8, ptr %bp, align 1
  %eq = icmp eq i8 %b8, %ch8
  br i1 %eq, label %found, label %loop_next
loop_next:
  %pnext = add nuw nsw i64 %pos, 1
  %more = icmp ult i64 %pnext, %blen
  br i1 %more, label %loop, label %not_found, !llvm.loop !2
found:
  %pos1 = add i64 %pos, 1
  %psh = shl i64 %pos1, 3
  %res_f = or i64 %psh, 1
  %nsp_f = getelementptr inbounds i64, ptr %sp, i64 4
{rsb_ret("%nsp_f", "%res_f", "_f")}
not_found:
  %nsp_n = getelementptr inbounds i64, ptr %sp, i64 4
{rsb_ret("%nsp_n", "1", "_n")}
slow:
{tail_fb(3)}
}}""")

    # -------------------------------------------------------------------------
    # 4-arg Direct RSB PIC Primitive Stub: primitiveStringReplace (prim 105, byte-to-byte!)
    # -------------------------------------------------------------------------
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_string_replace(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %rs_o = load i64, ptr %sp, align 8
  %p_repl = getelementptr inbounds i64, ptr %sp, i64 1
  %repl = load i64, ptr %p_repl, align 8
  %p_stop = getelementptr inbounds i64, ptr %sp, i64 2
  %stop_o = load i64, ptr %p_stop, align 8
  %p_start = getelementptr inbounds i64, ptr %sp, i64 3
  %start_o = load i64, ptr %p_start, align 8

  %s1 = and i64 %start_o, %stop_o
  %s2 = and i64 %s1, %rs_o
  %smi_ok = and i64 %s2, 1
  %ptrs = or i64 %rcvr, %repl
  %pt = and i64 %ptrs, 7
  %ok1 = icmp ne i64 %smi_ok, 0
  %ok2 = icmp eq i64 %pt, 0
  %diff_obj = icmp ne i64 %rcvr, %repl
  %ok12 = and i1 %ok1, %ok2
  %ok0 = and i1 %ok12, %diff_obj
  br i1 %ok0, label %chk_hdrs, label %slow, !prof !0
chk_hdrs:
  %dp = inttoptr i64 %rcvr to ptr
  %dh = load i32, ptr %dp, align 4
  %dimm = and i32 %dh, 8388608
  %dmut = icmp eq i32 %dimm, 0
  br i1 %dmut, label %chk_fmts, label %slow, !prof !0
chk_fmts:
  %df0 = lshr i32 %dh, 24
  %df = and i32 %df0, 31
  %sp_ = inttoptr i64 %repl to ptr
  %sh = load i32, ptr %sp_, align 4
  %sf0 = lshr i32 %sh, 24
  %sf = and i32 %sf0, 31
  %dfhi = and i32 %df, -8
  %dok = icmp eq i32 %dfhi, 16
  %sfhi = and i32 %sf, -8
  %sok = icmp eq i32 %sfhi, 16
  %both_b = and i1 %dok, %sok
  br i1 %both_b, label %ld_dlen, label %chk_arr
chk_arr:
  %da_ok = icmp eq i32 %df, 2
  %sa_ok = icmp eq i32 %sf, 2
  %both_a = and i1 %da_ok, %sa_ok
  br i1 %both_a, label %ld_dlen, label %slow, !prof !0
ld_dlen:
  %is_arr_cp = phi i1 [ false, %chk_fmts ], [ true, %chk_arr ]
  %p_dns = getelementptr inbounds i8, ptr %dp, i64 7
  %dns8 = load i8, ptr %p_dns, align 1
  %dov = icmp eq i8 %dns8, -1
  br i1 %dov, label %dov_b, label %dsm_b, !prof !1
dov_b:
  %pdo = getelementptr inbounds i8, ptr %dp, i64 -8
  %rdo = load i64, ptr %pdo, align 8
  %dns_big = and i64 %rdo, 72057594037927935
  br label %ld_slen
dsm_b:
  %dns_sm = zext i8 %dns8 to i64
  br label %ld_slen
ld_slen:
  %dns = phi i64 [ %dns_big, %dov_b ], [ %dns_sm, %dsm_b ]
  %p_sns = getelementptr inbounds i8, ptr %sp_, i64 7
  %sns8 = load i8, ptr %p_sns, align 1
  %sov = icmp eq i8 %sns8, -1
  br i1 %sov, label %sov_b, label %ssm_b, !prof !1
sov_b:
  %pso = getelementptr inbounds i8, ptr %sp_, i64 -8
  %rso = load i64, ptr %pso, align 8
  %sns_big = and i64 %rso, 72057594037927935
  br label %chk_bnds
ssm_b:
  %sns_sm = zext i8 %sns8 to i64
  br label %chk_bnds
chk_bnds:
  %sns = phi i64 [ %sns_big, %sov_b ], [ %sns_sm, %ssm_b ]
  %start = ashr i64 %start_o, 3
  %stop = ashr i64 %stop_o, 3
  %rstart = ashr i64 %rs_o, 3
  %start_m1 = sub i64 %start, 1
  %c_st = icmp sge i64 %start, 1
  %c_le = icmp sge i64 %stop, %start_m1
  %c_rs = icmp sge i64 %rstart, 1
  %cnt0 = sub i64 %stop, %start
  %cnt = add i64 %cnt0, 1
  %rend0 = add i64 %rstart, %cnt0
  %b_pre1 = and i1 %c_st, %c_le
  %b_pre = and i1 %b_pre1, %c_rs
  br i1 %b_pre, label %kind_bnds, label %slow, !prof !0
kind_bnds:
  br i1 %is_arr_cp, label %arr_bnds, label %byte_bnds
byte_bnds:
  %d8 = shl i64 %dns, 3
  %dlo = and i32 %df, 7
  %dlo64 = zext i32 %dlo to i64
  %dlen = sub i64 %d8, %dlo64
  %s8 = shl i64 %sns, 3
  %slo = and i32 %sf, 7
  %slo64 = zext i32 %slo to i64
  %slen = sub i64 %s8, %slo64
  %c_db = icmp sle i64 %stop, %dlen
  %c_sb = icmp sle i64 %rend0, %slen
  %bok = and i1 %c_db, %c_sb
  br i1 %bok, label %copy_prep, label %slow, !prof !0
copy_prep:
  %is_z_b = icmp eq i64 %cnt, 0
  br i1 %is_z_b, label %done, label %copy_prep2, !prof !1
copy_prep2:
  %use_simd_cp = icmp uge i64 %cnt, 64
  br i1 %use_simd_cp, label %slow, label %copy_go, !prof !1
copy_go:
  %doff = add i64 %start, 7
  %soff = add i64 %rstart, 7
  %dst_p = getelementptr inbounds i8, ptr %dp, i64 %doff
  %src_p = getelementptr inbounds i8, ptr %sp_, i64 %soff
  %has_8 = icmp uge i64 %cnt, 8
  br i1 %has_8, label %loop8, label %tail_chk
loop8:
  %i8 = phi i64 [ 0, %copy_go ], [ %i8n, %loop8 ]
  %sp8 = getelementptr inbounds i8, ptr %src_p, i64 %i8
  %dp8 = getelementptr inbounds i8, ptr %dst_p, i64 %i8
  %w = load i64, ptr %sp8, align 1
  store i64 %w, ptr %dp8, align 1
  %i8n = add nuw nsw i64 %i8, 8
  %rem8 = sub i64 %cnt, %i8n
  %more8 = icmp uge i64 %rem8, 8
  br i1 %more8, label %loop8, label %tail_chk, !llvm.loop !2
tail_chk:
  %it0 = phi i64 [ 0, %copy_go ], [ %i8n, %loop8 ]
  %has_t = icmp ult i64 %it0, %cnt
  br i1 %has_t, label %loopt, label %done
loopt:
  %it = phi i64 [ %it0, %tail_chk ], [ %itn, %loopt ]
  %spt = getelementptr inbounds i8, ptr %src_p, i64 %it
  %dpt = getelementptr inbounds i8, ptr %dst_p, i64 %it
  %b = load i8, ptr %spt, align 1
  store i8 %b, ptr %dpt, align 1
  %itn = add nuw nsw i64 %it, 1
  %moret = icmp ult i64 %itn, %cnt
  br i1 %moret, label %loopt, label %done, !llvm.loop !2
arr_bnds:
  %ca_db = icmp sle i64 %stop, %dns
  %ca_sb = icmp sle i64 %rend0, %sns
  %aok = and i1 %ca_db, %ca_sb
  br i1 %aok, label %arr_prep, label %slow, !prof !0
arr_prep:
  %is_z_a = icmp eq i64 %cnt, 0
  br i1 %is_z_a, label %done, label %arr_wb, !prof !1
arr_wb:
  %p_sm = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPACE_MASK}
  %sm = load i64, ptr %p_sm, align 8
  %p_om = getelementptr inbounds i8, ptr %vm, i64 {OFF_OLD_MASK}
  %om = load i64, ptr %p_om, align 8
  %p_ps = getelementptr inbounds i8, ptr %vm, i64 {OFF_PERM_START}
  %ps = load i64, ptr %p_ps, align 8
  %rm_ = and i64 %rcvr, %sm
  %is_old = icmp eq i64 %rm_, %om
  %is_perm = icmp uge i64 %rcvr, %ps
  %hrem = and i32 %dh, 536870912
  %c_unrem = icmp eq i32 %hrem, 0
  %old_unrem = and i1 %is_old, %c_unrem
  %need_wb = or i1 %is_perm, %old_unrem
  br i1 %need_wb, label %slow, label %arr_go, !prof !1
arr_go:
  %da8 = shl i64 %start_m1, 3
  %daoff = add i64 %da8, 8
  %rs_m1 = sub i64 %rstart, 1
  %sa8 = shl i64 %rs_m1, 3
  %saoff = add i64 %sa8, 8
  %adst_p = getelementptr inbounds i8, ptr %dp, i64 %daoff
  %asrc_p = getelementptr inbounds i8, ptr %sp_, i64 %saoff
  br label %arr_loop
arr_loop:
  %ai = phi i64 [ 0, %arr_go ], [ %ain, %arr_loop ]
  %ai8 = shl i64 %ai, 3
  %asp = getelementptr inbounds i8, ptr %asrc_p, i64 %ai8
  %adp = getelementptr inbounds i8, ptr %adst_p, i64 %ai8
  %aw = load i64, ptr %asp, align 8
  store i64 %aw, ptr %adp, align 8
  %ain = add nuw nsw i64 %ai, 1
  %amore = icmp ult i64 %ain, %cnt
  br i1 %amore, label %arr_loop, label %done, !llvm.loop !2
done:
  %nsp = getelementptr inbounds i64, ptr %sp, i64 5
{rsb_ret("%nsp", "%rcvr")}
slow:
{tail_fb(4)}
}}""")

    # -------------------------------------------------------------------------
    # Direct Hardware-RSB FullBlockClosure Activation Stubs (0, 1, 2 args + NoCS)
    # Checks numArgs, numSlots, jitMethodTable (bit 0 = is_block, bit 1 = zero_nils),
    # unrolls nc=0/1/2, skips cb->header on nc=0 && zero_nils, and jumps directly
    # into the compiled block; block's local return (93/94) returns via RSB retq/ret!
    # -------------------------------------------------------------------------
    for na, is_nocs in ((0, False), (1, False), (2, False), (0, True)):
        exp_na_smi = (na << 3) | 1
        fl_val = (na << 8) | 16777217
        fn_name = "llvmir_jit_pic_block_0_nocs" if is_nocs else f"llvmir_jit_pic_block_{na}"
        slow_target = "@llvmir_jit_prim_fallback_0" if is_nocs else f"@llvmir_jit_pic_block_slow_{na}"
        if na == 0:
            push_r = (
                "  %sp0 = getelementptr inbounds i64, ptr %sp, i64 -1\n"
                "  store i64 %rcvr, ptr %sp0, align 8\n"
            )
            sp_frame_base = "%sp0"
        else:
            push_r = ""
            sp_frame_base = "%sp"
        ovf_block = (
            f"  %ro = musttail call {cc} i64 @llvmir_jit_prim_fallback_0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m)\n"
            f"  ret i64 %ro"
            if is_nocs else
            f"  %cb_ptr_o = inttoptr i64 %cb to ptr\n"
            f"  %p_hdo = getelementptr inbounds i8, ptr %cb_ptr_o, i64 8\n"
            f"  %hdo = load i64, ptr %p_hdo, align 8\n"
            f"  %lbytes = and i64 %hdo, 262136\n"
            f"  %ip_off = add i64 %lbytes, 16\n"
            f"  %new_ip = getelementptr inbounds i8, ptr %cb_ptr_o, i64 %ip_off\n"
            f"  %ro = musttail call {cc} i64 @llvmir_thunk_overflow(ptr %vm, ptr %new_ip, ptr %sp3, ptr %f32, i64 0, i64 %cb)\n"
            f"  ret i64 %ro"
        )

        out.append(f"""
define dso_local {cc} i64 @{fn_name}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %rptr = inttoptr i64 %rcvr to ptr
  %p_na = getelementptr inbounds i8, ptr %rptr, i64 24
  %c_na = load i64, ptr %p_na, align 8
  %ok_na = icmp eq i64 %c_na, {exp_na_smi}
  br i1 %ok_na, label %chk_mtbl, label %slow, !prof !0
chk_mtbl:
  %p_cb = getelementptr inbounds i8, ptr %rptr, i64 16
  %cb = load i64, ptr %p_cb, align 8
  %p_mt = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_MTBL}
  %mt = load ptr, ptr %p_mt, align 8
  %cb_sh = lshr i64 %cb, 4
  %cb_ix = and i64 %cb_sh, 16383
  %cb_bo = shl i64 %cb_ix, 4
  %cb_me = getelementptr inbounds i8, ptr %mt, i64 %cb_bo
  %cb_mm = load i64, ptr %cb_me, align 8
  %cb_hit = icmp eq i64 %cb_mm, %cb
  br i1 %cb_hit, label %chk_blkbit, label %slow, !prof !0
chk_blkbit:
  %p_cbj = getelementptr inbounds i8, ptr %cb_me, i64 8
  %cbj_raw = load i64, ptr %p_cbj, align 8
  %is_blk_code = and i64 %cbj_raw, 1
  %ok_blk = icmp ne i64 %is_blk_code, 0
  br i1 %ok_blk, label %chk_ns, label %slow, !prof !0
chk_ns:
  %p_ns = getelementptr inbounds i8, ptr %rptr, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %ok_ns = icmp ne i8 %ns8, -1
  br i1 %ok_ns, label %chk_br, label %slow, !prof !0
chk_br:
  %p_br = getelementptr inbounds i8, ptr %rptr, i64 32
  %br = load i64, ptr %p_br, align 8
  %br_tag = and i64 %br, 7
  %br_is_ptr = icmp eq i64 %br_tag, 0
  br i1 %br_is_ptr, label %chk_brfwd, label %do_act
chk_brfwd:
  %br_ptr = inttoptr i64 %br to ptr
  %br_h = load i32, ptr %br_ptr, align 4
  %br_f = and i32 %br_h, 4194295
  %br_fwd = icmp eq i32 %br_f, 0
  br i1 %br_fwd, label %slow, label %do_act, !prof !1
do_act:
  %p_nil = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}
  %nil = load i64, ptr %p_nil, align 8
{push_r}  %sp1 = getelementptr inbounds i8, ptr {sp_frame_base}, i64 -48
  %f40 = getelementptr inbounds i8, ptr %sp1, i64 40
  store ptr %ip, ptr %f40, align 8
  %f32 = getelementptr inbounds i8, ptr %sp1, i64 32
  store ptr %fp, ptr %f32, align 8
  %f24 = getelementptr inbounds i8, ptr %sp1, i64 24
  store i64 %cb, ptr %f24, align 8
  %f16 = getelementptr inbounds i8, ptr %sp1, i64 16
  store i64 %nil, ptr %f16, align 8
  %f8 = getelementptr inbounds i8, ptr %sp1, i64 8
  store i64 {fl_val}, ptr %f8, align 8
  store i64 %br, ptr %sp1, align 8
  %is_nc0 = icmp eq i8 %ns8, 4
  %has_zn = and i64 %cbj_raw, 2
  %is_zn = icmp ne i64 %has_zn, 0
  %ultra_fast = and i1 %is_nc0, %is_zn
  br i1 %ultra_fast, label %after_nils, label %chk_nc, !prof !0
chk_nc:
  br i1 %is_nc0, label %after_copy, label %chk_nc1, !prof !0
chk_nc1:
  %is_nc1 = icmp eq i8 %ns8, 5
  br i1 %is_nc1, label %do_nc1, label %chk_nc2, !prof !0
do_nc1:
  %p_c0a = getelementptr inbounds i8, ptr %rptr, i64 40
  %c0a = load i64, ptr %p_c0a, align 8
  %sp_c1a = getelementptr inbounds i8, ptr %sp1, i64 -8
  store i64 %c0a, ptr %sp_c1a, align 8
  br label %after_copy
chk_nc2:
  %is_nc2 = icmp eq i8 %ns8, 6
  br i1 %is_nc2, label %do_nc2, label %copy_pre, !prof !0
do_nc2:
  %p_c0b = getelementptr inbounds i8, ptr %rptr, i64 40
  %c0b = load i64, ptr %p_c0b, align 8
  %p_c1b = getelementptr inbounds i8, ptr %rptr, i64 48
  %c1b = load i64, ptr %p_c1b, align 8
  %sp_c1b = getelementptr inbounds i8, ptr %sp1, i64 -8
  store i64 %c0b, ptr %sp_c1b, align 8
  %sp_c2b = getelementptr inbounds i8, ptr %sp1, i64 -16
  store i64 %c1b, ptr %sp_c2b, align 8
  br label %after_copy
copy_pre:
  %ns64_p = zext i8 %ns8 to i64
  %nc_p = sub i64 %ns64_p, 4
  %has_nc = icmp sgt i64 %nc_p, 0
  br i1 %has_nc, label %copy_loop, label %after_copy, !prof !0
copy_loop:
  %ci = phi i64 [ 0, %copy_pre ], [ %ci_next, %copy_loop ]
  %sp_c = phi ptr [ %sp1, %copy_pre ], [ %sp_c1, %copy_loop ]
  %ci8 = shl i64 %ci, 3
  %coff = add i64 %ci8, 40
  %cp = getelementptr inbounds i8, ptr %rptr, i64 %coff
  %cv = load i64, ptr %cp, align 8
  %sp_c1 = getelementptr inbounds i64, ptr %sp_c, i64 -1
  store i64 %cv, ptr %sp_c1, align 8
  %ci_next = add nuw nsw i64 %ci, 1
  %c_done = icmp eq i64 %ci_next, %nc_p
  br i1 %c_done, label %after_copy, label %copy_loop, !llvm.loop !2
after_copy:
  %sp2 = phi ptr [ %sp1, %chk_nc ], [ %sp_c1a, %do_nc1 ], [ %sp_c2b, %do_nc2 ], [ %sp1, %copy_pre ], [ %sp_c1, %copy_loop ]
  br i1 %is_zn, label %after_nils, label %chk_nils, !prof !0
chk_nils:
  %cb_ptr = inttoptr i64 %cb to ptr
  %p_hd = getelementptr inbounds i8, ptr %cb_ptr, i64 8
  %hd = load i64, ptr %p_hd, align 8
  %nt0 = lshr i64 %hd, 21
  %nt = and i64 %nt0, 63
  %ns64 = zext i8 %ns8 to i64
  %nc = sub i64 %ns64, 4
  %ac_nc = add i64 {na}, %nc
  %has_nils = icmp ult i64 %ac_nc, %nt
  br i1 %has_nils, label %nil_loop, label %after_nils, !prof !1
nil_loop:
  %ni = phi i64 [ %ac_nc, %chk_nils ], [ %ni_next, %nil_loop ]
  %sp_n = phi ptr [ %sp2, %chk_nils ], [ %sp_n1, %nil_loop ]
  %sp_n1 = getelementptr inbounds i64, ptr %sp_n, i64 -1
  store i64 %nil, ptr %sp_n1, align 8
  %ni_next = add nuw nsw i64 %ni, 1
  %n_done = icmp eq i64 %ni_next, %nt
  br i1 %n_done, label %after_nils, label %nil_loop, !llvm.loop !2
after_nils:
  %sp3 = phi ptr [ %sp1, %do_act ], [ %sp2, %after_copy ], [ %sp2, %chk_nils ], [ %sp_n1, %nil_loop ]
  %p_limp = getelementptr inbounds i8, ptr %vm, i64 {OFF_STACK_LIM_P}
  %limp = load ptr, ptr %p_limp, align 8
  %lim = load volatile ptr, ptr %limp, align 8
  %ovf = icmp ult ptr %sp3, %lim
  br i1 %ovf, label %do_ovf, label %go_jit, !prof !1
do_ovf:
{ovf_block}
go_jit:
  %cbj_clr = and i64 %cbj_raw, -4
  %cbj = inttoptr i64 %cbj_clr to ptr
  %rj = musttail call {cc} i64 %cbj(ptr %vm, ptr poison, ptr %sp3, ptr %f32, i64 0, i64 %cb)
  ret i64 %rj
slow:
  %rs = musttail call {cc} i64 {slow_target}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m)
  ret i64 %rs
}}""")
        if is_nocs:
            continue
        out.append(f"""
define dso_local {cc} i64 @llvmir_jit_pic_block_slow_{na}_impl(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) cold noinline nounwind {{
  %rptr = inttoptr i64 %rcvr to ptr
  %p_na = getelementptr inbounds i8, ptr %rptr, i64 24
  %c_na = load i64, ptr %p_na, align 8
  %ok_na = icmp eq i64 %c_na, {exp_na_smi}
  br i1 %ok_na, label %chk_ns, label %to_fb, !prof !0
chk_ns:
  %p_ns = getelementptr inbounds i8, ptr %rptr, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %ok_ns = icmp ne i8 %ns8, -1
  br i1 %ok_ns, label %chk_cb, label %to_fb, !prof !0
chk_cb:
  %p_cb = getelementptr inbounds i8, ptr %rptr, i64 16
  %cb = load i64, ptr %p_cb, align 8
  %cb_tag = and i64 %cb, 7
  %cb_ok = icmp eq i64 %cb_tag, 0
  br i1 %cb_ok, label %chk_cbf, label %to_fb, !prof !0
chk_cbf:
  %cbp = inttoptr i64 %cb to ptr
  %cbh = load i32, ptr %cbp, align 4
  %cbf0 = lshr i32 %cbh, 24
  %cbf = and i32 %cbf0, 31
  %cbf_ok = icmp uge i32 %cbf, 24
  br i1 %cbf_ok, label %chk_br, label %to_fb, !prof !0
chk_br:
  %p_br = getelementptr inbounds i8, ptr %rptr, i64 32
  %br = load i64, ptr %p_br, align 8
  %br_tag = and i64 %br, 7
  %br_ptr_b = icmp eq i64 %br_tag, 0
  br i1 %br_ptr_b, label %chk_brfwd, label %do_act_p1
chk_brfwd:
  %brp = inttoptr i64 %br to ptr
  %brh = load i32, ptr %brp, align 4
  %brf = and i32 %brh, 4194295
  %br_fwd = icmp eq i32 %brf, 0
  br i1 %br_fwd, label %to_fb, label %do_act_p1, !prof !1
do_act_p1:
{push_r}  %p_acp = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARGC_P}
  %acp = load ptr, ptr %p_acp, align 8
  store i64 {na}, ptr %acp, align 8
  %p_cm = getelementptr inbounds i8, ptr %fp, i64 -8
  %cm = load i64, ptr %p_cm, align 8
  %ra = musttail call {cc} i64 @llvmir_activate_closure(ptr %vm, ptr %ip, ptr {sp_frame_base}, ptr %fp, i64 0, i64 %cm)
  ret i64 %ra
to_fb:
{push_r.replace("%sp0", "%sp_fb0")}  %fb_mode = call i32 @llvmir_rt_jit_prim_fallback(ptr %vm, ptr %ip, ptr {sp_frame_base.replace("%sp0", "%sp_fb0")}, ptr %fp, i64 %callee_m, i32 {na | 256})
  %fb_m64 = zext i32 %fb_mode to i64
  %rfb = musttail call {cc} i64 @llvmir_jit_prim_fallback_slow_dispatch(ptr %vm, ptr poison, ptr poison, ptr poison, i64 %fb_m64, i64 poison)
  ret i64 %rfb
}}""")

    # -------------------------------------------------------------------------
    # Additional Direct Hardware-RSB PIC Leaf Stubs (makePoint, truncated,
    # integerAt/Put, perform:/perform:with:)
    # -------------------------------------------------------------------------
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_make_point(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %y = load i64, ptr %sp, align 8
  %xt = and i64 %rcvr, 5
  %x_imm = icmp ne i64 %xt, 0
  br i1 %x_imm, label %chk_y, label %chk_xbf, !prof !0
chk_xbf:
  %x0 = and i64 %rcvr, 7
  %xp = icmp eq i64 %x0, 0
  br i1 %xp, label %ld_xbf, label %slow, !prof !0
ld_xbf:
  %xptr = inttoptr i64 %rcvr to ptr
  %xh = load i32, ptr %xptr, align 4
  %xci = and i32 %xh, 4194303
  %xbf = icmp eq i32 %xci, 34
  br i1 %xbf, label %chk_y, label %slow, !prof !0
chk_y:
  %yt = and i64 %y, 5
  %y_imm = icmp ne i64 %yt, 0
  br i1 %y_imm, label %alloc, label %chk_ybf, !prof !0
chk_ybf:
  %y0 = and i64 %y, 7
  %yp = icmp eq i64 %y0, 0
  br i1 %yp, label %ld_ybf, label %slow, !prof !0
ld_ybf:
  %yptr = inttoptr i64 %y to ptr
  %yh = load i32, ptr %yptr, align 4
  %yci = and i32 %yh, 4194303
  %ybf = icmp eq i32 %yci, 34
  br i1 %ybf, label %alloc, label %slow, !prof !0
alloc:
  %p_ph = getelementptr inbounds i8, ptr %vm, i64 {OFF_POINT_HDR}
  %phdr = load i64, ptr %p_ph, align 8
  %ph_ok = icmp ne i64 %phdr, 0
  br i1 %ph_ok, label %try_eden, label %slow, !prof !0
try_eden:
  %p_fsp = getelementptr inbounds i8, ptr %vm, i64 {OFF_FREE_START_P}
  %fsp = load ptr, ptr %p_fsp, align 8
  %p_stp = getelementptr inbounds i8, ptr %vm, i64 {OFF_SCAV_THR_P}
  %stp = load ptr, ptr %p_stp, align 8
  %fs = load i64, ptr %fsp, align 8
  %thr = load i64, ptr %stp, align 8
  %nfs = add i64 %fs, 24
  %fits = icmp ule i64 %nfs, %thr
  br i1 %fits, label %do_alloc, label %slow, !prof !0
do_alloc:
  store i64 %nfs, ptr %fsp, align 8
  %ptp = inttoptr i64 %fs to ptr
  store i64 %phdr, ptr %ptp, align 8
  %px = getelementptr inbounds i8, ptr %ptp, i64 8
  store i64 %rcvr, ptr %px, align 8
  %py = getelementptr inbounds i8, ptr %ptp, i64 16
  store i64 %y, ptr %py, align 8
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp", "%fs")}
slow:
{tail_fb(1)}
}}

define dso_local {cc} i64 @llvmir_jit_prim_truncated(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %tag = and i64 %rcvr, 7
  %is_sf = icmp eq i64 %tag, 4
  br i1 %is_sf, label %decode, label %slow, !prof !0
decode:
  %rot0 = lshr i64 %rcvr, 3
  %nz = icmp ugt i64 %rot0, 1
  %adj = add i64 %rot0, 8070450532247928832
  %rot1 = select i1 %nz, i64 %adj, i64 %rot0
  %lo = lshr i64 %rot1, 1
  %hi = shl i64 %rot1, 63
  %bits = or i64 %lo, %hi
  %d = bitcast i64 %bits to double
  %ge_min = fcmp oge double %d, -1.152921504606846976e+18
  %le_max = fcmp olt double %d, 1.152921504606846976e+18
  %in_rng = and i1 %ge_min, %le_max
  br i1 %in_rng, label %done, label %slow, !prof !0
done:
  %iv = fptosi double %d to i64
  %s0 = shl i64 %iv, 3
  %res = or i64 %s0, 1
{rsb_ret("%sp", "%res")}
slow:
{tail_fb(0)}
}}

define dso_local {cc} i64 @llvmir_jit_prim_int_at(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %ix = load i64, ptr %sp, align 8
  %rtag = and i64 %rcvr, 7
  %rptr_ok = icmp eq i64 %rtag, 0
  %ix_smi = and i64 %ix, 1
  %ix_ok = icmp ne i64 %ix_smi, 0
  %ok0 = and i1 %rptr_ok, %ix_ok
  br i1 %ok0, label %ld_hdr, label %slow, !prof !0
ld_hdr:
  %rp = inttoptr i64 %rcvr to ptr
  %hdr = load i32, ptr %rp, align 4
  %fmt0 = lshr i32 %hdr, 24
  %fmt = and i32 %fmt0, 31
  %p_ns = getelementptr inbounds i8, ptr %rp, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %is_ovf = icmp eq i8 %ns8, -1
  br i1 %is_ovf, label %ovf_ns, label %sm_ns, !prof !1
ovf_ns:
  %p_ovf = getelementptr inbounds i8, ptr %rp, i64 -8
  %raw_ovf = load i64, ptr %p_ovf, align 8
  %ns_big = and i64 %raw_ovf, 72057594037927935
  br label %got_ns
sm_ns:
  %ns_sm = zext i8 %ns8 to i64
  br label %got_ns
got_ns:
  %ns = phi i64 [ %ns_big, %ovf_ns ], [ %ns_sm, %sm_ns ]
  %i_raw = ashr i64 %ix, 3
  %i = add i64 %i_raw, -1
  %is_l0 = icmp uge i32 %fmt, 10
  %is_l1 = icmp ule i32 %fmt, 11
  %is_long = and i1 %is_l0, %is_l1
  br i1 %is_long, label %do_long, label %chk_byte, !prof !0
do_long:
  %ns2 = shl i64 %ns, 1
  %f1 = and i32 %fmt, 1
  %f1_64 = zext i32 %f1 to i64
  %llen = sub i64 %ns2, %f1_64
  %linb = icmp ult i64 %i, %llen
  br i1 %linb, label %ld_long, label %slow, !prof !0
ld_long:
  %i4 = shl i64 %i, 2
  %loff = add i64 %i4, 8
  %lp = getelementptr inbounds i8, ptr %rp, i64 %loff
  %lv32 = load i32, ptr %lp, align 4
  %lv64 = sext i32 %lv32 to i64
  br label %ret_smi
chk_byte:
  %is_b0 = icmp uge i32 %fmt, 16
  %is_b1 = icmp ule i32 %fmt, 23
  %is_byte = and i1 %is_b0, %is_b1
  br i1 %is_byte, label %do_byte, label %slow, !prof !0
do_byte:
  %ns8x = shl i64 %ns, 3
  %f7 = and i32 %fmt, 7
  %f7_64 = zext i32 %f7 to i64
  %blen = sub i64 %ns8x, %f7_64
  %binb = icmp ult i64 %i, %blen
  br i1 %binb, label %ld_byte, label %slow, !prof !0
ld_byte:
  %boff = add i64 %i, 8
  %bp = getelementptr inbounds i8, ptr %rp, i64 %boff
  %bv8 = load i8, ptr %bp, align 1
  %bv64 = sext i8 %bv8 to i64
  br label %ret_smi
ret_smi:
  %iv = phi i64 [ %lv64, %ld_long ], [ %bv64, %ld_byte ]
  %s0 = shl i64 %iv, 3
  %res = or i64 %s0, 1
  %nsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%nsp", "%res")}
slow:
{tail_fb(1)}
}}

define dso_local {cc} i64 @llvmir_jit_prim_int_at_put(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %val = load i64, ptr %sp, align 8
  %p_ix = getelementptr inbounds i64, ptr %sp, i64 1
  %ix = load i64, ptr %p_ix, align 8
  %rtag = and i64 %rcvr, 7
  %rptr_ok = icmp eq i64 %rtag, 0
  %both_smi = and i64 %ix, %val
  %smi_ok = and i64 %both_smi, 1
  %s_ok = icmp ne i64 %smi_ok, 0
  %ok0 = and i1 %rptr_ok, %s_ok
  br i1 %ok0, label %ld_hdr, label %slow, !prof !0
ld_hdr:
  %rp = inttoptr i64 %rcvr to ptr
  %hdr = load i32, ptr %rp, align 4
  %imm = and i32 %hdr, 8388608
  %mut = icmp eq i32 %imm, 0
  br i1 %mut, label %ld_ns, label %slow, !prof !0
ld_ns:
  %fmt0 = lshr i32 %hdr, 24
  %fmt = and i32 %fmt0, 31
  %p_ns = getelementptr inbounds i8, ptr %rp, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %is_ovf = icmp eq i8 %ns8, -1
  br i1 %is_ovf, label %ovf_ns, label %sm_ns, !prof !1
ovf_ns:
  %p_ovf = getelementptr inbounds i8, ptr %rp, i64 -8
  %raw_ovf = load i64, ptr %p_ovf, align 8
  %ns_big = and i64 %raw_ovf, 72057594037927935
  br label %got_ns
sm_ns:
  %ns_sm = zext i8 %ns8 to i64
  br label %got_ns
got_ns:
  %ns = phi i64 [ %ns_big, %ovf_ns ], [ %ns_sm, %sm_ns ]
  %i_raw = ashr i64 %ix, 3
  %i = add i64 %i_raw, -1
  %v = ashr i64 %val, 3
  %is_l0 = icmp uge i32 %fmt, 10
  %is_l1 = icmp ule i32 %fmt, 11
  %is_long = and i1 %is_l0, %is_l1
  br i1 %is_long, label %do_long, label %chk_byte, !prof !0
do_long:
  %vr31 = ashr i64 %v, 31
  %vr31_1 = add i64 %vr31, 1
  %vl_ok = icmp ule i64 %vr31_1, 1
  %ns2 = shl i64 %ns, 1
  %f1 = and i32 %fmt, 1
  %f1_64 = zext i32 %f1 to i64
  %llen = sub i64 %ns2, %f1_64
  %linb = icmp ult i64 %i, %llen
  %lok = and i1 %vl_ok, %linb
  br i1 %lok, label %st_long, label %slow, !prof !0
st_long:
  %i4 = shl i64 %i, 2
  %loff = add i64 %i4, 8
  %lp = getelementptr inbounds i8, ptr %rp, i64 %loff
  %v32 = trunc i64 %v to i32
  store i32 %v32, ptr %lp, align 4
  br label %ret_val
chk_byte:
  %is_b0 = icmp uge i32 %fmt, 16
  %is_b1 = icmp ule i32 %fmt, 23
  %is_byte = and i1 %is_b0, %is_b1
  br i1 %is_byte, label %do_byte, label %slow, !prof !0
do_byte:
  %vr7 = ashr i64 %v, 7
  %vr7_1 = add i64 %vr7, 1
  %vb_ok = icmp ule i64 %vr7_1, 1
  %ns8x = shl i64 %ns, 3
  %f7 = and i32 %fmt, 7
  %f7_64 = zext i32 %f7 to i64
  %blen = sub i64 %ns8x, %f7_64
  %binb = icmp ult i64 %i, %blen
  %bok = and i1 %vb_ok, %binb
  br i1 %bok, label %st_byte, label %slow, !prof !0
st_byte:
  %boff = add i64 %i, 8
  %bp = getelementptr inbounds i8, ptr %rp, i64 %boff
  %v8 = trunc i64 %v to i8
  store i8 %v8, ptr %bp, align 1
  br label %ret_val
ret_val:
  %nsp = getelementptr inbounds i64, ptr %sp, i64 3
{rsb_ret("%nsp", "%val")}
slow:
{tail_fb(2)}
}}""")

    for p_na in (0, 1):
        call_na = p_na + 1
        load_sel = (
            "  %sel = load i64, ptr %sp, align 8\n"
            if p_na == 0 else
            "  %p_sel = getelementptr inbounds i64, ptr %sp, i64 1\n"
            "  %sel = load i64, ptr %p_sel, align 8\n"
        )
        shift_arg = (
            ""
            if p_na == 0 else
            "  %a1 = load i64, ptr %sp, align 8\n"
            "  store i64 %a1, ptr %p_sel, align 8\n"
        )
        q_block = (
            f"""chk_q:
  %is_q = icmp ule i64 %pf, 519
  br i1 %is_q, label %do_q, label %slow, !prof !0
do_q:
  %q_iv = icmp uge i64 %pf, 264
  br i1 %q_iv, label %q_ldiv, label %q_const, !prof !0
q_ldiv:
  ; Matches StackInterpreter>>executeQuickPrimitive & Cogit>>genQuickReturnInstVar
  ; (Opal never emits quick-return ivar primitives 264..266 for Context slots 0..2).
  %qi = sub nsw i64 %pf, 264
  %qo = shl nuw nsw i64 %qi, 3
  %qo8 = add nuw nsw i64 %qo, 8
  %qrp = inttoptr i64 %rcvr to ptr
  %qp = getelementptr inbounds i8, ptr %qrp, i64 %qo8
  %qv = load i64, ptr %qp, align 8
  br label %q_ret
q_const:
  %q256 = icmp eq i64 %pf, 256
  %q257 = icmp eq i64 %pf, 257
  %q258 = icmp eq i64 %pf, 258
  %q259 = icmp eq i64 %pf, 259
  %p_qt = getelementptr inbounds i8, ptr %vm, i64 {OFF_TRUE}
  %qt = load i64, ptr %p_qt, align 8
  %p_qf = getelementptr inbounds i8, ptr %vm, i64 {OFF_FALSE}
  %qf = load i64, ptr %p_qf, align 8
  %p_qn = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}
  %qn = load i64, ptr %p_qn, align 8
  %qs0 = sub nsw i64 %pf, 261
  %qs1 = shl nsw i64 %qs0, 3
  %qs = or i64 %qs1, 1
  %qv3 = select i1 %q259, i64 %qn, i64 %qs
  %qv2 = select i1 %q258, i64 %qf, i64 %qv3
  %qv1 = select i1 %q257, i64 %qt, i64 %qv2
  %qv0 = select i1 %q256, i64 %rcvr, i64 %qv1
  br label %q_ret
q_ret:
  %qres = phi i64 [ %qv, %q_ldiv ], [ %qv0, %q_const ]
  %qnsp = getelementptr inbounds i64, ptr %sp, i64 2
{rsb_ret("%qnsp", "%qres", "_q")}"""
            if p_na == 0 else
            "chk_q:\n  br label %slow"
        )
        out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_perform_{p_na}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
{load_sel}  %st = and i64 %sel, 7
  %s_ptr = icmp eq i64 %st, 0
  br i1 %s_ptr, label %chk_sfwd, label %slow, !prof !0
chk_sfwd:
  %sp_p = inttoptr i64 %sel to ptr
  %sh = load i32, ptr %sp_p, align 4
  %sf = and i32 %sh, 4194295
  %sfwd = icmp eq i32 %sf, 0
  br i1 %sfwd, label %slow, label %get_ct, !prof !1
get_ct:
  %rt = and i64 %rcvr, 7
  %r_imm = icmp ne i64 %rt, 0
  br i1 %r_imm, label %have_ct, label %ld_ct
ld_ct:
  %rp = inttoptr i64 %rcvr to ptr
  %rh = load i32, ptr %rp, align 4
  %rci = and i32 %rh, 4194303
  %rci64 = zext i32 %rci to i64
  br label %have_ct
have_ct:
  %ctag = phi i64 [ %rt, %get_ct ], [ %rci64, %ld_ct ]
  %ct_nz = icmp ne i64 %ctag, 0
  %ct_nf = icmp ne i64 %ctag, 8
  %ct_ok = and i1 %ct_nz, %ct_nf
  br i1 %ct_ok, label %probe0, label %slow, !prof !0
probe0:
  %sel32 = trunc i64 %sel to i32
  %ct32 = trunc i64 %ctag to i32
  %ctsh = shl i32 %ct32, 3
  %h = xor i32 %sel32, %ctsh
  %p_mc = getelementptr inbounds i8, ptr %vm, i64 {OFF_MC}
  %mc_base = load ptr, ptr %p_mc, align 8
  %m0 = and i32 %h, 32760
  %m64_0 = zext i32 %m0 to i64
  %bo0 = shl i64 %m64_0, 3
  %e0 = getelementptr inbounds i8, ptr %mc_base, i64 %bo0
  %es0_p = getelementptr inbounds i8, ptr %e0, i64 8
  %es0 = load i64, ptr %es0_p, align 8
  %ec0_p = getelementptr inbounds i8, ptr %e0, i64 16
  %ec0 = load i64, ptr %ec0_p, align 8
  %ms0 = icmp eq i64 %es0, %sel
  %mc0 = icmp eq i64 %ec0, %ctag
  %hit0 = and i1 %ms0, %mc0
  br i1 %hit0, label %hit, label %probe1, !prof !0
probe1:
  %h1 = lshr i32 %h, 1
  %m1 = and i32 %h1, 32760
  %m64_1 = zext i32 %m1 to i64
  %bo1 = shl i64 %m64_1, 3
  %e1 = getelementptr inbounds i8, ptr %mc_base, i64 %bo1
  %es1_p = getelementptr inbounds i8, ptr %e1, i64 8
  %es1 = load i64, ptr %es1_p, align 8
  %ec1_p = getelementptr inbounds i8, ptr %e1, i64 16
  %ec1 = load i64, ptr %ec1_p, align 8
  %ms1 = icmp eq i64 %es1, %sel
  %mc1 = icmp eq i64 %ec1, %ctag
  %hit1 = and i1 %ms1, %mc1
  br i1 %hit1, label %hit, label %probe2
probe2:
  %h2 = lshr i32 %h, 2
  %m2 = and i32 %h2, 32760
  %m64_2 = zext i32 %m2 to i64
  %bo2 = shl i64 %m64_2, 3
  %e2 = getelementptr inbounds i8, ptr %mc_base, i64 %bo2
  %es2_p = getelementptr inbounds i8, ptr %e2, i64 8
  %es2 = load i64, ptr %es2_p, align 8
  %ec2_p = getelementptr inbounds i8, ptr %e2, i64 16
  %ec2 = load i64, ptr %ec2_p, align 8
  %ms2 = icmp eq i64 %es2, %sel
  %mc2 = icmp eq i64 %ec2, %ctag
  %hit2 = and i1 %ms2, %mc2
  br i1 %hit2, label %hit, label %slow
hit:
  %ent = phi ptr [ %e0, %probe0 ], [ %e1, %probe1 ], [ %e2, %probe2 ]
  %p_pf = getelementptr inbounds i8, ptr %ent, i64 32
  %pf = load i64, ptr %p_pf, align 8
  %is_pure = icmp eq i64 %pf, 0
  br i1 %is_pure, label %do_pure, label %chk_q, !prof !0
do_pure:
  %p_jc = getelementptr inbounds i8, ptr %ent, i64 56
  %jc = load ptr, ptr %p_jc, align 8
  %has_jc = icmp ne ptr %jc, null
  %p_hc = getelementptr inbounds i8, ptr %ent, i64 52
  %hc = load i32, ptr %p_hc, align 4
  %is_p2jit = icmp eq i32 %hc, 0
  %p_nn = getelementptr inbounds i8, ptr %ent, i64 44
  %nn32 = load i32, ptr %p_nn, align 4
  %nn_ok = icmp ult i32 %nn32, 254
  %p_fl = getelementptr inbounds i8, ptr %ent, i64 48
  %fl32 = load i32, ptr %p_fl, align 4
  %fl_na0 = lshr i32 %fl32, 8
  %fl_na = and i32 %fl_na0, 255
  %na_ok = icmp eq i32 %fl_na, {p_na}
  %ok1 = and i1 %has_jc, %is_p2jit
  %ok2 = and i1 %nn_ok, %na_ok
  %ok_all = and i1 %ok1, %ok2
  br i1 %ok_all, label %push_fr, label %slow, !prof !0
push_fr:
{shift_arg}  %p_cm = getelementptr inbounds i8, ptr %ent, i64 24
  %nm = load i64, ptr %p_cm, align 8
  %p_nil = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}
  %nil = load i64, ptr %p_nil, align 8
  %fl64 = zext i32 %fl32 to i64
  %sp_base = getelementptr inbounds i64, ptr %sp, i64 1
  %sp1 = getelementptr inbounds i8, ptr %sp_base, i64 -48
  %f40 = getelementptr inbounds i8, ptr %sp1, i64 40
  store ptr %ip, ptr %f40, align 8
  %f32 = getelementptr inbounds i8, ptr %sp1, i64 32
  store ptr %fp, ptr %f32, align 8
  %f24 = getelementptr inbounds i8, ptr %sp1, i64 24
  store i64 %nm, ptr %f24, align 8
  %f16 = getelementptr inbounds i8, ptr %sp1, i64 16
  store i64 %nil, ptr %f16, align 8
  %f8 = getelementptr inbounds i8, ptr %sp1, i64 8
  store i64 %fl64, ptr %f8, align 8
  store i64 %rcvr, ptr %sp1, align 8
  %has_nils = icmp ne i32 %nn32, 0
  br i1 %has_nils, label %nil_pre, label %chk_lim, !prof !1
nil_pre:
  %nn64 = zext i32 %nn32 to i64
  br label %nil_loop
nil_loop:
  %ni = phi i64 [ 0, %nil_pre ], [ %ni_n, %nil_loop ]
  %sp_n = phi ptr [ %sp1, %nil_pre ], [ %sp_n1, %nil_loop ]
  %sp_n1 = getelementptr inbounds i64, ptr %sp_n, i64 -1
  store i64 %nil, ptr %sp_n1, align 8
  %ni_n = add nuw nsw i64 %ni, 1
  %ndone = icmp eq i64 %ni_n, %nn64
  br i1 %ndone, label %chk_lim, label %nil_loop, !llvm.loop !2
chk_lim:
  %sp2 = phi ptr [ %sp1, %push_fr ], [ %sp_n1, %nil_loop ]
  %p_limp = getelementptr inbounds i8, ptr %vm, i64 {OFF_STACK_LIM_P}
  %limp = load ptr, ptr %p_limp, align 8
  %lim = load volatile ptr, ptr %limp, align 8
  %ovf = icmp ult ptr %sp2, %lim
  br i1 %ovf, label %do_ovf, label %go_jit, !prof !1
do_ovf:
  %p_io = getelementptr inbounds i8, ptr %ent, i64 40
  %io32 = load i32, ptr %p_io, align 4
  %io64 = zext i32 %io32 to i64
  %nmp = inttoptr i64 %nm to ptr
  %new_ip = getelementptr inbounds i8, ptr %nmp, i64 %io64
  %ro = musttail call {cc} i64 @llvmir_thunk_overflow(ptr %vm, ptr %new_ip, ptr %sp2, ptr %f32, i64 0, i64 %nm)
  ret i64 %ro
go_jit:
  %rj = musttail call {cc} i64 %jc(ptr %vm, ptr poison, ptr %sp2, ptr %f32, i64 0, i64 %nm)
  ret i64 %rj
{q_block}
slow:
{tail_fb(call_na)}
}}""")

    # -------------------------------------------------------------------------
    # Direct Hardware-RSB perform:withArguments: (prim 84, nargs=2)
    # Probes g_jit_mega_cache (and llvmir_rt_jit_mega_fill on miss) BEFORE
    # modifying sp[0..1], so any arity/type/lookup mismatch leaves sp 100%
    # untouched for llvmir_jit_prim_fallback_2! Supports 0..4 arguments.
    # -------------------------------------------------------------------------
    out.append(f"""
define dso_local {cc} i64 @llvmir_jit_prim_perform_with_args(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %callee_m) nounwind "no-builtins" {{
  %args = load i64, ptr %sp, align 8
  %p_sel = getelementptr inbounds i64, ptr %sp, i64 1
  %sel = load i64, ptr %p_sel, align 8
  %atag = and i64 %args, 7
  %stag = and i64 %sel, 7
  %btag = or i64 %atag, %stag
  %both_ptr = icmp eq i64 %btag, 0
  br i1 %both_ptr, label %chk_arr, label %slow, !prof !0
chk_arr:
  %ap = inttoptr i64 %args to ptr
  %ah = load i32, ptr %ap, align 4
  %aci = and i32 %ah, 4194303
  %is_arr = icmp eq i32 %aci, 51
  br i1 %is_arr, label %chk_na, label %slow, !prof !0
chk_na:
  %p_ns = getelementptr inbounds i8, ptr %ap, i64 7
  %ns8 = load i8, ptr %p_ns, align 1
  %na_ok = icmp ule i8 %ns8, 4
  br i1 %na_ok, label %chk_sfwd, label %slow, !prof !0
chk_sfwd:
  %sp_p = inttoptr i64 %sel to ptr
  %sh = load i32, ptr %sp_p, align 4
  %sf = and i32 %sh, 4194295
  %sfwd = icmp eq i32 %sf, 0
  br i1 %sfwd, label %slow, label %get_ct, !prof !1
get_ct:
  %rt = and i64 %rcvr, 7
  %r_imm = icmp ne i64 %rt, 0
  br i1 %r_imm, label %have_ct, label %ld_ct
ld_ct:
  %rp = inttoptr i64 %rcvr to ptr
  %rh = load i32, ptr %rp, align 4
  %rci = and i32 %rh, 4194303
  %rci64 = zext i32 %rci to i64
  br label %have_ct
have_ct:
  %ctag = phi i64 [ %rt, %get_ct ], [ %rci64, %ld_ct ]
  %ct_nz = icmp ne i64 %ctag, 0
  %ct_nf = icmp ne i64 %ctag, 8
  %ct_ok = and i1 %ct_nz, %ct_nf
  br i1 %ct_ok, label %mega_probe, label %slow, !prof !0
mega_probe:
  %na64 = zext i8 %ns8 to i64
  %na32 = zext i8 %ns8 to i32
  %na_hi = shl i64 %na64, 32
  %want_ctna = or i64 %ctag, %na_hi
  %p_mg = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_MEGA}
  %mg = load ptr, ptr %p_mg, align 8
  %s_sh3 = lshr i64 %sel, 3
  %s_sh14 = lshr i64 %sel, 14
  %msh = xor i64 %s_sh3, %s_sh14
  %ct_sh5 = shl i64 %ctag, 5
  %ct_sr6 = lshr i64 %ctag, 6
  %ch0 = xor i64 %ctag, %ct_sh5
  %mch = xor i64 %ch0, %ct_sr6
  %mh = xor i64 %msh, %mch
  %set_ix = and i64 %mh, 2047
  %mbo = shl i64 %set_ix, 6
  %me0 = getelementptr inbounds i8, ptr %mg, i64 %mbo
  %e0_sel = load i64, ptr %me0, align 8
  %p_e0ct = getelementptr inbounds i8, ptr %me0, i64 8
  %e0_ctna = load i64, ptr %p_e0ct, align 8
  %ok0_sel = icmp eq i64 %e0_sel, %sel
  %ok0_ct = icmp eq i64 %e0_ctna, %want_ctna
  %mhit0 = and i1 %ok0_sel, %ok0_ct
  br i1 %mhit0, label %mega_hit0, label %mega_way1, !prof !0
mega_hit0:
  %p_e0cm = getelementptr inbounds i8, ptr %me0, i64 16
  %e0cm = load i64, ptr %p_e0cm, align 8
  %p_e0tgt = getelementptr inbounds i8, ptr %me0, i64 24
  %e0tgt = load ptr, ptr %p_e0tgt, align 8
  br label %dispatch
mega_way1:
  %me1 = getelementptr inbounds i8, ptr %me0, i64 32
  %e1_sel = load i64, ptr %me1, align 8
  %p_e1ct = getelementptr inbounds i8, ptr %me1, i64 8
  %e1_ctna = load i64, ptr %p_e1ct, align 8
  %ok1_sel = icmp eq i64 %e1_sel, %sel
  %ok1_ct = icmp eq i64 %e1_ctna, %want_ctna
  %mhit1 = and i1 %ok1_sel, %ok1_ct
  br i1 %mhit1, label %mega_hit1, label %mega_fill, !prof !0
mega_hit1:
  %p_e1cm = getelementptr inbounds i8, ptr %me1, i64 16
  %e1cm = load i64, ptr %p_e1cm, align 8
  %p_e1tgt = getelementptr inbounds i8, ptr %me1, i64 24
  %e1tgt = load ptr, ptr %p_e1tgt, align 8
  br label %dispatch
mega_fill:
  %ftgt = call ptr @llvmir_jit_mega_fill_aligned(ptr %vm, i64 %sel, i64 %ctag, i32 %na32)
  %has_f = icmp ne ptr %ftgt, null
  br i1 %has_f, label %fill_hit, label %slow, !prof !0
fill_hit:
  %p_fcm = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR1}
  %fcm = load i64, ptr %p_fcm, align 8
  br label %dispatch
dispatch:
  %tgt_cm = phi i64 [ %e0cm, %mega_hit0 ], [ %e1cm, %mega_hit1 ], [ %fcm, %fill_hit ]
  %tgt_fn = phi ptr [ %e0tgt, %mega_hit0 ], [ %e1tgt, %mega_hit1 ], [ %ftgt, %fill_hit ]
  switch i8 %ns8, label %slow [
    i8 0, label %d0
    i8 1, label %d1
    i8 2, label %d2
    i8 3, label %d3
    i8 4, label %d4
  ]
d0:
  %sp0 = getelementptr inbounds i64, ptr %sp, i64 3
  %r0 = musttail call {cc} i64 %tgt_fn(ptr %vm, ptr %ip, ptr %sp0, ptr %fp, i64 %rcvr, i64 %tgt_cm)
  ret i64 %r0
d1:
  %p_a0_1 = getelementptr inbounds i8, ptr %ap, i64 8
  %a0_1 = load i64, ptr %p_a0_1, align 8
  store i64 %a0_1, ptr %p_sel, align 8
  %r1 = musttail call {cc} i64 %tgt_fn(ptr %vm, ptr %ip, ptr %p_sel, ptr %fp, i64 %rcvr, i64 %tgt_cm)
  ret i64 %r1
d2:
  %p_a0_2 = getelementptr inbounds i8, ptr %ap, i64 8
  %a0_2 = load i64, ptr %p_a0_2, align 8
  %p_a1_2 = getelementptr inbounds i8, ptr %ap, i64 16
  %a1_2 = load i64, ptr %p_a1_2, align 8
  store i64 %a0_2, ptr %p_sel, align 8
  store i64 %a1_2, ptr %sp, align 8
  %r2 = musttail call {cc} i64 %tgt_fn(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %tgt_cm)
  ret i64 %r2
d3:
  %p_a0_3 = getelementptr inbounds i8, ptr %ap, i64 8
  %a0_3 = load i64, ptr %p_a0_3, align 8
  %p_a1_3 = getelementptr inbounds i8, ptr %ap, i64 16
  %a1_3 = load i64, ptr %p_a1_3, align 8
  %p_a2_3 = getelementptr inbounds i8, ptr %ap, i64 24
  %a2_3 = load i64, ptr %p_a2_3, align 8
  store i64 %a0_3, ptr %p_sel, align 8
  store i64 %a1_3, ptr %sp, align 8
  %sp3 = getelementptr inbounds i64, ptr %sp, i64 -1
  store i64 %a2_3, ptr %sp3, align 8
  %r3 = musttail call {cc} i64 %tgt_fn(ptr %vm, ptr %ip, ptr %sp3, ptr %fp, i64 %rcvr, i64 %tgt_cm)
  ret i64 %r3
d4:
  %p_a0_4 = getelementptr inbounds i8, ptr %ap, i64 8
  %a0_4 = load i64, ptr %p_a0_4, align 8
  %p_a1_4 = getelementptr inbounds i8, ptr %ap, i64 16
  %a1_4 = load i64, ptr %p_a1_4, align 8
  %p_a2_4 = getelementptr inbounds i8, ptr %ap, i64 24
  %a2_4 = load i64, ptr %p_a2_4, align 8
  %p_a3_4 = getelementptr inbounds i8, ptr %ap, i64 32
  %a3_4 = load i64, ptr %p_a3_4, align 8
  store i64 %a0_4, ptr %p_sel, align 8
  store i64 %a1_4, ptr %sp, align 8
  %sp4a = getelementptr inbounds i64, ptr %sp, i64 -1
  store i64 %a2_4, ptr %sp4a, align 8
  %sp4b = getelementptr inbounds i64, ptr %sp, i64 -2
  store i64 %a3_4, ptr %sp4b, align 8
  %r4 = musttail call {cc} i64 %tgt_fn(ptr %vm, ptr %ip, ptr %sp4b, ptr %fp, i64 %rcvr, i64 %tgt_cm)
  ret i64 %r4
slow:
{tail_fb(2)}
}}""")

    # -------------------------------------------------------------------------
    # Megamorphic Hardware-RSB methodCache Dispatch Stubs (0, 1, 2 args)
    # Called via hardware callq/blr from send_pic_{0,1,2}_cold (when 4-way PIC is full)
    # AND from send_at_cold / send_at_put_cold / send_size_cold!
    # Entry ABI: %tos = rcvr, %method = selector, vm->jitScratch0 = rtag, vm->jitScratch1 = pic (or NULL).
    # Zero C calls, zero %rsp/x30 reset, 100% hardware RSB call->ret on hit!
    # -------------------------------------------------------------------------
    for na in range(3):
        if na == 0:
            push_r_miss = (
                "  %sp_m = getelementptr inbounds i64, ptr %sp, i64 -1\n"
                "  store i64 %rcvr, ptr %sp_m, align 8\n"
            )
            sp_miss_arg = "%sp_m"
        else:
            push_r_miss = ""
            sp_miss_arg = "%sp"
        na_hi = na << 32
        out.append(f"""
define dso_local {cc} i64 @llvmir_jit_mega_send_{na}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %sel) nounwind "no-builtins" {{
  %p_ct = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR0}
  %ctag = load i64, ptr %p_ct, align 8
  %ct_nz = icmp ne i64 %ctag, 0
  %ct_nf = icmp ne i64 %ctag, 8
  %ct_ok = and i1 %ct_nz, %ct_nf
  br i1 %ct_ok, label %mega_probe, label %miss, !prof !0
mega_probe:
  %p_mg = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_MEGA}
  %mg = load ptr, ptr %p_mg, align 8
  %s_sh3 = lshr i64 %sel, 3
  %s_sh14 = lshr i64 %sel, 14
  %msh = xor i64 %s_sh3, %s_sh14
  %ct_sh5 = shl i64 %ctag, 5
  %ct_sr6 = lshr i64 %ctag, 6
  %ch0 = xor i64 %ctag, %ct_sh5
  %mch = xor i64 %ch0, %ct_sr6
  %mh = xor i64 %msh, %mch
  %set_ix = and i64 %mh, 2047
  %mbo = shl i64 %set_ix, 6
  %me0 = getelementptr inbounds i8, ptr %mg, i64 %mbo
  %want_ctna = or i64 %ctag, {na_hi}
  %e0_sel = load i64, ptr %me0, align 8
  %p_e0ct = getelementptr inbounds i8, ptr %me0, i64 8
  %e0_ctna = load i64, ptr %p_e0ct, align 8
  %ok0_sel = icmp eq i64 %e0_sel, %sel
  %ok0_ct = icmp eq i64 %e0_ctna, %want_ctna
  %mhit0 = and i1 %ok0_sel, %ok0_ct
  br i1 %mhit0, label %mega_hit0, label %mega_way1, !prof !0
mega_hit0:
  %p_e0cm = getelementptr inbounds i8, ptr %me0, i64 16
  %e0cm = load i64, ptr %p_e0cm, align 8
  %p_e0tgt = getelementptr inbounds i8, ptr %me0, i64 24
  %e0tgt = load ptr, ptr %p_e0tgt, align 8
  %r_hit0 = musttail call {cc} i64 %e0tgt(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %e0cm)
  ret i64 %r_hit0
mega_way1:
  %me1 = getelementptr inbounds i8, ptr %me0, i64 32
  %e1_sel = load i64, ptr %me1, align 8
  %p_e1ct = getelementptr inbounds i8, ptr %me1, i64 8
  %e1_ctna = load i64, ptr %p_e1ct, align 8
  %ok1_sel = icmp eq i64 %e1_sel, %sel
  %ok1_ct = icmp eq i64 %e1_ctna, %want_ctna
  %mhit1 = and i1 %ok1_sel, %ok1_ct
  br i1 %mhit1, label %mega_hit1, label %mega_fill, !prof !0
mega_hit1:
  %p_e1cm = getelementptr inbounds i8, ptr %me1, i64 16
  %e1cm = load i64, ptr %p_e1cm, align 8
  %p_e1tgt = getelementptr inbounds i8, ptr %me1, i64 24
  %e1tgt = load ptr, ptr %p_e1tgt, align 8
  %r_hit1 = musttail call {cc} i64 %e1tgt(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %e1cm)
  ret i64 %r_hit1
mega_fill:
  %ftgt = call ptr @llvmir_jit_mega_fill_aligned(ptr %vm, i64 %sel, i64 %ctag, i32 {na})
  %has_f = icmp ne ptr %ftgt, null
  br i1 %has_f, label %fill_hit, label %miss, !prof !0
fill_hit:
  %p_fcm = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_SCR1}
  %fcm = load i64, ptr %p_fcm, align 8
  %r_fh = musttail call {cc} i64 %ftgt(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %fcm)
  ret i64 %r_fh
miss:
  %rm = musttail call {cc} i64 @llvmir_jit_mega_miss_{na}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %sel)
  ret i64 %rm
}}

define dso_local {cc} i64 @llvmir_jit_mega_miss_{na}_impl(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i64 %sel) cold noinline nounwind {{
{push_r_miss}  %p_acp = getelementptr inbounds i8, ptr %vm, i64 {OFF_ARGC_P}
  %acp = load ptr, ptr %p_acp, align 8
  store i64 {na}, ptr %acp, align 8
  %p_cm = getelementptr inbounds i8, ptr %fp, i64 -8
  %caller_m = load i64, ptr %p_cm, align 8
  %rm = musttail call {cc} i64 @llvmir_jit_thunk_pic_miss_impl(ptr %vm, ptr %ip, ptr {sp_miss_arg}, ptr %fp, i64 %sel, i64 %caller_m)
  ret i64 %rm
}}""")
    return "\n".join(out) + "\n"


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
        'e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32',
        'aarch64-unknown-linux-gnu',
    ),
    ("aarch64", "darwin"): (
        'e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-n32:64-S128-Fn32',
        'arm64-apple-macos11.0',
    ),
}


def emit_aot_exec_helper(jit: bool) -> str:
    if jit:
        ret_disp = """  %r = musttail call ghccc i64 @llvmir_jit_resume_s1(ptr %vm, ptr %nip, ptr %nsp, ptr %cfp, i64 %ares, i64 %cm)
  ret i64 %r"""
        bail_disp = f"""%p_je = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_OUTENT}
  %je = load ptr, ptr %p_je, align 8
  %has_je = icmp ne ptr %je, null
  br i1 %has_je, label %bail_jit, label %bail_p1, !prof !1
bail_jit:
  store ptr null, ptr %p_je, align 8
  %p_jtos = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_TOS}
  %jtos = load i64, ptr %p_jtos, align 8
  %jr = musttail call ghccc i64 %je(ptr %vm, ptr %oip, ptr %osp, ptr %ofp, i64 %jtos, i64 %om)
  ret i64 %jr
bail_p1:
  %obc = load i8, ptr %oip, align 1
  %oidx = zext i8 %obc to i64
  %oslot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %oidx
  %ofn = load ptr, ptr %oslot, align 8
  %or = musttail call ghccc i64 %ofn(ptr %vm, ptr %oip, ptr %osp, ptr %ofp, i64 0, i64 %om)
  ret i64 %or"""
    else:
        ret_disp = """  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s1, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %cfp, i64 %ares, i64 %cm)
  ret i64 %r"""
        bail_disp = """%obc = load i8, ptr %oip, align 1
  %oidx = zext i8 %obc to i64
  %oslot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %oidx
  %ofn = load ptr, ptr %oslot, align 8
  %or = musttail call ghccc i64 %ofn(ptr %vm, ptr %oip, ptr %osp, ptr %ofp, i64 0, i64 %om)
  ret i64 %or"""
    entry_clear = (
        f"  %p_cje = getelementptr inbounds i8, ptr %vm, i64 {OFF_JIT_OUTENT}\n"
        "  store ptr null, ptr %p_cje, align 8\n"
        if jit
        else ""
    )
    return f"""
; Pass 3 Offline Whole-Method AOT Entry-0 Runner (invokes ccc @aot_fn, pops frame on fast return,
; or reloads State 0 from LLVMIRHotState on tag-7 bailout).
define dso_local ghccc i64 @llvmir_aot_exec_e0(ptr %vm, ptr %aot_fn, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
entry:
{entry_clear}  %dpc = trunc i64 %tos to i32
  %ares = call i64 %aot_fn(ptr %vm, ptr %sp, ptr %fp, i64 %method, i32 %dpc)
  %is_bail = icmp eq i64 %ares, 7
  br i1 %is_bail, label %bail, label %ret_ok, !prof !1
ret_ok:
  %p_fl = getelementptr inbounds i8, ptr %fp, i64 -24
  %fl = load i32, ptr %p_fl, align 4
  %na0 = lshr i32 %fl, 8
  %na = and i32 %na0, 255
  %na64 = zext i32 %na to i64
  %na8 = shl nuw nsw i64 %na64, 3
  %spoff = add nuw nsw i64 %na8, 24
  %nsp = getelementptr inbounds i8, ptr %fp, i64 %spoff
  %cfp = load ptr, ptr %fp, align 8
  %p_cip = getelementptr inbounds i8, ptr %fp, i64 8
  %cip = load ptr, ptr %p_cip, align 8
  %nip = getelementptr inbounds i8, ptr %cip, i64 1
  %p_cm = getelementptr inbounds i8, ptr %cfp, i64 -8
  %cm = load i64, ptr %p_cm, align 8
{ret_disp}
bail:
  %p_oip = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_IP}
  %oip = load ptr, ptr %p_oip, align 8
  %p_osp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_SP}
  %osp = load ptr, ptr %p_osp, align 8
  %p_ofp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_FP}
  %ofp = load ptr, ptr %p_ofp, align 8
  %p_om = getelementptr inbounds i8, ptr %vm, i64 {OFF_OUT_METHOD}
  %om = load i64, ptr %p_om, align 8
  {bail_disp}
}}
"""


def transform_shared_runtime_for_aot(ir: str, jit: bool) -> str:
    """Wire 1st-call AOT interception inside @llvmir_thunk_send_miss AND OSR inside @llvmir_thunk_events."""
    off_aot = 416 if jit else 296
    off_pc = 432 if jit else 312
    old_tail = """  %p_m = getelementptr inbounds i8, ptr %vm, i64 216
  %nm = load i64, ptr %p_m, align 8
  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %r"""
    new_tail = f"""  %p_m = getelementptr inbounds i8, ptr %vm, i64 216
  %nm = load i64, ptr %p_m, align 8
  %p_ae = getelementptr inbounds i8, ptr %vm, i64 {off_aot}
  %ae = load ptr, ptr %p_ae, align 8
  %has_ae = icmp ne ptr %ae, null
  br i1 %has_ae, label %sm_go_aot, label %sm_go_p1, !prof !1
sm_go_aot:
  store ptr null, ptr %p_ae, align 8
  %ra = musttail call ghccc i64 @llvmir_aot_exec_e0(ptr %vm, ptr %ae, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %ra
sm_go_p1:
  %bc = load i8, ptr %nip, align 1
  %idx = zext i8 %bc to i64
  %slot = getelementptr inbounds [256 x ptr], ptr @vm_dispatch_s0, i64 0, i64 %idx
  %fn = load ptr, ptr %slot, align 8
  %r = musttail call ghccc i64 %fn(ptr %vm, ptr %nip, ptr %nsp, ptr %nfp, i64 0, i64 %nm)
  ret i64 %r"""
    marker = "define internal ghccc i64 @llvmir_thunk_send_miss("
    idx = ir.index(marker)
    end = ir.index("\n}\n", idx)
    chunk = ir[idx:end]
    assert old_tail in chunk, "send_miss tail not found for AOT hook"
    ir = ir[:idx] + chunk.replace(old_tail, new_tail, 1) + ir[end:]

    # Wire OSR re-entry inside @llvmir_thunk_events
    ev_marker = "define dso_local ghccc i64 @llvmir_thunk_events(" if jit else "define internal ghccc i64 @llvmir_thunk_events("
    eidx = ir.index(ev_marker)
    eend = ir.index("\n}\n", eidx)
    echunk = ir[eidx:eend]
    ev_old = "  %p_m = getelementptr inbounds i8, ptr %vm, i64 216\n  %nm = load i64, ptr %p_m, align 8\n"
    ev_new = f"""  %p_m = getelementptr inbounds i8, ptr %vm, i64 216
  %nm = load i64, ptr %p_m, align 8
  %p_eae = getelementptr inbounds i8, ptr %vm, i64 {off_aot}
  %eae = load ptr, ptr %p_eae, align 8
  %has_eae = icmp ne ptr %eae, null
  br i1 %has_eae, label %ev_go_aot, label %ev_go_next, !prof !1
ev_go_aot:
  store ptr null, ptr %p_eae, align 8
  %p_epc = getelementptr inbounds i8, ptr %vm, i64 {off_pc}
  %epc = load i32, ptr %p_epc, align 4
  %epc1 = add nuw nsw i32 %epc, 1
  %edpc32 = shl i32 %epc1, 8
  %edpc64 = zext i32 %edpc32 to i64
  %era = musttail call ghccc i64 @llvmir_aot_exec_e0(ptr %vm, ptr %eae, ptr %nsp, ptr %nfp, i64 %edpc64, i64 %nm)
  ret i64 %era
ev_go_next:
"""
    assert ev_old in echunk, "events tail not found for AOT OSR hook"
    ir = ir[:eidx] + echunk.replace(ev_old, ev_new, 1) + ir[eend:]
    return ir


def generate_pass1_ir(
    canonical_path: str,
    jit: bool = False,
    arch: str = "x86_64",
    target_os: str = "linux",
    aot: bool = False,
) -> str:
    funcs, prof_map, llvm_decls = parse_canonical_ll(canonical_path)
    cc = "preserve_nonecc" if arch == "aarch64" else "ghccc"
    datalayout, triple = PASS1_TARGETS[(arch, target_os)]

    # Prefer target datalayout/triple from canonical.ll when it matches (arch, target_os)
    # so LLVM 19..23 upgrades (e.g. Homebrew LLVM on macOS) never trigger datalayout drift.
    can_dl = None
    can_tr = None
    with open(canonical_path, "r", encoding="utf-8") as cf:
        for ln in cf:
            m_dl = re.match(r'^target\s+datalayout\s*=\s*"([^"]+)"', ln)
            if m_dl:
                can_dl = m_dl.group(1)
            else:
                m_tr = re.match(r'^target\s+triple\s*=\s*"([^"]+)"', ln)
                if m_tr:
                    can_tr = m_tr.group(1)
                elif ln.startswith("define "):
                    break
    if can_dl and can_tr:
        tr_low = can_tr.lower()
        arch_ok = (arch == "x86_64" and "x86_64" in tr_low) or (
            arch == "aarch64" and ("aarch64" in tr_low or "arm64" in tr_low)
        )
        os_ok = (target_os == "linux" and "linux" in tr_low) or (
            target_os == "darwin" and ("apple" in tr_low or "darwin" in tr_low or "macos" in tr_low)
        )
        if arch_ok and os_ok:
            datalayout, triple = can_dl, can_tr

    parts: List[str] = [
        f"; Generated by src/llvmir/tools/lower_pass1.py (Pass 1: native {arch}/{target_os} {cc} + musttail + TOS=0/1)",
        'source_filename = "llvmir_pass1.ll"',
        f'target datalayout = "{datalayout}"',
        f'target triple = "{triple}"',
        "",
    ]
    parts.extend(llvm_decls)
    shared_ir = transform_shared_runtime_for_jit(SHARED_RUNTIME_IR) if jit else SHARED_RUNTIME_IR
    if aot:
        shared_ir = transform_shared_runtime_for_aot(shared_ir, jit=jit) + emit_aot_exec_helper(jit=jit)
    parts.append(shared_ir)
    parts.append(emit_send_helper("llvmir_send_0", 0, jit=jit, aot=aot))
    parts.append(emit_send_helper("llvmir_send_1", 1, jit=jit, aot=aot))
    parts.append(emit_send_helper("llvmir_send_2", 2, jit=jit, aot=aot))
    parts.append(emit_send_helper("llvmir_send_dyn", None, jit=jit, aot=aot))
    parts.append(emit_send_helper("llvmir_send_super", None, is_super=True, jit=jit, aot=aot))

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
            "llvmir_jit_resume_p1_s1",
            "llvmir_jit_callee_tierup_stub",
            "llvmir_send_0",
            "llvmir_send_1",
            "llvmir_send_2",
            "llvmir_send_dyn",
            "llvmir_send_super",
            "llvmir_jit_pic_block_slow_0",
            "llvmir_jit_pic_block_slow_1",
            "llvmir_jit_pic_block_slow_2",
            "llvmir_jit_mega_miss_0",
            "llvmir_jit_mega_miss_1",
            "llvmir_jit_mega_miss_2",
        ]
        if aot:
            wrapped_fns.append("llvmir_aot_exec_e0")
        for fn in wrapped_fns:
            full_ir = re.sub(rf"@{fn}\b", f"@{fn}_impl", full_ir)

        # Append direct hardware-RSB PIC primitive & FullBlockClosure stubs AFTER
        # wrapped_fns renaming so their slow paths jump to the sp/x30-resetting wrappers!
        full_ir = full_ir + emit_jit_rsb_stubs(arch, cc)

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

            # RSB-preserving C-call wrappers for prim_fallback_{0..4} and thunk_pic_miss (AArch64):
            # Preserve caller's hardware LR/sp stack when leaf prim succeeds (mode 4/5)!
            for na in range(5):
                sfn = f"{sym_prefix}llvmir_jit_prim_fallback_{na}"
                asm_lines.append(".p2align 4")
                asm_lines.append(f".globl {sfn}")
                if not is_darwin:
                    asm_lines.append(f".type {sfn},@function")
                push0 = ["  str x24, [x22, #-8]!"] if na == 0 else []
                asm_lines.extend([
                    f"{sfn}:",
                    "  stp x29, x30, [sp, #-16]!",
                    *push0,
                    "  mov x0, x20",
                    "  mov x1, x21",
                    "  mov x2, x22",
                    "  mov x3, x23",
                    "  mov x4, x25",
                    f"  mov w5, #{na}",
                    f"  bl {sym_prefix}llvmir_rt_jit_prim_fallback",
                    "  cmp w0, #4",
                    f"  b.ne {'L' if is_darwin else '.L'}fb_slow_{na}",
                    f"  ldr x22, [x20, #{OFF_OUT_SP}]",
                    f"  ldr x24, [x20, #{OFF_OUT_TOS}]",
                    "  ldur x25, [x23, #-8]",
                    "  ldp x29, x30, [sp], #16",
                    "  ret",
                    f"{'L' if is_darwin else '.L'}fb_slow_{na}:",
                    f"  ldp x16, x30, [x20, #{OFF_JIT_BASERSP}]",
                    "  mov sp, x16",
                    "  mov x24, x0",
                    f"  b {sym_prefix}llvmir_jit_prim_fallback_slow_dispatch",
                ])
                if not is_darwin:
                    asm_lines.append(f".size {sfn}, .-{sfn}")

            sfn_pm = f"{sym_prefix}llvmir_jit_thunk_pic_miss"
            asm_lines.append(".p2align 4")
            asm_lines.append(f".globl {sfn_pm}")
            if not is_darwin:
                asm_lines.append(f".type {sfn_pm},@function")
            asm_lines.extend([
                f"{sfn_pm}:",
                "  stp x29, x30, [sp, #-16]!",
                "  mov x0, x20",
                "  mov x1, x21",
                "  mov x2, x22",
                "  mov x3, x23",
                "  mov x4, x25",
                "  mov x5, x24",
                f"  bl {sym_prefix}llvmir_rt_jit_pic_miss",
                "  cmp w0, #5",
                f"  b.ne {'L' if is_darwin else '.L'}pm_slow",
                f"  ldr x21, [x20, #{OFF_OUT_IP}]",
                f"  ldr x22, [x20, #{OFF_OUT_SP}]",
                f"  ldr x23, [x20, #{OFF_OUT_FP}]",
                f"  ldr x25, [x20, #{OFF_OUT_METHOD}]",
                f"  ldr x24, [x20, #{OFF_OUT_TOS}]",
                f"  ldr x16, [x20, #{OFF_JIT_OUTENT}]",
                f"  str xzr, [x20, #{OFF_JIT_OUTENT}]",
                "  ldp x29, x30, [sp], #16",
                "  br x16",
                f"{'L' if is_darwin else '.L'}pm_slow:",
                f"  ldp x16, x30, [x20, #{OFF_JIT_BASERSP}]",
                "  mov sp, x16",
                "  mov x24, x0",
                f"  b {sym_prefix}llvmir_jit_prim_fallback_slow_dispatch",
            ])
            if not is_darwin:
                asm_lines.append(f".size {sfn_pm}, .-{sfn_pm}")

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

            # RSB-preserving C-call wrappers for prim_fallback_{0..4} and thunk_pic_miss (x86-64):
            # Dynamically 16-byte align %rsp using C callee-saved %r15, preserving ALL enclosing
            # hardware callq return addresses on leaf success (mode 4 = retq, mode 5 = jmp *jitOutEntry)!
            plt_sfx = "" if is_darwin else "@PLT"
            for na in range(5):
                sfn = f"{sym_prefix}llvmir_jit_prim_fallback_{na}"
                asm_lines.append(".p2align 4")
                asm_lines.append(f".globl {sfn}")
                if not is_darwin:
                    asm_lines.append(f".type {sfn},@function")
                sp_setup = (
                    ["  movq %r14, -8(%r12)", "  leaq -8(%r12), %rdx"]
                    if na == 0 else
                    ["  movq %r12, %rdx"]
                )
                asm_lines.extend([
                    f"{sfn}:",
                    "  pushq %r15",
                    "  movq %rsp, %r15",
                    "  andq $-16, %rsp",
                    *sp_setup,
                    "  movq %r13, %rdi",
                    "  movq %rsi, %r8",
                    "  movq %rbp, %rsi",
                    "  movq %rbx, %rcx",
                    f"  movl ${na}, %r9d",
                    f"  call {sym_prefix}llvmir_rt_jit_prim_fallback{plt_sfx}",
                    "  cmpl $4, %eax",
                    f"  jne {'L' if is_darwin else '.L'}fb_slow_{na}",
                    f"  movq {OFF_OUT_SP}(%r13), %r12",
                    f"  movq {OFF_OUT_TOS}(%r13), %r14",
                    "  movq -8(%rbx), %rsi",
                    "  movq %r15, %rsp",
                    "  popq %r15",
                    "  retq",
                    f"{'L' if is_darwin else '.L'}fb_slow_{na}:",
                    f"  movq {OFF_JIT_BASERSP}(%r13), %rsp",
                    "  movl %eax, %r14d",
                    f"  jmp {sym_prefix}llvmir_jit_prim_fallback_slow_dispatch",
                ])
                if not is_darwin:
                    asm_lines.append(f".size {sfn}, .-{sfn}")

            sfn_pm = f"{sym_prefix}llvmir_jit_thunk_pic_miss"
            asm_lines.append(".p2align 4")
            asm_lines.append(f".globl {sfn_pm}")
            if not is_darwin:
                asm_lines.append(f".type {sfn_pm},@function")
            asm_lines.extend([
                f"{sfn_pm}:",
                "  pushq %r15",
                "  movq %rsp, %r15",
                "  andq $-16, %rsp",
                "  movq %r13, %rdi",
                "  movq %rsi, %r8",
                "  movq %rbp, %rsi",
                "  movq %r12, %rdx",
                "  movq %rbx, %rcx",
                "  movq %r14, %r9",
                f"  call {sym_prefix}llvmir_rt_jit_pic_miss{plt_sfx}",
                "  cmpl $5, %eax",
                f"  jne {'L' if is_darwin else '.L'}pm_slow",
                f"  movq {OFF_OUT_IP}(%r13), %rbp",
                f"  movq {OFF_OUT_SP}(%r13), %r12",
                f"  movq {OFF_OUT_FP}(%r13), %rbx",
                f"  movq {OFF_OUT_METHOD}(%r13), %rsi",
                f"  movq {OFF_OUT_TOS}(%r13), %r14",
                f"  movq {OFF_JIT_OUTENT}(%r13), %rax",
                f"  movq $0, {OFF_JIT_OUTENT}(%r13)",
                "  movq %r15, %rsp",
                "  popq %r15",
                "  jmpq *%rax",
                f"{'L' if is_darwin else '.L'}pm_slow:",
                f"  movq {OFF_JIT_BASERSP}(%r13), %rsp",
                "  movl %eax, %r14d",
                f"  jmp {sym_prefix}llvmir_jit_prim_fallback_slow_dispatch",
            ])
            if not is_darwin:
                asm_lines.append(f".size {sfn_pm}, .-{sfn_pm}")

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
    ap.add_argument("--aot", action="store_true", help="Enable Pass 3 Offline Whole-Method AOT bridge hooks")
    ap.add_argument("-o", "--output", required=True, help="Output Pass 1 LLVM IR (.ll)")
    args = ap.parse_args()

    ir_text = generate_pass1_ir(args.canonical_ll, jit=args.jit, arch=args.arch, target_os=args.os, aot=args.aot)
    try:
        prev = open(args.output, "r", encoding="utf-8").read()
    except OSError:
        prev = None
    if prev != ir_text:
        open(args.output, "w", encoding="utf-8").write(ir_text)


if __name__ == "__main__":
    main()
