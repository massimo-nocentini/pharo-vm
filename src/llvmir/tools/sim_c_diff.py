#!/usr/bin/env python3
"""sim_c_diff.py - C-vs-Smalltalk Simulator Differential Harness for Option 3 Slang.

Generates deterministic Spur64 test frames covering ALL 126 canonical bc_* handlers
plus seeded randomized edge cases, executes them through BOTH:
  1. Compiled Slang-generated src/llvmir/src/bytecodes.c:
     - Production build: clang -O2 -ffp-contract=off -fno-inline-functions -fno-stack-protector
     - UBSan build:      clang -O0 -ffp-contract=off -fsanitize=undefined -fno-sanitize-recover=all
     linked against a separate-TU C mock of all 63 vm_* intrinsics (no LTO).
  2. Smalltalk LLVMIRBytecodeSimulator inside VMMaker.image.

Compares 1-for-1 across every case:
  - Terminating continuation (kind + exact args; IEEE-754 raw bits for coldFloatBox)
  - Final expression stack, temps, fpTemps, freeStart, AtCache (513 words)
  - Mutated memory bytes across NewSpace, OldSpace, and PermSpace
  - Ordered vm_* intrinsic trace events (name, args, result)
  - Design Invariant 3 (zero mutations before cold/send fallback)
"""
import argparse
import math
import os
import pathlib
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Sequence, Tuple

# =========================================================================
# Spur64 & Simulator Constants (exact match to LLVMIRBytecodeSimulator)
# =========================================================================

SPUR_TAG_MASK = 7
SPUR_SMI_TAG = 1
SPUR_CHAR_TAG = 2
SPUR_SFLOAT_TAG = 4
SPUR_SFLOAT_EXP_OFFSET = 896
SPUR_SFLOAT_MANTISSA_BITS = 52

SPUR_FWD_PUN = 8
SPUR_IMMUTABLE_BIT = 1 << 23
SPUR_FORMAT_SHIFT = 24
SPUR_REMEMBERED_BIT = 1 << 29
SPUR_NUM_SLOTS_SHIFT = 56
SPUR_CLASS_TABLE_MAJOR_SHIFT = 10
SPUR_CLASS_TABLE_MINOR_MASK = 1023
SPUR_FMT_FIRST_BYTE = 16
SPUR_FMT_FIRST_METHOD = 24

SPUR_CLASS_FLOAT_IDX = 34
SPUR_CLASS_CONTEXT_IDX = 36
SPUR_CLASS_FULL_CLOSURE_IDX = 38
SPUR_CLASS_BYTEARRAY_IDX = 50
SPUR_CLASS_ARRAY_IDX = 51
SPUR_CLASS_BYTESTRING_IDX = 52

NEW_SPACE_BASE = 0x00100000
NEW_SPACE_SIZE = 0x00100000
OLD_SPACE_BASE = 0x10000000
OLD_SPACE_SIZE = 0x00100000
PERM_SPACE_BASE = 0x20000000000
PERM_SPACE_SIZE = 0x00040000

DEFAULT_FREE_START = 0x00180000
DEFAULT_SCAVENGE_THRESH = 0x001F0000
DEFAULT_POINT_HEADER = (2 << SPUR_NUM_SLOTS_SHIFT) | (1 << SPUR_FORMAT_SHIFT) | 54

# Fixed addresses matching LLVMIRBytecodeSimulator>>initialize
NIL_OBJ = 0x10000000
FALSE_OBJ = 0x10000010
TRUE_OBJ = 0x10000020
SPECIAL_SELECTORS = [0x10000030 + i * 16 for i in range(32)]
SPECIAL_NARGS = [1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                 1, 2, 0, 0, 1, 0, 1, 0, 1, 0, 1, 1, 0, 1, 0, 0]

SMI_MIN = -(1 << 60)
SMI_MAX = (1 << 60) - 1


def i64(v: int) -> int:
    v &= 0xFFFFFFFFFFFFFFFF
    return v - 0x10000000000000000 if v >= 0x8000000000000000 else v


def u64(v: int) -> int:
    return v & 0xFFFFFFFFFFFFFFFF


def smi(v: int) -> int:
    assert SMI_MIN <= v <= SMI_MAX, f"SmallInteger out of 61-bit range: {v}"
    return i64(((v & 0xFFFFFFFFFFFFFFFF) << 3) | SPUR_SMI_TAG)


def char_oop(codepoint: int) -> int:
    return i64(((codepoint & 0xFFFFFFFF) << 3) | SPUR_CHAR_TAG)


def double_to_u64(d: float) -> int:
    return struct.unpack("<Q", struct.pack("<d", d))[0]


def u64_to_double(bits: int) -> float:
    return struct.unpack("<d", struct.pack("<Q", bits & 0xFFFFFFFFFFFFFFFF))[0]


def sfloat_from_bits(bits: int) -> Optional[int]:
    """Encode IEEE-754 double bits into Spur64 SmallFloat64 Oop, or None if unrepresentable."""
    rot = ((bits << 1) | (bits >> 63)) & 0xFFFFFFFFFFFFFFFF
    if rot <= 1:
        return i64((rot << 3) | SPUR_SFLOAT_TAG)
    rot = (rot - (SPUR_SFLOAT_EXP_OFFSET << (SPUR_SFLOAT_MANTISSA_BITS + 1))) & 0xFFFFFFFFFFFFFFFF
    if ((rot - 2) & 0xFFFFFFFFFFFFFFFF) < ((1 << 61) - 2):
        return i64((rot << 3) | SPUR_SFLOAT_TAG)
    return None


def sfloat(d: float) -> int:
    o = sfloat_from_bits(double_to_u64(d))
    assert o is not None, f"Double {d!r} does not fit in SmallFloat64"
    return o


def parse_handlers_from_smalltalk(repo_root: pathlib.Path) -> List[Tuple[str, str]]:
    """Return ordered list of (c_name, st_selector) from LLVMIRBytecodes.class.st."""
    src = (repo_root / "smalltalksrc/VMMaker/LLVMIRBytecodes.class.st").read_text(encoding="utf-8")
    # Order by handlerManifest to stay deterministic
    manifest_m = re.search(r"LLVMIRBytecodes class >> handlerManifest\s*\[(.*?)\n\]", src, re.S)
    assert manifest_m, "handlerManifest not found in LLVMIRBytecodes.class.st"
    manifest_sels = re.findall(r"#(bc[A-Za-z0-9]+)", manifest_m.group(1))
    sel_to_c: Dict[str, str] = {}
    for m in re.finditer(r"LLVMIRBytecodes >> (\w+)\s*\[\s*\n\s*<llvmirHandler:\s*'([^']+)'>", src):
        sel_to_c[m.group(1)] = m.group(2)
    out: List[Tuple[str, str]] = []
    for sel in manifest_sels:
        assert sel in sel_to_c, f"Manifest selector #{sel} missing <llvmirHandler:>"
        out.append((sel_to_c[sel], sel))
    assert len(out) == 126, f"Expected 126 handlers, got {len(out)}"
    return out


# =========================================================================
# Spur64 Memory & Test Case Builder
# =========================================================================

@dataclass
class SimCase:
    case_id: str
    c_name: str
    st_sel: str
    mode: str = "pass1Tos1"  # pass1Tos0 | pass1Tos1 | pass2
    receiver: int = NIL_OBJ
    method: int = 0
    method_header: int = 0
    imm_slot: int = 0
    imm_i32: int = 0
    imm_i32_1: int = 0
    frame_has_context: int = 0
    frame_context: int = 0
    hidden_roots_obj: int = 0
    free_start: int = DEFAULT_FREE_START
    scavenge_threshold: int = DEFAULT_SCAVENGE_THRESH
    point_header: int = DEFAULT_POINT_HEADER
    bytecode_bytes: bytes = b"\x00" * 16
    stack: List[int] = field(default_factory=list)
    temps: Dict[int, int] = field(default_factory=dict)
    fp_temps: Dict[int, int] = field(default_factory=dict)
    literals: Dict[int, int] = field(default_factory=dict)
    mem64: Dict[int, int] = field(default_factory=dict)
    mem8: Dict[int, int] = field(default_factory=dict)
    at_cache: Dict[int, int] = field(default_factory=dict)


class HeapBuilder:
    """Deterministic Spur64 heap builder shared across cases (starts above simulator's init objects)."""

    def __init__(self) -> None:
        self.old_cur = 0x10001000
        self.new_cur = 0x00100000
        self.perm_cur = PERM_SPACE_BASE
        self.mem64: Dict[int, int] = {}
        self.mem8: Dict[int, int] = {}
        # Pre-populate nil/false/true headers matching LLVMIRBytecodeSimulator>>initialize
        self._init_well_known()

    def _init_well_known(self) -> None:
        # nilObj (classIdx=1), falseObj (classIdx=2), trueObj (classIdx=3)
        self.mem64[NIL_OBJ] = 1
        self.mem64[NIL_OBJ + 8] = 0
        self.mem64[FALSE_OBJ] = 2
        self.mem64[FALSE_OBJ + 8] = 0
        self.mem64[TRUE_OBJ] = 3
        self.mem64[TRUE_OBJ + 8] = 0

    def alloc(self, nbytes: int, space: str = "old") -> int:
        aligned = (nbytes + 7) & ~7
        if space == "new":
            addr = self.new_cur
            self.new_cur += aligned
            assert self.new_cur <= DEFAULT_FREE_START, "NewSpace test objects overlap default Eden"
            return addr
        if space == "perm":
            addr = self.perm_cur
            self.perm_cur += aligned
            return addr
        addr = self.old_cur
        self.old_cur += aligned
        return addr

    def build_obj(
        self, class_idx: int, fmt: int, slots: Sequence[int], flags: int = 0, space: str = "old"
    ) -> int:
        n = len(slots)
        alloc_slots = max(n, 1)
        if n >= 255:
            base = self.alloc(16 + alloc_slots * 8, space)
            self.mem64[base] = (0xFF << 56) | n
            oop = base + 8
            hdr = (255 << SPUR_NUM_SLOTS_SHIFT) | (fmt << SPUR_FORMAT_SHIFT) | class_idx | flags
            self.mem64[oop] = hdr
        else:
            oop = self.alloc(8 + alloc_slots * 8, space)
            hdr = (n << SPUR_NUM_SLOTS_SHIFT) | (fmt << SPUR_FORMAT_SHIFT) | class_idx | flags
            self.mem64[oop] = hdr
        if n == 0:
            self.mem64[oop + 8] = 0
        for i, val in enumerate(slots):
            self.mem64[oop + 8 + i * 8] = u64(val)
        return oop

    def build_overflow_obj(
        self, class_idx: int, fmt: int, declared_slots: int, space: str = "old"
    ) -> int:
        base = self.alloc(32, space)
        self.mem64[base] = (0xFF << 56) | declared_slots
        oop = base + 8
        hdr = (255 << SPUR_NUM_SLOTS_SHIFT) | (fmt << SPUR_FORMAT_SHIFT) | class_idx
        self.mem64[oop] = hdr
        self.mem64[oop + 8] = 0
        return oop

    def build_bytes(
        self, class_idx: int, data: bytes, flags: int = 0, space: str = "old"
    ) -> int:
        blen = len(data)
        word_slots = (blen + 7) // 8
        odd = word_slots * 8 - blen
        fmt = SPUR_FMT_FIRST_BYTE + odd
        alloc_slots = max(word_slots, 1)
        oop = self.alloc(8 + alloc_slots * 8, space)
        hdr = (word_slots << SPUR_NUM_SLOTS_SHIFT) | (fmt << SPUR_FORMAT_SHIFT) | class_idx | flags
        self.mem64[oop] = hdr
        for i in range(alloc_slots):
            self.mem64[oop + 8 + i * 8] = 0
        for i, b in enumerate(data):
            self.mem8[oop + 8 + i] = b
        return oop

    def build_array(self, slots: Sequence[int], flags: int = 0, space: str = "old") -> int:
        return self.build_obj(SPUR_CLASS_ARRAY_IDX, 2, slots, flags=flags, space=space)

    def build_boxed_float_bits(self, bits: int, space: str = "old") -> int:
        return self.build_obj(SPUR_CLASS_FLOAT_IDX, 10, [bits], space=space)

    def build_boxed_float(self, d: float, space: str = "old") -> int:
        return self.build_boxed_float_bits(double_to_u64(d), space=space)

    def build_forwarder(self, fwd_ci: int = SPUR_FWD_PUN, space: str = "old") -> int:
        return self.build_obj(fwd_ci, 0, [0], space=space)

    def build_class(self, super_oop: int, class_tag: int, space: str = "old") -> int:
        oop = self.alloc(32, space)
        hdr = (3 << SPUR_NUM_SLOTS_SHIFT) | ((class_tag & 0x3FFFFF) << 32) | (1 << SPUR_FORMAT_SHIFT) | 70
        self.mem64[oop] = hdr
        self.mem64[oop + 8] = u64(super_oop)
        self.mem64[oop + 16] = 0
        self.mem64[oop + 24] = 0
        return oop

    def build_hidden_roots(self, class_map: Dict[int, int]) -> int:
        max_maj = max((ci >> SPUR_CLASS_TABLE_MAJOR_SHIFT) for ci in class_map)
        pages = []
        for maj in range(max_maj + 1):
            # Allocate a 1024-slot page directly with overflow header (sparse non-zero entries)
            base = self.alloc(16 + 1024 * 8, "old")
            self.mem64[base] = (0xFF << 56) | 1024
            page = base + 8
            self.mem64[page] = (255 << SPUR_NUM_SLOTS_SHIFT) | (2 << SPUR_FORMAT_SHIFT) | SPUR_CLASS_ARRAY_IDX
            for ci, cls_oop in class_map.items():
                if (ci >> SPUR_CLASS_TABLE_MAJOR_SHIFT) == maj:
                    minor = ci & SPUR_CLASS_TABLE_MINOR_MASK
                    self.mem64[page + 8 + minor * 8] = u64(cls_oop)
            pages.append(page)
        return self.build_array(pages, space="old")

    def make_at_cache(self, rcvr: int, size: int, fmt: int, fixed: int, is_put: int) -> Dict[int, int]:
        base = ((u64(rcvr) >> 1) & 252) + (256 if is_put else 0)
        return {
            base + 1: u64(rcvr),
            base + 2: u64(size),
            base + 3: u64(fmt),
            base + 4: u64(fixed),
        }


