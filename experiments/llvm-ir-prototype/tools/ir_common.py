"""ir_common.py - Shared LLVM IR parser, struct layouts, and opcode table
for the Unified LLVM IR Instruction Representation prototype.

All three lowering passes import this module:
  - Pass 1: tools/lower_interpreter.py   (native ghccc+musttail, switch, wasm32 musttail)
  - Pass 2: tools/lower_copy_and_patch.py (x86-64 & AArch64 Copy-and-Patch stencils)
  - Pass 3: tools/lower_aot.py           (offline whole-method AOT for native & wasm32)
"""

import re
from dataclasses import dataclass
from typing import Dict, List, Optional, Tuple

# Exact Pharo SistaV1 opcode mapping -> (canonical_fn_name, imm_mode, imm_val, byte_len)
# imm_mode:
#   'none'  : no embedded slot or stream operand
#   'slot'  : embedded slot index (imm_val)
#   'u8'    : 1-byte immediate at ip[1]
#   'extb'  : 4-byte extB(225, hi8, 237, lo8) signed 16-bit jump
#   'fused' : 3-byte fused compare+jumpIfFalse (imm at ip[2]) or 2-byte pushOne+add
OPCODE_TABLE: Dict[int, Tuple[str, str, int, int]] = {
    # Push receiver ivars 0..3
    0:   ("bc_push_ivar",      "slot", 0, 1),
    1:   ("bc_push_ivar",      "slot", 1, 1),
    2:   ("bc_push_ivar",      "slot", 2, 1),
    3:   ("bc_push_ivar",      "slot", 3, 1),
    # Push literal constants 0..3
    32:  ("bc_push_lit",       "slot", 0, 1),
    33:  ("bc_push_lit",       "slot", 1, 1),
    34:  ("bc_push_lit",       "slot", 2, 1),
    35:  ("bc_push_lit",       "slot", 3, 1),
    # Push temps 0..7
    64:  ("bc_push_temp",      "slot", 0, 1),
    65:  ("bc_push_temp",      "slot", 1, 1),
    66:  ("bc_push_temp",      "slot", 2, 1),
    67:  ("bc_push_temp",      "slot", 3, 1),
    68:  ("bc_push_temp",      "slot", 4, 1),
    69:  ("bc_push_temp",      "slot", 5, 1),
    70:  ("bc_push_temp",      "slot", 6, 1),
    71:  ("bc_push_temp",      "slot", 7, 1),
    # Special pushes
    76:  ("bc_push_rcvr",      "none", 0, 1),
    77:  ("bc_push_true",      "none", 0, 1),
    78:  ("bc_push_false",     "none", 0, 1),
    79:  ("bc_push_nil",       "none", 0, 1),
    80:  ("bc_push_zero",      "none", 0, 1),
    81:  ("bc_push_one",       "none", 0, 1),
    83:  ("bc_dup",            "none", 0, 1),
    # Returns
    88:  ("bc_return_rcvr",    "none", 0, 1),
    89:  ("bc_return_true",    "none", 0, 1),
    90:  ("bc_return_false",   "none", 0, 1),
    91:  ("bc_return_nil",     "none", 0, 1),
    92:  ("bc_return_top",     "none", 0, 1),
    # Special arithmetic & comparison
    96:  ("bc_send_add",       "none", 0, 1),
    97:  ("bc_send_sub",       "none", 0, 1),
    98:  ("bc_send_lt",        "none", 0, 1),
    99:  ("bc_send_gt",        "none", 0, 1),
    100: ("bc_send_le",        "none", 0, 1),
    101: ("bc_send_ge",        "none", 0, 1),
    102: ("bc_send_eq",        "none", 0, 1),
    103: ("bc_send_ne",        "none", 0, 1),
    104: ("bc_send_mul",       "none", 0, 1),
    # Special Array selectors
    112: ("bc_send_at",        "none", 0, 1),
    113: ("bc_send_at_put",    "none", 0, 1),
    114: ("bc_send_size",      "none", 0, 1),
    # Monomorphic IC sends (0, 1, 2 args)
    128: ("bc_send_0arg",      "slot", 0, 1),
    129: ("bc_send_0arg",      "slot", 1, 1),
    144: ("bc_send_1arg",      "slot", 0, 1),
    145: ("bc_send_1arg",      "slot", 1, 1),
    160: ("bc_send_2arg",      "slot", 0, 1),
    # Pop-into ivars 0..3
    200: ("bc_pop_ivar",       "slot", 0, 1),
    201: ("bc_pop_ivar",       "slot", 1, 1),
    202: ("bc_pop_ivar",       "slot", 2, 1),
    203: ("bc_pop_ivar",       "slot", 3, 1),
    # Pop-into temps 0..7
    208: ("bc_pop_temp",       "slot", 0, 1),
    209: ("bc_pop_temp",       "slot", 1, 1),
    210: ("bc_pop_temp",       "slot", 2, 1),
    211: ("bc_pop_temp",       "slot", 3, 1),
    212: ("bc_pop_temp",       "slot", 4, 1),
    213: ("bc_pop_temp",       "slot", 5, 1),
    214: ("bc_pop_temp",       "slot", 6, 1),
    215: ("bc_pop_temp",       "slot", 7, 1),
    216: ("bc_pop",            "none", 0, 1),
    # Extended / 2-byte instructions
    225: ("bc_jump_back_extb", "extb", 0, 4),
    228: ("bc_push_lit_u8",    "u8",   0, 2),
    229: ("bc_push_temp_u8",   "u8",   0, 2),
    232: ("bc_push_int_u8",    "u8",   0, 2),
    237: ("bc_jump_fwd_u8",    "u8",   0, 2),
    238: ("bc_jump_true_u8",   "u8",   0, 2),
    239: ("bc_jump_false_u8",  "u8",   0, 2),
    242: ("bc_pop_temp_u8",    "u8",   0, 2),
    245: ("bc_store_temp_u8",  "u8",   0, 2),
    # Fused superinstructions (Copy-and-Patch / AOT)
    256: ("bc_fused_lt_jfalse","fused", 0, 3),
    257: ("bc_fused_le_jfalse","fused", 0, 3),
    258: ("bc_fused_add_one",  "none",  0, 2),
}