def build_all_cases(handlers: List[Tuple[str, str]], seed: int, rand_cases: int) -> List[SimCase]:
    c_to_st = dict(handlers)
    cases: List[SimCase] = []
    hb = HeapBuilder()

    # Shared Spur64 fixture objects
    rcvr_new = hb.build_obj(65, 1, [smi(100), smi(200), smi(300), smi(400)], space="new")
    rcvr_old = hb.build_obj(65, 1, [smi(10), smi(20), smi(30)], space="old")
    rcvr_old_rem = hb.build_obj(65, 1, [smi(10), smi(20)], flags=SPUR_REMEMBERED_BIT, space="old")
    rcvr_perm = hb.build_obj(65, 1, [smi(10), smi(20)], space="perm")
    rcvr_immut = hb.build_obj(65, 1, [smi(10), smi(20)], flags=SPUR_IMMUTABLE_BIT, space="new")
    rcvr_ctx = hb.build_obj(SPUR_CLASS_CONTEXT_IDX, 3, [NIL_OBJ, smi(1), smi(0)], space="new")

    assoc_val = hb.build_obj(60, 1, [smi(1), smi(777)], space="old")
    fwd8 = hb.build_forwarder(SPUR_FWD_PUN, space="old")
    fwd0 = hb.build_forwarder(0, space="old")

    arr_new = hb.build_obj(SPUR_CLASS_ARRAY_IDX, 3, [smi(10), smi(20), smi(30), smi(40)], space="new")
    arr_old = hb.build_array([NIL_OBJ, smi(2)], space="old")
    arr_old_rem = hb.build_array([NIL_OBJ, smi(2)], flags=SPUR_REMEMBERED_BIT, space="old")
    arr_perm = hb.build_array([NIL_OBJ, smi(2)], space="perm")
    arr_immut = hb.build_array([smi(1), smi(2)], flags=SPUR_IMMUTABLE_BIT, space="new")
    arr_overflow = hb.build_overflow_obj(SPUR_CLASS_ARRAY_IDX, 2, 300, space="old")

    ba_new = hb.build_bytes(SPUR_CLASS_BYTEARRAY_IDX, bytes([10, 20, 255]), space="new")
    str_new = hb.build_bytes(SPUR_CLASS_BYTESTRING_IDX, b"ABCDE", space="new")
    str_overflow = hb.build_overflow_obj(SPUR_CLASS_BYTESTRING_IDX, SPUR_FMT_FIRST_BYTE + 2, 300, space="old")

    # Point object matching DEFAULT_POINT_HEADER (classIdx=54, fmt=1, slots=2)
    pt_obj = hb.build_obj(54, 1, [smi(11), smi(22)], space="new")
    non_pt_obj = hb.build_obj(70, 1, [smi(11), smi(22)], space="old")

    # BoxedFloat64 fixtures (including special IEEE-754 bit patterns)
    bf_15 = hb.build_boxed_float(1.5, space="old")
    bf_25 = hb.build_boxed_float(2.5, space="old")
    bf_zero = hb.build_boxed_float(0.0, space="old")
    bf_nzero = hb.build_boxed_float_bits(0x8000000000000000, space="old")
    bf_inf = hb.build_boxed_float_bits(0x7FF0000000000000, space="old")
    bf_ninf = hb.build_boxed_float_bits(0xFFF0000000000000, space="old")
    bf_nan = hb.build_boxed_float_bits(0x7FF8000000000000, space="old")
    bf_nnan = hb.build_boxed_float_bits(0xFFF8000000000000, space="old")
    bf_snan = hb.build_boxed_float_bits(0x7FF0000000000001, space="old")
    bf_denorm = hb.build_boxed_float_bits(0x0000000000000001, space="old")
    bf_huge = hb.build_boxed_float(1e300, space="old")
    # SmallFloat64 exponent window edges:
    # - biased exp 895 and (exp 896, mant=0) are just below SmallFloat64 (must box!)
    # - (exp 896, mant=1) is exact minimum SmallFloat64; (exp 1151, max mant) is exact maximum
    # - biased exp 1152 is just above SmallFloat64 (must box -> coldFloatBox!)
    bf_exp895 = hb.build_boxed_float_bits(895 << 52, space="old")
    bf_exp896_0 = hb.build_boxed_float_bits(896 << 52, space="old")
    sf_exp896 = sfloat_from_bits((896 << 52) | 1)
    sf_exp1151 = sfloat_from_bits((1151 << 52) | 0x000FFFFFFFFFFFFF)
    bf_exp1152 = hb.build_boxed_float_bits(1152 << 52, space="old")
    assert sf_exp896 is not None and sf_exp1151 is not None

    # Class table & super-send fixtures
    cls_smi = hb.build_array([], space="old")
    cls_char = hb.build_array([], space="old")
    cls_sfloat = hb.build_array([], space="old")
    cls_arr = hb.build_array([], space="old")
    cls_super = hb.build_class(NIL_OBJ, 777, space="old")
    cls_sub = hb.build_class(cls_super, 778, space="old")
    cls_nil_super = hb.build_class(NIL_OBJ, 779, space="old")
    cls_bad_empty = hb.build_obj(70, 1, [], space="old")
    assoc_cls = hb.build_obj(60, 1, [smi(1), cls_sub], space="old")
    assoc_nil_sup = hb.build_obj(60, 1, [smi(1), cls_nil_super], space="old")
    assoc_fwd_cls = hb.build_obj(60, 1, [smi(1), fwd8], space="old")
    assoc_empty_cls = hb.build_obj(60, 1, [smi(1), cls_bad_empty], space="old")
    hidden_roots = hb.build_hidden_roots({
        SPUR_SMI_TAG: cls_smi,
        SPUR_CHAR_TAG: cls_char,
        SPUR_SFLOAT_TAG: cls_sfloat,
        SPUR_CLASS_ARRAY_IDX: cls_arr,
    })

    # CompiledMethod & CompiledBlock fixtures for super-send and FullBlockClosure
    # header: signFlag=1, numLits=3 (bits 0..14), numArgs=1, numTemps=2
    cm_hdr = smi((1 << 59) | 3)
    cm_obj = hb.build_obj(62, SPUR_FMT_FIRST_METHOD, [cm_hdr, smi(11), smi(22), assoc_cls], space="old")
    cm_nil_sup = hb.build_obj(62, SPUR_FMT_FIRST_METHOD, [cm_hdr, smi(11), smi(22), assoc_nil_sup], space="old")
    cm_fwd_cls = hb.build_obj(62, SPUR_FMT_FIRST_METHOD, [cm_hdr, smi(11), smi(22), assoc_fwd_cls], space="old")
    cm_empty_cls = hb.build_obj(62, SPUR_FMT_FIRST_METHOD, [cm_hdr, smi(11), smi(22), assoc_empty_cls], space="old")
    # CompiledBlock: header with numArgs = 2 (at SPUR_METHOD_ARG_SHIFT = 27)
    cb_hdr = smi((2 << (27 - 3)) | 1)
    cb_obj = hb.build_obj(62, SPUR_FMT_FIRST_METHOD, [cb_hdr, NIL_OBJ], space="old")
    ctx_obj = hb.build_obj(SPUR_CLASS_CONTEXT_IDX, 3, [NIL_OBJ, smi(1), smi(0)], space="new")
    temp_vec_new = hb.build_array([smi(55), smi(66), smi(77)], space="new")
    temp_vec_old = hb.build_array([smi(55), smi(66), smi(77)], space="old")
    temp_vec_immut = hb.build_array([smi(55), smi(66)], flags=SPUR_IMMUTABLE_BIT, space="new")

    base_mem64 = dict(hb.mem64)
    base_mem8 = dict(hb.mem8)

    def add(case_id: str, c_name: str, **kw) -> None:
        m64 = dict(base_mem64)
        if "extra_mem64" in kw:
            m64.update(kw.pop("extra_mem64"))
        m8 = dict(base_mem8)
        if "extra_mem8" in kw:
            m8.update(kw.pop("extra_mem8"))
        cases.append(SimCase(
            case_id=case_id,
            c_name=c_name,
            st_sel=c_to_st[c_name],
            mem64=m64,
            mem8=m8,
            **kw,
        ))

    # --- 1. Pushes ---
    add("push_ivar_ok", "bc_push_ivar", receiver=rcvr_new, imm_slot=2)
    add("push_ivar_ctx", "bc_push_ivar", receiver=rcvr_ctx, imm_slot=1)
    add("push_ivar_u8_ok", "bc_push_ivar_u8", receiver=rcvr_new, bytecode_bytes=bytes([226, 3]))
    add("push_ivar_u8_ctx", "bc_push_ivar_u8", receiver=rcvr_ctx, bytecode_bytes=bytes([226, 0]))
    add("push_lit_var_ok", "bc_push_lit_var", imm_slot=1, literals={1: assoc_val})
    add("push_lit_var_fwd", "bc_push_lit_var", imm_slot=1, literals={1: fwd8})
    add("push_lit_var_u8_ok", "bc_push_lit_var_u8", bytecode_bytes=bytes([227, 2]), literals={2: assoc_val})
    add("push_lit_var_u8_fwd", "bc_push_lit_var_u8", bytecode_bytes=bytes([227, 2]), literals={2: fwd0})
    add("push_lit", "bc_push_lit", imm_slot=4, literals={4: smi(42)})
    add("push_lit_u8", "bc_push_lit_u8", bytecode_bytes=bytes([228, 5]), literals={5: smi(-99)})
    add("push_temp", "bc_push_temp", imm_slot=3, temps={3: smi(123)})
    add("push_temp_u8", "bc_push_temp_u8", bytecode_bytes=bytes([229, 7]), temps={7: smi(-456)})
    add("push_rcvr", "bc_push_rcvr", receiver=rcvr_new)
    add("push_true", "bc_push_true")
    add("push_false", "bc_push_false")
    add("push_nil", "bc_push_nil")
    add("push_zero", "bc_push_zero")
    add("push_one_plain", "bc_push_one", mode="pass1Tos0")
    add("push_one_fuse_add", "bc_push_one", mode="pass1Tos1", stack=[smi(41)], bytecode_bytes=bytes([81, 96]))
    add("push_one_fuse_sub", "bc_push_one", mode="pass1Tos1", stack=[smi(43)], bytecode_bytes=bytes([81, 97]))
    add("push_one_fuse_add_ovf", "bc_push_one", mode="pass1Tos1", stack=[smi(SMI_MAX)], bytecode_bytes=bytes([81, 96]))
    add("push_one_fuse_sub_ovf", "bc_push_one", mode="pass1Tos1", stack=[smi(SMI_MIN)], bytecode_bytes=bytes([81, 97]))
    add("push_one_fuse_non_smi", "bc_push_one", mode="pass1Tos1", stack=[NIL_OBJ], bytecode_bytes=bytes([81, 96]))
    add("push_this_ctx_married", "bc_push_this_context", frame_has_context=1, frame_context=ctx_obj)
    add("push_this_ctx_unmarried", "bc_push_this_context", frame_has_context=0)
    add("dup", "bc_dup", stack=[smi(77)])
    add("push_int_u8", "bc_push_int_u8", bytecode_bytes=bytes([232, 200]))
    add("push_char_u8", "bc_push_char_u8", bytecode_bytes=bytes([233, 65]))
    add("push_new_array_empty", "bc_push_new_array", bytecode_bytes=bytes([234, 0]))
    add("push_new_array_alloc3", "bc_push_new_array", bytecode_bytes=bytes([234, 3]))
    add("push_new_array_pop3", "bc_push_new_array", bytecode_bytes=bytes([234, 131]), stack=[smi(1), smi(2), smi(3)])
    add("push_new_array_eden_full", "bc_push_new_array", bytecode_bytes=bytes([234, 130]),
        stack=[smi(1), smi(2)], free_start=DEFAULT_SCAVENGE_THRESH - 8)
    add("push_full_closure_0", "bc_push_full_closure", bytecode_bytes=bytes([249, 0, 0]),
        literals={0: cb_obj}, frame_has_context=1, frame_context=ctx_obj, receiver=rcvr_new)
    add("push_full_closure_2_copied", "bc_push_full_closure", bytecode_bytes=bytes([249, 0, 2]),
        literals={0: cb_obj}, frame_has_context=1, frame_context=ctx_obj, receiver=rcvr_new,
        stack=[smi(10), smi(20)])
    add("push_full_closure_unmarried", "bc_push_full_closure", bytecode_bytes=bytes([249, 0, 1]),
        literals={0: cb_obj}, frame_has_context=0, stack=[smi(10)])
    add("push_full_closure_ignore_outer", "bc_push_full_closure", bytecode_bytes=bytes([249, 0, 0x41]),
        literals={0: cb_obj}, frame_has_context=0, stack=[smi(10)])
    add("push_full_closure_eden_full", "bc_push_full_closure", bytecode_bytes=bytes([249, 0, 1]),
        literals={0: cb_obj}, frame_has_context=1, frame_context=ctx_obj, stack=[smi(10)],
        free_start=DEFAULT_SCAVENGE_THRESH)
    add("push_remote_temp_ok", "bc_push_remote_temp", bytecode_bytes=bytes([251, 1, 2]), temps={2: temp_vec_new})
    add("push_remote_temp_fwd", "bc_push_remote_temp", bytecode_bytes=bytes([251, 1, 2]), temps={2: fwd8})

    # --- 2. Returns & Nop ---
    add("ret_rcvr", "bc_return_rcvr", receiver=rcvr_new)
    add("ret_true", "bc_return_true")
    add("ret_false", "bc_return_false")
    add("ret_nil", "bc_return_nil")
    add("ret_top", "bc_return_top", stack=[smi(88)])
    add("ret_nil_blk", "bc_return_nil_block")
    add("ret_top_blk", "bc_return_top_block", stack=[smi(99)])
    add("ext_nop", "bc_ext_nop")

    # --- 3. Arithmetic & Comparisons ---
    for op_tag, cname, pairs in [
        ("add", "bc_send_add", [
            (smi(10), smi(25)), (smi(SMI_MAX), smi(1)), (smi(SMI_MIN), smi(-1)),
            (sfloat(1.5), sfloat(2.25)), (smi(3), sfloat(0.5)), (sfloat(0.5), smi(3)),
            (bf_15, bf_25), (bf_huge, bf_huge), (bf_nan, sfloat(1.0)), (bf_nnan, sfloat(1.0)), (bf_snan, sfloat(1.0)), (bf_inf, bf_ninf),
            (sfloat(0.0), bf_nzero), (NIL_OBJ, smi(1)), (fwd8, smi(1)),
        ]),
        ("sub", "bc_send_sub", [
            (smi(25), smi(10)), (smi(SMI_MIN), smi(1)), (smi(SMI_MAX), smi(-1)),
            (sfloat(1.5), sfloat(2.25)), (smi(3), bf_15), (bf_inf, bf_inf),
            (bf_exp895, bf_zero), (bf_exp896_0, bf_zero), (NIL_OBJ, smi(1)),
        ]),
        ("mul", "bc_send_mul", [
            (smi(6), smi(7)), (smi(SMI_MAX), smi(2)), (smi(SMI_MIN), smi(-1)),
            (smi(0), smi(SMI_MIN)), (smi(1 << 30), smi(1 << 30)),
            (sfloat(1.5), sfloat(-2.0)), (bf_huge, bf_huge), (bf_exp895, bf_exp895),
            (sf_exp1151, sfloat(2.0)), (NIL_OBJ, smi(2)),
        ]),
        ("div", "bc_send_div", [
            (smi(21), smi(7)), (smi(21), smi(-7)), (smi(-21), smi(7)), (smi(-21), smi(-7)),
            (smi(22), smi(7)), (smi(21), smi(0)), (smi(SMI_MIN), smi(-1)),
            (smi((1 << 33) * 3), smi(3)), (smi((1 << 33) + 1), smi(2)),
            (sfloat(7.5), sfloat(2.5)), (sfloat(1.0), sfloat(0.0)), (sfloat(0.0), sfloat(0.0)),
            (bf_15, bf_zero), (bf_exp1152, sfloat(0.5)), (NIL_OBJ, smi(2)),
        ]),
        ("mod", "bc_send_mod", [
            (smi(10), smi(3)), (smi(-10), smi(3)), (smi(10), smi(-3)), (smi(-10), smi(-3)),
            (smi(9), smi(3)), (smi(-9), smi(3)), (smi(10), smi(0)), (smi(SMI_MIN), smi(-1)),
            (smi((1 << 33) + 5), smi(7)), (smi(-(1 << 33) - 5), smi(7)), (NIL_OBJ, smi(3)),
        ]),
        ("intdiv", "bc_send_intdiv", [
            (smi(10), smi(3)), (smi(-10), smi(3)), (smi(10), smi(-3)), (smi(-10), smi(-3)),
            (smi(9), smi(3)), (smi(-9), smi(-3)), (smi(10), smi(0)), (smi(SMI_MIN), smi(-1)),
            (smi((1 << 33) + 5), smi(3)), (smi(-(1 << 33) - 5), smi(3)), (NIL_OBJ, smi(3)),
        ]),
        ("bitand", "bc_send_bitand", [(smi(0xF0F0), smi(0x0FF0)), (smi(-1), smi(0x55)), (NIL_OBJ, smi(1))]),
        ("bitor", "bc_send_bitor", [(smi(0xF000), smi(0x00FF)), (smi(-8), smi(3)), (NIL_OBJ, smi(1))]),
        ("bitshift", "bc_send_bitshift", [
            (smi(1), smi(0)), (smi(1), smi(59)), (smi(1), smi(60)), (smi(-1), smi(60)),
            (smi(0), smi(61)), (smi(-16), smi(-2)), (smi(-1), smi(-61)), (smi(1), smi(-62)),
            (smi(SMI_MAX), smi(1)), (NIL_OBJ, smi(1)),
        ]),
        ("lt", "bc_send_lt", [
            (smi(1), smi(2)), (smi(2), smi(2)), (smi(3), smi(2)),
            (sfloat(1.0), sfloat(2.0)), (bf_nan, sfloat(1.0)), (sfloat(0.0), bf_nzero),
            (smi(1), sfloat(1.5)), (NIL_OBJ, smi(1)),
        ]),
        ("gt", "bc_send_gt", [(smi(3), smi(2)), (smi(2), smi(2)), (sfloat(2.0), sfloat(1.0)), (bf_nan, sfloat(1.0)), (NIL_OBJ, smi(1))]),
        ("le", "bc_send_le", [(smi(2), smi(2)), (smi(3), smi(2)), (sfloat(0.0), bf_nzero), (bf_nan, bf_nan), (NIL_OBJ, smi(1))]),
        ("ge", "bc_send_ge", [(smi(2), smi(2)), (smi(1), smi(2)), (bf_inf, sfloat(1.0)), (bf_nan, sfloat(1.0)), (NIL_OBJ, smi(1))]),
        ("eq", "bc_send_eq", [
            (smi(5), smi(5)), (smi(5), smi(6)), (sfloat(0.0), bf_nzero), (bf_nan, bf_nan),
            (smi(2), sfloat(2.0)), (bf_15, sfloat(1.5)), (NIL_OBJ, smi(1)),
        ]),
        ("ne", "bc_send_ne", [
            (smi(5), smi(5)), (smi(5), smi(6)), (sfloat(0.0), bf_nzero), (bf_nan, bf_nan),
            (smi(2), sfloat(2.5)), (NIL_OBJ, smi(1)),
        ]),
    ]:
        for idx, (r, a) in enumerate(pairs):
            add(f"{op_tag}_{idx}", cname, stack=[r, a])

    # --- 4. Special Object / Array / Closure / Point Sends ---
    add("send_at_arr", "bc_send_at", stack=[arr_new, smi(2)], at_cache=hb.make_at_cache(arr_new, 2, 3, 2, 0))
    add("send_at_arr_oob0", "bc_send_at", stack=[arr_new, smi(0)], at_cache=hb.make_at_cache(arr_new, 2, 3, 2, 0))
    add("send_at_arr_oobhi", "bc_send_at", stack=[arr_new, smi(3)], at_cache=hb.make_at_cache(arr_new, 2, 3, 2, 0))
    add("send_at_ba", "bc_send_at", stack=[ba_new, smi(3)], at_cache=hb.make_at_cache(ba_new, 3, 16, 0, 0))
    add("send_at_str", "bc_send_at", stack=[str_new, smi(4)], at_cache=hb.make_at_cache(str_new, 5, 48, 0, 0))
    add("send_at_miss", "bc_send_at", stack=[arr_new, smi(1)])
    add("send_at_non_smi_idx", "bc_send_at", stack=[arr_new, NIL_OBJ], at_cache=hb.make_at_cache(arr_new, 2, 3, 2, 0))

    add("send_at_put_arr_new", "bc_send_at_put", stack=[arr_new, smi(1), smi(999)], at_cache=hb.make_at_cache(arr_new, 2, 3, 2, 1))
    add("send_at_put_arr_old_wb", "bc_send_at_put", stack=[arr_old, smi(1), arr_new], at_cache=hb.make_at_cache(arr_old, 2, 2, 0, 1))
    add("send_at_put_arr_old_rem", "bc_send_at_put", stack=[arr_old_rem, smi(1), arr_new], at_cache=hb.make_at_cache(arr_old_rem, 2, 2, 0, 1))
    add("send_at_put_arr_perm_wb", "bc_send_at_put", stack=[arr_perm, smi(1), arr_old], at_cache=hb.make_at_cache(arr_perm, 2, 2, 0, 1))
    add("send_at_put_arr_immut", "bc_send_at_put", stack=[arr_immut, smi(1), smi(5)], at_cache=hb.make_at_cache(arr_immut, 2, 2, 0, 1))
    add("send_at_put_ba_ok", "bc_send_at_put", stack=[ba_new, smi(2), smi(128)], at_cache=hb.make_at_cache(ba_new, 3, 16, 0, 1))
    add("send_at_put_ba_oob", "bc_send_at_put", stack=[ba_new, smi(2), smi(256)], at_cache=hb.make_at_cache(ba_new, 3, 16, 0, 1))
    add("send_at_put_str_ok", "bc_send_at_put", stack=[str_new, smi(2), char_oop(ord("Z"))], at_cache=hb.make_at_cache(str_new, 5, 48, 0, 1))
    add("send_at_put_str_badval", "bc_send_at_put", stack=[str_new, smi(2), smi(65)], at_cache=hb.make_at_cache(str_new, 5, 48, 0, 1))
    add("send_at_put_miss", "bc_send_at_put", stack=[arr_new, smi(1), smi(5)])

    add("send_size_arr", "bc_send_size", stack=[arr_new])
    add("send_size_arr_ovf", "bc_send_size", stack=[arr_overflow])
    add("send_size_str", "bc_send_size", stack=[str_new])
    add("send_size_str_ovf", "bc_send_size", stack=[str_overflow])
    add("send_size_other", "bc_send_size", stack=[non_pt_obj])
    add("send_size_fwd", "bc_send_size", stack=[fwd8])
    add("send_size_imm", "bc_send_size", stack=[smi(1)])

    add("send_ident_t", "bc_send_identical", stack=[arr_new, arr_new])
    add("send_ident_f", "bc_send_identical", stack=[arr_new, arr_old])
    add("send_ident_fwd", "bc_send_identical", stack=[arr_new, fwd8])
    add("send_not_ident_t", "bc_send_not_identical", stack=[arr_new, arr_old])
    add("send_not_ident_f", "bc_send_not_identical", stack=[smi(7), smi(7)])
    add("send_not_ident_fwd", "bc_send_not_identical", stack=[fwd0, arr_new])

    add("send_class_smi", "bc_send_class", stack=[smi(12)], hidden_roots_obj=hidden_roots)
    add("send_class_char", "bc_send_class", stack=[char_oop(65)], hidden_roots_obj=hidden_roots)
    add("send_class_sfloat", "bc_send_class", stack=[sfloat(1.0)], hidden_roots_obj=hidden_roots)
    add("send_class_arr", "bc_send_class", stack=[arr_new], hidden_roots_obj=hidden_roots)
    add("send_class_fwd", "bc_send_class", stack=[fwd8], hidden_roots_obj=hidden_roots)

    add("send_value0", "bc_send_value_0", stack=[NIL_OBJ])
    add("send_value1", "bc_send_value_1", stack=[NIL_OBJ, smi(5)])

    add("send_make_point_smi", "bc_send_make_point", stack=[smi(3), smi(4)])
    add("send_make_point_sfloat", "bc_send_make_point", stack=[sfloat(1.5), bf_25])
    add("send_make_point_non_num", "bc_send_make_point", stack=[NIL_OBJ, smi(4)])
    add("send_make_point_no_hdr", "bc_send_make_point", stack=[smi(3), smi(4)], point_header=0)
    add("send_make_point_eden_full", "bc_send_make_point", stack=[smi(3), smi(4)], free_start=DEFAULT_SCAVENGE_THRESH)
    add("send_point_x_ok", "bc_send_point_x", stack=[pt_obj])
    add("send_point_x_non_pt", "bc_send_point_x", stack=[non_pt_obj])
    add("send_point_x_no_hdr", "bc_send_point_x", stack=[pt_obj], point_header=0)
    add("send_point_y_ok", "bc_send_point_y", stack=[pt_obj])
    add("send_point_y_fwd", "bc_send_point_y", stack=[fwd8])

    add("send_special_0", "bc_send_special", imm_slot=19)
    add("send_special_1", "bc_send_special", imm_slot=24)

    # --- 5. Literal & Extended Sends ---
    add("send_lit0", "bc_send_lit_0", imm_slot=2, literals={2: SPECIAL_SELECTORS[0]})
    add("send_lit1", "bc_send_lit_1", imm_slot=3, literals={3: SPECIAL_SELECTORS[1]})
    add("send_lit2", "bc_send_lit_2", imm_slot=4, literals={4: SPECIAL_SELECTORS[2]})
    add("send_ext", "bc_send_ext", bytecode_bytes=bytes([238, (5 << 3) | 3]), literals={5: SPECIAL_SELECTORS[3]})
    add("send_super_ext_ok", "bc_send_super_ext", bytecode_bytes=bytes([239, (2 << 3) | 1]),
        method=cm_obj, method_header=cm_hdr, literals={2: SPECIAL_SELECTORS[4]}, stack=[rcvr_new, smi(1)])
    add("send_super_ext_nil_sup", "bc_send_super_ext", bytecode_bytes=bytes([239, (2 << 3) | 1]),
        method=cm_nil_sup, method_header=cm_hdr, literals={2: SPECIAL_SELECTORS[4]}, stack=[rcvr_new, smi(1)])
    add("send_super_ext_fwd", "bc_send_super_ext", bytecode_bytes=bytes([239, (2 << 3) | 1]),
        method=cm_fwd_cls, method_header=cm_hdr, literals={2: SPECIAL_SELECTORS[4]}, stack=[rcvr_new, smi(1)])
    add("send_super_ext_empty", "bc_send_super_ext", bytecode_bytes=bytes([239, (2 << 3) | 1]),
        method=cm_empty_cls, method_header=cm_hdr, literals={2: SPECIAL_SELECTORS[4]}, stack=[rcvr_new, smi(1)])

    # --- 6. Jumps, Stores & Pops ---
    add("jump_short", "bc_jump_short", imm_slot=5)
    add("jump_true_short", "bc_jump_true_short", imm_slot=3, stack=[TRUE_OBJ])
    add("jump_false_short", "bc_jump_false_short", imm_slot=4, stack=[FALSE_OBJ])
    add("extb_jump_fwd", "bc_extb_jump", bytecode_bytes=bytes([225, 1, 237, 5]))
    add("extb_jump_back", "bc_extb_jump", bytecode_bytes=bytes([225, 0xFF, 237, 250]))
    add("extb_jump_other", "bc_extb_jump", bytecode_bytes=bytes([225, 0, 238, 1]))
    add("jump_u8", "bc_jump_u8", bytecode_bytes=bytes([237, 40]))
    add("jump_true_u8", "bc_jump_true_u8", bytecode_bytes=bytes([238, 12]), stack=[TRUE_OBJ])
    add("jump_false_u8", "bc_jump_false_u8", bytecode_bytes=bytes([239, 13]), stack=[FALSE_OBJ])
    add("pop", "bc_pop", stack=[smi(1), smi(2)])
    add("pop_store_temp", "bc_pop_store_temp", imm_slot=2, stack=[smi(55)])
    add("pop_store_temp_u8", "bc_pop_store_temp_u8", bytecode_bytes=bytes([245, 4]), stack=[smi(66)])
    add("store_temp_u8", "bc_store_temp_u8", bytecode_bytes=bytes([246, 5]), stack=[smi(77)])

    add("pop_store_ivar_new", "bc_pop_store_ivar", receiver=rcvr_new, imm_slot=1, stack=[smi(111)])
    add("pop_store_ivar_ctx", "bc_pop_store_ivar", receiver=rcvr_ctx, imm_slot=0, stack=[smi(111)])
    add("pop_store_ivar_immut", "bc_pop_store_ivar", receiver=rcvr_immut, imm_slot=0, stack=[smi(111)])
    add("pop_store_ivar_wb", "bc_pop_store_ivar", receiver=rcvr_old, imm_slot=0, stack=[rcvr_new])
    add("pop_store_ivar_old_rem", "bc_pop_store_ivar", receiver=rcvr_old_rem, imm_slot=0, stack=[rcvr_new])
    add("pop_store_ivar_perm_wb", "bc_pop_store_ivar", receiver=rcvr_perm, imm_slot=0, stack=[rcvr_old])
    add("pop_store_ivar_u8_ok", "bc_pop_store_ivar_u8", receiver=rcvr_new, bytecode_bytes=bytes([240, 2]), stack=[smi(222)])
    add("pop_store_ivar_u8_wb", "bc_pop_store_ivar_u8", receiver=rcvr_old, bytecode_bytes=bytes([240, 1]), stack=[rcvr_new])
    add("store_ivar_u8_ok", "bc_store_ivar_u8", receiver=rcvr_new, bytecode_bytes=bytes([243, 1]), stack=[smi(333)])
    add("store_ivar_u8_ctx", "bc_store_ivar_u8", receiver=rcvr_ctx, bytecode_bytes=bytes([243, 1]), stack=[smi(333)])
    add("store_remote_temp_ok", "bc_store_remote_temp", bytecode_bytes=bytes([252, 1, 3]),
        temps={3: temp_vec_new}, stack=[smi(888)])
    add("store_remote_temp_wb", "bc_store_remote_temp", bytecode_bytes=bytes([252, 1, 3]),
        temps={3: temp_vec_old}, stack=[arr_new])
    add("store_remote_temp_immut", "bc_store_remote_temp", bytecode_bytes=bytes([252, 0, 3]),
        temps={3: temp_vec_immut}, stack=[smi(1)])
    add("pop_store_remote_temp_ok", "bc_pop_store_remote_temp", bytecode_bytes=bytes([253, 2, 3]),
        temps={3: temp_vec_new}, stack=[smi(999)])
    add("pop_store_remote_temp_fwd", "bc_pop_store_remote_temp", bytecode_bytes=bytes([253, 0, 3]),
        temps={3: fwd8}, stack=[smi(999)])

    # --- 7. Pass 2 JIT Helpers & ALL 35 Fused Superinstructions ---
    add("jit_flush_tos", "bc_jit_flush_tos", mode="pass2")
    add("jit_cold_fallback", "bc_jit_cold_fallback", mode="pass2")
    add("jit_jump_fwd", "bc_jit_jump_fwd", mode="pass2")
    add("jit_jump_back", "bc_jit_jump_back", mode="pass2")
    add("jit_push_smi_imm", "bc_jit_push_smi_imm", mode="pass2", imm_i32=-12345)
    add("jit_push_temp_fp", "bc_jit_push_temp_fp", mode="pass2", imm_i32=-40, fp_temps={-40: smi(505)})
    add("jit_pop_store_temp_fp", "bc_jit_pop_store_temp_fp", mode="pass2", imm_i32=-48, stack=[smi(606)], fp_temps={-48: 0})
    add("jit_store_temp_fp", "bc_jit_store_temp_fp", mode="pass2", imm_i32=-56, stack=[smi(707)], fp_temps={-56: 0})
    add("jit_send_pic_0", "bc_jit_send_pic_0", mode="pass2")
    add("jit_send_pic_1", "bc_jit_send_pic_1", mode="pass2")
    add("jit_send_pic_2", "bc_jit_send_pic_2", mode="pass2")
    add("jit_send_pic_n", "bc_jit_send_pic_n", mode="pass2", imm_i32=4)
    add("jit_send_pic_sp0", "bc_jit_send_pic_special_0", mode="pass2")
    add("jit_send_pic_sp1", "bc_jit_send_pic_special_1", mode="pass2")
    add("jit_send_pic_sp2", "bc_jit_send_pic_special_2", mode="pass2")

    for cname in [
        "bc_fused_lt_jfalse", "bc_fused_gt_jfalse", "bc_fused_le_jfalse",
        "bc_fused_ge_jfalse", "bc_fused_eq_jfalse", "bc_fused_ne_jfalse",
        "bc_fused_lt_jtrue", "bc_fused_gt_jtrue", "bc_fused_le_jtrue",
        "bc_fused_ge_jtrue", "bc_fused_eq_jtrue", "bc_fused_ne_jtrue",
    ]:
        for idx, (r, a) in enumerate([
            (smi(1), smi(2)), (smi(2), smi(2)), (smi(3), smi(2)),
            (sfloat(1.0), sfloat(2.0)), (bf_nan, sfloat(1.0)), (NIL_OBJ, smi(1)),
        ]):
            add(f"{cname}_{idx}", cname, mode="pass2", stack=[r, a])

    for cname in [
        "bc_fused_ident_jfalse", "bc_fused_ident_jtrue",
        "bc_fused_not_ident_jfalse", "bc_fused_not_ident_jtrue",
    ]:
        for idx, (r, a) in enumerate([(arr_new, arr_new), (arr_new, arr_old), (arr_new, fwd8)]):
            add(f"{cname}_{idx}", cname, mode="pass2", stack=[r, a])

    add("fused_add_imm_ok", "bc_fused_add_imm", mode="pass2", stack=[smi(10)], imm_i32=smi(7))
    add("fused_add_imm_ovf", "bc_fused_add_imm", mode="pass2", stack=[smi(SMI_MAX)], imm_i32=smi(1))
    add("fused_add_imm_non_smi", "bc_fused_add_imm", mode="pass2", stack=[NIL_OBJ], imm_i32=smi(1))

    for cname in ("bc_fused_lt_imm_jfalse", "bc_fused_le_imm_jfalse"):
        add(f"{cname}_t", cname, mode="pass2", stack=[smi(5)], imm_i32=smi(10))
        add(f"{cname}_eq", cname, mode="pass2", stack=[smi(10)], imm_i32=smi(10))
        add(f"{cname}_f", cname, mode="pass2", stack=[smi(15)], imm_i32=smi(10))
        add(f"{cname}_non_smi", cname, mode="pass2", stack=[NIL_OBJ], imm_i32=smi(10))

    for cname in ("bc_fused_add_temp", "bc_fused_sub_temp"):
        add(f"{cname}_ok", cname, mode="pass2", stack=[smi(10)], imm_i32=-40, fp_temps={-40: smi(3)})
        add(f"{cname}_ovf", cname, mode="pass2", stack=[smi(SMI_MAX if "add" in cname else SMI_MIN)], imm_i32=-40, fp_temps={-40: smi(1)})
        add(f"{cname}_non_smi", cname, mode="pass2", stack=[NIL_OBJ], imm_i32=-40, fp_temps={-40: smi(3)})

    for cname in ("bc_fused_le_temp_jfalse", "bc_fused_lt_temp_jfalse"):
        add(f"{cname}_t", cname, mode="pass2", stack=[smi(3)], imm_i32=-40, fp_temps={-40: smi(5)})
        add(f"{cname}_eq", cname, mode="pass2", stack=[smi(5)], imm_i32=-40, fp_temps={-40: smi(5)})
        add(f"{cname}_f", cname, mode="pass2", stack=[smi(7)], imm_i32=-40, fp_temps={-40: smi(5)})
        add(f"{cname}_non_smi", cname, mode="pass2", stack=[NIL_OBJ], imm_i32=-40, fp_temps={-40: smi(5)})

    for cname in ("bc_fused_add1_temp_store", "bc_fused_sub1_temp_store"):
        add(f"{cname}_ok", cname, mode="pass2", imm_i32=-40, fp_temps={-40: smi(10)})
        add(f"{cname}_ovf", cname, mode="pass2", imm_i32=-40, fp_temps={-40: smi(SMI_MAX if "add" in cname else SMI_MIN)})
        add(f"{cname}_non_smi", cname, mode="pass2", imm_i32=-40, fp_temps={-40: NIL_OBJ})

    add("fused_add_temps_store_ok", "bc_fused_add_temps_store", mode="pass2",
        imm_i32=-40, imm_i32_1=-48, fp_temps={-40: smi(20), -48: smi(30)})
    add("fused_add_temps_store_ovf", "bc_fused_add_temps_store", mode="pass2",
        imm_i32=-40, imm_i32_1=-48, fp_temps={-40: smi(SMI_MAX), -48: smi(1)})
    add("fused_add_temps_store_non_smi", "bc_fused_add_temps_store", mode="pass2",
        imm_i32=-40, imm_i32_1=-48, fp_temps={-40: smi(1), -48: NIL_OBJ})

    for cname in (
        "bc_fused_is_nil_jfalse", "bc_fused_is_nil_jtrue",
        "bc_fused_dup_is_nil_jfalse", "bc_fused_dup_is_nil_jtrue",
    ):
        add(f"{cname}_nil", cname, mode="pass2", stack=[NIL_OBJ])
        add(f"{cname}_smi", cname, mode="pass2", stack=[smi(5)])
        add(f"{cname}_ptr", cname, mode="pass2", stack=[arr_new])
        add(f"{cname}_fwd", cname, mode="pass2", stack=[fwd8])

    add("fused_push_ivar_ret_top_ok", "bc_fused_push_ivar_ret_top", mode="pass2", receiver=rcvr_new, imm_i32=2)
    add("fused_push_ivar_ret_top_ctx", "bc_fused_push_ivar_ret_top", mode="pass2", receiver=rcvr_ctx, imm_i32=0)
    add("fused_push_temp_ret_top", "bc_fused_push_temp_ret_top", mode="pass2", imm_i32=-40, fp_temps={-40: smi(444)})
    add("fused_push_rcvr_send_pic0", "bc_fused_push_rcvr_send_pic_0", mode="pass2", receiver=rcvr_new)
    add("fused_push_temp_send_pic0", "bc_fused_push_temp_send_pic_0", mode="pass2", imm_i32=-40, fp_temps={-40: rcvr_new})

    # Verify 100% coverage of all 126 handlers BEFORE adding random cases
    covered = {c.c_name for c in cases}
    missing = sorted(set(c_to_st.keys()) - covered)
    assert not missing, f"Missing targeted coverage for handlers: {missing}"

    # --- 8. Seeded Randomized Edge Cases ---
    rng = random.Random(seed)
    smi_pool = [
        0, 1, -1, 2, -2, 3, -3, 7, -7, 16, -16, 59, 60, 61, -61, -62,
        (1 << 31) - 1, (1 << 31), -(1 << 31), (1 << 32) - 1, (1 << 32), (1 << 32) + 1,
        -(1 << 32) - 1, -(1 << 32), (1 << 59), -(1 << 59), SMI_MAX, SMI_MAX - 1, SMI_MIN, SMI_MIN + 1,
    ]
    oop_pool = (
        [smi(v) for v in smi_pool]
        + [
            sfloat(0.0), sfloat_from_bits(0x8000000000000000), sfloat(1.0), sfloat(-1.0),
            sfloat(1.5), sfloat(-0.25), sf_exp896, sf_exp1151,
            bf_15, bf_25, bf_zero, bf_nzero, bf_inf, bf_ninf, bf_nan, bf_nnan, bf_snan, bf_denorm, bf_huge,
            bf_exp895, bf_exp896_0, bf_exp1152,
            NIL_OBJ, TRUE_OBJ, FALSE_OBJ, char_oop(65), arr_new, fwd8, fwd0,
        ]
    )
    bin_ops = [
        "bc_send_add", "bc_send_sub", "bc_send_mul", "bc_send_div", "bc_send_mod",
        "bc_send_intdiv", "bc_send_bitand", "bc_send_bitor", "bc_send_bitshift",
        "bc_send_lt", "bc_send_gt", "bc_send_le", "bc_send_ge", "bc_send_eq", "bc_send_ne",
        "bc_send_identical", "bc_send_not_identical", "bc_send_make_point",
    ]
    fused_cmp_ops = [
        "bc_fused_lt_jfalse", "bc_fused_gt_jfalse", "bc_fused_le_jfalse",
        "bc_fused_ge_jfalse", "bc_fused_eq_jfalse", "bc_fused_ne_jfalse",
        "bc_fused_lt_jtrue", "bc_fused_gt_jtrue", "bc_fused_le_jtrue",
        "bc_fused_ge_jtrue", "bc_fused_eq_jtrue", "bc_fused_ne_jtrue",
        "bc_fused_ident_jfalse", "bc_fused_ident_jtrue",
        "bc_fused_not_ident_jfalse", "bc_fused_not_ident_jtrue",
    ]
    for i in range(rand_cases):
        bucket = i % 5
        if bucket in (0, 1, 2):
            cname = rng.choice(bin_ops)
            if rng.random() < 0.6:
                a = smi(rng.choice(smi_pool))
                b = smi(rng.choice(smi_pool))
            else:
                a = rng.choice(oop_pool)
                b = rng.choice(oop_pool)
            add(f"rand_{i:04d}_{cname}", cname, stack=[a, b])
        elif bucket == 3:
            cname = rng.choice(fused_cmp_ops)
            a = rng.choice(oop_pool)
            b = rng.choice(oop_pool)
            add(f"rand_{i:04d}_{cname}", cname, mode="pass2", stack=[a, b])
        else:
            sub = rng.choice(["at", "atput", "ivar", "fused_add_imm", "fused_is_nil"])
            if sub == "at":
                rc = rng.choice([arr_new, ba_new, str_new])
                fmt = 3 if rc == arr_new else (16 if rc == ba_new else 48)
                sz = 2 if rc == arr_new else (3 if rc == ba_new else 5)
                ff = 2 if rc == arr_new else 0
                idx = smi(rng.choice([-1, 0, 1, 2, 3, 5, 6]))
                ac = hb.make_at_cache(rc, sz, fmt, ff, 0) if rng.random() < 0.8 else {}
                add(f"rand_{i:04d}_at", "bc_send_at", stack=[rc, idx], at_cache=ac)
            elif sub == "atput":
                rc = rng.choice([arr_new, arr_old, arr_old_rem, arr_perm, arr_immut, ba_new, str_new])
                fmt = 16 if rc == ba_new else (48 if rc == str_new else (3 if rc == arr_new else 2))
                sz = 3 if rc == ba_new else (5 if rc == str_new else 2)
                ff = 2 if rc == arr_new else 0
                idx = smi(rng.choice([0, 1, 2, 3]))
                val = rng.choice([smi(-1), smi(0), smi(42), smi(255), smi(256), char_oop(70), arr_new, arr_old, NIL_OBJ])
                ac = hb.make_at_cache(rc, sz, fmt, ff, 1) if rng.random() < 0.85 else {}
                add(f"rand_{i:04d}_atput", "bc_send_at_put", stack=[rc, idx, val], at_cache=ac)
            elif sub == "ivar":
                rc = rng.choice([rcvr_new, rcvr_old, rcvr_old_rem, rcvr_perm, rcvr_immut, rcvr_ctx])
                val = rng.choice([smi(7), rcvr_new, rcvr_old, NIL_OBJ])
                add(f"rand_{i:04d}_ivar", "bc_pop_store_ivar", receiver=rc, imm_slot=rng.choice([0, 1]), stack=[val])
            elif sub == "fused_add_imm":
                v = rng.choice(oop_pool)
                im = smi(rng.choice([-1000, -1, 0, 1, 42, 1000]))
                add(f"rand_{i:04d}_faddimm", "bc_fused_add_imm", mode="pass2", stack=[v], imm_i32=im)
            else:
                cname = rng.choice([
                    "bc_fused_is_nil_jfalse", "bc_fused_is_nil_jtrue",
                    "bc_fused_dup_is_nil_jfalse", "bc_fused_dup_is_nil_jtrue",
                ])
                add(f"rand_{i:04d}_{cname}", cname, mode="pass2", stack=[rng.choice(oop_pool)])

    return cases


def serialize_cases(cases: List[SimCase], out_path: pathlib.Path) -> None:
    lines: List[str] = []
    for c in cases:
        lines.append(f"CASE\t{c.case_id}\t{c.c_name}\t{c.st_sel}\t{c.mode}")
        lines.append(
            f"SET\t{c.receiver}\t{c.method}\t{u64(c.method_header)}\t{c.imm_slot}\t"
            f"{c.imm_i32}\t{c.imm_i32_1}\t{c.frame_has_context}\t{c.frame_context}\t"
            f"{c.hidden_roots_obj}\t{c.free_start}\t{c.scavenge_threshold}\t{c.point_header}"
        )
        lines.append("BYTES\t" + c.bytecode_bytes.hex())
        lines.append("STACK\t" + " ".join(str(v) for v in c.stack))
        lines.append("TEMPS\t" + " ".join(f"{k}:{v}" for k, v in sorted(c.temps.items())))
        lines.append("FPTEMPS\t" + " ".join(f"{k}:{v}" for k, v in sorted(c.fp_temps.items())))
        lines.append("LITS\t" + " ".join(f"{k}:{v}" for k, v in sorted(c.literals.items())))
        lines.append("MEM64\t" + " ".join(f"{a:x}:{v:x}" for a, v in sorted(c.mem64.items())))
        lines.append("MEM8\t" + " ".join(f"{a:x}:{v:x}" for a, v in sorted(c.mem8.items())))
        lines.append("ATCACHE\t" + " ".join(f"{k}:{v:x}" for k, v in sorted(c.at_cache.items())))
        lines.append("END")
    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")