# Struct definitions matching include/vm_types.h (zero padding on both 32-bit and 64-bit!)
LLVM_STRUCT_TYPES = """
%struct.VMObject = type { i32, i32, [0 x i64] }
%struct.ICSlot = type { i32, i32, ptr, ptr }
%struct.VMFrame = type { ptr, ptr, ptr, ptr, ptr, ptr, i64, i64, [16 x i64] }
%struct.CompiledMethod = type {
  ptr, ptr, ptr, ptr, ptr, ptr,
  i32, i32, i32, i32, i32, i32, i32, i32,
  [32 x i64], [16 x %struct.ICSlot],
  i64, [32 x i32]
}
%struct.VMState = type {
  ptr, ptr, ptr, ptr, ptr, ptr,
  i64, i64, i64, i64, i64,
  i32, i32, i32, i32,
  [64 x ptr], [256 x ptr], [32 x ptr], [32 x i32]
}
"""

LLVM_RUNTIME_DECLS = """
declare i64 @vm_slow_add(ptr, i64, i64) cold noinline
declare i64 @vm_slow_sub(ptr, i64, i64) cold noinline
declare i64 @vm_slow_mul(ptr, i64, i64) cold noinline
declare i64 @vm_slow_at(ptr, i64, i64) cold noinline
declare i64 @vm_slow_at_put(ptr, i64, i64, i64) cold noinline
declare void @vm_safepoint_poll(ptr, ptr, ptr) cold noinline
declare ptr @vm_ic_miss(ptr, ptr, i32, i32) cold noinline
"""

TARGET_HEADERS = {
    "x86_64": (
        'target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"\n'
        'target triple = "x86_64-unknown-linux-gnu"\n'
    ),
    "aarch64": (
        'target datalayout = "e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128"\n'
        'target triple = "aarch64-unknown-linux-gnu"\n'
    ),
    "wasm32": (
        'target triple = "wasm32-unknown-emscripten"\n'
    ),
}