# =========================================================================
# C Mock Harness Generator (separate TU, zero LTO, strict bounds checking)
# =========================================================================

def generate_c_mock(handlers: List[Tuple[str, str]]) -> str:
    decls = "\n".join(f"extern Oop {cname}(void);" for cname, _ in handlers)
    dispatch_rows = "\n".join(f'    {{ "{cname}", {cname} }},' for cname, _ in handlers)
    return f'''/* Auto-generated C mock harness for sim_c_diff.py (compiled separately from bytecodes.c) */
#include "spur64_types.h"
#include "vm_intrinsics.h"
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONT_SENTINEL ((Oop)0x55AA123456780001LL)
#define NEW_BASE  0x00100000ULL
#define NEW_SIZE  0x00100000ULL
#define OLD_BASE  0x10000000ULL
#define OLD_SIZE  0x00100000ULL
#define PERM_BASE 0x20000000000ULL
#define PERM_SIZE 0x00040000ULL

#define MODE_P1_TOS0 0
#define MODE_P1_TOS1 1
#define MODE_PASS2   2

{decls}

typedef Oop (*HandlerFn)(void);
typedef struct {{ const char *name; HandlerFn fn; }} HandlerEntry;
static const HandlerEntry kHandlers[] = {{
{dispatch_rows}
}};
static const size_t kNumHandlers = sizeof(kHandlers) / sizeof(kHandlers[0]);

static const Oop kNilObj = 0x10000000LL;
static const Oop kFalseObj = 0x10000010LL;
static const Oop kTrueObj = 0x10000020LL;
static const uint32_t kSpecialNargs[32] = {{
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,2,0,0,1,0,1,0,1,0,1,1,0,1,0,0
}};

typedef struct {{ int64_t off; Oop val; int used; }} FpTempSlot;
typedef struct {{ uint64_t addr; uint8_t val; }} DirtyByte;

static uint8_t *g_new_mem = NULL;
static uint8_t *g_old_mem = NULL;
static uint8_t *g_perm_mem = NULL;
static uint64_t *g_at_cache = NULL; /* malloc'd 513 words */

static int g_mode = MODE_P1_TOS1;
static Oop g_stack[256];
static uint32_t g_sp = 0;
static int g_flushed = 0;
static Oop g_receiver = 0;
static Oop g_method = 0;
static uint64_t g_method_header = 0;
static Oop g_literals[64];
static Oop g_temps[64];
static FpTempSlot g_fp_temps[32];
static uint32_t g_frame_has_ctx = 0;
static Oop g_frame_ctx = 0;
static uint32_t g_imm_slot = 0;
static uint8_t g_bytes[256];
static size_t g_bytes_len = 0;
static int64_t g_imm_i32 = 0;
static int64_t g_imm_i32_1 = 0;
static Oop g_hidden_roots = 0;
static uint64_t g_free_start = 0x00180000ULL;
static uint64_t g_scavenge_thresh = 0x001F0000ULL;
static uint64_t g_point_header = 0;
static char g_cur_case[128] = "";

static int g_has_cont = 0;
static char g_cont_line[512];
static char g_trace_buf[65536];
static size_t g_trace_len = 0;
static DirtyByte g_dirty[4096];
static size_t g_dirty_cnt = 0;

static void die(const char *msg) {{
    fprintf(stderr, "C_MOCK_FATAL [%s]: %s\\n", g_cur_case, msg);
    abort();
}}

static void trace_append(const char *s) {{
    size_t n = strlen(s);
    if (g_trace_len + n + 2 >= sizeof(g_trace_buf)) die("trace buffer overflow");
    if (g_trace_len > 0) g_trace_buf[g_trace_len++] = ';';
    memcpy(g_trace_buf + g_trace_len, s, n);
    g_trace_len += n;
    g_trace_buf[g_trace_len] = '\\0';
}}

static uint8_t *mem_ptr(uint64_t addr, size_t sz) {{
    if (addr >= NEW_BASE && addr + sz <= NEW_BASE + NEW_SIZE && addr + sz >= addr) {{
        return g_new_mem + (addr - NEW_BASE);
    }}
    if (addr >= OLD_BASE && addr + sz <= OLD_BASE + OLD_SIZE && addr + sz >= addr) {{
        return g_old_mem + (addr - OLD_BASE);
    }}
    if (addr >= PERM_BASE && addr + sz <= PERM_BASE + PERM_SIZE && addr + sz >= addr) {{
        return g_perm_mem + (addr - PERM_BASE);
    }}
    fprintf(stderr, "C_MOCK_FATAL [%s]: unmapped memory access addr=0x%" PRIx64 " sz=%zu\\n", g_cur_case, addr, sz);
    abort();
}}

static void record_dirty(uint64_t addr, uint8_t v) {{
    for (size_t i = 0; i < g_dirty_cnt; i++) {{
        if (g_dirty[i].addr == addr) {{ g_dirty[i].val = v; return; }}
    }}
    if (g_dirty_cnt >= 4096) die("dirty byte buffer overflow");
    g_dirty[g_dirty_cnt].addr = addr;
    g_dirty[g_dirty_cnt].val = v;
    g_dirty_cnt++;
}}

static int cmp_dirty(const void *a, const void *b) {{
    const DirtyByte *x = (const DirtyByte *)a, *y = (const DirtyByte *)b;
    return (x->addr > y->addr) - (x->addr < y->addr);
}}

static int cmp_fptemp(const void *a, const void *b) {{
    const FpTempSlot *x = (const FpTempSlot *)a, *y = (const FpTempSlot *)b;
    return (x->off > y->off) - (x->off < y->off);
}}

static Oop set_cont(const char *kind_and_args) {{
    if (g_has_cont) die("handler invoked more than one terminating intrinsic");
    g_has_cont = 1;
    snprintf(g_cont_line, sizeof(g_cont_line), "%s", kind_and_args);
    trace_append(kind_and_args);
    return CONT_SENTINEL;
}}

/* ---- 63 vm_* Intrinsics ---- */
Oop vm_stack_pop(void) {{
    if (g_sp == 0U) die("stack underflow in vm_stack_pop");
    Oop v = g_stack[--g_sp];
    char b[128]; snprintf(b, sizeof(b), "vm_stack_pop()->%" PRId64, v);
    trace_append(b);
    return v;
}}
Oop vm_stack_peek(uint32_t depth) {{
    if (depth >= g_sp) die("stack underflow in vm_stack_peek");
    Oop v = g_stack[g_sp - 1U - depth];
    char b[128]; snprintf(b, sizeof(b), "vm_stack_peek(%u)->%" PRId64, depth, v);
    trace_append(b);
    return v;
}}
Oop vm_stack_peek_dyn(uint32_t depth) {{
    if (!g_flushed) die("vm_stack_peek_dyn before vm_stack_flush");
    if (depth >= g_sp) die("stack underflow in vm_stack_peek_dyn");
    Oop v = g_stack[g_sp - 1U - depth];
    char b[128]; snprintf(b, sizeof(b), "vm_stack_peek_dyn(%u)->%" PRId64, depth, v);
    trace_append(b);
    return v;
}}
void vm_stack_push(Oop value) {{
    if (g_sp >= 256U) die("stack overflow");
    g_stack[g_sp++] = value;
    char b[128]; snprintf(b, sizeof(b), "vm_stack_push(%" PRId64 ")", value);
    trace_append(b);
}}
void vm_stack_replace_top(Oop value) {{
    if (g_sp == 0U) die("stack empty in vm_stack_replace_top");
    g_stack[g_sp - 1U] = value;
    char b[128]; snprintf(b, sizeof(b), "vm_stack_replace_top(%" PRId64 ")", value);
    trace_append(b);
}}
void vm_stack_drop(uint32_t count) {{
    if (count > g_sp) die("stack underflow in vm_stack_drop");
    g_sp -= count;
    char b[128]; snprintf(b, sizeof(b), "vm_stack_drop(%u)", count);
    trace_append(b);
}}
void vm_stack_drop_dyn(uint32_t count) {{
    if (!g_flushed) die("vm_stack_drop_dyn before vm_stack_flush");
    if (count > g_sp) die("stack underflow in vm_stack_drop_dyn");
    g_sp -= count;
    char b[128]; snprintf(b, sizeof(b), "vm_stack_drop_dyn(%u)", count);
    trace_append(b);
}}
void vm_stack_flush(void) {{
    g_flushed = 1;
    trace_append("vm_stack_flush()");
}}

uint32_t vm_imm_slot(void) {{
    char b[64]; snprintf(b, sizeof(b), "vm_imm_slot()->%u", g_imm_slot);
    trace_append(b);
    return g_imm_slot;
}}
uint32_t vm_imm_u8(uint32_t offset) {{
    if (offset >= g_bytes_len) die("vm_imm_u8 OOB");
    uint32_t v = g_bytes[offset];
    char b[64]; snprintf(b, sizeof(b), "vm_imm_u8(%u)->%u", offset, v);
    trace_append(b);
    return v;
}}
int32_t vm_imm_i8(uint32_t offset) {{
    if (offset >= g_bytes_len) die("vm_imm_i8 OOB");
    int32_t v = (int32_t)(int8_t)g_bytes[offset];
    char b[64]; snprintf(b, sizeof(b), "vm_imm_i8(%u)->%d", offset, v);
    trace_append(b);
    return v;
}}
Oop vm_read_literal(uint32_t idx) {{
    if (idx >= 64) die("vm_read_literal OOB");
    Oop v = g_literals[idx];
    char b[128]; snprintf(b, sizeof(b), "vm_read_literal(%u)->%" PRId64, idx, v);
    trace_append(b);
    return v;
}}
uint64_t vm_read_method_header(void) {{
    char b[128]; snprintf(b, sizeof(b), "vm_read_method_header()->%" PRIu64, g_method_header);
    trace_append(b);
    return g_method_header;
}}
Oop vm_get_method(void) {{
    char b[128]; snprintf(b, sizeof(b), "vm_get_method()->%" PRId64, g_method);
    trace_append(b);
    return g_method;
}}

Oop vm_get_receiver(void) {{
    char b[128]; snprintf(b, sizeof(b), "vm_get_receiver()->%" PRId64, g_receiver);
    trace_append(b);
    return g_receiver;
}}
Oop vm_get_temp(uint32_t idx) {{
    if (idx >= 64) die("vm_get_temp OOB");
    Oop v = g_temps[idx];
    char b[128]; snprintf(b, sizeof(b), "vm_get_temp(%u)->%" PRId64, idx, v);
    trace_append(b);
    return v;
}}
void vm_set_temp(uint32_t idx, Oop val) {{
    if (idx >= 64) die("vm_set_temp OOB");
    g_temps[idx] = val;
    char b[128]; snprintf(b, sizeof(b), "vm_set_temp(%u,%" PRId64 ")", idx, val);
    trace_append(b);
}}
Oop vm_get_temp_dyn(uint32_t idx) {{
    if (idx >= 64) die("vm_get_temp_dyn OOB");
    Oop v = g_temps[idx];
    char b[128]; snprintf(b, sizeof(b), "vm_get_temp_dyn(%u)->%" PRId64, idx, v);
    trace_append(b);
    return v;
}}
void vm_set_temp_dyn(uint32_t idx, Oop val) {{
    if (idx >= 64) die("vm_set_temp_dyn OOB");
    g_temps[idx] = val;
    char b[128]; snprintf(b, sizeof(b), "vm_set_temp_dyn(%u,%" PRId64 ")", idx, val);
    trace_append(b);
}}
uint32_t vm_frame_has_context(void) {{
    char b[64]; snprintf(b, sizeof(b), "vm_frame_has_context()->%u", g_frame_has_ctx);
    trace_append(b);
    return g_frame_has_ctx;
}}
Oop vm_frame_context(void) {{
    char b[128]; snprintf(b, sizeof(b), "vm_frame_context()->%" PRId64, g_frame_ctx);
    trace_append(b);
    return g_frame_ctx;
}}

Oop vm_nil(void) {{
    char b[64]; snprintf(b, sizeof(b), "vm_nil()->%" PRId64, kNilObj);
    trace_append(b);
    return kNilObj;
}}
Oop vm_true(void) {{
    char b[64]; snprintf(b, sizeof(b), "vm_true()->%" PRId64, kTrueObj);
    trace_append(b);
    return kTrueObj;
}}
Oop vm_false(void) {{
    char b[64]; snprintf(b, sizeof(b), "vm_false()->%" PRId64, kFalseObj);
    trace_append(b);
    return kFalseObj;
}}
Oop vm_hidden_roots(void) {{
    char b[128]; snprintf(b, sizeof(b), "vm_hidden_roots()->%" PRId64, g_hidden_roots);
    trace_append(b);
    return g_hidden_roots;
}}
Oop vm_special_selector(uint32_t idx) {{
    if (idx >= 32) die("vm_special_selector OOB");
    Oop v = (Oop)(0x10000030ULL + (uint64_t)idx * 16ULL);
    char b[128]; snprintf(b, sizeof(b), "vm_special_selector(%u)->%" PRId64, idx, v);
    trace_append(b);
    return v;
}}
uint32_t vm_special_nargs(uint32_t idx) {{
    if (idx >= 32) die("vm_special_nargs OOB");
    uint32_t v = kSpecialNargs[idx];
    char b[64]; snprintf(b, sizeof(b), "vm_special_nargs(%u)->%u", idx, v);
    trace_append(b);
    return v;
}}
uint32_t vm_needs_write_barrier(Oop rcvr, uint32_t header_lo, Oop val) {{
    uint64_t rU = (uint64_t)rcvr;
    uint64_t vU = (uint64_t)val;
    uint32_t needs = 0;
    if ((vU & 7ULL) == 0ULL) {{
        if (rU >= PERM_BASE) {{
            needs = 1;
        }} else if (((rU & 0xFF000000ULL) == 0x10000000ULL)
                   && ((vU & 0xFF000000ULL) == 0ULL)
                   && (vU >= NEW_BASE)
                   && ((header_lo & SPUR_REMEMBERED_BIT) == 0U)) {{
            needs = 1;
        }}
    }}
    char b[160]; snprintf(b, sizeof(b), "vm_needs_write_barrier(%" PRId64 ",%u,%" PRId64 ")->%u", rcvr, header_lo, val, needs);
    trace_append(b);
    return needs;
}}
uint64_t *vm_at_cache_entry(Oop rcvr, uint32_t is_put) {{
    uint32_t base_idx = (uint32_t)(((uint64_t)rcvr >> 1) & 252ULL) + (is_put == 1U ? 256U : 0U);
    char b[128]; snprintf(b, sizeof(b), "vm_at_cache_entry(%" PRId64 ",%u)->%u", rcvr, is_put, base_idx);
    trace_append(b);
    return &g_at_cache[base_idx];
}}
Oop vm_alloc_eden_try(uint64_t bytes, uint64_t headroom) {{
    uint64_t nfs = g_free_start + bytes;
    uint64_t chk = nfs + headroom;
    Oop res = 0;
    if (chk <= g_scavenge_thresh) {{
        res = (Oop)g_free_start;
        g_free_start = nfs;
    }}
    char b[160]; snprintf(b, sizeof(b), "vm_alloc_eden_try(%" PRIu64 ",%" PRIu64 ")->%" PRId64, bytes, headroom, res);
    trace_append(b);
    return res;
}}
uint64_t vm_point_header(void) {{
    char b[128]; snprintf(b, sizeof(b), "vm_point_header()->%" PRIu64, g_point_header);
    trace_append(b);
    return g_point_header;
}}

uint64_t vm_mem_ldq(Oop base, int64_t byte_off) {{
    uint64_t addr = (uint64_t)((int64_t)base + byte_off);
    uint64_t v; memcpy(&v, mem_ptr(addr, 8), 8);
    char b[160]; snprintf(b, sizeof(b), "vm_mem_ldq(%" PRId64 ",%" PRId64 ")->%" PRIu64, base, byte_off, v);
    trace_append(b);
    return v;
}}
uint32_t vm_mem_ldw(Oop base, int64_t byte_off) {{
    uint64_t addr = (uint64_t)((int64_t)base + byte_off);
    uint32_t v; memcpy(&v, mem_ptr(addr, 4), 4);
    char b[160]; snprintf(b, sizeof(b), "vm_mem_ldw(%" PRId64 ",%" PRId64 ")->%u", base, byte_off, v);
    trace_append(b);
    return v;
}}
uint32_t vm_mem_ldbu(Oop base, int64_t byte_off) {{
    uint64_t addr = (uint64_t)((int64_t)base + byte_off);
    uint32_t v = *mem_ptr(addr, 1);
    char b[160]; snprintf(b, sizeof(b), "vm_mem_ldbu(%" PRId64 ",%" PRId64 ")->%u", base, byte_off, v);
    trace_append(b);
    return v;
}}
void vm_mem_stq(Oop base, int64_t byte_off, uint64_t val) {{
    uint64_t addr = (uint64_t)((int64_t)base + byte_off);
    uint8_t *p = mem_ptr(addr, 8);
    memcpy(p, &val, 8);
    for (int i = 0; i < 8; i++) record_dirty(addr + (uint64_t)i, p[i]);
    char b[160]; snprintf(b, sizeof(b), "vm_mem_stq(%" PRId64 ",%" PRId64 ",%" PRIu64 ")", base, byte_off, val);
    trace_append(b);
}}
void vm_mem_stb(Oop base, int64_t byte_off, uint32_t val) {{
    uint64_t addr = (uint64_t)((int64_t)base + byte_off);
    uint8_t *p = mem_ptr(addr, 1);
    *p = (uint8_t)(val & 0xFFU);
    record_dirty(addr, *p);
    char b[160]; snprintf(b, sizeof(b), "vm_mem_stb(%" PRId64 ",%" PRId64 ",%u)", base, byte_off, val);
    trace_append(b);
}}

Oop vm_dispatch_next(uint32_t byte_len) {{
    char b[64]; snprintf(b, sizeof(b), "dispatchNext(%u)", byte_len);
    return set_cont(b);
}}
Oop vm_branch_rel(int32_t delta, uint32_t byte_len) {{
    char b[96]; snprintf(b, sizeof(b), "branchRel(%d,%u)", delta, byte_len);
    return set_cont(b);
}}
Oop vm_branch_back_rel(int32_t delta, uint32_t byte_len) {{
    char b[96]; snprintf(b, sizeof(b), "branchBackRel(%d,%u)", delta, byte_len);
    return set_cont(b);
}}
Oop vm_branch_if_true(Oop cond, int32_t delta, uint32_t byte_len) {{
    char b[128]; snprintf(b, sizeof(b), "branchIfTrue(%" PRId64 ",%d,%u)", cond, delta, byte_len);
    return set_cont(b);
}}
Oop vm_branch_if_false(Oop cond, int32_t delta, uint32_t byte_len) {{
    char b[128]; snprintf(b, sizeof(b), "branchIfFalse(%" PRId64 ",%d,%u)", cond, delta, byte_len);
    return set_cont(b);
}}
Oop vm_cmp_branch_or_push(uint32_t cond_bool, uint32_t byte_len) {{
    char b[96]; snprintf(b, sizeof(b), "cmpBranchOrPush(%u,%u)", cond_bool, byte_len);
    return set_cont(b);
}}

uint32_t vm_try_fuse_push_one_add(void) {{
    uint32_t res = 0;
    if (g_mode == MODE_P1_TOS1 && g_bytes_len > 1) {{
        uint8_t nxt = g_bytes[1];
        if (nxt == 96U || nxt == 97U) res = nxt;
    }}
    char b[64]; snprintf(b, sizeof(b), "vm_try_fuse_push_one_add()->%u", res);
    trace_append(b);
    return res;
}}
uint32_t vm_peek_next_op(void) {{
    uint32_t res = (g_mode == MODE_PASS2) ? 0U : (g_bytes_len > 1 ? g_bytes[1] : 0U);
    char b[64]; snprintf(b, sizeof(b), "vm_peek_next_op()->%u", res);
    trace_append(b);
    return res;
}}
uint32_t vm_has_tos(void) {{
    uint32_t res = (g_mode == MODE_P1_TOS1) ? 1U : 0U;
    char b[64]; snprintf(b, sizeof(b), "vm_has_tos()->%u", res);
    trace_append(b);
    return res;
}}

Oop vm_send_selector(Oop selector, uint32_t nargs, uint32_t byte_len) {{
    char b[128]; snprintf(b, sizeof(b), "sendSelector(%" PRId64 ",%u,%u)", selector, nargs, byte_len);
    return set_cont(b);
}}
Oop vm_send_super(Oop selector, uint32_t super_class_tag, uint32_t nargs, uint32_t byte_len) {{
    char b[160]; snprintf(b, sizeof(b), "sendSuper(%" PRId64 ",%u,%u,%u)", selector, super_class_tag, nargs, byte_len);
    return set_cont(b);
}}
Oop vm_send_closure_value(uint32_t nargs, uint32_t byte_len) {{
    char b[96]; snprintf(b, sizeof(b), "sendClosureValue(%u,%u)", nargs, byte_len);
    return set_cont(b);
}}
Oop vm_return_method(Oop val) {{
    char b[96]; snprintf(b, sizeof(b), "returnMethod(%" PRId64 ")", val);
    return set_cont(b);
}}
Oop vm_return_block(Oop val) {{
    char b[96]; snprintf(b, sizeof(b), "returnBlock(%" PRId64 ")", val);
    return set_cont(b);
}}
Oop vm_cold_generic(void) {{ return set_cont("coldGeneric()"); }}
Oop vm_cold_arith_mixed(void) {{ return set_cont("coldArithMixed()"); }}
Oop vm_cold_float_box(double val) {{
    uint64_t bits = 0; memcpy(&bits, &val, 8);
    char b[96]; snprintf(b, sizeof(b), "coldFloatBox(0x%016" PRIx64 ")", bits);
    return set_cont(b);
}}
Oop vm_cold_marry_this_context(void) {{ return set_cont("coldMarryThisContext()"); }}
Oop vm_cold_marry_for_closure(uint32_t num_copied) {{
    char b[96]; snprintf(b, sizeof(b), "coldMarryForClosure(%u)", num_copied);
    return set_cont(b);
}}
Oop vm_cold_context_ivar(uint32_t idx) {{
    char b[96]; snprintf(b, sizeof(b), "coldContextIvar(%u)", idx);
    return set_cont(b);
}}

int64_t vm_imm_i32(void) {{
    if (g_mode != MODE_PASS2) die("vm_imm_i32 requires pass2");
    char b[96]; snprintf(b, sizeof(b), "vm_imm_i32()->%" PRId64, g_imm_i32);
    trace_append(b);
    return g_imm_i32;
}}
int64_t vm_imm_i32_1(void) {{
    if (g_mode != MODE_PASS2) die("vm_imm_i32_1 requires pass2");
    char b[96]; snprintf(b, sizeof(b), "vm_imm_i32_1()->%" PRId64, g_imm_i32_1);
    trace_append(b);
    return g_imm_i32_1;
}}
Oop vm_get_temp_fp_off(int64_t fp_off) {{
    if (g_mode != MODE_PASS2) die("vm_get_temp_fp_off requires pass2");
    for (int i = 0; i < 32; i++) {{
        if (g_fp_temps[i].used && g_fp_temps[i].off == fp_off) {{
            Oop v = g_fp_temps[i].val;
            char b[128]; snprintf(b, sizeof(b), "vm_get_temp_fp_off(%" PRId64 ")->%" PRId64, fp_off, v);
            trace_append(b);
            return v;
        }}
    }}
    die("fpTemp not found");
    return 0;
}}
void vm_set_temp_fp_off(int64_t fp_off, Oop val) {{
    if (g_mode != MODE_PASS2) die("vm_set_temp_fp_off requires pass2");
    int slot = -1;
    for (int i = 0; i < 32; i++) {{
        if (g_fp_temps[i].used && g_fp_temps[i].off == fp_off) {{ slot = i; break; }}
        if (!g_fp_temps[i].used && slot < 0) slot = i;
    }}
    if (slot < 0) die("fpTemp table full");
    g_fp_temps[slot].used = 1;
    g_fp_temps[slot].off = fp_off;
    g_fp_temps[slot].val = val;
    char b[128]; snprintf(b, sizeof(b), "vm_set_temp_fp_off(%" PRId64 ",%" PRId64 ")", fp_off, val);
    trace_append(b);
}}
Oop vm_branch_cond_i1(uint32_t take_branch) {{
    if (g_mode != MODE_PASS2) die("vm_branch_cond_i1 requires pass2");
    char b[64]; snprintf(b, sizeof(b), "branchCondI1(%u)", take_branch);
    return set_cont(b);
}}
Oop vm_send_pic(uint32_t nargs) {{
    if (g_mode != MODE_PASS2) die("vm_send_pic requires pass2");
    char b[64]; snprintf(b, sizeof(b), "sendPic(%u)", nargs);
    return set_cont(b);
}}
Oop vm_send_pic_special(uint32_t nargs) {{
    if (g_mode != MODE_PASS2) die("vm_send_pic_special requires pass2");
    char b[64]; snprintf(b, sizeof(b), "sendPicSpecial(%u)", nargs);
    return set_cont(b);
}}

static HandlerFn find_handler(const char *name) {{
    for (size_t i = 0; i < kNumHandlers; i++) {{
        if (strcmp(kHandlers[i].name, name) == 0) return kHandlers[i].fn;
    }}
    fprintf(stderr, "Unknown handler: %s\\n", name);
    abort();
}}

static void reset_case(void) {{
    memset(g_new_mem, 0, NEW_SIZE);
    memset(g_old_mem, 0, OLD_SIZE);
    memset(g_perm_mem, 0, PERM_SIZE);
    memset(g_at_cache, 0, 513 * sizeof(uint64_t));
    memset(g_literals, 0, sizeof(g_literals));
    memset(g_temps, 0, sizeof(g_temps));
    memset(g_fp_temps, 0, sizeof(g_fp_temps));
    memset(g_bytes, 0, sizeof(g_bytes));
    g_bytes_len = 0;
    g_sp = 0;
    g_flushed = 0;
    g_has_cont = 0;
    g_cont_line[0] = '\\0';
    g_trace_len = 0;
    g_trace_buf[0] = '\\0';
    g_dirty_cnt = 0;
}}

int main(int argc, char **argv) {{
    if (argc != 3) {{
        fprintf(stderr, "Usage: %s <cases.txt> <out.txt>\\n", argv[0]);
        return 2;
    }}
    g_new_mem = (uint8_t *)calloc(1, NEW_SIZE);
    g_old_mem = (uint8_t *)calloc(1, OLD_SIZE);
    g_perm_mem = (uint8_t *)calloc(1, PERM_SIZE);
    g_at_cache = (uint64_t *)calloc(513, sizeof(uint64_t));
    if (!g_new_mem || !g_old_mem || !g_perm_mem || !g_at_cache) return 3;

    FILE *fin = fopen(argv[1], "r");
    FILE *fout = fopen(argv[2], "w");
    if (!fin || !fout) return 4;

    static char line[262144];
    char cur_handler[128] = "";
    while (fgets(line, sizeof(line), fin)) {{
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\\n' || line[len - 1] == '\\r')) line[--len] = '\\0';
        if (len == 0) continue;

        if (strncmp(line, "CASE\\t", 5) == 0) {{
            reset_case();
            char st_sel[128], mode_s[32];
            if (sscanf(line + 5, "%127s\\t%127s\\t%127s\\t%31s", g_cur_case, cur_handler, st_sel, mode_s) != 4) die("bad CASE");
            if (strcmp(mode_s, "pass1Tos0") == 0) g_mode = MODE_P1_TOS0;
            else if (strcmp(mode_s, "pass1Tos1") == 0) g_mode = MODE_P1_TOS1;
            else if (strcmp(mode_s, "pass2") == 0) g_mode = MODE_PASS2;
            else die("bad mode");
        }} else if (strncmp(line, "SET\\t", 4) == 0) {{
            if (sscanf(line + 4,
                "%" SCNd64 "\\t%" SCNd64 "\\t%" SCNu64 "\\t%u\\t%" SCNd64 "\\t%" SCNd64 "\\t%u\\t%" SCNd64 "\\t%" SCNd64 "\\t%" SCNu64 "\\t%" SCNu64 "\\t%" SCNu64,
                &g_receiver, &g_method, &g_method_header, &g_imm_slot,
                &g_imm_i32, &g_imm_i32_1, &g_frame_has_ctx, &g_frame_ctx,
                &g_hidden_roots, &g_free_start, &g_scavenge_thresh, &g_point_header) != 12) die("bad SET");
        }} else if (strncmp(line, "BYTES\\t", 6) == 0) {{
            const char *hex = line + 6;
            size_t hl = strlen(hex);
            g_bytes_len = hl / 2;
            for (size_t i = 0; i < g_bytes_len; i++) {{
                unsigned int bv = 0;
                sscanf(hex + 2 * i, "%2x", &bv);
                g_bytes[i] = (uint8_t)bv;
            }}
        }} else if (strncmp(line, "STACK\\t", 6) == 0) {{
            char *p = line + 6;
            while (*p) {{
                while (*p == ' ') p++;
                if (!*p) break;
                if (g_sp >= 256U) die("STACK parser overflow");
                char *end = NULL;
                g_stack[g_sp++] = strtoll(p, &end, 10);
                p = end;
            }}
        }} else if (strncmp(line, "TEMPS\\t", 6) == 0) {{
            char *p = line + 6;
            while (*p) {{
                while (*p == ' ') p++;
                if (!*p) break;
                unsigned int idx = 0; int64_t val = 0; int n = 0;
                if (sscanf(p, "%u:%" SCNd64 "%n", &idx, &val, &n) == 2 && idx < 64) {{
                    g_temps[idx] = val; p += n;
                }} else die("bad TEMPS");
            }}
        }} else if (strncmp(line, "FPTEMPS\\t", 8) == 0) {{
            char *p = line + 8;
            int cnt = 0;
            while (*p) {{
                while (*p == ' ') p++;
                if (!*p) break;
                int64_t off = 0, val = 0; int n = 0;
                if (sscanf(p, "%" SCNd64 ":%" SCNd64 "%n", &off, &val, &n) == 2 && cnt < 32) {{
                    g_fp_temps[cnt].used = 1; g_fp_temps[cnt].off = off; g_fp_temps[cnt].val = val; cnt++;
                    p += n;
                }} else die("bad FPTEMPS");
            }}
        }} else if (strncmp(line, "LITS\\t", 5) == 0) {{
            char *p = line + 5;
            while (*p) {{
                while (*p == ' ') p++;
                if (!*p) break;
                unsigned int idx = 0; int64_t val = 0; int n = 0;
                if (sscanf(p, "%u:%" SCNd64 "%n", &idx, &val, &n) == 2 && idx < 64) {{
                    g_literals[idx] = val; p += n;
                }} else die("bad LITS");
            }}
        }} else if (strncmp(line, "MEM64\\t", 6) == 0) {{
            char *p = line + 6;
            while (*p) {{
                while (*p == ' ') p++;
                if (!*p) break;
                uint64_t addr = 0, val = 0; int n = 0;
                if (sscanf(p, "%" SCNx64 ":%" SCNx64 "%n", &addr, &val, &n) == 2) {{
                    memcpy(mem_ptr(addr, 8), &val, 8); p += n;
                }} else die("bad MEM64");
            }}
        }} else if (strncmp(line, "MEM8\\t", 5) == 0) {{
            char *p = line + 5;
            while (*p) {{
                while (*p == ' ') p++;
                if (!*p) break;
                uint64_t addr = 0; unsigned int val = 0; int n = 0;
                if (sscanf(p, "%" SCNx64 ":%x%n", &addr, &val, &n) == 2) {{
                    *mem_ptr(addr, 1) = (uint8_t)val; p += n;
                }} else die("bad MEM8");
            }}
        }} else if (strncmp(line, "ATCACHE\\t", 8) == 0) {{
            char *p = line + 8;
            while (*p) {{
                while (*p == ' ') p++;
                if (!*p) break;
                unsigned int idx = 0; uint64_t val = 0; int n = 0;
                if (sscanf(p, "%u:%" SCNx64 "%n", &idx, &val, &n) == 2 && idx < 513) {{
                    g_at_cache[idx] = val; p += n;
                }} else die("bad ATCACHE");
            }}
        }} else if (strcmp(line, "END") == 0) {{
            HandlerFn fn = find_handler(cur_handler);
            Oop ret = fn();
            if (!g_has_cont) die("handler did not call terminating intrinsic");
            if (ret != CONT_SENTINEL) die("handler did not return terminating continuation verbatim");

            qsort(g_dirty, g_dirty_cnt, sizeof(DirtyByte), cmp_dirty);
            FpTempSlot active_fp[32];
            int nfp = 0;
            for (int i = 0; i < 32; i++) if (g_fp_temps[i].used) active_fp[nfp++] = g_fp_temps[i];
            qsort(active_fp, (size_t)nfp, sizeof(FpTempSlot), cmp_fptemp);

            fprintf(fout, "RES\\t%s\\t%s\\t%" PRIu64 "\\t", g_cur_case, g_cont_line, g_free_start);
            for (uint32_t i = 0; i < g_sp; i++) fprintf(fout, "%s%" PRId64, i ? "," : "", g_stack[i]);
            fputc('\\t', fout);
            for (int i = 0; i < 32; i++) {{
                fprintf(fout, "%s%" PRId64, i ? "," : "", g_temps[i]);
            }}
            fputc('\\t', fout);
            for (int i = 0; i < nfp; i++) {{
                fprintf(fout, "%s%" PRId64 ":%" PRId64, i ? "," : "", active_fp[i].off, active_fp[i].val);
            }}
            fputc('\\t', fout);
            for (size_t i = 0; i < g_dirty_cnt; i++) {{
                uint8_t cur_val = *mem_ptr(g_dirty[i].addr, 1);
                fprintf(fout, "%s%" PRIx64 ":%02x", i ? "," : "", g_dirty[i].addr, (unsigned int)cur_val);
            }}
            fputc('\\t', fout);
            int first = 1;
            for (int i = 0; i < 513; i++) {{
                if (g_at_cache[i] != 0) {{
                    fprintf(fout, "%s%d:%" PRIx64, first ? "" : ",", i, g_at_cache[i]);
                    first = 0;
                }}
            }}
            fprintf(fout, "\\t%s\\n", g_trace_buf);
        }}
    }}
    fclose(fin);
    fclose(fout);
    free(g_new_mem); free(g_old_mem); free(g_perm_mem); free(g_at_cache);
    return 0;
}}
'''


# =========================================================================
# Smalltalk Simulator Runner Script
# =========================================================================

SMALLTALK_RUNNER = r'''
| args repoRoot casesPath outPath skipLoad loadTonelFile parseHex64 formatHex16 formatCont formatTrace |
args := CommandLineArguments new commandLineArguments.
repoRoot := (args at: args size - 3) asFileReference.
casesPath := args at: args size - 2.
outPath := args at: args size - 1.
skipLoad := (args at: args size) = '1'.

loadTonelFile := [ :fileRef |
    | defs loader |
    fileRef exists ifFalse: [ self error: 'Missing Tonel file: ' , fileRef fullName ].
    defs := fileRef readStreamDo: [ :rs | TonelParser parseStream: rs ].
    loader := MCPackageLoader new.
    defs do: [ :def | loader addDefinition: def ].
    loader load.
    defs do: [ :def |
        def isClassDefinition ifTrue: [
            | cls |
            cls := Smalltalk globals at: def className ifAbsent: [ nil ].
            (cls notNil and: [ cls class includesSelector: #initialize ]) ifTrue: [
                cls initialize ] ] ] ].

parseHex64 := [ :str | Integer readFrom: str asUppercase base: 16 ].

formatHex16 := [ :u64Val |
    | s |
    s := u64Val printStringBase: 16.
    s := s asLowercase.
    [ s size < 16 ] whileTrue: [ s := '0' , s ].
    '0x' , s ].

formatCont := [ :cont |
    | k a |
    k := cont kind asString.
    a := cont arguments.
    k = 'coldFloatBox'
        ifTrue: [ 'coldFloatBox(' , (formatHex16 value: ((Smalltalk globals at: #LLVMIRFloatBits) bitsFromDouble: a first)) , ')' ]
        ifFalse: [
            String streamContents: [ :ws |
                ws nextPutAll: k; nextPut: $(.
                a do: [ :el | ws nextPutAll: el asString ] separatedBy: [ ws nextPut: $, ].
                ws nextPut: $) ] ] ].

formatTrace := [ :trace |
    String streamContents: [ :ws |
        trace do: [ :ev |
            (ev result isKindOf: (Smalltalk globals at: #LLVMIRContinuation))
                ifTrue: [ ws nextPutAll: (formatCont value: ev result) ]
                ifFalse: [
                    ws nextPutAll: ev name; nextPut: $(.
                    ev arguments do: [ :el | ws nextPutAll: el asString ] separatedBy: [ ws nextPut: $, ].
                    ws nextPut: $).
                    ev result ifNotNil: [
                        ws nextPutAll: '->'; nextPutAll: ev result asString ] ] ]
            separatedBy: [ ws nextPut: $; ] ] ].

[
    MCCacheRepository uniqueInstance directory: (FileLocator imageDirectory / 'package-cache') ensureCreateDirectory.
    skipLoad ifFalse: [
        | vmDir |
        vmDir := repoRoot / 'smalltalksrc' / 'VMMaker'.
        #(
            'LLVMIRSpur64Constants.class.st'
            'LLVMIRFloatBits.class.st'
            'LLVMIRContinuation.class.st'
            'LLVMIRTraceEvent.class.st'
            'LLVMIRAtCacheView.class.st'
            'LLVMIRSimulatedMemory.class.st'
            'LLVMIRObjectBuilder.class.st'
            'LLVMIRBytecodes.class.st'
            'LLVMIRCCodeGenerator.class.st'
            'LLVMIRBytecodeSimulator.class.st'
        ) do: [ :fname | loadTonelFile value: (vmDir / fname) ] ].

    outPath asFileReference writeStreamDo: [ :out |
        | lines sim caseId stSel initBytes |
        lines := casesPath asFileReference contents lines.
        lines do: [ :line |
            line isEmpty ifFalse: [
                | parts tag |
                parts := line splitOn: Character tab.
                tag := parts first.
                tag = 'CASE' ifTrue: [
                    caseId := parts second.
                    stSel := parts fourth asSymbol.
                    sim := (Smalltalk globals at: #LLVMIRBytecodeSimulator) new.
                    sim mode: (parts fifth asSymbol).
                    initBytes := Dictionary new ].
                tag = 'SET' ifTrue: [
                    sim receiver: (parts at: 2) asInteger.
                    sim method: (parts at: 3) asInteger header: (parts at: 4) asInteger.
                    sim immSlot: (parts at: 5) asInteger.
                    sim immI32: (parts at: 6) asInteger.
                    sim immI321: (parts at: 7) asInteger.
                    sim frameHasContext: ((parts at: 8) asInteger = 1).
                    sim frameContext: (parts at: 9) asInteger.
                    sim hiddenRootsObj: (parts at: 10) asInteger.
                    sim freeStart: (parts at: 11) asInteger.
                    sim scavengeThreshold: (parts at: 12) asInteger.
                    sim pointHeader: (parts at: 13) asInteger ].
                tag = 'BYTES' ifTrue: [
                    | hex ba |
                    hex := parts size >= 2 ifTrue: [ parts second ] ifFalse: [ '' ].
                    ba := ByteArray new: hex size // 2.
                    1 to: ba size do: [ :i |
                        ba at: i put: (parseHex64 value: (hex copyFrom: i * 2 - 1 to: i * 2)) ].
                    sim bytecodeBytes: ba ].
                tag = 'STACK' ifTrue: [
                    (parts size >= 2 and: [ parts second notEmpty ]) ifTrue: [
                        (parts second substrings) do: [ :tok | sim push: tok asInteger ] ] ].
                tag = 'TEMPS' ifTrue: [
                    (parts size >= 2 and: [ parts second notEmpty ]) ifTrue: [
                        (parts second substrings) do: [ :tok |
                            | kv |
                            kv := tok splitOn: $:.
                            sim temps at: kv first asInteger + 1 put: kv second asInteger ] ] ].
                tag = 'FPTEMPS' ifTrue: [
                    (parts size >= 2 and: [ parts second notEmpty ]) ifTrue: [
                        (parts second substrings) do: [ :tok |
                            | kv |
                            kv := tok splitOn: $:.
                            sim fpTemps at: kv first asInteger put: kv second asInteger ] ] ].
                tag = 'LITS' ifTrue: [
                    (parts size >= 2 and: [ parts second notEmpty ]) ifTrue: [
                        | lits |
                        lits := Array new: 64 withAll: 0.
                        (parts second substrings) do: [ :tok |
                            | kv |
                            kv := tok splitOn: $:.
                            lits at: kv first asInteger + 1 put: kv second asInteger ].
                        sim literals: lits ] ].
                tag = 'MEM64' ifTrue: [
                    (parts size >= 2 and: [ parts second notEmpty ]) ifTrue: [
                        (parts second substrings) do: [ :tok |
                            | kv addr v |
                            kv := tok splitOn: $:.
                            addr := parseHex64 value: kv first.
                            v := parseHex64 value: kv second.
                            sim memory stq: addr off: 0 val: v.
                            0 to: 7 do: [ :bi | initBytes at: addr + bi put: ((v bitShift: (bi * -8)) bitAnd: 16rFF) ] ] ] ].
                tag = 'MEM8' ifTrue: [
                    (parts size >= 2 and: [ parts second notEmpty ]) ifTrue: [
                        (parts second substrings) do: [ :tok |
                            | kv addr v |
                            kv := tok splitOn: $:.
                            addr := parseHex64 value: kv first.
                            v := (parseHex64 value: kv second) bitAnd: 16rFF.
                            sim memory stb: addr off: 0 val: v.
                            initBytes at: addr put: v ] ] ].
                tag = 'ATCACHE' ifTrue: [
                    (parts size >= 2 and: [ parts second notEmpty ]) ifTrue: [
                        (parts second substrings) do: [ :tok |
                            | kv |
                            kv := tok splitOn: $:.
                            sim atCache at: kv first asInteger + 1 put: (parseHex64 value: kv second) ] ] ].
                tag = 'END' ifTrue: [
                    | cont writtenAddrs dirtySorted fpSorted first |
                    [ cont := sim runHandler: stSel ] on: Error do: [ :caseEx |
                        self error: 'Case [' , caseId , '] (' , stSel asString , '): ' , caseEx description ].
                    "Read actual bytes back from LLVMIRSimulatedMemory (never trusting trace args)
                     for every written address AND verify all initialized bytes that changed."
                    writtenAddrs := Set new.
                    sim trace do: [ :ev |
                        ev name = 'vm_mem_stq' ifTrue: [
                            | addr |
                            addr := ev arguments first + ev arguments second.
                            0 to: 7 do: [ :bi | writtenAddrs add: addr + bi ] ].
                        ev name = 'vm_mem_stb' ifTrue: [
                            writtenAddrs add: ev arguments first + ev arguments second ] ].
                    initBytes keysAndValuesDo: [ :addr :origByte |
                        (sim memory ldbu: addr off: 0) ~= origByte ifTrue: [
                            writtenAddrs add: addr ] ].
                    out nextPutAll: 'RES'; tab; nextPutAll: caseId; tab;
                        nextPutAll: (formatCont value: cont); tab;
                        nextPutAll: sim freeStart asString; tab.
                    sim stack do: [ :v | out nextPutAll: v asString ] separatedBy: [ out nextPut: $, ].
                    out tab.
                    1 to: 32 do: [ :i |
                        i > 1 ifTrue: [ out nextPut: $, ].
                        out nextPutAll: (sim temps at: i) asString ].
                    out tab.
                    fpSorted := sim fpTemps keys asSortedCollection.
                    fpSorted do: [ :k |
                        out nextPutAll: k asString; nextPut: $:; nextPutAll: (sim fpTemps at: k) asString ]
                        separatedBy: [ out nextPut: $, ].
                    out tab.
                    dirtySorted := writtenAddrs asSortedCollection.
                    dirtySorted do: [ :addr |
                        | bv hs |
                        bv := sim memory ldbu: addr off: 0.
                        hs := (bv printStringBase: 16) asLowercase.
                        hs size < 2 ifTrue: [ hs := '0' , hs ].
                        out nextPutAll: (addr printStringBase: 16) asLowercase; nextPut: $:; nextPutAll: hs ]
                        separatedBy: [ out nextPut: $, ].
                    out tab.
                    first := true.
                    1 to: 513 do: [ :i |
                        (sim atCache at: i) ~= 0 ifTrue: [
                            first ifFalse: [ out nextPut: $, ].
                            first := false.
                            out nextPutAll: (i - 1) asString; nextPut: $:; nextPutAll: ((sim atCache at: i) printStringBase: 16) asLowercase ] ].
                    out tab; nextPutAll: (formatTrace value: sim trace); lf ] ] ] ].
    Stdio stdout nextPutAll: 'Smalltalk simulator differential run complete -> ' , outPath; lf; flush
] on: Error do: [ :ex |
    Stdio stderr nextPutAll: 'SIM_DIFF_ST_ERROR: ' , ex description; lf; flush.
    Smalltalk exit: 1 ].

Smalltalk exit: 0
'''