PROF_METADATA = """
!0 = !{!"branch_weights", i32 2000, i32 1}
!1 = !{!"branch_weights", i32 1, i32 2000}
"""


@dataclass
class CanonicalFunction:
    name: str
    lines: List[str]


def parse_canonical_ll(path: str) -> Tuple[Dict[str, CanonicalFunction], Dict[str, str]]:
    """Parse canonical.ll into a dict of function_name -> CanonicalFunction
    and branch-weight metadata lines."""
    with open(path, "r", encoding="utf-8") as f:
        text = f.read()

    funcs: Dict[str, CanonicalFunction] = {}
    meta: Dict[str, str] = {}

    cur_name: Optional[str] = None
    cur_lines: List[str] = []

    def_re = re.compile(r"^define\b.*@(bc_[a-zA-Z0-9_]+)\(\)\s*.*\{\s*$")
    meta_re = re.compile(r"^(!\d+)\s*=\s*(.*)$")

    for raw in text.splitlines():
        line = raw.rstrip()
        if cur_name is None:
            m = def_re.match(line)
            if m:
                cur_name = m.group(1)
                cur_lines = []
                continue
            mm = meta_re.match(line)
            if mm and "branch_weights" in mm.group(2):
                meta[mm.group(1)] = mm.group(2)
        else:
            if line == "}":
                funcs[cur_name] = CanonicalFunction(cur_name, cur_lines)
                cur_name = None
                cur_lines = []
            else:
                cur_lines.append(line)

    return funcs, meta


def remap_prof_metadata(line: str, meta: Dict[str, str]) -> str:
    """Rewrite !prof !N from canonical.ll to our normalized !0 (likely) / !1 (unlikely)
    and strip attribute group refs (#2) on calls."""
    def repl(m):
        mid = m.group(1)
        val = meta.get(mid, "")
        nums = re.findall(r"i32 (-?\d+)", val)
        if len(nums) == 2:
            a, b = int(nums[0]) & 0xFFFFFFFF, int(nums[1]) & 0xFFFFFFFF
            return "!prof !0" if a >= b else "!prof !1"
        return ""

    line = re.sub(r"!prof (!\d+)", repl, line)
    line = re.sub(r",?\s*!tbaa !\d+", "", line)
    line = re.sub(r"\s*#\d+(\s*(?:,|$))", r"\1", line)
    # Strip trailing ", " left if !prof was removed
    line = re.sub(r",\s*$", "", line)
    return line


def rename_ssa_prefix(lines: List[str], prefix: str) -> List[str]:
    """Rename unnamed numeric SSA values (%1, %2, ...) and numeric labels (6:, label %6)
    to prefixed names (%<prefix>v1, <prefix>b6:, label %<prefix>b6) so canonical bodies
    can be freely embedded or stitched together (Pass 3 AOT) without collisions."""
    label_nums = set()
    for ln in lines:
        m = re.match(r"^(\d+):(\s*;.*)?$", ln)
        if m:
            label_nums.add(m.group(1))

    out: List[str] = []
    for ln in lines:
        m = re.match(r"^(\d+):(\s*;.*)?$", ln)
        if m:
            out.append(f"{prefix}b{m.group(1)}:")
            continue

        # Replace label %N -> label %<prefix>bN
        ln = re.sub(r"\blabel %(\d+)\b", lambda mm: f"label %{prefix}b{mm.group(1)}", ln)
        # Replace PHI predecessor [ ..., %0 ] -> [ ..., %<prefix>entry ] and %N (when label)
        def repl_ssa(mm):
            num = mm.group(1)
            if num == "0":
                return f"%{prefix}entry"
            if num in label_nums:
                return f"%{prefix}b{num}"
            return f"%{prefix}v{num}"

        ln = re.sub(r"%(\d+)\b", repl_ssa, ln)
        out.append(ln)
    return out