# =========================================================================
# Result Parsing, NaN-Aware Comparison, & Design Invariant 3 Check
# =========================================================================

@dataclass
class CaseResult:
    case_id: str
    cont: str
    free_start: str
    stack: str
    temps: str
    fp_temps: str
    dirty_mem: str
    at_cache: str
    trace: str


def parse_results(path: pathlib.Path) -> Dict[str, CaseResult]:
    out: Dict[str, CaseResult] = {}
    for raw in path.read_text(encoding="utf-8").splitlines():
        if not raw.startswith("RES\t"):
            continue
        parts = raw.split("\t")
        assert len(parts) == 10, f"Malformed RES line ({len(parts)} fields): {raw[:120]}"
        res = CaseResult(*parts[1:])
        assert res.case_id not in out, f"Duplicate case_id in results: {res.case_id}"
        out[res.case_id] = res
    return out


_COLD_FLOAT_RE = re.compile(r"^coldFloatBox\(0x([0-9a-f]{16})\)$")


def _is_nan_u64(bits: int) -> bool:
    return ((bits >> 52) & 0x7FF) == 0x7FF and (bits & 0xFFFFFFFFFFFFF) != 0


def _canon_cont(s: str, normalize_nan: bool = False) -> str:
    if normalize_nan:
        m = _COLD_FLOAT_RE.match(s)
        if m and _is_nan_u64(int(m.group(1), 16)):
            return "coldFloatBox(NaN)"
    return s


def _canon_trace(trace_str: str, normalize_nan: bool = False) -> str:
    if not normalize_nan or "coldFloatBox(0x" not in trace_str:
        return trace_str
    return ";".join(_canon_cont(ev, normalize_nan=True) for ev in trace_str.split(";"))


MUTATING_EVENTS = {
    "vm_stack_push", "vm_stack_pop", "vm_stack_drop", "vm_stack_drop_dyn",
    "vm_stack_replace_top", "vm_mem_stq", "vm_mem_stb",
    "vm_set_temp", "vm_set_temp_dyn", "vm_set_temp_fp_off",
}
COLD_KINDS = {
    "coldGeneric", "coldArithMixed", "coldFloatBox",
    "coldMarryThisContext", "coldMarryForClosure", "coldContextIvar",
}
SEND_KINDS = {"sendSelector", "sendSuper", "sendClosureValue", "sendPic", "sendPicSpecial"}


def check_invariant3(case: SimCase, res: CaseResult) -> Optional[str]:
    """Single source of truth for Design Invariant 3 over trace."""
    events = [e for e in res.trace.split(";") if e]
    if not events:
        return "empty trace"
    cont_kind = res.cont.split("(", 1)[0]
    muts = []
    for ev in events[:-1]:
        name = ev.split("(", 1)[0]
        if name in MUTATING_EVENTS:
            muts.append(ev)
        elif name == "vm_alloc_eden_try" and not ev.endswith("->0"):
            muts.append(ev)
    if cont_kind in COLD_KINDS:
        if cont_kind == "coldFloatBox":
            if muts != ["vm_stack_drop(2)"]:
                return f"Invariant 3 violation before coldFloatBox: mutations={muts}"
        elif muts:
            return f"Invariant 3 violation before {cont_kind}: mutations={muts}"
    elif cont_kind in SEND_KINDS:
        if case.c_name in ("bc_fused_push_rcvr_send_pic_0", "bc_fused_push_temp_send_pic_0"):
            if len(muts) != 1 or not muts[0].startswith("vm_stack_push("):
                return f"Invariant 3 violation in {case.c_name}: mutations={muts}"
        elif muts:
            return f"Invariant 3 violation before {cont_kind}: mutations={muts}"
    return None


def compare_pair(
    cases: List[SimCase],
    lhs_label: str,
    lhs: Dict[str, CaseResult],
    rhs_label: str,
    rhs: Dict[str, CaseResult],
    normalize_nan: bool = False,
) -> List[str]:
    errors: List[str] = []
    for c in cases:
        if c.case_id not in lhs:
            errors.append(f"[{c.case_id}] missing from {lhs_label}")
            continue
        if c.case_id not in rhs:
            errors.append(f"[{c.case_id}] missing from {rhs_label}")
            continue
        a, b = lhs[c.case_id], rhs[c.case_id]
        diffs = []
        if _canon_cont(a.cont, normalize_nan) != _canon_cont(b.cont, normalize_nan):
            diffs.append(f"cont: {lhs_label}={a.cont} vs {rhs_label}={b.cont}")
        if a.free_start != b.free_start:
            diffs.append(f"freeStart: {lhs_label}={a.free_start} vs {rhs_label}={b.free_start}")
        if a.stack != b.stack:
            diffs.append(f"stack: {lhs_label}=[{a.stack}] vs {rhs_label}=[{b.stack}]")
        if a.temps != b.temps:
            diffs.append(f"temps: {lhs_label}=[{a.temps}] vs {rhs_label}=[{b.temps}]")
        if a.fp_temps != b.fp_temps:
            diffs.append(f"fpTemps: {lhs_label}=[{a.fp_temps}] vs {rhs_label}=[{b.fp_temps}]")
        if a.dirty_mem != b.dirty_mem:
            diffs.append(f"dirtyMem: {lhs_label}=[{a.dirty_mem}] vs {rhs_label}=[{b.dirty_mem}]")
        if a.at_cache != b.at_cache:
            diffs.append(f"atCache: {lhs_label}=[{a.at_cache}] vs {rhs_label}=[{b.at_cache}]")
        if _canon_trace(a.trace, normalize_nan) != _canon_trace(b.trace, normalize_nan):
            diffs.append(f"trace:\n    {lhs_label}: {a.trace}\n    {rhs_label}: {b.trace}")
        if diffs:
            errors.append(f"[{c.case_id} ({c.c_name})]\n  " + "\n  ".join(diffs))
        inv_err = check_invariant3(c, a)
        if inv_err:
            errors.append(f"[{c.case_id} ({c.c_name})] {lhs_label} {inv_err}")
        inv_err2 = check_invariant3(c, b)
        if inv_err2:
            errors.append(f"[{c.case_id} ({c.c_name})] {rhs_label} {inv_err2}")
    return errors


# =========================================================================
# Compilation, Execution & CLI
# =========================================================================

def find_default_tool(cands: Sequence[str], env_key: Optional[str] = None) -> Optional[str]:
    if env_key and os.environ.get(env_key):
        p = os.environ[env_key]
        if os.path.exists(p):
            return p
    for c in cands:
        if os.path.sep in c:
            if os.path.exists(c):
                return c
        else:
            r = shutil.which(c)
            if r:
                return r
    return None


def compile_and_run_c(
    clang_bin: str,
    repo_root: pathlib.Path,
    bytecodes_c: pathlib.Path,
    mock_c: pathlib.Path,
    cases_file: pathlib.Path,
    work_dir: pathlib.Path,
    tag: str,
    bc_cflags: List[str],
    mock_cflags: List[str],
    ldflags: List[str],
) -> pathlib.Path:
    inc_dir = repo_root / "src/llvmir/include"
    bc_obj = work_dir / f"bytecodes_{tag}.o"
    mock_obj = work_dir / f"mock_{tag}.o"
    exe = work_dir / f"sim_diff_{tag}"
    out_file = work_dir / f"c_{tag}_out.txt"

    subprocess.run(
        [clang_bin, *bc_cflags, "-Wall", "-Wextra", "-Werror", "-I", str(inc_dir), "-c", str(bytecodes_c), "-o", str(bc_obj)],
        check=True,
    )
    subprocess.run(
        [clang_bin, *mock_cflags, "-Wall", "-Wextra", "-Werror", "-I", str(inc_dir), "-c", str(mock_c), "-o", str(mock_obj)],
        check=True,
    )
    subprocess.run([clang_bin, *ldflags, str(bc_obj), str(mock_obj), "-o", str(exe)], check=True)
    run_env = os.environ.copy()
    if any("address" in f for f in ldflags):
        run_env["ASAN_OPTIONS"] = "detect_leaks=0"
    subprocess.run([str(exe), str(cases_file), str(out_file)], check=True, timeout=60, env=run_env)
    return out_file


def run_smalltalk_sim(
    vm_bin: str,
    image_path: pathlib.Path,
    repo_root: pathlib.Path,
    cases_file: pathlib.Path,
    work_dir: pathlib.Path,
) -> pathlib.Path:
    img_dir = image_path.parent.resolve()
    img_stem = image_path.stem
    st_work = work_dir / "st_img"
    st_work.mkdir(parents=True, exist_ok=True)
    shutil.copy2(img_dir / f"{img_stem}.image", st_work / "VMMaker.image")
    changes = img_dir / f"{img_stem}.changes"
    if changes.exists():
        shutil.copy2(changes, st_work / "VMMaker.changes")
    for src_f in img_dir.glob("*.sources"):
        os.symlink(src_f, st_work / src_f.name)

    st_script = work_dir / "run_sim_diff.st"
    st_script.write_text(SMALLTALK_RUNNER, encoding="utf-8")
    out_file = work_dir / "st_out.txt"

    subprocess.run(
        [
            vm_bin, "--headless", str(st_work / "VMMaker.image"),
            "--no-default-preferences", "st", "--quit", str(st_script),
            str(repo_root), str(cases_file), str(out_file), "0",
        ],
        check=True,
        timeout=300,
    )
    return out_file


def main() -> int:
    repo_root = pathlib.Path(__file__).resolve().parents[3]
    ap = argparse.ArgumentParser(description="C-vs-Smalltalk Simulator Differential Harness (126 bc_* handlers)")
    ap.add_argument("--seed", type=int, default=1337, help="PRNG seed for randomized edge cases")
    ap.add_argument("--rand-cases", type=int, default=150, help="Number of randomized edge cases")
    ap.add_argument("--bytecodes-c", default=str(repo_root / "src/llvmir/src/bytecodes.c"), help="Path to bytecodes.c")
    ap.add_argument("--clang", default=None, help="Clang executable")
    ap.add_argument("--vm", default=None, help="Pharo headless VM executable")
    ap.add_argument("--image", default=None, help="VMMaker.image path")
    ap.add_argument("--no-ubsan", action="store_true", help="Skip the -O0 -fsanitize=address,undefined C check")
    ap.add_argument("--normalize-nan", action="store_true", help="Normalize NaN bit patterns across different CPUs")
    ap.add_argument("--dump-cases", default=None, help="Write generated cases file to PATH and exit")
    ap.add_argument("--dump-st-script", default=None, help="Write Smalltalk runner script to PATH")
    ap.add_argument("--cases-file", default=None, help="Use an existing cases file instead of generating")
    ap.add_argument("--st-results", default=None, help="Use pre-computed Smalltalk simulator results file")
    args = ap.parse_args()

    handlers = parse_handlers_from_smalltalk(repo_root)
    cases = build_all_cases(handlers, seed=args.seed, rand_cases=args.rand_cases)

    if args.dump_st_script:
        pathlib.Path(args.dump_st_script).write_text(SMALLTALK_RUNNER, encoding="utf-8")
    if args.dump_cases:
        serialize_cases(cases, pathlib.Path(args.dump_cases))
        print(f"Wrote {len(cases)} differential cases (126/126 handlers) -> {args.dump_cases}")
        return 0

    clang_bin = args.clang or find_default_tool(
        ["clang", "clang-23", "clang-22", "clang-21", "clang-20", "clang-19", "clang-18"],
        env_key="LLVMIR_CLANG",
    )
    if not clang_bin:
        print("ERROR: clang not found; pass --clang or set LLVMIR_CLANG", file=sys.stderr)
        return 1

    vm_bin = args.vm or find_default_tool(
        [
            str(repo_root / "build/build/vmmaker/vm/pharo"),
            str(repo_root / "build/build/vm/pharo"),
        ],
        env_key="LLVMIR_PHARO_VM",
    )
    image_path = args.image or find_default_tool(
        [
            str(repo_root / "build/build/vmmaker/image/VMMaker.image"),
            str(repo_root / "build-wasm/host/vmmaker-image/VMMaker.image"),
        ],
        env_key="LLVMIR_VMMAKER_IMAGE",
    )
    if not args.st_results and (not vm_bin or not image_path):
        print("ERROR: Pharo VM and VMMaker.image required (pass --vm/--image or --st-results)", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="llvmir-sim-diff-") as td:
        work = pathlib.Path(td)
        cases_file = pathlib.Path(args.cases_file) if args.cases_file else (work / "cases.txt")
        if not args.cases_file:
            serialize_cases(cases, cases_file)
        mock_c = work / "mock.c"
        mock_c.write_text(generate_c_mock(handlers), encoding="utf-8")

        bytecodes_c = pathlib.Path(args.bytecodes_c).resolve()
        c_o2_out = compile_and_run_c(
            clang_bin, repo_root, bytecodes_c, mock_c, cases_file, work, "o2",
            bc_cflags=["-O2", "-ffreestanding", "-ffp-contract=off", "-fno-inline-functions", "-fno-stack-protector"],
            mock_cflags=["-O2", "-ffp-contract=off", "-fno-inline-functions"],
            ldflags=[],
        )
        res_o2 = parse_results(c_o2_out)

        res_san: Optional[Dict[str, CaseResult]] = None
        if not args.no_ubsan:
            san_flags = ["-O0", "-ffp-contract=off", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
            c_san_out = compile_and_run_c(
                clang_bin, repo_root, bytecodes_c, mock_c, cases_file, work, "asan_ubsan",
                bc_cflags=["-ffreestanding", *san_flags],
                mock_cflags=san_flags,
                ldflags=["-fsanitize=address,undefined"],
            )
            res_san = parse_results(c_san_out)

        if args.st_results:
            st_out = pathlib.Path(args.st_results)
        else:
            st_out = run_smalltalk_sim(vm_bin, pathlib.Path(image_path), repo_root, cases_file, work)
        res_st = parse_results(st_out)

        all_errors: List[str] = []
        all_errors.extend(compare_pair(cases, "C-O2", res_o2, "Smalltalk", res_st, normalize_nan=args.normalize_nan))
        if res_san is not None:
            all_errors.extend(compare_pair(cases, "C-O2", res_o2, "C-ASan+UBSan", res_san, normalize_nan=args.normalize_nan))

        if all_errors:
            print(f"SIM_C_DIFF FAILED: {len(all_errors)} mismatch(es) across {len(cases)} cases:", file=sys.stderr)
            for err in all_errors[:25]:
                print("  " + err, file=sys.stderr)
            return 1

        covered = len({c.c_name for c in cases})
        san_msg = " + C-ASan+UBSan(-O0)" if res_san is not None else ""
        print(
            f"SIM_C_DIFF PASS: {len(cases)} cases ({covered}/126 handlers + {args.rand_cases} rand seed={args.seed}) "
            f"1-for-1 identical between C-O2{san_msg} and LLVMIRBytecodeSimulator (0 mismatches, Invariant 3 OK)."
        )
        return 0


if __name__ == "__main__":
    sys.exit(main())
