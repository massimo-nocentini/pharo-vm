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
import struct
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
    OFF_POINT_HDR,
    OFF_PRIM_AT,
    OFF_PRIM_ATPUT,
    OFF_PRIM_CLASS,
    OFF_PRIM_FCL,
    OFF_PRIM_FCL_NOCS,
    OFF_PRIM_IDENT,
    OFF_PRIM_IDHASH,
    OFF_PRIM_MKPT,
    OFF_PRIM_NEW,
    OFF_PRIM_NEW_ARG,
    OFF_PRIM_SIZE,
    OFF_AOT_FAST_FLAGS,
    OFF_ASSOC_CI,
    OFF_CLEAN_CL_CI,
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
OFF_AOT_OUT_ENTRY_NOJIT = 296
OFF_AOT_EPOCH_P_NOJIT   = 304
OFF_AOT_ARR_CI_NOJIT    = 320
OFF_AOT_BARR_CI_NOJIT   = 324
OFF_AOT_BSTR_CI_NOJIT   = 328
OFF_AOT_F32_CI_NOJIT    = 336
OFF_AOT_F64_CI_NOJIT    = 340
OFF_AOT_WORD_CI_NOJIT   = 344
OFF_AOT_SEL_FLAGS_NOJIT = 348
OFF_PRIM_BITXOR_NOJIT    = 352
OFF_PRIM_ASFLOAT_NOJIT   = 360
OFF_PRIM_SF_SQRT_NOJIT   = 368
OFF_PRIM_INT_AT_NOJIT    = 376
OFF_PRIM_INT_ATPUT_NOJIT = 384
OFF_AOT_OUT_ENTRY_JIT   = 416
OFF_AOT_EPOCH_P_JIT     = 424
OFF_AOT_ARR_CI_JIT      = 440
OFF_AOT_BARR_CI_JIT     = 444
OFF_AOT_BSTR_CI_JIT     = 448
OFF_AOT_F32_CI_JIT      = 456
OFF_AOT_F64_CI_JIT      = 460
OFF_AOT_WORD_CI_JIT     = 464
OFF_AOT_SEL_FLAGS_JIT   = 468
OFF_PRIM_BITXOR_JIT     = 472
OFF_PRIM_ASFLOAT_JIT    = 480
OFF_PRIM_SF_SQRT_JIT    = 488
OFF_PRIM_INT_AT_JIT     = 496
OFF_PRIM_INT_ATPUT_JIT  = 504

# Maximum bytecode length for non-fast-loop P2 auto pinning (avoids pinning
# large multi-loop / heavily unrolled methods where Pass 2 JIT beats AOT
# dispatch overhead and I-cache footprint).
AOT_PIN_MAX_BC_LEN = 256

# Maximum bytecode length supported by Pass 3 AOT (must be <= LLVMIR_AOT_MAX_BCLEN_CAP (4096U) in spur64_types.h).
AOT_MAX_BC_LEN = 1024

ALLOWED_AOT_TYPES = frozenset((
    "SmallInteger",
    "SmallFloat64",
    "Array",
    "ByteArray",
    "ByteString",
    "Float32Array",
    "Float64Array",
    "WordArray",
))
# M7 whitelisted known-send selectors: selector -> (kind_id, expected_nargs).
# Must stay in exact sync with LLVMIR_KSEL_* enum in src/llvmir/src/runtime_bridge.inc!
KNOWN_SEND_KINDS: Dict[str, Tuple[int, int]] = {
    "byteAt:": (0, 1),
    "basicAt:": (1, 1),
    "basicAt:put:": (2, 2),
    "byteAt:put:": (3, 2),
    "bitXor:": (4, 1),
    "min:": (5, 1),
    "max:": (6, 1),
    "between:and:": (7, 2),
    "sqrt": (8, 0),
    "squared": (9, 0),
    "asFloat": (10, 0),
}


def fnv1a_64(header_oop: int, bc_bytes: List[int]) -> int:
    """Compute FNV-1a 64-bit content hash over (header_oop LE64, bc_len LE32, bc_bytes)."""
    h = 0xCBF29CE484222325
    prime = 0x100000001B3
    mask = 0xFFFFFFFFFFFFFFFF
    for b in header_oop.to_bytes(8, "little"):
        h = ((h ^ b) * prime) & mask
    for b in len(bc_bytes).to_bytes(4, "little"):
        h = ((h ^ b) * prime) & mask
    for b in bc_bytes:
        h = ((h ^ b) * prime) & mask
    return h


HEAP_SPEC_TYPES = (
    "Array",
    "ByteArray",
    "ByteString",
    "Float32Array",
    "Float64Array",
    "WordArray",
)
VEC_ARRAY_TYPES = frozenset(("Float32Array", "Float64Array", "WordArray", "ByteArray"))
VEC_CHUNK_SIZE = 256
SMI61_MIN = -(1 << 60)
SMI61_MAX = (1 << 60) - 1
F64_EXACT_INT_MIN = -(1 << 52)
F64_EXACT_INT_MAX = (1 << 52) - 1
MAX_AOT_SPECIALIZATIONS = 4
ALLOWED_AOT_TARGETS = frozenset(("all", "native", "wasm"))
ALLOWED_AOT_UNROLL = range(1, 33)
ALLOWED_SPEC_KEYS = frozenset(("types", "unroll", "vectorize", "sources"))
_AOT_ID_RE = re.compile(r"^[A-Za-z0-9_]+$")


def parse_known_send_literals(m: dict, num_literals: int) -> Dict[int, Tuple[str, int, int]]:
    """Validate and parse optional M7 known_send_literals: lit_idx -> (sel_name, kind_id, exp_nargs).

    All-or-nothing validation: if any entry is malformed or has a conflicting duplicate
    literal index, emit a warning to stderr and drop the entire field (returning {}).
    """
    raw_ksels = m.get("known_send_literals")
    if raw_ksels is None:
        return {}
    ksel_ok = isinstance(raw_ksels, list)
    parsed_ksels: Dict[int, Tuple[str, int, int]] = {}
    if ksel_ok:
        for item in raw_ksels:
            if (
                isinstance(item, (list, tuple))
                and len(item) == 2
                and not isinstance(item[0], bool)
                and isinstance(item[0], int)
                and 0 <= item[0] < num_literals
                and isinstance(item[1], str)
                and item[1] in KNOWN_SEND_KINDS
            ):
                lidx, sname = item[0], item[1]
                if lidx in parsed_ksels and parsed_ksels[lidx][0] != sname:
                    ksel_ok = False
                    break
                k_id, exp_na = KNOWN_SEND_KINDS[sname]
                parsed_ksels[lidx] = (sname, k_id, exp_na)
            else:
                ksel_ok = False
                break
    if ksel_ok:
        return parsed_ksels
    m_label = m.get("name") or m.get("id") or "<unnamed>"
    print(
        f"WARNING: dropping malformed known_send_literals in {m_label}: {raw_ksels!r}",
        file=sys.stderr,
    )
    return {}


def _parse_uint64_field(raw: object, field_name: str, m_label: str) -> int:
    if isinstance(raw, str):
        s = raw.strip()
        try:
            val = int(s, 16)
        except ValueError as exc:
            raise ValueError(f"Invalid {field_name} {raw!r} in {m_label}") from exc
    elif not isinstance(raw, bool) and isinstance(raw, int):
        val = raw
    else:
        raise ValueError(f"Invalid {field_name} {raw!r} in {m_label}")
    if not (0 <= val <= 0xFFFFFFFFFFFFFFFF):
        raise ValueError(f"{field_name} out of uint64 range ({raw!r}) in {m_label}")
    return val


def validate_profile_entry_schema(m: dict) -> Tuple[Optional[int], bool, List[dict]]:
    """Strictly validate a Pass 3 AOT profile method entry schema.

    Returns (gen_unroll, gen_vectorize, validated_specializations[:MAX_AOT_SPECIALIZATIONS]).
    Raises ValueError on any schema or header/bytecode consistency violation.
    """
    if not isinstance(m, dict):
        raise ValueError(f"Profile method entry must be a dict, got {type(m).__name__}")
    m_label = m.get("name") or m.get("id") or "<unnamed>"

    # 0. Required identity fields: name (non-empty str) and id (^[A-Za-z0-9_]+$)
    if "name" not in m or not isinstance(m["name"], str) or not m["name"].strip():
        raise ValueError(f"Missing or invalid name {m.get('name')!r} in {m_label}")
    if "id" not in m or not isinstance(m["id"], str) or not _AOT_ID_RE.match(m["id"]):
        raise ValueError(f"Missing or invalid id {m.get('id')!r} in {m_label} (must match ^[A-Za-z0-9_]+$)")

    # 1. bytecodes & bc_len: 1 <= len(bc) <= AOT_MAX_BC_LEN, ints 0..255
    if "bytecodes" not in m or not isinstance(m["bytecodes"], list):
        raise ValueError(f"Missing or non-list bytecodes in {m_label}")
    bc = m["bytecodes"]
    bc_len = len(bc)
    if bc_len == 0 or bc_len > AOT_MAX_BC_LEN:
        raise ValueError(
            f"Invalid bytecode length {bc_len} in {m_label} (must be 1..{AOT_MAX_BC_LEN})"
        )
    for idx_b, b in enumerate(bc):
        if isinstance(b, bool) or not isinstance(b, int) or not (0 <= b <= 255):
            raise ValueError(f"Invalid bytecode value {b!r} at index {idx_b} in {m_label}")
    if "bc_len" in m:
        raw_bclen = m["bc_len"]
        if isinstance(raw_bclen, bool) or not isinstance(raw_bclen, int) or raw_bclen != bc_len:
            raise ValueError(f"Inconsistent bc_len {raw_bclen!r} (expected {bc_len}) in {m_label}")

    # 2. header_oop & consistency with num_args, num_temps, num_literals, bc_start, fnv1a_64
    if "header_oop" not in m:
        raise ValueError(f"Missing header_oop in {m_label}")
    header_oop = _parse_uint64_field(m["header_oop"], "header_oop", m_label)
    if (header_oop & 7) != 1 or (header_oop >> 63) != 1 or (header_oop & 0x80000) != 0:
        raise ValueError(
            f"Invalid Spur64 pure SistaV1 header_oop {m['header_oop']!r} in {m_label} "
            f"(need Smi tag=1, signFlag=1, hasPrim=0)"
        )
    exp_num_args = (header_oop >> 27) & 0xF
    exp_num_temps = (header_oop >> 21) & 0x3F
    exp_num_lits = (header_oop >> 3) & 0x7FFF
    exp_bc_start = (header_oop & 0x3FFF8) + 16

    if "num_args" in m:
        na = m["num_args"]
        if isinstance(na, bool) or not isinstance(na, int) or na != exp_num_args:
            raise ValueError(f"Inconsistent num_args {na!r} (header_oop has {exp_num_args}) in {m_label}")
    num_args = exp_num_args
    if "num_temps" in m:
        nt = m["num_temps"]
        if isinstance(nt, bool) or not isinstance(nt, int) or nt != exp_num_temps:
            raise ValueError(f"Inconsistent num_temps {nt!r} (header_oop has {exp_num_temps}) in {m_label}")
    if "num_literals" in m:
        nl = m["num_literals"]
        if isinstance(nl, bool) or not isinstance(nl, int) or nl != exp_num_lits:
            raise ValueError(f"Inconsistent num_literals {nl!r} (header_oop has {exp_num_lits}) in {m_label}")
    if "bc_start" in m:
        bs = m["bc_start"]
        if isinstance(bs, bool) or not isinstance(bs, int) or bs != exp_bc_start:
            raise ValueError(f"Inconsistent bc_start {bs!r} (header_oop has {exp_bc_start}) in {m_label}")
    if "fnv1a_64" not in m:
        raise ValueError(f"Missing fnv1a_64 in {m_label}")
    h64 = _parse_uint64_field(m["fnv1a_64"], "fnv1a_64", m_label)
    exp_h64 = fnv1a_64(header_oop, bc)
    if h64 != exp_h64:
        raise ValueError(
            f"Inconsistent fnv1a_64 {m['fnv1a_64']!r} (expected 0x{exp_h64:016x}) in {m_label}"
        )

    # 3. aot_target (if present): must be str in ("all", "native", "wasm"), never None/int/bool
    if "aot_target" in m:
        m_tgt = m["aot_target"]
        if not isinstance(m_tgt, str) or m_tgt not in ALLOWED_AOT_TARGETS:
            raise ValueError(f"Invalid aot_target {m_tgt!r} for method {m_label}")

    # 4. aot_unroll (if present): strict non-bool int in ALLOWED_AOT_UNROLL (1..32)
    gen_unroll: Optional[int] = None
    if "aot_unroll" in m:
        gen_unroll = m["aot_unroll"]
        if isinstance(gen_unroll, bool) or not isinstance(gen_unroll, int) or gen_unroll not in ALLOWED_AOT_UNROLL:
            raise ValueError(f"Invalid aot_unroll {gen_unroll!r} in {m_label}")

    # 5. aot_vectorize (if present): strict bool (NOT int 1, NOT str "true"/"false")
    gen_vectorize = False
    if "aot_vectorize" in m:
        raw_vec = m["aot_vectorize"]
        if not isinstance(raw_vec, bool):
            raise ValueError(f"Invalid aot_vectorize {raw_vec!r} in {m_label} (must be bool)")
        gen_vectorize = raw_vec

    # 6. specializations (if present): list of dicts with strict keys, non-empty types, strict arg keys & types
    validated_specs: List[dict] = []
    if "specializations" in m:
        raw_specs = m["specializations"]
        if not isinstance(raw_specs, list):
            raise ValueError(f"Invalid specializations {raw_specs!r} in {m_label} (must be list)")
        for sp_idx, sp in enumerate(raw_specs):
            if not isinstance(sp, dict):
                raise ValueError(f"Invalid specialization[{sp_idx}] {sp!r} in {m_label} (must be dict)")
            extra_keys = set(sp.keys()) - ALLOWED_SPEC_KEYS
            if extra_keys:
                raise ValueError(
                    f"Unknown keys {sorted(extra_keys)} in specialization[{sp_idx}] of {m_label}"
                )
            if "types" not in sp or not isinstance(sp["types"], dict) or not sp["types"]:
                raise ValueError(
                    f"specialization[{sp_idx}] must have non-empty dict 'types' in {m_label}"
                )
            for k, v in sp["types"].items():
                if not isinstance(k, str):
                    raise ValueError(f"Invalid specialization key {k!r} in {m_label} (must be str)")
                if not isinstance(v, str) or v not in ALLOWED_AOT_TYPES:
                    raise ValueError(f"Invalid specialization type {v!r} in {m_label}")
                if k != "self":
                    if not (k.isascii() and k.isdigit() and k == str(int(k))):
                        raise ValueError(
                            f"Invalid specialization arg index {k!r} in {m_label} "
                            f"(must be canonical ASCII decimal integer)"
                        )
                    ai = int(k)
                    if ai < 0 or ai >= num_args:
                        raise ValueError(
                            f"Invalid specialization arg index {k!r} in {m_label} (num_args={num_args})"
                        )
            if "unroll" in sp:
                sp_u = sp["unroll"]
                if isinstance(sp_u, bool) or not isinstance(sp_u, int) or sp_u not in ALLOWED_AOT_UNROLL:
                    raise ValueError(f"Invalid specialization unroll {sp_u!r} in {m_label}")
            if "vectorize" in sp:
                sp_v = sp["vectorize"]
                if not isinstance(sp_v, bool):
                    raise ValueError(
                        f"Invalid specialization vectorize {sp_v!r} in {m_label} (must be bool)"
                    )
            if "sources" in sp:
                sp_s = sp["sources"]
                if not isinstance(sp_s, list) or not all(isinstance(x, str) for x in sp_s):
                    raise ValueError(
                        f"Invalid specialization sources {sp_s!r} in {m_label} (must be list of str)"
                    )
            validated_specs.append(sp)

    if len(validated_specs) > MAX_AOT_SPECIALIZATIONS:
        validated_specs = validated_specs[:MAX_AOT_SPECIALIZATIONS]

    return gen_unroll, gen_vectorize, validated_specs

# Impossible Spur64 Oop tags (valid Spur64 tags are ONLY 0=ptr, 1=Smi, 2=Char, 4=SFloat)
AOT_BAILOUT_SENTINEL = 7
AOT_DECLINE_SENTINEL = 15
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
        'target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"\n'
        'target triple = "aarch64-unknown-linux-gnu"'
    ),
    ("aarch64", "darwin"): (
        'target datalayout = "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-n32:64-S128-Fn32"\n'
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


def emit_needs_write_barrier_ir(
    dst_lines: List[str],
    tg: TempGen,
    load_vm_fn,
    r_v: str,
    h_v: str,
    v_v: str,
    cur_lbl: str,
    dst: Optional[str] = None,
) -> Tuple[str, str]:
    """Emit Spur64 write-barrier check (returns 1 iff old->young unremembered OR perm-space)."""
    smask = load_vm_fn("i64", OFF_SPACE_MASK)
    omask = load_vm_fn("i64", OFF_OLD_MASK)
    pstart = load_vm_fn("i64", OFF_PERM_START)
    ra = tg.next("wbra")
    rold = tg.next("wbrold")
    rperm = tg.next("wbrp")
    chk_slow = tg.next("wbcs")
    l_slow = tg.label("wbs")
    l_dn = tg.label("wbd")
    dst_lines.extend([
        f"  {ra} = and i64 {r_v}, {smask}",
        f"  {rold} = icmp eq i64 {ra}, {omask}",
        f"  {rperm} = icmp uge i64 {r_v}, {pstart}",
        f"  {chk_slow} = or i1 {rold}, {rperm}",
        f"  br i1 {chk_slow}, label %{l_slow}, label %{l_dn}, !prof !1",
        f"{l_slow}:",
    ])
    nmask = load_vm_fn("i64", OFF_NEW_MASK)
    nstart = load_vm_fn("i64", OFF_NEW_START)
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
    res = dst or tg.next("wbr")
    dst_lines.extend([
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
        f"  {res} = phi i32 [ 0, %{cur_lbl} ], [ {sres}, %{l_slow} ]",
    ])
    return res, l_dn


def emit_sfloat_decode_ir(dst_lines: List[str], tg: TempGen, oop_v: str) -> str:
    """Decode tagged Spur64 SmallFloat64 Oop into IEEE-754 double."""
    rot0 = tg.next("sfrot0")
    gt1 = tg.next("sfgt1")
    addv = tg.next("sfadd")
    rot1 = tg.next("sfrot1")
    shl63 = tg.next("sfshl")
    shr1 = tg.next("sfshr")
    bits = tg.next("sfbits")
    dbl = tg.next("sfdbl")
    dst_lines.extend([
        f"  {rot0} = lshr i64 {oop_v}, 3",
        f"  {gt1} = icmp ugt i64 {rot0}, 1",
        f"  {addv} = add i64 {rot0}, 8070450532247928832",
        f"  {rot1} = select i1 {gt1}, i64 {addv}, i64 {rot0}",
        f"  {shl63} = shl i64 {rot1}, 63",
        f"  {shr1} = lshr i64 {rot1}, 1",
        f"  {bits} = or i64 {shl63}, {shr1}",
        f"  {dbl} = bitcast i64 {bits} to double",
    ])
    return dbl


def emit_sfloat_encode_ir(
    dst_lines: List[str], tg: TempGen, dbl_v: str, ok_lbl: str, fail_lbl: str
) -> Tuple[str, str, str]:
    """Encode IEEE-754 double into tagged Spur64 SmallFloat64 Oop, branching to fail_lbl on out-of-range."""
    bits = tg.next("sfeb")
    shl1 = tg.next("sfes1")
    shr63 = tg.next("sfes63")
    rot = tg.next("sferot")
    subv = tg.next("sfesub")
    subm2 = tg.next("sfem2")
    in_rng = tg.next("sferng")
    l_fast = tg.label("sfef")
    l_chkz = tg.label("sfez_c")
    l_zero = tg.label("sfez_ok")
    is_z = tg.next("sfez")
    fsh = tg.next("sfefsh")
    foop = tg.next("sfefo")
    zsh = tg.next("sfezsh")
    zoop = tg.next("sfezo")
    res = tg.next("sfeoop")
    dst_lines.extend([
        f"  {bits} = bitcast double {dbl_v} to i64",
        f"  {shl1} = shl i64 {bits}, 1",
        f"  {shr63} = lshr i64 {bits}, 63",
        f"  {rot} = or i64 {shl1}, {shr63}",
        f"  {subv} = sub i64 {rot}, 8070450532247928832",
        f"  {subm2} = sub i64 {subv}, 2",
        f"  {in_rng} = icmp ult i64 {subm2}, 2305843009213693950",
        f"  br i1 {in_rng}, label %{l_fast}, label %{l_chkz}, !prof !0",
        f"{l_fast}:",
        f"  {fsh} = shl i64 {subv}, 3",
        f"  {foop} = or i64 {fsh}, 4",
        f"  br label %{ok_lbl}",
        f"{l_chkz}:",
        f"  {is_z} = icmp ule i64 {rot}, 1",
        f"  br i1 {is_z}, label %{l_zero}, label %{fail_lbl}, !prof !1",
        f"{l_zero}:",
        f"  {zsh} = shl i64 {rot}, 3",
        f"  {zoop} = or i64 {zsh}, 4",
        f"  br label %{ok_lbl}",
        f"{ok_lbl}:",
        f"  {res} = phi i64 [ {foop}, %{l_fast} ], [ {zoop}, %{l_zero} ]",
    ])
    return res, l_fast, l_zero


def decode_normal_lit_send(ins: "DecodedInsn") -> Optional[Tuple[int, int]]:
    """If `ins` is a normal literal send (ops 128..175 or 234), return (lit_idx, nargs); else None."""
    op = ins.op
    if 128 <= op <= 143:
        return (op - 128, 0)
    if 144 <= op <= 159:
        return (op - 144, 1)
    if 160 <= op <= 175:
        return (op - 160, 2)
    if op == 234:
        b = ins.raw_bytes[-1]
        lit_idx = (b >> 3) + ((ins.ext_a << 5) if ins.has_ext_a else 0)
        nargs = (b & 7) + ((ins.ext_b << 3) if ins.has_ext_b else 0)
        return (lit_idx, nargs)
    return None


def known_send_compatible_with_types(
    kind_id: int, r_t: Optional[str], arg_ts: List[Optional[str]]
) -> bool:
    """True iff Layer B template `kind_id` can succeed given static operand types in a specialized variant."""
    if kind_id == 0:  # byteAt:
        return r_t in (None, "ByteString", "ByteArray") and arg_ts[0] in (None, "SmallInteger")
    if kind_id == 1:  # basicAt:
        return r_t in (None, "ByteString", "ByteArray", "WordArray", "Array") and arg_ts[0] in (None, "SmallInteger")
    if kind_id == 2:  # basicAt:put:
        if r_t not in (None, "ByteString", "ByteArray", "WordArray", "Array"):
            return False
        if arg_ts[0] not in (None, "SmallInteger"):
            return False
        if r_t in ("ByteString", "ByteArray", "WordArray") and arg_ts[1] not in (None, "SmallInteger"):
            return False
        return True
    if kind_id == 3:  # byteAt:put:
        return (
            r_t in (None, "ByteString", "ByteArray")
            and arg_ts[0] in (None, "SmallInteger")
            and arg_ts[1] in (None, "SmallInteger")
        )
    if kind_id == 4:  # bitXor:
        return r_t in (None, "SmallInteger") and arg_ts[0] in (None, "SmallInteger")
    if kind_id in (5, 6):  # min:, max:
        a_t = arg_ts[0]
        smi_ok = r_t in (None, "SmallInteger") and a_t in (None, "SmallInteger")
        sf_ok = r_t in (None, "SmallFloat64") and a_t in (None, "SmallFloat64")
        return smi_ok or sf_ok
    if kind_id == 7:  # between:and:
        return (
            r_t in (None, "SmallInteger")
            and arg_ts[0] in (None, "SmallInteger")
            and arg_ts[1] in (None, "SmallInteger")
        )
    if kind_id == 8:  # sqrt
        return r_t in (None, "SmallFloat64")
    if kind_id == 9:  # squared
        return r_t in (None, "SmallInteger", "SmallFloat64")
    if kind_id == 10:  # asFloat
        return r_t in (None, "SmallInteger")
    return False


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
            if ins.has_ext_b and ins.ext_b < 0:
                raise ValueError(f"Negative extB ({ins.ext_b}) on ext send op {op} at pc {cur}")
            if op == 234 and ins.has_ext_b and ins.ext_b > 31:
                raise ValueError(f"extB ({ins.ext_b}) out of range 0..31 on ext send op 234 at pc {cur}")
            if op == 235 and ins.has_ext_b and ins.ext_b >= 64:
                raise ValueError(f"Unsupported directedSuperclassSend (extB={ins.ext_b}) at pc {cur}")
            b = ins.raw_bytes[-1]
            na = (b & 7) + ((ins.ext_b << 3) if ins.has_ext_b else 0)
            if d < na + 1:
                raise ValueError(f"Stack underflow on ext send op {op} (depth={d}, nargs={na}) at pc {cur}")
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
    use_jit = with_jit and not is_wasm
    nw = "" if is_wasm else " nounwind"
    off_aot_epoch = OFF_AOT_EPOCH_P_JIT if use_jit else OFF_AOT_EPOCH_P_NOJIT
    off_prim_bitxor = OFF_PRIM_BITXOR_JIT if use_jit else OFF_PRIM_BITXOR_NOJIT
    off_prim_asfloat = OFF_PRIM_ASFLOAT_JIT if use_jit else OFF_PRIM_ASFLOAT_NOJIT
    off_prim_sf_sqrt = OFF_PRIM_SF_SQRT_JIT if use_jit else OFF_PRIM_SF_SQRT_NOJIT
    off_prim_int_at = OFF_PRIM_INT_AT_JIT if use_jit else OFF_PRIM_INT_AT_NOJIT
    off_prim_int_atput = OFF_PRIM_INT_ATPUT_JIT if use_jit else OFF_PRIM_INT_ATPUT_NOJIT
    out: List[str] = []

    def emit_load_vm(tg: TempGen, ty: str, off: int, dst: Optional[str] = None) -> str:
        p = tg.next("vmp")
        r = dst or tg.next("vmv")
        align = 4 if ty == "i32" else 8
        out.append(f"  {p} = getelementptr inbounds i8, ptr %vm, i64 {off}")
        out.append(f"  {r} = load {ty}, ptr {p}, align {align}")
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

; Mixed arithmetic / float comparison cold helper:
; 1. Non-numeric operands (Point>>+, Rectangle>>=, ByteString>>=, Character>>=, 1 = nil,
;    LargeInt * SmallInt, etc.; excluding forwarders) dispatch directly via @llvmir_aot_send_tag
;    (goes through methodCache: 100% Reflectivity-safe, stays in AOT with zero C call!).
; 2. Numeric mixed / BoxedFloat64 / overflow / forwarder -> llvmir_rt_arith_mixed (epoch-guarded).
define internal i64 @llvmir_aot_arith_mixed(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, i32 %depth) cold noinline{nw} {{
entry:
  %dok = icmp ult i32 %depth, {AOT_MAX_DEPTH}
  br i1 %dok, label %chk_lhs, label %do_rt, !prof !0
chk_lhs:
  %lhs_p = getelementptr inbounds i64, ptr %sp, i64 1
  %lhs = load i64, ptr %lhs_p, align 8
  %lt = and i64 %lhs, 7
  %l_isp = icmp eq i64 %lt, 0
  br i1 %l_isp, label %lhs_ptr, label %lhs_imm
lhs_ptr:
  %lp = inttoptr i64 %lhs to ptr
  %lh = load i32, ptr %lp, align 4
  %lci = and i32 %lh, 4194303
  %lnf0 = icmp ne i32 %lci, 0
  %lnf8 = icmp ne i32 %lci, 8
  %lnbf = icmp ne i32 %lci, 34
  %lnf = and i1 %lnf0, %lnf8
  %l_send = and i1 %lnf, %lnbf
  br i1 %l_send, label %do_send, label %lhs_ptr_num, !prof !0
lhs_ptr_num:
  %l_isbf = icmp eq i32 %lci, 34
  br i1 %l_isbf, label %chk_rhs, label %do_rt, !prof !0
lhs_imm:
  %l_num0 = icmp eq i64 %lt, 1
  %l_num1 = icmp eq i64 %lt, 4
  %l_num = or i1 %l_num0, %l_num1
  br i1 %l_num, label %chk_rhs, label %do_send, !prof !0
chk_rhs:
  %rhs = load i64, ptr %sp, align 8
  %rt = and i64 %rhs, 7
  %r_isp = icmp eq i64 %rt, 0
  br i1 %r_isp, label %rhs_ptr, label %rhs_imm
rhs_ptr:
  %rp = inttoptr i64 %rhs to ptr
  %rh = load i32, ptr %rp, align 4
  %rci = and i32 %rh, 4194303
  %rnf0 = icmp ne i32 %rci, 0
  %rnf8 = icmp ne i32 %rci, 8
  %rnbf = icmp ne i32 %rci, 34
  %rnf = and i1 %rnf0, %rnf8
  %r_send = and i1 %rnf, %rnbf
  br i1 %r_send, label %do_send, label %do_rt, !prof !0
rhs_imm:
  %r_num0 = icmp eq i64 %rt, 1
  %r_num1 = icmp eq i64 %rt, 4
  %r_num = or i1 %r_num0, %r_num1
  br i1 %r_num, label %do_rt, label %do_send, !prof !0
do_send:
  %op8 = load i8, ptr %ip, align 1
  %op32 = zext i8 %op8 to i32
  %sp_idx = sub nsw i32 %op32, 96
  %sp_ok = icmp ult i32 %sp_idx, 16
  br i1 %sp_ok, label %go_send, label %do_rt, !prof !0
go_send:
  %spl_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPL_SELS}
  %spl = load i64, ptr %spl_p, align 8
  %spl_ptr = inttoptr i64 %spl to ptr
  %sp_i64 = zext i32 %sp_idx to i64
  %sp_o0 = shl nuw nsw i64 %sp_i64, 4
  %sp_o = add nuw nsw i64 %sp_o0, 8
  %sel_p = getelementptr inbounds i8, ptr %spl_ptr, i64 %sp_o
  %sel = load i64, ptr %sel_p, align 8
  %d64 = zext i32 %depth to i64
  %meta = or i64 256, %d64
  %sres = tail call i64 @llvmir_aot_send_tag(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %sel, i64 %meta)
  ret i64 %sres
do_rt:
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
    if use_jit:
        # With Pass 2 JIT enabled, methodCache[+52] (hitCount) < -1 encodes:
        #   bit 31 = 1 (AOT), bits[24..30] = 7-bit Pass 2 tier-up countdown, bits[0..23] = 24-bit aidx!
        hc_v = ah.ld(out, tg, "i32", "%ent", 52, 4)
        ent_ptr_tu = ah.to_ptr(out, tg, "%ent", 0)
        out.extend([
            f"  %is_aot = icmp slt i32 {hc_v}, -1",
            "  br i1 %is_aot, label %chk_tu, label %exec_bail, !prof !0",
            "chk_tu:",
            f"  %tu_cnt = and i32 {hc_v}, 2130706432",
            "  %has_tu = icmp ne i32 %tu_cnt, 0",
            "  br i1 %has_tu, label %dec_tu, label %load_aot_tbl, !prof !1",
            "dec_tu:",
            f"  %hc_new = sub i32 {hc_v}, 16777216",
        ])
        ah.st(out, tg, "i32", "%hc_new", "%ent", 52, 4)
        out.extend([
            "  %tu_rem = and i32 %hc_new, 2130706432",
            "  %do_tu = icmp eq i32 %tu_rem, 0",
            "  br i1 %do_tu, label %call_tu, label %load_aot_tbl, !prof !1",
            "call_tu:",
            f"  %tu_rc = call i32 @llvmir_rt_aot_tierup_jit(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, ptr {ent_ptr_tu}, i32 %nargs)",
            "  %tu_stay = icmp ne i32 %tu_rc, 0",
            "  br i1 %tu_stay, label %load_aot_tbl, label %bail, !prof !1",
            "load_aot_tbl:",
            f"  %aidx = and i32 {hc_v}, 16777215",
            "  %achunk_i = lshr i32 %aidx, 8",
            "  %achunk_i64 = zext i32 %achunk_i to i64",
            "  %achunk_pp = getelementptr inbounds [256 x ptr], ptr @llvmir_aot_chunks, i64 0, i64 %achunk_i64",
            "  %achunk = load ptr, ptr %achunk_pp, align 8",
            "  %aslot_i = and i32 %aidx, 255",
            "  %aslot_i64 = zext i32 %aslot_i to i64",
            "  %aslot_off0 = shl nuw nsw i64 %aslot_i64, 6",
            "  %aslot_off = add nuw nsw i64 %aslot_off0, 32",
            "  %afn_p = getelementptr inbounds i8, ptr %achunk, i64 %aslot_off",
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
            "  %hbd = sub i32 %hbc, 1",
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
    ])
    qra = ah.oop_to_addr(out, tg, "%rcvr")
    q_hdr = ah.ld(out, tg, "i32", qra, 0, 4)
    out.extend([
        f"  %q_rci = and i32 {q_hdr}, 4194303",
        "  %q_isctx = icmp eq i32 %q_rci, 36",
        f"  %q_le266 = icmp ule i64 {pf_v}, 266",
        "  %q_ctxbad = and i1 %q_isctx, %q_le266",
        "  br i1 %q_ctxbad, label %c_prim, label %q_ldiv_ok, !prof !1",
        "q_ldiv_ok:",
        f"  %qidx = sub nsw i64 {pf_v}, 264",
        "  %qoff = shl nuw nsw i64 %qidx, 3",
    ])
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
        "  br i1 %is_pn, label %try_pnew, label %chk_pmkpt",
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
        # 4) primitiveMakePoint (18, 1 arg: SmallInt/SmallFloat/BoxedFloat coords -> 24-byte Eden Point!)
        "chk_pmkpt:",
    ])
    pmk_v = emit_load_vm(tg, "i64", OFF_PRIM_MKPT)
    out.extend([
        f"  %is_pmk0 = icmp eq i64 {pf_v}, {pmk_v}",
        "  %is_pmk = and i1 %is_pmk0, %is_ac1",
        "  br i1 %is_pmk, label %try_pmk, label %chk_psize",
        "try_pmk:",
        "  %mk_y = load i64, ptr %sp, align 8",
        "  %mk_xt = and i64 %rcvr, 5",
        "  %mk_xi = icmp ne i64 %mk_xt, 0",
        "  br i1 %mk_xi, label %mk_chky, label %mk_xbf, !prof !0",
        "mk_xbf:",
        "  %mk_xt7 = and i64 %rcvr, 7",
        "  %mk_xp = icmp eq i64 %mk_xt7, 0",
        "  br i1 %mk_xp, label %mk_xci, label %c_prim, !prof !0",
        "mk_xci:",
    ])
    mk_xa = ah.oop_to_addr(out, tg, "%rcvr")
    mk_xh = ah.ld(out, tg, "i32", mk_xa, 0, 4)
    out.extend([
        f"  %mk_xci_v = and i32 {mk_xh}, 4194303",
        "  %mk_xok = icmp eq i32 %mk_xci_v, 34",
        "  br i1 %mk_xok, label %mk_chky, label %c_prim, !prof !0",
        "mk_chky:",
        "  %mk_yt = and i64 %mk_y, 5",
        "  %mk_yi = icmp ne i64 %mk_yt, 0",
        "  br i1 %mk_yi, label %mk_hdr, label %mk_ybf, !prof !0",
        "mk_ybf:",
        "  %mk_yt7 = and i64 %mk_y, 7",
        "  %mk_yp = icmp eq i64 %mk_yt7, 0",
        "  br i1 %mk_yp, label %mk_yci, label %c_prim, !prof !0",
        "mk_yci:",
    ])
    mk_ya = ah.oop_to_addr(out, tg, "%mk_y")
    mk_yh = ah.ld(out, tg, "i32", mk_ya, 0, 4)
    out.extend([
        f"  %mk_yci_v = and i32 {mk_yh}, 4194303",
        "  %mk_yok = icmp eq i32 %mk_yci_v, 34",
        "  br i1 %mk_yok, label %mk_hdr, label %c_prim, !prof !0",
        "mk_hdr:",
    ])
    mk_phdr = emit_load_vm(tg, "i64", OFF_POINT_HDR)
    mk_fsp = emit_load_vm(tg, "ptr", OFF_FREE_START_P)
    mk_stp = emit_load_vm(tg, "ptr", OFF_SCAV_THR_P)
    out.extend([
        f"  %mk_hok = icmp ne i64 {mk_phdr}, 0",
        "  br i1 %mk_hok, label %mk_alloc, label %c_prim, !prof !0",
        "mk_alloc:",
        f"  %mk_fs = load i64, ptr {mk_fsp}, align 8",
        f"  %mk_st = load i64, ptr {mk_stp}, align 8",
        "  %mk_nfs = add i64 %mk_fs, 24",
        "  %mk_fits = icmp ule i64 %mk_nfs, %mk_st",
        "  br i1 %mk_fits, label %mk_do, label %c_prim, !prof !0",
        "mk_do:",
        f"  store i64 %mk_nfs, ptr {mk_fsp}, align 8",
    ])
    mk_oa = ah.oop_to_addr(out, tg, "%mk_fs")
    ah.st(out, tg, "i64", mk_phdr, mk_oa, 0, 8)
    ah.st(out, tg, "i64", "%rcvr", mk_oa, 8, 8)
    ah.st(out, tg, "i64", "%mk_y", mk_oa, 16, 8)
    out.extend([
        "  ret i64 %mk_fs",
        # 5) primitiveSize (62, 0 args: Array / ByteString / ByteArray / WordArray)
        "chk_psize:",
    ])
    psz_v = emit_load_vm(tg, "i64", OFF_PRIM_SIZE)
    out.extend([
        f"  %is_psz0 = icmp eq i64 {pf_v}, {psz_v}",
        "  %is_psz1 = and i1 %is_psz0, %is_ac0",
        "  %is_psz = and i1 %is_psz1, %pn_rptr",
        "  br i1 %is_psz, label %try_psz, label %chk_pnewa",
        "try_psz:",
    ])
    sz_ra = ah.oop_to_addr(out, tg, "%rcvr")
    sz_h = ah.ld(out, tg, "i32", sz_ra, 0, 4)
    sz_ns8 = ah.ld(out, tg, "i8", sz_ra, 7, 1)
    out.extend([
        f"  %sz_f0 = lshr i32 {sz_h}, 24",
        "  %sz_fmt = and i32 %sz_f0, 31",
        f"  %sz_ov = icmp eq i8 {sz_ns8}, -1",
        "  br i1 %sz_ov, label %sz_ovb, label %sz_smb, !prof !1",
        "sz_ovb:",
    ])
    sz_ov_raw = ah.ld(out, tg, "i64", sz_ra, -8, 8)
    out.extend([
        f"  %sz_big = and i64 {sz_ov_raw}, 72057594037927935",
        "  br label %sz_have",
        "sz_smb:",
        f"  %sz_sm = zext i8 {sz_ns8} to i64",
        "  br label %sz_have",
        "sz_have:",
        "  %sz_ns = phi i64 [ %sz_big, %sz_ovb ], [ %sz_sm, %sz_smb ]",
        "  %sz_is2 = icmp eq i32 %sz_fmt, 2",
        "  br i1 %sz_is2, label %sz_ret, label %sz_chkb",
        "sz_chkb:",
        "  %sz_b0 = icmp uge i32 %sz_fmt, 16",
        "  %sz_b1 = icmp ule i32 %sz_fmt, 23",
        "  %sz_isb = and i1 %sz_b0, %sz_b1",
        "  br i1 %sz_isb, label %sz_dob, label %sz_chkw",
        "sz_dob:",
        "  %sz_ns8x = shl i64 %sz_ns, 3",
        "  %sz_lo7 = and i32 %sz_fmt, 7",
        "  %sz_lo64 = zext i32 %sz_lo7 to i64",
        "  %sz_blen = sub i64 %sz_ns8x, %sz_lo64",
        "  br label %sz_ret",
        "sz_chkw:",
        "  %sz_w0 = icmp uge i32 %sz_fmt, 10",
        "  %sz_w1 = icmp ule i32 %sz_fmt, 11",
        "  %sz_isw = and i1 %sz_w0, %sz_w1",
        "  br i1 %sz_isw, label %sz_dow, label %c_prim",
        "sz_dow:",
        "  %sz_ns2x = shl i64 %sz_ns, 1",
        "  %sz_lo1 = and i32 %sz_fmt, 1",
        "  %sz_lo1_64 = zext i32 %sz_lo1 to i64",
        "  %sz_wlen = sub i64 %sz_ns2x, %sz_lo1_64",
        "  br label %sz_ret",
        "sz_ret:",
        "  %sz_val = phi i64 [ %sz_ns, %sz_have ], [ %sz_blen, %sz_dob ], [ %sz_wlen, %sz_dow ]",
        "  %sz_sh = shl i64 %sz_val, 3",
        "  %sz_res = or i64 %sz_sh, 1",
        "  ret i64 %sz_res",
        # 6) primitiveNewWithArg (71, 1 arg: Eden bump for Array (fmt 2) and ByteString/ByteArray (fmt 16))
        "chk_pnewa:",
    ])
    pna_v = emit_load_vm(tg, "i64", OFF_PRIM_NEW_ARG)
    out.extend([
        f"  %is_pna0 = icmp eq i64 {pf_v}, {pna_v}",
        "  %is_pna1 = and i1 %is_pna0, %is_ac1",
        "  %is_pna = and i1 %is_pna1, %pn_rptr",
        "  br i1 %is_pna, label %try_pna, label %chk_pidh",
        "try_pna:",
        "  %na_szo = load i64, ptr %sp, align 8",
        "  %na_szt = and i64 %na_szo, 1",
        "  %na_szs = icmp ne i64 %na_szt, 0",
        "  %na_sz = ashr i64 %na_szo, 3",
        "  %na_szok = icmp ult i64 %na_sz, 255",
        "  %na_ok0 = and i1 %na_szs, %na_szok",
        "  br i1 %na_ok0, label %pna_cls, label %c_prim, !prof !0",
        "pna_cls:",
    ])
    pna_ra = ah.oop_to_addr(out, tg, "%rcvr")
    pna_rh = ah.ld(out, tg, "i32", pna_ra, 0, 4)
    pna_ns = ah.ld(out, tg, "i8", pna_ra, 7, 1)
    pna_spec = ah.ld(out, tg, "i64", pna_ra, 24, 8)
    pna_cir = ah.ld(out, tg, "i32", pna_ra, 4, 4)
    out.extend([
        f"  %na_cf0 = lshr i32 {pna_rh}, 24",
        "  %na_cf = and i32 %na_cf0, 31",
        "  %na_cfok = icmp ule i32 %na_cf, 5",
        f"  %na_cnok = icmp ugt i8 {pna_ns}, 2",
        f"  %na_spt = and i64 {pna_spec}, 7",
        "  %na_sps = icmp eq i64 %na_spt, 1",
        f"  %na_ci = and i32 {pna_cir}, 4194303",
        "  %na_cinz = icmp ne i32 %na_ci, 0",
        f"  %na_nf0 = lshr i64 {pna_spec}, 3",
        "  %na_nf = and i64 %na_nf0, 65535",
        "  %na_nfz = icmp eq i64 %na_nf, 0",
        f"  %na_sf0 = lshr i64 {pna_spec}, 19",
        "  %na_sf = and i64 %na_sf0, 31",
        "  %na_is_arr = icmp eq i64 %na_sf, 2",
        "  %na_is_byt = icmp eq i64 %na_sf, 16",
        "  %na_sfok = or i1 %na_is_arr, %na_is_byt",
        "  %na_c1 = and i1 %na_cfok, %na_cnok",
        "  %na_c2 = and i1 %na_sps, %na_cinz",
        "  %na_c3 = and i1 %na_nfz, %na_sfok",
        "  %na_c12 = and i1 %na_c1, %na_c2",
        "  %na_cok = and i1 %na_c12, %na_c3",
        "  br i1 %na_cok, label %pna_ctbl, label %c_prim, !prof !0",
        "pna_ctbl:",
    ])
    pna_hr = emit_load_vm(tg, "i64", OFF_HIDDEN_ROOTS)
    pna_hra = ah.oop_to_addr(out, tg, pna_hr)
    out.extend([
        "  %na_ci64 = zext i32 %na_ci to i64",
        "  %na_maj = lshr i64 %na_ci64, 10",
        "  %na_maj8 = shl nuw nsw i64 %na_maj, 3",
    ])
    pna_pgp = ah.add_i64(out, tg, pna_hra, "%na_maj8")
    pna_pg = ah.ld(out, tg, "i64", pna_pgp, 8, 8)
    out.extend([
        f"  %na_pgok = icmp ne i64 {pna_pg}, {hp_n_v}",
        "  br i1 %na_pgok, label %pna_ctbl2, label %c_prim, !prof !0",
        "pna_ctbl2:",
    ])
    pna_pga = ah.oop_to_addr(out, tg, pna_pg)
    out.extend([
        "  %na_min = and i64 %na_ci64, 1023",
        "  %na_min8 = shl nuw nsw i64 %na_min, 3",
    ])
    pna_cp = ah.add_i64(out, tg, pna_pga, "%na_min8")
    pna_cls = ah.ld(out, tg, "i64", pna_cp, 8, 8)
    pna_fsp = emit_load_vm(tg, "ptr", OFF_FREE_START_P)
    pna_stp = emit_load_vm(tg, "ptr", OFF_SCAV_THR_P)
    out.extend([
        f"  %na_cm = icmp eq i64 {pna_cls}, %rcvr",
        "  br i1 %na_cm, label %pna_alloc, label %c_prim, !prof !0",
        "pna_alloc:",
        "  %na_sz7 = add nuw nsw i64 %na_sz, 7",
        "  %na_bslots = lshr i64 %na_sz7, 3",
        "  %na_slots = select i1 %na_is_arr, i64 %na_sz, i64 %na_bslots",
        "  %na_bsh = shl nuw nsw i64 %na_bslots, 3",
        "  %na_bpad = sub i64 %na_bsh, %na_sz",
        "  %na_bfmt = or i64 16, %na_bpad",
        "  %na_fmt = select i1 %na_is_arr, i64 2, i64 %na_bfmt",
        "  %na_snz = icmp ne i64 %na_slots, 0",
        "  %na_aslots = select i1 %na_snz, i64 %na_slots, i64 1",
        "  %na_aby0 = shl nuw nsw i64 %na_aslots, 3",
        "  %na_aby = add nuw nsw i64 %na_aby0, 8",
        f"  %na_fs = load i64, ptr {pna_fsp}, align 8",
        f"  %na_st = load i64, ptr {pna_stp}, align 8",
        "  %na_nfs = add i64 %na_fs, %na_aby",
        "  %na_fits = icmp ule i64 %na_nfs, %na_st",
        "  br i1 %na_fits, label %pna_do, label %c_prim, !prof !0",
        "pna_do:",
        f"  store i64 %na_nfs, ptr {pna_fsp}, align 8",
        "  %na_h0 = shl i64 %na_slots, 56",
        "  %na_h1 = shl i64 %na_fmt, 24",
        "  %na_h2 = or i64 %na_h0, %na_h1",
        "  %na_hdr = or i64 %na_h2, %na_ci64",
    ])
    pna_oa = ah.oop_to_addr(out, tg, "%na_fs")
    ah.st(out, tg, "i64", "%na_hdr", pna_oa, 0, 8)
    out.extend([
        f"  %na_fill = select i1 %na_is_arr, i64 {hp_n_v}, i64 0",
        "  br label %pna_zloop",
        "pna_zloop:",
        "  %nzi = phi i64 [ 0, %pna_do ], [ %nzi1, %pna_zloop ]",
        "  %nzo = shl nuw nsw i64 %nzi, 3",
    ])
    pna_zp = ah.add_i64(out, tg, pna_oa, "%nzo")
    ah.st(out, tg, "i64", "%na_fill", pna_zp, 8, 8)
    out.extend([
        "  %nzi1 = add nuw nsw i64 %nzi, 1",
        "  %nzdone = icmp eq i64 %nzi1, %na_aslots",
        "  br i1 %nzdone, label %pna_done, label %pna_zloop",
        "pna_done:",
        "  ret i64 %na_fs",
        # 7) primitiveIdentityHash (75, 0 args: fast non-zero hash read)
        "chk_pidh:",
    ])
    pidh_v = emit_load_vm(tg, "i64", OFF_PRIM_IDHASH)
    out.extend([
        f"  %is_pidh0 = icmp eq i64 {pf_v}, {pidh_v}",
        "  %is_pidh1 = and i1 %is_pidh0, %is_ac0",
        "  %is_pidh = and i1 %is_pidh1, %pn_rptr",
        "  br i1 %is_pidh, label %try_pidh, label %chk_pfcl",
        "try_pidh:",
    ])
    ih_ra = ah.oop_to_addr(out, tg, "%rcvr")
    ih_w1 = ah.ld(out, tg, "i32", ih_ra, 4, 4)
    out.extend([
        f"  %ih_v = and i32 {ih_w1}, 4194303",
        "  %ih_nz = icmp ne i32 %ih_v, 0",
        "  br i1 %ih_nz, label %do_pidh, label %c_prim, !prof !0",
        "do_pidh:",
        "  %ih_64 = zext i32 %ih_v to i64",
        "  %ih_sh = shl i64 %ih_64, 3",
        "  %ih_res = or i64 %ih_sh, 1",
        "  ret i64 %ih_res",
        # 8) primitiveFullClosureValue / NoContextSwitch (206..209, 0..2 args -> in-AOT block runner!)
        "chk_pfcl:",
    ])
    pfcl_v = emit_load_vm(tg, "i64", OFF_PRIM_FCL)
    pfcl_nc = emit_load_vm(tg, "i64", OFF_PRIM_FCL_NOCS)
    out.extend([
        f"  %is_fcl0 = icmp eq i64 {pf_v}, {pfcl_v}",
        f"  %is_fcl1 = icmp eq i64 {pf_v}, {pfcl_nc}",
        "  %is_fclp = or i1 %is_fcl0, %is_fcl1",
        "  %is_fclc0 = icmp eq i32 %ctag, 38",
        f"  %fcl_cclp = getelementptr inbounds i8, ptr %vm, i64 {OFF_CLEAN_CL_CI}",
        "  %fcl_ccl = load i32, ptr %fcl_cclp, align 4",
        "  %is_fclc1 = icmp eq i32 %ctag, %fcl_ccl",
        "  %is_fclc = or i1 %is_fclc0, %is_fclc1",
        "  %fcl_naok = icmp ule i32 %nargs, 2",
        f"  %fcl_dok = icmp ult i32 %depth, {AOT_MAX_DEPTH}",
        "  %fcl_a = and i1 %is_fclp, %is_fclc",
        "  %fcl_b = and i1 %fcl_naok, %fcl_dok",
        "  %is_fcl = and i1 %fcl_a, %fcl_b",
        "  br i1 %is_fcl, label %try_pfcl, label %chk_pat, !prof !0",
        "try_pfcl:",
        "  %fcl_res = call i64 @llvmir_aot_exec_closure(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr, i32 %nargs, i32 %depth)",
        f"  %fcl_dec = icmp eq i64 %fcl_res, {AOT_DECLINE_SENTINEL}",
        "  br i1 %fcl_dec, label %c_prim, label %fcl_ret, !prof !1",
        "fcl_ret:",
        "  ret i64 %fcl_res",
        # 9) primitiveAt (60, 1 arg: bytes 16..23, 32-bit words 10..11, Array fmt 2)
        "chk_pat:",
    ])
    pat_v = emit_load_vm(tg, "i64", OFF_PRIM_AT)
    out.extend([
        f"  %is_pat0 = icmp eq i64 {pf_v}, {pat_v}",
        "  %is_pat1 = and i1 %is_pat0, %is_ac1",
        "  %is_pat = and i1 %is_pat1, %pn_rptr",
        "  br i1 %is_pat, label %try_pat, label %chk_patput",
        "try_pat:",
        "  %pat_ix0 = load i64, ptr %sp, align 8",
        "  %pat_ixt = and i64 %pat_ix0, 1",
        "  %pat_ixs = icmp ne i64 %pat_ixt, 0",
        "  br i1 %pat_ixs, label %pat_hdr, label %c_prim, !prof !0",
        "pat_hdr:",
    ])
    pat_ra = ah.oop_to_addr(out, tg, "%rcvr")
    pat_h = ah.ld(out, tg, "i32", pat_ra, 0, 4)
    pat_ns8 = ah.ld(out, tg, "i8", pat_ra, 7, 1)
    out.extend([
        f"  %pat_f0 = lshr i32 {pat_h}, 24",
        "  %pat_fmt = and i32 %pat_f0, 31",
        f"  %pat_ov = icmp eq i8 {pat_ns8}, -1",
        "  br i1 %pat_ov, label %pat_ovb, label %pat_smb, !prof !1",
        "pat_ovb:",
    ])
    pat_ov_raw = ah.ld(out, tg, "i64", pat_ra, -8, 8)
    out.extend([
        f"  %pat_big = and i64 {pat_ov_raw}, 72057594037927935",
        "  br label %pat_have",
        "pat_smb:",
        f"  %pat_sm = zext i8 {pat_ns8} to i64",
        "  br label %pat_have",
        "pat_have:",
        "  %pat_ns = phi i64 [ %pat_big, %pat_ovb ], [ %pat_sm, %pat_smb ]",
        "  %pat_ixn = ashr i64 %pat_ix0, 3",
        "  %pat_idx = sub i64 %pat_ixn, 1",
        "  %pat_bhi = and i32 %pat_fmt, -8",
        "  %pat_isb = icmp eq i32 %pat_bhi, 16",
        "  br i1 %pat_isb, label %pat_dob, label %pat_chkw",
        "pat_dob:",
        "  %pat_ns8x = shl i64 %pat_ns, 3",
        "  %pat_blo = and i32 %pat_fmt, 7",
        "  %pat_blo64 = zext i32 %pat_blo to i64",
        "  %pat_blen = sub i64 %pat_ns8x, %pat_blo64",
        "  %pat_binb = icmp ult i64 %pat_idx, %pat_blen",
        "  br i1 %pat_binb, label %pat_ldb, label %c_prim, !prof !0",
        "pat_ldb:",
    ])
    pat_bp = ah.add_i64(out, tg, pat_ra, "%pat_idx")
    pat_b8 = ah.ld(out, tg, "i8", pat_bp, 8, 1)
    out.extend([
        f"  %pat_b64 = zext i8 {pat_b8} to i64",
        "  %pat_bsh = shl nuw nsw i64 %pat_b64, 3",
        "  %pat_bres = or i64 %pat_bsh, 1",
        "  ret i64 %pat_bres",
        "pat_chkw:",
        "  %pat_whi = and i32 %pat_fmt, -2",
        "  %pat_isw = icmp eq i32 %pat_whi, 10",
        "  br i1 %pat_isw, label %pat_dow, label %pat_chka",
        "pat_dow:",
        "  %pat_ns2x = shl i64 %pat_ns, 1",
        "  %pat_wlo = and i32 %pat_fmt, 1",
        "  %pat_wlo64 = zext i32 %pat_wlo to i64",
        "  %pat_wlen = sub i64 %pat_ns2x, %pat_wlo64",
        "  %pat_winb = icmp ult i64 %pat_idx, %pat_wlen",
        "  br i1 %pat_winb, label %pat_ldw, label %c_prim, !prof !0",
        "pat_ldw:",
        "  %pat_wix4 = shl i64 %pat_idx, 2",
    ])
    pat_wp = ah.add_i64(out, tg, pat_ra, "%pat_wix4")
    pat_w32 = ah.ld(out, tg, "i32", pat_wp, 8, 4)
    out.extend([
        f"  %pat_w64 = zext i32 {pat_w32} to i64",
        "  %pat_wsh = shl nuw nsw i64 %pat_w64, 3",
        "  %pat_wres = or i64 %pat_wsh, 1",
        "  ret i64 %pat_wres",
        "pat_chka:",
        "  %pat_isa = icmp eq i32 %pat_fmt, 2",
        "  %pat_ainb = icmp ult i64 %pat_idx, %pat_ns",
        "  %pat_aok = and i1 %pat_isa, %pat_ainb",
        "  br i1 %pat_aok, label %pat_lda, label %c_prim, !prof !0",
        "pat_lda:",
        "  %pat_aix8 = shl i64 %pat_idx, 3",
    ])
    pat_ap = ah.add_i64(out, tg, pat_ra, "%pat_aix8")
    pat_av = ah.ld(out, tg, "i64", pat_ap, 8, 8)
    out.extend([
        f"  ret i64 {pat_av}",
        # 10) primitiveAtPut (61, 2 args: bytes 16..23, 32-bit words 10..11, Array fmt 2)
        "chk_patput:",
    ])
    pap_v = emit_load_vm(tg, "i64", OFF_PRIM_ATPUT)
    out.extend([
        "  %is_ac2 = icmp eq i32 %nargs, 2",
        f"  %is_pap0 = icmp eq i64 {pf_v}, {pap_v}",
        "  %is_pap1 = and i1 %is_pap0, %is_ac2",
        "  %is_pap = and i1 %is_pap1, %pn_rptr",
        "  br i1 %is_pap, label %try_patput, label %chk_pintat",
        "try_patput:",
        "  %pap_val = load i64, ptr %sp, align 8",
        "  %pap_ixp = getelementptr inbounds i8, ptr %sp, i64 8",
        "  %pap_ix0 = load i64, ptr %pap_ixp, align 8",
        "  %pap_ixt = and i64 %pap_ix0, 1",
        "  %pap_ixs = icmp ne i64 %pap_ixt, 0",
        "  br i1 %pap_ixs, label %pap_hdr, label %c_prim, !prof !0",
        "pap_hdr:",
    ])
    pap_ra = ah.oop_to_addr(out, tg, "%rcvr")
    pap_h = ah.ld(out, tg, "i32", pap_ra, 0, 4)
    out.extend([
        f"  %pap_imm = and i32 {pap_h}, 8388608",
        "  %pap_mut = icmp eq i32 %pap_imm, 0",
        "  br i1 %pap_mut, label %pap_ns0, label %c_prim, !prof !0",
        "pap_ns0:",
    ])
    pap_ns8 = ah.ld(out, tg, "i8", pap_ra, 7, 1)
    out.extend([
        f"  %pap_f0 = lshr i32 {pap_h}, 24",
        "  %pap_fmt = and i32 %pap_f0, 31",
        f"  %pap_ov = icmp eq i8 {pap_ns8}, -1",
        "  br i1 %pap_ov, label %pap_ovb, label %pap_smb, !prof !1",
        "pap_ovb:",
    ])
    pap_ov_raw = ah.ld(out, tg, "i64", pap_ra, -8, 8)
    out.extend([
        f"  %pap_big = and i64 {pap_ov_raw}, 72057594037927935",
        "  br label %pap_have",
        "pap_smb:",
        f"  %pap_sm = zext i8 {pap_ns8} to i64",
        "  br label %pap_have",
        "pap_have:",
        "  %pap_ns = phi i64 [ %pap_big, %pap_ovb ], [ %pap_sm, %pap_smb ]",
        "  %pap_ixn = ashr i64 %pap_ix0, 3",
        "  %pap_idx = sub i64 %pap_ixn, 1",
        "  %pap_bhi = and i32 %pap_fmt, -8",
        "  %pap_isb = icmp eq i32 %pap_bhi, 16",
        "  br i1 %pap_isb, label %pap_dob, label %pap_chkw",
        "pap_dob:",
        "  %pap_bvt = and i64 %pap_val, 1",
        "  %pap_bvs = icmp ne i64 %pap_bvt, 0",
        "  %pap_bvn = ashr i64 %pap_val, 3",
        "  %pap_bvok = icmp ult i64 %pap_bvn, 256",
        "  %pap_ns8x = shl i64 %pap_ns, 3",
        "  %pap_blo = and i32 %pap_fmt, 7",
        "  %pap_blo64 = zext i32 %pap_blo to i64",
        "  %pap_blen = sub i64 %pap_ns8x, %pap_blo64",
        "  %pap_binb = icmp ult i64 %pap_idx, %pap_blen",
        "  %pap_bok1 = and i1 %pap_bvs, %pap_bvok",
        "  %pap_bok = and i1 %pap_bok1, %pap_binb",
        "  br i1 %pap_bok, label %pap_stb, label %c_prim, !prof !0",
        "pap_stb:",
        "  %pap_b8 = trunc i64 %pap_bvn to i8",
    ])
    pap_bp = ah.add_i64(out, tg, pap_ra, "%pap_idx")
    ah.st(out, tg, "i8", "%pap_b8", pap_bp, 8, 1)
    out.extend([
        "  ret i64 %pap_val",
        "pap_chkw:",
        "  %pap_whi = and i32 %pap_fmt, -2",
        "  %pap_isw = icmp eq i32 %pap_whi, 10",
        "  br i1 %pap_isw, label %pap_dow, label %pap_chka",
        "pap_dow:",
        "  %pap_wvt = and i64 %pap_val, 1",
        "  %pap_wvs = icmp ne i64 %pap_wvt, 0",
        "  %pap_wvn = ashr i64 %pap_val, 3",
        "  %pap_wvok = icmp ule i64 %pap_wvn, 4294967295",
        "  %pap_ns2x = shl i64 %pap_ns, 1",
        "  %pap_wlo = and i32 %pap_fmt, 1",
        "  %pap_wlo64 = zext i32 %pap_wlo to i64",
        "  %pap_wlen = sub i64 %pap_ns2x, %pap_wlo64",
        "  %pap_winb = icmp ult i64 %pap_idx, %pap_wlen",
        "  %pap_wok1 = and i1 %pap_wvs, %pap_wvok",
        "  %pap_wok = and i1 %pap_wok1, %pap_winb",
        "  br i1 %pap_wok, label %pap_stw, label %c_prim, !prof !0",
        "pap_stw:",
        "  %pap_w32 = trunc i64 %pap_wvn to i32",
        "  %pap_wix4 = shl i64 %pap_idx, 2",
    ])
    pap_wp = ah.add_i64(out, tg, pap_ra, "%pap_wix4")
    ah.st(out, tg, "i32", "%pap_w32", pap_wp, 8, 4)
    out.extend([
        "  ret i64 %pap_val",
        "pap_chka:",
        "  %pap_isa = icmp eq i32 %pap_fmt, 2",
        "  %pap_ainb = icmp ult i64 %pap_idx, %pap_ns",
        "  %pap_aok = and i1 %pap_isa, %pap_ainb",
        "  br i1 %pap_aok, label %pap_wb, label %c_prim, !prof !0",
        "pap_wb:",
    ])
    pap_wb, _ = emit_needs_write_barrier_ir(
        out, tg, lambda ty, off: emit_load_vm(tg, ty, off), "%rcvr", pap_h, "%pap_val", "pap_wb"
    )
    out.extend([
        f"  %pap_wbnz = icmp ne i32 {pap_wb}, 0",
        "  br i1 %pap_wbnz, label %c_prim, label %pap_sta, !prof !1",
        "pap_sta:",
        "  %pap_aix8 = shl i64 %pap_idx, 3",
    ])
    pap_ap = ah.add_i64(out, tg, pap_ra, "%pap_aix8")
    ah.st(out, tg, "i64", "%pap_val", pap_ap, 8, 8)
    out.extend([
        "  ret i64 %pap_val",
        # 10b) primitiveIntegerAt (165, 1 arg: 32-bit signed word format 10..11 -> SmallInteger)
        "chk_pintat:",
    ])
    pintat_v = emit_load_vm(tg, "i64", off_prim_int_at)
    out.extend([
        f"  %is_pia0 = icmp eq i64 {pf_v}, {pintat_v}",
        "  %is_pia1 = and i1 %is_pia0, %is_ac1",
        "  %is_pia = and i1 %is_pia1, %pn_rptr",
        "  br i1 %is_pia, label %try_pintat, label %chk_pintatput",
        "try_pintat:",
        "  %pia_ix0 = load i64, ptr %sp, align 8",
        "  %pia_ixt = and i64 %pia_ix0, 1",
        "  %pia_ixs = icmp ne i64 %pia_ixt, 0",
        "  br i1 %pia_ixs, label %pia_hdr, label %c_prim, !prof !0",
        "pia_hdr:",
    ])
    pia_ra = ah.oop_to_addr(out, tg, "%rcvr")
    pia_h = ah.ld(out, tg, "i32", pia_ra, 0, 4)
    out.extend([
        f"  %pia_f0 = lshr i32 {pia_h}, 24",
        "  %pia_fmt = and i32 %pia_f0, 31",
        "  %pia_whi = and i32 %pia_fmt, -2",
        "  %pia_isw = icmp eq i32 %pia_whi, 10",
        "  br i1 %pia_isw, label %pia_ns0, label %c_prim, !prof !0",
        "pia_ns0:",
    ])
    pia_ns8 = ah.ld(out, tg, "i8", pia_ra, 7, 1)
    out.extend([
        f"  %pia_ov = icmp eq i8 {pia_ns8}, -1",
        "  br i1 %pia_ov, label %pia_ovb, label %pia_smb, !prof !1",
        "pia_ovb:",
    ])
    pia_ov_raw = ah.ld(out, tg, "i64", pia_ra, -8, 8)
    out.extend([
        f"  %pia_big = and i64 {pia_ov_raw}, 72057594037927935",
        "  br label %pia_have",
        "pia_smb:",
        f"  %pia_sm = zext i8 {pia_ns8} to i64",
        "  br label %pia_have",
        "pia_have:",
        "  %pia_ns = phi i64 [ %pia_big, %pia_ovb ], [ %pia_sm, %pia_smb ]",
        "  %pia_ixn = ashr i64 %pia_ix0, 3",
        "  %pia_idx = sub i64 %pia_ixn, 1",
        "  %pia_ns2x = shl i64 %pia_ns, 1",
        "  %pia_wlo = and i32 %pia_fmt, 1",
        "  %pia_wlo64 = zext i32 %pia_wlo to i64",
        "  %pia_wlen = sub i64 %pia_ns2x, %pia_wlo64",
        "  %pia_inb = icmp ult i64 %pia_idx, %pia_wlen",
        "  br i1 %pia_inb, label %pia_ld, label %c_prim, !prof !0",
        "pia_ld:",
        "  %pia_wix4 = shl i64 %pia_idx, 2",
    ])
    pia_wp = ah.add_i64(out, tg, pia_ra, "%pia_wix4")
    pia_w32 = ah.ld(out, tg, "i32", pia_wp, 8, 4)
    out.extend([
        f"  %pia_s64 = sext i32 {pia_w32} to i64",
        "  %pia_sh = shl nsw i64 %pia_s64, 3",
        "  %pia_res = or i64 %pia_sh, 1",
        "  ret i64 %pia_res",
        # 10c) primitiveIntegerAtPut (166, 2 args: mutable 32-bit word format 10..11, signed int32 val)
        "chk_pintatput:",
    ])
    pintap_v = emit_load_vm(tg, "i64", off_prim_int_atput)
    out.extend([
        f"  %is_piap0 = icmp eq i64 {pf_v}, {pintap_v}",
        "  %is_piap1 = and i1 %is_piap0, %is_ac2",
        "  %is_piap = and i1 %is_piap1, %pn_rptr",
        "  br i1 %is_piap, label %try_pintatput, label %chk_pbitxor",
        "try_pintatput:",
        "  %piap_val = load i64, ptr %sp, align 8",
        "  %piap_ixp = getelementptr inbounds i8, ptr %sp, i64 8",
        "  %piap_ix0 = load i64, ptr %piap_ixp, align 8",
        "  %piap_both = and i64 %piap_ix0, %piap_val",
        "  %piap_st = and i64 %piap_both, 1",
        "  %piap_smi = icmp ne i64 %piap_st, 0",
        "  br i1 %piap_smi, label %piap_vchk, label %c_prim, !prof !0",
        "piap_vchk:",
        "  %piap_vn = ashr i64 %piap_val, 3",
        "  %piap_v32 = trunc i64 %piap_vn to i32",
        "  %piap_v64 = sext i32 %piap_v32 to i64",
        "  %piap_vok = icmp eq i64 %piap_v64, %piap_vn",
        "  br i1 %piap_vok, label %piap_hdr, label %c_prim, !prof !0",
        "piap_hdr:",
    ])
    piap_ra = ah.oop_to_addr(out, tg, "%rcvr")
    piap_h = ah.ld(out, tg, "i32", piap_ra, 0, 4)
    out.extend([
        f"  %piap_imm = and i32 {piap_h}, 8388608",
        "  %piap_mut = icmp eq i32 %piap_imm, 0",
        f"  %piap_f0 = lshr i32 {piap_h}, 24",
        "  %piap_fmt = and i32 %piap_f0, 31",
        "  %piap_whi = and i32 %piap_fmt, -2",
        "  %piap_isw = icmp eq i32 %piap_whi, 10",
        "  %piap_hok = and i1 %piap_mut, %piap_isw",
        "  br i1 %piap_hok, label %piap_ns0, label %c_prim, !prof !0",
        "piap_ns0:",
    ])
    piap_ns8 = ah.ld(out, tg, "i8", piap_ra, 7, 1)
    out.extend([
        f"  %piap_ov = icmp eq i8 {piap_ns8}, -1",
        "  br i1 %piap_ov, label %piap_ovb, label %piap_smb, !prof !1",
        "piap_ovb:",
    ])
    piap_ov_raw = ah.ld(out, tg, "i64", piap_ra, -8, 8)
    out.extend([
        f"  %piap_big = and i64 {piap_ov_raw}, 72057594037927935",
        "  br label %piap_have",
        "piap_smb:",
        f"  %piap_sm = zext i8 {piap_ns8} to i64",
        "  br label %piap_have",
        "piap_have:",
        "  %piap_ns = phi i64 [ %piap_big, %piap_ovb ], [ %piap_sm, %piap_smb ]",
        "  %piap_ixn = ashr i64 %piap_ix0, 3",
        "  %piap_idx = sub i64 %piap_ixn, 1",
        "  %piap_ns2x = shl i64 %piap_ns, 1",
        "  %piap_wlo = and i32 %piap_fmt, 1",
        "  %piap_wlo64 = zext i32 %piap_wlo to i64",
        "  %piap_wlen = sub i64 %piap_ns2x, %piap_wlo64",
        "  %piap_inb = icmp ult i64 %piap_idx, %piap_wlen",
        "  br i1 %piap_inb, label %piap_store, label %c_prim, !prof !0",
        "piap_store:",
        "  %piap_wix4 = shl i64 %piap_idx, 2",
    ])
    piap_wp = ah.add_i64(out, tg, piap_ra, "%piap_wix4")
    ah.st(out, tg, "i32", "%piap_v32", piap_wp, 8, 4)
    out.extend([
        "  ret i64 %piap_val",
        # 11) primitiveBitXor (16, 1 arg: SmallInteger ^ SmallInteger)
        "chk_pbitxor:",
    ])
    pbx_v = emit_load_vm(tg, "i64", off_prim_bitxor)
    out.extend([
        f"  %is_pbx0 = icmp eq i64 {pf_v}, {pbx_v}",
        "  %is_pbx = and i1 %is_pbx0, %is_ac1",
        "  br i1 %is_pbx, label %try_pbitxor, label %chk_pasfloat",
        "try_pbitxor:",
        "  %bx_arg = load i64, ptr %sp, align 8",
        "  %bx_both = and i64 %rcvr, %bx_arg",
        "  %bx_t = and i64 %bx_both, 1",
        "  %bx_ok = icmp ne i64 %bx_t, 0",
        "  br i1 %bx_ok, label %do_pbitxor, label %c_prim, !prof !0",
        "do_pbitxor:",
        "  %bx_x = xor i64 %rcvr, %bx_arg",
        "  %bx_res = or i64 %bx_x, 1",
        "  ret i64 %bx_res",
        # 12) primitiveAsFloat (40, 0 args: SmallInteger -> SmallFloat64)
        "chk_pasfloat:",
    ])
    paf_v = emit_load_vm(tg, "i64", off_prim_asfloat)
    out.extend([
        f"  %is_paf0 = icmp eq i64 {pf_v}, {paf_v}",
        "  %is_paf = and i1 %is_paf0, %is_ac0",
        "  br i1 %is_paf, label %try_pasfloat, label %chk_psfsqrt",
        "try_pasfloat:",
        "  %af_t = and i64 %rcvr, 1",
        "  %af_ok = icmp ne i64 %af_t, 0",
        "  br i1 %af_ok, label %do_pasfloat, label %c_prim, !prof !0",
        "do_pasfloat:",
        "  %af_raw = ashr i64 %rcvr, 3",
        "  %af_dbl = sitofp i64 %af_raw to double",
    ])
    af_enc, _, _ = emit_sfloat_encode_ir(out, tg, "%af_dbl", "pasfloat_ok", "c_prim")
    out.extend([
        f"  ret i64 {af_enc}",
        # 13) primitiveSmallFloatSquareRoot (555, 0 args: SmallFloat64 >= 0.0 -> SmallFloat64)
        "chk_psfsqrt:",
    ])
    psq_v = emit_load_vm(tg, "i64", off_prim_sf_sqrt)
    out.extend([
        f"  %is_psq0 = icmp eq i64 {pf_v}, {psq_v}",
        "  %is_psq = and i1 %is_psq0, %is_ac0",
        "  br i1 %is_psq, label %try_psfsqrt, label %c_prim",
        "try_psfsqrt:",
        "  %sq_t = and i64 %rcvr, 7",
        "  %sq_ok = icmp eq i64 %sq_t, 4",
        "  br i1 %sq_ok, label %do_psfsqrt, label %c_prim, !prof !0",
        "do_psfsqrt:",
    ])
    sq_x = emit_sfloat_decode_ir(out, tg, "%rcvr")
    out.extend([
        f"  %sq_ge0 = fcmp oge double {sq_x}, 0.0",
        "  br i1 %sq_ge0, label %psfsqrt_calc, label %c_prim, !prof !0",
        "psfsqrt_calc:",
        f"  %sq_r = call double @llvm.sqrt.f64(double {sq_x})",
    ])
    sq_enc, _, _ = emit_sfloat_encode_ir(out, tg, "%sq_r", "psfsqrt_ok", "c_prim")
    out.extend([
        f"  ret i64 {sq_enc}",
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
        "  br i1 %is_q0, label %do_q0, label %chk_hp0, !prof !0",
        "chk_hp0:",
    ])
    paf0_v = emit_load_vm(tg0, "i64", off_prim_asfloat)
    out.extend([
        f"  %is_paf0 = icmp eq i64 {pf0_v}, {paf0_v}",
        "  %s0_rsmi = icmp eq i64 %t0, 1",
        "  %s0_afok = and i1 %is_paf0, %s0_rsmi",
        "  br i1 %s0_afok, label %do_s0_af, label %chk_hp0_sq",
        "do_s0_af:",
        "  %s0_af_raw = ashr i64 %rcvr, 3",
        "  %s0_af_dbl = sitofp i64 %s0_af_raw to double",
    ])
    s0_af_enc, _, _ = emit_sfloat_encode_ir(out, tg0, "%s0_af_dbl", "s0_af_ok", "slow")
    out.extend([
        f"  ret i64 {s0_af_enc}",
        "chk_hp0_sq:",
    ])
    psq0_v = emit_load_vm(tg0, "i64", off_prim_sf_sqrt)
    out.extend([
        f"  %is_psq0 = icmp eq i64 {pf0_v}, {psq0_v}",
        "  %s0_rsf = icmp eq i64 %t0, 4",
        "  %s0_sqok = and i1 %is_psq0, %s0_rsf",
        "  br i1 %s0_sqok, label %do_s0_sq, label %slow",
        "do_s0_sq:",
    ])
    s0_sq_x = emit_sfloat_decode_ir(out, tg0, "%rcvr")
    out.extend([
        f"  %s0_sq_ge0 = fcmp oge double {s0_sq_x}, 0.0",
        "  br i1 %s0_sq_ge0, label %do_s0_sq2, label %slow, !prof !0",
        "do_s0_sq2:",
        f"  %s0_sq_r = call double @llvm.sqrt.f64(double {s0_sq_x})",
    ])
    s0_sq_enc, _, _ = emit_sfloat_encode_ir(out, tg0, "%s0_sq_r", "s0_sq_ok", "slow")
    out.extend([
        f"  ret i64 {s0_sq_enc}",
        "do_q0:",
        f"  %q0_iv = icmp uge i64 {pf0_v}, 264",
        "  br i1 %q0_iv, label %q0_ldiv, label %q0_const, !prof !0",
        "q0_ldiv:",
        "  %q0_isctx = icmp eq i32 %ctag, 36",
        f"  %q0_le266 = icmp ule i64 {pf0_v}, 266",
        "  %q0_ctxbad = and i1 %q0_isctx, %q0_le266",
        "  br i1 %q0_ctxbad, label %slow, label %q0_ldiv_ok, !prof !1",
        "q0_ldiv_ok:",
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
    if use_jit:
        hc0_v = ah.ld(out, tg0, "i32", e0_a, 52, 4)
        e0_ptr_tu = ah.to_ptr(out, tg0, e0_a, 0)
        out.extend([
            f"  %is_aot0 = icmp slt i32 {hc0_v}, -1",
            "  br i1 %is_aot0, label %chk_tu0, label %slow, !prof !0",
            "chk_tu0:",
            f"  %tu0_cnt = and i32 {hc0_v}, 2130706432",
            "  %has_tu0 = icmp ne i32 %tu0_cnt, 0",
            "  br i1 %has_tu0, label %dec_tu0, label %ld_fn0, !prof !1",
            "dec_tu0:",
            f"  %hc0_new = sub i32 {hc0_v}, 16777216",
        ])
        ah.st(out, tg0, "i32", "%hc0_new", e0_a, 52, 4)
        out.extend([
            "  %tu0_rem = and i32 %hc0_new, 2130706432",
            "  %do_tu0 = icmp eq i32 %tu0_rem, 0",
            "  br i1 %do_tu0, label %call_tu0, label %ld_fn0, !prof !1",
            "call_tu0:",
            "  %cm0_p = getelementptr inbounds i8, ptr %fp, i64 -8",
            "  %cm0 = load i64, ptr %cm0_p, align 8",
            f"  %tu0_rc = call i32 @llvmir_rt_aot_tierup_jit(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %cm0, ptr {e0_ptr_tu}, i32 0)",
            "  %tu0_stay = icmp ne i32 %tu0_rc, 0",
            "  br i1 %tu0_stay, label %ld_fn0, label %tu0_bail, !prof !1",
            "tu0_bail:",
            f"  ret i64 {AOT_BAILOUT_SENTINEL}",
            "ld_fn0:",
            f"  %aidx0 = and i32 {hc0_v}, 16777215",
            "  %achunk0_i = lshr i32 %aidx0, 8",
            "  %achunk0_i64 = zext i32 %achunk0_i to i64",
            "  %achunk0_pp = getelementptr inbounds [256 x ptr], ptr @llvmir_aot_chunks, i64 0, i64 %achunk0_i64",
            "  %achunk0 = load ptr, ptr %achunk0_pp, align 8",
            "  %aslot0_i = and i32 %aidx0, 255",
            "  %aslot0_i64 = zext i32 %aslot0_i to i64",
            "  %aslot0_off0 = shl nuw nsw i64 %aslot0_i64, 6",
            "  %aslot0_off = add nuw nsw i64 %aslot0_off0, 32",
            "  %afn0_p = getelementptr inbounds i8, ptr %achunk0, i64 %aslot0_off",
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
            "  %hbd0 = sub i32 %hbc0, 1",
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

    # Wrapper @llvmir_aot_closure_val: fast-path in-AOT FullBlockClosure execution when
    # Reflectivity-safe aotFastFlags verifies FullBlockClosure>>value/value:; fallback to send_tag!
    tg2 = TempGen("asd_")
    out.extend([
        "",
        f"define internal i64 @llvmir_aot_closure_val(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i32 %nargs, i32 %depth){nw} {{",
        "entry:",
        f"  %aff_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_AOT_FAST_FLAGS}",
        "  %aff = load i32, ptr %aff_p, align 4",
        "  %bit = shl nuw nsw i32 1, %nargs",
        "  %aff_m = and i32 %aff, %bit",
        "  %aff_ok = icmp ne i32 %aff_m, 0",
        f"  %dok = icmp ult i32 %depth, {AOT_MAX_DEPTH}",
        "  %fast0 = and i1 %aff_ok, %dok",
        "  br i1 %fast0, label %chk_r, label %slow, !prof !0",
        "chk_r:",
        "  %na64_f = zext i32 %nargs to i64",
        "  %rp_f = getelementptr inbounds i64, ptr %sp, i64 %na64_f",
        "  %rcvr_f = load i64, ptr %rp_f, align 8",
        "  %rt_f = and i64 %rcvr_f, 7",
        "  %rp_ok = icmp eq i64 %rt_f, 0",
        "  br i1 %rp_ok, label %chk_ci, label %slow, !prof !0",
        "chk_ci:",
    ])
    cl_ra = ah.oop_to_addr(out, tg2, "%rcvr_f")
    cl_rh = ah.ld(out, tg2, "i32", cl_ra, 0, 4)
    out.extend([
        f"  %cl_ci = and i32 {cl_rh}, 4194303",
        "  %is_fcl0 = icmp eq i32 %cl_ci, 38",
        f"  %cl_cclp = getelementptr inbounds i8, ptr %vm, i64 {OFF_CLEAN_CL_CI}",
        "  %cl_ccl = load i32, ptr %cl_cclp, align 4",
        "  %is_ccl = icmp eq i32 %cl_ci, %cl_ccl",
        "  %is_fcl = or i1 %is_fcl0, %is_ccl",
        "  br i1 %is_fcl, label %do_fast, label %slow, !prof !0",
        "do_fast:",
        "  %fres = call i64 @llvmir_aot_exec_closure(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %rcvr_f, i32 %nargs, i32 %depth)",
        f"  %fdec = icmp eq i64 %fres, {AOT_DECLINE_SENTINEL}",
        "  br i1 %fdec, label %slow, label %ret_fast, !prof !1",
        "ret_fast:",
        "  ret i64 %fres",
        "slow:",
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

    # Shared Compact In-AOT FullBlockClosure Runner (@llvmir_aot_exec_closure)
    # + Pure-Leaf Block Scanner & Zero-Frame Evaluator (@llvmir_aot_scan_leaf / @llvmir_aot_eval_leaf)
    out.append(emit_aot_exec_closure_helper(target, address32, use_jit))
    out.append(emit_aot_leaf_block_helpers(target, address32))
    return "\n".join(out)


def emit_aot_exec_closure_helper(target: str, address32: bool, with_jit: bool) -> str:
    """Emit shared compact in-AOT FullBlockClosure runner (@llvmir_aot_exec_closure).
    Returns:
      - Normal Spur64 Oop result if block completed locally (93/94 on unmarried frame)
      - AOT_DECLINE_SENTINEL (15) if declined BEFORE frame push (fall back to c_prim:)
      - AOT_BAILOUT_SENTINEL (7) if bailed out to Pass 1 AFTER frame push (out_* populated).
    """
    ah = AddrHelper(address32)
    is_wasm = target == "wasm64"
    nw = "" if is_wasm else " nounwind"
    tg = TempGen("cl_")
    out: List[str] = []

    def ld_vm(ty: str, off: int, align: int = 8, dst: Optional[str] = None) -> str:
        p = tg.next("vmp")
        r = dst or tg.next("vmv")
        out.append(f"  {p} = getelementptr inbounds i8, ptr %vm, i64 {off}")
        out.append(f"  {r} = load {ty}, ptr {p}, align {align}")
        return r

    out.extend([
        "",
        f"define internal i64 @llvmir_aot_exec_closure(ptr %vm, ptr %caller_ip, ptr %caller_sp, ptr %caller_fp, i64 %closure, i32 %nargs, i32 %depth) noinline{nw} {{",
        "entry:",
        "  %estk = alloca [16 x i64], align 8",
        "  %na64 = zext i32 %nargs to i64",
        "  %exp_na0 = shl nuw nsw i64 %na64, 3",
        "  %exp_na = or i64 %exp_na0, 1",
    ])
    cl_a = ah.oop_to_addr(out, tg, "%closure")
    c_na = ah.ld(out, tg, "i64", cl_a, 24, 8)
    ns8 = ah.ld(out, tg, "i8", cl_a, 7, 1)
    cb0 = ah.ld(out, tg, "i64", cl_a, 16, 8)
    br0 = ah.ld(out, tg, "i64", cl_a, 32, 8)
    out.extend([
        f"  %ok_na = icmp eq i64 {c_na}, %exp_na",
        f"  %ns_z = zext i8 {ns8} to i32",
        "  %ok_ns0 = icmp uge i32 %ns_z, 4",
        "  %ok_ns1 = icmp ule i32 %ns_z, 12",
        "  %ok_ns = and i1 %ok_ns0, %ok_ns1",
        f"  %cb_t = and i64 {cb0}, 7",
        "  %ok_cb0 = icmp eq i64 %cb_t, 0",
        "  %ok_01 = and i1 %ok_na, %ok_ns",
        "  %ok_02 = and i1 %ok_01, %ok_cb0",
        "  br i1 %ok_02, label %chk_cb, label %decline, !prof !0",
        "chk_cb:",
    ])
    cb0_a = ah.oop_to_addr(out, tg, cb0)
    cb0_h = ah.ld(out, tg, "i32", cb0_a, 0, 4)
    cb0_ns8 = ah.ld(out, tg, "i8", cb0_a, 7, 1)
    cb0_hd = ah.ld(out, tg, "i64", cb0_a, 8, 8)
    out.extend([
        f"  %cb_f0 = lshr i32 {cb0_h}, 24",
        "  %cb_f = and i32 %cb_f0, 31",
        "  %ok_cbf = icmp uge i32 %cb_f, 24",
        f"  %ok_sista = icmp slt i64 {cb0_hd}, 0",
        f"  %has_p = and i64 {cb0_hd}, 524288",
        "  %no_p = icmp eq i64 %has_p, 0",
        f"  %nt0 = lshr i64 {cb0_hd}, 21",
        "  %nt64 = and i64 %nt0, 63",
        "  %nt = trunc i64 %nt64 to i32",
        "  %nc = sub nsw i32 %ns_z, 4",
        "  %na_nc = add nuw nsw i32 %nargs, %nc",
        "  %ok_nt0 = icmp ule i32 %na_nc, %nt",
        "  %ok_nt1 = icmp ule i32 %nt, 16",
        # Only flat-switch small blocks (<= 28 bytes); large Opal/Bloc blocks go straight to Pass 1!
        f"  %cb_nsok = icmp ne i8 {cb0_ns8}, -1",
        f"  %cb_ns32 = zext i8 {cb0_ns8} to i32",
        "  %cb_b0 = shl nuw nsw i32 %cb_ns32, 3",
        "  %cb_b1 = add nuw nsw i32 %cb_b0, 8",
        "  %cb_pad = and i32 %cb_f, 7",
        "  %cb_tot = sub nsw i32 %cb_b1, %cb_pad",
        f"  %cb_bcs64 = and i64 {cb0_hd}, 262136",
        "  %cb_bcs0 = trunc i64 %cb_bcs64 to i32",
        "  %cb_bcs_chk = add nuw nsw i32 %cb_bcs0, 16",
        "  %cb_blen = sub nsw i32 %cb_tot, %cb_bcs_chk",
        "  %ok_blen = icmp ule i32 %cb_blen, 28",
        "  %ok_c1 = and i1 %ok_cbf, %ok_sista",
        "  %ok_c2 = and i1 %no_p, %ok_nt0",
        "  %ok_c3 = and i1 %ok_c1, %ok_c2",
        "  %ok_c4 = and i1 %ok_nt1, %cb_nsok",
        "  %ok_c5 = and i1 %ok_c4, %ok_blen",
        "  %ok_c = and i1 %ok_c3, %ok_c5",
        "  br i1 %ok_c, label %chk_br, label %decline, !prof !0",
        "chk_br:",
        f"  %br_t = and i64 {br0}, 7",
        "  %br_isp = icmp eq i64 %br_t, 0",
        "  br i1 %br_isp, label %chk_brfwd, label %chk_lim",
        "chk_brfwd:",
    ])
    br0_a = ah.oop_to_addr(out, tg, br0)
    br0_h = ah.ld(out, tg, "i32", br0_a, 0, 4)
    out.extend([
        f"  %br_fm = and i32 {br0_h}, 4194295",
        "  %br_fwd = icmp eq i32 %br_fm, 0",
        "  br i1 %br_fwd, label %decline, label %chk_lim, !prof !1",
        "chk_lim:",
        "  %extra = sub nsw i32 %nt, %nargs",
        "  %extra64 = zext i32 %extra to i64",
        "  %extra_b = shl nuw nsw i64 %extra64, 3",
        "  %tot_b = add nuw nsw i64 %extra_b, 48",
        "  %neg_tot = sub nsw i64 0, %tot_b",
        "  %sp_base = getelementptr inbounds i8, ptr %caller_sp, i64 %neg_tot",
    ])
    limp_v = ld_vm("ptr", OFF_STACK_LIM_P)
    if is_wasm:
        out.extend([
            "  %hbc0 = load i32, ptr @ioHeartbeatPollCountdown, align 4",
            "  %hbd0 = sub i32 %hbc0, 1",
            "  store i32 %hbd0, ptr @ioHeartbeatPollCountdown, align 4",
            "  %hbdue0 = icmp slt i32 %hbd0, 0",
            f"  %lim0 = load ptr, ptr {limp_v}, align 8",
            "  %ovf0 = icmp ult ptr %sp_base, %lim0",
            "  %need_ovf0 = or i1 %hbdue0, %ovf0",
        ])
    else:
        out.extend([
            f"  %lim0 = load volatile ptr, ptr {limp_v}, align 8",
            "  %need_ovf0 = icmp ult ptr %sp_base, %lim0",
        ])
    out.extend([
        "  br i1 %need_ovf0, label %decline, label %push_frame, !prof !1",
        "decline:",
        f"  ret i64 {AOT_DECLINE_SENTINEL}",
        "push_frame:",
    ])
    vm_nil = ld_vm("i64", OFF_NIL, dst="%vm_nil")
    vm_true = ld_vm("i64", OFF_TRUE, dst="%vm_true")
    vm_false = ld_vm("i64", OFF_FALSE, dst="%vm_false")
    out.extend([
        "  %sp1 = getelementptr inbounds i8, ptr %caller_sp, i64 -48",
        "  %f40 = getelementptr inbounds i8, ptr %sp1, i64 40",
        "  store ptr %caller_ip, ptr %f40, align 8",
        "  %bfp = getelementptr inbounds i8, ptr %sp1, i64 32",
        "  store ptr %caller_fp, ptr %bfp, align 8",
        "  %f24 = getelementptr inbounds i8, ptr %sp1, i64 24",
        f"  store i64 {cb0}, ptr %f24, align 8",
        "  %f16 = getelementptr inbounds i8, ptr %sp1, i64 16",
        "  store i64 %vm_nil, ptr %f16, align 8",
        "  %fl_na = shl nuw nsw i64 %na64, 8",
        "  %fl_v = or i64 %fl_na, 16777217",
        "  %f8 = getelementptr inbounds i8, ptr %sp1, i64 8",
        "  store i64 %fl_v, ptr %f8, align 8",
        f"  store i64 {br0}, ptr %sp1, align 8",
        "  %has_nc = icmp ne i32 %nc, 0",
        "  br i1 %has_nc, label %copy_loop, label %after_copy",
        "copy_loop:",
        "  %ci = phi i32 [ 0, %push_frame ], [ %ci1, %copy_loop ]",
        "  %ci64 = zext i32 %ci to i64",
        "  %coff0 = shl nuw nsw i64 %ci64, 3",
        "  %coff = add nuw nsw i64 %coff0, 40",
    ])
    cp_a = ah.add_i64(out, tg, cl_a, "%coff")
    cv = ah.ld(out, tg, "i64", cp_a, 0, 8)
    out.extend([
        "  %ci_m1 = sub nsw i64 -1, %ci64",
        "  %sp_cp = getelementptr inbounds i64, ptr %sp1, i64 %ci_m1",
        f"  store i64 {cv}, ptr %sp_cp, align 8",
        "  %ci1 = add nuw nsw i32 %ci, 1",
        "  %c_done = icmp eq i32 %ci1, %nc",
        "  br i1 %c_done, label %after_copy, label %copy_loop",
        "after_copy:",
        "  %nn = sub nsw i32 %nt, %na_nc",
        "  %has_nn = icmp ne i32 %nn, 0",
        "  br i1 %has_nn, label %nil_pre, label %loop_init",
        "nil_pre:",
        "  %nc64 = zext i32 %nc to i64",
        "  %neg_nc = sub nsw i64 0, %nc64",
        "  %sp_c_end = getelementptr inbounds i64, ptr %sp1, i64 %neg_nc",
        "  br label %nil_loop",
        "nil_loop:",
        "  %ni = phi i32 [ 0, %nil_pre ], [ %ni1, %nil_loop ]",
        "  %ni64 = zext i32 %ni to i64",
        "  %ni_m1 = sub nsw i64 -1, %ni64",
        "  %sp_np = getelementptr inbounds i64, ptr %sp_c_end, i64 %ni_m1",
        "  store i64 %vm_nil, ptr %sp_np, align 8",
        "  %ni1 = add nuw nsw i32 %ni, 1",
        "  %n_done = icmp eq i32 %ni1, %nn",
        "  br i1 %n_done, label %loop_init, label %nil_loop",
        "loop_init:",
        f"  %bcs64 = and i64 {cb0_hd}, 262136",
        "  %bcs0 = trunc i64 %bcs64 to i32",
        "  %bcs = add nuw nsw i32 %bcs0, 16",
        "  br label %dispatch",
        # Main compact SistaV1 block bytecode loop
        "dispatch:",
        "  %cb = phi i64 [ " + cb0 + ", %loop_init ], [ %cb_next, %next_op ]",
        "  %br = phi i64 [ " + br0 + ", %loop_init ], [ %br_next, %next_op ]",
        "  %pc = phi i32 [ %bcs, %loop_init ], [ %pc_next, %next_op ]",
        "  %d = phi i32 [ 0, %loop_init ], [ %d_next, %next_op ]",
        "  %ext_a = phi i32 [ 0, %loop_init ], [ %ext_a_next, %next_op ]",
        "  %ext_b = phi i64 [ 0, %loop_init ], [ %ext_b_next, %next_op ]",
        "  %has_ext = phi i32 [ 0, %loop_init ], [ %has_ext_next, %next_op ]",
        "  %op_start = phi i32 [ %bcs, %loop_init ], [ %op_start_next, %next_op ]",
    ])
    cb_a = ah.oop_to_addr(out, tg, "%cb")
    bc_a = ah.add_i32(out, tg, cb_a, "%pc")
    op8 = ah.ld(out, tg, "i8", bc_a, 0, 1)
    sw_cases: List[str] = []
    for k in range(0, 16):
        sw_cases.append(f"    i32 {k}, label %op_push_ivar")
    for k in range(16, 32):
        sw_cases.append(f"    i32 {k}, label %op_push_litvar")
    for k in range(32, 64):
        sw_cases.append(f"    i32 {k}, label %op_push_lit")
    for k in range(64, 76):
        sw_cases.append(f"    i32 {k}, label %op_push_temp")
    for k in range(128, 176):
        sw_cases.append(f"    i32 {k}, label %op_send_lit")
    for k in range(176, 184):
        sw_cases.append(f"    i32 {k}, label %sj_uncond")
    for k in range(184, 200):
        sw_cases.append(f"    i32 {k}, label %sj_cond")
    for k in range(200, 208):
        sw_cases.append(f"    i32 {k}, label %siv_short")
    for k in range(208, 216):
        sw_cases.append(f"    i32 {k}, label %stmp_short")
    out.extend([
        f"  %op = zext i8 {op8} to i32",
        "  switch i32 %op, label %bail_generic [",
        *sw_cases,
        "    i32 76, label %op_push_rcvr",
        "    i32 77, label %op_push_true",
        "    i32 78, label %op_push_false",
        "    i32 79, label %op_push_nil",
        "    i32 80, label %op_push_0",
        "    i32 81, label %op_push_1",
        "    i32 83, label %op_dup",
        "    i32 93, label %op_ret_nil",
        "    i32 94, label %op_ret_top",
        "    i32 95, label %op_nop",
        "    i32 96, label %op_arith_add",
        "    i32 97, label %op_arith_sub",
        "    i32 98, label %op_cmp",
        "    i32 99, label %op_cmp",
        "    i32 100, label %op_cmp",
        "    i32 101, label %op_cmp",
        "    i32 102, label %op_cmp",
        "    i32 103, label %op_cmp",
        "    i32 104, label %op_arith_mul",
        "    i32 107, label %op_make_point",
        "    i32 110, label %op_bitand",
        "    i32 111, label %op_bitor",
        "    i32 112, label %op_send_sp1",
        "    i32 113, label %op_send_sp2",
        "    i32 114, label %op_send_sp0",
        "    i32 118, label %op_ident",
        "    i32 119, label %op_send_sp0",
        "    i32 120, label %op_ident",
        "    i32 121, label %op_val0",
        "    i32 122, label %op_val1",
        "    i32 126, label %op_point_xy",
        "    i32 127, label %op_point_xy",
        "    i32 216, label %op_pop",
        "    i32 224, label %op_ext_a",
        "    i32 225, label %op_ext_b",
        "    i32 226, label %op_push_ivar_u8",
        "    i32 227, label %op_push_litvar_u8",
        "    i32 228, label %op_push_lit_u8",
        "    i32 229, label %op_push_temp_u8",
        "    i32 232, label %op_push_int_u8",
        "    i32 233, label %op_push_char_u8",
        "    i32 234, label %op_send_ext",
        "    i32 237, label %op_jump_u8",
        "    i32 238, label %op_jcond_u8",
        "    i32 239, label %op_jcond_u8",
        "    i32 240, label %op_st_ivar_u8",
        "    i32 242, label %op_st_temp_u8",
        "    i32 243, label %op_st_ivar_u8",
        "    i32 245, label %op_st_temp_u8",
        "    i32 251, label %op_push_rem_temp",
        "    i32 252, label %op_st_rem_temp",
        "    i32 253, label %op_st_rem_temp",
        "  ]",
    ])

    # Common helper: push value `%val` at `%estk[%d]` and advance pc by `step`
    out.extend([
        "do_push:",
        "  %pv = phi i64 [ %br, %op_push_rcvr ], [ %vm_true, %op_push_true ], [ %vm_false, %op_push_false ], [ %vm_nil, %op_push_nil ], [ 1, %op_push_0 ], [ 9, %op_push_1 ], [ %dup_v, %op_dup ], [ %iv_val, %iv_ld ], [ %lv_val, %lv_ld ], [ %lit_val, %lit_do ], [ %tv_val, %tmp_do ], [ %int_smi, %op_push_int_u8 ], [ %ch_oop, %op_push_char_u8 ], [ %rt_val, %op_push_rem_temp ]",
        "  %pstep = phi i32 [ 1, %op_push_rcvr ], [ 1, %op_push_true ], [ 1, %op_push_false ], [ 1, %op_push_nil ], [ 1, %op_push_0 ], [ 1, %op_push_1 ], [ 1, %op_dup ], [ %iv_step, %iv_ld ], [ %lv_step, %lv_ld ], [ %lit_step, %lit_do ], [ %tmp_step, %tmp_do ], [ 2, %op_push_int_u8 ], [ 2, %op_push_char_u8 ], [ 3, %op_push_rem_temp ]",
        "  %d_ov = icmp uge i32 %d, 16",
        "  br i1 %d_ov, label %bail_generic, label %do_push_ok, !prof !1",
        "do_push_ok:",
        "  %d64_p = zext i32 %d to i64",
        "  %ep_p = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i64 %d64_p",
        "  store i64 %pv, ptr %ep_p, align 8",
        "  %d_p1 = add nuw nsw i32 %d, 1",
        "  %pc_p1 = add nuw nsw i32 %pc, %pstep",
        "  br label %next_op",

        # Push constants & dup
        "op_push_rcvr:",
        "  br label %do_push",
        "op_push_true:",
        "  br label %do_push",
        "op_push_false:",
        "  br label %do_push",
        "op_push_nil:",
        "  br label %do_push",
        "op_push_0:",
        "  br label %do_push",
        "op_push_1:",
        "  br label %do_push",
        "op_dup:",
        "  %dup_i = add nsw i32 %d, -1",
        "  %dup_i64 = zext i32 %dup_i to i64",
        "  %dup_p = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i64 %dup_i64",
        "  %dup_v = load i64, ptr %dup_p, align 8",
        "  br label %do_push",

        # Push ivar (0..15 and 226)
        "op_push_ivar:",
        "  br label %iv_do",
        "op_push_ivar_u8:",
    ])
    iv_b1 = ah.ld(out, tg, "i8", bc_a, 1, 1)
    out.extend([
        f"  %iv_u = zext i8 {iv_b1} to i32",
        "  %iv_ea = shl i32 %ext_a, 8",
        "  %iv_ex = or i32 %iv_ea, %iv_u",
        "  br label %iv_do",
        "iv_do:",
        "  %iv_idx = phi i32 [ %op, %op_push_ivar ], [ %iv_ex, %op_push_ivar_u8 ]",
        "  %iv_step = phi i32 [ 1, %op_push_ivar ], [ 2, %op_push_ivar_u8 ]",
        "  %iv_le2 = icmp ule i32 %iv_idx, 2",
        "  br i1 %iv_le2, label %iv_chk_ctx, label %iv_ld",
        "iv_chk_ctx:",
    ])
    br_a = ah.oop_to_addr(out, tg, "%br")
    br_h = ah.ld(out, tg, "i32", br_a, 0, 4)
    out.extend([
        f"  %br_ci = and i32 {br_h}, 4194303",
        "  %is_ctx = icmp eq i32 %br_ci, 36",
        "  br i1 %is_ctx, label %bail_generic, label %iv_ld, !prof !1",
        "iv_ld:",
        "  %iv_i64 = zext i32 %iv_idx to i64",
        "  %iv_o0 = shl nuw nsw i64 %iv_i64, 3",
        "  %iv_o = add nuw nsw i64 %iv_o0, 8",
    ])
    br_a2 = ah.oop_to_addr(out, tg, "%br")
    iv_p = ah.add_i64(out, tg, br_a2, "%iv_o")
    ah.ld(out, tg, "i64", iv_p, 0, 8, dst="%iv_val")
    out.extend([
        "  br label %do_push",

        # Push litVar (16..31 and 227)
        "op_push_litvar:",
        "  %lv_i0 = sub nsw i32 %op, 16",
        "  br label %lv_do",
        "op_push_litvar_u8:",
    ])
    lv_b1 = ah.ld(out, tg, "i8", bc_a, 1, 1)
    out.extend([
        f"  %lv_u = zext i8 {lv_b1} to i32",
        "  %lv_ea = shl i32 %ext_a, 8",
        "  %lv_ex = or i32 %lv_ea, %lv_u",
        "  br label %lv_do",
        "lv_do:",
        "  %lv_idx = phi i32 [ %lv_i0, %op_push_litvar ], [ %lv_ex, %op_push_litvar_u8 ]",
        "  %lv_step = phi i32 [ 1, %op_push_litvar ], [ 2, %op_push_litvar_u8 ]",
        "  %lv_i64 = zext i32 %lv_idx to i64",
        "  %lv_o0 = shl nuw nsw i64 %lv_i64, 3",
        "  %lv_o = add nuw nsw i64 %lv_o0, 16",
    ])
    lv_lp = ah.add_i64(out, tg, cb_a, "%lv_o")
    lv_oop = ah.ld(out, tg, "i64", lv_lp, 0, 8)
    out.extend([
        f"  %lv_t = and i64 {lv_oop}, 7",
        "  %lv_isp = icmp eq i64 %lv_t, 0",
        "  br i1 %lv_isp, label %lv_chk, label %bail_generic, !prof !0",
        "lv_chk:",
    ])
    lv_a = ah.oop_to_addr(out, tg, lv_oop)
    lv_h = ah.ld(out, tg, "i32", lv_a, 0, 4)
    out.extend([
        f"  %lv_fm = and i32 {lv_h}, 4194295",
        "  %lv_fwd = icmp eq i32 %lv_fm, 0",
        "  br i1 %lv_fwd, label %bail_generic, label %lv_ld, !prof !1",
        "lv_ld:",
    ])
    ah.ld(out, tg, "i64", lv_a, 16, 8, dst="%lv_val")
    out.extend([
        "  br label %do_push",

        # Push literal (32..63 and 228)
        "op_push_lit:",
        "  %lit_i0 = sub nsw i32 %op, 32",
        "  br label %lit_do",
        "op_push_lit_u8:",
    ])
    lit_b1 = ah.ld(out, tg, "i8", bc_a, 1, 1)
    out.extend([
        f"  %lit_u = zext i8 {lit_b1} to i32",
        "  %lit_ea = shl i32 %ext_a, 8",
        "  %lit_ex = or i32 %lit_ea, %lit_u",
        "  br label %lit_do",
        "lit_do:",
        "  %lit_idx = phi i32 [ %lit_i0, %op_push_lit ], [ %lit_ex, %op_push_lit_u8 ]",
        "  %lit_step = phi i32 [ 1, %op_push_lit ], [ 2, %op_push_lit_u8 ]",
        "  %lit_i64 = zext i32 %lit_idx to i64",
        "  %lit_o0 = shl nuw nsw i64 %lit_i64, 3",
        "  %lit_o = add nuw nsw i64 %lit_o0, 16",
    ])
    lit_p = ah.add_i64(out, tg, cb_a, "%lit_o")
    ah.ld(out, tg, "i64", lit_p, 0, 8, dst="%lit_val")
    out.extend([
        "  br label %do_push",

        # Push temp (64..75 and 229)
        "op_push_temp:",
        "  %tmp_i0 = sub nsw i32 %op, 64",
        "  br label %tmp_do",
        "op_push_temp_u8:",
    ])
    tmp_b1 = ah.ld(out, tg, "i8", bc_a, 1, 1)
    out.extend([
        f"  %tmp_u = zext i8 {tmp_b1} to i32",
        "  br label %tmp_do",
        "tmp_do:",
        "  %tmp_idx = phi i32 [ %tmp_i0, %op_push_temp ], [ %tmp_u, %op_push_temp_u8 ]",
        "  %tmp_step = phi i32 [ 1, %op_push_temp ], [ 2, %op_push_temp_u8 ]",
        "  %tmp_isarg = icmp ult i32 %tmp_idx, %nargs",
        "  %tmp_diff_a = sub nsw i32 %nargs, %tmp_idx",
        "  %tmp_diff_t = sub nsw i32 %tmp_idx, %nargs",
        "  %tmp_oa0 = shl nsw i32 %tmp_diff_a, 3",
        "  %tmp_oa = add nsw i32 %tmp_oa0, 8",
        "  %tmp_ot0 = shl nsw i32 %tmp_diff_t, 3",
        "  %tmp_ot = sub nsw i32 -40, %tmp_ot0",
        "  %tmp_off32 = select i1 %tmp_isarg, i32 %tmp_oa, i32 %tmp_ot",
        "  %tmp_off = sext i32 %tmp_off32 to i64",
        "  %tmp_p = getelementptr inbounds i8, ptr %bfp, i64 %tmp_off",
        "  %tv_val = load i64, ptr %tmp_p, align 8",
        "  br label %do_push",

        # Push int / char u8 (232, 233)
        "op_push_int_u8:",
    ])
    pi_b1 = ah.ld(out, tg, "i8", bc_a, 1, 1)
    out.extend([
        f"  %pi_u = zext i8 {pi_b1} to i64",
        "  %pi_eb = shl i64 %ext_b, 8",
        "  %pi_v64 = add i64 %pi_u, %pi_eb",
        "  %pi_sh = shl i64 %pi_v64, 3",
        "  %int_smi = or i64 %pi_sh, 1",
        "  br label %do_push",
        "op_push_char_u8:",
    ])
    pc_b1 = ah.ld(out, tg, "i8", bc_a, 1, 1)
    out.extend([
        f"  %pch_u = zext i8 {pc_b1} to i32",
        "  %pch_ea = shl i32 %ext_a, 8",
        "  %pch_v32 = or i32 %pch_ea, %pch_u",
        "  %pch_v64 = zext i32 %pch_v32 to i64",
        "  %pch_sh = shl i64 %pch_v64, 3",
        "  %ch_oop = or i64 %pch_sh, 2",
        "  br label %do_push",

        # Local block returns (93 = returnNilBlock, 94 = returnTopBlock)
        "op_ret_nil:",
        "  br label %do_blk_ret",
        "op_ret_top:",
        "  %rt_empty = icmp eq i32 %d, 0",
        "  br i1 %rt_empty, label %bail_generic, label %op_ret_top_ok, !prof !1",
        "op_ret_top_ok:",
        "  %rt_i = add nsw i32 %d, -1",
        "  %rt_i64 = zext i32 %rt_i to i64",
        "  %rt_p = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i64 %rt_i64",
        "  %rt_v = load i64, ptr %rt_p, align 8",
        "  br label %do_blk_ret",
        "do_blk_ret:",
        "  %ret_v = phi i64 [ %vm_nil, %op_ret_nil ], [ %rt_v, %op_ret_top_ok ]",
        "  %fl_p_ret = getelementptr inbounds i8, ptr %bfp, i64 -24",
        "  %fl_ret = load i32, ptr %fl_p_ret, align 4",
        "  %has_ctx = and i32 %fl_ret, 65536",
        "  %unmarried = icmp eq i32 %has_ctx, 0",
        "  br i1 %unmarried, label %ret_fast, label %bail_generic, !prof !0",
        "ret_fast:",
        "  ret i64 %ret_v",

        "op_nop:",
        "  %pc_nop = add nuw nsw i32 %pc, 1",
        "  br label %next_op",

        # SmallInt fast arithmetic: + (96), - (97), * (104), bitAnd (110), bitOr (111)
        "op_arith_add:",
        "  %a_d1 = add nsw i32 %d, -1",
        "  %a_d2 = add nsw i32 %d, -2",
        "  %a_p1 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %a_d1",
        "  %a_p2 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %a_d2",
        "  %a_rhs = load i64, ptr %a_p1, align 8",
        "  %a_lhs = load i64, ptr %a_p2, align 8",
        "  %a_b = and i64 %a_lhs, %a_rhs",
        "  %a_smi = and i64 %a_b, 1",
        "  %a_ok = icmp ne i64 %a_smi, 0",
        "  br i1 %a_ok, label %add_smi, label %op_send_sp1, !prof !0",
        "add_smi:",
        "  %a_r0 = add i64 %a_rhs, -1",
        "  %a_ov = call { i64, i1 } @llvm.sadd.with.overflow.i64(i64 %a_lhs, i64 %a_r0)",
        "  %a_res = extractvalue { i64, i1 } %a_ov, 0",
        "  %a_fl = extractvalue { i64, i1 } %a_ov, 1",
        "  br i1 %a_fl, label %op_send_sp1, label %bin_store, !prof !1",

        "op_arith_sub:",
        "  %s_d1 = add nsw i32 %d, -1",
        "  %s_d2 = add nsw i32 %d, -2",
        "  %s_p1 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %s_d1",
        "  %s_p2 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %s_d2",
        "  %s_rhs = load i64, ptr %s_p1, align 8",
        "  %s_lhs = load i64, ptr %s_p2, align 8",
        "  %s_b = and i64 %s_lhs, %s_rhs",
        "  %s_smi = and i64 %s_b, 1",
        "  %s_ok = icmp ne i64 %s_smi, 0",
        "  br i1 %s_ok, label %sub_smi, label %op_send_sp1, !prof !0",
        "sub_smi:",
        "  %s_r0 = add i64 %s_rhs, -1",
        "  %s_ov = call { i64, i1 } @llvm.ssub.with.overflow.i64(i64 %s_lhs, i64 %s_r0)",
        "  %s_res = extractvalue { i64, i1 } %s_ov, 0",
        "  %s_fl = extractvalue { i64, i1 } %s_ov, 1",
        "  br i1 %s_fl, label %op_send_sp1, label %bin_store, !prof !1",

        "op_arith_mul:",
        "  %m_d1 = add nsw i32 %d, -1",
        "  %m_d2 = add nsw i32 %d, -2",
        "  %m_p1 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %m_d1",
        "  %m_p2 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %m_d2",
        "  %m_rhs = load i64, ptr %m_p1, align 8",
        "  %m_lhs = load i64, ptr %m_p2, align 8",
        "  %m_b = and i64 %m_lhs, %m_rhs",
        "  %m_smi = and i64 %m_b, 1",
        "  %m_ok = icmp ne i64 %m_smi, 0",
        "  br i1 %m_ok, label %mul_smi, label %op_send_sp1, !prof !0",
        "mul_smi:",
        "  %m_lv = ashr i64 %m_lhs, 3",
        "  %m_rv = ashr i64 %m_rhs, 3",
        "  %m_ov = call { i64, i1 } @llvm.smul.with.overflow.i64(i64 %m_lv, i64 %m_rv)",
        "  %m_p = extractvalue { i64, i1 } %m_ov, 0",
        "  %m_fl0 = extractvalue { i64, i1 } %m_ov, 1",
        "  %m_hi = ashr i64 %m_p, 60",
        "  %m_hi1 = add i64 %m_hi, 1",
        "  %m_fl1 = icmp ugt i64 %m_hi1, 1",
        "  %m_fl = or i1 %m_fl0, %m_fl1",
        "  %m_sh = shl i64 %m_p, 3",
        "  %m_res = or i64 %m_sh, 1",
        "  br i1 %m_fl, label %op_send_sp1, label %bin_store, !prof !1",

        "op_bitand:",
        "  %ba_d1 = add nsw i32 %d, -1",
        "  %ba_d2 = add nsw i32 %d, -2",
        "  %ba_p1 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %ba_d1",
        "  %ba_p2 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %ba_d2",
        "  %ba_rhs = load i64, ptr %ba_p1, align 8",
        "  %ba_lhs = load i64, ptr %ba_p2, align 8",
        "  %ba_res = and i64 %ba_lhs, %ba_rhs",
        "  %ba_smi = and i64 %ba_res, 1",
        "  %ba_ok = icmp ne i64 %ba_smi, 0",
        "  br i1 %ba_ok, label %bin_store, label %op_send_sp1, !prof !0",

        "op_bitor:",
        "  %bo_d1 = add nsw i32 %d, -1",
        "  %bo_d2 = add nsw i32 %d, -2",
        "  %bo_p1 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %bo_d1",
        "  %bo_p2 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %bo_d2",
        "  %bo_rhs = load i64, ptr %bo_p1, align 8",
        "  %bo_lhs = load i64, ptr %bo_p2, align 8",
        "  %bo_b = and i64 %bo_lhs, %bo_rhs",
        "  %bo_smi = and i64 %bo_b, 1",
        "  %bo_ok = icmp ne i64 %bo_smi, 0",
        "  %bo_res = or i64 %bo_lhs, %bo_rhs",
        "  br i1 %bo_ok, label %bin_store, label %op_send_sp1, !prof !0",

        # SmallInt comparisons (98..103: <, >, <=, >=, =, ~=)
        "op_cmp:",
        "  %c_d1 = add nsw i32 %d, -1",
        "  %c_d2 = add nsw i32 %d, -2",
        "  %c_p1 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %c_d1",
        "  %c_p2 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %c_d2",
        "  %c_rhs = load i64, ptr %c_p1, align 8",
        "  %c_lhs = load i64, ptr %c_p2, align 8",
        "  %c_b = and i64 %c_lhs, %c_rhs",
        "  %c_smi = and i64 %c_b, 1",
        "  %c_ok = icmp ne i64 %c_smi, 0",
        "  br i1 %c_ok, label %cmp_smi, label %op_send_sp1, !prof !0",
        "cmp_smi:",
        "  %c_lt = icmp slt i64 %c_lhs, %c_rhs",
        "  %c_gt = icmp sgt i64 %c_lhs, %c_rhs",
        "  %c_le = icmp sle i64 %c_lhs, %c_rhs",
        "  %c_ge = icmp sge i64 %c_lhs, %c_rhs",
        "  %c_eq = icmp eq i64 %c_lhs, %c_rhs",
        "  %c_ne = icmp ne i64 %c_lhs, %c_rhs",
        "  %c_o98 = icmp eq i32 %op, 98",
        "  %c_o99 = icmp eq i32 %op, 99",
        "  %c_o100 = icmp eq i32 %op, 100",
        "  %c_o101 = icmp eq i32 %op, 101",
        "  %c_o102 = icmp eq i32 %op, 102",
        "  %cb4 = select i1 %c_o102, i1 %c_eq, i1 %c_ne",
        "  %cb3 = select i1 %c_o101, i1 %c_ge, i1 %cb4",
        "  %cb2 = select i1 %c_o100, i1 %c_le, i1 %cb3",
        "  %cb1 = select i1 %c_o99, i1 %c_gt, i1 %cb2",
        "  %cb0_ = select i1 %c_o98, i1 %c_lt, i1 %cb1",
        "  %c_res = select i1 %cb0_, i64 %vm_true, i64 %vm_false",
        "  br label %bin_store",

        # Inline makePoint (@, op 107)
        "op_make_point:",
        "  %mp_d1 = add nsw i32 %d, -1",
        "  %mp_d2 = add nsw i32 %d, -2",
        "  %mp_p1 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %mp_d1",
        "  %mp_p2 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %mp_d2",
        "  %mp_y = load i64, ptr %mp_p1, align 8",
        "  %mp_x = load i64, ptr %mp_p2, align 8",
        "  %mp_xt = and i64 %mp_x, 5",
        "  %mp_yt = and i64 %mp_y, 5",
        "  %mp_xok = icmp ne i64 %mp_xt, 0",
        "  %mp_yok = icmp ne i64 %mp_yt, 0",
    ])
    mp_phdr = ld_vm("i64", OFF_POINT_HDR)
    mp_fsp = ld_vm("ptr", OFF_FREE_START_P)
    mp_stp = ld_vm("ptr", OFF_SCAV_THR_P)
    out.extend([
        f"  %mp_hok = icmp ne i64 {mp_phdr}, 0",
        "  %mp_ok1 = and i1 %mp_xok, %mp_yok",
        "  %mp_ok = and i1 %mp_ok1, %mp_hok",
        "  br i1 %mp_ok, label %mp_alloc, label %op_send_sp1, !prof !0",
        "mp_alloc:",
        f"  %mp_fs = load i64, ptr {mp_fsp}, align 8",
        f"  %mp_st = load i64, ptr {mp_stp}, align 8",
        "  %mp_nfs = add i64 %mp_fs, 24",
        "  %mp_fit = icmp ule i64 %mp_nfs, %mp_st",
        "  br i1 %mp_fit, label %mp_do, label %op_send_sp1, !prof !0",
        "mp_do:",
        f"  store i64 %mp_nfs, ptr {mp_fsp}, align 8",
    ])
    mp_oa = ah.oop_to_addr(out, tg, "%mp_fs")
    ah.st(out, tg, "i64", mp_phdr, mp_oa, 0, 8)
    ah.st(out, tg, "i64", "%mp_x", mp_oa, 8, 8)
    ah.st(out, tg, "i64", "%mp_y", mp_oa, 16, 8)
    out.extend([
        "  br label %bin_store",

        # == (118) / ~~ (120) with forwarding guard
        "op_ident:",
        "  %id_d1 = add nsw i32 %d, -1",
        "  %id_d2 = add nsw i32 %d, -2",
        "  %id_p1 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %id_d1",
        "  %id_p2 = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %id_d2",
        "  %id_rhs = load i64, ptr %id_p1, align 8",
        "  %id_lhs = load i64, ptr %id_p2, align 8",
        "  %id_lt = and i64 %id_lhs, 7",
        "  %id_lp = icmp eq i64 %id_lt, 0",
        "  br i1 %id_lp, label %id_lfwd, label %id_chkr",
        "id_lfwd:",
    ])
    idl_a = ah.oop_to_addr(out, tg, "%id_lhs")
    idl_h = ah.ld(out, tg, "i32", idl_a, 0, 4)
    out.extend([
        f"  %idl_fm = and i32 {idl_h}, 4194295",
        "  %idl_is = icmp eq i32 %idl_fm, 0",
        "  br i1 %idl_is, label %bail_generic, label %id_chkr, !prof !1",
        "id_chkr:",
        "  %id_rt = and i64 %id_rhs, 7",
        "  %id_rp = icmp eq i64 %id_rt, 0",
        "  br i1 %id_rp, label %id_rfwd, label %id_eval",
        "id_rfwd:",
    ])
    idr_a = ah.oop_to_addr(out, tg, "%id_rhs")
    idr_h = ah.ld(out, tg, "i32", idr_a, 0, 4)
    out.extend([
        f"  %idr_fm = and i32 {idr_h}, 4194295",
        "  %idr_is = icmp eq i32 %idr_fm, 0",
        "  br i1 %idr_is, label %bail_generic, label %id_eval, !prof !1",
        "id_eval:",
        "  %id_eq = icmp eq i64 %id_lhs, %id_rhs",
        "  %id_is_ne = icmp eq i32 %op, 120",
        "  %id_b = xor i1 %id_eq, %id_is_ne",
        "  %id_res = select i1 %id_b, i64 %vm_true, i64 %vm_false",
        "  br label %bin_store",

        # Common store for 2-input -> 1-output inline binary ops
        "bin_store:",
        "  %b_res = phi i64 [ %a_res, %add_smi ], [ %s_res, %sub_smi ], [ %m_res, %mul_smi ], [ %ba_res, %op_bitand ], [ %bo_res, %op_bitor ], [ %c_res, %cmp_smi ], [ %mp_fs, %mp_do ], [ %id_res, %id_eval ]",
        "  %b_dst = add nsw i32 %d, -2",
        "  %b_dp = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %b_dst",
        "  store i64 %b_res, ptr %b_dp, align 8",
        "  %d_bin = add nsw i32 %d, -1",
        "  %pc_bin = add nuw nsw i32 %pc, 1",
        "  br label %next_op",

        # Inline Point>>x (126) and Point>>y (127)
        "op_point_xy:",
        "  %px_i = add nsw i32 %d, -1",
        "  %px_p = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %px_i",
        "  %px_r = load i64, ptr %px_p, align 8",
        "  %px_rt = and i64 %px_r, 7",
        "  %px_rp = icmp eq i64 %px_rt, 0",
    ])
    px_phdr = ld_vm("i64", OFF_POINT_HDR)
    out.extend([
        f"  %px_hok = icmp ne i64 {px_phdr}, 0",
        "  %px_ok0 = and i1 %px_rp, %px_hok",
        "  br i1 %px_ok0, label %px_chk, label %op_send_sp0, !prof !0",
        "px_chk:",
    ])
    px_ra = ah.oop_to_addr(out, tg, "%px_r")
    px_rh = ah.ld(out, tg, "i32", px_ra, 0, 4)
    out.extend([
        f"  %px_rci = and i32 {px_rh}, 4194303",
        f"  %px_ph32 = trunc i64 {px_phdr} to i32",
        "  %px_pci = and i32 %px_ph32, 4194303",
        "  %px_m = icmp eq i32 %px_rci, %px_pci",
        "  br i1 %px_m, label %px_ld, label %op_send_sp0, !prof !0",
        "px_ld:",
        "  %px_isy = icmp eq i32 %op, 127",
        "  %px_off = select i1 %px_isy, i64 16, i64 8",
    ])
    px_ep = ah.add_i64(out, tg, px_ra, "%px_off")
    px_v = ah.ld(out, tg, "i64", px_ep, 0, 8)
    out.extend([
        f"  store i64 {px_v}, ptr %px_p, align 8",
        "  %pc_px = add nuw nsw i32 %pc, 1",
        "  br label %next_op",

        # Pop (216)
        "op_pop:",
        "  %d_pop = add nsw i32 %d, -1",
        "  %pc_pop = add nuw nsw i32 %pc, 1",
        "  br label %next_op",

        # Short jumps & stores (176..215, dispatched directly via flat switch!)
        "sj_uncond:",
        "  %sj_off0 = and i32 %op, 7",
        "  %sj_off = add nuw nsw i32 %sj_off0, 2",
        "  %pc_sju = add nuw nsw i32 %pc, %sj_off",
        "  br label %next_op",
        "sj_cond:",
        "  %sjc_off0 = and i32 %op, 7",
        "  %sjc_off = add nuw nsw i32 %sjc_off0, 1",
        "  %sjc_isf = icmp uge i32 %op, 192",
        "  br label %do_jcond",
        "siv_short:",
        "  %siv_i0 = sub nsw i32 %op, 200",
        "  br label %siv_do",
        "stmp_short:",
        "  %stmp_i0 = sub nsw i32 %op, 208",
        "  br label %stmp_do",

        # Extended jumps (237, 238, 239)
        "op_jump_u8:",
        "  %ju_lo = icmp sge i64 %ext_b, -8388608",
        "  %ju_hi = icmp sle i64 %ext_b, 8388607",
        "  %ju_rng = and i1 %ju_lo, %ju_hi",
        "  br i1 %ju_rng, label %ju_do, label %bail_generic, !prof !0",
        "ju_do:",
    ])
    ju_b1 = ah.ld(out, tg, "i8", bc_a, 1, 1)
    out.extend([
        f"  %ju_u = zext i8 {ju_b1} to i32",
        "  %ju_eb32 = trunc i64 %ext_b to i32",
        "  %ju_eb = shl i32 %ju_eb32, 8",
        "  %ju_off = add i32 %ju_u, %ju_eb",
        "  %ju_isback = icmp slt i32 %ju_off, 0",
        "  %pc_ju_next = add i32 %pc, 2",
        "  %pc_ju_tgt = add i32 %pc_ju_next, %ju_off",
        "  br i1 %ju_isback, label %ju_back, label %next_op",
        "ju_back:",
        "  %jb_d64 = zext i32 %d to i64",
        "  %jb_db = shl nuw nsw i64 %jb_d64, 3",
        "  %jb_ndb = sub nsw i64 0, %jb_db",
        "  %jb_sp = getelementptr inbounds i8, ptr %sp_base, i64 %jb_ndb",
    ])
    if is_wasm:
        out.extend([
            "  %hbc_b = load i32, ptr @ioHeartbeatPollCountdown, align 4",
            "  %hbd_b = sub i32 %hbc_b, 1",
            "  store i32 %hbd_b, ptr @ioHeartbeatPollCountdown, align 4",
            "  %hbdue_b = icmp slt i32 %hbd_b, 0",
            f"  %lim_b = load ptr, ptr {limp_v}, align 8",
            "  %ovf_b = icmp ult ptr %jb_sp, %lim_b",
            "  %chk_b = or i1 %hbdue_b, %ovf_b",
        ])
    else:
        out.extend([
            f"  %lim_b = load volatile ptr, ptr {limp_v}, align 8",
            "  %chk_b = icmp ult ptr %jb_sp, %lim_b",
        ])
    out.extend([
        "  br i1 %chk_b, label %bail_generic, label %next_op, !prof !1",

        "op_jcond_u8:",
        "  %jc_lo = icmp sge i64 %ext_b, -8388608",
        "  %jc_hi = icmp sle i64 %ext_b, 8388607",
        "  %jc_rng = and i1 %jc_lo, %jc_hi",
        "  br i1 %jc_rng, label %jc_do, label %bail_generic, !prof !0",
        "jc_do:",
    ])
    jc_b1 = ah.ld(out, tg, "i8", bc_a, 1, 1)
    out.extend([
        f"  %jc_u = zext i8 {jc_b1} to i32",
        "  %jc_eb32 = trunc i64 %ext_b to i32",
        "  %jc_eb = shl i32 %jc_eb32, 8",
        "  %jc_off = add i32 %jc_u, %jc_eb",
        "  %jc_isf = icmp eq i32 %op, 239",
        "  br label %do_jcond",
        "do_jcond:",
        "  %j_off = phi i32 [ %sjc_off, %sj_cond ], [ %jc_off, %jc_do ]",
        "  %j_step = phi i32 [ 1, %sj_cond ], [ 2, %jc_do ]",
        "  %j_isf = phi i1 [ %sjc_isf, %sj_cond ], [ %jc_isf, %jc_do ]",
        "  %j_d1 = add nsw i32 %d, -1",
        "  %j_p = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %j_d1",
        "  %j_v = load i64, ptr %j_p, align 8",
        "  %j_ist = icmp eq i64 %j_v, %vm_true",
        "  %j_isfv = icmp eq i64 %j_v, %vm_false",
        "  %j_isb = or i1 %j_ist, %j_isfv",
        "  br i1 %j_isb, label %jcond_ok, label %bail_generic, !prof !0",
        "jcond_ok:",
        "  %j_take = select i1 %j_isf, i1 %j_isfv, i1 %j_ist",
        "  %j_pc0 = add nuw nsw i32 %pc, %j_step",
        "  %j_pc1 = add i32 %j_pc0, %j_off",
        "  %pc_jc = select i1 %j_take, i32 %j_pc1, i32 %j_pc0",
        "  br label %next_op",

        # Store ivar (200..207, 240=popStore, 243=store) with immutability & WB check
        "op_st_ivar_u8:",
    ])
    siv_b1 = ah.ld(out, tg, "i8", bc_a, 1, 1)
    out.extend([
        f"  %siv_u = zext i8 {siv_b1} to i32",
        "  %siv_ea = shl i32 %ext_a, 8",
        "  %siv_ex = or i32 %siv_ea, %siv_u",
        "  %siv_ispop_u = icmp eq i32 %op, 240",
        "  br label %siv_do",
        "siv_do:",
        "  %siv_idx = phi i32 [ %siv_i0, %siv_short ], [ %siv_ex, %op_st_ivar_u8 ]",
        "  %siv_step = phi i32 [ 1, %siv_short ], [ 2, %op_st_ivar_u8 ]",
        "  %siv_pop = phi i1 [ true, %siv_short ], [ %siv_ispop_u, %op_st_ivar_u8 ]",
        "  %siv_d1 = add nsw i32 %d, -1",
        "  %siv_vp = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %siv_d1",
        "  %siv_val = load i64, ptr %siv_vp, align 8",
    ])
    siv_ra = ah.oop_to_addr(out, tg, "%br")
    siv_h = ah.ld(out, tg, "i32", siv_ra, 0, 4)
    siv_sm = ld_vm("i64", OFF_SPACE_MASK)
    siv_om = ld_vm("i64", OFF_OLD_MASK)
    siv_ps = ld_vm("i64", OFF_PERM_START)
    out.extend([
        f"  %siv_imm = and i32 {siv_h}, 8388608",
        "  %siv_mut = icmp eq i32 %siv_imm, 0",
        f"  %siv_ci = and i32 {siv_h}, 4194303",
        "  %siv_notctx = icmp ne i32 %siv_ci, 36",
        "  %siv_ok0 = and i1 %siv_mut, %siv_notctx",
        "  br i1 %siv_ok0, label %siv_wb, label %bail_generic, !prof !0",
        "siv_wb:",
        "  %siv_vt = and i64 %siv_val, 7",
        "  %siv_vimm = icmp ne i64 %siv_vt, 0",
        f"  %siv_rm = and i64 %br, {siv_sm}",
        f"  %siv_old = icmp eq i64 %siv_rm, {siv_om}",
        f"  %siv_perm = icmp uge i64 %br, {siv_ps}",
        "  %siv_oldp = or i1 %siv_old, %siv_perm",
        "  %siv_vptr = xor i1 %siv_vimm, true",
        "  %siv_wb_chk = and i1 %siv_oldp, %siv_vptr",
        "  br i1 %siv_wb_chk, label %bail_generic, label %siv_st, !prof !1",
        "siv_st:",
        "  %siv_i64 = zext i32 %siv_idx to i64",
        "  %siv_o0 = shl nuw nsw i64 %siv_i64, 3",
        "  %siv_o = add nuw nsw i64 %siv_o0, 8",
    ])
    siv_ep = ah.add_i64(out, tg, siv_ra, "%siv_o")
    ah.st(out, tg, "i64", "%siv_val", siv_ep, 0, 8)
    out.extend([
        "  %d_siv = select i1 %siv_pop, i32 %siv_d1, i32 %d",
        "  %pc_siv = add nuw nsw i32 %pc, %siv_step",
        "  br label %next_op",

        # Store temp (208..215, 242=popStore, 245=store)
        "op_st_temp_u8:",
    ])
    stmp_b1 = ah.ld(out, tg, "i8", bc_a, 1, 1)
    out.extend([
        f"  %stmp_u = zext i8 {stmp_b1} to i32",
        "  %stmp_ispop_u = icmp eq i32 %op, 242",
        "  br label %stmp_do",
        "stmp_do:",
        "  %stmp_idx = phi i32 [ %stmp_i0, %stmp_short ], [ %stmp_u, %op_st_temp_u8 ]",
        "  %stmp_step = phi i32 [ 1, %stmp_short ], [ 2, %op_st_temp_u8 ]",
        "  %stmp_pop = phi i1 [ true, %stmp_short ], [ %stmp_ispop_u, %op_st_temp_u8 ]",
        "  %stmp_d1 = add nsw i32 %d, -1",
        "  %stmp_vp = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %stmp_d1",
        "  %stmp_val = load i64, ptr %stmp_vp, align 8",
        "  %stmp_isarg = icmp ult i32 %stmp_idx, %nargs",
        "  %stmp_da = sub nsw i32 %nargs, %stmp_idx",
        "  %stmp_dt = sub nsw i32 %stmp_idx, %nargs",
        "  %stmp_oa0 = shl nsw i32 %stmp_da, 3",
        "  %stmp_oa = add nsw i32 %stmp_oa0, 8",
        "  %stmp_ot0 = shl nsw i32 %stmp_dt, 3",
        "  %stmp_ot = sub nsw i32 -40, %stmp_ot0",
        "  %stmp_off32 = select i1 %stmp_isarg, i32 %stmp_oa, i32 %stmp_ot",
        "  %stmp_off = sext i32 %stmp_off32 to i64",
        "  %stmp_p = getelementptr inbounds i8, ptr %bfp, i64 %stmp_off",
        "  store i64 %stmp_val, ptr %stmp_p, align 8",
        "  %d_stmp = select i1 %stmp_pop, i32 %stmp_d1, i32 %d",
        "  %pc_stmp = add nuw nsw i32 %pc, %stmp_step",
        "  br label %next_op",

        # Remote temps: 251 (push), 252 (store), 253 (popStore)
        "op_push_rem_temp:",
    ])
    rt_ri = ah.ld(out, tg, "i8", bc_a, 1, 1)
    rt_ti = ah.ld(out, tg, "i8", bc_a, 2, 1)
    out.extend([
        f"  %rt_ri64 = zext i8 {rt_ri} to i64",
        f"  %rt_ti32 = zext i8 {rt_ti} to i32",
        "  %rt_isarg = icmp ult i32 %rt_ti32, %nargs",
        "  %rt_da = sub nsw i32 %nargs, %rt_ti32",
        "  %rt_dt = sub nsw i32 %rt_ti32, %nargs",
        "  %rt_oa0 = shl nsw i32 %rt_da, 3",
        "  %rt_oa = add nsw i32 %rt_oa0, 8",
        "  %rt_ot0 = shl nsw i32 %rt_dt, 3",
        "  %rt_ot = sub nsw i32 -40, %rt_ot0",
        "  %rt_off32 = select i1 %rt_isarg, i32 %rt_oa, i32 %rt_ot",
        "  %rt_off = sext i32 %rt_off32 to i64",
        "  %rt_tvp = getelementptr inbounds i8, ptr %bfp, i64 %rt_off",
        "  %rt_tv = load i64, ptr %rt_tvp, align 8",
        "  %rt_so0 = shl nuw nsw i64 %rt_ri64, 3",
        "  %rt_so = add nuw nsw i64 %rt_so0, 8",
    ])
    rt_a = ah.oop_to_addr(out, tg, "%rt_tv")
    rt_ep = ah.add_i64(out, tg, rt_a, "%rt_so")
    ah.ld(out, tg, "i64", rt_ep, 0, 8, dst="%rt_val")
    out.extend([
        "  br label %do_push",

        "op_st_rem_temp:",
    ])
    srt_ri = ah.ld(out, tg, "i8", bc_a, 1, 1)
    srt_ti = ah.ld(out, tg, "i8", bc_a, 2, 1)
    out.extend([
        f"  %srt_ri64 = zext i8 {srt_ri} to i64",
        f"  %srt_ti32 = zext i8 {srt_ti} to i32",
        "  %srt_d1 = add nsw i32 %d, -1",
        "  %srt_vp = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i32 %srt_d1",
        "  %srt_val = load i64, ptr %srt_vp, align 8",
        "  %srt_isarg = icmp ult i32 %srt_ti32, %nargs",
        "  %srt_da = sub nsw i32 %nargs, %srt_ti32",
        "  %srt_dt = sub nsw i32 %srt_ti32, %nargs",
        "  %srt_oa0 = shl nsw i32 %srt_da, 3",
        "  %srt_oa = add nsw i32 %srt_oa0, 8",
        "  %srt_ot0 = shl nsw i32 %srt_dt, 3",
        "  %srt_ot = sub nsw i32 -40, %srt_ot0",
        "  %srt_off32 = select i1 %srt_isarg, i32 %srt_oa, i32 %srt_ot",
        "  %srt_off = sext i32 %srt_off32 to i64",
        "  %srt_tvp = getelementptr inbounds i8, ptr %bfp, i64 %srt_off",
        "  %srt_tv = load i64, ptr %srt_tvp, align 8",
        "  %srt_vt = and i64 %srt_val, 7",
        "  %srt_vptr = icmp eq i64 %srt_vt, 0",
        "  br i1 %srt_vptr, label %srt_wb, label %srt_st, !prof !1",
        "srt_wb:",
    ])
    srt_sm = ld_vm("i64", OFF_SPACE_MASK)
    srt_om = ld_vm("i64", OFF_OLD_MASK)
    srt_ps = ld_vm("i64", OFF_PERM_START)
    out.extend([
        f"  %srt_rm = and i64 %srt_tv, {srt_sm}",
        f"  %srt_old = icmp eq i64 %srt_rm, {srt_om}",
        f"  %srt_perm = icmp uge i64 %srt_tv, {srt_ps}",
        "  %srt_need = or i1 %srt_old, %srt_perm",
        "  br i1 %srt_need, label %bail_generic, label %srt_st, !prof !1",
        "srt_st:",
        "  %srt_so0 = shl nuw nsw i64 %srt_ri64, 3",
        "  %srt_so = add nuw nsw i64 %srt_so0, 8",
    ])
    srt_a = ah.oop_to_addr(out, tg, "%srt_tv")
    srt_ep = ah.add_i64(out, tg, srt_a, "%srt_so")
    ah.st(out, tg, "i64", "%srt_val", srt_ep, 0, 8)
    out.extend([
        "  %srt_ispop = icmp eq i32 %op, 253",
        "  %d_srt = select i1 %srt_ispop, i32 %srt_d1, i32 %d",
        "  %pc_srt = add nuw nsw i32 %pc, 3",
        "  br label %next_op",

        # Extension prefixes (224 = extA, 225 = extB)
        "op_ext_a:",
    ])
    ea_b1 = ah.ld(out, tg, "i8", bc_a, 1, 1)
    out.extend([
        f"  %ea_u = zext i8 {ea_b1} to i32",
        "  %ea_sh = shl i32 %ext_a, 8",
        "  %ea_new = or i32 %ea_sh, %ea_u",
        "  %he_ea = or i32 %has_ext, 1",
        "  %pc_ea = add nuw nsw i32 %pc, 2",
        "  br label %next_op",
        "op_ext_b:",
    ])
    eb_b1 = ah.ld(out, tg, "i8", bc_a, 1, 1)
    out.extend([
        f"  %eb_u = zext i8 {eb_b1} to i64",
        f"  %eb_s = sext i8 {eb_b1} to i64",
        "  %eb_has = and i32 %has_ext, 2",
        "  %eb_first = icmp eq i32 %eb_has, 0",
        "  %eb_b = select i1 %eb_first, i64 %eb_s, i64 %eb_u",
        "  %eb_sh = shl i64 %ext_b, 8",
        "  %eb_new = add i64 %eb_sh, %eb_b",
        "  %he_eb = or i32 %has_ext, 3",
        "  %pc_eb = add nuw nsw i32 %pc, 2",
        "  br label %next_op",

        # Sends (special, literal 0/1/2, ext 234, value 121/122)
        "op_send_sp0:",
        "  br label %send_sp_do",
        "op_send_sp1:",
        "  br label %send_sp_do",
        "op_send_sp2:",
        "  br label %send_sp_do",
        "send_sp_do:",
        "  %sp_na = phi i32 [ 0, %op_send_sp0 ], [ 1, %op_send_sp1 ], [ 2, %op_send_sp2 ]",
        "  %sp_idx = sub nsw i32 %op, 96",
        "  %sp_i64 = zext i32 %sp_idx to i64",
        "  %sp_off0 = shl nuw nsw i64 %sp_i64, 4",
        "  %sp_off = add nuw nsw i64 %sp_off0, 8",
    ])
    spl_oop = ld_vm("i64", OFF_SPL_SELS)
    spl_a = ah.oop_to_addr(out, tg, spl_oop)
    spl_ep = ah.add_i64(out, tg, spl_a, "%sp_off")
    sp_sel = ah.ld(out, tg, "i64", spl_ep, 0, 8)
    out.extend([
        "  br label %do_send",

        "op_send_lit:",
        "  %sl_sub = sub nsw i32 %op, 128",
        "  %sl_na = lshr i32 %sl_sub, 4",
        "  %sl_li = and i32 %sl_sub, 15",
        "  %sl_li64 = zext i32 %sl_li to i64",
        "  %sl_off0 = shl nuw nsw i64 %sl_li64, 3",
        "  %sl_off = add nuw nsw i64 %sl_off0, 16",
    ])
    sl_ep = ah.add_i64(out, tg, cb_a, "%sl_off")
    sl_sel = ah.ld(out, tg, "i64", sl_ep, 0, 8)
    out.extend([
        "  br label %do_send",

        "op_send_ext:",
        "  %se_eb_ok = icmp ule i64 %ext_b, 31",
        "  br i1 %se_eb_ok, label %se_do, label %bail_generic, !prof !0",
        "se_do:",
    ])
    se_b1 = ah.ld(out, tg, "i8", bc_a, 1, 1)
    out.extend([
        f"  %se_u = zext i8 {se_b1} to i32",
        "  %se_li0 = lshr i32 %se_u, 3",
        "  %se_ea = shl i32 %ext_a, 5",
        "  %se_li = add i32 %se_li0, %se_ea",
        "  %se_na0 = and i32 %se_u, 7",
        "  %se_eb32 = trunc i64 %ext_b to i32",
        "  %se_eb = shl i32 %se_eb32, 3",
        "  %se_na = add i32 %se_na0, %se_eb",
        "  %se_li64 = zext i32 %se_li to i64",
        "  %se_off0 = shl nuw nsw i64 %se_li64, 3",
        "  %se_off = add nuw nsw i64 %se_off0, 16",
    ])
    se_ep = ah.add_i64(out, tg, cb_a, "%se_off")
    se_sel = ah.ld(out, tg, "i64", se_ep, 0, 8)
    out.extend([
        "  br label %do_send",

        "op_val0:",
        "  br label %do_send",
        "op_val1:",
        "  br label %do_send",

        "do_send:",
        f"  %s_sel = phi i64 [ {sp_sel}, %send_sp_do ], [ {sl_sel}, %op_send_lit ], [ {se_sel}, %se_do ], [ 0, %op_val0 ], [ 0, %op_val1 ]",
        "  %s_na = phi i32 [ %sp_na, %send_sp_do ], [ %sl_na, %op_send_lit ], [ %se_na, %se_do ], [ 0, %op_val0 ], [ 1, %op_val1 ]",
        "  %s_step = phi i32 [ 1, %send_sp_do ], [ 1, %op_send_lit ], [ 2, %se_do ], [ 1, %op_val0 ], [ 1, %op_val1 ]",
        "  %s_is_val = phi i1 [ false, %send_sp_do ], [ false, %op_send_lit ], [ false, %se_do ], [ true, %op_val0 ], [ true, %op_val1 ]",
        # Spill estk[0..d-1] onto StackPage!
        "  %s_has_d = icmp ne i32 %d, 0",
        "  br i1 %s_has_d, label %s_spill, label %s_call",
        "s_spill:",
        "  %si = phi i32 [ 0, %do_send ], [ %si1, %s_spill ]",
        "  %si64 = zext i32 %si to i64",
        "  %sep = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i64 %si64",
        "  %sv = load i64, ptr %sep, align 8",
        "  %si_m1 = sub nsw i64 -1, %si64",
        "  %ssp = getelementptr inbounds i64, ptr %sp_base, i64 %si_m1",
        "  store i64 %sv, ptr %ssp, align 8",
        "  %si1 = add nuw nsw i32 %si, 1",
        "  %s_sdone = icmp eq i32 %si1, %d",
        "  br i1 %s_sdone, label %s_call, label %s_spill",
        "s_call:",
        "  %sd64 = zext i32 %d to i64",
        "  %s_negd = sub nsw i64 0, %sd64",
        "  %s_sp = getelementptr inbounds i64, ptr %sp_base, i64 %s_negd",
        "  %s_cip_off0 = add nuw nsw i32 %pc, %s_step",
        "  %s_cip_off = add nsw i32 %s_cip_off0, -1",
        "  %s_cip_off64 = zext i32 %s_cip_off to i64",
        "  %cb_ptr_s = inttoptr i64 %cb to ptr",
        "  %s_cip = getelementptr inbounds i8, ptr %cb_ptr_s, i64 %s_cip_off64",
        "  %s_ndep = add nuw nsw i32 %depth, 1",
        "  br i1 %s_is_val, label %s_call_val, label %s_chk_0",
        "s_call_val:",
        "  %s_r_val = call i64 @llvmir_aot_closure_val(ptr %vm, ptr %s_cip, ptr %s_sp, ptr %bfp, i32 %s_na, i32 %s_ndep)",
        "  br label %s_after",
        "s_chk_0:",
        "  %s_is0 = icmp eq i32 %s_na, 0",
        "  br i1 %s_is0, label %s_call_0, label %s_call_n",
        "s_call_0:",
        "  %s_r_0 = call i64 @llvmir_aot_send_0(ptr %vm, ptr %s_cip, ptr %s_sp, ptr %bfp, i64 %s_sel, i32 %s_ndep)",
        "  br label %s_after",
        "s_call_n:",
        "  %s_na64 = zext i32 %s_na to i64",
        "  %s_na_sh = shl nuw nsw i64 %s_na64, 8",
        "  %s_nd64 = zext i32 %s_ndep to i64",
        "  %s_meta = or i64 %s_na_sh, %s_nd64",
        "  %s_r_n = call i64 @llvmir_aot_send_tag(ptr %vm, ptr %s_cip, ptr %s_sp, ptr %bfp, i64 %s_sel, i64 %s_meta)",
        "  br label %s_after",
        "s_after:",
        "  %snd_res = phi i64 [ %s_r_val, %s_call_val ], [ %s_r_0, %s_call_0 ], [ %s_r_n, %s_call_n ]",
        f"  %s_bail = icmp eq i64 %snd_res, {AOT_BAILOUT_SENTINEL}",
        "  br i1 %s_bail, label %ret_bail, label %s_reload, !prof !1",
        "s_reload:",
        # GC-safe reload of cb, br, and surviving stack slots [0 .. d - s_na - 2]
        "  %cb_rl = load i64, ptr %f24, align 8",
        "  %br_rl = load i64, ptr %sp1, align 8",
        "  %s_d_after = sub nsw i32 %d, %s_na",
        "  %s_surv = add nsw i32 %s_d_after, -1",
        "  %s_has_surv = icmp sgt i32 %s_surv, 0",
        "  br i1 %s_has_surv, label %s_rloop, label %s_rdone",
        "s_rloop:",
        "  %ri = phi i32 [ 0, %s_reload ], [ %ri1, %s_rloop ]",
        "  %ri64 = zext i32 %ri to i64",
        "  %ri_m1 = sub nsw i64 -1, %ri64",
        "  %rsp_p = getelementptr inbounds i64, ptr %sp_base, i64 %ri_m1",
        "  %rsv = load i64, ptr %rsp_p, align 8",
        "  %rep = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i64 %ri64",
        "  store i64 %rsv, ptr %rep, align 8",
        "  %ri1 = add nuw nsw i32 %ri, 1",
        "  %r_done = icmp eq i32 %ri1, %s_surv",
        "  br i1 %r_done, label %s_rdone, label %s_rloop",
        "s_rdone:",
        "  %s_surv64 = zext i32 %s_surv to i64",
        "  %s_res_p = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i64 %s_surv64",
        "  store i64 %snd_res, ptr %s_res_p, align 8",
        "  %pc_s = add nuw nsw i32 %pc, %s_step",
        "  br label %next_op",

        # Join point to next bytecode
        "next_op:",
        "  %cb_next = phi i64 [ %cb, %do_push_ok ], [ %cb, %op_nop ], [ %cb, %bin_store ], [ %cb, %px_ld ], [ %cb, %op_pop ], [ %cb, %sj_uncond ], [ %cb, %ju_do ], [ %cb, %ju_back ], [ %cb, %jcond_ok ], [ %cb, %siv_st ], [ %cb, %stmp_do ], [ %cb, %srt_st ], [ %cb, %op_ext_a ], [ %cb, %op_ext_b ], [ %cb_rl, %s_rdone ]",
        "  %br_next = phi i64 [ %br, %do_push_ok ], [ %br, %op_nop ], [ %br, %bin_store ], [ %br, %px_ld ], [ %br, %op_pop ], [ %br, %sj_uncond ], [ %br, %ju_do ], [ %br, %ju_back ], [ %br, %jcond_ok ], [ %br, %siv_st ], [ %br, %stmp_do ], [ %br, %srt_st ], [ %br, %op_ext_a ], [ %br, %op_ext_b ], [ %br_rl, %s_rdone ]",
        "  %pc_next = phi i32 [ %pc_p1, %do_push_ok ], [ %pc_nop, %op_nop ], [ %pc_bin, %bin_store ], [ %pc_px, %px_ld ], [ %pc_pop, %op_pop ], [ %pc_sju, %sj_uncond ], [ %pc_ju_tgt, %ju_do ], [ %pc_ju_tgt, %ju_back ], [ %pc_jc, %jcond_ok ], [ %pc_siv, %siv_st ], [ %pc_stmp, %stmp_do ], [ %pc_srt, %srt_st ], [ %pc_ea, %op_ext_a ], [ %pc_eb, %op_ext_b ], [ %pc_s, %s_rdone ]",
        "  %d_next = phi i32 [ %d_p1, %do_push_ok ], [ %d, %op_nop ], [ %d_bin, %bin_store ], [ %d, %px_ld ], [ %d_pop, %op_pop ], [ %d, %sj_uncond ], [ %d, %ju_do ], [ %d, %ju_back ], [ %j_d1, %jcond_ok ], [ %d_siv, %siv_st ], [ %d_stmp, %stmp_do ], [ %d_srt, %srt_st ], [ %d, %op_ext_a ], [ %d, %op_ext_b ], [ %s_d_after, %s_rdone ]",
        "  %ext_a_next = phi i32 [ 0, %do_push_ok ], [ 0, %op_nop ], [ 0, %bin_store ], [ 0, %px_ld ], [ 0, %op_pop ], [ 0, %sj_uncond ], [ 0, %ju_do ], [ 0, %ju_back ], [ 0, %jcond_ok ], [ 0, %siv_st ], [ 0, %stmp_do ], [ 0, %srt_st ], [ %ea_new, %op_ext_a ], [ %ext_a, %op_ext_b ], [ 0, %s_rdone ]",
        "  %ext_b_next = phi i64 [ 0, %do_push_ok ], [ 0, %op_nop ], [ 0, %bin_store ], [ 0, %px_ld ], [ 0, %op_pop ], [ 0, %sj_uncond ], [ 0, %ju_do ], [ 0, %ju_back ], [ 0, %jcond_ok ], [ 0, %siv_st ], [ 0, %stmp_do ], [ 0, %srt_st ], [ %ext_b, %op_ext_a ], [ %eb_new, %op_ext_b ], [ 0, %s_rdone ]",
        "  %has_ext_next = phi i32 [ 0, %do_push_ok ], [ 0, %op_nop ], [ 0, %bin_store ], [ 0, %px_ld ], [ 0, %op_pop ], [ 0, %sj_uncond ], [ 0, %ju_do ], [ 0, %ju_back ], [ 0, %jcond_ok ], [ 0, %siv_st ], [ 0, %stmp_do ], [ 0, %srt_st ], [ %he_ea, %op_ext_a ], [ %he_eb, %op_ext_b ], [ 0, %s_rdone ]",
        "  %op_start_next = phi i32 [ %pc_p1, %do_push_ok ], [ %pc_nop, %op_nop ], [ %pc_bin, %bin_store ], [ %pc_px, %px_ld ], [ %pc_pop, %op_pop ], [ %pc_sju, %sj_uncond ], [ %pc_ju_tgt, %ju_do ], [ %pc_ju_tgt, %ju_back ], [ %pc_jc, %jcond_ok ], [ %pc_siv, %siv_st ], [ %pc_stmp, %stmp_do ], [ %pc_srt, %srt_st ], [ %op_start, %op_ext_a ], [ %op_start, %op_ext_b ], [ %pc_s, %s_rdone ]",
        "  br label %dispatch",

        # Clean bailout to Pass 1 at `op_start` inside the real StackPage block frame!
        "bail_generic:",
        "  %bg_has_d = icmp ne i32 %d, 0",
        "  br i1 %bg_has_d, label %bg_spill, label %bg_call",
        "bg_spill:",
        "  %bi = phi i32 [ 0, %bail_generic ], [ %bi1, %bg_spill ]",
        "  %bi64 = zext i32 %bi to i64",
        "  %bep = getelementptr inbounds [16 x i64], ptr %estk, i64 0, i64 %bi64",
        "  %bv = load i64, ptr %bep, align 8",
        "  %bi_m1 = sub nsw i64 -1, %bi64",
        "  %bsp = getelementptr inbounds i64, ptr %sp_base, i64 %bi_m1",
        "  store i64 %bv, ptr %bsp, align 8",
        "  %bi1 = add nuw nsw i32 %bi, 1",
        "  %bg_done = icmp eq i32 %bi1, %d",
        "  br i1 %bg_done, label %bg_call, label %bg_spill",
        "bg_call:",
        "  %bg_d64 = zext i32 %d to i64",
        "  %bg_negd = sub nsw i64 0, %bg_d64",
        "  %bg_sp = getelementptr inbounds i64, ptr %sp_base, i64 %bg_negd",
        "  %bg_off64 = zext i32 %op_start to i64",
        "  %cb_ptr_b = inttoptr i64 %cb to ptr",
        "  %bg_ip = getelementptr inbounds i8, ptr %cb_ptr_b, i64 %bg_off64",
        "  call void @llvmir_aot_bail_generic(ptr %vm, ptr %bg_ip, ptr %bg_sp, ptr %bfp, i64 %cb)",
        "  br label %ret_bail",
        "ret_bail:",
        f"  ret i64 {AOT_BAILOUT_SENTINEL}",
        "}",
    ])
    return "\n".join(out)


def emit_aot_leaf_block_helpers(target: str, address32: bool) -> str:
    """Emit two tiny shared helpers for hoisted AOT block-loop inlining:
      1. @llvmir_aot_scan_leaf(closure, nargs) -> bcs (>0 if verified pure forward leaf block, else 0)
      2. @llvmir_aot_eval_leaf(vm, cb, br, t0, t1, t2, t3, bcs) -> Oop result or AOT_DECLINE_SENTINEL (15)
         ZERO StackPage frame push, ZERO stackLimit check, ZERO hasContext check!"""
    ah = AddrHelper(address32)
    is_wasm = target == "wasm64"
    nw = "" if is_wasm else " nounwind"
    out: List[str] = []

    # ------------------------------------------------------------------
    # 1. @llvmir_aot_scan_leaf(ptr %vm, i64 %closure, i32 %nargs, i32 %pure_only) -> i32
    #    pure_only != 0 rejects remote-temp stores (252, 253) so the loop is
    #    100% side-effect-free and can cleanly roll back to pc_0_entry on
    #    any decline, overflow, or heartbeat.
    # ------------------------------------------------------------------
    tg = TempGen("sl_")
    out.extend([
        "",
        f"define internal i32 @llvmir_aot_scan_leaf(ptr %vm, i64 %closure, i32 %nargs, i32 %pure_only) noinline{nw} {{",
        "entry:",
        "  %ct = and i64 %closure, 7",
        "  %c_isp = icmp eq i64 %ct, 0",
        "  br i1 %c_isp, label %chk_hdr, label %fail, !prof !0",
        "chk_hdr:",
    ])
    cl_a = ah.oop_to_addr(out, tg, "%closure")
    cl_h = ah.ld(out, tg, "i32", cl_a, 0, 4)
    c_na = ah.ld(out, tg, "i64", cl_a, 24, 8)
    ns8 = ah.ld(out, tg, "i8", cl_a, 7, 1)
    cb0 = ah.ld(out, tg, "i64", cl_a, 16, 8)
    br0 = ah.ld(out, tg, "i64", cl_a, 32, 8)
    out.extend([
        f"  %ci = and i32 {cl_h}, 4194303",
        "  %is_fcl0 = icmp eq i32 %ci, 38",
        f"  %sl_cclp = getelementptr inbounds i8, ptr %vm, i64 {OFF_CLEAN_CL_CI}",
        "  %sl_ccl = load i32, ptr %sl_cclp, align 4",
        "  %sl_isccl = icmp eq i32 %ci, %sl_ccl",
        "  %sl_lt2 = icmp ult i32 %nargs, 2",
        f"  %sl_ffp = getelementptr inbounds i8, ptr %vm, i64 {OFF_AOT_FAST_FLAGS}",
        "  %sl_ff = load i32, ptr %sl_ffp, align 4",
        "  %sl_f38m = and i32 %sl_ff, 4",
        "  %sl_f38v2 = icmp ne i32 %sl_f38m, 0",
        "  %sl_f38na = or i1 %sl_lt2, %sl_f38v2",
        "  %sl_f38ok = and i1 %is_fcl0, %sl_f38na",
        "  %sl_v2m = and i32 %sl_ff, 128",
        "  %sl_v2ok = icmp ne i32 %sl_v2m, 0",
        "  %sl_naok = or i1 %sl_lt2, %sl_v2ok",
        "  %sl_cclok = and i1 %sl_isccl, %sl_naok",
        "  %is_fcl = or i1 %sl_f38ok, %sl_cclok",
        "  %na64 = zext i32 %nargs to i64",
        "  %exp_na0 = shl nuw nsw i64 %na64, 3",
        "  %exp_na = or i64 %exp_na0, 1",
        f"  %ok_na = icmp eq i64 {c_na}, %exp_na",
        f"  %ns_z = zext i8 {ns8} to i32",
        "  %ok_ns0 = icmp uge i32 %ns_z, 4",
        "  %ok_ns1 = icmp ule i32 %ns_z, 6",
        f"  %cb_t = and i64 {cb0}, 7",
        "  %ok_cb0 = icmp eq i64 %cb_t, 0",
        "  %a1 = and i1 %is_fcl, %ok_na",
        "  %a2 = and i1 %ok_ns0, %ok_ns1",
        "  %a3 = and i1 %a1, %a2",
        "  %ok0 = and i1 %a3, %ok_cb0",
        "  br i1 %ok0, label %chk_cb, label %fail, !prof !0",
        "chk_cb:",
    ])
    cb_a = ah.oop_to_addr(out, tg, cb0)
    cb_h = ah.ld(out, tg, "i32", cb_a, 0, 4)
    cb_hd = ah.ld(out, tg, "i64", cb_a, 8, 8)
    cb_ns8 = ah.ld(out, tg, "i8", cb_a, 7, 1)
    out.extend([
        f"  %cbf0 = lshr i32 {cb_h}, 24",
        "  %cbf = and i32 %cbf0, 31",
        "  %ok_cbf = icmp uge i32 %cbf, 24",
        f"  %ok_sista = icmp slt i64 {cb_hd}, 0",
        f"  %has_p = and i64 {cb_hd}, 524288",
        "  %no_p = icmp eq i64 %has_p, 0",
        f"  %nt0 = lshr i64 {cb_hd}, 21",
        "  %nt64 = and i64 %nt0, 63",
        "  %nt = trunc i64 %nt64 to i32",
        "  %nc = sub nsw i32 %ns_z, 4",
        "  %na_nc = add nuw nsw i32 %nargs, %nc",
        "  %ok_nt0 = icmp ule i32 %na_nc, %nt",
        "  %ok_nt1 = icmp ule i32 %nt, 4",
        f"  %ok_cbns = icmp ne i8 {cb_ns8}, -1",
        "  %b1 = and i1 %ok_cbf, %ok_sista",
        "  %b2 = and i1 %no_p, %ok_nt0",
        "  %b3 = and i1 %ok_nt1, %ok_cbns",
        "  %b12 = and i1 %b1, %b2",
        "  %ok1 = and i1 %b12, %b3",
        "  br i1 %ok1, label %chk_br, label %fail, !prof !0",
        "chk_br:",
        f"  %br_t = and i64 {br0}, 7",
        "  %br_isp = icmp eq i64 %br_t, 0",
        "  br i1 %br_isp, label %chk_brf, label %scan_init",
        "chk_brf:",
    ])
    br_a = ah.oop_to_addr(out, tg, br0)
    br_h = ah.ld(out, tg, "i32", br_a, 0, 4)
    out.extend([
        f"  %br_fm = and i32 {br_h}, 4194295",
        "  %br_fwd = icmp eq i32 %br_fm, 0",
        "  br i1 %br_fwd, label %fail, label %scan_init, !prof !1",
        "scan_init:",
        f"  %cb_ns32 = zext i8 {cb_ns8} to i32",
        "  %cb_b0 = shl nuw nsw i32 %cb_ns32, 3",
        "  %cb_b1 = add nuw nsw i32 %cb_b0, 8",
        "  %cb_pad = and i32 %cbf, 7",
        "  %cb_len = sub nsw i32 %cb_b1, %cb_pad",
        f"  %bcs64 = and i64 {cb_hd}, 262136",
        "  %bcs0 = trunc i64 %bcs64 to i32",
        "  %bcs = add nuw nsw i32 %bcs0, 16",
        "  %lim0 = add nuw nsw i32 %bcs, 44",
        "  %lim_lt = icmp ult i32 %lim0, %cb_len",
        "  %scan_lim = select i1 %lim_lt, i32 %lim0, i32 %cb_len",
        "  br label %scan_loop",
        "scan_loop:",
        "  %sp = phi i32 [ %bcs, %scan_init ], [ %sp_next, %scan_cont ]",
        "  %maxt = phi i32 [ %bcs, %scan_init ], [ %maxt_next, %scan_cont ]",
        "  %inb = icmp ult i32 %sp, %scan_lim",
        "  br i1 %inb, label %scan_ld, label %fail",
        "scan_ld:",
    ])
    sp_a = ah.add_i32(out, tg, cb_a, "%sp")
    sop8 = ah.ld(out, tg, "i8", sp_a, 0, 1)
    # Allowed leaf opcodes: 1-byte, 2-byte, 3-byte, short forward jumps, 2-byte forward jumps, 93/94 ret
    sw_scan: List[str] = []
    for k in list(range(0, 16)) + list(range(32, 82)) + [83, 95] + list(range(96, 105)) + [110, 111, 118, 120, 126, 127] + list(range(208, 217)):
        sw_scan.append(f"    i32 {k}, label %ok_1")
    for k in range(176, 200):
        sw_scan.append(f"    i32 {k}, label %ok_sj")
    for k in (228, 229, 232, 233, 242, 245):
        sw_scan.append(f"    i32 {k}, label %ok_2")
    for k in (237, 238, 239):
        sw_scan.append(f"    i32 {k}, label %ok_j2")
    sw_scan.append("    i32 251, label %ok_3")
    sw_scan.append("    i32 252, label %ok_3_st")
    sw_scan.append("    i32 253, label %ok_3_st")
    out.extend([
        f"  %sop = zext i8 {sop8} to i32",
        "  switch i32 %sop, label %fail [",
        *sw_scan,
        "    i32 93, label %ok_ret",
        "    i32 94, label %ok_ret",
        "  ]",
        "ok_1:",
        "  %sp_1 = add nuw nsw i32 %sp, 1",
        "  br label %scan_cont",
        "ok_2:",
        "  %sp_2 = add nuw nsw i32 %sp, 2",
        "  br label %scan_cont",
        "ok_3_st:",
        "  %allow_st = icmp eq i32 %pure_only, 0",
        "  %st_nxt_pc = add nuw nsw i32 %sp, 3",
        "  %st_inb = icmp ult i32 %st_nxt_pc, %scan_lim",
        "  %st_ok0 = and i1 %allow_st, %st_inb",
        "  br i1 %st_ok0, label %ok_3_st_chk, label %fail",
        "ok_3_st_chk:",
    ])
    st_nb = ah.ld(out, tg, "i8", sp_a, 3, 1)
    out.extend([
        # Atomic remote-temp store rule: ONLY allow 252 (store) before 93 or 94, and
        # 253 (popStore) ONLY before 93 (returnNil), so NO fallible bytecode can ever
        # decline AFTER a heap mutation and (253, 94) can never pop an empty estk!
        f"  %st_nbz = zext i8 {st_nb} to i32",
        "  %st_r93 = icmp eq i32 %st_nbz, 93",
        "  %st_r94 = icmp eq i32 %st_nbz, 94",
        "  %st_is252 = icmp eq i32 %sop, 252",
        "  %st_252_94 = and i1 %st_is252, %st_r94",
        "  %st_ret = or i1 %st_r93, %st_252_94",
        "  br i1 %st_ret, label %ok_3, label %fail",
        "ok_3:",
        "  %sp_3 = add nuw nsw i32 %sp, 3",
        "  br label %scan_cont",
        "ok_sj:",
        "  %sj_o0 = and i32 %sop, 7",
        "  %sj_o = add nuw nsw i32 %sj_o0, 2",
        "  %sj_t = add nuw nsw i32 %sp, %sj_o",
        "  %sp_sj = add nuw nsw i32 %sp, 1",
        "  %sj_gt = icmp ugt i32 %sj_t, %maxt",
        "  %mt_sj = select i1 %sj_gt, i32 %sj_t, i32 %maxt",
        "  br label %scan_cont",
        "ok_j2:",
        "  %sp_j2 = add nuw nsw i32 %sp, 2",
        "  %j2_inb = icmp ult i32 %sp_j2, %scan_lim",
        "  br i1 %j2_inb, label %ok_j2_ld, label %fail",
        "ok_j2_ld:",
    ])
    j2_b1 = ah.ld(out, tg, "i8", sp_a, 1, 1)
    out.extend([
        f"  %j2_o = zext i8 {j2_b1} to i32",
        "  %j2_t = add nuw nsw i32 %sp_j2, %j2_o",
        "  %j2_gt = icmp ugt i32 %j2_t, %maxt",
        "  %mt_j2 = select i1 %j2_gt, i32 %j2_t, i32 %maxt",
        "  br label %scan_cont",
        "ok_ret:",
        "  %done_r = icmp uge i32 %sp, %maxt",
        "  br i1 %done_r, label %pass, label %ok_1",
        "scan_cont:",
        "  %sp_next = phi i32 [ %sp_1, %ok_1 ], [ %sp_2, %ok_2 ], [ %sp_3, %ok_3 ], [ %sp_sj, %ok_sj ], [ %sp_j2, %ok_j2_ld ]",
        "  %maxt_next = phi i32 [ %maxt, %ok_1 ], [ %maxt, %ok_2 ], [ %maxt, %ok_3 ], [ %mt_sj, %ok_sj ], [ %mt_j2, %ok_j2_ld ]",
        "  br label %scan_loop",
        "pass:",
        "  ret i32 %bcs",
        "fail:",
        "  ret i32 0",
        "}",
    ])

    # ------------------------------------------------------------------
    # 2. @llvmir_aot_eval_leaf(vm, cb, br, t0, t1, t2, t3, bcs) -> i64
    #    Fast-paths the 2 dominant 1-line block patterns before a compact
    #    zero-frame flat-switch loop over verified leaf bytecodes!
    # ------------------------------------------------------------------
    tg2 = TempGen("el_")
    out.extend([
        "",
        f"define internal i64 @llvmir_aot_eval_leaf(ptr %vm, i64 %cb, i64 %br, i64 %t0_in, i64 %t1_in, i64 %t2_in, i64 %t3_in, i32 %bcs) noinline{nw} {{",
        "entry:",
    ])
    cb2_a = ah.oop_to_addr(out, tg2, "%cb")
    bc0_a = ah.add_i32(out, tg2, cb2_a, "%bcs")
    # Pattern 1: [:acc :x | acc + x] -> [64, 65, 96, 94] = 0x5E604140 (LE)
    w0 = ah.ld(out, tg2, "i32", bc0_a, 0, 1)
    out.extend([
        f"  %is_p1 = icmp eq i32 {w0}, 1583366464",
        "  br i1 %is_p1, label %pat_add, label %chk_p2, !prof !0",
        "pat_add:",
        "  %p1_b = and i64 %t0_in, %t1_in",
        "  %p1_s = and i64 %p1_b, 1",
        "  %p1_ok = icmp ne i64 %p1_s, 0",
        "  br i1 %p1_ok, label %pat_add_do, label %decline, !prof !0",
        "pat_add_do:",
        "  %p1_r0 = add i64 %t1_in, -1",
        "  %p1_ov = call { i64, i1 } @llvm.sadd.with.overflow.i64(i64 %t0_in, i64 %p1_r0)",
        "  %p1_res = extractvalue { i64, i1 } %p1_ov, 0",
        "  %p1_fl = extractvalue { i64, i1 } %p1_ov, 1",
        "  br i1 %p1_fl, label %decline, label %pat_add_ret, !prof !1",
        "pat_add_ret:",
        "  ret i64 %p1_res",
        # Pattern 2: [:i | s := s + i] / [:k :v | s := s + v]
        # [251, ri, ti, 64/65, 96, 252/253, ri, ti, 94/93]
        "chk_p2:",
        f"  %b0 = and i32 {w0}, 255",
        "  %is_251 = icmp eq i32 %b0, 251",
        "  br i1 %is_251, label %chk_p2_len, label %gen_init, !prof !0",
        "chk_p2_len:",
    ])
    p2_cbh = ah.ld(out, tg2, "i32", cb2_a, 0, 4)
    p2_cbns = ah.ld(out, tg2, "i8", cb2_a, 7, 1)
    out.extend([
        f"  %p2_ns32 = zext i8 {p2_cbns} to i32",
        "  %p2_b0len = shl nuw nsw i32 %p2_ns32, 3",
        "  %p2_b1len = add nuw nsw i32 %p2_b0len, 8",
        f"  %p2_f0 = lshr i32 {p2_cbh}, 24",
        "  %p2_pad = and i32 %p2_f0, 7",
        "  %p2_cblen = sub nsw i32 %p2_b1len, %p2_pad",
        "  %p2_end = add nuw nsw i32 %bcs, 9",
        "  %p2_lenok = icmp ule i32 %p2_end, %p2_cblen",
        "  br i1 %p2_lenok, label %chk_p2b, label %gen_init, !prof !0",
        "chk_p2b:",
    ])
    p2_b4 = ah.ld(out, tg2, "i8", bc0_a, 4, 1)
    p2_b5 = ah.ld(out, tg2, "i8", bc0_a, 5, 1)
    p2_b6 = ah.ld(out, tg2, "i8", bc0_a, 6, 1)
    p2_b7 = ah.ld(out, tg2, "i8", bc0_a, 7, 1)
    p2_b8 = ah.ld(out, tg2, "i8", bc0_a, 8, 1)
    out.extend([
        f"  %p2_ri = lshr i32 {w0}, 8",
        "  %p2_ri8 = and i32 %p2_ri, 255",
        f"  %p2_ti = lshr i32 {w0}, 16",
        "  %p2_ti8 = and i32 %p2_ti, 255",
        f"  %p2_arg = lshr i32 {w0}, 24",
        f"  %p2_b4z = zext i8 {p2_b4} to i32",
        f"  %p2_b5z = zext i8 {p2_b5} to i32",
        f"  %p2_b6z = zext i8 {p2_b6} to i32",
        f"  %p2_b7z = zext i8 {p2_b7} to i32",
        f"  %p2_b8z = zext i8 {p2_b8} to i32",
        "  %p2_c1 = icmp eq i32 %p2_b4z, 96",
        "  %p2_c2a = icmp eq i32 %p2_b5z, 252",
        "  %p2_c2b = icmp eq i32 %p2_b5z, 253",
        "  %p2_c2 = or i1 %p2_c2a, %p2_c2b",
        "  %p2_c3 = icmp eq i32 %p2_b6z, %p2_ri8",
        "  %p2_c4 = icmp eq i32 %p2_b7z, %p2_ti8",
        "  %p2_c5a = icmp eq i32 %p2_b8z, 94",
        "  %p2_c5b = icmp eq i32 %p2_b8z, 93",
        "  %p2_c5 = or i1 %p2_c5a, %p2_c5b",
        "  %p2_c6a = icmp eq i32 %p2_arg, 64",
        "  %p2_c6b = icmp eq i32 %p2_arg, 65",
        "  %p2_c6 = or i1 %p2_c6a, %p2_c6b",
        "  %p2_c7a = icmp eq i32 %p2_ti8, 1",
        "  %p2_c7b = icmp eq i32 %p2_ti8, 2",
        "  %p2_c7 = or i1 %p2_c7a, %p2_c7b",
        "  %p2_m1 = and i1 %p2_c1, %p2_c2",
        "  %p2_m2 = and i1 %p2_c3, %p2_c4",
        "  %p2_m3 = and i1 %p2_c5, %p2_c6",
        "  %p2_m12 = and i1 %p2_m1, %p2_m2",
        "  %p2_m37 = and i1 %p2_m3, %p2_c7",
        "  %p2_ok = and i1 %p2_m12, %p2_m37",
        "  br i1 %p2_ok, label %pat_accum, label %gen_init, !prof !0",
        "pat_accum:",
        "  %p2_tv = select i1 %p2_c7a, i64 %t1_in, i64 %t2_in",
        "  %p2_av = select i1 %p2_c6a, i64 %t0_in, i64 %t1_in",
        "  %p2_ri64 = zext i32 %p2_ri8 to i64",
        "  %p2_so0 = shl nuw nsw i64 %p2_ri64, 3",
        "  %p2_so = add nuw nsw i64 %p2_so0, 8",
    ])
    p2_tva = ah.oop_to_addr(out, tg2, "%p2_tv")
    p2_ep = ah.add_i64(out, tg2, p2_tva, "%p2_so")
    p2_cur = ah.ld(out, tg2, "i64", p2_ep, 0, 8)
    out.extend([
        f"  %p2_both = and i64 {p2_cur}, %p2_av",
        "  %p2_smi = and i64 %p2_both, 1",
        "  %p2_sok = icmp ne i64 %p2_smi, 0",
        "  br i1 %p2_sok, label %pat_accum_add, label %decline, !prof !0",
        "pat_accum_add:",
        "  %p2_a0 = add i64 %p2_av, -1",
        f"  %p2_ov = call {{ i64, i1 }} @llvm.sadd.with.overflow.i64(i64 {p2_cur}, i64 %p2_a0)",
        "  %p2_sum = extractvalue { i64, i1 } %p2_ov, 0",
        "  %p2_fl = extractvalue { i64, i1 } %p2_ov, 1",
        "  br i1 %p2_fl, label %decline, label %pat_accum_st, !prof !1",
        "pat_accum_st:",
    ])
    ah.st(out, tg2, "i64", "%p2_sum", p2_ep, 0, 8)
    p2_nil_p = tg2.next("np")
    p2_nil = tg2.next("nv")
    out.extend([
        f"  {p2_nil_p} = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}",
        f"  {p2_nil} = load i64, ptr {p2_nil_p}, align 8",
        f"  %p2_rv = select i1 %p2_c5b, i64 {p2_nil}, i64 %p2_sum",
        "  ret i64 %p2_rv",

        # General zero-frame leaf interpreter (all verified forward leaf bytecodes!)
        "gen_init:",
        "  %estk = alloca [8 x i64], align 8",
        "  %ltmp = alloca [4 x i64], align 8",
        "  %lt0 = getelementptr inbounds [4 x i64], ptr %ltmp, i64 0, i64 0",
        "  store i64 %t0_in, ptr %lt0, align 8",
        "  %lt1 = getelementptr inbounds [4 x i64], ptr %ltmp, i64 0, i64 1",
        "  store i64 %t1_in, ptr %lt1, align 8",
        "  %lt2 = getelementptr inbounds [4 x i64], ptr %ltmp, i64 0, i64 2",
        "  store i64 %t2_in, ptr %lt2, align 8",
        "  %lt3 = getelementptr inbounds [4 x i64], ptr %ltmp, i64 0, i64 3",
        "  store i64 %t3_in, ptr %lt3, align 8",
        f"  %gn_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_NIL}",
        "  %g_nil = load i64, ptr %gn_p, align 8",
        f"  %gt_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_TRUE}",
        "  %g_true = load i64, ptr %gt_p, align 8",
        f"  %gf_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_FALSE}",
        "  %g_false = load i64, ptr %gf_p, align 8",
        "  br label %g_disp",
        "g_disp:",
        "  %pc = phi i32 [ %bcs, %gen_init ], [ %pc_n, %g_next ]",
        "  %d = phi i32 [ 0, %gen_init ], [ %d_n, %g_next ]",
    ])
    gbc_a = ah.add_i32(out, tg2, cb2_a, "%pc")
    gop8 = ah.ld(out, tg2, "i8", gbc_a, 0, 1)
    sw_g: List[str] = []
    for k in range(0, 16):
        sw_g.append(f"    i32 {k}, label %g_ivar")
    for k in range(32, 64):
        sw_g.append(f"    i32 {k}, label %g_lit")
    for k in range(64, 68):
        sw_g.append(f"    i32 {k}, label %g_tmp")
    for k in range(176, 184):
        sw_g.append(f"    i32 {k}, label %g_sju")
    for k in range(184, 200):
        sw_g.append(f"    i32 {k}, label %g_sjc")
    for k in range(208, 212):
        sw_g.append(f"    i32 {k}, label %g_stmp")
    out.extend([
        f"  %gop = zext i8 {gop8} to i32",
        "  switch i32 %gop, label %decline [",
        *sw_g,
        "    i32 76, label %g_rcvr",
        "    i32 77, label %g_true_op",
        "    i32 78, label %g_false_op",
        "    i32 79, label %g_nil_op",
        "    i32 80, label %g_zero",
        "    i32 81, label %g_one",
        "    i32 83, label %g_dup",
        "    i32 93, label %g_retnil",
        "    i32 94, label %g_rettop",
        "    i32 95, label %g_nop",
        "    i32 96, label %g_add",
        "    i32 97, label %g_sub",
        "    i32 98, label %g_cmp",
        "    i32 99, label %g_cmp",
        "    i32 100, label %g_cmp",
        "    i32 101, label %g_cmp",
        "    i32 102, label %g_cmp",
        "    i32 103, label %g_cmp",
        "    i32 104, label %g_mul",
        "    i32 110, label %g_band",
        "    i32 111, label %g_bor",
        "    i32 118, label %g_id",
        "    i32 120, label %g_id",
        "    i32 126, label %g_pxy",
        "    i32 127, label %g_pxy",
        "    i32 216, label %g_pop",
        "    i32 228, label %g_lit_u8",
        "    i32 229, label %g_tmp_u8",
        "    i32 232, label %g_int_u8",
        "    i32 233, label %g_chr_u8",
        "    i32 237, label %g_ju8",
        "    i32 238, label %g_jcu8",
        "    i32 239, label %g_jcu8",
        "    i32 242, label %g_stmp_u8",
        "    i32 245, label %g_stmp_u8",
        "    i32 251, label %g_rt_ld",
        "    i32 252, label %g_rt_st",
        "    i32 253, label %g_rt_st",
        "  ]",
        "g_push:",
        "  %gpv = phi i64 [ %br, %g_rcvr ], [ %g_true, %g_true_op ], [ %g_false, %g_false_op ], [ %g_nil, %g_nil_op ], [ 1, %g_zero ], [ 9, %g_one ], [ %gdv, %g_dup ], [ %giv_v, %g_ivar_ok ], [ %glit_v, %g_lit_do ], [ %gt_v, %g_tmp_do ], [ %gint_v, %g_int_u8 ], [ %gchr_v, %g_chr_u8 ], [ %grt_v, %g_rt_ld_ok ]",
        "  %gpst = phi i32 [ 1, %g_rcvr ], [ 1, %g_true_op ], [ 1, %g_false_op ], [ 1, %g_nil_op ], [ 1, %g_zero ], [ 1, %g_one ], [ 1, %g_dup ], [ 1, %g_ivar_ok ], [ %glit_st, %g_lit_do ], [ %gt_st, %g_tmp_do ], [ 2, %g_int_u8 ], [ 2, %g_chr_u8 ], [ 3, %g_rt_ld_ok ]",
        "  %gd_ov = icmp uge i32 %d, 8",
        "  br i1 %gd_ov, label %decline, label %g_push_ok, !prof !1",
        "g_push_ok:",
        "  %gep = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %d",
        "  store i64 %gpv, ptr %gep, align 8",
        "  %d_gp = add nuw nsw i32 %d, 1",
        "  %pc_gp = add nuw nsw i32 %pc, %gpst",
        "  br label %g_next",
        "g_rcvr:",
        "  br label %g_push",
        "g_true_op:",
        "  br label %g_push",
        "g_false_op:",
        "  br label %g_push",
        "g_nil_op:",
        "  br label %g_push",
        "g_zero:",
        "  br label %g_push",
        "g_one:",
        "  br label %g_push",
        "g_dup:",
        "  %gd_i = add nsw i32 %d, -1",
        "  %gd_p = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gd_i",
        "  %gdv = load i64, ptr %gd_p, align 8",
        "  br label %g_push",
        "g_ivar:",
        "  %giv_le2 = icmp ule i32 %gop, 2",
        "  br i1 %giv_le2, label %g_ivar_ctx, label %g_ivar_ok",
        "g_ivar_ctx:",
    ])
    gbr_a = ah.oop_to_addr(out, tg2, "%br")
    gbr_h = ah.ld(out, tg2, "i32", gbr_a, 0, 4)
    out.extend([
        f"  %gbr_ci = and i32 {gbr_h}, 4194303",
        "  %gbr_ctx = icmp eq i32 %gbr_ci, 36",
        "  br i1 %gbr_ctx, label %decline, label %g_ivar_ok, !prof !1",
        "g_ivar_ok:",
        "  %giv_i64 = zext i32 %gop to i64",
        "  %giv_o0 = shl nuw nsw i64 %giv_i64, 3",
        "  %giv_o = add nuw nsw i64 %giv_o0, 8",
    ])
    gbr_a2 = ah.oop_to_addr(out, tg2, "%br")
    giv_p = ah.add_i64(out, tg2, gbr_a2, "%giv_o")
    ah.ld(out, tg2, "i64", giv_p, 0, 8, dst="%giv_v")
    out.extend([
        "  br label %g_push",
        "g_lit:",
        "  %gl0 = sub nsw i32 %gop, 32",
        "  br label %g_lit_do",
        "g_lit_u8:",
    ])
    gl_b1 = ah.ld(out, tg2, "i8", gbc_a, 1, 1)
    out.extend([
        f"  %gl_u = zext i8 {gl_b1} to i32",
        "  br label %g_lit_do",
        "g_lit_do:",
        "  %gl_i = phi i32 [ %gl0, %g_lit ], [ %gl_u, %g_lit_u8 ]",
        "  %glit_st = phi i32 [ 1, %g_lit ], [ 2, %g_lit_u8 ]",
        "  %gl_i64 = zext i32 %gl_i to i64",
        "  %gl_o0 = shl nuw nsw i64 %gl_i64, 3",
        "  %gl_o = add nuw nsw i64 %gl_o0, 16",
    ])
    gl_p = ah.add_i64(out, tg2, cb2_a, "%gl_o")
    ah.ld(out, tg2, "i64", gl_p, 0, 8, dst="%glit_v")
    out.extend([
        "  br label %g_push",
        "g_tmp:",
        "  %gt0_ = sub nsw i32 %gop, 64",
        "  br label %g_tmp_do",
        "g_tmp_u8:",
    ])
    gt_b1 = ah.ld(out, tg2, "i8", gbc_a, 1, 1)
    out.extend([
        f"  %gt_u = zext i8 {gt_b1} to i32",
        "  %gt_ok = icmp ult i32 %gt_u, 4",
        "  br i1 %gt_ok, label %g_tmp_do, label %decline",
        "g_tmp_do:",
        "  %gt_i = phi i32 [ %gt0_, %g_tmp ], [ %gt_u, %g_tmp_u8 ]",
        "  %gt_st = phi i32 [ 1, %g_tmp ], [ 2, %g_tmp_u8 ]",
        "  %gtp = getelementptr inbounds [4 x i64], ptr %ltmp, i64 0, i32 %gt_i",
        "  %gt_v = load i64, ptr %gtp, align 8",
        "  br label %g_push",
        "g_int_u8:",
    ])
    gi_b1 = ah.ld(out, tg2, "i8", gbc_a, 1, 1)
    out.extend([
        f"  %gi_64 = zext i8 {gi_b1} to i64",
        "  %gi_sh = shl nuw nsw i64 %gi_64, 3",
        "  %gint_v = or i64 %gi_sh, 1",
        "  br label %g_push",
        "g_chr_u8:",
    ])
    gc_b1 = ah.ld(out, tg2, "i8", gbc_a, 1, 1)
    out.extend([
        f"  %gc_64 = zext i8 {gc_b1} to i64",
        "  %gc_sh = shl nuw nsw i64 %gc_64, 3",
        "  %gchr_v = or i64 %gc_sh, 2",
        "  br label %g_push",
        "g_retnil:",
        "  ret i64 %g_nil",
        "g_rettop:",
        "  %gr_empty = icmp eq i32 %d, 0",
        "  br i1 %gr_empty, label %decline, label %g_rettop_ok, !prof !1",
        "g_rettop_ok:",
        "  %gr_i = add nsw i32 %d, -1",
        "  %gr_p = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gr_i",
        "  %gr_v = load i64, ptr %gr_p, align 8",
        "  ret i64 %gr_v",
        "g_nop:",
        "  %pc_gnop = add nuw nsw i32 %pc, 1",
        "  br label %g_next",
        "g_add:",
        "  %ga_d1 = add nsw i32 %d, -1",
        "  %ga_d2 = add nsw i32 %d, -2",
        "  %ga_p1 = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %ga_d1",
        "  %ga_p2 = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %ga_d2",
        "  %ga_r = load i64, ptr %ga_p1, align 8",
        "  %ga_l = load i64, ptr %ga_p2, align 8",
        "  %ga_b = and i64 %ga_l, %ga_r",
        "  %ga_s = and i64 %ga_b, 1",
        "  %ga_ok = icmp ne i64 %ga_s, 0",
        "  br i1 %ga_ok, label %g_add_do, label %decline, !prof !0",
        "g_add_do:",
        "  %ga_r0 = add i64 %ga_r, -1",
        "  %ga_ov = call { i64, i1 } @llvm.sadd.with.overflow.i64(i64 %ga_l, i64 %ga_r0)",
        "  %ga_res = extractvalue { i64, i1 } %ga_ov, 0",
        "  %ga_fl = extractvalue { i64, i1 } %ga_ov, 1",
        "  br i1 %ga_fl, label %decline, label %g_bin, !prof !1",
        "g_sub:",
        "  %gs_d1 = add nsw i32 %d, -1",
        "  %gs_d2 = add nsw i32 %d, -2",
        "  %gs_p1 = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gs_d1",
        "  %gs_p2 = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gs_d2",
        "  %gs_r = load i64, ptr %gs_p1, align 8",
        "  %gs_l = load i64, ptr %gs_p2, align 8",
        "  %gs_b = and i64 %gs_l, %gs_r",
        "  %gs_s = and i64 %gs_b, 1",
        "  %gs_ok = icmp ne i64 %gs_s, 0",
        "  br i1 %gs_ok, label %g_sub_do, label %decline, !prof !0",
        "g_sub_do:",
        "  %gs_r0 = add i64 %gs_r, -1",
        "  %gs_ov = call { i64, i1 } @llvm.ssub.with.overflow.i64(i64 %gs_l, i64 %gs_r0)",
        "  %gs_res = extractvalue { i64, i1 } %gs_ov, 0",
        "  %gs_fl = extractvalue { i64, i1 } %gs_ov, 1",
        "  br i1 %gs_fl, label %decline, label %g_bin, !prof !1",
        "g_mul:",
        "  %gm_d1 = add nsw i32 %d, -1",
        "  %gm_d2 = add nsw i32 %d, -2",
        "  %gm_p1 = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gm_d1",
        "  %gm_p2 = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gm_d2",
        "  %gm_r = load i64, ptr %gm_p1, align 8",
        "  %gm_l = load i64, ptr %gm_p2, align 8",
        "  %gm_b = and i64 %gm_l, %gm_r",
        "  %gm_s = and i64 %gm_b, 1",
        "  %gm_ok = icmp ne i64 %gm_s, 0",
        "  br i1 %gm_ok, label %g_mul_do, label %decline, !prof !0",
        "g_mul_do:",
        "  %gm_lv = ashr i64 %gm_l, 3",
        "  %gm_rv = ashr i64 %gm_r, 3",
        "  %gm_ov = call { i64, i1 } @llvm.smul.with.overflow.i64(i64 %gm_lv, i64 %gm_rv)",
        "  %gm_p = extractvalue { i64, i1 } %gm_ov, 0",
        "  %gm_f0 = extractvalue { i64, i1 } %gm_ov, 1",
        "  %gm_hi = ashr i64 %gm_p, 60",
        "  %gm_hi1 = add i64 %gm_hi, 1",
        "  %gm_f1 = icmp ugt i64 %gm_hi1, 1",
        "  %gm_fl = or i1 %gm_f0, %gm_f1",
        "  %gm_sh = shl i64 %gm_p, 3",
        "  %gm_res = or i64 %gm_sh, 1",
        "  br i1 %gm_fl, label %decline, label %g_bin, !prof !1",
        "g_band:",
        "  %gba_d1 = add nsw i32 %d, -1",
        "  %gba_d2 = add nsw i32 %d, -2",
        "  %gba_p1 = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gba_d1",
        "  %gba_p2 = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gba_d2",
        "  %gba_r = load i64, ptr %gba_p1, align 8",
        "  %gba_l = load i64, ptr %gba_p2, align 8",
        "  %gba_res = and i64 %gba_l, %gba_r",
        "  %gba_s = and i64 %gba_res, 1",
        "  %gba_ok = icmp ne i64 %gba_s, 0",
        "  br i1 %gba_ok, label %g_bin, label %decline, !prof !0",
        "g_bor:",
        "  %gbo_d1 = add nsw i32 %d, -1",
        "  %gbo_d2 = add nsw i32 %d, -2",
        "  %gbo_p1 = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gbo_d1",
        "  %gbo_p2 = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gbo_d2",
        "  %gbo_r = load i64, ptr %gbo_p1, align 8",
        "  %gbo_l = load i64, ptr %gbo_p2, align 8",
        "  %gbo_b = and i64 %gbo_l, %gbo_r",
        "  %gbo_s = and i64 %gbo_b, 1",
        "  %gbo_ok = icmp ne i64 %gbo_s, 0",
        "  %gbo_res = or i64 %gbo_l, %gbo_r",
        "  br i1 %gbo_ok, label %g_bin, label %decline, !prof !0",
        "g_cmp:",
        "  %gc_d1 = add nsw i32 %d, -1",
        "  %gc_d2 = add nsw i32 %d, -2",
        "  %gc_p1 = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gc_d1",
        "  %gc_p2 = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gc_d2",
        "  %gc_r = load i64, ptr %gc_p1, align 8",
        "  %gc_l = load i64, ptr %gc_p2, align 8",
        "  %gc_b = and i64 %gc_l, %gc_r",
        "  %gc_s = and i64 %gc_b, 1",
        "  %gc_ok = icmp ne i64 %gc_s, 0",
        "  br i1 %gc_ok, label %g_cmp_do, label %decline, !prof !0",
        "g_cmp_do:",
        "  %gc_lt = icmp slt i64 %gc_l, %gc_r",
        "  %gc_gt = icmp sgt i64 %gc_l, %gc_r",
        "  %gc_le = icmp sle i64 %gc_l, %gc_r",
        "  %gc_ge = icmp sge i64 %gc_l, %gc_r",
        "  %gc_eq = icmp eq i64 %gc_l, %gc_r",
        "  %gc_ne = icmp ne i64 %gc_l, %gc_r",
        "  %g98 = icmp eq i32 %gop, 98",
        "  %g99 = icmp eq i32 %gop, 99",
        "  %g100 = icmp eq i32 %gop, 100",
        "  %g101 = icmp eq i32 %gop, 101",
        "  %g102 = icmp eq i32 %gop, 102",
        "  %gcb4 = select i1 %g102, i1 %gc_eq, i1 %gc_ne",
        "  %gcb3 = select i1 %g101, i1 %gc_ge, i1 %gcb4",
        "  %gcb2 = select i1 %g100, i1 %gc_le, i1 %gcb3",
        "  %gcb1 = select i1 %g99, i1 %gc_gt, i1 %gcb2",
        "  %gcb0 = select i1 %g98, i1 %gc_lt, i1 %gcb1",
        "  %gc_res = select i1 %gcb0, i64 %g_true, i64 %g_false",
        "  br label %g_bin",
        "g_id:",
        "  %gid_d1 = add nsw i32 %d, -1",
        "  %gid_d2 = add nsw i32 %d, -2",
        "  %gid_p1 = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gid_d1",
        "  %gid_p2 = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gid_d2",
        "  %gid_r = load i64, ptr %gid_p1, align 8",
        "  %gid_l = load i64, ptr %gid_p2, align 8",
        "  %gid_lt = and i64 %gid_l, 7",
        "  %gid_lp = icmp eq i64 %gid_lt, 0",
        "  br i1 %gid_lp, label %g_id_lf, label %g_id_cr",
        "g_id_lf:",
    ])
    gidl_a = ah.oop_to_addr(out, tg2, "%gid_l")
    gidl_h = ah.ld(out, tg2, "i32", gidl_a, 0, 4)
    out.extend([
        f"  %gidl_fm = and i32 {gidl_h}, 4194295",
        "  %gidl_is = icmp eq i32 %gidl_fm, 0",
        "  br i1 %gidl_is, label %decline, label %g_id_cr, !prof !1",
        "g_id_cr:",
        "  %gid_rt = and i64 %gid_r, 7",
        "  %gid_rp = icmp eq i64 %gid_rt, 0",
        "  br i1 %gid_rp, label %g_id_rf, label %g_id_ev",
        "g_id_rf:",
    ])
    gidr_a = ah.oop_to_addr(out, tg2, "%gid_r")
    gidr_h = ah.ld(out, tg2, "i32", gidr_a, 0, 4)
    out.extend([
        f"  %gidr_fm = and i32 {gidr_h}, 4194295",
        "  %gidr_is = icmp eq i32 %gidr_fm, 0",
        "  br i1 %gidr_is, label %decline, label %g_id_ev, !prof !1",
        "g_id_ev:",
        "  %gid_eq = icmp eq i64 %gid_l, %gid_r",
        "  %gid_ne = icmp eq i32 %gop, 120",
        "  %gid_b = xor i1 %gid_eq, %gid_ne",
        "  %gid_res = select i1 %gid_b, i64 %g_true, i64 %g_false",
        "  br label %g_bin",
        "g_bin:",
        "  %gb_v = phi i64 [ %ga_res, %g_add_do ], [ %gs_res, %g_sub_do ], [ %gm_res, %g_mul_do ], [ %gba_res, %g_band ], [ %gbo_res, %g_bor ], [ %gc_res, %g_cmp_do ], [ %gid_res, %g_id_ev ]",
        "  %gb_i = add nsw i32 %d, -2",
        "  %gb_p = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gb_i",
        "  store i64 %gb_v, ptr %gb_p, align 8",
        "  %d_gb = add nsw i32 %d, -1",
        "  %pc_gb = add nuw nsw i32 %pc, 1",
        "  br label %g_next",
        "g_pxy:",
        "  %gpx_i = add nsw i32 %d, -1",
        "  %gpx_p = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gpx_i",
        "  %gpx_r = load i64, ptr %gpx_p, align 8",
        "  %gpx_rt = and i64 %gpx_r, 7",
        "  %gpx_rp = icmp eq i64 %gpx_rt, 0",
        f"  %gpx_hp = getelementptr inbounds i8, ptr %vm, i64 {OFF_POINT_HDR}",
        "  %gpx_hdr = load i64, ptr %gpx_hp, align 8",
        "  %gpx_hok = icmp ne i64 %gpx_hdr, 0",
        "  %gpx_ok0 = and i1 %gpx_rp, %gpx_hok",
        "  br i1 %gpx_ok0, label %g_pxy_chk, label %decline, !prof !0",
        "g_pxy_chk:",
    ])
    gpx_a = ah.oop_to_addr(out, tg2, "%gpx_r")
    gpx_h = ah.ld(out, tg2, "i32", gpx_a, 0, 4)
    out.extend([
        f"  %gpx_rci = and i32 {gpx_h}, 4194303",
        "  %gpx_h32 = trunc i64 %gpx_hdr to i32",
        "  %gpx_pci = and i32 %gpx_h32, 4194303",
        "  %gpx_m = icmp eq i32 %gpx_rci, %gpx_pci",
        "  br i1 %gpx_m, label %g_pxy_ld, label %decline, !prof !0",
        "g_pxy_ld:",
        "  %gpx_isy = icmp eq i32 %gop, 127",
        "  %gpx_off = select i1 %gpx_isy, i64 16, i64 8",
    ])
    gpx_ep = ah.add_i64(out, tg2, gpx_a, "%gpx_off")
    gpx_v = ah.ld(out, tg2, "i64", gpx_ep, 0, 8)
    out.extend([
        f"  store i64 {gpx_v}, ptr %gpx_p, align 8",
        "  %pc_gpx = add nuw nsw i32 %pc, 1",
        "  br label %g_next",
        "g_pop:",
        "  %d_gpop = add nsw i32 %d, -1",
        "  %pc_gpop = add nuw nsw i32 %pc, 1",
        "  br label %g_next",
        "g_sju:",
        "  %gsju_o0 = and i32 %gop, 7",
        "  %gsju_o = add nuw nsw i32 %gsju_o0, 2",
        "  %pc_gsju = add nuw nsw i32 %pc, %gsju_o",
        "  br label %g_next",
        "g_ju8:",
    ])
    gju_b1 = ah.ld(out, tg2, "i8", gbc_a, 1, 1)
    out.extend([
        f"  %gju_o = zext i8 {gju_b1} to i32",
        "  %gju_p2 = add nuw nsw i32 %pc, 2",
        "  %pc_gju = add nuw nsw i32 %gju_p2, %gju_o",
        "  br label %g_next",
        "g_sjc:",
        "  %gsjc_o0 = and i32 %gop, 7",
        "  %gsjc_o = add nuw nsw i32 %gsjc_o0, 1",
        "  %gsjc_f = icmp uge i32 %gop, 192",
        "  br label %g_jcond",
        "g_jcu8:",
    ])
    gjc_b1 = ah.ld(out, tg2, "i8", gbc_a, 1, 1)
    out.extend([
        f"  %gjc_o = zext i8 {gjc_b1} to i32",
        "  %gjc_f = icmp eq i32 %gop, 239",
        "  br label %g_jcond",
        "g_jcond:",
        "  %gj_o = phi i32 [ %gsjc_o, %g_sjc ], [ %gjc_o, %g_jcu8 ]",
        "  %gj_st = phi i32 [ 1, %g_sjc ], [ 2, %g_jcu8 ]",
        "  %gj_f = phi i1 [ %gsjc_f, %g_sjc ], [ %gjc_f, %g_jcu8 ]",
        "  %gj_d1 = add nsw i32 %d, -1",
        "  %gj_p = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gj_d1",
        "  %gj_v = load i64, ptr %gj_p, align 8",
        "  %gj_t = icmp eq i64 %gj_v, %g_true",
        "  %gj_fv = icmp eq i64 %gj_v, %g_false",
        "  %gj_b = or i1 %gj_t, %gj_fv",
        "  br i1 %gj_b, label %g_jcond_ok, label %decline, !prof !0",
        "g_jcond_ok:",
        "  %gj_take = select i1 %gj_f, i1 %gj_fv, i1 %gj_t",
        "  %gj_p0 = add nuw nsw i32 %pc, %gj_st",
        "  %gj_p1 = add nuw nsw i32 %gj_p0, %gj_o",
        "  %pc_gjc = select i1 %gj_take, i32 %gj_p1, i32 %gj_p0",
        "  br label %g_next",
        "g_stmp:",
        "  %gst0 = sub nsw i32 %gop, 208",
        "  br label %g_stmp_do",
        "g_stmp_u8:",
    ])
    gst_b1 = ah.ld(out, tg2, "i8", gbc_a, 1, 1)
    out.extend([
        f"  %gst_u = zext i8 {gst_b1} to i32",
        "  %gst_ok = icmp ult i32 %gst_u, 4",
        "  %gst_popu = icmp eq i32 %gop, 242",
        "  br i1 %gst_ok, label %g_stmp_do, label %decline",
        "g_stmp_do:",
        "  %gst_i = phi i32 [ %gst0, %g_stmp ], [ %gst_u, %g_stmp_u8 ]",
        "  %gst_st = phi i32 [ 1, %g_stmp ], [ 2, %g_stmp_u8 ]",
        "  %gst_pop = phi i1 [ true, %g_stmp ], [ %gst_popu, %g_stmp_u8 ]",
        "  %gst_d1 = add nsw i32 %d, -1",
        "  %gst_vp = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gst_d1",
        "  %gst_v = load i64, ptr %gst_vp, align 8",
        "  %gst_tp = getelementptr inbounds [4 x i64], ptr %ltmp, i64 0, i32 %gst_i",
        "  store i64 %gst_v, ptr %gst_tp, align 8",
        "  %d_gst = select i1 %gst_pop, i32 %gst_d1, i32 %d",
        "  %pc_gst = add nuw nsw i32 %pc, %gst_st",
        "  br label %g_next",
        "g_rt_ld:",
    ])
    grt_ri = ah.ld(out, tg2, "i8", gbc_a, 1, 1)
    grt_ti = ah.ld(out, tg2, "i8", gbc_a, 2, 1)
    out.extend([
        f"  %grt_ti32 = zext i8 {grt_ti} to i32",
        "  %grt_ok = icmp ult i32 %grt_ti32, 4",
        "  br i1 %grt_ok, label %g_rt_ld_ok, label %decline",
        "g_rt_ld_ok:",
        "  %grt_tp = getelementptr inbounds [4 x i64], ptr %ltmp, i64 0, i32 %grt_ti32",
        "  %grt_tv = load i64, ptr %grt_tp, align 8",
        f"  %grt_ri64 = zext i8 {grt_ri} to i64",
        "  %grt_so0 = shl nuw nsw i64 %grt_ri64, 3",
        "  %grt_so = add nuw nsw i64 %grt_so0, 8",
    ])
    grt_a = ah.oop_to_addr(out, tg2, "%grt_tv")
    grt_ep = ah.add_i64(out, tg2, grt_a, "%grt_so")
    ah.ld(out, tg2, "i64", grt_ep, 0, 8, dst="%grt_v")
    out.extend([
        "  br label %g_push",
        "g_rt_st:",
    ])
    gsrt_ri = ah.ld(out, tg2, "i8", gbc_a, 1, 1)
    gsrt_ti = ah.ld(out, tg2, "i8", gbc_a, 2, 1)
    out.extend([
        f"  %gsrt_ti32 = zext i8 {gsrt_ti} to i32",
        "  %gsrt_ok = icmp ult i32 %gsrt_ti32, 4",
        "  br i1 %gsrt_ok, label %g_rt_st_chk, label %decline",
        "g_rt_st_chk:",
        "  %gsrt_d1 = add nsw i32 %d, -1",
        "  %gsrt_vp = getelementptr inbounds [8 x i64], ptr %estk, i64 0, i32 %gsrt_d1",
        "  %gsrt_val = load i64, ptr %gsrt_vp, align 8",
        "  %gsrt_tp = getelementptr inbounds [4 x i64], ptr %ltmp, i64 0, i32 %gsrt_ti32",
        "  %gsrt_tv = load i64, ptr %gsrt_tp, align 8",
        "  %gsrt_vt = and i64 %gsrt_val, 7",
        "  %gsrt_vptr = icmp eq i64 %gsrt_vt, 0",
        "  br i1 %gsrt_vptr, label %g_rt_st_wb, label %g_rt_st_do, !prof !1",
        "g_rt_st_wb:",
        f"  %gsrt_smp = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPACE_MASK}",
        "  %gsrt_sm = load i64, ptr %gsrt_smp, align 8",
        f"  %gsrt_omp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OLD_MASK}",
        "  %gsrt_om = load i64, ptr %gsrt_omp, align 8",
        f"  %gsrt_psp = getelementptr inbounds i8, ptr %vm, i64 {OFF_PERM_START}",
        "  %gsrt_ps = load i64, ptr %gsrt_psp, align 8",
        "  %gsrt_rm = and i64 %gsrt_tv, %gsrt_sm",
        "  %gsrt_old = icmp eq i64 %gsrt_rm, %gsrt_om",
        "  %gsrt_perm = icmp uge i64 %gsrt_tv, %gsrt_ps",
        "  %gsrt_need = or i1 %gsrt_old, %gsrt_perm",
        "  br i1 %gsrt_need, label %decline, label %g_rt_st_do, !prof !1",
        "g_rt_st_do:",
        f"  %gsrt_ri64 = zext i8 {gsrt_ri} to i64",
        "  %gsrt_so0 = shl nuw nsw i64 %gsrt_ri64, 3",
        "  %gsrt_so = add nuw nsw i64 %gsrt_so0, 8",
    ])
    gsrt_a = ah.oop_to_addr(out, tg2, "%gsrt_tv")
    gsrt_ep = ah.add_i64(out, tg2, gsrt_a, "%gsrt_so")
    ah.st(out, tg2, "i64", "%gsrt_val", gsrt_ep, 0, 8)
    out.extend([
        "  %gsrt_pop = icmp eq i32 %gop, 253",
        "  %d_gsrt = select i1 %gsrt_pop, i32 %gsrt_d1, i32 %d",
        "  %pc_gsrt = add nuw nsw i32 %pc, 3",
        "  br label %g_next",
        "g_next:",
        "  %pc_n = phi i32 [ %pc_gp, %g_push_ok ], [ %pc_gnop, %g_nop ], [ %pc_gb, %g_bin ], [ %pc_gpx, %g_pxy_ld ], [ %pc_gpop, %g_pop ], [ %pc_gsju, %g_sju ], [ %pc_gju, %g_ju8 ], [ %pc_gjc, %g_jcond_ok ], [ %pc_gst, %g_stmp_do ], [ %pc_gsrt, %g_rt_st_do ]",
        "  %d_n = phi i32 [ %d_gp, %g_push_ok ], [ %d, %g_nop ], [ %d_gb, %g_bin ], [ %d, %g_pxy_ld ], [ %d_gpop, %g_pop ], [ %d, %g_sju ], [ %d, %g_ju8 ], [ %gj_d1, %g_jcond_ok ], [ %d_gst, %g_stmp_do ], [ %d_gsrt, %g_rt_st_do ]",
        "  br label %g_disp",
        "decline:",
        f"  ret i64 {AOT_DECLINE_SENTINEL}",
        "}",
    ])
    return "\n".join(out)


def emit_aot_block_loop_entry_fast_path(
    m: dict,
    ah: AddrHelper,
    is_wasm: bool,
    tg: TempGen,
    bc_start: int,
    num_args: int,
    num_temps: int,
    bc: List[int],
    rcvr0: str,
    out: List[str],
) -> Optional[str]:
    """Emit Reflectivity-safe, hoisted-leaf-block AOT fast loop at normal_entry for:
      - Number>>#to:do:
      - SequenceableCollection>>#do:
      - Collection>>#inject:into:
      - Dictionary>>#associationsDo:
      - Dictionary>>#keysAndValuesDo:
    Returns the label to jump to from normal_entry (or None if not one of these methods)."""
    name = m["name"]

    def emit_load_closure_parts(blk_v: str, pfx: str) -> Tuple[str, str, str, str]:
        ba = ah.oop_to_addr(out, tg, blk_v)
        cb = ah.ld(out, tg, "i64", ba, 16, 8)
        br = ah.ld(out, tg, "i64", ba, 32, 8)
        ns8 = ah.ld(out, tg, "i8", ba, 7, 1)
        out.extend([
            f"  %{pfx}_h1 = icmp uge i8 {ns8}, 5",
            f"  br i1 %{pfx}_h1, label %{pfx}_lc0, label %{pfx}_nc0",
            f"{pfx}_lc0:",
        ])
        c0_v = ah.ld(out, tg, "i64", ba, 40, 8)
        out.extend([
            f"  %{pfx}_h2 = icmp uge i8 {ns8}, 6",
            f"  br i1 %{pfx}_h2, label %{pfx}_lc1, label %{pfx}_nc1",
            f"{pfx}_lc1:",
        ])
        c1_v = ah.ld(out, tg, "i64", ba, 48, 8)
        out.extend([
            f"  br label %{pfx}_nc1",
            f"{pfx}_nc0:",
            f"  br label %{pfx}_nc1",
            f"{pfx}_nc1:",
            f"  %{pfx}_c0 = phi i64 [ %vm_nil, %{pfx}_nc0 ], [ {c0_v}, %{pfx}_lc0 ], [ {c0_v}, %{pfx}_lc1 ]",
            f"  %{pfx}_c1 = phi i64 [ %vm_nil, %{pfx}_nc0 ], [ %vm_nil, %{pfx}_lc0 ], [ {c1_v}, %{pfx}_lc1 ]",
        ])
        return cb, br, f"%{pfx}_c0", f"%{pfx}_c1"

    def emit_pure_array_check(arr_v: str, pfx: str, fail_lbl: str, max_ns: Optional[int] = None) -> Tuple[str, str]:
        out.extend([
            f"  %{pfx}_at = and i64 {arr_v}, 7",
            f"  %{pfx}_ap = icmp eq i64 %{pfx}_at, 0",
            f"  br i1 %{pfx}_ap, label %{pfx}_ahdr, label %{fail_lbl}, !prof !0",
            f"{pfx}_ahdr:",
        ])
        aa = ah.oop_to_addr(out, tg, arr_v)
        ahdr = ah.ld(out, tg, "i32", aa, 0, 4)
        ans8 = ah.ld(out, tg, "i8", aa, 7, 1)
        out.extend([
            f"  %{pfx}_am = and i32 {ahdr}, 524287999",
            f"  %{pfx}_aok = icmp eq i32 %{pfx}_am, 33554483",
            f"  br i1 %{pfx}_aok, label %{pfx}_ans, label %{fail_lbl}, !prof !0",
            f"{pfx}_ans:",
            f"  %{pfx}_aov = icmp eq i8 {ans8}, -1",
            f"  br i1 %{pfx}_aov, label %{pfx}_aovb, label %{pfx}_asmb, !prof !1",
            f"{pfx}_aovb:",
        ])
        aov_raw = ah.ld(out, tg, "i64", aa, -8, 8)
        out.extend([
            f"  %{pfx}_abig = and i64 {aov_raw}, 72057594037927935",
            f"  br label %{pfx}_agot",
            f"{pfx}_asmb:",
            f"  %{pfx}_asm = zext i8 {ans8} to i64",
            f"  br label %{pfx}_agot",
            f"{pfx}_agot:",
            f"  %{pfx}_ns = phi i64 [ %{pfx}_abig, %{pfx}_aovb ], [ %{pfx}_asm, %{pfx}_asmb ]",
        ])
        if max_ns is not None:
            out.extend([
                f"  %{pfx}_nsok = icmp ule i64 %{pfx}_ns, {max_ns}",
                f"  br i1 %{pfx}_nsok, label %{pfx}_aok_go, label %{fail_lbl}, !prof !0",
                f"{pfx}_aok_go:",
            ])
        return aa, f"%{pfx}_ns"

    def emit_hb_check(pfx: str, due_lbl: str, ok_lbl: str) -> None:
        if is_wasm:
            out.extend([
                f"  %{pfx}_hbc = load i32, ptr @ioHeartbeatPollCountdown, align 4",
                f"  %{pfx}_hbd = sub i32 %{pfx}_hbc, 256",
                f"  store i32 %{pfx}_hbd, ptr @ioHeartbeatPollCountdown, align 4",
                f"  %{pfx}_hdue = icmp slt i32 %{pfx}_hbd, 0",
                f"  %{pfx}_lim = load ptr, ptr %vm_limp, align 8",
                f"  %{pfx}_ovf = icmp ult ptr %sp_in, %{pfx}_lim",
                f"  %{pfx}_chk = or i1 %{pfx}_hdue, %{pfx}_ovf",
                f"  br i1 %{pfx}_chk, label %{due_lbl}, label %{ok_lbl}, !prof !1",
            ])
        else:
            out.extend([
                f"  %{pfx}_lim = load volatile ptr, ptr %vm_limp, align 8",
                f"  %{pfx}_chk = icmp ult ptr %sp_in, %{pfx}_lim",
                f"  br i1 %{pfx}_chk, label %{due_lbl}, label %{ok_lbl}, !prof !1",
            ])

    def emit_sym_match(sym_v: str, target_bytes: bytes, pfx: str, fail_lbl: str, ok_lbl: str) -> None:
        n = len(target_bytes)
        out.extend([
            f"  %{pfx}_t = and i64 {sym_v}, 7",
            f"  %{pfx}_p = icmp eq i64 %{pfx}_t, 0",
            f"  br i1 %{pfx}_p, label %{pfx}_hdr, label %{fail_lbl}, !prof !0",
            f"{pfx}_hdr:",
        ])
        sa = ah.oop_to_addr(out, tg, sym_v)
        sh = ah.ld(out, tg, "i32", sa, 0, 4)
        sns = ah.ld(out, tg, "i8", sa, 7, 1)
        out.extend([
            f"  %{pfx}_f0 = lshr i32 {sh}, 24",
            f"  %{pfx}_f = and i32 %{pfx}_f0, 31",
            f"  %{pfx}_f1 = icmp uge i32 %{pfx}_f, 16",
            f"  %{pfx}_f2 = icmp ule i32 %{pfx}_f, 23",
            f"  %{pfx}_nsok = icmp ne i8 {sns}, -1",
            f"  %{pfx}_ns32 = zext i8 {sns} to i32",
            f"  %{pfx}_b0 = shl nuw nsw i32 %{pfx}_ns32, 3",
            f"  %{pfx}_pad = and i32 %{pfx}_f, 7",
            f"  %{pfx}_blen = sub nsw i32 %{pfx}_b0, %{pfx}_pad",
            f"  %{pfx}_lok = icmp eq i32 %{pfx}_blen, {n}",
            f"  %{pfx}_m0 = and i1 %{pfx}_f1, %{pfx}_f2",
            f"  %{pfx}_m1 = and i1 %{pfx}_nsok, %{pfx}_lok",
            f"  %{pfx}_hok = and i1 %{pfx}_m0, %{pfx}_m1",
            f"  br i1 %{pfx}_hok, label %{pfx}_cmp, label %{fail_lbl}, !prof !0",
            f"{pfx}_cmp:",
        ])
        if n == 3:
            w0 = ah.ld(out, tg, "i16", sa, 8, 1)
            b2 = ah.ld(out, tg, "i8", sa, 10, 1)
            e0 = int.from_bytes(target_bytes[0:2], "little")
            e2 = target_bytes[2]
            out.extend([
                f"  %{pfx}_c0 = icmp eq i16 {w0}, {e0}",
                f"  %{pfx}_c1 = icmp eq i8 {b2}, {e2}",
                f"  %{pfx}_ok = and i1 %{pfx}_c0, %{pfx}_c1",
                f"  br i1 %{pfx}_ok, label %{ok_lbl}, label %{fail_lbl}, !prof !0",
            ])
        elif n == 7:
            w0 = ah.ld(out, tg, "i32", sa, 8, 1)
            w1 = ah.ld(out, tg, "i32", sa, 11, 1)
            e0 = int.from_bytes(target_bytes[0:4], "little", signed=True)
            e1 = int.from_bytes(target_bytes[3:7], "little", signed=True)
            out.extend([
                f"  %{pfx}_c0 = icmp eq i32 {w0}, {e0}",
                f"  %{pfx}_c1 = icmp eq i32 {w1}, {e1}",
                f"  %{pfx}_ok = and i1 %{pfx}_c0, %{pfx}_c1",
                f"  br i1 %{pfx}_ok, label %{ok_lbl}, label %{fail_lbl}, !prof !0",
            ])
        elif n == 12:
            q0 = ah.ld(out, tg, "i64", sa, 8, 1)
            w1 = ah.ld(out, tg, "i32", sa, 16, 1)
            e0 = int.from_bytes(target_bytes[0:8], "little", signed=True)
            e1 = int.from_bytes(target_bytes[8:12], "little", signed=True)
            out.extend([
                f"  %{pfx}_c0 = icmp eq i64 {q0}, {e0}",
                f"  %{pfx}_c1 = icmp eq i32 {w1}, {e1}",
                f"  %{pfx}_ok = and i1 %{pfx}_c0, %{pfx}_c1",
                f"  br i1 %{pfx}_ok, label %{ok_lbl}, label %{fail_lbl}, !prof !0",
            ])
        elif n == 15:
            q0 = ah.ld(out, tg, "i64", sa, 8, 1)
            q1 = ah.ld(out, tg, "i64", sa, 15, 1)
            e0 = int.from_bytes(target_bytes[0:8], "little", signed=True)
            e1 = int.from_bytes(target_bytes[7:15], "little", signed=True)
            out.extend([
                f"  %{pfx}_c0 = icmp eq i64 {q0}, {e0}",
                f"  %{pfx}_c1 = icmp eq i64 {q1}, {e1}",
                f"  %{pfx}_ok = and i1 %{pfx}_c0, %{pfx}_c1",
                f"  br i1 %{pfx}_ok, label %{ok_lbl}, label %{fail_lbl}, !prof !0",
            ])

    def emit_inner_cb_match(cb_v: str, exp_bytes: bytes, pfx: str, fail_lbl: str, ok_lbl: str) -> str:
        n = len(exp_bytes)
        out.extend([
            f"  %{pfx}_t = and i64 {cb_v}, 7",
            f"  %{pfx}_p = icmp eq i64 %{pfx}_t, 0",
            f"  br i1 %{pfx}_p, label %{pfx}_hdr, label %{fail_lbl}, !prof !0",
            f"{pfx}_hdr:",
        ])
        ca = ah.oop_to_addr(out, tg, cb_v)
        ch = ah.ld(out, tg, "i32", ca, 0, 4)
        cns = ah.ld(out, tg, "i8", ca, 7, 1)
        chd = ah.ld(out, tg, "i64", ca, 8, 8)
        out.extend([
            f"  %{pfx}_f0 = lshr i32 {ch}, 24",
            f"  %{pfx}_f = and i32 %{pfx}_f0, 31",
            f"  %{pfx}_fok = icmp uge i32 %{pfx}_f, 24",
            f"  %{pfx}_nsok = icmp ne i8 {cns}, -1",
            f"  %{pfx}_ns32 = zext i8 {cns} to i32",
            f"  %{pfx}_b0 = shl nuw nsw i32 %{pfx}_ns32, 3",
            f"  %{pfx}_b1 = add nuw nsw i32 %{pfx}_b0, 8",
            f"  %{pfx}_pad = and i32 %{pfx}_f, 7",
            f"  %{pfx}_clen = sub nsw i32 %{pfx}_b1, %{pfx}_pad",
            f"  %{pfx}_bcs64 = and i64 {chd}, 262136",
            f"  %{pfx}_bcs0 = trunc i64 %{pfx}_bcs64 to i32",
            f"  %{pfx}_bcs = add nuw nsw i32 %{pfx}_bcs0, 16",
            f"  %{pfx}_blen = sub nsw i32 %{pfx}_clen, %{pfx}_bcs",
            f"  %{pfx}_lok = icmp eq i32 %{pfx}_blen, {n}",
            f"  %{pfx}_m0 = and i1 %{pfx}_fok, %{pfx}_nsok",
            f"  %{pfx}_hok = and i1 %{pfx}_m0, %{pfx}_lok",
            f"  br i1 %{pfx}_hok, label %{pfx}_cmp, label %{fail_lbl}, !prof !0",
            f"{pfx}_cmp:",
        ])
        bc_a = ah.add_i32(out, tg, ca, f"%{pfx}_bcs")
        if n == 10:
            q0 = ah.ld(out, tg, "i64", bc_a, 0, 1)
            h1 = ah.ld(out, tg, "i16", bc_a, 8, 1)
            e0 = int.from_bytes(exp_bytes[0:8], "little", signed=True)
            e1 = int.from_bytes(exp_bytes[8:10], "little", signed=True)
            out.extend([
                f"  %{pfx}_c0 = icmp eq i64 {q0}, {e0}",
                f"  %{pfx}_c1 = icmp eq i16 {h1}, {e1}",
                f"  %{pfx}_ok = and i1 %{pfx}_c0, %{pfx}_c1",
                f"  br i1 %{pfx}_ok, label %{ok_lbl}, label %{fail_lbl}, !prof !0",
            ])
        elif n == 7:
            w0 = ah.ld(out, tg, "i32", bc_a, 0, 1)
            w1 = ah.ld(out, tg, "i32", bc_a, 3, 1)
            e0 = int.from_bytes(exp_bytes[0:4], "little", signed=True)
            e1 = int.from_bytes(exp_bytes[3:7], "little", signed=True)
            out.extend([
                f"  %{pfx}_c0 = icmp eq i32 {w0}, {e0}",
                f"  %{pfx}_c1 = icmp eq i32 {w1}, {e1}",
                f"  %{pfx}_ok = and i1 %{pfx}_c0, %{pfx}_c1",
                f"  br i1 %{pfx}_ok, label %{ok_lbl}, label %{fail_lbl}, !prof !0",
            ])
        return ca

    def emit_aot_events_call(pfx: str, pc_off: int, sp_expr: str, m_val: str, ok_lbl: str) -> None:
        out.extend([
            f"  %{pfx}_mp = inttoptr i64 {m_val} to ptr",
            f"  %{pfx}_ip = getelementptr inbounds i8, ptr %{pfx}_mp, i64 {bc_start + pc_off}",
            f"  %{pfx}_evr = call i32 @llvmir_rt_aot_events(ptr %vm, ptr %{pfx}_ip, ptr {sp_expr}, ptr %fp_in, i64 {m_val}, i32 {bc_start + pc_off})",
            f"  %{pfx}_evok = icmp ne i32 %{pfx}_evr, 0",
            f"  br i1 %{pfx}_evok, label %{ok_lbl}, label %{pfx}_ev_bail, !prof !0",
            f"{pfx}_ev_bail:",
            f"  ret i64 {AOT_BAILOUT_SENTINEL}",
        ])

    # 1. Number>>#to:do:
    if name == "Number>>#to:do:" and num_args == 2 and num_temps == 3 and len(bc) >= 7 and bc[:7] == [76, 210, 66, 64, 100, 239, 12]:
        out.append("  br label %fl_todo_chk")
        out.extend([
            "fl_todo_chk:",
            f"  %ft_ffp = getelementptr inbounds i8, ptr %vm, i64 {OFF_AOT_FAST_FLAGS}",
            "  %ft_ff = load i32, ptr %ft_ffp, align 4",
            "  %ft_fok = and i32 %ft_ff, 2",
            "  %ft_stop = load i64, ptr %tmp.0, align 8",
            "  %ft_blk = load i64, ptr %tmp.1, align 8",
            f"  %ft_both = and i64 {rcvr0}, %ft_stop",
            "  %ft_smi = and i64 %ft_both, 1",
            "  %ft_ok0 = icmp ne i32 %ft_fok, 0",
            "  %ft_ok1 = icmp ne i64 %ft_smi, 0",
            "  %ft_ok = and i1 %ft_ok0, %ft_ok1",
            "  br i1 %ft_ok, label %fl_todo_scan, label %pc_0_entry, !prof !0",
            "fl_todo_scan:",
            "  %ft_bcs = call i32 @llvmir_aot_scan_leaf(ptr %vm, i64 %ft_blk, i32 1, i32 0)",
            "  %ft_bok = icmp ne i32 %ft_bcs, 0",
            "  br i1 %ft_bok, label %fl_todo_prep, label %pc_0_entry, !prof !0",
            "fl_todo_prep:",
        ])
        cb, br, c0, c1 = emit_load_closure_parts("%ft_blk", "ft")
        # Check Pattern 2: [:i | s := s + i] -> [251, ri, ti(=1), 64, 96, 252/253, ri, ti(=1), 94/93]
        ftp_cba = ah.oop_to_addr(out, tg, cb)
        ftp_cbh = ah.ld(out, tg, "i32", ftp_cba, 0, 4)
        ftp_cbns = ah.ld(out, tg, "i8", ftp_cba, 7, 1)
        out.extend([
            f"  %ftp_ns32 = zext i8 {ftp_cbns} to i32",
            "  %ftp_bl0 = shl nuw nsw i32 %ftp_ns32, 3",
            "  %ftp_bl1 = add nuw nsw i32 %ftp_bl0, 8",
            f"  %ftp_cf0 = lshr i32 {ftp_cbh}, 24",
            "  %ftp_cpad = and i32 %ftp_cf0, 7",
            "  %ftp_cblen = sub nsw i32 %ftp_bl1, %ftp_cpad",
            "  %ftp_end = add nuw nsw i32 %ft_bcs, 9",
            "  %ftp_lenok = icmp ule i32 %ftp_end, %ftp_cblen",
            f"  %ftp_hasiter = icmp sle i64 {rcvr0}, %ft_stop",
            "  %ftp_preok = and i1 %ftp_lenok, %ftp_hasiter",
            "  br i1 %ftp_preok, label %fl_todo_p2_chk, label %fl_todo_hdr, !prof !0",
            "fl_todo_p2_chk:",
        ])
        ftp_bc0 = ah.add_i32(out, tg, ftp_cba, "%ft_bcs")
        ftp_w0 = ah.ld(out, tg, "i32", ftp_bc0, 0, 1)
        ftp_b4 = ah.ld(out, tg, "i8", ftp_bc0, 4, 1)
        ftp_b5 = ah.ld(out, tg, "i8", ftp_bc0, 5, 1)
        ftp_b6 = ah.ld(out, tg, "i8", ftp_bc0, 6, 1)
        ftp_b7 = ah.ld(out, tg, "i8", ftp_bc0, 7, 1)
        ftp_b8 = ah.ld(out, tg, "i8", ftp_bc0, 8, 1)
        out.extend([
            f"  %ftp_b0 = and i32 {ftp_w0}, 255",
            f"  %ftp_ri0 = lshr i32 {ftp_w0}, 8",
            "  %ftp_ri = and i32 %ftp_ri0, 255",
            f"  %ftp_ti0 = lshr i32 {ftp_w0}, 16",
            "  %ftp_ti = and i32 %ftp_ti0, 255",
            f"  %ftp_arg = lshr i32 {ftp_w0}, 24",
            f"  %ftp_b4z = zext i8 {ftp_b4} to i32",
            f"  %ftp_b5z = zext i8 {ftp_b5} to i32",
            f"  %ftp_b6z = zext i8 {ftp_b6} to i32",
            f"  %ftp_b7z = zext i8 {ftp_b7} to i32",
            f"  %ftp_b8z = zext i8 {ftp_b8} to i32",
            "  %ftp_c0 = icmp eq i32 %ftp_b0, 251",
            "  %ftp_c1 = icmp eq i32 %ftp_b4z, 96",
            "  %ftp_c2a = icmp eq i32 %ftp_b5z, 252",
            "  %ftp_c2b = icmp eq i32 %ftp_b5z, 253",
            "  %ftp_c2 = or i1 %ftp_c2a, %ftp_c2b",
            "  %ftp_c3 = icmp eq i32 %ftp_b6z, %ftp_ri",
            "  %ftp_c4 = icmp eq i32 %ftp_b7z, 1",
            "  %ftp_c5a = icmp eq i32 %ftp_b8z, 94",
            "  %ftp_c5b = icmp eq i32 %ftp_b8z, 93",
            "  %ftp_c5 = or i1 %ftp_c5a, %ftp_c5b",
            "  %ftp_c6 = icmp eq i32 %ftp_arg, 64",
            "  %ftp_c7 = icmp eq i32 %ftp_ti, 1",
            f"  %ftp_tvt = and i64 {c0}, 7",
            "  %ftp_tvp = icmp eq i64 %ftp_tvt, 0",
            "  %ftp_m0 = and i1 %ftp_c0, %ftp_c1",
            "  %ftp_m1 = and i1 %ftp_c2, %ftp_c3",
            "  %ftp_m2 = and i1 %ftp_c4, %ftp_c5",
            "  %ftp_m3 = and i1 %ftp_c6, %ftp_c7",
            "  %ftp_m01 = and i1 %ftp_m0, %ftp_m1",
            "  %ftp_m23 = and i1 %ftp_m2, %ftp_m3",
            "  %ftp_m0123 = and i1 %ftp_m01, %ftp_m23",
            "  %ftp_ok = and i1 %ftp_m0123, %ftp_tvp",
            "  br i1 %ftp_ok, label %fl_todo_p2_init, label %fl_todo_hdr, !prof !0",
            "fl_todo_p2_init:",
            "  %ftp_ri64 = zext i32 %ftp_ri to i64",
            "  %ftp_so0 = shl nuw nsw i64 %ftp_ri64, 3",
            "  %ftp_so = add nuw nsw i64 %ftp_so0, 8",
        ])
        ftp_tva0 = ah.oop_to_addr(out, tg, c0)
        ftp_sp0 = ah.add_i64(out, tg, ftp_tva0, "%ftp_so")
        ftp_s0 = ah.ld(out, tg, "i64", ftp_sp0, 0, 8)
        out.extend([
            f"  %ftp_s0t = and i64 {ftp_s0}, 1",
            "  %ftp_s0ok = icmp ne i64 %ftp_s0t, 0",
            "  br i1 %ftp_s0ok, label %fl_todo_p2_hdr, label %fl_todo_hdr, !prof !0",
            "fl_todo_p2_hdr:",
            f"  %ftp_cur = phi i64 [ {rcvr0}, %fl_todo_p2_init ], [ %ftp_nxt, %fl_todo_p2_step ]",
            f"  %ftp_acc = phi i64 [ {ftp_s0}, %fl_todo_p2_init ], [ %ftp_sum, %fl_todo_p2_step ]",
            f"  %ftp_tv = phi i64 [ {c0}, %fl_todo_p2_init ], [ %ftp_tv_b, %fl_todo_p2_step ]",
            "  %ftp_m = phi i64 [ %method_in, %fl_todo_p2_init ], [ %ftp_m_b, %fl_todo_p2_step ]",
            "  %ftp_more = icmp sle i64 %ftp_cur, %ft_stop",
            "  br i1 %ftp_more, label %fl_todo_p2_hb0, label %fl_todo_p2_done, !prof !0",
            "fl_todo_p2_hb0:",
            "  %ftp_m256 = and i64 %ftp_cur, 2040",
            "  %ftp_do_hb = icmp eq i64 %ftp_m256, 0",
            "  br i1 %ftp_do_hb, label %fl_todo_p2_hb, label %fl_todo_p2_body, !prof !1",
            "fl_todo_p2_hb:",
        ])
        emit_hb_check("ftp", "fl_todo_p2_hb_call", "fl_todo_p2_body")
        out.extend([
            "fl_todo_p2_hb_call:",
            # Commit accumulator to tempVec[ri] and spill tmp.2 = cur to StackPage before heartbeat!
        ])
        ftp_tva_hb = ah.oop_to_addr(out, tg, "%ftp_tv")
        ftp_sp_hb = ah.add_i64(out, tg, ftp_tva_hb, "%ftp_so")
        ah.st(out, tg, "i64", "%ftp_acc", ftp_sp_hb, 0, 8)
        out.extend([
            "  %ftp_t2p = getelementptr inbounds i8, ptr %fp_in, i64 -40",
            "  store i64 %ftp_cur, ptr %ftp_t2p, align 8",
        ])
        emit_aot_events_call("ftp", 2, "%sp_in", "%ftp_m", "fl_todo_p2_hb_ok")
        out.extend([
            "fl_todo_p2_hb_ok:",
            "  %ftp_mp_rl = getelementptr inbounds i8, ptr %fp_in, i64 -8",
            "  %ftp_m_rl = load i64, ptr %ftp_mp_rl, align 8",
            "  store i64 %ftp_m_rl, ptr %method.slot, align 8",
            "  %ftp_blkp_rl = getelementptr inbounds i8, ptr %fp_in, i64 16",
            "  %ftp_blk_rl = load i64, ptr %ftp_blkp_rl, align 8",
            "  store i64 %ftp_blk_rl, ptr %tmp.1, align 8",
        ])
        ftp_ba_rl = ah.oop_to_addr(out, tg, "%ftp_blk_rl")
        ftp_tv_rl = ah.ld(out, tg, "i64", ftp_ba_rl, 40, 8)
        out.extend([
            "  br label %fl_todo_p2_body",
            "fl_todo_p2_body:",
            f"  %ftp_tv_b = phi i64 [ %ftp_tv, %fl_todo_p2_hb0 ], [ %ftp_tv, %fl_todo_p2_hb ], [ {ftp_tv_rl}, %fl_todo_p2_hb_ok ]",
            "  %ftp_m_b = phi i64 [ %ftp_m, %fl_todo_p2_hb0 ], [ %ftp_m, %fl_todo_p2_hb ], [ %ftp_m_rl, %fl_todo_p2_hb_ok ]",
            "  %ftp_cur0 = add i64 %ftp_cur, -1",
            "  %ftp_sov = call { i64, i1 } @llvm.sadd.with.overflow.i64(i64 %ftp_acc, i64 %ftp_cur0)",
            "  %ftp_sum = extractvalue { i64, i1 } %ftp_sov, 0",
            "  %ftp_sfl = extractvalue { i64, i1 } %ftp_sov, 1",
            "  br i1 %ftp_sfl, label %fl_todo_p2_ov, label %fl_todo_p2_step, !prof !1",
            "fl_todo_p2_step:",
            "  %ftp_iov = call { i64, i1 } @llvm.sadd.with.overflow.i64(i64 %ftp_cur, i64 8)",
            "  %ftp_nxt = extractvalue { i64, i1 } %ftp_iov, 0",
            "  %ftp_ifl = extractvalue { i64, i1 } %ftp_iov, 1",
            "  br i1 %ftp_ifl, label %fl_todo_p2_iov, label %fl_todo_p2_hdr, !prof !1",
            "fl_todo_p2_ov:",
        ])
        ftp_tva_ov = ah.oop_to_addr(out, tg, "%ftp_tv_b")
        ftp_sp_ov = ah.add_i64(out, tg, ftp_tva_ov, "%ftp_so")
        ah.st(out, tg, "i64", "%ftp_acc", ftp_sp_ov, 0, 8)
        out.extend([
            "  store i64 %ftp_cur, ptr %tmp.2, align 8",
            "  br label %pc_2_entry",
            "fl_todo_p2_iov:",
        ])
        ftp_tva_iov = ah.oop_to_addr(out, tg, "%ftp_tv_b")
        ftp_sp_iov = ah.add_i64(out, tg, ftp_tva_iov, "%ftp_so")
        ah.st(out, tg, "i64", "%ftp_sum", ftp_sp_iov, 0, 8)
        out.extend([
            "  store i64 %ftp_cur, ptr %tmp.2, align 8",
            "  br label %pc_11_entry",
            "fl_todo_p2_done:",
        ])
        ftp_tva_d = ah.oop_to_addr(out, tg, "%ftp_tv")
        ftp_sp_d = ah.add_i64(out, tg, ftp_tva_d, "%ftp_so")
        ah.st(out, tg, "i64", "%ftp_acc", ftp_sp_d, 0, 8)
        out.extend([
            f"  ret i64 {rcvr0}",

            # General leaf-block loop for Number>>#to:do: (handles arbitrary leaf blocks!)
            "fl_todo_hdr:",
            f"  %ft_cur = phi i64 [ {rcvr0}, %ft_nc1 ], [ {rcvr0}, %fl_todo_p2_chk ], [ {rcvr0}, %fl_todo_p2_init ], [ %ft_nxt, %fl_todo_step ]",
            f"  %ft_cb = phi i64 [ {cb}, %ft_nc1 ], [ {cb}, %fl_todo_p2_chk ], [ {cb}, %fl_todo_p2_init ], [ %ft_cb_b, %fl_todo_step ]",
            f"  %ft_br = phi i64 [ {br}, %ft_nc1 ], [ {br}, %fl_todo_p2_chk ], [ {br}, %fl_todo_p2_init ], [ %ft_br_b, %fl_todo_step ]",
            f"  %ft_c0v = phi i64 [ {c0}, %ft_nc1 ], [ {c0}, %fl_todo_p2_chk ], [ {c0}, %fl_todo_p2_init ], [ %ft_c0_b, %fl_todo_step ]",
            f"  %ft_c1v = phi i64 [ {c1}, %ft_nc1 ], [ {c1}, %fl_todo_p2_chk ], [ {c1}, %fl_todo_p2_init ], [ %ft_c1_b, %fl_todo_step ]",
            "  %ft_m = phi i64 [ %method_in, %ft_nc1 ], [ %method_in, %fl_todo_p2_chk ], [ %method_in, %fl_todo_p2_init ], [ %ft_m_b, %fl_todo_step ]",
            "  %ft_more = icmp sle i64 %ft_cur, %ft_stop",
            "  br i1 %ft_more, label %fl_todo_hb0, label %fl_todo_done, !prof !0",
            "fl_todo_hb0:",
            "  %ft_m256 = and i64 %ft_cur, 2040",
            "  %ft_do_hb = icmp eq i64 %ft_m256, 0",
            "  br i1 %ft_do_hb, label %fl_todo_hb, label %fl_todo_body, !prof !1",
            "fl_todo_hb:",
        ])
        emit_hb_check("ft", "fl_todo_hb_call", "fl_todo_body")
        out.extend([
            "fl_todo_hb_call:",
            "  %ft_t2p = getelementptr inbounds i8, ptr %fp_in, i64 -40",
            "  store i64 %ft_cur, ptr %ft_t2p, align 8",
        ])
        emit_aot_events_call("ft", 2, "%sp_in", "%ft_m", "fl_todo_hb_ok")
        out.extend([
            "fl_todo_hb_ok:",
            "  %ft_mp_rl = getelementptr inbounds i8, ptr %fp_in, i64 -8",
            "  %ft_m_rl = load i64, ptr %ft_mp_rl, align 8",
            "  store i64 %ft_m_rl, ptr %method.slot, align 8",
            "  %ft_blkp_rl = getelementptr inbounds i8, ptr %fp_in, i64 16",
            "  %ft_blk_rl = load i64, ptr %ft_blkp_rl, align 8",
            "  store i64 %ft_blk_rl, ptr %tmp.1, align 8",
        ])
        ft_cb_rl, ft_br_rl, ft_c0_rl, ft_c1_rl = emit_load_closure_parts("%ft_blk_rl", "ftrl")
        out.extend([
            "  br label %fl_todo_body",
            "fl_todo_body:",
            f"  %ft_cb_b = phi i64 [ %ft_cb, %fl_todo_hb0 ], [ %ft_cb, %fl_todo_hb ], [ {ft_cb_rl}, %ftrl_nc1 ]",
            f"  %ft_br_b = phi i64 [ %ft_br, %fl_todo_hb0 ], [ %ft_br, %fl_todo_hb ], [ {ft_br_rl}, %ftrl_nc1 ]",
            f"  %ft_c0_b = phi i64 [ %ft_c0v, %fl_todo_hb0 ], [ %ft_c0v, %fl_todo_hb ], [ {ft_c0_rl}, %ftrl_nc1 ]",
            f"  %ft_c1_b = phi i64 [ %ft_c1v, %fl_todo_hb0 ], [ %ft_c1v, %fl_todo_hb ], [ {ft_c1_rl}, %ftrl_nc1 ]",
            "  %ft_m_b = phi i64 [ %ft_m, %fl_todo_hb0 ], [ %ft_m, %fl_todo_hb ], [ %ft_m_rl, %ftrl_nc1 ]",
            "  %ft_r = call i64 @llvmir_aot_eval_leaf(ptr %vm, i64 %ft_cb_b, i64 %ft_br_b, i64 %ft_cur, i64 %ft_c0_b, i64 %ft_c1_b, i64 %vm_nil, i32 %ft_bcs)",
            f"  %ft_dec = icmp eq i64 %ft_r, {AOT_DECLINE_SENTINEL}",
            "  br i1 %ft_dec, label %fl_todo_yield, label %fl_todo_step, !prof !1",
            "fl_todo_step:",
            "  %ft_ov = call { i64, i1 } @llvm.sadd.with.overflow.i64(i64 %ft_cur, i64 8)",
            "  %ft_nxt = extractvalue { i64, i1 } %ft_ov, 0",
            "  %ft_ofl = extractvalue { i64, i1 } %ft_ov, 1",
            "  br i1 %ft_ofl, label %fl_todo_yield_ov, label %fl_todo_hdr, !prof !1",
            "fl_todo_yield_ov:",
            "  store i64 %ft_cur, ptr %tmp.2, align 8",
            "  br label %pc_11_entry",
            "fl_todo_yield:",
            "  store i64 %ft_cur, ptr %tmp.2, align 8",
            "  br label %pc_2_entry",
            "fl_todo_done:",
            f"  ret i64 {rcvr0}",
        ])
        return "fl_todo_chk"

    # 2. SequenceableCollection>>#do:
    if name == "SequenceableCollection>>#do:" and num_args == 1 and num_temps == 3 and len(bc) >= 7 and bc[:7] == [76, 114, 209, 81, 245, 2, 66]:
        out.append("  br label %fl_do_chk")
        out.extend([
            "fl_do_chk:",
            f"  %fd_ffp = getelementptr inbounds i8, ptr %vm, i64 {OFF_AOT_FAST_FLAGS}",
            "  %fd_ff = load i32, ptr %fd_ffp, align 4",
            "  %fd_fm = and i32 %fd_ff, 66",
            "  %fd_fok = icmp eq i32 %fd_fm, 66",
            "  br i1 %fd_fok, label %fl_do_arr, label %pc_0_entry, !prof !0",
            "fl_do_arr:",
        ])
        aa, ns_v = emit_pure_array_check(rcvr0, "fd", "pc_0_entry")
        out.extend([
            "  %fd_blk = load i64, ptr %tmp.0, align 8",
            "  %fd_bcs = call i32 @llvmir_aot_scan_leaf(ptr %vm, i64 %fd_blk, i32 1, i32 0)",
            "  %fd_bok = icmp ne i32 %fd_bcs, 0",
            "  br i1 %fd_bok, label %fl_do_prep, label %pc_0_entry, !prof !0",
            "fl_do_prep:",
        ])
        cb, br, c0, c1 = emit_load_closure_parts("%fd_blk", "fd")
        out.extend([
            "  br label %fl_do_hdr",
            "fl_do_hdr:",
            "  %fd_i = phi i64 [ 0, %fd_nc1 ], [ %fd_i1, %fl_do_step ]",
            f"  %fd_rcvr = phi i64 [ {rcvr0}, %fd_nc1 ], [ %fd_rcvr_b, %fl_do_step ]",
            f"  %fd_cb = phi i64 [ {cb}, %fd_nc1 ], [ %fd_cb_b, %fl_do_step ]",
            f"  %fd_br = phi i64 [ {br}, %fd_nc1 ], [ %fd_br_b, %fl_do_step ]",
            f"  %fd_c0v = phi i64 [ {c0}, %fd_nc1 ], [ %fd_c0_b, %fl_do_step ]",
            f"  %fd_c1v = phi i64 [ {c1}, %fd_nc1 ], [ %fd_c1_b, %fl_do_step ]",
            "  %fd_m = phi i64 [ %method_in, %fd_nc1 ], [ %fd_m_b, %fl_do_step ]",
            f"  %fd_more = icmp ult i64 %fd_i, {ns_v}",
            "  br i1 %fd_more, label %fl_do_hb0, label %fl_do_done, !prof !0",
            "fl_do_hb0:",
            "  %fd_m256 = and i64 %fd_i, 255",
            "  %fd_nz = icmp ne i64 %fd_i, 0",
            "  %fd_z256 = icmp eq i64 %fd_m256, 0",
            "  %fd_do_hb = and i1 %fd_nz, %fd_z256",
            "  br i1 %fd_do_hb, label %fl_do_hb, label %fl_do_body, !prof !1",
            "fl_do_hb:",
        ])
        emit_hb_check("fd", "fl_do_hb_call", "fl_do_body")
        out.extend([
            "fl_do_hb_call:",
            f"  %fd_hb_nsh = shl i64 {ns_v}, 3",
            "  %fd_hb_ns = or i64 %fd_hb_nsh, 1",
            "  %fd_hb_t1p = getelementptr inbounds i8, ptr %fp_in, i64 -40",
            "  store i64 %fd_hb_ns, ptr %fd_hb_t1p, align 8",
            "  %fd_hb_ip1 = add nuw nsw i64 %fd_i, 1",
            "  %fd_hb_ish = shl i64 %fd_hb_ip1, 3",
            "  %fd_hb_ismi = or i64 %fd_hb_ish, 1",
            "  %fd_hb_t2p = getelementptr inbounds i8, ptr %fp_in, i64 -48",
            "  store i64 %fd_hb_ismi, ptr %fd_hb_t2p, align 8",
            "  %fd_hb_sp = getelementptr inbounds i64, ptr %sp_in, i64 -1",
            "  store i64 9, ptr %fd_hb_sp, align 8",
        ])
        emit_aot_events_call("fd", 6, "%fd_hb_sp", "%fd_m", "fl_do_hb_ok")
        out.extend([
            "fl_do_hb_ok:",
            "  %fd_mp_rl = getelementptr inbounds i8, ptr %fp_in, i64 -8",
            "  %fd_m_rl = load i64, ptr %fd_mp_rl, align 8",
            "  store i64 %fd_m_rl, ptr %method.slot, align 8",
            "  %fd_rp_rl = getelementptr inbounds i8, ptr %fp_in, i64 -32",
            "  %fd_r_rl = load i64, ptr %fd_rp_rl, align 8",
            "  store i64 %fd_r_rl, ptr %rcvr.slot, align 8",
            "  %fd_bp_rl = getelementptr inbounds i8, ptr %fp_in, i64 16",
            "  %fd_blk_rl = load i64, ptr %fd_bp_rl, align 8",
            "  store i64 %fd_blk_rl, ptr %tmp.0, align 8",
        ])
        fd_cb_rl, fd_br_rl, fd_c0_rl, fd_c1_rl = emit_load_closure_parts("%fd_blk_rl", "fdrl")
        out.extend([
            "  br label %fl_do_body",
            "fl_do_body:",
            "  %fd_rcvr_b = phi i64 [ %fd_rcvr, %fl_do_hb0 ], [ %fd_rcvr, %fl_do_hb ], [ %fd_r_rl, %fdrl_nc1 ]",
            f"  %fd_cb_b = phi i64 [ %fd_cb, %fl_do_hb0 ], [ %fd_cb, %fl_do_hb ], [ {fd_cb_rl}, %fdrl_nc1 ]",
            f"  %fd_br_b = phi i64 [ %fd_br, %fl_do_hb0 ], [ %fd_br, %fl_do_hb ], [ {fd_br_rl}, %fdrl_nc1 ]",
            f"  %fd_c0_b = phi i64 [ %fd_c0v, %fl_do_hb0 ], [ %fd_c0v, %fl_do_hb ], [ {fd_c0_rl}, %fdrl_nc1 ]",
            f"  %fd_c1_b = phi i64 [ %fd_c1v, %fl_do_hb0 ], [ %fd_c1v, %fl_do_hb ], [ {fd_c1_rl}, %fdrl_nc1 ]",
            "  %fd_m_b = phi i64 [ %fd_m, %fl_do_hb0 ], [ %fd_m, %fl_do_hb ], [ %fd_m_rl, %fdrl_nc1 ]",
            "  %fd_eo0 = shl nuw nsw i64 %fd_i, 3",
            "  %fd_eo = add nuw nsw i64 %fd_eo0, 8",
        ])
        fd_aa_b = ah.oop_to_addr(out, tg, "%fd_rcvr_b")
        fd_ep = ah.add_i64(out, tg, fd_aa_b, "%fd_eo")
        fd_el = ah.ld(out, tg, "i64", fd_ep, 0, 8)
        out.extend([
            f"  %fd_r = call i64 @llvmir_aot_eval_leaf(ptr %vm, i64 %fd_cb_b, i64 %fd_br_b, i64 {fd_el}, i64 %fd_c0_b, i64 %fd_c1_b, i64 %vm_nil, i32 %fd_bcs)",
            f"  %fd_dec = icmp eq i64 %fd_r, {AOT_DECLINE_SENTINEL}",
            "  br i1 %fd_dec, label %fl_do_yield, label %fl_do_step, !prof !1",
            "fl_do_step:",
            "  %fd_i1 = add nuw nsw i64 %fd_i, 1",
            "  br label %fl_do_hdr",
            "fl_do_yield:",
            "  store i64 9, ptr %stk.0, align 8",
            f"  %fd_ns_sh = shl i64 {ns_v}, 3",
            "  %fd_ns_smi = or i64 %fd_ns_sh, 1",
            "  store i64 %fd_ns_smi, ptr %tmp.1, align 8",
            "  %fd_ip1 = add nuw nsw i64 %fd_i, 1",
            "  %fd_i_sh = shl i64 %fd_ip1, 3",
            "  %fd_i_smi = or i64 %fd_i_sh, 1",
            "  store i64 %fd_i_smi, ptr %tmp.2, align 8",
            "  br label %pc_6_entry",
            "fl_do_done:",
            "  ret i64 %fd_rcvr",
        ])
        return "fl_do_chk"

    # 3. Collection>>#inject:into:
    if name == "Collection>>#inject:into:" and num_args == 2 and num_temps == 3 and len(bc) >= 4 and bc[:4] == [231, 1, 210, 64]:
        out.append("  br label %fl_inj_chk")
        out.extend([
            "fl_inj_chk:",
            f"  %fi_ffp = getelementptr inbounds i8, ptr %vm, i64 {OFF_AOT_FAST_FLAGS}",
            "  %fi_ff = load i32, ptr %fi_ffp, align 4",
            "  %fi_fm = and i32 %fi_ff, 72",
            "  %fi_fok = icmp eq i32 %fi_fm, 72",
            "  br i1 %fi_fok, label %fl_inj_lit, label %pc_0_entry, !prof !0",
            "fl_inj_lit:",
        ])
        # Verify inner CompiledBlock (lit 0) matches Collection>>#inject:into: EXACTLY!
        fi_ma = ah.oop_to_addr(out, tg, "%method_in")
        fi_icb = ah.ld(out, tg, "i64", fi_ma, 16, 8)
        fi_ica = emit_inner_cb_match(fi_icb, bytes([65, 251, 0, 2, 64, 160, 252, 0, 2, 94]), "fi_icb", "pc_0_entry", "fl_inj_lit_sym")
        out.append("fl_inj_lit_sym:")
        fi_ivv = ah.ld(out, tg, "i64", fi_ica, 16, 8)
        emit_sym_match(fi_ivv, b"value:value:", "fi_vv", "pc_0_entry", "fl_inj_arr")
        out.append("fl_inj_arr:")
        aa, ns_v = emit_pure_array_check(rcvr0, "fi", "pc_0_entry")
        out.extend([
            "  %fi_acc0 = load i64, ptr %tmp.0, align 8",
            "  %fi_blk = load i64, ptr %tmp.1, align 8",
            "  %fi_bcs = call i32 @llvmir_aot_scan_leaf(ptr %vm, i64 %fi_blk, i32 2, i32 1)",
            "  %fi_bok = icmp ne i32 %fi_bcs, 0",
            "  br i1 %fi_bok, label %fl_inj_prep, label %pc_0_entry, !prof !0",
            "fl_inj_prep:",
        ])
        cb, br, c0, c1 = emit_load_closure_parts("%fi_blk", "fi")
        # Bounds-check CompiledBlock length >= bcs + 4 before reading 4-byte pattern word!
        fip_cba = ah.oop_to_addr(out, tg, cb)
        fip_cbh = ah.ld(out, tg, "i32", fip_cba, 0, 4)
        fip_cbns = ah.ld(out, tg, "i8", fip_cba, 7, 1)
        out.extend([
            f"  %fip_ns32 = zext i8 {fip_cbns} to i32",
            "  %fip_bl0 = shl nuw nsw i32 %fip_ns32, 3",
            "  %fip_bl1 = add nuw nsw i32 %fip_bl0, 8",
            f"  %fip_cf0 = lshr i32 {fip_cbh}, 24",
            "  %fip_cpad = and i32 %fip_cf0, 7",
            "  %fip_cblen = sub nsw i32 %fip_bl1, %fip_cpad",
            "  %fip_end = add nuw nsw i32 %fi_bcs, 4",
            "  %fip_lenok = icmp ule i32 %fip_end, %fip_cblen",
            "  %fip_a0t = and i64 %fi_acc0, 1",
            "  %fip_a0s = icmp ne i64 %fip_a0t, 0",
            "  %fip_preok = and i1 %fip_lenok, %fip_a0s",
            "  br i1 %fip_preok, label %fl_inj_p1_chk, label %fl_inj_chk_gen, !prof !0",
            "fl_inj_p1_chk:",
        ])
        # Check Pattern 1 binary SmallInt ops:
        #   [:acc :x | acc + x] = 1583366464, [:acc :x | x + acc] = 1583366209 (add)
        #   [:acc :x | acc - x] = 1583432000                                   (sub)
        #   [:acc :x | acc * x] = 1583890752, [:acc :x | x * acc] = 1583890497 (mul)
        fip_bc0 = ah.add_i32(out, tg, fip_cba, "%fi_bcs")
        fip_w0 = ah.ld(out, tg, "i32", fip_bc0, 0, 1)
        out.extend([
            f"  %fip_add0 = icmp eq i32 {fip_w0}, 1583366464",
            f"  %fip_add1 = icmp eq i32 {fip_w0}, 1583366209",
            "  %fip_is_add = or i1 %fip_add0, %fip_add1",
            f"  %fip_is_sub = icmp eq i32 {fip_w0}, 1583432000",
            f"  %fip_mul0 = icmp eq i32 {fip_w0}, 1583890752",
            f"  %fip_mul1 = icmp eq i32 {fip_w0}, 1583890497",
            "  %fip_is_mul = or i1 %fip_mul0, %fip_mul1",
            "  %fip_as = or i1 %fip_is_add, %fip_is_sub",
            "  %fip_ok = or i1 %fip_as, %fip_is_mul",
            "  br i1 %fip_ok, label %fl_inj_p1_hdr, label %fl_inj_chk_gen, !prof !0",
            # Pattern 1 zero-call transactional register loop (uncapped length, in-place heartbeat)!
            "fl_inj_p1_hdr:",
            "  %fip_i = phi i64 [ 0, %fl_inj_p1_chk ], [ %fip_i1, %fl_inj_p1_step ]",
            "  %fip_acc = phi i64 [ %fi_acc0, %fl_inj_p1_chk ], [ %fip_sum, %fl_inj_p1_step ]",
            f"  %fip_rcvr = phi i64 [ {rcvr0}, %fl_inj_p1_chk ], [ %fip_rcvr_b, %fl_inj_p1_step ]",
            "  %fip_m = phi i64 [ %method_in, %fl_inj_p1_chk ], [ %fip_m_b, %fl_inj_p1_step ]",
            f"  %fip_more = icmp ult i64 %fip_i, {ns_v}",
            "  br i1 %fip_more, label %fl_inj_p1_hb0, label %fl_inj_p1_done, !prof !0",
            "fl_inj_p1_hb0:",
            "  %fip_m256 = and i64 %fip_i, 255",
            "  %fip_nz = icmp ne i64 %fip_i, 0",
            "  %fip_z256 = icmp eq i64 %fip_m256, 0",
            "  %fip_do_hb = and i1 %fip_nz, %fip_z256",
            "  br i1 %fip_do_hb, label %fl_inj_p1_hb, label %fl_inj_p1_body, !prof !1",
            "fl_inj_p1_hb:",
        ])
        emit_hb_check("fip", "fl_inj_p1_hb_call", "fl_inj_p1_body")
        out.append("fl_inj_p1_hb_call:")
        emit_aot_events_call("fip", 0, "%sp_in", "%fip_m", "fl_inj_p1_hb_ok")
        out.extend([
            "fl_inj_p1_hb_ok:",
            "  %fip_mp_rl = getelementptr inbounds i8, ptr %fp_in, i64 -8",
            "  %fip_m_rl = load i64, ptr %fip_mp_rl, align 8",
            "  store i64 %fip_m_rl, ptr %method.slot, align 8",
            "  %fip_rp_rl = getelementptr inbounds i8, ptr %fp_in, i64 -32",
            "  %fip_r_rl = load i64, ptr %fip_rp_rl, align 8",
            "  store i64 %fip_r_rl, ptr %rcvr.slot, align 8",
            "  %fip_t0p_rl = getelementptr inbounds i8, ptr %fp_in, i64 24",
            "  %fip_t0_rl = load i64, ptr %fip_t0p_rl, align 8",
            "  store i64 %fip_t0_rl, ptr %tmp.0, align 8",
            "  %fip_t1p_rl = getelementptr inbounds i8, ptr %fp_in, i64 16",
            "  %fip_t1_rl = load i64, ptr %fip_t1p_rl, align 8",
            "  store i64 %fip_t1_rl, ptr %tmp.1, align 8",
            "  br label %fl_inj_p1_body",
            "fl_inj_p1_body:",
            "  %fip_rcvr_b = phi i64 [ %fip_rcvr, %fl_inj_p1_hb0 ], [ %fip_rcvr, %fl_inj_p1_hb ], [ %fip_r_rl, %fl_inj_p1_hb_ok ]",
            "  %fip_m_b = phi i64 [ %fip_m, %fl_inj_p1_hb0 ], [ %fip_m, %fl_inj_p1_hb ], [ %fip_m_rl, %fl_inj_p1_hb_ok ]",
            "  %fip_eo0 = shl nuw nsw i64 %fip_i, 3",
            "  %fip_eo = add nuw nsw i64 %fip_eo0, 8",
        ])
        fip_aa_b = ah.oop_to_addr(out, tg, "%fip_rcvr_b")
        fip_ep = ah.add_i64(out, tg, fip_aa_b, "%fip_eo")
        fip_el = ah.ld(out, tg, "i64", fip_ep, 0, 8)
        out.extend([
            f"  %fip_et = and i64 {fip_el}, 1",
            "  %fip_es = icmp ne i64 %fip_et, 0",
            "  br i1 %fip_es, label %fl_inj_p1_add, label %pc_0_entry, !prof !0",
            "fl_inj_p1_add:",
            f"  %fip_e0 = add i64 {fip_el}, -1",
            "  br i1 %fip_is_add, label %fl_inj_p1_do_add, label %fl_inj_p1_chk_sub, !prof !0",
            "fl_inj_p1_do_add:",
            "  %fip_ova = call { i64, i1 } @llvm.sadd.with.overflow.i64(i64 %fip_acc, i64 %fip_e0)",
            "  %fip_sa = extractvalue { i64, i1 } %fip_ova, 0",
            "  %fip_fa = extractvalue { i64, i1 } %fip_ova, 1",
            "  br label %fl_inj_p1_ovf",
            "fl_inj_p1_chk_sub:",
            "  br i1 %fip_is_sub, label %fl_inj_p1_do_sub, label %fl_inj_p1_do_mul, !prof !0",
            "fl_inj_p1_do_sub:",
            "  %fip_ovs = call { i64, i1 } @llvm.ssub.with.overflow.i64(i64 %fip_acc, i64 %fip_e0)",
            "  %fip_ss = extractvalue { i64, i1 } %fip_ovs, 0",
            "  %fip_fs = extractvalue { i64, i1 } %fip_ovs, 1",
            "  br label %fl_inj_p1_ovf",
            "fl_inj_p1_do_mul:",
            "  %fip_araw = ashr i64 %fip_acc, 3",
            "  %fip_ovm = call { i64, i1 } @llvm.smul.with.overflow.i64(i64 %fip_araw, i64 %fip_e0)",
            "  %fip_pm = extractvalue { i64, i1 } %fip_ovm, 0",
            "  %fip_sm = or i64 %fip_pm, 1",
            "  %fip_fm = extractvalue { i64, i1 } %fip_ovm, 1",
            "  br label %fl_inj_p1_ovf",
            "fl_inj_p1_ovf:",
            "  %fip_sum = phi i64 [ %fip_sa, %fl_inj_p1_do_add ], [ %fip_ss, %fl_inj_p1_do_sub ], [ %fip_sm, %fl_inj_p1_do_mul ]",
            "  %fip_fl = phi i1 [ %fip_fa, %fl_inj_p1_do_add ], [ %fip_fs, %fl_inj_p1_do_sub ], [ %fip_fm, %fl_inj_p1_do_mul ]",
            "  br i1 %fip_fl, label %pc_0_entry, label %fl_inj_p1_step, !prof !1",
            "fl_inj_p1_step:",
            "  %fip_i1 = add nuw nsw i64 %fip_i, 1",
            "  br label %fl_inj_p1_hdr",
            "fl_inj_p1_done:",
            "  ret i64 %fip_acc",

            # Liveness guard ONLY for the rollback general pure leaf loop (restarts from i=0 on heartbeat)
            "fl_inj_chk_gen:",
            f"  %fi_nsok = icmp ule i64 {ns_v}, 65536",
            "  br i1 %fi_nsok, label %fl_inj_hdr, label %pc_0_entry, !prof !0",

            # General pure leaf loop for Collection>>#inject:into:
            "fl_inj_hdr:",
            "  %fi_i = phi i64 [ 0, %fl_inj_chk_gen ], [ %fi_i1, %fl_inj_step ]",
            "  %fi_acc = phi i64 [ %fi_acc0, %fl_inj_chk_gen ], [ %fi_r, %fl_inj_step ]",
            f"  %fi_more = icmp ult i64 %fi_i, {ns_v}",
            "  br i1 %fi_more, label %fl_inj_hb0, label %fl_inj_done, !prof !0",
            "fl_inj_hb0:",
            "  %fi_m256 = and i64 %fi_i, 255",
            "  %fi_nz = icmp ne i64 %fi_i, 0",
            "  %fi_z256 = icmp eq i64 %fi_m256, 0",
            "  %fi_do_hb = and i1 %fi_nz, %fi_z256",
            "  br i1 %fi_do_hb, label %fl_inj_hb, label %fl_inj_body, !prof !1",
            "fl_inj_hb:",
        ])
        emit_hb_check("fi", "pc_0_entry", "fl_inj_body")
        out.extend([
            "fl_inj_body:",
            "  %fi_eo0 = shl nuw nsw i64 %fi_i, 3",
            "  %fi_eo = add nuw nsw i64 %fi_eo0, 8",
        ])
        fi_ep = ah.add_i64(out, tg, aa, "%fi_eo")
        fi_el = ah.ld(out, tg, "i64", fi_ep, 0, 8)
        out.extend([
            # Pure (no remote stores) leaf block: zero heap writes happened, so on ANY decline
            # (overflow, Float, etc.) or heartbeat we cleanly roll back to pc_0_entry!
            f"  %fi_r = call i64 @llvmir_aot_eval_leaf(ptr %vm, i64 {cb}, i64 {br}, i64 %fi_acc, i64 {fi_el}, i64 {c0}, i64 {c1}, i32 %fi_bcs)",
            f"  %fi_dec = icmp eq i64 %fi_r, {AOT_DECLINE_SENTINEL}",
            "  br i1 %fi_dec, label %pc_0_entry, label %fl_inj_step, !prof !1",
            "fl_inj_step:",
            "  %fi_i1 = add nuw nsw i64 %fi_i, 1",
            "  br label %fl_inj_hdr",
            "fl_inj_done:",
            "  ret i64 %fi_acc",
        ])
        return "fl_inj_chk"

    # 4. Dictionary>>#associationsDo: (transactional pure leaf)
    if name == "Dictionary>>#associationsDo:" and num_args == 1 and num_temps == 1 and len(bc) >= 5 and bc[:5] == [0, 80, 102, 192, 88]:
        out.append("  br label %fl_ado_chk")
        out.extend([
            "fl_ado_chk:",
            f"  %fa_ffp = getelementptr inbounds i8, ptr %vm, i64 {OFF_AOT_FAST_FLAGS}",
            "  %fa_ff = load i32, ptr %fa_ffp, align 4",
            "  %fa_fm = and i32 %fa_ff, 74",
            "  %fa_fok = icmp eq i32 %fa_fm, 74",
            f"  %fa_rt = and i64 {rcvr0}, 7",
            "  %fa_rp = icmp eq i64 %fa_rt, 0",
            "  %fa_ok0 = and i1 %fa_fok, %fa_rp",
            "  br i1 %fa_ok0, label %fl_ado_lit, label %pc_0_entry, !prof !0",
            "fl_ado_lit:",
        ])
        fa_ma = ah.oop_to_addr(out, tg, "%method_in")
        fa_icb = ah.ld(out, tg, "i64", fa_ma, 16, 8)
        emit_inner_cb_match(fa_icb, bytes([64, 83, 79, 118, 187, 216, 65, 64, 122, 94]), "fa_icb", "pc_0_entry", "fl_ado_dict")
        out.append("fl_ado_dict:")
        da = ah.oop_to_addr(out, tg, rcvr0)
        dh = ah.ld(out, tg, "i32", da, 0, 4)
        dns = ah.ld(out, tg, "i8", da, 7, 1)
        dtally = ah.ld(out, tg, "i64", da, 8, 8)
        darr = ah.ld(out, tg, "i64", da, 16, 8)
        out.extend([
            f"  %fa_df0 = lshr i32 {dh}, 24",
            "  %fa_df = and i32 %fa_df0, 31",
            "  %fa_dfok = icmp ule i32 %fa_df, 5",
            f"  %fa_dnok = icmp uge i8 {dns}, 2",
            "  %fa_dok = and i1 %fa_dfok, %fa_dnok",
            "  br i1 %fa_dok, label %fl_ado_tchk, label %pc_0_entry, !prof !0",
            "fl_ado_tchk:",
            f"  %fa_empty = icmp eq i64 {dtally}, 1",
            "  br i1 %fa_empty, label %fl_ado_done, label %fl_ado_arr, !prof !1",
            "fl_ado_arr:",
        ])
        aa, ns_v = emit_pure_array_check(darr, "fa", "pc_0_entry", max_ns=65536)
        out.extend([
            "  %fa_blk = load i64, ptr %tmp.0, align 8",
            "  %fa_bcs = call i32 @llvmir_aot_scan_leaf(ptr %vm, i64 %fa_blk, i32 1, i32 1)",
            "  %fa_bok = icmp ne i32 %fa_bcs, 0",
            "  br i1 %fa_bok, label %fl_ado_prep, label %pc_0_entry, !prof !0",
            "fl_ado_prep:",
        ])
        cb, br, c0, c1 = emit_load_closure_parts("%fa_blk", "fa")
        out.extend([
            "  br label %fl_ado_hdr",
            "fl_ado_hdr:",
            "  %fa_i = phi i64 [ 0, %fa_nc1 ], [ %fa_i1, %fl_ado_step ]",
            f"  %fa_more = icmp ult i64 %fa_i, {ns_v}",
            "  br i1 %fa_more, label %fl_ado_hb0, label %fl_ado_done, !prof !0",
            "fl_ado_hb0:",
            "  %fa_m256 = and i64 %fa_i, 255",
            "  %fa_nz = icmp ne i64 %fa_i, 0",
            "  %fa_z256 = icmp eq i64 %fa_m256, 0",
            "  %fa_do_hb = and i1 %fa_nz, %fa_z256",
            "  br i1 %fa_do_hb, label %fl_ado_hb, label %fl_ado_ld, !prof !1",
            "fl_ado_hb:",
        ])
        emit_hb_check("fa", "pc_0_entry", "fl_ado_ld")
        out.extend([
            "fl_ado_ld:",
            "  %fa_eo0 = shl nuw nsw i64 %fa_i, 3",
            "  %fa_eo = add nuw nsw i64 %fa_eo0, 8",
        ])
        fa_ep = ah.add_i64(out, tg, aa, "%fa_eo")
        fa_el = ah.ld(out, tg, "i64", fa_ep, 0, 8)
        out.extend([
            f"  %fa_isnil = icmp eq i64 {fa_el}, %vm_nil",
            "  br i1 %fa_isnil, label %fl_ado_step, label %fl_ado_call",
            "fl_ado_call:",
            f"  %fa_r = call i64 @llvmir_aot_eval_leaf(ptr %vm, i64 {cb}, i64 {br}, i64 {fa_el}, i64 {c0}, i64 {c1}, i64 %vm_nil, i32 %fa_bcs)",
            f"  %fa_dec = icmp eq i64 %fa_r, {AOT_DECLINE_SENTINEL}",
            "  br i1 %fa_dec, label %pc_0_entry, label %fl_ado_step, !prof !1",
            "fl_ado_step:",
            "  %fa_i1 = add nuw nsw i64 %fa_i, 1",
            "  br label %fl_ado_hdr",
            "fl_ado_done:",
            f"  ret i64 {rcvr0}",
        ])
        return "fl_ado_chk"

    # 5. Dictionary>>#keysAndValuesDo:
    #    100% transactional: supports (a) Pattern 2 register accumulator [:k :v | s := s + v/k]
    #    with ZERO heap writes inside loop and single commit at done, AND (b) pure leaf blocks.
    #    On ANY custom Association, Float, SmallInt overflow, or heartbeat: rolls back cleanly
    #    to pc_0_entry with zero partial side effects!
    if name == "Dictionary>>#keysAndValuesDo:" and num_args == 1 and num_temps == 1 and bc == [76, 64, 249, 0, 1, 145, 92]:
        out.append("  br label %fl_kvd_chk")
        out.extend([
            "fl_kvd_chk:",
            f"  %fk_ffp = getelementptr inbounds i8, ptr %vm, i64 {OFF_AOT_FAST_FLAGS}",
            "  %fk_ff = load i32, ptr %fk_ffp, align 4",
            "  %fk_fm = and i32 %fk_ff, 120",
            "  %fk_fok = icmp eq i32 %fk_fm, 120",
            "  %fk_dci = lshr i32 %fk_ff, 10",
            "  %fk_dcok = icmp ne i32 %fk_dci, 0",
            f"  %fk_acip = getelementptr inbounds i8, ptr %vm, i64 {OFF_ASSOC_CI}",
            "  %fk_aci = load i32, ptr %fk_acip, align 4",
            "  %fk_acok = icmp ne i32 %fk_aci, -1",
            f"  %fk_rt = and i64 {rcvr0}, 7",
            "  %fk_rp = icmp eq i64 %fk_rt, 0",
            "  %fk_ok0 = and i1 %fk_fok, %fk_acok",
            "  %fk_ok1 = and i1 %fk_ok0, %fk_rp",
            "  %fk_ok2 = and i1 %fk_ok1, %fk_dcok",
            "  br i1 %fk_ok2, label %fl_kvd_dict, label %pc_0_entry, !prof !0",
            "fl_kvd_dict:",
        ])
        da = ah.oop_to_addr(out, tg, rcvr0)
        dh = ah.ld(out, tg, "i32", da, 0, 4)
        dns = ah.ld(out, tg, "i8", da, 7, 1)
        dtally = ah.ld(out, tg, "i64", da, 8, 8)
        darr = ah.ld(out, tg, "i64", da, 16, 8)
        out.extend([
            # MUST verify exact `Dictionary` class (rejects AnnouncementSet, MethodDictionary,
            # WeakValueDictionary, or any subclass overriding #associationsDo:!)
            f"  %fk_rci = and i32 {dh}, 4194303",
            "  %fk_rciok = icmp eq i32 %fk_rci, %fk_dci",
            f"  %fk_df0 = lshr i32 {dh}, 24",
            "  %fk_df = and i32 %fk_df0, 31",
            "  %fk_dfok = icmp ule i32 %fk_df, 5",
            f"  %fk_dnok = icmp uge i8 {dns}, 2",
            "  %fk_dok0 = and i1 %fk_dfok, %fk_dnok",
            "  %fk_dok = and i1 %fk_dok0, %fk_rciok",
            "  br i1 %fk_dok, label %fl_kvd_lit1, label %pc_0_entry, !prof !0",
            "fl_kvd_lit1:",
        ])
        # Verify BOTH outer lit 1 == #associationsDo: AND inner CompiledBlock (lit 0) ==
        # [:assoc | aBlock value: assoc key value: assoc value] so no other method with the
        # same 7-byte bytecode pattern (like AnnouncementSet>>#handlesAnnouncement:) can match!
        fk_ma = ah.oop_to_addr(out, tg, "%method_in")
        fk_lit1 = ah.ld(out, tg, "i64", fk_ma, 24, 8)
        emit_sym_match(fk_lit1, b"associationsDo:", "fk_ado_sym", "pc_0_entry", "fl_kvd_lit0")
        out.append("fl_kvd_lit0:")
        fk_icb = ah.ld(out, tg, "i64", fk_ma, 16, 8)
        fk_ica = emit_inner_cb_match(fk_icb, bytes([65, 64, 128, 64, 121, 161, 94]), "fk_icb", "pc_0_entry", "fl_kvd_icb_k")
        out.append("fl_kvd_icb_k:")
        fk_ik = ah.ld(out, tg, "i64", fk_ica, 16, 8)
        emit_sym_match(fk_ik, b"key", "fk_ik", "pc_0_entry", "fl_kvd_icb_vv")
        out.append("fl_kvd_icb_vv:")
        fk_ivv = ah.ld(out, tg, "i64", fk_ica, 24, 8)
        emit_sym_match(fk_ivv, b"value:value:", "fk_ivv", "pc_0_entry", "fl_kvd_tchk")
        out.extend([
            "fl_kvd_tchk:",
            f"  %fk_empty = icmp eq i64 {dtally}, 1",
            "  br i1 %fk_empty, label %fl_kvd_done, label %fl_kvd_arr, !prof !1",
            "fl_kvd_arr:",
        ])
        aa, ns_v = emit_pure_array_check(darr, "fk", "pc_0_entry", max_ns=65536)
        out.extend([
            "  %fk_blk = load i64, ptr %tmp.0, align 8",
            # First scan allowing remote stores so we can check for Pattern 2 accumulator
            "  %fk_bcs = call i32 @llvmir_aot_scan_leaf(ptr %vm, i64 %fk_blk, i32 2, i32 0)",
            "  %fk_bok = icmp ne i32 %fk_bcs, 0",
            "  br i1 %fk_bok, label %fl_kvd_prep, label %pc_0_entry, !prof !0",
            "fl_kvd_prep:",
        ])
        cb, br, c0, c1 = emit_load_closure_parts("%fk_blk", "fk")
        fk_cba = ah.oop_to_addr(out, tg, cb)
        fk_cbh = ah.ld(out, tg, "i32", fk_cba, 0, 4)
        fk_cbns = ah.ld(out, tg, "i8", fk_cba, 7, 1)
        out.extend([
            f"  %fkp_ns32 = zext i8 {fk_cbns} to i32",
            "  %fkp_bl0 = shl nuw nsw i32 %fkp_ns32, 3",
            "  %fkp_bl1 = add nuw nsw i32 %fkp_bl0, 8",
            f"  %fkp_cf0 = lshr i32 {fk_cbh}, 24",
            "  %fkp_cpad = and i32 %fkp_cf0, 7",
            "  %fkp_cblen = sub nsw i32 %fkp_bl1, %fkp_cpad",
            "  %fkp_end = add nuw nsw i32 %fk_bcs, 9",
            "  %fkp_lenok = icmp ule i32 %fkp_end, %fkp_cblen",
            "  br i1 %fkp_lenok, label %fl_kvd_p2_chk, label %fl_kvd_chk_pure, !prof !0",
            "fl_kvd_p2_chk:",
        ])
        fk_bc0 = ah.add_i32(out, tg, fk_cba, "%fk_bcs")
        fk_w0 = ah.ld(out, tg, "i32", fk_bc0, 0, 1)
        fk_b4 = ah.ld(out, tg, "i8", fk_bc0, 4, 1)
        fk_b5 = ah.ld(out, tg, "i8", fk_bc0, 5, 1)
        fk_b6 = ah.ld(out, tg, "i8", fk_bc0, 6, 1)
        fk_b7 = ah.ld(out, tg, "i8", fk_bc0, 7, 1)
        fk_b8 = ah.ld(out, tg, "i8", fk_bc0, 8, 1)
        out.extend([
            # Check Pattern 2: [251, ri, ti(=2), 64/65, 96, 252/253, ri, ti(=2), 94/93]
            f"  %fkp_b0 = and i32 {fk_w0}, 255",
            f"  %fkp_ri0 = lshr i32 {fk_w0}, 8",
            "  %fkp_ri = and i32 %fkp_ri0, 255",
            f"  %fkp_ti0 = lshr i32 {fk_w0}, 16",
            "  %fkp_ti = and i32 %fkp_ti0, 255",
            f"  %fkp_arg = lshr i32 {fk_w0}, 24",
            f"  %fkp_b4z = zext i8 {fk_b4} to i32",
            f"  %fkp_b5z = zext i8 {fk_b5} to i32",
            f"  %fkp_b6z = zext i8 {fk_b6} to i32",
            f"  %fkp_b7z = zext i8 {fk_b7} to i32",
            f"  %fkp_b8z = zext i8 {fk_b8} to i32",
            "  %fkp_c0 = icmp eq i32 %fkp_b0, 251",
            "  %fkp_c1 = icmp eq i32 %fkp_b4z, 96",
            "  %fkp_c2a = icmp eq i32 %fkp_b5z, 252",
            "  %fkp_c2b = icmp eq i32 %fkp_b5z, 253",
            "  %fkp_c2 = or i1 %fkp_c2a, %fkp_c2b",
            "  %fkp_c3 = icmp eq i32 %fkp_b6z, %fkp_ri",
            "  %fkp_c4 = icmp eq i32 %fkp_b7z, %fkp_ti",
            "  %fkp_c5a = icmp eq i32 %fkp_b8z, 94",
            "  %fkp_c5b = icmp eq i32 %fkp_b8z, 93",
            "  %fkp_c5 = or i1 %fkp_c5a, %fkp_c5b",
            "  %fkp_c6a = icmp eq i32 %fkp_arg, 64",
            "  %fkp_c6b = icmp eq i32 %fkp_arg, 65",
            "  %fkp_c6 = or i1 %fkp_c6a, %fkp_c6b",
            "  %fkp_c7 = icmp eq i32 %fkp_ti, 2",
            f"  %fkp_tvt = and i64 {c0}, 7",
            "  %fkp_tvp = icmp eq i64 %fkp_tvt, 0",
            "  %fkp_m0 = and i1 %fkp_c0, %fkp_c1",
            "  %fkp_m1 = and i1 %fkp_c2, %fkp_c3",
            "  %fkp_m2 = and i1 %fkp_c4, %fkp_c5",
            "  %fkp_m3 = and i1 %fkp_c6, %fkp_c7",
            "  %fkp_m01 = and i1 %fkp_m0, %fkp_m1",
            "  %fkp_m23 = and i1 %fkp_m2, %fkp_m3",
            "  %fkp_m0123 = and i1 %fkp_m01, %fkp_m23",
            "  %fkp_ok = and i1 %fkp_m0123, %fkp_tvp",
            "  br i1 %fkp_ok, label %fl_kvd_p2_init, label %fl_kvd_chk_pure, !prof !0",
            # Pattern 2 register-accumulator transactional loop!
            "fl_kvd_p2_init:",
            "  %fkp_ri64 = zext i32 %fkp_ri to i64",
            "  %fkp_so0 = shl nuw nsw i64 %fkp_ri64, 3",
            "  %fkp_so = add nuw nsw i64 %fkp_so0, 8",
        ])
        fkp_tva = ah.oop_to_addr(out, tg, c0)
        fkp_sp = ah.add_i64(out, tg, fkp_tva, "%fkp_so")
        fkp_s0 = ah.ld(out, tg, "i64", fkp_sp, 0, 8)
        out.extend([
            f"  %fkp_s0t = and i64 {fkp_s0}, 1",
            "  %fkp_s0ok = icmp ne i64 %fkp_s0t, 0",
            "  br i1 %fkp_s0ok, label %fl_kvd_p2_hdr, label %pc_0_entry, !prof !0",
            "fl_kvd_p2_hdr:",
            "  %fkp_i = phi i64 [ 0, %fl_kvd_p2_init ], [ %fkp_i1, %fl_kvd_p2_step ]",
            f"  %fkp_acc = phi i64 [ {fkp_s0}, %fl_kvd_p2_init ], [ %fkp_acc_n, %fl_kvd_p2_step ]",
            f"  %fkp_rcvr = phi i64 [ {rcvr0}, %fl_kvd_p2_init ], [ %fkp_rcvr_b, %fl_kvd_p2_step ]",
            f"  %fkp_darr = phi i64 [ {darr}, %fl_kvd_p2_init ], [ %fkp_darr_b, %fl_kvd_p2_step ]",
            f"  %fkp_tv = phi i64 [ {c0}, %fl_kvd_p2_init ], [ %fkp_tv_b, %fl_kvd_p2_step ]",
            "  %fkp_m = phi i64 [ %method_in, %fl_kvd_p2_init ], [ %fkp_m_b, %fl_kvd_p2_step ]",
            f"  %fkp_more = icmp ult i64 %fkp_i, {ns_v}",
            "  br i1 %fkp_more, label %fl_kvd_p2_hb0, label %fl_kvd_p2_commit, !prof !0",
            "fl_kvd_p2_hb0:",
            "  %fkp_m256 = and i64 %fkp_i, 255",
            "  %fkp_nz = icmp ne i64 %fkp_i, 0",
            "  %fkp_z256 = icmp eq i64 %fkp_m256, 0",
            "  %fkp_do_hb = and i1 %fkp_nz, %fkp_z256",
            "  br i1 %fkp_do_hb, label %fl_kvd_p2_hb, label %fl_kvd_p2_ld, !prof !1",
            "fl_kvd_p2_hb:",
        ])
        emit_hb_check("fkp", "fl_kvd_p2_hb_call", "fl_kvd_p2_ld")
        out.append("fl_kvd_p2_hb_call:")
        emit_aot_events_call("fkp", 0, "%sp_in", "%fkp_m", "fl_kvd_p2_hb_ok")
        out.extend([
            "fl_kvd_p2_hb_ok:",
            "  %fkp_mp_rl = getelementptr inbounds i8, ptr %fp_in, i64 -8",
            "  %fkp_m_rl = load i64, ptr %fkp_mp_rl, align 8",
            "  store i64 %fkp_m_rl, ptr %method.slot, align 8",
            "  %fkp_rp_rl = getelementptr inbounds i8, ptr %fp_in, i64 -32",
            "  %fkp_r_rl = load i64, ptr %fkp_rp_rl, align 8",
            "  store i64 %fkp_r_rl, ptr %rcvr.slot, align 8",
            "  %fkp_bp_rl = getelementptr inbounds i8, ptr %fp_in, i64 16",
            "  %fkp_blk_rl = load i64, ptr %fkp_bp_rl, align 8",
            "  store i64 %fkp_blk_rl, ptr %tmp.0, align 8",
        ])
        fkp_da_rl = ah.oop_to_addr(out, tg, "%fkp_r_rl")
        fkp_darr_rl = ah.ld(out, tg, "i64", fkp_da_rl, 16, 8)
        fkp_ba_rl = ah.oop_to_addr(out, tg, "%fkp_blk_rl")
        fkp_tv_rl = ah.ld(out, tg, "i64", fkp_ba_rl, 40, 8)
        out.extend([
            "  br label %fl_kvd_p2_ld",
            "fl_kvd_p2_ld:",
            "  %fkp_rcvr_b = phi i64 [ %fkp_rcvr, %fl_kvd_p2_hb0 ], [ %fkp_rcvr, %fl_kvd_p2_hb ], [ %fkp_r_rl, %fl_kvd_p2_hb_ok ]",
            f"  %fkp_darr_b = phi i64 [ %fkp_darr, %fl_kvd_p2_hb0 ], [ %fkp_darr, %fl_kvd_p2_hb ], [ {fkp_darr_rl}, %fl_kvd_p2_hb_ok ]",
            f"  %fkp_tv_b = phi i64 [ %fkp_tv, %fl_kvd_p2_hb0 ], [ %fkp_tv, %fl_kvd_p2_hb ], [ {fkp_tv_rl}, %fl_kvd_p2_hb_ok ]",
            "  %fkp_m_b = phi i64 [ %fkp_m, %fl_kvd_p2_hb0 ], [ %fkp_m, %fl_kvd_p2_hb ], [ %fkp_m_rl, %fl_kvd_p2_hb_ok ]",
            "  %fkp_eo0 = shl nuw nsw i64 %fkp_i, 3",
            "  %fkp_eo = add nuw nsw i64 %fkp_eo0, 8",
        ])
        fkp_aa_b = ah.oop_to_addr(out, tg, "%fkp_darr_b")
        fkp_ep = ah.add_i64(out, tg, fkp_aa_b, "%fkp_eo")
        fkp_el = ah.ld(out, tg, "i64", fkp_ep, 0, 8)
        out.extend([
            f"  %fkp_isnil = icmp eq i64 {fkp_el}, %vm_nil",
            "  br i1 %fkp_isnil, label %fl_kvd_p2_step, label %fl_kvd_p2_as",
            "fl_kvd_p2_as:",
            f"  %fkp_ast = and i64 {fkp_el}, 7",
            "  %fkp_asp = icmp eq i64 %fkp_ast, 0",
            "  br i1 %fkp_asp, label %fl_kvd_p2_ash, label %pc_0_entry, !prof !0",
            "fl_kvd_p2_ash:",
        ])
        fkp_asa = ah.oop_to_addr(out, tg, fkp_el)
        fkp_ash = ah.ld(out, tg, "i32", fkp_asa, 0, 4)
        out.extend([
            f"  %fkp_asci = and i32 {fkp_ash}, 4194303",
            "  %fkp_asok = icmp eq i32 %fkp_asci, %fk_aci",
            "  br i1 %fkp_asok, label %fl_kvd_p2_add, label %pc_0_entry, !prof !0",
            "fl_kvd_p2_add:",
            "  %fkp_voff = select i1 %fkp_c6a, i64 8, i64 16",
        ])
        fkp_vp = ah.add_i64(out, tg, fkp_asa, "%fkp_voff")
        fkp_val = ah.ld(out, tg, "i64", fkp_vp, 0, 8)
        out.extend([
            f"  %fkp_vt = and i64 {fkp_val}, 1",
            "  %fkp_vok = icmp ne i64 %fkp_vt, 0",
            "  br i1 %fkp_vok, label %fl_kvd_p2_sum, label %pc_0_entry, !prof !0",
            "fl_kvd_p2_sum:",
            f"  %fkp_v0 = add i64 {fkp_val}, -1",
            "  %fkp_ov = call { i64, i1 } @llvm.sadd.with.overflow.i64(i64 %fkp_acc, i64 %fkp_v0)",
            "  %fkp_sum = extractvalue { i64, i1 } %fkp_ov, 0",
            "  %fkp_fl = extractvalue { i64, i1 } %fkp_ov, 1",
            "  br i1 %fkp_fl, label %pc_0_entry, label %fl_kvd_p2_step, !prof !1",
            "fl_kvd_p2_step:",
            "  %fkp_acc_n = phi i64 [ %fkp_acc, %fl_kvd_p2_ld ], [ %fkp_sum, %fl_kvd_p2_sum ]",
            "  %fkp_i1 = add nuw nsw i64 %fkp_i, 1",
            "  br label %fl_kvd_p2_hdr",
            "fl_kvd_p2_commit:",
        ])
        fkp_tva_c = ah.oop_to_addr(out, tg, "%fkp_tv")
        fkp_sp_c = ah.add_i64(out, tg, fkp_tva_c, "%fkp_so")
        ah.st(out, tg, "i64", "%fkp_acc", fkp_sp_c, 0, 8)
        out.extend([
            "  ret i64 %fkp_rcvr",
            # Otherwise allow pure (no-remote-store) leaf blocks transactionally
            "fl_kvd_chk_pure:",
            "  %fk_pbcs = call i32 @llvmir_aot_scan_leaf(ptr %vm, i64 %fk_blk, i32 2, i32 1)",
            "  %fk_pok = icmp ne i32 %fk_pbcs, 0",
            "  br i1 %fk_pok, label %fl_kvd_hdr, label %pc_0_entry, !prof !0",
            "fl_kvd_hdr:",
            "  %fk_i = phi i64 [ 0, %fl_kvd_chk_pure ], [ %fk_i1, %fl_kvd_step ]",
            f"  %fk_more = icmp ult i64 %fk_i, {ns_v}",
            "  br i1 %fk_more, label %fl_kvd_hb0, label %fl_kvd_done, !prof !0",
            "fl_kvd_hb0:",
            "  %fk_m256 = and i64 %fk_i, 255",
            "  %fk_nz = icmp ne i64 %fk_i, 0",
            "  %fk_z256 = icmp eq i64 %fk_m256, 0",
            "  %fk_do_hb = and i1 %fk_nz, %fk_z256",
            "  br i1 %fk_do_hb, label %fl_kvd_hb, label %fl_kvd_ld, !prof !1",
            "fl_kvd_hb:",
        ])
        emit_hb_check("fk", "pc_0_entry", "fl_kvd_ld")
        out.extend([
            "fl_kvd_ld:",
            "  %fk_eo0 = shl nuw nsw i64 %fk_i, 3",
            "  %fk_eo = add nuw nsw i64 %fk_eo0, 8",
        ])
        fk_ep = ah.add_i64(out, tg, aa, "%fk_eo")
        fk_el = ah.ld(out, tg, "i64", fk_ep, 0, 8)
        out.extend([
            f"  %fk_isnil = icmp eq i64 {fk_el}, %vm_nil",
            "  br i1 %fk_isnil, label %fl_kvd_step, label %fl_kvd_chk_as",
            "fl_kvd_chk_as:",
            f"  %fk_ast = and i64 {fk_el}, 7",
            "  %fk_asp = icmp eq i64 %fk_ast, 0",
            "  br i1 %fk_asp, label %fl_kvd_ashdr, label %pc_0_entry, !prof !0",
            "fl_kvd_ashdr:",
        ])
        as_a = ah.oop_to_addr(out, tg, fk_el)
        as_h = ah.ld(out, tg, "i32", as_a, 0, 4)
        out.extend([
            f"  %fk_asci = and i32 {as_h}, 4194303",
            "  %fk_asok = icmp eq i32 %fk_asci, %fk_aci",
            "  br i1 %fk_asok, label %fl_kvd_call, label %pc_0_entry, !prof !0",
            "fl_kvd_call:",
        ])
        as_k = ah.ld(out, tg, "i64", as_a, 8, 8)
        as_v = ah.ld(out, tg, "i64", as_a, 16, 8)
        out.extend([
            f"  %fk_r = call i64 @llvmir_aot_eval_leaf(ptr %vm, i64 {cb}, i64 {br}, i64 {as_k}, i64 {as_v}, i64 {c0}, i64 {c1}, i32 %fk_pbcs)",
            f"  %fk_dec = icmp eq i64 %fk_r, {AOT_DECLINE_SENTINEL}",
            "  br i1 %fk_dec, label %pc_0_entry, label %fl_kvd_step, !prof !1",
            "fl_kvd_step:",
            "  %fk_i1 = add nuw nsw i64 %fk_i, 1",
            "  br label %fl_kvd_hdr",
            "fl_kvd_done:",
            f"  ret i64 {rcvr0}",
        ])
        return "fl_kvd_chk"

    # 6. Point>>#+ and Point>>#- (zero-send SmallInt fast path + Eden 24-byte bump allocation!)
    if (
        name in ("Point>>#+", "Point>>#-")
        and num_args == 1
        and num_temps == 1
        and len(bc) == 21
        and bc[:7] == [64, 128, 239, 10, 0, 64, 126]
        and bc[8:11] == [1, 64, 127]
        and bc[12:] == [107, 92, 79, 216, 64, 76, 33, 162, 92]
        and bc[7] == bc[11]
        and bc[7] in (96, 97)
    ):
        ov_intr = "@llvm.sadd.with.overflow.i64" if bc[7] == 96 else "@llvm.ssub.with.overflow.i64"
        out.append("  br label %fl_pt_chk")
        out.extend([
            "fl_pt_chk:",
            f"  %fp_ffp = getelementptr inbounds i8, ptr %vm, i64 {OFF_AOT_FAST_FLAGS}",
            "  %fp_ff = load i32, ptr %fp_ffp, align 4",
            "  %fp_fm = and i32 %fp_ff, 256",
            "  %fp_fok = icmp ne i32 %fp_fm, 0",
            f"  %fp_php = getelementptr inbounds i8, ptr %vm, i64 {OFF_POINT_HDR}",
            "  %fp_ph = load i64, ptr %fp_php, align 8",
            "  %fp_phok = icmp ne i64 %fp_ph, 0",
            "  %fp_ok0 = and i1 %fp_fok, %fp_phok",
            "  br i1 %fp_ok0, label %fl_pt_lit, label %pc_0_entry, !prof !0",
            "fl_pt_lit:",
        ])
        fp_ma = ah.oop_to_addr(out, tg, "%method_in")
        fp_l0 = ah.ld(out, tg, "i64", fp_ma, 16, 8)
        emit_sym_match(fp_l0, b"isPoint", "fp_isp", "pc_0_entry", "fl_pt_args")
        out.extend([
            "fl_pt_args:",
            "  %fp_arg = load i64, ptr %tmp.0, align 8",
            f"  %fp_rt = and i64 {rcvr0}, 7",
            "  %fp_at = and i64 %fp_arg, 7",
            "  %fp_bt = or i64 %fp_rt, %fp_at",
            "  %fp_bp = icmp eq i64 %fp_bt, 0",
            "  br i1 %fp_bp, label %fl_pt_cls, label %pc_0_entry, !prof !0",
            "fl_pt_cls:",
        ])
        fp_ra = ah.oop_to_addr(out, tg, rcvr0)
        fp_aa = ah.oop_to_addr(out, tg, "%fp_arg")
        fp_rh = ah.ld(out, tg, "i32", fp_ra, 0, 4)
        fp_ah = ah.ld(out, tg, "i32", fp_aa, 0, 4)
        out.extend([
            "  %fp_ph32 = trunc i64 %fp_ph to i32",
            "  %fp_ptci = and i32 %fp_ph32, 4194303",
            f"  %fp_rci = and i32 {fp_rh}, 4194303",
            f"  %fp_aci = and i32 {fp_ah}, 4194303",
            "  %fp_rok = icmp eq i32 %fp_rci, %fp_ptci",
            "  %fp_aok = icmp eq i32 %fp_aci, %fp_ptci",
            "  %fp_cok = and i1 %fp_rok, %fp_aok",
            "  br i1 %fp_cok, label %fl_pt_math, label %pc_0_entry, !prof !0",
            "fl_pt_math:",
        ])
        fp_rx = ah.ld(out, tg, "i64", fp_ra, 8, 8)
        fp_ry = ah.ld(out, tg, "i64", fp_ra, 16, 8)
        fp_ax = ah.ld(out, tg, "i64", fp_aa, 8, 8)
        fp_ay = ah.ld(out, tg, "i64", fp_aa, 16, 8)
        out.extend([
            f"  %fp_t0 = and i64 {fp_rx}, {fp_ry}",
            f"  %fp_t1 = and i64 {fp_ax}, {fp_ay}",
            "  %fp_t2 = and i64 %fp_t0, %fp_t1",
            "  %fp_t3 = and i64 %fp_t2, 1",
            "  %fp_smi = icmp ne i64 %fp_t3, 0",
            "  br i1 %fp_smi, label %fl_pt_op, label %pc_0_entry, !prof !0",
            "fl_pt_op:",
            f"  %fp_ax0 = add i64 {fp_ax}, -1",
            f"  %fp_ay0 = add i64 {fp_ay}, -1",
            f"  %fp_xov = call {{ i64, i1 }} {ov_intr}(i64 {fp_rx}, i64 %fp_ax0)",
            "  %fp_nx = extractvalue { i64, i1 } %fp_xov, 0",
            "  %fp_xf = extractvalue { i64, i1 } %fp_xov, 1",
            f"  %fp_yov = call {{ i64, i1 }} {ov_intr}(i64 {fp_ry}, i64 %fp_ay0)",
            "  %fp_ny = extractvalue { i64, i1 } %fp_yov, 0",
            "  %fp_yf = extractvalue { i64, i1 } %fp_yov, 1",
            "  %fp_ovf = or i1 %fp_xf, %fp_yf",
            "  br i1 %fp_ovf, label %pc_0_entry, label %fl_pt_alloc, !prof !1",
            "fl_pt_alloc:",
            f"  %fp_fsp_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_FREE_START_P}",
            "  %fp_fsp = load ptr, ptr %fp_fsp_p, align 8",
            "  %fp_fs = load i64, ptr %fp_fsp, align 8",
            "  %fp_nfs = add nuw i64 %fp_fs, 24",
            f"  %fp_stp_p = getelementptr inbounds i8, ptr %vm, i64 {OFF_SCAV_THR_P}",
            "  %fp_stp = load ptr, ptr %fp_stp_p, align 8",
            "  %fp_st = load i64, ptr %fp_stp, align 8",
            "  %fp_edok = icmp ule i64 %fp_nfs, %fp_st",
            "  br i1 %fp_edok, label %fl_pt_store, label %pc_0_entry, !prof !0",
            "fl_pt_store:",
            "  store i64 %fp_nfs, ptr %fp_fsp, align 8",
        ])
        fp_na = ah.oop_to_addr(out, tg, "%fp_fs")
        ah.st(out, tg, "i64", "%fp_ph", fp_na, 0, 8)
        ah.st(out, tg, "i64", "%fp_nx", fp_na, 8, 8)
        ah.st(out, tg, "i64", "%fp_ny", fp_na, 16, 8)
        out.append("  ret i64 %fp_fs")
        return "fl_pt_chk"

    return None


def emit_aot_collect_loop_fast_path(
    ah: AddrHelper,
    is_wasm: bool,
    tg: TempGen,
    bc_start: int,
    out: List[str],
) -> None:
    """Intercept SequenceableCollection>>#collect: at pc 12 (after newCollection allocated in %tmp.1!).
    Runs hoisted leaf-block loop directly into newCollection, yielding cleanly to pc_12_body on
    heartbeat, write-barrier, married frame, or leaf decline."""
    # Rewrite the previous instruction's branch (`pc_10` -> `pc_12_entry`) to enter `fl_col_chk`!
    for idx in range(len(out) - 1, max(-1, len(out) - 8), -1):
        if "br label %pc_12_entry" in out[idx]:
            out[idx] = out[idx].replace("br label %pc_12_entry", "br label %fl_col_chk")
            break
    out.extend([
        "fl_col_chk:",
        f"  %fc_ffp = getelementptr inbounds i8, ptr %vm, i64 {OFF_AOT_FAST_FLAGS}",
        "  %fc_ff = load i32, ptr %fc_ffp, align 4",
        "  %fc_fm = and i32 %fc_ff, 66",
        "  %fc_fok = icmp eq i32 %fc_fm, 66",
        "  br i1 %fc_fok, label %fl_col_rcvr, label %pc_12_entry, !prof !0",
        "fl_col_rcvr:",
        "  %fc_r = load i64, ptr %rcvr.slot, align 8",
        "  %fc_nc = load i64, ptr %tmp.1, align 8",
        "  %fc_blk = load i64, ptr %tmp.0, align 8",
        "  %fc_rt = and i64 %fc_r, 7",
        "  %fc_nt = and i64 %fc_nc, 7",
        "  %fc_pt = or i64 %fc_rt, %fc_nt",
        "  %fc_pok = icmp eq i64 %fc_pt, 0",
        "  br i1 %fc_pok, label %fl_col_hdrs, label %pc_12_entry, !prof !0",
        "fl_col_hdrs:",
    ])
    ra = ah.oop_to_addr(out, tg, "%fc_r")
    rh = ah.ld(out, tg, "i32", ra, 0, 4)
    rns8 = ah.ld(out, tg, "i8", ra, 7, 1)
    nca = ah.oop_to_addr(out, tg, "%fc_nc")
    nch = ah.ld(out, tg, "i32", nca, 0, 4)
    ncns8 = ah.ld(out, tg, "i8", nca, 7, 1)
    out.extend([
        f"  %fc_rm = and i32 {rh}, 524287999",
        "  %fc_rok = icmp eq i32 %fc_rm, 33554483",
        f"  %fc_nm = and i32 {nch}, 532676607",
        "  %fc_nok = icmp eq i32 %fc_nm, 33554483",
        "  %fc_hok = and i1 %fc_rok, %fc_nok",
        "  br i1 %fc_hok, label %fl_col_ns, label %pc_12_entry, !prof !0",
        "fl_col_ns:",
        f"  %fc_rov = icmp eq i8 {rns8}, -1",
        "  br i1 %fc_rov, label %fl_col_rovb, label %fl_col_rsmb, !prof !1",
        "fl_col_rovb:",
    ])
    rov = ah.ld(out, tg, "i64", ra, -8, 8)
    out.extend([
        f"  %fc_rbig = and i64 {rov}, 72057594037927935",
        "  br label %fl_col_ncns",
        "fl_col_rsmb:",
        f"  %fc_rsm = zext i8 {rns8} to i64",
        "  br label %fl_col_ncns",
        "fl_col_ncns:",
        "  %fc_rns = phi i64 [ %fc_rbig, %fl_col_rovb ], [ %fc_rsm, %fl_col_rsmb ]",
        f"  %fc_nov = icmp eq i8 {ncns8}, -1",
        "  br i1 %fc_nov, label %fl_col_novb, label %fl_col_nsmb, !prof !1",
        "fl_col_novb:",
    ])
    nov = ah.ld(out, tg, "i64", nca, -8, 8)
    out.extend([
        f"  %fc_nbig = and i64 {nov}, 72057594037927935",
        "  br label %fl_col_cmpns",
        "fl_col_nsmb:",
        f"  %fc_nsm = zext i8 {ncns8} to i64",
        "  br label %fl_col_cmpns",
        "fl_col_cmpns:",
        "  %fc_nns = phi i64 [ %fc_nbig, %fl_col_novb ], [ %fc_nsm, %fl_col_nsmb ]",
        "  %fc_seq = icmp eq i64 %fc_rns, %fc_nns",
        "  br i1 %fc_seq, label %fl_col_scan, label %pc_12_entry, !prof !0",
        "fl_col_scan:",
        # Require pure_only = 1 (zero remote-temp stores) so OldSpace write-barrier bailout
        # (%fc_wb -> fl_col_yield -> pc_12_entry) can NEVER double-execute a block side effect!
        "  %fc_bcs = call i32 @llvmir_aot_scan_leaf(ptr %vm, i64 %fc_blk, i32 1, i32 1)",
        "  %fc_bok = icmp ne i32 %fc_bcs, 0",
        "  br i1 %fc_bok, label %fl_col_prep, label %pc_12_entry, !prof !0",
        "fl_col_prep:",
        f"  %fc_smp = getelementptr inbounds i8, ptr %vm, i64 {OFF_SPACE_MASK}",
        "  %fc_sm = load i64, ptr %fc_smp, align 8",
        f"  %fc_omp = getelementptr inbounds i8, ptr %vm, i64 {OFF_OLD_MASK}",
        "  %fc_om = load i64, ptr %fc_omp, align 8",
        f"  %fc_psp = getelementptr inbounds i8, ptr %vm, i64 {OFF_PERM_START}",
        "  %fc_ps = load i64, ptr %fc_psp, align 8",
        "  %fc_ncm = and i64 %fc_nc, %fc_sm",
        "  %fc_ncold0 = icmp eq i64 %fc_ncm, %fc_om",
        "  %fc_ncold1 = icmp uge i64 %fc_nc, %fc_ps",
        "  %fc_ncold = or i1 %fc_ncold0, %fc_ncold1",
    ])
    ba = ah.oop_to_addr(out, tg, "%fc_blk")
    cb = ah.ld(out, tg, "i64", ba, 16, 8)
    br = ah.ld(out, tg, "i64", ba, 32, 8)
    bns8 = ah.ld(out, tg, "i8", ba, 7, 1)
    out.extend([
        f"  %fc_h1 = icmp uge i8 {bns8}, 5",
        "  br i1 %fc_h1, label %fc_lc0, label %fc_nc0",
        "fc_lc0:",
    ])
    c0_v = ah.ld(out, tg, "i64", ba, 40, 8)
    out.extend([
        f"  %fc_h2 = icmp uge i8 {bns8}, 6",
        "  br i1 %fc_h2, label %fc_lc1, label %fc_nc1",
        "fc_lc1:",
    ])
    c1_v = ah.ld(out, tg, "i64", ba, 48, 8)
    out.extend([
        "  br label %fc_nc1",
        "fc_nc0:",
        "  br label %fc_nc1",
        "fc_nc1:",
        f"  %fc_c0 = phi i64 [ %vm_nil, %fc_nc0 ], [ {c0_v}, %fc_lc0 ], [ {c0_v}, %fc_lc1 ]",
        f"  %fc_c1 = phi i64 [ %vm_nil, %fc_nc0 ], [ %vm_nil, %fc_lc0 ], [ {c1_v}, %fc_lc1 ]",
        "  br label %fl_col_hdr",
        "fl_col_hdr:",
        "  %fc_i = phi i64 [ 0, %fc_nc1 ], [ %fc_i1, %fl_col_step ]",
        "  %fc_rcvr = phi i64 [ %fc_r, %fc_nc1 ], [ %fc_rcvr_b, %fl_col_step ]",
        "  %fc_ncv = phi i64 [ %fc_nc, %fc_nc1 ], [ %fc_nc_b, %fl_col_step ]",
        "  %fc_ncold_v = phi i1 [ %fc_ncold, %fc_nc1 ], [ %fc_ncold_b, %fl_col_step ]",
        f"  %fc_cb = phi i64 [ {cb}, %fc_nc1 ], [ %fc_cb_b, %fl_col_step ]",
        f"  %fc_br = phi i64 [ {br}, %fc_nc1 ], [ %fc_br_b, %fl_col_step ]",
        "  %fc_c0v = phi i64 [ %fc_c0, %fc_nc1 ], [ %fc_c0_b, %fl_col_step ]",
        "  %fc_c1v = phi i64 [ %fc_c1, %fc_nc1 ], [ %fc_c1_b, %fl_col_step ]",
        "  %fc_more = icmp ult i64 %fc_i, %fc_rns",
        "  br i1 %fc_more, label %fl_col_hb0, label %fl_col_done, !prof !0",
        "fl_col_hb0:",
        "  %fc_m256 = and i64 %fc_i, 255",
        "  %fc_nz = icmp ne i64 %fc_i, 0",
        "  %fc_z256 = icmp eq i64 %fc_m256, 0",
        "  %fc_do_hb = and i1 %fc_nz, %fc_z256",
        "  br i1 %fc_do_hb, label %fl_col_hb, label %fl_col_body, !prof !1",
        "fl_col_hb:",
    ])
    if is_wasm:
        out.extend([
            "  %fc_hbc = load i32, ptr @ioHeartbeatPollCountdown, align 4",
            "  %fc_hbd = sub i32 %fc_hbc, 256",
            "  store i32 %fc_hbd, ptr @ioHeartbeatPollCountdown, align 4",
            "  %fc_hdue = icmp slt i32 %fc_hbd, 0",
            "  %fc_lim = load ptr, ptr %vm_limp, align 8",
            "  %fc_ovf = icmp ult ptr %sp_in, %fc_lim",
            "  %fc_chk = or i1 %fc_hdue, %fc_ovf",
            "  br i1 %fc_chk, label %fl_col_hb_call, label %fl_col_body, !prof !1",
        ])
    else:
        out.extend([
            "  %fc_lim = load volatile ptr, ptr %vm_limp, align 8",
            "  %fc_chk = icmp ult ptr %sp_in, %fc_lim",
            "  br i1 %fc_chk, label %fl_col_hb_call, label %fl_col_body, !prof !1",
        ])
    out.extend([
        "fl_col_hb_call:",
        "  %fc_hb_t1p = getelementptr inbounds i8, ptr %fp_in, i64 -40",
        "  store i64 %fc_ncv, ptr %fc_hb_t1p, align 8",
        "  %fc_hb_nsh = shl i64 %fc_rns, 3",
        "  %fc_hb_ns = or i64 %fc_hb_nsh, 1",
        "  %fc_hb_t2p = getelementptr inbounds i8, ptr %fp_in, i64 -48",
        "  store i64 %fc_hb_ns, ptr %fc_hb_t2p, align 8",
        "  %fc_hb_ip1 = add nuw nsw i64 %fc_i, 1",
        "  %fc_hb_ish = shl i64 %fc_hb_ip1, 3",
        "  %fc_hb_ismi = or i64 %fc_hb_ish, 1",
        "  %fc_hb_t3p = getelementptr inbounds i8, ptr %fp_in, i64 -56",
        "  store i64 %fc_hb_ismi, ptr %fc_hb_t3p, align 8",
        "  %fc_hb_sp = getelementptr inbounds i64, ptr %sp_in, i64 -1",
        "  store i64 9, ptr %fc_hb_sp, align 8",
        "  %fc_hb_m = load i64, ptr %method.slot, align 8",
        "  %fc_hb_mp = inttoptr i64 %fc_hb_m to ptr",
        f"  %fc_hb_ip = getelementptr inbounds i8, ptr %fc_hb_mp, i64 {bc_start + 12}",
        f"  %fc_evr = call i32 @llvmir_rt_aot_events(ptr %vm, ptr %fc_hb_ip, ptr %fc_hb_sp, ptr %fp_in, i64 %fc_hb_m, i32 {bc_start + 12})",
        "  %fc_evok = icmp ne i32 %fc_evr, 0",
        "  br i1 %fc_evok, label %fl_col_hb_ok, label %fl_col_hb_bail, !prof !0",
        "fl_col_hb_bail:",
        f"  ret i64 {AOT_BAILOUT_SENTINEL}",
        "fl_col_hb_ok:",
        "  %fc_mp_rl = getelementptr inbounds i8, ptr %fp_in, i64 -8",
        "  %fc_m_rl = load i64, ptr %fc_mp_rl, align 8",
        "  store i64 %fc_m_rl, ptr %method.slot, align 8",
        "  %fc_rp_rl = getelementptr inbounds i8, ptr %fp_in, i64 -32",
        "  %fc_r_rl = load i64, ptr %fc_rp_rl, align 8",
        "  store i64 %fc_r_rl, ptr %rcvr.slot, align 8",
        "  %fc_ncp_rl = getelementptr inbounds i8, ptr %fp_in, i64 -40",
        "  %fc_nc_rl = load i64, ptr %fc_ncp_rl, align 8",
        "  store i64 %fc_nc_rl, ptr %tmp.1, align 8",
        "  %fc_bp_rl = getelementptr inbounds i8, ptr %fp_in, i64 16",
        "  %fc_blk_rl = load i64, ptr %fc_bp_rl, align 8",
        "  store i64 %fc_blk_rl, ptr %tmp.0, align 8",
        "  %fc_ncm_rl = and i64 %fc_nc_rl, %fc_sm",
        "  %fc_nco0_rl = icmp eq i64 %fc_ncm_rl, %fc_om",
        "  %fc_nco1_rl = icmp uge i64 %fc_nc_rl, %fc_ps",
        "  %fc_ncold_rl = or i1 %fc_nco0_rl, %fc_nco1_rl",
    ])
    fc_ba_rl = ah.oop_to_addr(out, tg, "%fc_blk_rl")
    fc_cb_rl = ah.ld(out, tg, "i64", fc_ba_rl, 16, 8)
    fc_br_rl = ah.ld(out, tg, "i64", fc_ba_rl, 32, 8)
    fc_bns_rl = ah.ld(out, tg, "i8", fc_ba_rl, 7, 1)
    out.extend([
        f"  %fcrl_h1 = icmp uge i8 {fc_bns_rl}, 5",
        "  br i1 %fcrl_h1, label %fcrl_lc0, label %fcrl_nc0",
        "fcrl_lc0:",
    ])
    fcrl_c0 = ah.ld(out, tg, "i64", fc_ba_rl, 40, 8)
    out.extend([
        f"  %fcrl_h2 = icmp uge i8 {fc_bns_rl}, 6",
        "  br i1 %fcrl_h2, label %fcrl_lc1, label %fcrl_nc1",
        "fcrl_lc1:",
    ])
    fcrl_c1 = ah.ld(out, tg, "i64", fc_ba_rl, 48, 8)
    out.extend([
        "  br label %fcrl_nc1",
        "fcrl_nc0:",
        "  br label %fcrl_nc1",
        "fcrl_nc1:",
        f"  %fcrl_c0v = phi i64 [ %vm_nil, %fcrl_nc0 ], [ {fcrl_c0}, %fcrl_lc0 ], [ {fcrl_c0}, %fcrl_lc1 ]",
        f"  %fcrl_c1v = phi i64 [ %vm_nil, %fcrl_nc0 ], [ %vm_nil, %fcrl_lc0 ], [ {fcrl_c1}, %fcrl_lc1 ]",
        "  br label %fl_col_body",
        "fl_col_body:",
        "  %fc_rcvr_b = phi i64 [ %fc_rcvr, %fl_col_hb0 ], [ %fc_rcvr, %fl_col_hb ], [ %fc_r_rl, %fcrl_nc1 ]",
        "  %fc_nc_b = phi i64 [ %fc_ncv, %fl_col_hb0 ], [ %fc_ncv, %fl_col_hb ], [ %fc_nc_rl, %fcrl_nc1 ]",
        "  %fc_ncold_b = phi i1 [ %fc_ncold_v, %fl_col_hb0 ], [ %fc_ncold_v, %fl_col_hb ], [ %fc_ncold_rl, %fcrl_nc1 ]",
        f"  %fc_cb_b = phi i64 [ %fc_cb, %fl_col_hb0 ], [ %fc_cb, %fl_col_hb ], [ {fc_cb_rl}, %fcrl_nc1 ]",
        f"  %fc_br_b = phi i64 [ %fc_br, %fl_col_hb0 ], [ %fc_br, %fl_col_hb ], [ {fc_br_rl}, %fcrl_nc1 ]",
        "  %fc_c0_b = phi i64 [ %fc_c0v, %fl_col_hb0 ], [ %fc_c0v, %fl_col_hb ], [ %fcrl_c0v, %fcrl_nc1 ]",
        "  %fc_c1_b = phi i64 [ %fc_c1v, %fl_col_hb0 ], [ %fc_c1v, %fl_col_hb ], [ %fcrl_c1v, %fcrl_nc1 ]",
        "  %fc_eo0 = shl nuw nsw i64 %fc_i, 3",
        "  %fc_eo = add nuw nsw i64 %fc_eo0, 8",
    ])
    fc_ra_b = ah.oop_to_addr(out, tg, "%fc_rcvr_b")
    fc_ep = ah.add_i64(out, tg, fc_ra_b, "%fc_eo")
    fc_el = ah.ld(out, tg, "i64", fc_ep, 0, 8)
    out.extend([
        f"  %fc_res = call i64 @llvmir_aot_eval_leaf(ptr %vm, i64 %fc_cb_b, i64 %fc_br_b, i64 {fc_el}, i64 %fc_c0_b, i64 %fc_c1_b, i64 %vm_nil, i32 %fc_bcs)",
        f"  %fc_dec = icmp eq i64 %fc_res, {AOT_DECLINE_SENTINEL}",
        "  %fc_res_t = and i64 %fc_res, 7",
        "  %fc_res_p = icmp eq i64 %fc_res_t, 0",
        "  %fc_wb = and i1 %fc_ncold_b, %fc_res_p",
        "  %fc_slow = or i1 %fc_dec, %fc_wb",
        "  br i1 %fc_slow, label %fl_col_yield, label %fl_col_step, !prof !1",
        "fl_col_step:",
    ])
    fc_nca_b = ah.oop_to_addr(out, tg, "%fc_nc_b")
    fc_dp = ah.add_i64(out, tg, fc_nca_b, "%fc_eo")
    ah.st(out, tg, "i64", "%fc_res", fc_dp, 0, 8)
    out.extend([
        "  %fc_i1 = add nuw nsw i64 %fc_i, 1",
        "  br label %fl_col_hdr",
        "fl_col_yield:",
        "  %fc_ip1 = add nuw nsw i64 %fc_i, 1",
        "  %fc_ish = shl i64 %fc_ip1, 3",
        "  %fc_ismi = or i64 %fc_ish, 1",
        "  store i64 %fc_ismi, ptr %tmp.3, align 8",
        "  br label %pc_12_entry",
        "fl_col_done:",
        # Check hasContext & non-base frame (could have married or split stack page during
        # `self species new:`); if so, let standard loop exit at pc_12_entry handle it cleanly!
        "  %fc_hcp = getelementptr inbounds i8, ptr %fp_in, i64 -22",
        "  %fc_hc = load i8, ptr %fc_hcp, align 1",
        "  %fc_unm = icmp eq i8 %fc_hc, 0",
        "  %fc_cfp = load ptr, ptr %fp_in, align 8",
        "  %fc_notb = icmp ne ptr %fc_cfp, null",
        "  %fc_retok = and i1 %fc_unm, %fc_notb",
        "  br i1 %fc_retok, label %fl_col_ret, label %fl_col_yield, !prof !0",
        "fl_col_ret:",
        "  ret i64 %fc_ncv",
    ])


def compute_innermost_loop_headers(
    insns: List[DecodedInsn],
    by_pc: Dict[int, DecodedInsn],
    depth_at: Dict[int, int],
) -> Set[int]:
    """Return the set of loop header PCs belonging to innermost loops."""
    preds: Dict[int, List[int]] = {pc: [] for pc in depth_at}
    back_edges: List[Tuple[int, int]] = []
    for ins in insns:
        if ins.pc not in depth_at:
            continue
        op = ins.op
        if 88 <= op <= 94:
            succs: List[int] = []
        elif 176 <= op <= 183 or op == 237:
            tgt = ins.uncond_jump_target()
            succs = [tgt]
            if op == 237 and ins.has_ext_b and tgt < ins.next_pc:
                back_edges.append((ins.pc, tgt))
        elif 184 <= op <= 199 or op in (238, 239):
            succs = [ins.next_pc, ins.cond_jump_target()]
        else:
            succs = [ins.next_pc] if ins.next_pc in depth_at else []
        for s in succs:
            if s in preds:
                preds[s].append(ins.pc)

    if not back_edges:
        return set()

    loop_nodes_by_hdr: Dict[int, Set[int]] = {}
    for src, hdr in back_edges:
        nodes = loop_nodes_by_hdr.setdefault(hdr, {hdr})
        if src not in nodes:
            nodes.add(src)
            work = [src]
            while work:
                cur = work.pop()
                if cur == hdr:
                    continue
                for p in preds.get(cur, ()):
                    if p not in nodes:
                        nodes.add(p)
                        work.append(p)

    all_hdrs = set(loop_nodes_by_hdr.keys())
    innermost: Set[int] = set()
    for hdr, nodes in loop_nodes_by_hdr.items():
        if not any(other != hdr and other in nodes for other in all_hdrs):
            innermost.add(hdr)
    return innermost


def analyze_specialized_types(
    insns: List[DecodedInsn],
    by_pc: Dict[int, DecodedInsn],
    depth_at: Dict[int, int],
    num_args: int,
    num_temps: int,
    spec_types: Dict[str, str],
    written_temps: Set[int],
    known_lit_map: Optional[Dict[int, Tuple[str, int, int]]] = None,
) -> Dict[int, Tuple[Optional[Tuple[str, Optional[str]]], List[Optional[Tuple[str, Optional[str]]]], List[Optional[Tuple[str, Optional[str]]]]]]:
    """Sound forward dataflow analysis computing guaranteed static Spur64 types at each PC.

    Returns pc -> (rcvr_info, temps_info, stack_info) where each entry is either
    (type_name, cache_key) or None (unknown/mixed). `cache_key` is 'rcvr' or 'tmp_<i>'
    for read-only guarded heap array parameters whose verified length & header word
    are cached in %slen.* / %shdr.* allocas at entry, OSR, and every reload.
    """
    def mk_param(t: Optional[str], key: Optional[str]) -> Optional[Tuple[str, Optional[str]]]:
        if t is None:
            return None
        return (t, key if t in HEAP_SPEC_TYPES else None)

    rcvr_t_raw: Optional[str] = spec_types.get("self")
    rcvr_info = mk_param(rcvr_t_raw, "rcvr")
    init_temps: List[Optional[Tuple[str, Optional[str]]]] = [
        mk_param(
            spec_types.get(str(i)) if i < num_args else None,
            f"tmp_{i}" if (i < num_args and i not in written_temps) else None,
        )
        for i in range(num_temps)
    ]
    state_at: Dict[int, Tuple[List[Optional[Tuple[str, Optional[str]]]], List[Optional[Tuple[str, Optional[str]]]]]] = {
        0: (init_temps, [])
    }
    work: List[int] = [0]

    def vtype(x: Optional[Tuple[str, Optional[str]]]) -> Optional[str]:
        return x[0] if x is not None else None

    def join_val(
        a: Optional[Tuple[str, Optional[str]]], b: Optional[Tuple[str, Optional[str]]]
    ) -> Optional[Tuple[str, Optional[str]]]:
        if a is None or b is None or a[0] != b[0]:
            return None
        return (a[0], a[1] if a[1] == b[1] else None)

    def merge_into(
        target_pc: int,
        t_out: List[Optional[Tuple[str, Optional[str]]]],
        s_out: List[Optional[Tuple[str, Optional[str]]]],
    ) -> None:
        if target_pc not in depth_at:
            return
        if target_pc not in state_at:
            state_at[target_pc] = (list(t_out), list(s_out))
            work.append(target_pc)
            return
        cur_t, cur_s = state_at[target_pc]
        changed = False
        new_t = list(cur_t)
        for idx in range(len(cur_t)):
            j = join_val(cur_t[idx], t_out[idx])
            if j != cur_t[idx]:
                new_t[idx] = j
                changed = True
        new_s = list(cur_s)
        for idx in range(min(len(cur_s), len(s_out))):
            j = join_val(cur_s[idx], s_out[idx])
            if j != cur_s[idx]:
                new_s[idx] = j
                changed = True
        if changed:
            state_at[target_pc] = (new_t, new_s)
            work.append(target_pc)

    def known_send_result(
        lit_idx: int,
        na: int,
        r_v: Optional[Tuple[str, Optional[str]]],
        args_v: List[Optional[Tuple[str, Optional[str]]]],
    ) -> Optional[Tuple[str, Optional[str]]]:
        if not known_lit_map or lit_idx not in known_lit_map:
            return None
        _sel_name, kind_id, exp_na = known_lit_map[lit_idx]
        if na != exp_na:
            return None
        r_t = vtype(r_v)
        arg_ts = [vtype(a) for a in args_v]
        if not known_send_compatible_with_types(kind_id, r_t, arg_ts):
            return None
        if kind_id == 0:  # byteAt:
            return ("SmallInteger", None)
        if kind_id == 1:  # basicAt:
            if r_t in ("ByteString", "ByteArray", "WordArray"):
                return ("SmallInteger", None)
            return None
        if kind_id == 2:  # basicAt:put:
            if r_t in ("ByteString", "ByteArray", "WordArray"):
                return ("SmallInteger", None)
            return args_v[1]
        if kind_id == 3:  # byteAt:put:
            return ("SmallInteger", None)
        if kind_id == 4:  # bitXor:
            return ("SmallInteger", None)
        if kind_id in (5, 6):  # min:, max:
            a_t = arg_ts[0]
            if r_t == "SmallInteger" or a_t == "SmallInteger":
                return ("SmallInteger", None)
            if r_t == "SmallFloat64" or a_t == "SmallFloat64":
                return ("SmallFloat64", None)
            return None
        if kind_id == 7:  # between:and:
            return None
        if kind_id == 8:  # sqrt
            return ("SmallFloat64", None)
        if kind_id == 9:  # squared
            if r_t == "SmallInteger":
                return ("SmallInteger", None)
            if r_t == "SmallFloat64":
                return ("SmallFloat64", None)
            return None
        if kind_id == 10:  # asFloat
            return ("SmallFloat64", None)
        return None

    while work:
        cur = work.pop()
        ins = by_pc[cur]
        op = ins.op
        cur_t, cur_s = state_at[cur]
        t_out = list(cur_t)
        s_out = list(cur_s)
        succs: List[int] = []

        if 0 <= op <= 63:
            s_out.append(None)
            succs = [ins.next_pc]
        elif 64 <= op <= 75:
            s_out.append(t_out[op - 64])
            succs = [ins.next_pc]
        elif op == 76:
            s_out.append(rcvr_info)
            succs = [ins.next_pc]
        elif op in (77, 78, 79, 82):
            s_out.append(None)
            succs = [ins.next_pc]
        elif op in (80, 81):
            s_out.append(("SmallInteger", None))
            succs = [ins.next_pc]
        elif op == 83:
            s_out.append(s_out[-1] if s_out else None)
            succs = [ins.next_pc]
        elif 88 <= op <= 92:
            succs = []
        elif op == 95:
            succs = [ins.next_pc]
        elif 96 <= op <= 127:
            na = SPECIAL_NARGS[op - 96]
            args_v = [s_out.pop() for _ in range(na)][::-1]
            r_v = s_out.pop()
            r_t = vtype(r_v)
            res_v: Optional[Tuple[str, Optional[str]]] = None
            if op in (96, 97, 104):
                a_t = vtype(args_v[0])
                if r_t == "SmallInteger" and a_t == "SmallInteger":
                    res_v = ("SmallInteger", None)
                elif (
                    (r_t == "SmallFloat64" and a_t in ("SmallFloat64", "SmallInteger"))
                    or (r_t == "SmallInteger" and a_t == "SmallFloat64")
                ):
                    res_v = ("SmallFloat64", None)
            elif op == 105:
                a_t = vtype(args_v[0])
                if (
                    (r_t == "SmallFloat64" and a_t in ("SmallFloat64", "SmallInteger"))
                    or (r_t == "SmallInteger" and a_t == "SmallFloat64")
                ):
                    res_v = ("SmallFloat64", None)
            elif op in (108, 110, 111):
                a_t = vtype(args_v[0])
                if r_t == "SmallInteger" and a_t == "SmallInteger":
                    res_v = ("SmallInteger", None)
            elif op == 112:
                if r_t in ("ByteArray", "WordArray"):
                    res_v = ("SmallInteger", None)
                elif r_t in ("Float32Array", "Float64Array"):
                    res_v = ("SmallFloat64", None)
            elif op == 113:
                if r_t in HEAP_SPEC_TYPES:
                    res_v = args_v[1]
            elif op == 114:
                if r_t in HEAP_SPEC_TYPES:
                    res_v = ("SmallInteger", None)
            s_out.append(res_v)
            succs = [ins.next_pc]
        elif 128 <= op <= 143:
            r_v = s_out.pop()
            s_out.append(known_send_result(op - 128, 0, r_v, []))
            succs = [ins.next_pc]
        elif 144 <= op <= 159:
            a0_v = s_out.pop()
            r_v = s_out.pop()
            s_out.append(known_send_result(op - 144, 1, r_v, [a0_v]))
            succs = [ins.next_pc]
        elif 160 <= op <= 175:
            a1_v = s_out.pop()
            a0_v = s_out.pop()
            r_v = s_out.pop()
            s_out.append(known_send_result(op - 160, 2, r_v, [a0_v, a1_v]))
            succs = [ins.next_pc]
        elif 176 <= op <= 183 or op == 237:
            succs = [ins.uncond_jump_target()]
        elif 184 <= op <= 199 or op in (238, 239):
            s_out.pop()
            succs = [ins.next_pc, ins.cond_jump_target()]
        elif 200 <= op <= 207 or op in (216, 240, 253):
            s_out.pop()
            succs = [ins.next_pc]
        elif 208 <= op <= 215:
            t_out[op - 208] = s_out.pop()
            succs = [ins.next_pc]
        elif op in (226, 227, 228, 233, 251):
            s_out.append(None)
            succs = [ins.next_pc]
        elif op == 229:
            tidx = ins.raw_bytes[-1]
            s_out.append(t_out[tidx])
            succs = [ins.next_pc]
        elif op == 231:
            n_arr = ins.raw_bytes[-1]
            if n_arr > 127:
                for _ in range(n_arr & 127):
                    s_out.pop()
            s_out.append(None)
            succs = [ins.next_pc]
        elif op == 232:
            s_out.append(("SmallInteger", None))
            succs = [ins.next_pc]
        elif op == 234:
            b = ins.raw_bytes[-1]
            na = (b & 7) + ((ins.ext_b << 3) if ins.has_ext_b else 0)
            lit_idx = (b >> 3) + ((ins.ext_a << 5) if ins.has_ext_a else 0)
            args_v = [s_out.pop() for _ in range(na)][::-1]
            r_v = s_out.pop()
            s_out.append(known_send_result(lit_idx, na, r_v, args_v))
            succs = [ins.next_pc]
        elif op == 235:
            b = ins.raw_bytes[-1]
            na = (b & 7) + ((ins.ext_b << 3) if ins.has_ext_b else 0)
            for _ in range(na + 1):
                s_out.pop()
            s_out.append(None)
            succs = [ins.next_pc]
        elif op == 242:
            t_out[ins.raw_bytes[-1]] = s_out.pop()
            succs = [ins.next_pc]
        elif op in (243, 252):
            succs = [ins.next_pc]
        elif op == 245:
            t_out[ins.raw_bytes[-1]] = s_out[-1] if s_out else None
            succs = [ins.next_pc]
        elif op == 249:
            b2 = ins.raw_bytes[-1]
            pop_n = (b2 & 63) + (1 if (b2 & 128) else 0)
            for _ in range(pop_n):
                s_out.pop()
            s_out.append(None)
            succs = [ins.next_pc]
        else:
            raise ValueError(f"Unsupported opcode {op} in analyze_specialized_types")

        for spc in succs:
            merge_into(spc, t_out, s_out)

    result: Dict[int, Tuple[Optional[Tuple[str, Optional[str]]], List[Optional[Tuple[str, Optional[str]]]], List[Optional[Tuple[str, Optional[str]]]]]] = {}
    for pc, d in depth_at.items():
        if pc in state_at:
            t_st, s_st = state_at[pc]
            result[pc] = (rcvr_info, t_st, s_st)
        else:
            result[pc] = (rcvr_info, [None] * num_temps, [None] * d)
    return result


class VExpr:
    """Pure side-effect-free expression DAG node inside a vectorizable loop body."""

    def __init__(
        self,
        op: str,
        kind: str,
        *args,
        interval: Optional[Tuple[int, int]] = None,
        exact_float: bool = False,
    ):
        self.op = op
        self.kind = kind  # "int", "float", "bool", "iv", "inv", "nil", "discard", "arr"
        self.args = args
        self.interval = interval  # Inclusive [lo, hi] for proven-bounded integer expressions
        self.exact_float = exact_float  # True ONLY for proven Smalltalk Float values (never ints/coercions)

    def __repr__(self) -> str:
        return f"VExpr({self.op}, {self.kind}, {self.args!r}, iv={self.interval}, ef={self.exact_float})"


class VectorLoopPlan:
    """Validated plan for strip-mined auto-vectorization of a single innermost loop."""

    def __init__(
        self,
        hdr_pc: int,
        exit_pc: int,
        hdr_depth: int,
        iv_temp: int,
        lim_kind: str,         # "temp", "const", "lit", "size"
        lim_arg,               # int (temp idx / const val / lit idx) or (arr_ref, arr_type)
        is_le: bool,
        all_arrays: Dict[str, str],          # arr_ref -> arr_type (all referenced arrays incl. size-only)
        indexed_arrays: Set[str],            # arr_refs actually indexed via at:/at:put:
        written_arrays: Set[str],
        stores: List[Tuple[str, str, VExpr]],  # (arr_ref, arr_type, val_expr)
        reductions: List[Tuple[int, str, VExpr, Optional[Tuple[int, int]]]],  # (acc_temp, op, delta_expr, delta_iv)
        inv_roles: Dict[str, str],           # inv_ref -> "int" | "float_arith" | "float_strict"
        inv_int_bounds: Dict[str, Tuple[int, int]],  # inv_ref -> required runtime [lo, hi]
        inv_divisors: Set[str],              # inv_ref used as float divisor (must be != 0.0)
        bitxor_lits: Set[int],               # method literal indices that must verify as #bitXor:
        bitshift_lits: Dict[str, Tuple[int, int]],  # inv_ref -> allowed runtime shift count [min_sh, max_sh]
    ):
        self.hdr_pc = hdr_pc
        self.exit_pc = exit_pc
        self.hdr_depth = hdr_depth
        self.iv_temp = iv_temp
        self.lim_kind = lim_kind
        self.lim_arg = lim_arg
        self.is_le = is_le
        self.all_arrays = all_arrays
        self.indexed_arrays = indexed_arrays
        self.written_arrays = written_arrays
        self.stores = stores
        self.reductions = reductions
        self.inv_roles = inv_roles
        self.inv_int_bounds = inv_int_bounds
        self.inv_divisors = inv_divisors
        self.bitxor_lits = bitxor_lits
        self.bitshift_lits = bitshift_lits


def _decode_push_temp(ins: DecodedInsn) -> Optional[int]:
    if 64 <= ins.op <= 75:
        return ins.op - 64
    if ins.op == 229:
        return ins.raw_bytes[-1]
    return None


def _decode_pop_store_temp(ins: DecodedInsn) -> Optional[int]:
    if 208 <= ins.op <= 215:
        return ins.op - 208
    if ins.op == 242:
        return ins.raw_bytes[-1]
    return None


def _decode_push_const_int(ins: DecodedInsn) -> Optional[int]:
    if ins.op == 80:
        return 0
    if ins.op == 81:
        return 1
    if ins.op == 232:
        val = ins.raw_bytes[-1] + ((ins.ext_b << 8) if ins.has_ext_b else 0)
        return val
    return None


def _decode_push_lit(ins: DecodedInsn) -> Optional[int]:
    if 32 <= ins.op <= 63:
        return ins.op - 32
    if ins.op == 228:
        return ins.raw_bytes[-1] + ((ins.ext_a << 8) if ins.has_ext_a else 0)
    return None


def _insn_succs(ins: DecodedInsn, depth_at: Dict[int, int]) -> List[int]:
    op = ins.op
    if 88 <= op <= 94:
        return []
    if 176 <= op <= 183 or op == 237:
        tgt = ins.uncond_jump_target()
        return [tgt] if tgt in depth_at else []
    if 184 <= op <= 199 or op in (238, 239):
        res = []
        if ins.next_pc in depth_at:
            res.append(ins.next_pc)
        tgt = ins.cond_jump_target()
        if tgt in depth_at:
            res.append(tgt)
        return res
    return [ins.next_pc] if ins.next_pc in depth_at else []


def _compute_live_temps_at(
    start_pc: int,
    by_pc: Dict[int, DecodedInsn],
    depth_at: Dict[int, int],
) -> Set[int]:
    """Sound backward liveness analysis returning temps that may be read at/after start_pc before overwrite."""
    reachable: Set[int] = set()
    work = [start_pc]
    while work:
        p = work.pop()
        if p in reachable or p not in by_pc:
            continue
        reachable.add(p)
        for s in _insn_succs(by_pc[p], depth_at):
            if s not in reachable:
                work.append(s)

    use_at: Dict[int, Set[int]] = {}
    def_at: Dict[int, Set[int]] = {}
    for p in reachable:
        ins = by_pc[p]
        u: Set[int] = set()
        d: Set[int] = set()
        pt = _decode_push_temp(ins)
        if pt is not None:
            u.add(pt)
        elif ins.op in (251, 252, 253):
            u.add(ins.raw_bytes[-1])
        dt = _decode_pop_store_temp(ins)
        if dt is not None:
            d.add(dt)
        elif ins.op == 245:
            d.add(ins.raw_bytes[-1])
        use_at[p] = u
        def_at[p] = d

    live_in: Dict[int, Set[int]] = {p: set() for p in reachable}
    changed = True
    while changed:
        changed = False
        for p in reachable:
            out_s: Set[int] = set()
            for s in _insn_succs(by_pc[p], depth_at):
                if s in live_in:
                    out_s |= live_in[s]
            new_in = use_at[p] | (out_s - def_at[p])
            if new_in != live_in[p]:
                live_in[p] = new_in
                changed = True
    return live_in.get(start_pc, set())


def match_vectorizable_loop(
    hdr_pc: int,
    insns: List[DecodedInsn],
    by_pc: Dict[int, DecodedInsn],
    depth_at: Dict[int, int],
    state_at: Dict[int, Tuple[Optional[Tuple[str, Optional[str]]], List[Optional[Tuple[str, Optional[str]]]], List[Optional[Tuple[str, Optional[str]]]]]],
    num_args: int,
    num_temps: int,
) -> Optional[VectorLoopPlan]:
    """Statically match a single-latch, single-exit innermost loop eligible for strip-mined vectorization."""
    if hdr_pc not in by_pc or hdr_pc not in depth_at or hdr_pc not in state_at:
        return None
    hdr_depth = depth_at[hdr_pc]

    # Build CFG predecessors and find back-edges targeting hdr_pc
    preds: Dict[int, List[int]] = {pc: [] for pc in depth_at}
    back_srcs: List[int] = []
    for ins in insns:
        if ins.pc not in depth_at:
            continue
        for s in _insn_succs(ins, depth_at):
            preds[s].append(ins.pc)
        if ins.op == 237 and ins.has_ext_b and ins.uncond_jump_target() == hdr_pc and hdr_pc < ins.next_pc:
            back_srcs.append(ins.pc)

    if len(back_srcs) != 1:
        return None
    latch_jmp_pc = back_srcs[0]

    # Collect natural loop nodes via backward BFS from latch_jmp_pc stopping at hdr_pc
    loop_nodes: Set[int] = {hdr_pc, latch_jmp_pc}
    work = [latch_jmp_pc]
    while work:
        cur = work.pop()
        if cur == hdr_pc:
            continue
        for p in preds.get(cur, ()):
            if p not in loop_nodes:
                loop_nodes.add(p)
                work.append(p)

    # 1. Match canonical header: pushTemp(iv) ; LIM ; (<= | <) ; jumpFalse exit_pc
    ins0 = by_pc[hdr_pc]
    iv_temp = _decode_push_temp(ins0)
    if iv_temp is None:
        return None

    ins1 = by_pc.get(ins0.next_pc)
    if ins1 is None or ins1.pc not in loop_nodes:
        return None

    rcvr_inf_hdr, temps_inf_hdr, _ = state_at[hdr_pc]

    def slot_spec_type(ref: str) -> Optional[str]:
        if ref == "rcvr":
            return rcvr_inf_hdr[0] if rcvr_inf_hdr is not None else None
        if ref.startswith("tmp_"):
            ti = int(ref[4:])
            tinf = temps_inf_hdr[ti]
            return tinf[0] if tinf is not None else None
        return None

    lim_kind: Optional[str] = None
    lim_arg = None
    hdr_nodes: Set[int] = {ins0.pc, ins1.pc}
    after_lim_pc = ins1.next_pc

    lim_t = _decode_push_temp(ins1)
    lim_c = _decode_push_const_int(ins1)
    lim_l = _decode_push_lit(ins1)
    if lim_t is not None:
        ins_maybe_sz = by_pc.get(ins1.next_pc)
        if ins_maybe_sz is not None and ins_maybe_sz.op == 114:
            aref = f"tmp_{lim_t}"
            atype = slot_spec_type(aref)
            if atype not in VEC_ARRAY_TYPES:
                return None
            lim_kind = "size"
            lim_arg = (aref, atype)
            hdr_nodes.add(ins_maybe_sz.pc)
            after_lim_pc = ins_maybe_sz.next_pc
        else:
            if lim_t == iv_temp:
                return None
            lim_kind = "temp"
            lim_arg = lim_t
    elif ins1.op == 76:  # pushReceiver + size
        ins_maybe_sz = by_pc.get(ins1.next_pc)
        if ins_maybe_sz is None or ins_maybe_sz.op != 114:
            return None
        atype = slot_spec_type("rcvr")
        if atype not in VEC_ARRAY_TYPES:
            return None
        lim_kind = "size"
        lim_arg = ("rcvr", atype)
        hdr_nodes.add(ins_maybe_sz.pc)
        after_lim_pc = ins_maybe_sz.next_pc
    elif lim_c is not None:
        lim_kind = "const"
        lim_arg = lim_c
    elif lim_l is not None:
        lim_kind = "lit"
        lim_arg = lim_l
    else:
        return None

    ins_cmp = by_pc.get(after_lim_pc)
    if ins_cmp is None or ins_cmp.pc not in loop_nodes or ins_cmp.op not in (98, 100):
        return None
    is_le = ins_cmp.op == 100
    hdr_nodes.add(ins_cmp.pc)

    ins_exit_j = by_pc.get(ins_cmp.next_pc)
    if ins_exit_j is None or ins_exit_j.pc not in loop_nodes or not ins_exit_j.is_jump_false:
        return None
    hdr_nodes.add(ins_exit_j.pc)
    exit_pc = ins_exit_j.cond_jump_target()
    body_start_pc = ins_exit_j.next_pc
    if exit_pc in loop_nodes or body_start_pc not in loop_nodes:
        return None

    # Ensure no interior header instruction has extra incoming edges
    for hpc in hdr_nodes:
        if hpc == hdr_pc:
            continue
        if any(p not in hdr_nodes for p in preds.get(hpc, ())):
            return None

    # 2. Match single exit across ALL loop nodes
    for p in loop_nodes:
        ins_p = by_pc[p]
        if 88 <= ins_p.op <= 94:
            return None
        for s in _insn_succs(ins_p, depth_at):
            if s not in loop_nodes:
                if p != ins_exit_j.pc or s != exit_pc:
                    return None

    # 3. Match canonical latch: pushTemp(iv) ; pushOne ; send + ; popIntoTemp(iv) ; backjump hdr_pc
    def single_loop_pred(pc: int) -> Optional[int]:
        ps = [p for p in preds.get(pc, ()) if p in loop_nodes]
        return ps[0] if len(ps) == 1 else None

    l3_pc = single_loop_pred(latch_jmp_pc)
    if l3_pc is None or _decode_pop_store_temp(by_pc[l3_pc]) != iv_temp:
        return None
    l2_pc = single_loop_pred(l3_pc)
    if l2_pc is None or by_pc[l2_pc].op != 96:
        return None
    l1_pc = single_loop_pred(l2_pc)
    if l1_pc is None or by_pc[l1_pc].op != 81:
        return None
    l0_pc = single_loop_pred(l1_pc)
    if l0_pc is None or _decode_push_temp(by_pc[l0_pc]) != iv_temp:
        return None
    latch_start_pc = l0_pc
    latch_nodes = {l0_pc, l1_pc, l2_pc, l3_pc, latch_jmp_pc}
    if latch_nodes & hdr_nodes:
        return None

    body_nodes = loop_nodes - hdr_nodes - latch_nodes
    if body_start_pc not in body_nodes:
        return None

    # 4. Scan body_nodes for forbidden ops, written temps, and DAG acyclicity
    body_written_temps: Set[int] = set()
    ALLOWED_SPECIAL_OPS = {
        96, 97, 98, 99, 100, 101, 102, 103, 104, 105,
        108, 110, 111, 112, 113, 114, 118, 120,
    }
    for p in body_nodes:
        ins = by_pc[p]
        op = ins.op
        if 32 <= op <= 63 or 64 <= op <= 75 or op in (76, 77, 78, 79, 80, 81, 83, 95, 216, 228, 229, 232):
            pass
        elif op in ALLOWED_SPECIAL_OPS:
            pass
        elif 144 <= op <= 159:
            pass  # 1-arg literal send (verified at runtime as #bitXor:)
        elif op == 234:
            b = ins.raw_bytes[-1]
            na = (b & 7) + ((ins.ext_b << 3) if ins.has_ext_b else 0)
            if na != 1:
                return None
        elif 176 <= op <= 199 or op in (237, 238, 239):
            pass
        elif 208 <= op <= 215 or op in (242, 245):
            ti = (op - 208) if 208 <= op <= 215 else ins.raw_bytes[-1]
            if ti == iv_temp:
                return None
            if lim_kind == "temp" and ti == lim_arg:
                return None
            body_written_temps.add(ti)
        else:
            return None

    # Verify body_nodes (+ sink latch_start_pc) is a strict DAG with every path reaching latch_start_pc
    body_succs: Dict[int, List[int]] = {}
    for p in body_nodes:
        ss = _insn_succs(by_pc[p], depth_at)
        if not ss:
            return None
        for s in ss:
            if s not in body_nodes and s != latch_start_pc:
                return None
        body_succs[p] = ss

    color: Dict[int, int] = {}

    def dfs_acyclic(u: int) -> bool:
        if u == latch_start_pc:
            return True
        c = color.get(u, 0)
        if c == 1:
            return False
        if c == 2:
            return True
        color[u] = 1
        for v in body_succs.get(u, ()):
            if not dfs_acyclic(v):
                return False
        color[u] = 2
        return True

    if not dfs_acyclic(body_start_pc):
        return None

    # Precompute reachability sets in body DAG for structured diamond join detection
    reach_cache: Dict[int, Set[int]] = {}

    def reach_from(u: int) -> Set[int]:
        r = reach_cache.get(u)
        if r is not None:
            return r
        if u == latch_start_pc:
            res = {latch_start_pc}
        else:
            res = {u}
            for v in body_succs[u]:
                res |= reach_from(v)
        reach_cache[u] = res
        return res

    # Track collected metadata during symbolic execution
    all_arrays: Dict[str, str] = {}
    indexed_arrays: Set[str] = set()
    if lim_kind == "size":
        all_arrays[lim_arg[0]] = lim_arg[1]
    written_arrays: Set[str] = set()
    stores: List[Tuple[str, str, VExpr]] = []
    inv_roles: Dict[str, str] = {}
    inv_int_bounds: Dict[str, Tuple[int, int]] = {}
    inv_divisors: Set[str] = set()
    bitxor_lits: Set[int] = set()
    bitshift_lits: Dict[str, Tuple[int, int]] = {}

    def require_inv_role(ref: str, role: str) -> bool:
        cur = inv_roles.get(ref)
        if cur is None:
            inv_roles[ref] = role
            return True
        if cur == role:
            return True
        if {cur, role} == {"float_arith", "float_strict"}:
            inv_roles[ref] = "float_strict"
            return True
        return False

    def tighten_inv_int_bound(ref: str, lo: int, hi: int) -> bool:
        if not require_inv_role(ref, "int"):
            return False
        cur = inv_int_bounds.get(ref)
        if cur is None:
            inv_int_bounds[ref] = (lo, hi)
        else:
            nlo = max(cur[0], lo)
            nhi = min(cur[1], hi)
            if nlo > nhi:
                return False
            inv_int_bounds[ref] = (nlo, nhi)
        return True

    def coerce_to_exact_float(e: VExpr) -> Optional[VExpr]:
        if e.kind == "float" and e.exact_float:
            return e
        if e.kind == "inv":
            ref, st = e.args[0], e.args[1]
            if st is not None and st != "SmallFloat64":
                return None
            if not require_inv_role(ref, "float_strict"):
                return None
            return VExpr("inv_float", "float", ref, exact_float=True)
        return None

    def coerce_to_float(e: VExpr) -> Optional[VExpr]:
        if e.kind == "float":
            return e
        if e.kind == "inv":
            ref, st = e.args[0], e.args[1]
            if e.exact_float:
                if not require_inv_role(ref, "float_strict"):
                    return None
                return VExpr("inv_float", "float", ref, exact_float=True)
            if st is not None and st not in ("SmallFloat64", "SmallInteger"):
                return None
            if not require_inv_role(ref, "float_arith"):
                return None
            return VExpr("inv_float", "float", ref, exact_float=False)
        if e.kind == "int":
            if e.op == "const_int":
                v = e.args[0]
                if F64_EXACT_INT_MIN <= v <= F64_EXACT_INT_MAX:
                    return VExpr("const_float", "float", float(v), exact_float=False)
                return None
            if e.interval is not None and e.interval[0] >= F64_EXACT_INT_MIN and e.interval[1] <= F64_EXACT_INT_MAX:
                return VExpr("sitofp", "float", e, exact_float=False)
            return None
        return None

    def coerce_to_int(e: VExpr) -> Optional[VExpr]:
        if e.kind == "int":
            return e
        if e.kind == "inv":
            ref, st = e.args[0], e.args[1]
            if st is not None and st != "SmallInteger":
                return None
            if not require_inv_role(ref, "int"):
                return None
            return VExpr("inv_int", "int", ref, interval=inv_int_bounds.get(ref))
        return None

    def has_acc_ref(e: VExpr) -> bool:
        if e.op == "acc_ref":
            return True
        for a in e.args:
            if isinstance(a, VExpr) and has_acc_ref(a):
                return True
        return False

    def combine_intervals_add(iv1: Optional[Tuple[int, int]], iv2: Optional[Tuple[int, int]]) -> Optional[Tuple[int, int]]:
        if iv1 is None or iv2 is None:
            return None
        lo = iv1[0] + iv2[0]
        hi = iv1[1] + iv2[1]
        if lo < SMI61_MIN or hi > SMI61_MAX:
            return None
        return (lo, hi)

    def combine_intervals_sub(iv1: Optional[Tuple[int, int]], iv2: Optional[Tuple[int, int]]) -> Optional[Tuple[int, int]]:
        if iv1 is None or iv2 is None:
            return None
        lo = iv1[0] - iv2[1]
        hi = iv1[1] - iv2[0]
        if lo < SMI61_MIN or hi > SMI61_MAX:
            return None
        return (lo, hi)

    def combine_intervals_and(iv1: Optional[Tuple[int, int]], iv2: Optional[Tuple[int, int]]) -> Optional[Tuple[int, int]]:
        if iv1 is not None and iv2 is not None and iv1[0] >= 0 and iv2[0] >= 0:
            return (0, min(iv1[1], iv2[1]))
        if iv2 is not None and iv2[0] >= 0:
            return (0, iv2[1])
        if iv1 is not None and iv1[0] >= 0:
            return (0, iv1[1])
        return None

    def combine_intervals_or_xor(iv1: Optional[Tuple[int, int]], iv2: Optional[Tuple[int, int]], is_or: bool) -> Optional[Tuple[int, int]]:
        if iv1 is not None and iv2 is not None and iv1[0] >= 0 and iv2[0] >= 0:
            bits = max(iv1[1].bit_length(), iv2[1].bit_length())
            hi = (1 << bits) - 1 if bits > 0 else 0
            if hi <= SMI61_MAX:
                lo = max(iv1[0], iv2[0]) if is_or else 0
                return (lo, hi)
        return None

    def prove_store_int_range(val: VExpr, req_lo: int, req_hi: int) -> Optional[VExpr]:
        """Prove val's integer value always lies in [req_lo, req_hi], tightening invariant masks if needed."""
        iv = val.interval
        if iv is not None and iv[0] >= req_lo and iv[1] <= req_hi:
            return val
        if val.op == "inv_int":
            ref = val.args[0]
            if tighten_inv_int_bound(ref, req_lo, req_hi):
                return VExpr("inv_int", "int", ref, interval=(req_lo, req_hi))
            return None
        if val.op == "int_bin" and val.args[0] == "and":
            lhs, rhs = val.args[1], val.args[2]
            if rhs.op == "inv_int" and tighten_inv_int_bound(rhs.args[0], 0, req_hi):
                nrhs = VExpr("inv_int", "int", rhs.args[0], interval=(0, req_hi))
                return VExpr("int_bin", "int", "and", lhs, nrhs, interval=(0, req_hi))
            if lhs.op == "inv_int" and tighten_inv_int_bound(lhs.args[0], 0, req_hi):
                nlhs = VExpr("inv_int", "int", lhs.args[0], interval=(0, req_hi))
                return VExpr("int_bin", "int", "and", nlhs, rhs, interval=(0, req_hi))
            return None
        if val.op == "select" and val.kind == "int":
            tv = prove_store_int_range(val.args[1], req_lo, req_hi)
            fv = prove_store_int_range(val.args[2], req_lo, req_hi)
            if tv is not None and fv is not None:
                return VExpr("select", "int", val.args[0], tv, fv, interval=(req_lo, req_hi))
        return None

    # Build initial symbolic temp environment at loop body entry
    init_env: List[VExpr] = []
    for ti in range(num_temps):
        if ti == iv_temp:
            init_env.append(VExpr("iv", "iv"))
        elif ti in body_written_temps:
            init_env.append(VExpr("acc_ref", "int", ti))
        else:
            ref = f"tmp_{ti}"
            st = slot_spec_type(ref)
            if st in VEC_ARRAY_TYPES:
                init_env.append(VExpr("arr", "arr", ref, st))
            else:
                init_env.append(VExpr("inv", "inv", ref, st, exact_float=(st == "SmallFloat64")))

    rcvr_st = slot_spec_type("rcvr")
    rcvr_expr = (
        VExpr("arr", "arr", "rcvr", rcvr_st)
        if rcvr_st in VEC_ARRAY_TYPES
        else VExpr("inv", "inv", "rcvr", rcvr_st, exact_float=(rcvr_st == "SmallFloat64"))
    )

    def sym_exec(
        start_pc: int,
        stop_pc: int,
        stk: List[VExpr],
        env: List[VExpr],
        allow_stores: bool,
        diamond_depth: int,
    ) -> Optional[Tuple[List[VExpr], List[VExpr]]]:
        pc = start_pc
        steps = 0
        while pc != stop_pc:
            steps += 1
            if steps > 1024 or pc not in body_nodes:
                return None
            ins = by_pc[pc]
            op = ins.op

            pt = _decode_push_temp(ins)
            if pt is not None:
                stk.append(env[pt])
                pc = ins.next_pc
                continue
            if op == 76:
                stk.append(rcvr_expr)
                pc = ins.next_pc
                continue
            if op == 77:
                stk.append(VExpr("const_bool", "bool", True))
                pc = ins.next_pc
                continue
            if op == 78:
                stk.append(VExpr("const_bool", "bool", False))
                pc = ins.next_pc
                continue
            if op == 79:
                stk.append(VExpr("nil", "nil"))
                pc = ins.next_pc
                continue
            ci = _decode_push_const_int(ins)
            if ci is not None:
                if ci < SMI61_MIN or ci > SMI61_MAX:
                    return None
                stk.append(VExpr("const_int", "int", ci, interval=(ci, ci)))
                pc = ins.next_pc
                continue
            li = _decode_push_lit(ins)
            if li is not None:
                stk.append(VExpr("inv", "inv", f"lit_{li}", None))
                pc = ins.next_pc
                continue
            if op == 83:  # dup
                if not stk:
                    return None
                stk.append(stk[-1])
                pc = ins.next_pc
                continue
            if op == 95:
                pc = ins.next_pc
                continue
            if op == 216:  # pop
                if len(stk) <= hdr_depth:
                    return None
                stk.pop()
                pc = ins.next_pc
                continue
            dt = _decode_pop_store_temp(ins)
            if dt is not None:
                if len(stk) <= hdr_depth:
                    return None
                env[dt] = stk.pop()
                pc = ins.next_pc
                continue
            if op == 245:  # storeTemp (leaves value on stack)
                if len(stk) <= hdr_depth:
                    return None
                env[ins.raw_bytes[-1]] = stk[-1]
                pc = ins.next_pc
                continue
            if 176 <= op <= 183 or op == 237:
                pc = ins.uncond_jump_target()
                continue
            if 184 <= op <= 199 or op in (238, 239):
                if diamond_depth >= 4 or len(stk) <= hdr_depth:
                    return None
                cond = stk.pop()
                if cond.kind != "bool" or has_acc_ref(cond):
                    return None
                t_pc = ins.next_pc if ins.is_jump_false else ins.cond_jump_target()
                f_pc = ins.cond_jump_target() if ins.is_jump_false else ins.next_pc
                common = reach_from(t_pc) & reach_from(f_pc)
                if not common:
                    return None
                # Immediate merge point in DAG: unique node in `common` reachable from all branches with no pred in `common`
                # (More simply: the node in `common` that reaches every other node in `common`!)
                join_cands = [c for c in common if common.issubset(reach_from(c))]
                if len(join_cands) != 1:
                    return None
                join_pc = join_cands[0]
                t_res = sym_exec(t_pc, join_pc, list(stk), list(env), False, diamond_depth + 1)
                if t_res is None:
                    return None
                f_res = sym_exec(f_pc, join_pc, list(stk), list(env), False, diamond_depth + 1)
                if f_res is None:
                    return None
                t_stk, t_env = t_res
                f_stk, f_env = f_res
                if len(t_stk) != len(f_stk) or len(t_stk) < hdr_depth:
                    return None

                def merge_expr(te: VExpr, fe: VExpr, allow_discard: bool) -> Optional[VExpr]:
                    if te is fe:
                        return te
                    if te.kind == "nil" and fe.kind == "nil":
                        return te
                    if allow_discard and (te.kind in ("nil", "discard") or fe.kind in ("nil", "discard")):
                        return VExpr("discard", "discard")
                    if te.kind == "float" or fe.kind == "float" or te.exact_float or fe.exact_float:
                        tf = coerce_to_exact_float(te)
                        ff = coerce_to_exact_float(fe)
                        if tf is None or ff is None:
                            return None
                        return VExpr("select", "float", cond, tf, ff, exact_float=True)
                    if te.kind == "int" or fe.kind == "int":
                        ti_e = coerce_to_int(te)
                        fi_e = coerce_to_int(fe)
                        if ti_e is None or fi_e is None:
                            return None
                        miv = (
                            (min(ti_e.interval[0], fi_e.interval[0]), max(ti_e.interval[1], fi_e.interval[1]))
                            if (ti_e.interval is not None and fi_e.interval is not None)
                            else None
                        )
                        return VExpr("select", "int", cond, ti_e, fi_e, interval=miv)
                    if te.kind == "bool" and fe.kind == "bool":
                        return VExpr("select", "bool", cond, te, fe)
                    return None

                new_stk: List[VExpr] = []
                for s_i in range(len(t_stk)):
                    me = merge_expr(t_stk[s_i], f_stk[s_i], allow_discard=True)
                    if me is None:
                        return None
                    new_stk.append(me)
                new_env: List[VExpr] = []
                for t_i in range(num_temps):
                    me = merge_expr(t_env[t_i], f_env[t_i], allow_discard=False)
                    if me is None:
                        return None
                    new_env.append(me)
                stk = new_stk
                env = new_env
                pc = join_pc
                continue

            # Special & bitXor: sends
            if op == 114:  # size
                if len(stk) <= hdr_depth:
                    return None
                r = stk.pop()
                if r.kind != "arr":
                    return None
                aref, atype = r.args[0], r.args[1]
                all_arrays[aref] = atype
                stk.append(VExpr("size", "int", aref, atype))
                pc = ins.next_pc
                continue

            if op == 112:  # at:
                if len(stk) < hdr_depth + 2:
                    return None
                idx_e = stk.pop()
                rcvr_e = stk.pop()
                if rcvr_e.kind != "arr" or idx_e.kind != "iv":
                    return None
                aref, atype = rcvr_e.args[0], rcvr_e.args[1]
                if aref in written_arrays:
                    # Reject load after store to the same array in the same iteration
                    return None
                all_arrays[aref] = atype
                indexed_arrays.add(aref)
                if atype in ("Float32Array", "Float64Array"):
                    stk.append(VExpr("load", "float", aref, atype, exact_float=True))
                elif atype == "WordArray":
                    stk.append(VExpr("load", "int", aref, atype, interval=(0, 0xFFFFFFFF)))
                else:  # ByteArray
                    stk.append(VExpr("load", "int", aref, atype, interval=(0, 255)))
                pc = ins.next_pc
                continue

            if op == 113:  # at:put:
                if not allow_stores or len(stk) < hdr_depth + 3:
                    return None
                val_e = stk.pop()
                idx_e = stk.pop()
                rcvr_e = stk.pop()
                if rcvr_e.kind != "arr" or idx_e.kind != "iv" or has_acc_ref(val_e):
                    return None
                aref, atype = rcvr_e.args[0], rcvr_e.args[1]
                if aref in written_arrays:
                    return None  # Reject duplicate writes to same array in one iteration
                if atype == "Float32Array":
                    sv = coerce_to_float(val_e)
                    if sv is None:
                        return None
                elif atype == "Float64Array":
                    sv = coerce_to_exact_float(val_e)
                    if sv is None:
                        return None  # Float64Array>>#at:put: requires exact Float (rejects SmallInteger!)
                elif atype == "WordArray":
                    iv_e = coerce_to_int(val_e)
                    if iv_e is None:
                        return None
                    sv = prove_store_int_range(iv_e, 0, 0xFFFFFFFF)
                    if sv is None:
                        return None
                else:  # ByteArray
                    iv_e = coerce_to_int(val_e)
                    if iv_e is None:
                        return None
                    sv = prove_store_int_range(iv_e, 0, 255)
                    if sv is None:
                        return None
                all_arrays[aref] = atype
                indexed_arrays.add(aref)
                written_arrays.add(aref)
                stores.append((aref, atype, sv))
                stk.append(val_e)
                pc = ins.next_pc
                continue

            if op in (96, 97, 104, 105):  # +, -, *, /
                if len(stk) < hdr_depth + 2:
                    return None
                rhs = stk.pop()
                lhs = stk.pop()
                has_exact_float = lhs.exact_float or rhs.exact_float
                if op == 105:
                    if not has_exact_float:
                        return None  # SmallInteger / SmallInteger produces Fraction/Integer, never fdiv!
                    is_float = True
                else:
                    is_float = has_exact_float
                if is_float:
                    if has_acc_ref(lhs) or has_acc_ref(rhs):
                        return None  # REJECT float reductions (bit-exactness rule!)
                    fl = coerce_to_float(lhs)
                    fr = coerce_to_float(rhs)
                    if fl is None or fr is None:
                        return None
                    if op == 105:
                        # '/' only allowed when divisor is a loop-invariant scalar!
                        if fr.op == "const_float":
                            if fr.args[0] == 0.0:
                                return None
                        elif fr.op == "inv_float":
                            inv_divisors.add(fr.args[0])
                        else:
                            return None
                    fop = {96: "fadd", 97: "fsub", 104: "fmul", 105: "fdiv"}[op]
                    stk.append(VExpr("float_bin", "float", fop, fl, fr, exact_float=True))
                else:
                    if op == 104:
                        return None  # Integer multiply inside vector body: not in v1 allowed integer ops
                    il = coerce_to_int(lhs)
                    ir = coerce_to_int(rhs)
                    if il is None or ir is None:
                        return None
                    iop = "add" if op == 96 else "sub"
                    if has_acc_ref(il) or has_acc_ref(ir):
                        # Only allowed as top-level reduction step `acc + delta` (never `sub`)
                        if iop != "add":
                            return None
                        stk.append(VExpr("int_bin", "int", "add", il, ir, interval=None))
                    else:
                        iv = combine_intervals_add(il.interval, ir.interval) if iop == "add" else combine_intervals_sub(il.interval, ir.interval)
                        if iv is None:
                            return None  # Cannot prove non-overflowing 61-bit SmallInteger!
                        stk.append(VExpr("int_bin", "int", iop, il, ir, interval=iv))
                pc = ins.next_pc
                continue

            if op in (110, 111) or (144 <= op <= 159) or op == 234:  # bitAnd:, bitOr:, bitXor:
                if len(stk) < hdr_depth + 2:
                    return None
                rhs = stk.pop()
                lhs = stk.pop()
                il = coerce_to_int(lhs)
                ir = coerce_to_int(rhs)
                if il is None or ir is None:
                    return None
                if op == 110:
                    iop = "and"
                    iv = None if (has_acc_ref(il) or has_acc_ref(ir)) else combine_intervals_and(il.interval, ir.interval)
                elif op == 111:
                    iop = "or"
                    iv = None if (has_acc_ref(il) or has_acc_ref(ir)) else combine_intervals_or_xor(il.interval, ir.interval, True)
                else:
                    lit_idx = (op - 144) if 144 <= op <= 159 else ((ins.raw_bytes[-1] >> 3) + ((ins.ext_a << 5) if ins.has_ext_a else 0))
                    bitxor_lits.add(lit_idx)
                    iop = "xor"
                    iv = None if (has_acc_ref(il) or has_acc_ref(ir)) else combine_intervals_or_xor(il.interval, ir.interval, False)
                stk.append(VExpr("int_bin", "int", iop, il, ir, interval=iv))
                pc = ins.next_pc
                continue

            if op == 108:  # bitShift:
                if len(stk) < hdr_depth + 2:
                    return None
                rhs = stk.pop()
                lhs = stk.pop()
                il = coerce_to_int(lhs)
                if il is None or has_acc_ref(il) or il.interval is None:
                    return None
                lo_l, hi_l = il.interval
                if rhs.op == "const_int":
                    k = rhs.args[0]
                    if k < -61 or k > 60:
                        return None
                    if k <= 0:
                        iv_out = (lo_l >> (-k), hi_l >> (-k))
                    else:
                        nlo, nhi = lo_l << k, hi_l << k
                        if nlo < SMI61_MIN or nhi > SMI61_MAX:
                            return None
                        iv_out = (nlo, nhi)
                    stk.append(VExpr("int_bin", "int", "bitshift", il, rhs, interval=iv_out))
                elif rhs.kind == "inv" and rhs.args[0].startswith("lit_"):
                    lref = rhs.args[0]
                    if not require_inv_role(lref, "int"):
                        return None
                    # Compute safe positive shift upper bound so lhs << k never overflows 61-bit SMI
                    max_abs = max(abs(lo_l), abs(hi_l))
                    max_pos = 59 - max_abs.bit_length() if max_abs > 0 else 60
                    max_pos = max(0, min(60, max_pos))
                    prev_sh = bitshift_lits.get(lref)
                    req_min, req_max = (-61, max_pos)
                    if prev_sh is not None:
                        req_min = max(prev_sh[0], req_min)
                        req_max = min(prev_sh[1], req_max)
                        if req_min > req_max:
                            return None
                    bitshift_lits[lref] = (req_min, req_max)
                    # Conservative output interval (handles any k in [req_min, req_max])
                    nlo = min(lo_l, lo_l << req_max) if lo_l < 0 else 0
                    nhi = max(hi_l, hi_l << req_max) if hi_l > 0 else 0
                    ir = VExpr("inv_int", "int", lref)
                    stk.append(VExpr("int_bin", "int", "bitshift", il, ir, interval=(nlo, nhi)))
                else:
                    return None
                pc = ins.next_pc
                continue

            if op in (98, 99, 100, 101, 102, 103, 118, 120):  # comparisons
                if len(stk) < hdr_depth + 2:
                    return None
                rhs = stk.pop()
                lhs = stk.pop()
                if has_acc_ref(lhs) or has_acc_ref(rhs):
                    return None
                is_float = lhs.exact_float or rhs.exact_float
                if is_float:
                    if op in (118, 120):
                        return None  # NEVER lower == / ~~ on Floats!
                    fl = coerce_to_float(lhs)
                    fr = coerce_to_float(rhs)
                    if fl is None or fr is None:
                        return None
                    fpred = {98: "olt", 99: "ogt", 100: "ole", 101: "oge", 102: "oeq", 103: "une"}[op]
                    stk.append(VExpr("cmp", "bool", "float", fpred, fl, fr))
                else:
                    il = coerce_to_int(lhs)
                    ir = coerce_to_int(rhs)
                    if il is None or ir is None:
                        return None
                    ipred = {
                        98: "slt", 99: "sgt", 100: "sle", 101: "sge",
                        102: "eq", 103: "ne", 118: "eq", 120: "ne",
                    }[op]
                    stk.append(VExpr("cmp", "bool", "int", ipred, il, ir))
                pc = ins.next_pc
                continue

            return None

        return stk, env

    init_stk = [VExpr("outer_stk", "nil", s) for s in range(hdr_depth)]
    res = sym_exec(body_start_pc, latch_start_pc, list(init_stk), list(init_env), True, 0)
    if res is None:
        return None
    end_stk, end_env = res
    if len(end_stk) != hdr_depth:
        return None
    if not all_arrays or (not stores and not body_written_temps):
        return None

    # 5. Classify every body-written temp as either a valid integer reduction or dead body-local temp
    live_at_exit = _compute_live_temps_at(exit_pc, by_pc, depth_at)
    reductions: List[Tuple[int, str, VExpr, Optional[Tuple[int, int]]]] = []

    def extract_reduction(acc_t: int, expr: VExpr) -> Optional[Tuple[str, VExpr]]:
        """Match acc := acc (op) delta OR select(cond, acc (op) delta, acc) -> (op, delta)."""
        if expr.op == "select" and expr.kind == "int":
            cond, tv, fv = expr.args[0], expr.args[1], expr.args[2]
            if fv.op == "acc_ref" and fv.args[0] == acc_t:
                inner = extract_reduction(acc_t, tv)
                if inner is None:
                    return None
                rop, rdelta = inner
                ident = -1 if rop == "and" else 0
                id_e = VExpr("const_int", "int", ident, interval=(ident, ident))
                miv = (
                    (min(rdelta.interval[0], ident), max(rdelta.interval[1], ident))
                    if rdelta.interval is not None
                    else None
                )
                return rop, VExpr("select", "int", cond, rdelta, id_e, interval=miv)
            if tv.op == "acc_ref" and tv.args[0] == acc_t:
                inner = extract_reduction(acc_t, fv)
                if inner is None:
                    return None
                rop, rdelta = inner
                ident = -1 if rop == "and" else 0
                id_e = VExpr("const_int", "int", ident, interval=(ident, ident))
                miv = (
                    (min(rdelta.interval[0], ident), max(rdelta.interval[1], ident))
                    if rdelta.interval is not None
                    else None
                )
                return rop, VExpr("select", "int", cond, id_e, rdelta, interval=miv)
            return None
        if expr.op == "int_bin" and expr.args[0] in ("add", "or", "and", "xor"):
            rop, lhs, rhs = expr.args[0], expr.args[1], expr.args[2]
            if lhs.op == "acc_ref" and lhs.args[0] == acc_t and not has_acc_ref(rhs):
                return rop, rhs
            if rhs.op == "acc_ref" and rhs.args[0] == acc_t and not has_acc_ref(lhs):
                return rop, lhs
        return None

    for ti in sorted(body_written_temps):
        final_e = end_env[ti]
        if has_acc_ref(final_e):
            red = extract_reduction(ti, final_e)
            if red is None:
                return None
            rop, delta_e = red
            if rop == "add" and delta_e.interval is None:
                return None  # Need static delta bounds to prove non-overflow in preheader!
            reductions.append((ti, rop, delta_e, delta_e.interval))
        else:
            # Pure body-local temp: must NOT be live after loop exit
            if ti in live_at_exit:
                return None

    if not stores and not reductions:
        return None

    return VectorLoopPlan(
        hdr_pc=hdr_pc,
        exit_pc=exit_pc,
        hdr_depth=hdr_depth,
        iv_temp=iv_temp,
        lim_kind=lim_kind,
        lim_arg=lim_arg,
        is_le=is_le,
        all_arrays=all_arrays,
        indexed_arrays=indexed_arrays,
        written_arrays=written_arrays,
        stores=stores,
        reductions=reductions,
        inv_roles=inv_roles,
        inv_int_bounds=inv_int_bounds,
        inv_divisors=inv_divisors,
        bitxor_lits=bitxor_lits,
        bitshift_lits=bitshift_lits,
    )


def lower_method_aot(
    m: dict,
    funcs: Dict[str, CanonicalFunc],
    prof_map: Dict[str, str],
    target: str,
    address32: bool,
    with_jit: bool,
    next_md: Optional[List[int]] = None,
    loop_md_nodes: Optional[List[str]] = None,
) -> Tuple[str, bool, bool, bool, int, bool, bool]:
    """Lower a single Pharo SistaV1 CompiledMethod from canonical.ll to whole-method LLVM IR."""
    gen_unroll, gen_vectorize, raw_specs = validate_profile_entry_schema(m)
    ah = AddrHelper(address32)
    is_wasm = target == "wasm64"
    nw = "" if is_wasm else " nounwind"
    mid = m["id"]
    header_oop = _parse_uint64_field(m["header_oop"], "header_oop", m.get("name", mid))
    num_args = int(m["num_args"]) if "num_args" in m else ((header_oop >> 27) & 0xF)
    num_temps = int(m["num_temps"]) if "num_temps" in m else ((header_oop >> 21) & 0x3F)
    bc_start = int(m["bc_start"]) if "bc_start" in m else ((header_oop & 0x3FFF8) + 16)
    bc: List[int] = m["bytecodes"]
    bc_len = len(bc)
    num_nils = max(0, num_temps - num_args)

    if next_md is None:
        next_md = [8]
    if loop_md_nodes is None:
        loop_md_nodes = []

    use_jit_offs = with_jit and not is_wasm
    off_arr_ci = OFF_AOT_ARR_CI_JIT if use_jit_offs else OFF_AOT_ARR_CI_NOJIT
    off_barr_ci = OFF_AOT_BARR_CI_JIT if use_jit_offs else OFF_AOT_BARR_CI_NOJIT
    off_bstr_ci = OFF_AOT_BSTR_CI_JIT if use_jit_offs else OFF_AOT_BSTR_CI_NOJIT
    off_f32_ci = OFF_AOT_F32_CI_JIT if use_jit_offs else OFF_AOT_F32_CI_NOJIT
    off_f64_ci = OFF_AOT_F64_CI_JIT if use_jit_offs else OFF_AOT_F64_CI_NOJIT
    off_word_ci = OFF_AOT_WORD_CI_JIT if use_jit_offs else OFF_AOT_WORD_CI_NOJIT
    off_aot_sel_flags = OFF_AOT_SEL_FLAGS_JIT if use_jit_offs else OFF_AOT_SEL_FLAGS_NOJIT
    cls_ci_off = {
        "Array": off_arr_ci,
        "ByteArray": off_barr_ci,
        "ByteString": off_bstr_ci,
        "Float32Array": off_f32_ci,
        "Float64Array": off_f64_ci,
        "WordArray": off_word_ci,
    }

    # Build optional M7 known_send_literals map: lit_idx -> (sel_name, kind_id, exp_nargs).
    num_literals = (header_oop >> 3) & 0x7FFF
    known_lit_map = parse_known_send_literals(m, num_literals)

    # Build specialization variants from schema-validated raw_specs
    variants: List[Tuple[str, dict]] = []
    guarded_arg_indices: Set[int] = set()
    for v_idx, sp in enumerate(raw_specs, start=1):
        for k in sp["types"]:
            if k != "self":
                guarded_arg_indices.add(int(k))
        variants.append((f"v{v_idx}_", sp))

    insns, by_pc = decode_method_bytecodes(bc)
    depth_at, max_depth = compute_stack_depths(insns, by_pc, bc_len)
    read_temps, written_temps = compute_temp_usage(insns, depth_at)
    reload_temps = read_temps | written_temps | guarded_arg_indices
    innermost_headers = compute_innermost_loop_headers(insns, by_pc, depth_at)
    # Identify all loop-header OSR target PCs (targets of backward jumps), plus pc 0 if loops exist
    osr_pcs: List[int] = sorted({
        ins.uncond_jump_target()
        for ins in insns
        if ins.pc in depth_at and ins.op == 237 and ins.has_ext_b and ins.uncond_jump_target() < ins.next_pc
    })
    if osr_pcs and 0 in depth_at and 0 not in osr_pcs:
        osr_pcs = [0] + osr_pcs

    spec_states = [
        analyze_specialized_types(
            insns, by_pc, depth_at, num_args, num_temps, sp["types"], written_temps, known_lit_map
        )
        for _, sp in variants
    ]
    # Determine which read-only heap-typed params get cached %slen.* / %shdr.* allocas
    cached_heap_keys: Set[str] = set()
    for _, sp in variants:
        for k, v in sp["types"].items():
            if v in HEAP_SPEC_TYPES:
                if k == "self":
                    cached_heap_keys.add("rcvr")
                else:
                    ai = int(k)
                    if ai not in written_temps:
                        cached_heap_keys.add(f"tmp_{ai}")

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
                and mr.group(3) in (
                    "vm_send_selector",
                    "vm_send_super",
                    "vm_send_closure_value",
                    "vm_branch_back_rel",
                    "vm_cold_arith_mixed",
                    "vm_cold_float_box",
                )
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
    safe_name = str(m["name"]).replace("\r", " ").replace("\n", " ")
    out.append(f"; AOT method: {safe_name} (bc_len={bc_len}, args={num_args}, temps={num_temps}, osr={osr_pcs})")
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
    for ck in sorted(cached_heap_keys):
        out.append(f"  %slen.{ck} = alloca i64, align 8")
        out.append(f"  %shdr.{ck} = alloca i32, align 4")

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

    def emit_spur_len(
        dst_lines: List[str], r_a: str, kind: str, cur_lbl: str
    ) -> Tuple[str, str, str]:
        """Compute Spur64 logical element count and 64-bit header for known heap array types."""
        hdr64 = ah.ld(dst_lines, tg, "i64", r_a, 0, 8)
        ns_raw = tg.next("spns")
        is_ovf = tg.next("spovf")
        l_ovf = tg.label("spovf_b")
        l_join = tg.label("spns_j")
        ns = tg.next("spns_v")
        dst_lines.extend([
            f"  {ns_raw} = lshr i64 {hdr64}, 56",
            f"  {is_ovf} = icmp eq i64 {ns_raw}, 255",
            f"  br i1 {is_ovf}, label %{l_ovf}, label %{l_join}, !prof !1",
            f"{l_ovf}:",
        ])
        ovf_w = ah.ld(dst_lines, tg, "i64", r_a, -8, 8)
        ns_ovf = tg.next("spnso")
        dst_lines.extend([
            f"  {ns_ovf} = and i64 {ovf_w}, 72057594037927935",
            f"  br label %{l_join}",
            f"{l_join}:",
            f"  {ns} = phi i64 [ {ns_raw}, %{cur_lbl} ], [ {ns_ovf}, %{l_ovf} ]",
        ])
        if kind in ("Array", "Float64Array"):
            return ns, hdr64, l_join
        if kind in ("Float32Array", "WordArray"):
            ns2 = tg.next("spw2")
            fsh = tg.next("spfsh")
            odd = tg.next("spodd")
            wlen_v = tg.next("spwl")
            dst_lines.extend([
                f"  {ns2} = shl i64 {ns}, 1",
                f"  {fsh} = lshr i64 {hdr64}, 24",
                f"  {odd} = and i64 {fsh}, 1",
                f"  {wlen_v} = sub i64 {ns2}, {odd}",
            ])
            return wlen_v, hdr64, l_join
        ns8 = tg.next("spb8")
        fsh = tg.next("spfsh")
        odd = tg.next("spodd")
        blen_v = tg.next("spbl")
        dst_lines.extend([
            f"  {ns8} = shl i64 {ns}, 3",
            f"  {fsh} = lshr i64 {hdr64}, 24",
            f"  {odd} = and i64 {fsh}, 7",
            f"  {blen_v} = sub i64 {ns8}, {odd}",
        ])
        return blen_v, hdr64, l_join

    def emit_type_checks(
        dst_lines: List[str],
        checks: List[Tuple[str, str, Optional[str], Optional[str]]],
        pass_lbl: str,
        fail_lbl: str,
        pass_loop_md: Optional[int] = None,
    ) -> None:
        loop_suf = f", !llvm.loop !{pass_loop_md}" if pass_loop_md is not None else ""
        if not checks:
            dst_lines.append(f"  br label %{pass_lbl}{loop_suf}")
            return
        for ci_i, (slot_ptr, tname, cache_key, alias_owner_slot) in enumerate(checks):
            is_last = ci_i == len(checks) - 1
            nxt_ok = pass_lbl if is_last else tg.label("tchk")
            br_suf = loop_suf if is_last else ""
            val = tg.next("tv")
            dst_lines.append(f"  {val} = load i64, ptr {slot_ptr}, align 8")
            if alias_owner_slot is not None:
                # Aliased slot shares %slen/%shdr cache with owner_slot (already type-checked
                # and cache-refreshed earlier in `checks`); verify identical Oop identity or fall back!
                oval = tg.next("tov")
                ok = tg.next("taeq")
                dst_lines.append(f"  {oval} = load i64, ptr {alias_owner_slot}, align 8")
                dst_lines.append(f"  {ok} = icmp eq i64 {val}, {oval}")
                dst_lines.append(f"  br i1 {ok}, label %{nxt_ok}, label %{fail_lbl}, !prof !0{br_suf}")
            elif tname == "SmallInteger":
                tag = tg.next("tt")
                ok = tg.next("tsmi")
                dst_lines.append(f"  {tag} = and i64 {val}, 7")
                dst_lines.append(f"  {ok} = icmp eq i64 {tag}, 1")
                dst_lines.append(f"  br i1 {ok}, label %{nxt_ok}, label %{fail_lbl}, !prof !0{br_suf}")
            elif tname == "SmallFloat64":
                tag = tg.next("tt")
                ok = tg.next("tsfl")
                dst_lines.append(f"  {tag} = and i64 {val}, 7")
                dst_lines.append(f"  {ok} = icmp eq i64 {tag}, 4")
                dst_lines.append(f"  br i1 {ok}, label %{nxt_ok}, label %{fail_lbl}, !prof !0{br_suf}")
            else:
                # Heap array type: non-immediate ptr + exact reflectivity-safe verified classIndex
                tag = tg.next("tt")
                is_ptr = tg.next("tptr")
                l_hdr = tg.label("thdr")
                dst_lines.append(f"  {tag} = and i64 {val}, 7")
                dst_lines.append(f"  {is_ptr} = icmp eq i64 {tag}, 0")
                dst_lines.append(f"  br i1 {is_ptr}, label %{l_hdr}, label %{fail_lbl}, !prof !0")
                dst_lines.append(f"{l_hdr}:")
                va = ah.oop_to_addr(dst_lines, tg, val)
                hdr32 = ah.ld(dst_lines, tg, "i32", va, 0, 4)
                ci = tg.next("tci")
                vp = tg.next("tvp")
                exp_ci = tg.next("teci")
                ok = tg.next("tcok")
                dst_lines.append(f"  {ci} = and i32 {hdr32}, 4194303")
                dst_lines.append(f"  {vp} = getelementptr inbounds i8, ptr %vm, i64 {cls_ci_off[tname]}")
                dst_lines.append(f"  {exp_ci} = load i32, ptr {vp}, align 4")
                dst_lines.append(f"  {ok} = icmp eq i32 {ci}, {exp_ci}")
                if tname == "WordArray":
                    # Lazy Reflectivity-safe WordArray adoption on cold miss when exp_ci == 0xFFFFFFFF
                    l_wmiss = tg.label("twmiss")
                    l_wadopt = tg.label("twadopt")
                    has_cache = cache_key is not None and cache_key in cached_heap_keys
                    l_ok_tgt = tg.label("tlen") if has_cache else (tg.label("twok") if br_suf else nxt_ok)
                    dst_lines.append(f"  br i1 {ok}, label %{l_ok_tgt}, label %{l_wmiss}, !prof !0")
                    dst_lines.append(f"{l_wmiss}:")
                    is_unres = tg.next("twun")
                    dst_lines.append(f"  {is_unres} = icmp eq i32 {exp_ci}, -1")
                    dst_lines.append(f"  br i1 {is_unres}, label %{l_wadopt}, label %{fail_lbl}, !prof !1")
                    dst_lines.append(f"{l_wadopt}:")
                    adopted = tg.next("twad")
                    ok2 = tg.next("twok2")
                    dst_lines.append(f"  {adopted} = call i32 @llvmir_aot_try_adopt_word_ci(ptr %vm, i32 {ci})")
                    dst_lines.append(f"  {ok2} = icmp eq i32 {ci}, {adopted}")
                    dst_lines.append(f"  br i1 {ok2}, label %{l_ok_tgt}, label %{fail_lbl}, !prof !0")
                    if has_cache:
                        dst_lines.append(f"{l_ok_tgt}:")
                        len_v, _, _ = emit_spur_len(dst_lines, va, tname, l_ok_tgt)
                        dst_lines.append(f"  store i64 {len_v}, ptr %slen.{cache_key}, align 8")
                        dst_lines.append(f"  store i32 {hdr32}, ptr %shdr.{cache_key}, align 4")
                        dst_lines.append(f"  br label %{nxt_ok}{br_suf}")
                    elif br_suf:
                        dst_lines.append(f"{l_ok_tgt}:")
                        dst_lines.append(f"  br label %{nxt_ok}{br_suf}")
                elif cache_key is not None and cache_key in cached_heap_keys:
                    l_fill = tg.label("tlen")
                    dst_lines.append(f"  br i1 {ok}, label %{l_fill}, label %{fail_lbl}, !prof !0")
                    dst_lines.append(f"{l_fill}:")
                    len_v, _, _ = emit_spur_len(dst_lines, va, tname, l_fill)
                    dst_lines.append(f"  store i64 {len_v}, ptr %slen.{cache_key}, align 8")
                    dst_lines.append(f"  store i32 {hdr32}, ptr %shdr.{cache_key}, align 4")
                    dst_lines.append(f"  br label %{nxt_ok}{br_suf}")
                else:
                    dst_lines.append(f"  br i1 {ok}, label %{nxt_ok}, label %{fail_lbl}, !prof !0{br_suf}")
            if not is_last:
                dst_lines.append(f"{nxt_ok}:")

    def state_checks_for_pc(
        st_pc: Tuple[
            Optional[Tuple[str, Optional[str]]],
            List[Optional[Tuple[str, Optional[str]]]],
            List[Optional[Tuple[str, Optional[str]]]],
        ],
        max_stack: Optional[int] = None,
    ) -> List[Tuple[str, str, Optional[str], Optional[str]]]:
        rcvr_inf, temps_inf, stack_inf = st_pc
        owner_checks: List[Tuple[str, str, Optional[str], Optional[str]]] = []
        alias_checks: List[Tuple[str, str, Optional[str], Optional[str]]] = []
        checked_owners: Set[str] = set()

        def owner_slot_for(ck: str) -> str:
            if ck == "rcvr":
                return "%rcvr.slot"
            assert ck.startswith("tmp_"), f"Unexpected cache key {ck!r}"
            return f"%tmp.{ck[4:]}"

        if rcvr_inf is not None:
            ck = rcvr_inf[1] if (rcvr_inf[1] == "rcvr" and "rcvr" in cached_heap_keys) else None
            owner_checks.append(("%rcvr.slot", rcvr_inf[0], ck, None))
            if ck is not None:
                checked_owners.add("%rcvr.slot")
        for ti, tinf in enumerate(temps_inf):
            if tinf is None:
                continue
            slot_p = f"%tmp.{ti}"
            ck_raw = tinf[1]
            if ck_raw is not None and ck_raw in cached_heap_keys:
                own_p = owner_slot_for(ck_raw)
                if own_p == slot_p:
                    owner_checks.append((slot_p, tinf[0], ck_raw, None))
                    checked_owners.add(slot_p)
                else:
                    alias_checks.append((slot_p, tinf[0], None, own_p))
            else:
                owner_checks.append((slot_p, tinf[0], None, None))
        lim = len(stack_inf) if max_stack is None else min(len(stack_inf), max_stack)
        for si in range(lim):
            sinf = stack_inf[si]
            if sinf is None:
                continue
            slot_p = f"%stk.{si}"
            ck_raw = sinf[1]
            if ck_raw is not None and ck_raw in cached_heap_keys:
                own_p = owner_slot_for(ck_raw)
                alias_checks.append((slot_p, sinf[0], None, own_p))
            else:
                owner_checks.append((slot_p, sinf[0], None, None))
        for _sp, _tn, _ck, own_p in alias_checks:
            assert own_p in checked_owners, f"Alias references unchecked owner {own_p!r} (checked={checked_owners})"
        return owner_checks + alias_checks

    def alloc_loop_md(unroll: Optional[int], vectorize: bool) -> int:
        child_ids: List[int] = []
        if unroll is not None:
            uid = next_md[0]
            next_md[0] += 1
            if unroll == 1:
                loop_md_nodes.append(f'!{uid} = !{{!"llvm.loop.unroll.disable"}}')
            else:
                loop_md_nodes.append(f'!{uid} = !{{!"llvm.loop.unroll.count", i32 {unroll}}}')
            child_ids.append(uid)
        if vectorize:
            vid = next_md[0]
            next_md[0] += 1
            loop_md_nodes.append(f'!{vid} = !{{!"llvm.loop.vectorize.enable", i1 true}}')
            child_ids.append(vid)
        lid = next_md[0]
        next_md[0] += 1
        elems = ", ".join(f"!{cid}" for cid in [lid] + child_ids)
        loop_md_nodes.append(f"!{lid} = distinct !{{{elems}}}")
        return lid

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
    fast_entry_lbl = (
        None
        if variants
        else emit_aot_block_loop_entry_fast_path(
            m, ah, is_wasm, tg, bc_start, num_args, num_temps, bc, rcvr0, out
        )
    )
    if not fast_entry_lbl:
        if variants:
            out.append("  br label %spec_chk_1")
            for idx, (v_pref, _sp) in enumerate(variants, start=1):
                out.append(f"spec_chk_{idx}:")
                fail_lbl = f"spec_chk_{idx + 1}" if idx < len(variants) else "pc_0_entry"
                checks0 = state_checks_for_pc(spec_states[idx - 1][0], max_stack=0)
                emit_type_checks(out, checks0, f"{v_pref}pc_0_entry", fail_lbl)
        else:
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
            if variants:
                out.append(f"  br label %osr_spec_chk_{opc}_1")
                for idx, (v_pref, _sp) in enumerate(variants, start=1):
                    out.append(f"osr_spec_chk_{opc}_{idx}:")
                    fail_lbl = f"osr_spec_chk_{opc}_{idx + 1}" if idx < len(variants) else f"pc_{opc}_entry"
                    checks_o = state_checks_for_pc(spec_states[idx - 1][opc], max_stack=od)
                    emit_type_checks(out, checks_o, f"{v_pref}pc_{opc}_entry", fail_lbl)
            else:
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
        for ti in sorted(reload_temps):
            ntv = ah.ld(dst_lines, tg, "i64", fp_a, temp_fp_offset(ti, num_args), 8)
            dst_lines.append(f"  store i64 {ntv}, ptr %tmp.{ti}, align 8")
        for s in range(reload_stack_depth):
            nsv = ah.ld(dst_lines, tg, "i64", sp_base_a, -(s + 1) * 8, 8)
            dst_lines.append(f"  store i64 {nsv}, ptr %stk.{s}, align 8")

    def emit_load_vm(dst_lines: List[str], ty: str, off: int, dst: Optional[str] = None) -> str:
        p = tg.next("vmp")
        r = dst or tg.next("vmv")
        align = 4 if ty == "i32" else 8
        dst_lines.append(f"  {p} = getelementptr inbounds i8, ptr %vm, i64 {off}")
        dst_lines.append(f"  {r} = load {ty}, ptr {p}, align {align}")
        return r

    def emit_needs_write_barrier(
        dst_lines: List[str], r_v: str, h_v: str, v_v: str, cur_lbl: str, dst: Optional[str] = None
    ) -> Tuple[str, str]:
        return emit_needs_write_barrier_ir(
            dst_lines, tg, lambda ty, off: emit_load_vm(dst_lines, ty, off), r_v, h_v, v_v, cur_lbl, dst=dst
        )

    def emit_sfloat_decode(dst_lines: List[str], oop_v: str) -> str:
        return emit_sfloat_decode_ir(dst_lines, tg, oop_v)

    def emit_sfloat_encode(
        dst_lines: List[str], dbl_v: str, ok_lbl: str, fail_lbl: str
    ) -> Tuple[str, str, str]:
        return emit_sfloat_encode_ir(dst_lines, tg, dbl_v, ok_lbl, fail_lbl)

    def emit_cmp_branch_or_push_i1(
        dst_lines: List[str], cond_i1: str, ins_cur: DecodedInsn, out_depth: int, v_prefix: str
    ) -> None:
        nxt_ins = by_pc.get(ins_cur.next_pc)
        if nxt_ins is not None and nxt_ins.is_jump_false:
            dst_lines.append(
                f"  br i1 {cond_i1}, label %{v_prefix}pc_{nxt_ins.next_pc}_entry, label %{v_prefix}pc_{nxt_ins.cond_jump_target()}_entry"
            )
        elif nxt_ins is not None and nxt_ins.is_jump_true:
            dst_lines.append(
                f"  br i1 {cond_i1}, label %{v_prefix}pc_{nxt_ins.cond_jump_target()}_entry, label %{v_prefix}pc_{nxt_ins.next_pc}_entry"
            )
        else:
            bval = tg.next("scmpv")
            dst_lines.append(f"  {bval} = select i1 {cond_i1}, i64 %vm_true, i64 %vm_false")
            dst_lines.append(f"  store i64 {bval}, ptr %stk.{out_depth}, align 8")
            dst_lines.append(f"  br label %{v_prefix}pc_{ins_cur.next_pc}_entry")

    def emit_unbox_float_runtime(
        dst_lines: List[str],
        oop_v: str,
        allow_smi: bool,
        check_smi_exact: bool,
        fail_lbl: str,
    ) -> Tuple[str, str]:
        """Unbox SmallFloat64 / BoxedFloat64 (and optionally SmallInteger) to IEEE-754 double."""
        tag = tg.next("uft")
        is_sf = tg.next("ufsf")
        l_sf = tg.label("uf_sf")
        l_notsf = tg.label("uf_nsf")
        l_bchk = tg.label("uf_bchk")
        l_box = tg.label("uf_box")
        l_done = tg.label("uf_dn")
        dst_lines.extend([
            f"  {tag} = and i64 {oop_v}, 7",
            f"  {is_sf} = icmp eq i64 {tag}, 4",
            f"  br i1 {is_sf}, label %{l_sf}, label %{l_notsf}, !prof !0",
            f"{l_sf}:",
        ])
        d_sf = emit_sfloat_decode(dst_lines, oop_v)
        dst_lines.extend([
            f"  br label %{l_done}",
            f"{l_notsf}:",
        ])
        is_ptr = tg.next("ufptr")
        dst_lines.append(f"  {is_ptr} = icmp eq i64 {tag}, 0")
        l_smichk = tg.label("uf_schk") if allow_smi else fail_lbl
        dst_lines.append(f"  br i1 {is_ptr}, label %{l_bchk}, label %{l_smichk}, !prof !0")
        dst_lines.append(f"{l_bchk}:")
        ba = ah.oop_to_addr(dst_lines, tg, oop_v)
        bhdr = ah.ld(dst_lines, tg, "i32", ba, 0, 4)
        bci = tg.next("ufbci")
        is_bf = tg.next("ufbf")
        dst_lines.extend([
            f"  {bci} = and i32 {bhdr}, 4194303",
            f"  {is_bf} = icmp eq i32 {bci}, 34",
            f"  br i1 {is_bf}, label %{l_box}, label %{fail_lbl}, !prof !0",
            f"{l_box}:",
        ])
        d_box = ah.ld(dst_lines, tg, "double", ba, 8, 8)
        dst_lines.append(f"  br label %{l_done}")
        phi_arms = [f"[ {d_sf}, %{l_sf} ]", f"[ {d_box}, %{l_box} ]"]
        if allow_smi:
            l_smi = tg.label("uf_smi")
            is_smi = tg.next("ufsmi")
            kv = tg.next("ufkv")
            dst_lines.extend([
                f"{l_smichk}:",
                f"  {is_smi} = icmp eq i64 {tag}, 1",
                f"  br i1 {is_smi}, label %{l_smi}, label %{fail_lbl}, !prof !0",
                f"{l_smi}:",
                f"  {kv} = ashr i64 {oop_v}, 3",
            ])
            smi_end_lbl = l_smi
            if check_smi_exact:
                koff = tg.next("ufko")
                kok = tg.next("ufkok")
                l_scv = tg.label("uf_scv")
                dst_lines.extend([
                    f"  {koff} = add i64 {kv}, 4503599627370496",
                    f"  {kok} = icmp ult i64 {koff}, 9007199254740992",
                    f"  br i1 {kok}, label %{l_scv}, label %{fail_lbl}, !prof !0",
                    f"{l_scv}:",
                ])
                smi_end_lbl = l_scv
            d_smi = tg.next("ufds")
            dst_lines.extend([
                f"  {d_smi} = sitofp i64 {kv} to double",
                f"  br label %{l_done}",
            ])
            phi_arms.append(f"[ {d_smi}, %{smi_end_lbl} ]")
        res_d = tg.next("ufd")
        dst_lines.extend([
            f"{l_done}:",
            f"  {res_d} = phi double {', '.join(phi_arms)}",
        ])
        return res_d, l_done

    def alloc_vec_inner_md() -> int:
        vid = next_md[0]
        next_md[0] += 1
        loop_md_nodes.append(f'!{vid} = !{{!"llvm.loop.vectorize.enable", i1 true}}')
        mpid = next_md[0]
        next_md[0] += 1
        loop_md_nodes.append(f'!{mpid} = !{{!"llvm.loop.mustprogress"}}')
        lid = next_md[0]
        next_md[0] += 1
        loop_md_nodes.append(f"!{lid} = distinct !{{!{lid}, !{vid}, !{mpid}}}")
        return lid

    def alloc_vec_outer_md() -> int:
        vid = next_md[0]
        next_md[0] += 1
        loop_md_nodes.append(f'!{vid} = !{{!"llvm.loop.vectorize.enable", i1 false}}')
        uid = next_md[0]
        next_md[0] += 1
        loop_md_nodes.append(f'!{uid} = !{{!"llvm.loop.unroll.disable"}}')
        lid = next_md[0]
        next_md[0] += 1
        loop_md_nodes.append(f"!{lid} = distinct !{{!{lid}, !{vid}, !{uid}}}")
        return lid

    def alloc_alias_scopes(
        arr_refs: List[str], guarded_pairs: Set[Tuple[str, str]]
    ) -> Tuple[Dict[str, str], Dict[str, str]]:
        """Allocate LLVM !alias.scope / !noalias metadata suffixes for arrays with proven disjointness."""
        if not guarded_pairs or len(arr_refs) < 2:
            return {}, {}
        dom_id = next_md[0]
        next_md[0] += 1
        loop_md_nodes.append(f'!{dom_id} = distinct !{{!{dom_id}, !"aot_vec_dom_{mid}_{dom_id}"}}')
        scope_id: Dict[str, int] = {}
        scope_list_id: Dict[str, int] = {}
        for aref in arr_refs:
            sid = next_md[0]
            next_md[0] += 1
            loop_md_nodes.append(f'!{sid} = distinct !{{!{sid}, !{dom_id}, !"arr_{aref}"}}')
            slid = next_md[0]
            next_md[0] += 1
            loop_md_nodes.append(f"!{slid} = !{{!{sid}}}")
            scope_id[aref] = sid
            scope_list_id[aref] = slid
        as_suf: Dict[str, str] = {}
        na_suf: Dict[str, str] = {}
        for aref in arr_refs:
            others = [
                scope_id[o]
                for o in arr_refs
                if o != aref and ((aref, o) in guarded_pairs or (o, aref) in guarded_pairs)
            ]
            if others:
                nlid = next_md[0]
                next_md[0] += 1
                elems = ", ".join(f"!{oid}" for oid in others)
                loop_md_nodes.append(f"!{nlid} = !{{{elems}}}")
                as_suf[aref] = f", !alias.scope !{scope_list_id[aref]}"
                na_suf[aref] = f", !noalias !{nlid}"
        return as_suf, na_suf

    def emit_strip_mined_vector_loop(
        plan: VectorLoopPlan, v_prefix: str, on_poll_stay
    ) -> None:
        """Emit preheader guards + strip-mined outer/inner auto-vectorizable loop."""
        hdr_pc = plan.hdr_pc
        vp = f"{v_prefix}pc_{hdr_pc}_vec_"
        entry_lbl = f"{v_prefix}pc_{hdr_pc}_entry"
        scalar_hdr = f"{v_prefix}pc_{hdr_pc}_scalar"
        exit_lbl = f"{v_prefix}pc_{plan.exit_pc}_entry"

        out.append(f"{entry_lbl}:")
        cur_lbl = entry_lbl

        def load_slot_oop(ref: str) -> str:
            v = tg.next("vso")
            if ref == "rcvr":
                out.append(f"  {v} = load i64, ptr %rcvr.slot, align 8")
            elif ref.startswith("tmp_"):
                out.append(f"  {v} = load i64, ptr %tmp.{ref[4:]}, align 8")
            elif ref.startswith("lit_"):
                li = int(ref[4:])
                mv = tg.next("vlm")
                out.append(f"  {mv} = load i64, ptr %method.slot, align 8")
                ma = ah.oop_to_addr(out, tg, mv)
                ah.ld(out, tg, "i64", ma, 16 + li * 8, 8, dst=v)
            else:
                raise ValueError(f"Unknown inv ref {ref!r}")
            return v

        # 1. Verify any #bitXor: literal selectors once per loop entry (Reflectivity-safe!)
        for lit_idx in sorted(plan.bitxor_lits):
            sel_v = load_slot_oop(f"lit_{lit_idx}")
            bx_ok = tg.next("vbx")
            bx_c = tg.next("vbxc")
            l_nxt = tg.label("vbx_ok")
            out.extend([
                f"  {bx_ok} = call i32 @llvmir_aot_is_bitxor_sel(ptr %vm, i64 {sel_v})",
                f"  {bx_c} = icmp ne i32 {bx_ok}, 0",
                f"  br i1 {bx_c}, label %{l_nxt}, label %{scalar_hdr}, !prof !0",
                f"{l_nxt}:",
            ])
            cur_lbl = l_nxt

        # 2. Load & validate induction variable i0 (SmallInteger, >= 1)
        i0_oop = tg.next("vi0o")
        i0_tag = tg.next("vi0t")
        i0_smi = tg.next("vi0s")
        l_i0_ok = tg.label("vi0_ok")
        out.extend([
            f"  {i0_oop} = load i64, ptr %tmp.{plan.iv_temp}, align 8",
            f"  {i0_tag} = and i64 {i0_oop}, 1",
            f"  {i0_smi} = icmp ne i64 {i0_tag}, 0",
            f"  br i1 {i0_smi}, label %{l_i0_ok}, label %{scalar_hdr}, !prof !0",
            f"{l_i0_ok}:",
        ])
        cur_lbl = l_i0_ok
        i0_val = tg.next("vi0")
        i0_ge1 = tg.next("vi0g1")
        l_i0_g1 = tg.label("vi0_g1")
        out.extend([
            f"  {i0_val} = ashr i64 {i0_oop}, 3",
            f"  {i0_ge1} = icmp sge i64 {i0_val}, 1",
            f"  br i1 {i0_ge1}, label %{l_i0_g1}, label %{scalar_hdr}, !prof !0",
            f"{l_i0_g1}:",
        ])
        cur_lbl = l_i0_g1

        # 3. Load array metadata (oop, len, hdr32, data_ptr) before limit check if limit uses array size
        arr_oop: Dict[str, str] = {}
        arr_len: Dict[str, str] = {}
        arr_hdr32: Dict[str, str] = {}
        arr_data_ptr: Dict[str, str] = {}
        sorted_arrs = sorted(plan.all_arrays.keys())
        sorted_indexed = sorted(plan.indexed_arrays)
        for aref in sorted_arrs:
            atype = plan.all_arrays[aref]
            oo = load_slot_oop(aref)
            arr_oop[aref] = oo
            oa = ah.oop_to_addr(out, tg, oo)
            if aref in cached_heap_keys:
                lv = tg.next("valen")
                hv = tg.next("vahdr")
                out.append(f"  {lv} = load i64, ptr %slen.{aref}, align 8")
                out.append(f"  {hv} = load i32, ptr %shdr.{aref}, align 4")
                arr_len[aref] = lv
                arr_hdr32[aref] = hv
            else:
                lv, h64, cur_lbl = emit_spur_len(out, oa, atype, cur_lbl)
                hv = tg.next("vah32")
                out.append(f"  {hv} = trunc i64 {h64} to i32")
                arr_len[aref] = lv
                arr_hdr32[aref] = hv
            if aref in plan.indexed_arrays:
                arr_data_ptr[aref] = ah.to_ptr(out, tg, oa, 8)

        # 4. Compute loop upper bound `n` and guard i0 <= n
        if plan.lim_kind == "temp":
            lo_oop = load_slot_oop(f"tmp_{plan.lim_arg}")
            lo_t = tg.next("vlt")
            lo_s = tg.next("vls")
            l_lok = tg.label("vl_ok")
            out.extend([
                f"  {lo_t} = and i64 {lo_oop}, 1",
                f"  {lo_s} = icmp ne i64 {lo_t}, 0",
                f"  br i1 {lo_s}, label %{l_lok}, label %{scalar_hdr}, !prof !0",
                f"{l_lok}:",
            ])
            cur_lbl = l_lok
            lim_val = tg.next("vlim")
            out.append(f"  {lim_val} = ashr i64 {lo_oop}, 3")
        elif plan.lim_kind == "lit":
            lo_oop = load_slot_oop(f"lit_{plan.lim_arg}")
            lo_t = tg.next("vlt")
            lo_s = tg.next("vls")
            l_lok = tg.label("vl_ok")
            out.extend([
                f"  {lo_t} = and i64 {lo_oop}, 1",
                f"  {lo_s} = icmp ne i64 {lo_t}, 0",
                f"  br i1 {lo_s}, label %{l_lok}, label %{scalar_hdr}, !prof !0",
                f"{l_lok}:",
            ])
            cur_lbl = l_lok
            lim_val = tg.next("vlim")
            out.append(f"  {lim_val} = ashr i64 {lo_oop}, 3")
        elif plan.lim_kind == "const":
            lim_val = str(plan.lim_arg)
        else:  # "size"
            lim_val = arr_len[plan.lim_arg[0]]

        if plan.is_le:
            n_val = lim_val
        else:
            n_val = tg.next("vn")
            out.append(f"  {n_val} = sub i64 {lim_val}, 1")

        i0_le_n = tg.next("vle")
        l_nonempty = tg.label("vne")
        out.extend([
            f"  {i0_le_n} = icmp sle i64 {i0_val}, {n_val}",
            f"  br i1 {i0_le_n}, label %{l_nonempty}, label %{scalar_hdr}, !prof !0",
            f"{l_nonempty}:",
        ])
        cur_lbl = l_nonempty

        # 5. Array bounds (n <= len) & immutability (for written arrays) guards — indexed arrays only!
        for aref in sorted_indexed:
            n_inb = tg.next("vab")
            l_ab = tg.label("vab_ok")
            out.extend([
                f"  {n_inb} = icmp sle i64 {n_val}, {arr_len[aref]}",
                f"  br i1 {n_inb}, label %{l_ab}, label %{scalar_hdr}, !prof !0",
                f"{l_ab}:",
            ])
            cur_lbl = l_ab
            if aref in plan.written_arrays:
                imm = tg.next("vaim")
                mut = tg.next("vamt")
                l_mut = tg.label("vam_ok")
                out.extend([
                    f"  {imm} = and i32 {arr_hdr32[aref]}, 8388608",
                    f"  {mut} = icmp eq i32 {imm}, 0",
                    f"  br i1 {mut}, label %{l_mut}, label %{scalar_hdr}, !prof !0",
                    f"{l_mut}:",
                ])
                cur_lbl = l_mut

        # 6. Aliasing guards for every written array vs every other distinct indexed array
        guarded_pairs: Set[Tuple[str, str]] = set()
        for i_idx, a1 in enumerate(sorted_indexed):
            for a2 in sorted_indexed[i_idx + 1:]:
                if a1 in plan.written_arrays or a2 in plan.written_arrays:
                    guarded_pairs.add((a1, a2))
                    ne = tg.next("vna")
                    l_na = tg.label("vna_ok")
                    out.extend([
                        f"  {ne} = icmp ne i64 {arr_oop[a1]}, {arr_oop[a2]}",
                        f"  br i1 {ne}, label %{l_na}, label %{scalar_hdr}, !prof !0",
                        f"{l_na}:",
                    ])
                    cur_lbl = l_na
        as_suf, na_suf = alloc_alias_scopes(sorted_indexed, guarded_pairs)

        # 7. Unbox & guard all invariant scalars
        inv_ssa: Dict[str, str] = {}
        inv_shift_info: Dict[str, Tuple[str, str, str]] = {}  # ref -> (is_neg_i1, rsh_i64, lsh_i64)
        for ref, role in sorted(plan.inv_roles.items()):
            oo = load_slot_oop(ref)
            if role in ("float_arith", "float_strict"):
                dv, cur_lbl = emit_unbox_float_runtime(
                    out,
                    oo,
                    allow_smi=(role == "float_arith"),
                    check_smi_exact=True,
                    fail_lbl=scalar_hdr,
                )
                if ref in plan.inv_divisors:
                    nz = tg.next("vdnz")
                    l_nz = tg.label("vdnz_ok")
                    out.extend([
                        f"  {nz} = fcmp une double {dv}, 0.0",
                        f"  br i1 {nz}, label %{l_nz}, label %{scalar_hdr}, !prof !0",
                        f"{l_nz}:",
                    ])
                    cur_lbl = l_nz
                inv_ssa[ref] = dv
            else:  # "int"
                it = tg.next("vit")
                is_s = tg.next("vis")
                l_is = tg.label("vis_ok")
                out.extend([
                    f"  {it} = and i64 {oo}, 1",
                    f"  {is_s} = icmp ne i64 {it}, 0",
                    f"  br i1 {is_s}, label %{l_is}, label %{scalar_hdr}, !prof !0",
                    f"{l_is}:",
                ])
                cur_lbl = l_is
                iv = tg.next("viv")
                out.append(f"  {iv} = ashr i64 {oo}, 3")
                if ref in plan.inv_int_bounds:
                    rlo, rhi = plan.inv_int_bounds[ref]
                    c1 = tg.next("vib1")
                    c2 = tg.next("vib2")
                    cb = tg.next("vib")
                    l_ib = tg.label("vib_ok")
                    out.extend([
                        f"  {c1} = icmp sge i64 {iv}, {rlo}",
                        f"  {c2} = icmp sle i64 {iv}, {rhi}",
                        f"  {cb} = and i1 {c1}, {c2}",
                        f"  br i1 {cb}, label %{l_ib}, label %{scalar_hdr}, !prof !0",
                        f"{l_ib}:",
                    ])
                    cur_lbl = l_ib
                if ref in plan.bitshift_lits:
                    smin, smax = plan.bitshift_lits[ref]
                    sc1 = tg.next("vsh1")
                    sc2 = tg.next("vsh2")
                    scb = tg.next("vshb")
                    l_sh = tg.label("vsh_ok")
                    out.extend([
                        f"  {sc1} = icmp sge i64 {iv}, {smin}",
                        f"  {sc2} = icmp sle i64 {iv}, {smax}",
                        f"  {scb} = and i1 {sc1}, {sc2}",
                        f"  br i1 {scb}, label %{l_sh}, label %{scalar_hdr}, !prof !0",
                        f"{l_sh}:",
                    ])
                    cur_lbl = l_sh
                    sneg = tg.next("vshn")
                    snegv = tg.next("vshnv")
                    sr = tg.next("vshr")
                    sl = tg.next("vshl")
                    out.extend([
                        f"  {sneg} = icmp slt i64 {iv}, 0",
                        f"  {snegv} = sub i64 0, {iv}",
                        f"  {sr} = select i1 {sneg}, i64 {snegv}, i64 0",
                        f"  {sl} = select i1 {sneg}, i64 0, i64 {iv}",
                    ])
                    inv_shift_info[ref] = (sneg, sr, sl)
                inv_ssa[ref] = iv

        # 8. Unbox & overflow-guard all integer reduction accumulators
        cnt_m1 = tg.next("vcnt0")
        cnt_v = tg.next("vcnt")
        out.append(f"  {cnt_m1} = sub i64 {n_val}, {i0_val}")
        out.append(f"  {cnt_v} = add i64 {cnt_m1}, 1")

        acc0_ssa: List[str] = []
        red_use_i32: List[bool] = []
        for acc_t, rop, _delta_e, delta_iv in plan.reductions:
            ao = tg.next("vao")
            at = tg.next("vat")
            asmi = tg.next("vas")
            l_aok = tg.label("va_ok")
            out.extend([
                f"  {ao} = load i64, ptr %tmp.{acc_t}, align 8",
                f"  {at} = and i64 {ao}, 1",
                f"  {asmi} = icmp ne i64 {at}, 0",
                f"  br i1 {asmi}, label %{l_aok}, label %{scalar_hdr}, !prof !0",
                f"{l_aok}:",
            ])
            cur_lbl = l_aok
            a0 = tg.next("va0")
            out.append(f"  {a0} = ashr i64 {ao}, 3")
            acc0_ssa.append(a0)

            use_i32 = False
            if rop == "add":
                assert delta_iv is not None
                dlo, dhi = delta_iv
                bounds_to_check = [dhi] if dlo == dhi else [dhi, dlo]
                for bval in bounds_to_check:
                    if bval == 0:
                        continue
                    mo = tg.next("vamo")
                    mp = tg.next("vamp")
                    mf1 = tg.next("vamf")
                    so = tg.next("vaso")
                    ss = tg.next("vass")
                    sf2 = tg.next("vasf")
                    top = tg.next("vatop")
                    tp1 = tg.next("vatp1")
                    tmsk = tg.next("vamsk")
                    in61 = tg.next("vai61")
                    any_ov = tg.next("vaov")
                    no_ov = tg.next("vanov")
                    ok = tg.next("vaok")
                    l_ovok = tg.label("vaov_ok")
                    out.extend([
                        f"  {mo} = call {{ i64, i1 }} @llvm.smul.with.overflow.i64(i64 {cnt_v}, i64 {bval})",
                        f"  {mp} = extractvalue {{ i64, i1 }} {mo}, 0",
                        f"  {mf1} = extractvalue {{ i64, i1 }} {mo}, 1",
                        f"  {so} = call {{ i64, i1 }} @llvm.sadd.with.overflow.i64(i64 {a0}, i64 {mp})",
                        f"  {ss} = extractvalue {{ i64, i1 }} {so}, 0",
                        f"  {sf2} = extractvalue {{ i64, i1 }} {so}, 1",
                        f"  {top} = lshr i64 {ss}, 60",
                        f"  {tp1} = add i64 {top}, 1",
                        f"  {tmsk} = and i64 {tp1}, 15",
                        f"  {in61} = icmp ule i64 {tmsk}, 1",
                        f"  {any_ov} = or i1 {mf1}, {sf2}",
                        f"  {no_ov} = xor i1 {any_ov}, true",
                        f"  {ok} = and i1 {in61}, {no_ov}",
                        f"  br i1 {ok}, label %{l_ovok}, label %{scalar_hdr}, !prof !0",
                        f"{l_ovok}:",
                    ])
                    cur_lbl = l_ovok
                if VEC_CHUNK_SIZE * dlo >= -(1 << 30) and VEC_CHUNK_SIZE * dhi <= (1 << 30) - 1:
                    use_i32 = True
            red_use_i32.append(use_i32)

        # 9. Strip-mined outer + inner loops!
        l_outer = f"{vp}outer"
        l_inner = f"{vp}inner"
        l_olatch = f"{vp}olatch"
        l_exit = f"{vp}exit"
        l_poll = f"{vp}poll"
        l_ev = f"{vp}ev"
        l_ev_stay = f"{vp}ev_stay"
        l_ev_bail = f"{vp}ev_bail"

        inner_md = alloc_vec_inner_md()
        outer_md = alloc_vec_outer_md()

        vi = tg.next("vi")
        vi_next = tg.next("vin")
        vacc_outer: List[str] = [tg.next(f"vao_{r}") for r in range(len(plan.reductions))]
        vacc_next: List[str] = [tg.next(f"van_{r}") for r in range(len(plan.reductions))]

        out.append(f"  br label %{l_outer}")
        out.append(f"{l_outer}:")
        out.append(f"  {vi} = phi i64 [ {i0_val}, %{cur_lbl} ], [ {vi_next}, %{l_poll} ]")
        for r_i in range(len(plan.reductions)):
            out.append(
                f"  {vacc_outer[r_i]} = phi i64 [ {acc0_ssa[r_i]}, %{cur_lbl} ], [ {vacc_next[r_i]}, %{l_poll} ]"
            )
        vrem0 = tg.next("vrm0")
        vrem = tg.next("vrm")
        vgt = tg.next("vgt")
        vchunk = tg.next("vchk")
        voff0 = tg.next("voff")
        out.extend([
            f"  {vrem0} = sub i64 {n_val}, {vi}",
            f"  {vrem} = add i64 {vrem0}, 1",
            f"  {vgt} = icmp ugt i64 {vrem}, {VEC_CHUNK_SIZE}",
            f"  {vchunk} = select i1 {vgt}, i64 {VEC_CHUNK_SIZE}, i64 {vrem}",
            f"  {voff0} = sub i64 {vi}, 1",
        ])

        ELEM_TY_MAP = {
            "Float32Array": ("float", 4),
            "Float64Array": ("double", 8),
            "WordArray": ("i32", 4),
            "ByteArray": ("i8", 1),
        }
        chunk_base: Dict[str, str] = {}
        for aref in sorted_indexed:
            ety, _ = ELEM_TY_MAP[plan.all_arrays[aref]]
            cb = tg.next("vcb")
            out.append(f"  {cb} = getelementptr inbounds {ety}, ptr {arr_data_ptr[aref]}, i64 {voff0}")
            chunk_base[aref] = cb

        out.append(f"  br label %{l_inner}")
        out.append(f"{l_inner}:")
        vk = tg.next("vk")
        vk_next = tg.next("vkn")
        out.append(f"  {vk} = phi i64 [ 0, %{l_outer} ], [ {vk_next}, %{l_inner} ]")
        vri_cur: List[str] = []
        vri_next: List[str] = []
        for r_i in range(len(plan.reductions)):
            rc = tg.next(f"vri_{r_i}")
            rn = tg.next(f"vrin_{r_i}")
            vri_cur.append(rc)
            vri_next.append(rn)
            if red_use_i32[r_i]:
                out.append(f"  {rc} = phi i32 [ 0, %{l_outer} ], [ {rn}, %{l_inner} ]")
            else:
                out.append(f"  {rc} = phi i64 [ {vacc_outer[r_i]}, %{l_outer} ], [ {rn}, %{l_inner} ]")

        # Emit pure inner body DAG (zero volatile, zero fast-math flags, zero bounds checks!)
        expr_cache: Dict[int, str] = {}
        load_cache: Dict[str, str] = {}

        def fmt_double_const(val: float) -> str:
            bits = struct.unpack(">Q", struct.pack(">d", val))[0]
            return f"0x{bits:016X}"

        def emit_expr(e: VExpr) -> str:
            eid = id(e)
            cached = expr_cache.get(eid)
            if cached is not None:
                return cached
            op_e = e.op
            if op_e == "const_int":
                res = str(e.args[0])
            elif op_e == "const_float":
                res = fmt_double_const(e.args[0])
            elif op_e == "const_bool":
                res = "true" if e.args[0] else "false"
            elif op_e in ("inv_int", "inv_float"):
                res = inv_ssa[e.args[0]]
            elif op_e == "size":
                res = arr_len[e.args[0]]
            elif op_e == "load":
                aref, atype = e.args[0], e.args[1]
                if aref in load_cache:
                    res = load_cache[aref]
                else:
                    ety, eal = ELEM_TY_MAP[atype]
                    ep = tg.next("vep")
                    raw = tg.next("vld")
                    md_s = as_suf.get(aref, "") + na_suf.get(aref, "")
                    out.append(f"  {ep} = getelementptr inbounds {ety}, ptr {chunk_base[aref]}, i64 {vk}")
                    out.append(f"  {raw} = load {ety}, ptr {ep}, align {eal}{md_s}")
                    if atype == "Float32Array":
                        res = tg.next("vfex")
                        out.append(f"  {res} = fpext float {raw} to double")
                    elif atype == "Float64Array":
                        res = raw
                    elif atype == "WordArray":
                        res = tg.next("vwzx")
                        out.append(f"  {res} = zext i32 {raw} to i64")
                    else:  # ByteArray
                        res = tg.next("vbzx")
                        out.append(f"  {res} = zext i8 {raw} to i64")
                    load_cache[aref] = res
            elif op_e == "sitofp":
                iv_v = emit_expr(e.args[0])
                res = tg.next("vsf")
                out.append(f"  {res} = sitofp i64 {iv_v} to double")
            elif op_e == "float_bin":
                fop, lhs_e, rhs_e = e.args[0], e.args[1], e.args[2]
                lv = emit_expr(lhs_e)
                rv = emit_expr(rhs_e)
                res = tg.next("vfb")
                out.append(f"  {res} = {fop} double {lv}, {rv}")
            elif op_e == "int_bin":
                iop, lhs_e, rhs_e = e.args[0], e.args[1], e.args[2]
                lv = emit_expr(lhs_e)
                if iop == "bitshift":
                    if rhs_e.op == "const_int":
                        k = rhs_e.args[0]
                        res = tg.next("vbs")
                        if k < 0:
                            out.append(f"  {res} = ashr i64 {lv}, {-k}")
                        elif k > 0:
                            out.append(f"  {res} = shl i64 {lv}, {k}")
                        else:
                            res = lv
                    else:
                        sneg, sr, sl = inv_shift_info[rhs_e.args[0]]
                        vr = tg.next("vbsr")
                        vl = tg.next("vbsl")
                        res = tg.next("vbs")
                        out.extend([
                            f"  {vr} = ashr i64 {lv}, {sr}",
                            f"  {vl} = shl i64 {lv}, {sl}",
                            f"  {res} = select i1 {sneg}, i64 {vr}, i64 {vl}",
                        ])
                else:
                    rv = emit_expr(rhs_e)
                    res = tg.next("vib")
                    out.append(f"  {res} = {iop} i64 {lv}, {rv}")
            elif op_e == "cmp":
                cty, pred, lhs_e, rhs_e = e.args[0], e.args[1], e.args[2], e.args[3]
                lv = emit_expr(lhs_e)
                rv = emit_expr(rhs_e)
                res = tg.next("vcmp")
                if cty == "float":
                    out.append(f"  {res} = fcmp {pred} double {lv}, {rv}")
                else:
                    out.append(f"  {res} = icmp {pred} i64 {lv}, {rv}")
            elif op_e == "select":
                cond_e, tv_e, fv_e = e.args[0], e.args[1], e.args[2]
                cv = emit_expr(cond_e)
                tv = emit_expr(tv_e)
                fv = emit_expr(fv_e)
                res = tg.next("vsel")
                lty = {"float": "double", "int": "i64", "bool": "i1"}[e.kind]
                out.append(f"  {res} = select i1 {cv}, {lty} {tv}, {lty} {fv}")
            else:
                raise ValueError(f"Unexpected VExpr op {op_e!r}")
            expr_cache[eid] = res
            return res

        for aref, atype, val_e in plan.stores:
            vv = emit_expr(val_e)
            ety, eal = ELEM_TY_MAP[atype]
            ep = tg.next("vsep")
            md_s = as_suf.get(aref, "") + na_suf.get(aref, "")
            out.append(f"  {ep} = getelementptr inbounds {ety}, ptr {chunk_base[aref]}, i64 {vk}")
            if atype == "Float32Array":
                sv = tg.next("vftr")
                out.append(f"  {sv} = fptrunc double {vv} to float")
            elif atype == "Float64Array":
                sv = vv
            elif atype == "WordArray":
                sv = tg.next("vwtr")
                out.append(f"  {sv} = trunc i64 {vv} to i32")
            else:  # ByteArray
                sv = tg.next("vbtr")
                out.append(f"  {sv} = trunc i64 {vv} to i8")
            out.append(f"  store {ety} {sv}, ptr {ep}, align {eal}{md_s}")

        for r_i, (_acc_t, rop, delta_e, _div) in enumerate(plan.reductions):
            dv = emit_expr(delta_e)
            if red_use_i32[r_i]:
                d32 = tg.next("vrd32")
                out.append(f"  {d32} = trunc i64 {dv} to i32")
                out.append(f"  {vri_next[r_i]} = add i32 {vri_cur[r_i]}, {d32}")
            else:
                out.append(f"  {vri_next[r_i]} = {rop} i64 {vri_cur[r_i]}, {dv}")

        vk_more = tg.next("vkm")
        out.extend([
            f"  {vk_next} = add nuw nsw i64 {vk}, 1",
            f"  {vk_more} = icmp ult i64 {vk_next}, {vchunk}",
            f"  br i1 {vk_more}, label %{l_inner}, label %{l_olatch}, !llvm.loop !{inner_md}",
            f"{l_olatch}:",
            f"  {vi_next} = add i64 {vi}, {vchunk}",
        ])
        for r_i in range(len(plan.reductions)):
            if red_use_i32[r_i]:
                d64 = tg.next("vrd64")
                out.append(f"  {d64} = sext i32 {vri_next[r_i]} to i64")
                out.append(f"  {vacc_next[r_i]} = add i64 {vacc_outer[r_i]}, {d64}")
            else:
                out.append(f"  {vacc_next[r_i]} = add i64 {vri_next[r_i]}, 0")

        vdone = tg.next("vdn")
        out.extend([
            f"  {vdone} = icmp sgt i64 {vi_next}, {n_val}",
            f"  br i1 {vdone}, label %{l_exit}, label %{l_poll}, !prof !1",
            f"{l_exit}:",
        ])

        def emit_store_tagged_state() -> None:
            ish = tg.next("vish")
            ismi = tg.next("vismi")
            out.extend([
                f"  {ish} = shl i64 {vi_next}, 3",
                f"  {ismi} = or i64 {ish}, 1",
                f"  store i64 {ismi}, ptr %tmp.{plan.iv_temp}, align 8",
            ])
            for r_i, (acc_t, _rop, _de, _div) in enumerate(plan.reductions):
                ash = tg.next("vash")
                asmi = tg.next("vasmi")
                out.extend([
                    f"  {ash} = shl i64 {vacc_next[r_i]}, 3",
                    f"  {asmi} = or i64 {ash}, 1",
                    f"  store i64 {asmi}, ptr %tmp.{acc_t}, align 8",
                ])

        emit_store_tagged_state()
        out.append(f"  br label %{exit_lbl}")

        # Outer loop poll (once per 256-element chunk!)
        out.append(f"{l_poll}:")
        sp_cur_a = ah.add_const(out, tg, sp_base_a, -plan.hdr_depth * 8)
        sp_cur_p = ah.to_ptr(out, tg, sp_cur_a, 0)
        if is_wasm:
            hbc = tg.next("vhbc")
            hbd = tg.next("vhbd")
            hbdue = tg.next("vhbdue")
            lim = tg.next("vlim")
            ovf = tg.next("vovf")
            chk = tg.next("vevchk")
            out.extend([
                f"  {hbc} = load i32, ptr @ioHeartbeatPollCountdown, align 4",
                f"  {hbd} = sub i32 {hbc}, 1",
                f"  store i32 {hbd}, ptr @ioHeartbeatPollCountdown, align 4",
                f"  {hbdue} = icmp slt i32 {hbd}, 0",
                f"  {lim} = load ptr, ptr %vm_limp, align 8",
                f"  {ovf} = icmp ult ptr {sp_cur_p}, {lim}",
                f"  {chk} = or i1 {hbdue}, {ovf}",
                f"  br i1 {chk}, label %{l_ev}, label %{l_outer}, !prof !1, !llvm.loop !{outer_md}",
            ])
        else:
            lim = tg.next("vlim")
            ovf = tg.next("vovf")
            out.extend([
                f"  {lim} = load volatile ptr, ptr %vm_limp, align 8",
                f"  {ovf} = icmp ult ptr {sp_cur_p}, {lim}",
                f"  br i1 {ovf}, label %{l_ev}, label %{l_outer}, !prof !1, !llvm.loop !{outer_md}",
            ])

        out.append(f"{l_ev}:")
        emit_store_tagged_state()
        emit_spill_temps(out)
        ev_sp_p = emit_spill_stack(out, plan.hdr_depth)
        ev_ip_p, ev_m = emit_cur_ip_ptr(out, hdr_pc)
        ev_rc = tg.next("vevrc")
        ev_ok = tg.next("vevok")
        out.extend([
            f"  {ev_rc} = call i32 @llvmir_rt_aot_events(ptr %vm, ptr {ev_ip_p}, ptr {ev_sp_p}, ptr %fp_in, i64 {ev_m}, i32 {bc_start + hdr_pc})",
            f"  {ev_ok} = icmp ne i32 {ev_rc}, 0",
            f"  br i1 {ev_ok}, label %{l_ev_stay}, label %{l_ev_bail}, !prof !0",
            f"{l_ev_stay}:",
        ])
        emit_reload(out, plan.hdr_depth)
        # Re-verify specialized guards and refresh %slen/%shdr after any interrupt/GC,
        # resuming in the scalar specialized header (never re-entering vector loop after poll!).
        on_poll_stay(hdr_pc, plan.hdr_depth, prefer_scalar_hdr=True)
        out.extend([
            f"{l_ev_bail}:",
            f"  ret i64 {AOT_BAILOUT_SENTINEL}",
        ])

    def try_emit_specialized_insn(
        ins_cur: DecodedInsn,
        in_depth: int,
        v_prefix: str,
        st_pc: Tuple[
            Optional[Tuple[str, Optional[str]]],
            List[Optional[Tuple[str, Optional[str]]]],
            List[Optional[Tuple[str, Optional[str]]]],
        ],
        cur_lbl_override: Optional[str] = None,
    ) -> bool:
        """Emit fast reflectivity-safe specialized IR for known-typed ops; return True if handled."""
        op_c = ins_cur.op
        cur_pc = ins_cur.pc
        _, _, stk_inf = st_pc
        gen_lbl = f"pc_{cur_pc}_entry"
        next_lbl = f"{v_prefix}pc_{ins_cur.next_pc}_entry"
        cur_lbl = cur_lbl_override or f"{v_prefix}pc_{cur_pc}_entry"

        def s_type(idx: int) -> Optional[str]:
            inf = stk_inf[idx]
            return inf[0] if inf is not None else None

        def s_ckey(idx: int) -> Optional[str]:
            inf = stk_inf[idx]
            return inf[1] if (inf is not None and inf[1] in cached_heap_keys) else None

        # 1. Direct reflectivity-safe size (op 114) on verified heap array types
        if op_c == 114:
            r_t = s_type(in_depth - 1)
            r_ck = s_ckey(in_depth - 1)
            if r_t in HEAP_SPEC_TYPES:
                if r_ck is not None:
                    len_v = tg.next("szcl")
                    out.append(f"  {len_v} = load i64, ptr %slen.{r_ck}, align 8")
                else:
                    rv = tg.next("szr")
                    out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 1}, align 8")
                    ra = ah.oop_to_addr(out, tg, rv)
                    len_v, _, _ = emit_spur_len(out, ra, r_t, cur_lbl)
                sh = tg.next("szsh")
                smi = tg.next("szsmi")
                out.extend([
                    f"  {sh} = shl i64 {len_v}, 3",
                    f"  {smi} = or i64 {sh}, 1",
                    f"  store i64 {smi}, ptr %stk.{in_depth - 1}, align 8",
                    f"  br label %{next_lbl}",
                ])
                return True
            return False

        # 2. Direct reflectivity-safe at: (op 112) on verified heap array types
        if op_c == 112:
            r_t = s_type(in_depth - 2)
            r_ck = s_ckey(in_depth - 2)
            ix_t = s_type(in_depth - 1)
            if r_t in HEAP_SPEC_TYPES:
                ixv = tg.next("atix")
                rv = tg.next("atr")
                out.append(f"  {ixv} = load i64, ptr %stk.{in_depth - 1}, align 8")
                out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 2}, align 8")
                if ix_t != "SmallInteger":
                    ixt = tg.next("atixt")
                    ixok = tg.next("atixo")
                    l_smi = tg.label("atsmi")
                    out.extend([
                        f"  {ixt} = and i64 {ixv}, 1",
                        f"  {ixok} = icmp ne i64 {ixt}, 0",
                        f"  br i1 {ixok}, label %{l_smi}, label %{gen_lbl}, !prof !0",
                        f"{l_smi}:",
                    ])
                    cur_lbl = l_smi
                ixn = tg.next("atixn")
                idx = tg.next("atidx")
                out.extend([
                    f"  {ixn} = ashr i64 {ixv}, 3",
                    f"  {idx} = sub i64 {ixn}, 1",
                ])
                ra = ah.oop_to_addr(out, tg, rv)
                if r_ck is not None:
                    len_v = tg.next("atcl")
                    out.append(f"  {len_v} = load i64, ptr %slen.{r_ck}, align 8")
                else:
                    len_v, _, cur_lbl = emit_spur_len(out, ra, r_t, cur_lbl)
                inb = tg.next("atinb")
                l_ok = tg.label("atok")
                out.extend([
                    f"  {inb} = icmp ult i64 {idx}, {len_v}",
                    f"  br i1 {inb}, label %{l_ok}, label %{gen_lbl}, !prof !0",
                    f"{l_ok}:",
                ])
                if r_t == "Array":
                    bo = tg.next("atbo")
                    out.append(f"  {bo} = shl i64 {idx}, 3")
                    ep = ah.add_i64(out, tg, ra, bo)
                    val = ah.ld(out, tg, "i64", ep, 8, 8)
                elif r_t == "ByteArray":
                    ep = ah.add_i64(out, tg, ra, idx)
                    b8 = ah.ld(out, tg, "i8", ep, 8, 1)
                    b64 = tg.next("atb64")
                    bsh = tg.next("atbsh")
                    val = tg.next("atval")
                    out.extend([
                        f"  {b64} = zext i8 {b8} to i64",
                        f"  {bsh} = shl nuw nsw i64 {b64}, 3",
                        f"  {val} = or i64 {bsh}, 1",
                    ])
                elif r_t == "ByteString":
                    ep = ah.add_i64(out, tg, ra, idx)
                    b8 = ah.ld(out, tg, "i8", ep, 8, 1)
                    b64 = tg.next("atb64")
                    bsh = tg.next("atbsh")
                    val = tg.next("atval")
                    out.extend([
                        f"  {b64} = zext i8 {b8} to i64",
                        f"  {bsh} = shl nuw nsw i64 {b64}, 3",
                        f"  {val} = or i64 {bsh}, 2",
                    ])
                elif r_t == "WordArray":
                    bo = tg.next("atbo")
                    out.append(f"  {bo} = shl i64 {idx}, 2")
                    ep = ah.add_i64(out, tg, ra, bo)
                    w32 = ah.ld(out, tg, "i32", ep, 8, 4)
                    w64 = tg.next("atw64")
                    wsh = tg.next("atwsh")
                    val = tg.next("atval")
                    out.extend([
                        f"  {w64} = zext i32 {w32} to i64",
                        f"  {wsh} = shl nuw nsw i64 {w64}, 3",
                        f"  {val} = or i64 {wsh}, 1",
                    ])
                elif r_t == "Float32Array":
                    bo = tg.next("atbo")
                    out.append(f"  {bo} = shl i64 {idx}, 2")
                    ep = ah.add_i64(out, tg, ra, bo)
                    f32 = ah.ld(out, tg, "float", ep, 8, 4)
                    f64 = tg.next("atf64")
                    l_eok = tg.label("atfok")
                    out.append(f"  {f64} = fpext float {f32} to double")
                    val, _, _ = emit_sfloat_encode(out, f64, l_eok, gen_lbl)
                else:  # Float64Array
                    bo = tg.next("atbo")
                    out.append(f"  {bo} = shl i64 {idx}, 3")
                    ep = ah.add_i64(out, tg, ra, bo)
                    f64 = ah.ld(out, tg, "double", ep, 8, 8)
                    l_eok = tg.label("atfok")
                    val, _, _ = emit_sfloat_encode(out, f64, l_eok, gen_lbl)
                out.extend([
                    f"  store i64 {val}, ptr %stk.{in_depth - 2}, align 8",
                    f"  br label %{next_lbl}",
                ])
                return True
            return False

        # 3. Direct reflectivity-safe at:put: (op 113) on verified heap array types
        if op_c == 113:
            r_t = s_type(in_depth - 3)
            r_ck = s_ckey(in_depth - 3)
            ix_t = s_type(in_depth - 2)
            v_t = s_type(in_depth - 1)
            if r_t in HEAP_SPEC_TYPES:
                if r_t == "Float64Array" and v_t == "SmallInteger":
                    return False  # Float64Array>>#at:put: rejects SmallInteger -> generic
                vv = tg.next("apv")
                ixv = tg.next("apix")
                rv = tg.next("apr")
                out.append(f"  {vv} = load i64, ptr %stk.{in_depth - 1}, align 8")
                out.append(f"  {ixv} = load i64, ptr %stk.{in_depth - 2}, align 8")
                out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 3}, align 8")
                if ix_t != "SmallInteger":
                    ixt = tg.next("apixt")
                    ixok = tg.next("apixo")
                    l_smi = tg.label("apsmi")
                    out.extend([
                        f"  {ixt} = and i64 {ixv}, 1",
                        f"  {ixok} = icmp ne i64 {ixt}, 0",
                        f"  br i1 {ixok}, label %{l_smi}, label %{gen_lbl}, !prof !0",
                        f"{l_smi}:",
                    ])
                    cur_lbl = l_smi
                ra = ah.oop_to_addr(out, tg, rv)
                if r_ck is not None:
                    len_v = tg.next("apcl")
                    hdr32 = tg.next("apch")
                    out.append(f"  {len_v} = load i64, ptr %slen.{r_ck}, align 8")
                    out.append(f"  {hdr32} = load i32, ptr %shdr.{r_ck}, align 4")
                else:
                    len_v, hdr64, cur_lbl = emit_spur_len(out, ra, r_t, cur_lbl)
                    hdr32 = tg.next("aph32")
                    out.append(f"  {hdr32} = trunc i64 {hdr64} to i32")
                imm = tg.next("apimm")
                mut = tg.next("apmut")
                l_mut = tg.label("apmut_b")
                out.extend([
                    f"  {imm} = and i32 {hdr32}, 8388608",
                    f"  {mut} = icmp eq i32 {imm}, 0",
                    f"  br i1 {mut}, label %{l_mut}, label %{gen_lbl}, !prof !0",
                    f"{l_mut}:",
                ])
                cur_lbl = l_mut
                ixn = tg.next("apixn")
                idx = tg.next("apidx")
                inb = tg.next("apinb")
                l_inb = tg.label("apinb_b")
                out.extend([
                    f"  {ixn} = ashr i64 {ixv}, 3",
                    f"  {idx} = sub i64 {ixn}, 1",
                    f"  {inb} = icmp ult i64 {idx}, {len_v}",
                    f"  br i1 {inb}, label %{l_inb}, label %{gen_lbl}, !prof !0",
                    f"{l_inb}:",
                ])
                cur_lbl = l_inb
                if r_t == "ByteArray":
                    if v_t != "SmallInteger":
                        vt = tg.next("apvt")
                        vsmi = tg.next("apvsmi")
                        l_vs = tg.label("apvs")
                        out.extend([
                            f"  {vt} = and i64 {vv}, 1",
                            f"  {vsmi} = icmp ne i64 {vt}, 0",
                            f"  br i1 {vsmi}, label %{l_vs}, label %{gen_lbl}, !prof !0",
                            f"{l_vs}:",
                        ])
                    vn = tg.next("apvn")
                    vok = tg.next("apvok")
                    l_st = tg.label("apst")
                    vb = tg.next("apvb")
                    out.extend([
                        f"  {vn} = ashr i64 {vv}, 3",
                        f"  {vok} = icmp ult i64 {vn}, 256",
                        f"  br i1 {vok}, label %{l_st}, label %{gen_lbl}, !prof !0",
                        f"{l_st}:",
                        f"  {vb} = trunc i64 {vn} to i8",
                    ])
                    ep = ah.add_i64(out, tg, ra, idx)
                    ah.st(out, tg, "i8", vb, ep, 8, 1)
                elif r_t == "ByteString":
                    vt = tg.next("apvt")
                    vch = tg.next("apvch")
                    l_vc = tg.label("apvc")
                    vn = tg.next("apvn")
                    vok = tg.next("apvok")
                    l_st = tg.label("apst")
                    vb = tg.next("apvb")
                    out.extend([
                        f"  {vt} = and i64 {vv}, 7",
                        f"  {vch} = icmp eq i64 {vt}, 2",
                        f"  br i1 {vch}, label %{l_vc}, label %{gen_lbl}, !prof !0",
                        f"{l_vc}:",
                        f"  {vn} = lshr i64 {vv}, 3",
                        f"  {vok} = icmp ult i64 {vn}, 256",
                        f"  br i1 {vok}, label %{l_st}, label %{gen_lbl}, !prof !0",
                        f"{l_st}:",
                        f"  {vb} = trunc i64 {vn} to i8",
                    ])
                    ep = ah.add_i64(out, tg, ra, idx)
                    ah.st(out, tg, "i8", vb, ep, 8, 1)
                elif r_t == "WordArray":
                    if v_t != "SmallInteger":
                        vt = tg.next("apvt")
                        vsmi = tg.next("apvsmi")
                        l_vs = tg.label("apvs")
                        out.extend([
                            f"  {vt} = and i64 {vv}, 1",
                            f"  {vsmi} = icmp ne i64 {vt}, 0",
                            f"  br i1 {vsmi}, label %{l_vs}, label %{gen_lbl}, !prof !0",
                            f"{l_vs}:",
                        ])
                    vn = tg.next("apvn")
                    vok = tg.next("apvok")
                    l_st = tg.label("apst")
                    vw = tg.next("apvw")
                    out.extend([
                        f"  {vn} = ashr i64 {vv}, 3",
                        f"  {vok} = icmp ule i64 {vn}, 4294967295",
                        f"  br i1 {vok}, label %{l_st}, label %{gen_lbl}, !prof !0",
                        f"{l_st}:",
                        f"  {vw} = trunc i64 {vn} to i32",
                    ])
                    bo = tg.next("apbo")
                    out.append(f"  {bo} = shl i64 {idx}, 2")
                    ep = ah.add_i64(out, tg, ra, bo)
                    ah.st(out, tg, "i32", vw, ep, 8, 4)
                elif r_t == "Float32Array":
                    if v_t == "SmallFloat64":
                        dv = emit_sfloat_decode(out, vv)
                    elif v_t == "SmallInteger":
                        vn = tg.next("apvn")
                        dv = tg.next("apfd")
                        out.append(f"  {vn} = ashr i64 {vv}, 3")
                        out.append(f"  {dv} = sitofp i64 {vn} to double")
                    else:
                        dv, cur_lbl = emit_unbox_float_runtime(
                            out, vv, allow_smi=True, check_smi_exact=False, fail_lbl=gen_lbl
                        )
                    fv = tg.next("apfv")
                    bo = tg.next("apbo")
                    out.append(f"  {fv} = fptrunc double {dv} to float")
                    out.append(f"  {bo} = shl i64 {idx}, 2")
                    ep = ah.add_i64(out, tg, ra, bo)
                    ah.st(out, tg, "float", fv, ep, 8, 4)
                elif r_t == "Float64Array":
                    if v_t == "SmallFloat64":
                        dv = emit_sfloat_decode(out, vv)
                    else:
                        dv, cur_lbl = emit_unbox_float_runtime(
                            out, vv, allow_smi=False, check_smi_exact=False, fail_lbl=gen_lbl
                        )
                    bo = tg.next("apbo")
                    out.append(f"  {bo} = shl i64 {idx}, 3")
                    ep = ah.add_i64(out, tg, ra, bo)
                    ah.st(out, tg, "double", dv, ep, 8, 8)
                else:  # Array
                    if v_t in ("SmallInteger", "SmallFloat64"):
                        pstart = emit_load_vm(out, "i64", OFF_PERM_START)
                        rperm = tg.next("appm")
                        l_st = tg.label("apst")
                        out.extend([
                            f"  {rperm} = icmp uge i64 {rv}, {pstart}",
                            f"  br i1 {rperm}, label %{gen_lbl}, label %{l_st}, !prof !1",
                            f"{l_st}:",
                        ])
                    else:
                        wb_res, cur_lbl = emit_needs_write_barrier(out, rv, hdr32, vv, cur_lbl)
                        wb_nz = tg.next("apwbnz")
                        l_st = tg.label("apst")
                        out.extend([
                            f"  {wb_nz} = icmp ne i32 {wb_res}, 0",
                            f"  br i1 {wb_nz}, label %{gen_lbl}, label %{l_st}, !prof !1",
                            f"{l_st}:",
                        ])
                    bo = tg.next("apbo")
                    out.append(f"  {bo} = shl i64 {idx}, 3")
                    ep = ah.add_i64(out, tg, ra, bo)
                    ah.st(out, tg, "i64", vv, ep, 8, 8)
                out.extend([
                    f"  store i64 {vv}, ptr %stk.{in_depth - 3}, align 8",
                    f"  br label %{next_lbl}",
                ])
                return True
            return False

        # 4. SmallInteger & SmallFloat64 arithmetic / comparisons
        if op_c in (96, 97, 98, 99, 100, 101, 102, 103, 104, 105, 108, 110, 111):
            r_t = s_type(in_depth - 2)
            a_t = s_type(in_depth - 1)
            if r_t == "SmallInteger" and a_t == "SmallInteger" and op_c != 105:
                av = tg.next("sia")
                rv = tg.next("sir")
                out.append(f"  {av} = load i64, ptr %stk.{in_depth - 1}, align 8")
                out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 2}, align 8")
                if op_c in (96, 97):
                    a0 = tg.next("sia0")
                    ov = tg.next("siov")
                    res = tg.next("sires")
                    flg = tg.next("siflg")
                    l_ok = tg.label("siok")
                    intr = "sadd" if op_c == 96 else "ssub"
                    out.extend([
                        f"  {a0} = sub i64 {av}, 1",
                        f"  {ov} = call {{ i64, i1 }} @llvm.{intr}.with.overflow.i64(i64 {rv}, i64 {a0})",
                        f"  {res} = extractvalue {{ i64, i1 }} {ov}, 0",
                        f"  {flg} = extractvalue {{ i64, i1 }} {ov}, 1",
                        f"  br i1 {flg}, label %{gen_lbl}, label %{l_ok}, !prof !1",
                        f"{l_ok}:",
                        f"  store i64 {res}, ptr %stk.{in_depth - 2}, align 8",
                        f"  br label %{next_lbl}",
                    ])
                    return True
                if op_c == 104:
                    rraw = tg.next("smr")
                    araw = tg.next("sma")
                    ov = tg.next("smov")
                    prod = tg.next("smpr")
                    f1 = tg.next("smf1")
                    top = tg.next("smtop")
                    tp1 = tg.next("smtp1")
                    tmsk = tg.next("smmsk")
                    in61 = tg.next("smin61")
                    nf1 = tg.next("smnf1")
                    ok = tg.next("smok")
                    l_ok = tg.label("smok_b")
                    sh = tg.next("smsh")
                    smi = tg.next("smsmi")
                    out.extend([
                        f"  {rraw} = ashr i64 {rv}, 3",
                        f"  {araw} = ashr i64 {av}, 3",
                        f"  {ov} = call {{ i64, i1 }} @llvm.smul.with.overflow.i64(i64 {rraw}, i64 {araw})",
                        f"  {prod} = extractvalue {{ i64, i1 }} {ov}, 0",
                        f"  {f1} = extractvalue {{ i64, i1 }} {ov}, 1",
                        f"  {top} = lshr i64 {prod}, 60",
                        f"  {tp1} = add i64 {top}, 1",
                        f"  {tmsk} = and i64 {tp1}, 15",
                        f"  {in61} = icmp ule i64 {tmsk}, 1",
                        f"  {nf1} = xor i1 {f1}, true",
                        f"  {ok} = and i1 {in61}, {nf1}",
                        f"  br i1 {ok}, label %{l_ok}, label %{gen_lbl}, !prof !0",
                        f"{l_ok}:",
                        f"  {sh} = shl i64 {prod}, 3",
                        f"  {smi} = or i64 {sh}, 1",
                        f"  store i64 {smi}, ptr %stk.{in_depth - 2}, align 8",
                        f"  br label %{next_lbl}",
                    ])
                    return True
                if 98 <= op_c <= 103:
                    pred = {98: "slt", 99: "sgt", 100: "sle", 101: "sge", 102: "eq", 103: "ne"}[op_c]
                    c1 = tg.next("sicmp")
                    out.append(f"  {c1} = icmp {pred} i64 {rv}, {av}")
                    emit_cmp_branch_or_push_i1(out, c1, ins_cur, in_depth - 2, v_prefix)
                    return True
                if op_c == 110:
                    res = tg.next("siand")
                    out.extend([
                        f"  {res} = and i64 {rv}, {av}",
                        f"  store i64 {res}, ptr %stk.{in_depth - 2}, align 8",
                        f"  br label %{next_lbl}",
                    ])
                    return True
                if op_c == 111:
                    res = tg.next("sior")
                    out.extend([
                        f"  {res} = or i64 {rv}, {av}",
                        f"  store i64 {res}, ptr %stk.{in_depth - 2}, align 8",
                        f"  br label %{next_lbl}",
                    ])
                    return True
                if op_c == 108:
                    rraw = tg.next("bsr")
                    nraw = tg.next("bsn")
                    is_neg = tg.next("bsneg")
                    l_neg = tg.label("bsneg_b")
                    l_pos = tg.label("bspos_b")
                    l_nok = tg.label("bsnok_b")
                    l_pok = tg.label("bspok_b")
                    l_pok2 = tg.label("bspok2_b")
                    out.extend([
                        f"  {rraw} = ashr i64 {rv}, 3",
                        f"  {nraw} = ashr i64 {av}, 3",
                        f"  {is_neg} = icmp slt i64 {nraw}, 0",
                        f"  br i1 {is_neg}, label %{l_neg}, label %{l_pos}",
                        f"{l_neg}:",
                    ])
                    n_ge = tg.next("bsnge")
                    nneg = tg.next("bsnn")
                    rs = tg.next("bsrs")
                    rsh = tg.next("bsrsh")
                    rsmi = tg.next("bsrsmi")
                    out.extend([
                        f"  {n_ge} = icmp sge i64 {nraw}, -61",
                        f"  br i1 {n_ge}, label %{l_nok}, label %{gen_lbl}, !prof !0",
                        f"{l_nok}:",
                        f"  {nneg} = sub i64 0, {nraw}",
                        f"  {rs} = ashr i64 {rraw}, {nneg}",
                        f"  {rsh} = shl i64 {rs}, 3",
                        f"  {rsmi} = or i64 {rsh}, 1",
                        f"  store i64 {rsmi}, ptr %stk.{in_depth - 2}, align 8",
                        f"  br label %{next_lbl}",
                        f"{l_pos}:",
                    ])
                    n_le = tg.next("bsnle")
                    ls = tg.next("bsls")
                    lchk = tg.next("bslchk")
                    same = tg.next("bssame")
                    top = tg.next("bstop")
                    tp1 = tg.next("bstp1")
                    tmsk = tg.next("bsmsk")
                    in61 = tg.next("bsin61")
                    ok = tg.next("bsok")
                    lsh = tg.next("bslsh")
                    lsmi = tg.next("bslsmi")
                    out.extend([
                        f"  {n_le} = icmp ule i64 {nraw}, 60",
                        f"  br i1 {n_le}, label %{l_pok}, label %{gen_lbl}, !prof !0",
                        f"{l_pok}:",
                        f"  {ls} = shl i64 {rraw}, {nraw}",
                        f"  {lchk} = ashr i64 {ls}, {nraw}",
                        f"  {same} = icmp eq i64 {lchk}, {rraw}",
                        f"  {top} = lshr i64 {ls}, 60",
                        f"  {tp1} = add i64 {top}, 1",
                        f"  {tmsk} = and i64 {tp1}, 15",
                        f"  {in61} = icmp ule i64 {tmsk}, 1",
                        f"  {ok} = and i1 {same}, {in61}",
                        f"  br i1 {ok}, label %{l_pok2}, label %{gen_lbl}, !prof !0",
                        f"{l_pok2}:",
                        f"  {lsh} = shl i64 {ls}, 3",
                        f"  {lsmi} = or i64 {lsh}, 1",
                        f"  store i64 {lsmi}, ptr %stk.{in_depth - 2}, align 8",
                        f"  br label %{next_lbl}",
                    ])
                    return True

            if (
                (r_t == "SmallFloat64" and a_t in ("SmallFloat64", "SmallInteger"))
                or (r_t == "SmallInteger" and a_t == "SmallFloat64")
            ) and op_c in (96, 97, 98, 99, 100, 101, 102, 103, 104, 105):
                av = tg.next("sfa")
                rv = tg.next("sfr")
                out.append(f"  {av} = load i64, ptr %stk.{in_depth - 1}, align 8")
                out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 2}, align 8")
                if r_t == "SmallFloat64":
                    dx = emit_sfloat_decode(out, rv)
                else:
                    rk = tg.next("sfmk")
                    rko = tg.next("sfmko")
                    rkok = tg.next("sfmkok")
                    l_rok = tg.label("sfmok")
                    dx = tg.next("sfmd")
                    out.extend([
                        f"  {rk} = ashr i64 {rv}, 3",
                        f"  {rko} = add i64 {rk}, 4503599627370496",
                        f"  {rkok} = icmp ult i64 {rko}, 9007199254740992",
                        f"  br i1 {rkok}, label %{l_rok}, label %{gen_lbl}, !prof !0",
                        f"{l_rok}:",
                        f"  {dx} = sitofp i64 {rk} to double",
                    ])
                if a_t == "SmallFloat64":
                    dy = emit_sfloat_decode(out, av)
                else:
                    ak = tg.next("sfak")
                    ako = tg.next("sfako")
                    akok = tg.next("sfakok")
                    l_aok = tg.label("sfaok")
                    dy = tg.next("sfad")
                    out.extend([
                        f"  {ak} = ashr i64 {av}, 3",
                        f"  {ako} = add i64 {ak}, 4503599627370496",
                        f"  {akok} = icmp ult i64 {ako}, 9007199254740992",
                        f"  br i1 {akok}, label %{l_aok}, label %{gen_lbl}, !prof !0",
                        f"{l_aok}:",
                        f"  {dy} = sitofp i64 {ak} to double",
                    ])
                if op_c == 105:
                    nz = tg.next("sfdnz")
                    l_nz = tg.label("sfdnz_b")
                    out.extend([
                        f"  {nz} = fcmp une double {dy}, 0.0",
                        f"  br i1 {nz}, label %{l_nz}, label %{gen_lbl}, !prof !0",
                        f"{l_nz}:",
                    ])
                if 98 <= op_c <= 103:
                    fpred = {98: "olt", 99: "ogt", 100: "ole", 101: "oge", 102: "oeq", 103: "une"}[op_c]
                    fc = tg.next("sfcmp")
                    out.append(f"  {fc} = fcmp {fpred} double {dx}, {dy}")
                    emit_cmp_branch_or_push_i1(out, fc, ins_cur, in_depth - 2, v_prefix)
                    return True
                fop = {96: "fadd", 97: "fsub", 104: "fmul", 105: "fdiv"}[op_c]
                fres = tg.next("sfres")
                l_ok = tg.label("sfok")
                out.append(f"  {fres} = {fop} double {dx}, {dy}")
                enc, _, _ = emit_sfloat_encode(out, fres, l_ok, gen_lbl)
                out.extend([
                    f"  store i64 {enc}, ptr %stk.{in_depth - 2}, align 8",
                    f"  br label %{next_lbl}",
                ])
                return True

        return False

    def emit_known_send(
        ins_cur: DecodedInsn,
        in_depth: int,
        v_prefix: str,
        st_pc: Optional[Tuple[
            Optional[Tuple[str, Optional[str]]],
            List[Optional[Tuple[str, Optional[str]]]],
            List[Optional[Tuple[str, Optional[str]]]],
        ]],
        lit_idx: int,
        kind_id: int,
        na_c: int,
        cur_entry_lbl: str,
        emit_after_reload_fn,
    ) -> bool:
        """Emit M7 Layer B inline fast path for whitelisted known-selector literal sends."""
        is_spec = bool(v_prefix)
        surviving = in_depth - na_c - 1
        assert surviving >= 0, f"known send underflow at pc {ins_cur.pc} in {m['name']}"

        def s_type(idx: int) -> Optional[str]:
            if st_pc is None or idx < 0 or idx >= len(st_pc[2]):
                return None
            inf = st_pc[2][idx]
            return inf[0] if inf is not None else None

        def s_ckey(idx: int) -> Optional[str]:
            if st_pc is None or idx < 0 or idx >= len(st_pc[2]):
                return None
            inf = st_pc[2][idx]
            return inf[1] if (inf is not None and inf[1] in cached_heap_keys) else None

        r_t = s_type(in_depth - na_c - 1)
        arg_ts = [s_type(in_depth - na_c + j) for j in range(na_c)]
        if is_spec and not known_send_compatible_with_types(kind_id, r_t, arg_ts):
            return False

        next_lbl = f"{v_prefix}pc_{ins_cur.next_pc}_entry"
        fail_lbl = f"pc_{ins_cur.pc}_entry" if is_spec else tg.label("ks_slow")
        l_verify = tg.label("ks_ver")
        l_fast = tg.label("ks_fast")
        l_body = tg.label("ks_body")

        # Load literal selector once from %method.slot
        lm_v = tg.next("kslm")
        out.append(f"  {lm_v} = load i64, ptr %method.slot, align 8")
        ma = ah.oop_to_addr(out, tg, lm_v)
        sel_v = ah.ld(out, tg, "i64", ma, 16 + lit_idx * 8, 8)

        # Layer B guard: cached Oop identity in @llvmir_aot_ksel[K] -> cold verify -> aotSelFlags bit
        ks_v = tg.next("ksc")
        ks_ok = tg.next("ksok")
        kv_v = tg.next("ksv")
        kv_ok = tg.next("ksvok")
        sf_p = tg.next("kssfp")
        sf_v = tg.next("kssf")
        sf_b = tg.next("kssfb")
        sf_ok = tg.next("kssfok")
        out.extend([
            f"  {ks_v} = load i64, ptr getelementptr inbounds ([16 x i64], ptr @llvmir_aot_ksel, i64 0, i64 {kind_id}), align 8",
            f"  {ks_ok} = icmp eq i64 {sel_v}, {ks_v}",
            f"  br i1 {ks_ok}, label %{l_fast}, label %{l_verify}, !prof !0",
            f"{l_verify}:",
            f"  {kv_v} = call i32 @llvmir_aot_verify_ksel(ptr %vm, i64 {sel_v}, i32 {kind_id})",
            f"  {kv_ok} = icmp ne i32 {kv_v}, 0",
            f"  br i1 {kv_ok}, label %{l_fast}, label %{fail_lbl}, !prof !0",
            f"{l_fast}:",
            f"  {sf_p} = getelementptr inbounds i8, ptr %vm, i64 {off_aot_sel_flags}",
            f"  {sf_v} = load i32, ptr {sf_p}, align 4",
            f"  {sf_b} = and i32 {sf_v}, {1 << kind_id}",
            f"  {sf_ok} = icmp ne i32 {sf_b}, 0",
            f"  br i1 {sf_ok}, label %{l_body}, label %{fail_lbl}, !prof !0",
            f"{l_body}:",
        ])
        cur_lbl = l_body

        def emit_ns_from_hdr64(ra: str, hdr64: str, from_lbl: str) -> Tuple[str, str]:
            ns_raw = tg.next("ksns")
            is_ovf = tg.next("ksovf")
            l_ovf = tg.label("ksovf_b")
            l_join = tg.label("ksns_j")
            ns = tg.next("ksns_v")
            out.extend([
                f"  {ns_raw} = lshr i64 {hdr64}, 56",
                f"  {is_ovf} = icmp eq i64 {ns_raw}, 255",
                f"  br i1 {is_ovf}, label %{l_ovf}, label %{l_join}, !prof !1",
                f"{l_ovf}:",
            ])
            ovf_w = ah.ld(out, tg, "i64", ra, -8, 8)
            ns_ovf = tg.next("ksnso")
            out.extend([
                f"  {ns_ovf} = and i64 {ovf_w}, 72057594037927935",
                f"  br label %{l_join}",
                f"{l_join}:",
                f"  {ns} = phi i64 [ {ns_raw}, %{from_lbl} ], [ {ns_ovf}, %{l_ovf} ]",
            ])
            return ns, l_join

        def emit_check_smi(val_v: str, known_t: Optional[str]) -> str:
            nonlocal cur_lbl
            if known_t != "SmallInteger":
                t = tg.next("kssmit")
                ok = tg.next("kssmio")
                l_ok = tg.label("kssmi_ok")
                out.extend([
                    f"  {t} = and i64 {val_v}, 1",
                    f"  {ok} = icmp ne i64 {t}, 0",
                    f"  br i1 {ok}, label %{l_ok}, label %{fail_lbl}, !prof !0",
                    f"{l_ok}:",
                ])
                cur_lbl = l_ok
            return cur_lbl

        if kind_id == 0:  # byteAt: (1 arg)
            r_ck = s_ckey(in_depth - 2)
            ix_t = arg_ts[0]
            ixv = tg.next("ksix")
            rv = tg.next("ksr")
            out.append(f"  {ixv} = load i64, ptr %stk.{in_depth - 1}, align 8")
            out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 2}, align 8")
            emit_check_smi(ixv, ix_t)
            ixn = tg.next("ksixn")
            idx = tg.next("ksidx")
            out.extend([
                f"  {ixn} = ashr i64 {ixv}, 3",
                f"  {idx} = sub i64 {ixn}, 1",
            ])
            if r_t in ("ByteString", "ByteArray"):
                ra = ah.oop_to_addr(out, tg, rv)
                if r_ck is not None:
                    len_v = tg.next("kscl")
                    out.append(f"  {len_v} = load i64, ptr %slen.{r_ck}, align 8")
                else:
                    len_v, _, cur_lbl = emit_spur_len(out, ra, r_t, cur_lbl)
            else:
                rt = tg.next("ksrt")
                rptr = tg.next("ksrp")
                l_ptr = tg.label("ksptr")
                out.extend([
                    f"  {rt} = and i64 {rv}, 7",
                    f"  {rptr} = icmp eq i64 {rt}, 0",
                    f"  br i1 {rptr}, label %{l_ptr}, label %{fail_lbl}, !prof !0",
                    f"{l_ptr}:",
                ])
                cur_lbl = l_ptr
                ra = ah.oop_to_addr(out, tg, rv)
                hdr64 = ah.ld(out, tg, "i64", ra, 0, 8)
                hdr32 = tg.next("ksh32")
                ci = tg.next("ksci")
                bstr_ci = emit_load_vm(out, "i32", off_bstr_ci)
                barr_ci = emit_load_vm(out, "i32", off_barr_ci)
                m_bs = tg.next("ksmbs")
                m_ba = tg.next("ksmba")
                cls_ok = tg.next("kscok")
                l_cls = tg.label("kscls")
                out.extend([
                    f"  {hdr32} = trunc i64 {hdr64} to i32",
                    f"  {ci} = and i32 {hdr32}, 4194303",
                    f"  {m_bs} = icmp eq i32 {ci}, {bstr_ci}",
                    f"  {m_ba} = icmp eq i32 {ci}, {barr_ci}",
                    f"  {cls_ok} = or i1 {m_bs}, {m_ba}",
                    f"  br i1 {cls_ok}, label %{l_cls}, label %{fail_lbl}, !prof !0",
                    f"{l_cls}:",
                ])
                cur_lbl = l_cls
                ns, cur_lbl = emit_ns_from_hdr64(ra, hdr64, cur_lbl)
                ns8 = tg.next("ksns8")
                fsh = tg.next("ksfsh")
                odd = tg.next("ksodd")
                len_v = tg.next("ksbl")
                out.extend([
                    f"  {ns8} = shl i64 {ns}, 3",
                    f"  {fsh} = lshr i64 {hdr64}, 24",
                    f"  {odd} = and i64 {fsh}, 7",
                    f"  {len_v} = sub i64 {ns8}, {odd}",
                ])
            inb = tg.next("ksinb")
            l_ld = tg.label("ksld")
            out.extend([
                f"  {inb} = icmp ult i64 {idx}, {len_v}",
                f"  br i1 {inb}, label %{l_ld}, label %{fail_lbl}, !prof !0",
                f"{l_ld}:",
            ])
            ep = ah.add_i64(out, tg, ra, idx)
            b8 = ah.ld(out, tg, "i8", ep, 8, 1)
            b64 = tg.next("ksb64")
            bsh = tg.next("ksbsh")
            res = tg.next("ksres")
            out.extend([
                f"  {b64} = zext i8 {b8} to i64",
                f"  {bsh} = shl nuw nsw i64 {b64}, 3",
                f"  {res} = or i64 {bsh}, 1",
                f"  store i64 {res}, ptr %stk.{surviving}, align 8",
                f"  br label %{next_lbl}",
            ])

        elif kind_id == 3:  # byteAt:put: (2 args)
            r_ck = s_ckey(in_depth - 3)
            ix_t = arg_ts[0]
            v_t = arg_ts[1]
            vv = tg.next("ksv")
            ixv = tg.next("ksix")
            rv = tg.next("ksr")
            out.append(f"  {vv} = load i64, ptr %stk.{in_depth - 1}, align 8")
            out.append(f"  {ixv} = load i64, ptr %stk.{in_depth - 2}, align 8")
            out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 3}, align 8")
            emit_check_smi(ixv, ix_t)
            emit_check_smi(vv, v_t)
            vn = tg.next("ksvn")
            vok = tg.next("ksvok")
            l_vok = tg.label("ksv_ok")
            out.extend([
                f"  {vn} = ashr i64 {vv}, 3",
                f"  {vok} = icmp ult i64 {vn}, 256",
                f"  br i1 {vok}, label %{l_vok}, label %{fail_lbl}, !prof !0",
                f"{l_vok}:",
            ])
            cur_lbl = l_vok
            if r_t in ("ByteString", "ByteArray"):
                ra = ah.oop_to_addr(out, tg, rv)
                if r_ck is not None:
                    len_v = tg.next("kscl")
                    hdr32 = tg.next("ksch")
                    out.append(f"  {len_v} = load i64, ptr %slen.{r_ck}, align 8")
                    out.append(f"  {hdr32} = load i32, ptr %shdr.{r_ck}, align 4")
                else:
                    len_v, hdr64, cur_lbl = emit_spur_len(out, ra, r_t, cur_lbl)
                    hdr32 = tg.next("ksh32")
                    out.append(f"  {hdr32} = trunc i64 {hdr64} to i32")
            else:
                rt = tg.next("ksrt")
                rptr = tg.next("ksrp")
                l_ptr = tg.label("ksptr")
                out.extend([
                    f"  {rt} = and i64 {rv}, 7",
                    f"  {rptr} = icmp eq i64 {rt}, 0",
                    f"  br i1 {rptr}, label %{l_ptr}, label %{fail_lbl}, !prof !0",
                    f"{l_ptr}:",
                ])
                cur_lbl = l_ptr
                ra = ah.oop_to_addr(out, tg, rv)
                hdr64 = ah.ld(out, tg, "i64", ra, 0, 8)
                hdr32 = tg.next("ksh32")
                ci = tg.next("ksci")
                bstr_ci = emit_load_vm(out, "i32", off_bstr_ci)
                barr_ci = emit_load_vm(out, "i32", off_barr_ci)
                m_bs = tg.next("ksmbs")
                m_ba = tg.next("ksmba")
                cls_ok = tg.next("kscok")
                l_cls = tg.label("kscls")
                out.extend([
                    f"  {hdr32} = trunc i64 {hdr64} to i32",
                    f"  {ci} = and i32 {hdr32}, 4194303",
                    f"  {m_bs} = icmp eq i32 {ci}, {bstr_ci}",
                    f"  {m_ba} = icmp eq i32 {ci}, {barr_ci}",
                    f"  {cls_ok} = or i1 {m_bs}, {m_ba}",
                    f"  br i1 {cls_ok}, label %{l_cls}, label %{fail_lbl}, !prof !0",
                    f"{l_cls}:",
                ])
                cur_lbl = l_cls
                ns, cur_lbl = emit_ns_from_hdr64(ra, hdr64, cur_lbl)
                ns8 = tg.next("ksns8")
                fsh = tg.next("ksfsh")
                odd = tg.next("ksodd")
                len_v = tg.next("ksbl")
                out.extend([
                    f"  {ns8} = shl i64 {ns}, 3",
                    f"  {fsh} = lshr i64 {hdr64}, 24",
                    f"  {odd} = and i64 {fsh}, 7",
                    f"  {len_v} = sub i64 {ns8}, {odd}",
                ])
            imm = tg.next("ksimm")
            mut = tg.next("ksmut")
            ixn = tg.next("ksixn")
            idx = tg.next("ksidx")
            inb = tg.next("ksinb")
            ok_st = tg.next("ksokst")
            l_st = tg.label("ksst")
            vb = tg.next("ksvb")
            out.extend([
                f"  {imm} = and i32 {hdr32}, 8388608",
                f"  {mut} = icmp eq i32 {imm}, 0",
                f"  {ixn} = ashr i64 {ixv}, 3",
                f"  {idx} = sub i64 {ixn}, 1",
                f"  {inb} = icmp ult i64 {idx}, {len_v}",
                f"  {ok_st} = and i1 {mut}, {inb}",
                f"  br i1 {ok_st}, label %{l_st}, label %{fail_lbl}, !prof !0",
                f"{l_st}:",
                f"  {vb} = trunc i64 {vn} to i8",
            ])
            ep = ah.add_i64(out, tg, ra, idx)
            ah.st(out, tg, "i8", vb, ep, 8, 1)
            out.extend([
                f"  store i64 {vv}, ptr %stk.{surviving}, align 8",
                f"  br label %{next_lbl}",
            ])

        elif kind_id == 1:  # basicAt: (1 arg)
            r_ck = s_ckey(in_depth - 2)
            ix_t = arg_ts[0]
            ixv = tg.next("ksix")
            rv = tg.next("ksr")
            out.append(f"  {ixv} = load i64, ptr %stk.{in_depth - 1}, align 8")
            out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 2}, align 8")
            emit_check_smi(ixv, ix_t)
            ixn = tg.next("ksixn")
            idx = tg.next("ksidx")
            out.extend([
                f"  {ixn} = ashr i64 {ixv}, 3",
                f"  {idx} = sub i64 {ixn}, 1",
            ])
            if r_t in ("ByteString", "ByteArray", "WordArray", "Array"):
                ra = ah.oop_to_addr(out, tg, rv)
                if r_ck is not None:
                    len_v = tg.next("kscl")
                    out.append(f"  {len_v} = load i64, ptr %slen.{r_ck}, align 8")
                else:
                    len_v, _, cur_lbl = emit_spur_len(out, ra, r_t, cur_lbl)
                inb = tg.next("ksinb")
                l_ld = tg.label("ksld")
                out.extend([
                    f"  {inb} = icmp ult i64 {idx}, {len_v}",
                    f"  br i1 {inb}, label %{l_ld}, label %{fail_lbl}, !prof !0",
                    f"{l_ld}:",
                ])
                if r_t == "Array":
                    bo = tg.next("ksbo")
                    out.append(f"  {bo} = shl i64 {idx}, 3")
                    ep = ah.add_i64(out, tg, ra, bo)
                    res = ah.ld(out, tg, "i64", ep, 8, 8)
                elif r_t == "WordArray":
                    bo = tg.next("ksbo")
                    out.append(f"  {bo} = shl i64 {idx}, 2")
                    ep = ah.add_i64(out, tg, ra, bo)
                    w32 = ah.ld(out, tg, "i32", ep, 8, 4)
                    w64 = tg.next("ksw64")
                    wsh = tg.next("kswsh")
                    res = tg.next("ksres")
                    out.extend([
                        f"  {w64} = zext i32 {w32} to i64",
                        f"  {wsh} = shl nuw nsw i64 {w64}, 3",
                        f"  {res} = or i64 {wsh}, 1",
                    ])
                else:  # ByteString / ByteArray (basicAt: always returns SmallInteger 0..255!)
                    ep = ah.add_i64(out, tg, ra, idx)
                    b8 = ah.ld(out, tg, "i8", ep, 8, 1)
                    b64 = tg.next("ksb64")
                    bsh = tg.next("ksbsh")
                    res = tg.next("ksres")
                    out.extend([
                        f"  {b64} = zext i8 {b8} to i64",
                        f"  {bsh} = shl nuw nsw i64 {b64}, 3",
                        f"  {res} = or i64 {bsh}, 1",
                    ])
                out.extend([
                    f"  store i64 {res}, ptr %stk.{surviving}, align 8",
                    f"  br label %{next_lbl}",
                ])
            else:
                rt = tg.next("ksrt")
                rptr = tg.next("ksrp")
                l_ptr = tg.label("ksptr")
                out.extend([
                    f"  {rt} = and i64 {rv}, 7",
                    f"  {rptr} = icmp eq i64 {rt}, 0",
                    f"  br i1 {rptr}, label %{l_ptr}, label %{fail_lbl}, !prof !0",
                    f"{l_ptr}:",
                ])
                cur_lbl = l_ptr
                ra = ah.oop_to_addr(out, tg, rv)
                hdr64 = ah.ld(out, tg, "i64", ra, 0, 8)
                hdr32 = tg.next("ksh32")
                ci = tg.next("ksci")
                out.extend([
                    f"  {hdr32} = trunc i64 {hdr64} to i32",
                    f"  {ci} = and i32 {hdr32}, 4194303",
                ])
                ns, cur_lbl = emit_ns_from_hdr64(ra, hdr64, cur_lbl)
                arr_ci = emit_load_vm(out, "i32", off_arr_ci)
                is_arr = tg.next("ksia")
                l_arr = tg.label("ks_arr")
                l_arr_ld = tg.label("ks_arr_ld")
                l_chkb = tg.label("ks_chkb")
                out.extend([
                    f"  {is_arr} = icmp eq i32 {ci}, {arr_ci}",
                    f"  br i1 {is_arr}, label %{l_arr}, label %{l_chkb}",
                    f"{l_arr}:",
                ])
                ainb = tg.next("ksainb")
                out.extend([
                    f"  {ainb} = icmp ult i64 {idx}, {ns}",
                    f"  br i1 {ainb}, label %{l_arr_ld}, label %{fail_lbl}, !prof !0",
                    f"{l_arr_ld}:",
                ])
                abo = tg.next("ksabo")
                out.append(f"  {abo} = shl i64 {idx}, 3")
                aep = ah.add_i64(out, tg, ra, abo)
                av = ah.ld(out, tg, "i64", aep, 8, 8)
                out.extend([
                    f"  store i64 {av}, ptr %stk.{surviving}, align 8",
                    f"  br label %{next_lbl}",
                    f"{l_chkb}:",
                ])
                bstr_ci = emit_load_vm(out, "i32", off_bstr_ci)
                barr_ci = emit_load_vm(out, "i32", off_barr_ci)
                m_bs = tg.next("ksmbs")
                m_ba = tg.next("ksmba")
                is_b = tg.next("ksib")
                l_byt = tg.label("ks_byt")
                l_byt_ld = tg.label("ks_byt_ld")
                l_chkw = tg.label("ks_chkw")
                out.extend([
                    f"  {m_bs} = icmp eq i32 {ci}, {bstr_ci}",
                    f"  {m_ba} = icmp eq i32 {ci}, {barr_ci}",
                    f"  {is_b} = or i1 {m_bs}, {m_ba}",
                    f"  br i1 {is_b}, label %{l_byt}, label %{l_chkw}",
                    f"{l_byt}:",
                ])
                ns8 = tg.next("ksns8")
                fsh = tg.next("ksfsh")
                odd = tg.next("ksodd")
                blen = tg.next("ksbl")
                binb = tg.next("ksbinb")
                out.extend([
                    f"  {ns8} = shl i64 {ns}, 3",
                    f"  {fsh} = lshr i64 {hdr64}, 24",
                    f"  {odd} = and i64 {fsh}, 7",
                    f"  {blen} = sub i64 {ns8}, {odd}",
                    f"  {binb} = icmp ult i64 {idx}, {blen}",
                    f"  br i1 {binb}, label %{l_byt_ld}, label %{fail_lbl}, !prof !0",
                    f"{l_byt_ld}:",
                ])
                bep = ah.add_i64(out, tg, ra, idx)
                b8 = ah.ld(out, tg, "i8", bep, 8, 1)
                b64 = tg.next("ksb64")
                bsh = tg.next("ksbsh")
                bv = tg.next("ksbv")
                out.extend([
                    f"  {b64} = zext i8 {b8} to i64",
                    f"  {bsh} = shl nuw nsw i64 {b64}, 3",
                    f"  {bv} = or i64 {bsh}, 1",
                    f"  store i64 {bv}, ptr %stk.{surviving}, align 8",
                    f"  br label %{next_lbl}",
                    f"{l_chkw}:",
                ])
                word_ci = emit_load_vm(out, "i32", off_word_ci)
                is_w = tg.next("ksiw")
                l_wrd = tg.label("ks_wrd")
                l_wrd_ld = tg.label("ks_wrd_ld")
                out.extend([
                    f"  {is_w} = icmp eq i32 {ci}, {word_ci}",
                    f"  br i1 {is_w}, label %{l_wrd}, label %{fail_lbl}",
                    f"{l_wrd}:",
                ])
                ns2 = tg.next("ksns2")
                wfsh = tg.next("kswfsh")
                wodd = tg.next("kswodd")
                wlen = tg.next("kswl")
                winb = tg.next("kswinb")
                out.extend([
                    f"  {ns2} = shl i64 {ns}, 1",
                    f"  {wfsh} = lshr i64 {hdr64}, 24",
                    f"  {wodd} = and i64 {wfsh}, 1",
                    f"  {wlen} = sub i64 {ns2}, {wodd}",
                    f"  {winb} = icmp ult i64 {idx}, {wlen}",
                    f"  br i1 {winb}, label %{l_wrd_ld}, label %{fail_lbl}, !prof !0",
                    f"{l_wrd_ld}:",
                ])
                wbo = tg.next("kswbo")
                out.append(f"  {wbo} = shl i64 {idx}, 2")
                wep = ah.add_i64(out, tg, ra, wbo)
                w32 = ah.ld(out, tg, "i32", wep, 8, 4)
                w64 = tg.next("ksw64")
                wsh = tg.next("kswsh")
                wv = tg.next("kswv")
                out.extend([
                    f"  {w64} = zext i32 {w32} to i64",
                    f"  {wsh} = shl nuw nsw i64 {w64}, 3",
                    f"  {wv} = or i64 {wsh}, 1",
                    f"  store i64 {wv}, ptr %stk.{surviving}, align 8",
                    f"  br label %{next_lbl}",
                ])

        elif kind_id == 2:  # basicAt:put: (2 args)
            r_ck = s_ckey(in_depth - 3)
            ix_t = arg_ts[0]
            v_t = arg_ts[1]
            vv = tg.next("ksv")
            ixv = tg.next("ksix")
            rv = tg.next("ksr")
            out.append(f"  {vv} = load i64, ptr %stk.{in_depth - 1}, align 8")
            out.append(f"  {ixv} = load i64, ptr %stk.{in_depth - 2}, align 8")
            out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 3}, align 8")
            emit_check_smi(ixv, ix_t)
            ixn = tg.next("ksixn")
            idx = tg.next("ksidx")
            out.extend([
                f"  {ixn} = ashr i64 {ixv}, 3",
                f"  {idx} = sub i64 {ixn}, 1",
            ])
            if r_t in ("ByteString", "ByteArray", "WordArray", "Array"):
                ra = ah.oop_to_addr(out, tg, rv)
                if r_ck is not None:
                    len_v = tg.next("kscl")
                    hdr32 = tg.next("ksch")
                    out.append(f"  {len_v} = load i64, ptr %slen.{r_ck}, align 8")
                    out.append(f"  {hdr32} = load i32, ptr %shdr.{r_ck}, align 4")
                else:
                    len_v, hdr64, cur_lbl = emit_spur_len(out, ra, r_t, cur_lbl)
                    hdr32 = tg.next("ksh32")
                    out.append(f"  {hdr32} = trunc i64 {hdr64} to i32")
                imm = tg.next("ksimm")
                mut = tg.next("ksmut")
                inb = tg.next("ksinb")
                ok0 = tg.next("ksok0")
                l_ok0 = tg.label("ks_ok0")
                out.extend([
                    f"  {imm} = and i32 {hdr32}, 8388608",
                    f"  {mut} = icmp eq i32 {imm}, 0",
                    f"  {inb} = icmp ult i64 {idx}, {len_v}",
                    f"  {ok0} = and i1 {mut}, {inb}",
                    f"  br i1 {ok0}, label %{l_ok0}, label %{fail_lbl}, !prof !0",
                    f"{l_ok0}:",
                ])
                cur_lbl = l_ok0
                if r_t == "Array":
                    if v_t in ("SmallInteger", "SmallFloat64"):
                        pstart = emit_load_vm(out, "i64", OFF_PERM_START)
                        rperm = tg.next("kspm")
                        l_st = tg.label("ksst")
                        out.extend([
                            f"  {rperm} = icmp uge i64 {rv}, {pstart}",
                            f"  br i1 {rperm}, label %{fail_lbl}, label %{l_st}, !prof !1",
                            f"{l_st}:",
                        ])
                    else:
                        wb_res, cur_lbl = emit_needs_write_barrier(out, rv, hdr32, vv, cur_lbl)
                        wb_nz = tg.next("kswbnz")
                        l_st = tg.label("ksst")
                        out.extend([
                            f"  {wb_nz} = icmp ne i32 {wb_res}, 0",
                            f"  br i1 {wb_nz}, label %{fail_lbl}, label %{l_st}, !prof !1",
                            f"{l_st}:",
                        ])
                    bo = tg.next("ksbo")
                    out.append(f"  {bo} = shl i64 {idx}, 3")
                    ep = ah.add_i64(out, tg, ra, bo)
                    ah.st(out, tg, "i64", vv, ep, 8, 8)
                elif r_t == "WordArray":
                    emit_check_smi(vv, v_t)
                    vn = tg.next("ksvn")
                    vok = tg.next("ksvok")
                    l_st = tg.label("ksst")
                    vw = tg.next("ksvw")
                    out.extend([
                        f"  {vn} = ashr i64 {vv}, 3",
                        f"  {vok} = icmp ule i64 {vn}, 4294967295",
                        f"  br i1 {vok}, label %{l_st}, label %{fail_lbl}, !prof !0",
                        f"{l_st}:",
                        f"  {vw} = trunc i64 {vn} to i32",
                    ])
                    bo = tg.next("ksbo")
                    out.append(f"  {bo} = shl i64 {idx}, 2")
                    ep = ah.add_i64(out, tg, ra, bo)
                    ah.st(out, tg, "i32", vw, ep, 8, 4)
                else:  # ByteString / ByteArray (basicAt:put: takes SmallInteger 0..255!)
                    emit_check_smi(vv, v_t)
                    vn = tg.next("ksvn")
                    vok = tg.next("ksvok")
                    l_st = tg.label("ksst")
                    vb = tg.next("ksvb")
                    out.extend([
                        f"  {vn} = ashr i64 {vv}, 3",
                        f"  {vok} = icmp ult i64 {vn}, 256",
                        f"  br i1 {vok}, label %{l_st}, label %{fail_lbl}, !prof !0",
                        f"{l_st}:",
                        f"  {vb} = trunc i64 {vn} to i8",
                    ])
                    ep = ah.add_i64(out, tg, ra, idx)
                    ah.st(out, tg, "i8", vb, ep, 8, 1)
                out.extend([
                    f"  store i64 {vv}, ptr %stk.{surviving}, align 8",
                    f"  br label %{next_lbl}",
                ])
            else:
                rt = tg.next("ksrt")
                rptr = tg.next("ksrp")
                l_ptr = tg.label("ksptr")
                out.extend([
                    f"  {rt} = and i64 {rv}, 7",
                    f"  {rptr} = icmp eq i64 {rt}, 0",
                    f"  br i1 {rptr}, label %{l_ptr}, label %{fail_lbl}, !prof !0",
                    f"{l_ptr}:",
                ])
                cur_lbl = l_ptr
                ra = ah.oop_to_addr(out, tg, rv)
                hdr64 = ah.ld(out, tg, "i64", ra, 0, 8)
                hdr32 = tg.next("ksh32")
                imm = tg.next("ksimm")
                mut = tg.next("ksmut")
                l_mut = tg.label("ksmut_b")
                out.extend([
                    f"  {hdr32} = trunc i64 {hdr64} to i32",
                    f"  {imm} = and i32 {hdr32}, 8388608",
                    f"  {mut} = icmp eq i32 {imm}, 0",
                    f"  br i1 {mut}, label %{l_mut}, label %{fail_lbl}, !prof !0",
                    f"{l_mut}:",
                ])
                cur_lbl = l_mut
                ci = tg.next("ksci")
                out.append(f"  {ci} = and i32 {hdr32}, 4194303")
                ns, cur_lbl = emit_ns_from_hdr64(ra, hdr64, cur_lbl)
                arr_ci = emit_load_vm(out, "i32", off_arr_ci)
                is_arr = tg.next("ksia")
                l_arr = tg.label("ks_arr")
                l_arr_wb = tg.label("ks_arr_wb")
                l_arr_st = tg.label("ks_arr_st")
                l_chkb = tg.label("ks_chkb")
                out.extend([
                    f"  {is_arr} = icmp eq i32 {ci}, {arr_ci}",
                    f"  br i1 {is_arr}, label %{l_arr}, label %{l_chkb}",
                    f"{l_arr}:",
                ])
                ainb = tg.next("ksainb")
                out.extend([
                    f"  {ainb} = icmp ult i64 {idx}, {ns}",
                    f"  br i1 {ainb}, label %{l_arr_wb}, label %{fail_lbl}, !prof !0",
                    f"{l_arr_wb}:",
                ])
                wb_res, _ = emit_needs_write_barrier(out, rv, hdr32, vv, l_arr_wb)
                wb_nz = tg.next("kswbnz")
                out.extend([
                    f"  {wb_nz} = icmp ne i32 {wb_res}, 0",
                    f"  br i1 {wb_nz}, label %{fail_lbl}, label %{l_arr_st}, !prof !1",
                    f"{l_arr_st}:",
                ])
                abo = tg.next("ksabo")
                out.append(f"  {abo} = shl i64 {idx}, 3")
                aep = ah.add_i64(out, tg, ra, abo)
                ah.st(out, tg, "i64", vv, aep, 8, 8)
                out.extend([
                    f"  store i64 {vv}, ptr %stk.{surviving}, align 8",
                    f"  br label %{next_lbl}",
                    f"{l_chkb}:",
                ])
                bstr_ci = emit_load_vm(out, "i32", off_bstr_ci)
                barr_ci = emit_load_vm(out, "i32", off_barr_ci)
                m_bs = tg.next("ksmbs")
                m_ba = tg.next("ksmba")
                is_b = tg.next("ksib")
                l_byt = tg.label("ks_byt")
                l_byt_st = tg.label("ks_byt_st")
                l_chkw = tg.label("ks_chkw")
                out.extend([
                    f"  {m_bs} = icmp eq i32 {ci}, {bstr_ci}",
                    f"  {m_ba} = icmp eq i32 {ci}, {barr_ci}",
                    f"  {is_b} = or i1 {m_bs}, {m_ba}",
                    f"  br i1 {is_b}, label %{l_byt}, label %{l_chkw}",
                    f"{l_byt}:",
                ])
                bvt = tg.next("ksbvt")
                bvs = tg.next("ksbvs")
                bvn = tg.next("ksbvn")
                bvok = tg.next("ksbvok")
                ns8 = tg.next("ksns8")
                fsh = tg.next("ksfsh")
                odd = tg.next("ksodd")
                blen = tg.next("ksbl")
                binb = tg.next("ksbinb")
                bok1 = tg.next("ksbok1")
                bok = tg.next("ksbok")
                vb = tg.next("ksvb")
                out.extend([
                    f"  {bvt} = and i64 {vv}, 1",
                    f"  {bvs} = icmp ne i64 {bvt}, 0",
                    f"  {bvn} = ashr i64 {vv}, 3",
                    f"  {bvok} = icmp ult i64 {bvn}, 256",
                    f"  {ns8} = shl i64 {ns}, 3",
                    f"  {fsh} = lshr i64 {hdr64}, 24",
                    f"  {odd} = and i64 {fsh}, 7",
                    f"  {blen} = sub i64 {ns8}, {odd}",
                    f"  {binb} = icmp ult i64 {idx}, {blen}",
                    f"  {bok1} = and i1 {bvs}, {bvok}",
                    f"  {bok} = and i1 {bok1}, {binb}",
                    f"  br i1 {bok}, label %{l_byt_st}, label %{fail_lbl}, !prof !0",
                    f"{l_byt_st}:",
                    f"  {vb} = trunc i64 {bvn} to i8",
                ])
                bep = ah.add_i64(out, tg, ra, idx)
                ah.st(out, tg, "i8", vb, bep, 8, 1)
                out.extend([
                    f"  store i64 {vv}, ptr %stk.{surviving}, align 8",
                    f"  br label %{next_lbl}",
                    f"{l_chkw}:",
                ])
                word_ci = emit_load_vm(out, "i32", off_word_ci)
                is_w = tg.next("ksiw")
                l_wrd = tg.label("ks_wrd")
                l_wrd_st = tg.label("ks_wrd_st")
                out.extend([
                    f"  {is_w} = icmp eq i32 {ci}, {word_ci}",
                    f"  br i1 {is_w}, label %{l_wrd}, label %{fail_lbl}",
                    f"{l_wrd}:",
                ])
                wvt = tg.next("kswvt")
                wvs = tg.next("kswvs")
                wvn = tg.next("kswvn")
                wvok = tg.next("kswvok")
                ns2 = tg.next("ksns2")
                wfsh = tg.next("kswfsh")
                wodd = tg.next("kswodd")
                wlen = tg.next("kswl")
                winb = tg.next("kswinb")
                wok1 = tg.next("kswok1")
                wok = tg.next("kswok")
                vw = tg.next("ksvw")
                wbo = tg.next("kswbo")
                out.extend([
                    f"  {wvt} = and i64 {vv}, 1",
                    f"  {wvs} = icmp ne i64 {wvt}, 0",
                    f"  {wvn} = ashr i64 {vv}, 3",
                    f"  {wvok} = icmp ule i64 {wvn}, 4294967295",
                    f"  {ns2} = shl i64 {ns}, 1",
                    f"  {wfsh} = lshr i64 {hdr64}, 24",
                    f"  {wodd} = and i64 {wfsh}, 1",
                    f"  {wlen} = sub i64 {ns2}, {wodd}",
                    f"  {winb} = icmp ult i64 {idx}, {wlen}",
                    f"  {wok1} = and i1 {wvs}, {wvok}",
                    f"  {wok} = and i1 {wok1}, {winb}",
                    f"  br i1 {wok}, label %{l_wrd_st}, label %{fail_lbl}, !prof !0",
                    f"{l_wrd_st}:",
                    f"  {vw} = trunc i64 {wvn} to i32",
                    f"  {wbo} = shl i64 {idx}, 2",
                ])
                wep = ah.add_i64(out, tg, ra, wbo)
                ah.st(out, tg, "i32", vw, wep, 8, 4)
                out.extend([
                    f"  store i64 {vv}, ptr %stk.{surviving}, align 8",
                    f"  br label %{next_lbl}",
                ])

        elif kind_id == 4:  # bitXor: (1 arg)
            a_t = arg_ts[0]
            av = tg.next("ksa")
            rv = tg.next("ksr")
            out.append(f"  {av} = load i64, ptr %stk.{in_depth - 1}, align 8")
            out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 2}, align 8")
            if r_t != "SmallInteger" and a_t != "SmallInteger":
                b0 = tg.next("ksb0")
                bt = tg.next("ksbt")
                bok = tg.next("ksbok")
                l_ok = tg.label("ksbx_ok")
                out.extend([
                    f"  {b0} = and i64 {rv}, {av}",
                    f"  {bt} = and i64 {b0}, 1",
                    f"  {bok} = icmp ne i64 {bt}, 0",
                    f"  br i1 {bok}, label %{l_ok}, label %{fail_lbl}, !prof !0",
                    f"{l_ok}:",
                ])
            elif r_t != "SmallInteger":
                emit_check_smi(rv, r_t)
            elif a_t != "SmallInteger":
                emit_check_smi(av, a_t)
            xv = tg.next("ksx")
            res = tg.next("ksres")
            out.extend([
                f"  {xv} = xor i64 {rv}, {av}",
                f"  {res} = or i64 {xv}, 1",
                f"  store i64 {res}, ptr %stk.{surviving}, align 8",
                f"  br label %{next_lbl}",
            ])

        elif kind_id in (5, 6):  # min: (5), max: (6) (1 arg)
            a_t = arg_ts[0]
            av = tg.next("ksa")
            rv = tg.next("ksr")
            out.append(f"  {av} = load i64, ptr %stk.{in_depth - 1}, align 8")
            out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 2}, align 8")
            ipred = "slt" if kind_id == 5 else "sgt"
            fpred = "olt" if kind_id == 5 else "ogt"
            if r_t == "SmallInteger" or a_t == "SmallInteger":
                if r_t != "SmallInteger":
                    emit_check_smi(rv, r_t)
                if a_t != "SmallInteger":
                    emit_check_smi(av, a_t)
                cmp = tg.next("kscmp")
                res = tg.next("ksres")
                out.extend([
                    f"  {cmp} = icmp {ipred} i64 {rv}, {av}",
                    f"  {res} = select i1 {cmp}, i64 {rv}, i64 {av}",
                    f"  store i64 {res}, ptr %stk.{surviving}, align 8",
                    f"  br label %{next_lbl}",
                ])
            elif r_t == "SmallFloat64" or a_t == "SmallFloat64":
                if r_t != "SmallFloat64":
                    rt = tg.next("ksrt")
                    rok = tg.next("ksrok")
                    l_rok = tg.label("kssf_r")
                    out.extend([
                        f"  {rt} = and i64 {rv}, 7",
                        f"  {rok} = icmp eq i64 {rt}, 4",
                        f"  br i1 {rok}, label %{l_rok}, label %{fail_lbl}, !prof !0",
                        f"{l_rok}:",
                    ])
                if a_t != "SmallFloat64":
                    at = tg.next("ksat")
                    aok = tg.next("ksaok")
                    l_aok = tg.label("kssf_a")
                    out.extend([
                        f"  {at} = and i64 {av}, 7",
                        f"  {aok} = icmp eq i64 {at}, 4",
                        f"  br i1 {aok}, label %{l_aok}, label %{fail_lbl}, !prof !0",
                        f"{l_aok}:",
                    ])
                dr = emit_sfloat_decode(out, rv)
                da = emit_sfloat_decode(out, av)
                fcmp = tg.next("ksfcmp")
                res = tg.next("ksres")
                out.extend([
                    f"  {fcmp} = fcmp {fpred} double {dr}, {da}",
                    f"  {res} = select i1 {fcmp}, i64 {rv}, i64 {av}",
                    f"  store i64 {res}, ptr %stk.{surviving}, align 8",
                    f"  br label %{next_lbl}",
                ])
            else:
                b0 = tg.next("ksb0")
                bt = tg.next("ksbt")
                is_smi = tg.next("ksismi")
                l_smi = tg.label("ks_smi")
                l_chksf = tg.label("ks_chksf")
                l_sf = tg.label("ks_sf")
                out.extend([
                    f"  {b0} = and i64 {rv}, {av}",
                    f"  {bt} = and i64 {b0}, 1",
                    f"  {is_smi} = icmp ne i64 {bt}, 0",
                    f"  br i1 {is_smi}, label %{l_smi}, label %{l_chksf}",
                    f"{l_smi}:",
                ])
                icmp_v = tg.next("kscmp")
                ires = tg.next("ksires")
                out.extend([
                    f"  {icmp_v} = icmp {ipred} i64 {rv}, {av}",
                    f"  {ires} = select i1 {icmp_v}, i64 {rv}, i64 {av}",
                    f"  store i64 {ires}, ptr %stk.{surviving}, align 8",
                    f"  br label %{next_lbl}",
                    f"{l_chksf}:",
                ])
                rt = tg.next("ksrt")
                at = tg.next("ksat")
                rsf = tg.next("ksrsf")
                asf = tg.next("ksasf")
                both_sf = tg.next("ksbsf")
                out.extend([
                    f"  {rt} = and i64 {rv}, 7",
                    f"  {at} = and i64 {av}, 7",
                    f"  {rsf} = icmp eq i64 {rt}, 4",
                    f"  {asf} = icmp eq i64 {at}, 4",
                    f"  {both_sf} = and i1 {rsf}, {asf}",
                    f"  br i1 {both_sf}, label %{l_sf}, label %{fail_lbl}, !prof !0",
                    f"{l_sf}:",
                ])
                dr = emit_sfloat_decode(out, rv)
                da = emit_sfloat_decode(out, av)
                fcmp = tg.next("ksfcmp")
                fres = tg.next("ksfres")
                out.extend([
                    f"  {fcmp} = fcmp {fpred} double {dr}, {da}",
                    f"  {fres} = select i1 {fcmp}, i64 {rv}, i64 {av}",
                    f"  store i64 {fres}, ptr %stk.{surviving}, align 8",
                    f"  br label %{next_lbl}",
                ])

        elif kind_id == 7:  # between:and: (2 args)
            lo_t, hi_t = arg_ts[0], arg_ts[1]
            hiv = tg.next("kshi")
            lov = tg.next("kslo")
            rv = tg.next("ksr")
            out.append(f"  {hiv} = load i64, ptr %stk.{in_depth - 1}, align 8")
            out.append(f"  {lov} = load i64, ptr %stk.{in_depth - 2}, align 8")
            out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 3}, align 8")
            untyped = [v for v, t in ((rv, r_t), (lov, lo_t), (hiv, hi_t)) if t != "SmallInteger"]
            if untyped:
                acc = untyped[0]
                for u in untyped[1:]:
                    nx = tg.next("ksand")
                    out.append(f"  {nx} = and i64 {acc}, {u}")
                    acc = nx
                bt = tg.next("ksbt")
                bok = tg.next("ksbok")
                l_ok = tg.label("ksbw_ok")
                out.extend([
                    f"  {bt} = and i64 {acc}, 1",
                    f"  {bok} = icmp ne i64 {bt}, 0",
                    f"  br i1 {bok}, label %{l_ok}, label %{fail_lbl}, !prof !0",
                    f"{l_ok}:",
                ])
            c1 = tg.next("ksc1")
            c2 = tg.next("ksc2")
            cond = tg.next("kscond")
            out.extend([
                f"  {c1} = icmp sge i64 {rv}, {lov}",
                f"  {c2} = icmp sle i64 {rv}, {hiv}",
                f"  {cond} = and i1 {c1}, {c2}",
            ])
            emit_cmp_branch_or_push_i1(out, cond, ins_cur, surviving, v_prefix)

        elif kind_id == 8:  # sqrt (0 args)
            rv = tg.next("ksr")
            out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 1}, align 8")
            if r_t != "SmallFloat64":
                rt = tg.next("ksrt")
                rok = tg.next("ksrok")
                l_sf = tg.label("kssq_sf")
                out.extend([
                    f"  {rt} = and i64 {rv}, 7",
                    f"  {rok} = icmp eq i64 {rt}, 4",
                    f"  br i1 {rok}, label %{l_sf}, label %{fail_lbl}, !prof !0",
                    f"{l_sf}:",
                ])
            dx = emit_sfloat_decode(out, rv)
            ge0 = tg.next("ksge0")
            l_calc = tg.label("kssq_c")
            l_eok = tg.label("kssq_ok")
            sqv = tg.next("kssqv")
            out.extend([
                f"  {ge0} = fcmp oge double {dx}, 0.0",
                f"  br i1 {ge0}, label %{l_calc}, label %{fail_lbl}, !prof !0",
                f"{l_calc}:",
                f"  {sqv} = call double @llvm.sqrt.f64(double {dx})",
            ])
            enc, _, _ = emit_sfloat_encode(out, sqv, l_eok, fail_lbl)
            out.extend([
                f"  store i64 {enc}, ptr %stk.{surviving}, align 8",
                f"  br label %{next_lbl}",
            ])

        elif kind_id == 9:  # squared (0 args)
            rv = tg.next("ksr")
            out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 1}, align 8")

            def emit_sq_smi() -> None:
                raw = tg.next("ksraw")
                ov = tg.next("ksov")
                prod = tg.next("kspr")
                f1 = tg.next("ksf1")
                top = tg.next("kstop")
                tp1 = tg.next("kstp1")
                tmsk = tg.next("ksmsk")
                in61 = tg.next("ksin61")
                nf1 = tg.next("ksnf1")
                ok = tg.next("ksok")
                l_ok = tg.label("kssq_iok")
                sh = tg.next("kssh")
                smi = tg.next("kssmi")
                out.extend([
                    f"  {raw} = ashr i64 {rv}, 3",
                    f"  {ov} = call {{ i64, i1 }} @llvm.smul.with.overflow.i64(i64 {raw}, i64 {raw})",
                    f"  {prod} = extractvalue {{ i64, i1 }} {ov}, 0",
                    f"  {f1} = extractvalue {{ i64, i1 }} {ov}, 1",
                    f"  {top} = lshr i64 {prod}, 60",
                    f"  {tp1} = add i64 {top}, 1",
                    f"  {tmsk} = and i64 {tp1}, 15",
                    f"  {in61} = icmp ule i64 {tmsk}, 1",
                    f"  {nf1} = xor i1 {f1}, true",
                    f"  {ok} = and i1 {in61}, {nf1}",
                    f"  br i1 {ok}, label %{l_ok}, label %{fail_lbl}, !prof !0",
                    f"{l_ok}:",
                    f"  {sh} = shl i64 {prod}, 3",
                    f"  {smi} = or i64 {sh}, 1",
                    f"  store i64 {smi}, ptr %stk.{surviving}, align 8",
                    f"  br label %{next_lbl}",
                ])

            def emit_sq_sf() -> None:
                dx = emit_sfloat_decode(out, rv)
                prod = tg.next("ksfp")
                l_ok = tg.label("kssq_fok")
                out.append(f"  {prod} = fmul double {dx}, {dx}")
                enc, _, _ = emit_sfloat_encode(out, prod, l_ok, fail_lbl)
                out.extend([
                    f"  store i64 {enc}, ptr %stk.{surviving}, align 8",
                    f"  br label %{next_lbl}",
                ])

            if r_t == "SmallInteger":
                emit_sq_smi()
            elif r_t == "SmallFloat64":
                emit_sq_sf()
            else:
                rt1 = tg.next("ksrt1")
                is_smi = tg.next("ksismi")
                l_smi = tg.label("kssq_smi")
                l_chksf = tg.label("kssq_csf")
                l_sf = tg.label("kssq_sf")
                out.extend([
                    f"  {rt1} = and i64 {rv}, 1",
                    f"  {is_smi} = icmp ne i64 {rt1}, 0",
                    f"  br i1 {is_smi}, label %{l_smi}, label %{l_chksf}",
                    f"{l_smi}:",
                ])
                emit_sq_smi()
                rt7 = tg.next("ksrt7")
                is_sf = tg.next("ksisf")
                out.extend([
                    f"{l_chksf}:",
                    f"  {rt7} = and i64 {rv}, 7",
                    f"  {is_sf} = icmp eq i64 {rt7}, 4",
                    f"  br i1 {is_sf}, label %{l_sf}, label %{fail_lbl}, !prof !0",
                    f"{l_sf}:",
                ])
                emit_sq_sf()

        elif kind_id == 10:  # asFloat (0 args)
            rv = tg.next("ksr")
            out.append(f"  {rv} = load i64, ptr %stk.{in_depth - 1}, align 8")
            emit_check_smi(rv, r_t)
            raw = tg.next("ksraw")
            dbl = tg.next("ksdbl")
            l_eok = tg.label("ksaf_ok")
            out.extend([
                f"  {raw} = ashr i64 {rv}, 3",
                f"  {dbl} = sitofp i64 {raw} to double",
            ])
            enc, _, _ = emit_sfloat_encode(out, dbl, l_eok, fail_lbl)
            out.extend([
                f"  store i64 {enc}, ptr %stk.{surviving}, align 8",
                f"  br label %{next_lbl}",
            ])

        else:
            raise ValueError(f"Unknown Layer B kind_id {kind_id}")

        # In generic v0, emit the canonical slow-path send at fail_lbl (in v1, fail_lbl == gen_lbl).
        if not is_spec:
            out.append(f"{fail_lbl}:")
            emit_spill_temps(out)
            sd_sp = emit_spill_stack(out, in_depth)
            sd_ip, _sd_m = emit_cur_ip_ptr(out, ins_cur.pc + ins_cur.blen - 1)
            res_v = tg.next("ks_sres")
            is_bail = tg.next("ks_sbail")
            l_b = tg.label("ks_sb")
            l_ok = tg.label("ks_sok")
            if na_c == 0:
                out.append(
                    f"  {res_v} = call i64 @llvmir_aot_send_0(ptr %vm, ptr {sd_ip}, ptr {sd_sp}, ptr %fp_in, i64 {sel_v}, i32 %depth)"
                )
            else:
                d64 = tg.next("ks_sd64")
                meta = tg.next("ks_smeta")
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
            emit_after_reload_fn(ins_cur.next_pc, surviving + 1)

        return True

    # Emit LLVM IR for generic body AND any specialized variants!
    is_collect_fast = (
        not variants
        and m["name"] == "SequenceableCollection>>#collect:"
        and num_args == 1
        and num_temps == 4
        and len(bc) >= 13
        and bc[:13] == [76, 128, 76, 114, 125, 209, 76, 114, 210, 81, 245, 3, 67]
    )

    def emit_method_body(
        v_prefix: str,
        loop_unroll: Optional[int],
        loop_vectorize: bool,
        state_at: Optional[Dict[int, Tuple[Optional[str], List[Optional[str]], List[Optional[str]]]]],
    ) -> None:
        is_spec = bool(v_prefix)
        vec_plans: Dict[int, VectorLoopPlan] = {}
        if is_spec and loop_vectorize and state_at is not None:
            for hdr in sorted(innermost_headers):
                vp_plan = match_vectorizable_loop(
                    hdr, insns, by_pc, depth_at, state_at, num_args, num_temps
                )
                if vp_plan is not None:
                    vec_plans[hdr] = vp_plan

        loop_md_by_hdr: Dict[int, int] = {}
        if loop_unroll is not None:
            for hdr in sorted(innermost_headers):
                loop_md_by_hdr[hdr] = alloc_loop_md(loop_unroll, False)

        def emit_after_reload_branch(
            resume_pc: int,
            max_stack: int,
            pass_loop_md: Optional[int] = None,
            prefer_scalar_hdr: bool = False,
        ) -> None:
            if not is_spec or state_at is None:
                loop_suf = f", !llvm.loop !{pass_loop_md}" if pass_loop_md is not None else ""
                out.append(f"  br label %pc_{resume_pc}_entry{loop_suf}")
            else:
                checks_r = state_checks_for_pc(state_at[resume_pc], max_stack=max_stack)
                ok_lbl = (
                    f"{v_prefix}pc_{resume_pc}_scalar"
                    if (prefer_scalar_hdr and resume_pc in vec_plans)
                    else f"{v_prefix}pc_{resume_pc}_entry"
                )
                emit_type_checks(
                    out,
                    checks_r,
                    ok_lbl,
                    f"pc_{resume_pc}_entry",
                    pass_loop_md=pass_loop_md,
                )

        for ins in insns:
            cur_pc = ins.pc
            if cur_pc not in depth_at:
                continue
            in_depth = depth_at[cur_pc]
            op = ins.op
            prefix = f"{v_prefix}pc_{cur_pc}_"
            if not is_spec and is_collect_fast and cur_pc == 12:
                emit_aot_collect_loop_fast_path(ah, is_wasm, tg, bc_start, out)
            if cur_pc in vec_plans:
                emit_strip_mined_vector_loop(vec_plans[cur_pc], v_prefix, emit_after_reload_branch)
                cur_entry_lbl = f"{prefix}scalar"
                out.append(f"{cur_entry_lbl}:")
            else:
                cur_entry_lbl = f"{prefix}entry"
                out.append(f"{cur_entry_lbl}:")

            # Handle extended pushInt (extB + 232) and extended jumps (extB + 237/238/239) cleanly!
            if op == 232 and ins.has_ext_b:
                val = ins.raw_bytes[-1] + (ins.ext_b << 8)
                smi = ((val << 3) | 1)
                out.append(f"  store i64 {smi}, ptr %stk.{in_depth}, align 8")
                out.append(f"  br label %{v_prefix}pc_{ins.next_pc}_entry")
                continue

            if op == 237 and ins.has_ext_b:
                # SistaV1 extB + extUnconditionalJump (loop back-edge or long forward jump)
                target_pc = ins.uncond_jump_target()
                off = target_pc - ins.next_pc
                if off >= 0:
                    out.append(f"  br label %{v_prefix}pc_{target_pc}_entry")
                else:
                    # Back-edge safepoint: check stackLimit (and Emscripten heartbeat on Wasm)
                    lmd = loop_md_by_hdr.get(target_pc)
                    loop_suf = f", !llvm.loop !{lmd}" if lmd is not None else ""
                    back_tgt_lbl = (
                        f"{v_prefix}pc_{target_pc}_scalar"
                        if target_pc in vec_plans
                        else f"{v_prefix}pc_{target_pc}_entry"
                    )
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
                            f"  {hbd} = sub i32 {hbc}, 1",
                            f"  store i32 {hbd}, ptr @ioHeartbeatPollCountdown, align 4",
                            f"  {hbdue} = icmp slt i32 {hbd}, 0",
                            f"  {lim} = load ptr, ptr %vm_limp, align 8",
                            f"  {ovf} = icmp ult ptr {sp_cur_p}, {lim}",
                            f"  {chk} = or i1 {hbdue}, {ovf}",
                            f"  br i1 {chk}, label %{l_ev}, label %{back_tgt_lbl}, !prof !1{loop_suf}",
                        ])
                    else:
                        lim = tg.next("lim")
                        ovf = tg.next("ovf")
                        out.extend([
                            f"  {lim} = load volatile ptr, ptr %vm_limp, align 8",
                            f"  {ovf} = icmp ult ptr {sp_cur_p}, {lim}",
                            f"  br i1 {ovf}, label %{l_ev}, label %{back_tgt_lbl}, !prof !1{loop_suf}",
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
                    emit_after_reload_branch(target_pc, in_depth, pass_loop_md=lmd, prefer_scalar_hdr=True)
                    out.append(f"{l_bail}:")
                    out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
                continue

            if is_spec and state_at is not None:
                if try_emit_specialized_insn(ins, in_depth, v_prefix, state_at[cur_pc], cur_lbl_override=cur_entry_lbl):
                    continue

            if known_lit_map:
                lit_info = decode_normal_lit_send(ins)
                if lit_info is not None:
                    l_idx, l_na = lit_info
                    if l_idx in known_lit_map and known_lit_map[l_idx][2] == l_na:
                        if emit_known_send(
                            ins,
                            in_depth,
                            v_prefix,
                            state_at[cur_pc] if (is_spec and state_at is not None) else None,
                            l_idx,
                            known_lit_map[l_idx][1],
                            l_na,
                            cur_entry_lbl,
                            emit_after_reload_branch,
                        ):
                            continue

            # Map opcode -> canonical @bc_* function in canonical.ll
            if op not in OPCODE_TABLE:
                raise ValueError(f"Opcode {op} at pc {cur_pc} in {m['name']} not in OPCODE_TABLE")
            cf_name, slot_imm = OPCODE_TABLE[op]
            cf = funcs[cf_name]

            # Special-case `bc_push_one` (op 81): its canonical IR contains a Pass-1-only
            # `if (vm_try_fuse_push_one_add())` branch that peeks TOS; in Pass 3 AOT, LLVM -O3
            # fuses `pushOne + add` automatically across SSA, so emit the non-fused push directly.
            if op == 79:
                out.append(f"  store i64 %vm_nil, ptr %stk.{in_depth}, align 8")
                out.append(f"  br label %{v_prefix}pc_{ins.next_pc}_entry")
                continue
            if op == 81:
                out.append(f"  store i64 9, ptr %stk.{in_depth}, align 8")
                out.append(f"  br label %{v_prefix}pc_{ins.next_pc}_entry")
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
                        elif op == 231 and ins.raw_bytes[-1] > 127 and cur_d < block_in_depth[s]:
                            # For op 231 (pushNewArrayWith:) with popIntoArray (bit 7 = 1),
                            # the dead n_arr <= 127 branch skips vm_stack_drop_dyn and reaches
                            # the merge block earlier in BFS with un-dropped depth; overwrite
                            # with the live post-drop depth and re-propagate.
                            block_in_depth[s] = cur_d
                            block_flushed_depth[s] = cur_fl
                            reachable_cf.discard(s)
                            q.append(s)
                        elif block_in_depth[s] != cur_d and not (op == 231 and ins.raw_bytes[-1] > 127):
                            raise ValueError(
                                f"Conflicting intra-bytecode merge stack depth in {m['name']} "
                                f"op={op} block={s}: existing={block_in_depth[s]} vs incoming={cur_d}"
                            )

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
                        elif name in ("vm_try_fuse_push_one_add", "vm_peek_next_op", "vm_has_tos"):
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
                                # SistaV1 extA + extSend / extSendSuper: litIdx = (b >> 3) + (extA << 5)
                                lit_c = (ins.raw_bytes[-1] >> 3) + (ins.ext_a << 5)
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
                            if op == 235 and ins.has_ext_b:
                                na_c = (ins.raw_bytes[-1] & 7) + (ins.ext_b << 3)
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
                            _, cur_llvm_lbl = emit_needs_write_barrier(
                                out, args[0], args[1], args[2], cur_llvm_lbl, dst=dst
                            )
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
                        elif name == "vm_point_header":
                            emit_load_vm(out, "i64", OFF_POINT_HDR, dst=dst)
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
                            out.append(f"  br label %{v_prefix}pc_{ins.next_pc}_entry")
                            terminated = True
                        elif name == "vm_branch_rel":
                            target_pc = ins.uncond_jump_target()
                            out.append(f"  br label %{v_prefix}pc_{target_pc}_entry")
                            terminated = True
                        elif name == "vm_branch_back_rel":
                            target_pc = ins.uncond_jump_target()
                            lmd = loop_md_by_hdr.get(target_pc)
                            loop_suf = f", !llvm.loop !{lmd}" if lmd is not None else ""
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
                                    f"  {hbd} = sub i32 {hbc}, 1",
                                    f"  store i32 {hbd}, ptr @ioHeartbeatPollCountdown, align 4",
                                    f"  {hbdue} = icmp slt i32 {hbd}, 0",
                                    f"  {lim} = load ptr, ptr %vm_limp, align 8",
                                    f"  {ovf} = icmp ult ptr {sp_cur_p}, {lim}",
                                    f"  {chk} = or i1 {hbdue}, {ovf}",
                                    f"  br i1 {chk}, label %{l_ev}, label %{v_prefix}pc_{target_pc}_entry, !prof !1{loop_suf}",
                                ])
                            else:
                                lim = tg.next("lim")
                                ovf = tg.next("ovf")
                                out.extend([
                                    f"  {lim} = load volatile ptr, ptr %vm_limp, align 8",
                                    f"  {ovf} = icmp ult ptr {sp_cur_p}, {lim}",
                                    f"  br i1 {ovf}, label %{l_ev}, label %{v_prefix}pc_{target_pc}_entry, !prof !1{loop_suf}",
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
                            emit_after_reload_branch(target_pc, cur_d, pass_loop_md=lmd)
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
                            out.append(f"  br i1 {c1}, label %{v_prefix}pc_{target_pc}_entry, label %{l_chk}")
                            out.append(f"{l_chk}:")
                            out.append(f"  {c2} = icmp eq i64 {cond_v}, {other_v}")
                            out.append(f"  br i1 {c2}, label %{v_prefix}pc_{fall_pc}_entry, label %{l_mbb}, !prof !0")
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
                            emit_cmp_branch_or_push_i1(out, c1, ins, cur_d, v_prefix)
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
                                na_c = (ins.raw_bytes[-1] & 7) + ((ins.ext_b << 3) if ins.has_ext_b else 0)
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
                            emit_after_reload_branch(ins.next_pc, surviving + 1)
                            terminated = True
                        elif name == "vm_send_super":
                            sel_v, sup_tag_v, nargs_s, _blen_s = args[0], args[1], args[2], args[3]
                            na_c = (ins.raw_bytes[-1] & 7) + ((ins.ext_b << 3) if ins.has_ext_b else 0)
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
                            emit_after_reload_branch(ins.next_pc, surviving + 1)
                            terminated = True
                        elif name == "vm_send_closure_value":
                            na_c = int(args[0])
                            assert na_c in (0, 1), f"llvmir_aot_closure_val only supports nargs in (0, 1), got {na_c}"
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
                            emit_after_reload_branch(ins.next_pc, surviving + 1)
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
                                f"  {res_v} = call i64 @llvmir_aot_arith_mixed(ptr %vm, ptr {ca_ip}, ptr {ca_sp}, ptr %fp_in, i64 {ca_m}, i32 %depth)"
                            )
                            out.append(f"  {is_bail} = icmp eq i64 {res_v}, {AOT_BAILOUT_SENTINEL}")
                            out.append(f"  br i1 {is_bail}, label %{l_b}, label %{l_ok}, !prof !1")
                            out.append(f"{l_b}:")
                            out.append(f"  ret i64 {AOT_BAILOUT_SENTINEL}")
                            out.append(f"{l_ok}:")
                            emit_reload(out, surviving)
                            out.append(f"  store i64 {res_v}, ptr %stk.{surviving}, align 8")
                            emit_after_reload_branch(ins.next_pc, surviving + 1)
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
                            emit_after_reload_branch(ins.next_pc, cur_d + 1)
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

    # Always emit generic body first, then each specialized variant
    emit_method_body("", gen_unroll, gen_vectorize, None)
    for (v_pref, sp), st_map in zip(variants, spec_states):
        emit_method_body(v_pref, sp.get("unroll"), bool(sp.get("vectorize", False)), st_map)

    out.append("}")

    # When native --with-jit is enabled, emit a tiny 2-instruction VM-CC Entry-0 stub
    # that delegates to @llvmir_aot_exec_e0 in interp_pass1.o!
    if use_jit_offs and target in ("x86_64", "aarch64"):
        cc = "ghccc" if target == "x86_64" else "preserve_nonecc"
        out.append(f"""
define internal {cc} i64 @llvmir_aot_e0_{mid}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
  %r = musttail call {cc} i64 @llvmir_aot_exec_e0(ptr %vm, ptr @llvmir_aot_fn_{mid}, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r
}}""")

    # Compute P2 cost-aware pinning metrics on the primary variant (v1 if specialized, else v0).
    # Count un-inlined sends across the ENTIRE reachable method (not just loop bodies): any
    # un-inlined send before or outside a loop forces an AOT bailout to Pass 1, and a pinned
    # method can never promote to Pass 2 JIT.
    back_ranges: List[Tuple[int, int]] = [
        (ins.uncond_jump_target(), ins.pc)
        for ins in insns
        if ins.pc in depth_at and ins.op == 237 and ins.has_ext_b and ins.uncond_jump_target() < ins.next_pc
    ]
    has_back_edge = bool(back_ranges)
    primary_state = spec_states[0] if spec_states else None
    has_sfloat_ops = bool(
        (variants and "SmallFloat64" in variants[0][1]["types"].values())
        or (
            primary_state is not None
            and any(
                inf is not None and inf[0] == "SmallFloat64"
                for _, temps, stk in primary_state.values()
                for inf in (temps + stk)
            )
        )
    )
    res_sends: List[Tuple[int, int]] = []
    for lpc in sorted(depth_at.keys()):
        ins_l = by_pc[lpc]
        op_l = ins_l.op
        st_pc_l = primary_state[lpc] if primary_state is not None else None
        in_d_l = depth_at[lpc]

        def _pt(idx: int) -> Optional[str]:
            if st_pc_l is None or idx < 0 or idx >= len(st_pc_l[2]):
                return None
            inf = st_pc_l[2][idx]
            return inf[0] if inf is not None else None

        lit_info = decode_normal_lit_send(ins_l)
        if lit_info is not None:
            l_idx, l_na = lit_info
            if l_idx in known_lit_map and known_lit_map[l_idx][2] == l_na:
                k_id = known_lit_map[l_idx][1]
                if st_pc_l is None:
                    continue
                r_t_l = _pt(in_d_l - l_na - 1)
                a_ts_l = [_pt(in_d_l - l_na + j) for j in range(l_na)]
                if known_send_compatible_with_types(k_id, r_t_l, a_ts_l):
                    continue
            res_sends.append((lpc, l_na))
        elif op_l == 235:
            sup_na = (ins_l.raw_bytes[-1] & 7) + ((ins_l.ext_b << 3) if ins_l.has_ext_b else 0)
            res_sends.append((lpc, sup_na))
        elif 96 <= op_l <= 127:
            if op_l in (
                96, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111,
                118, 119, 120, 126, 127,
            ):
                continue
            if op_l == 112:
                if st_pc_l is not None and _pt(in_d_l - 2) in HEAP_SPEC_TYPES:
                    continue
                res_sends.append((lpc, 1))
            elif op_l == 113:
                rt13 = _pt(in_d_l - 3)
                vt13 = _pt(in_d_l - 1)
                if st_pc_l is not None and rt13 in HEAP_SPEC_TYPES and not (rt13 == "Float64Array" and vt13 == "SmallInteger"):
                    continue
                res_sends.append((lpc, 2))
            elif op_l == 114:
                if st_pc_l is not None and _pt(in_d_l - 1) in HEAP_SPEC_TYPES:
                    continue
                res_sends.append((lpc, 0))
            else:
                res_sends.append((lpc, SPECIAL_NARGS[op_l - 96]))

    residual_method_sends = len(res_sends)
    # Check whether an outermost back-edge loop has 0 residual sends, is reachable from pc=0
    # without traversing any send-bearing outermost loop, and at most 1 unary (0-arg) residual
    # send exists outside loops (e.g. aString isByteString before a zero-send ByteString loop).
    outer_back_ranges = [
        (lo, hi)
        for (lo, hi) in back_ranges
        if not any(
            lo2 <= lo and hi <= hi2 and (lo2, hi2) != (lo, hi)
            for (lo2, hi2) in back_ranges
        )
    ]
    zero_send_outer_headers = {
        lo for (lo, hi) in outer_back_ranges if not any(lo <= rpc <= hi for rpc, _ in res_sends)
    }
    send_outer_ranges = [
        (lo, hi) for (lo, hi) in outer_back_ranges if any(lo <= rpc <= hi for rpc, _ in res_sends)
    ]
    outside_sends = [
        (rpc, rna)
        for rpc, rna in res_sends
        if not any(lo <= rpc <= hi for lo, hi in back_ranges)
    ]
    zero_send_outer_reachable = False
    if zero_send_outer_headers and len(outside_sends) <= 1 and all(rna == 0 for _, rna in outside_sends):
        vis_p2: Set[int] = set()
        work_p2 = [0]
        while work_p2:
            cur_p2 = work_p2.pop()
            if cur_p2 in vis_p2 or cur_p2 not in by_pc:
                continue
            if any(slo <= cur_p2 <= shi for slo, shi in send_outer_ranges):
                continue
            vis_p2.add(cur_p2)
            if cur_p2 in zero_send_outer_headers:
                zero_send_outer_reachable = True
                break
            ins_p2 = by_pc[cur_p2]
            op_p2 = ins_p2.op
            if 88 <= op_p2 <= 92:
                continue
            elif 176 <= op_p2 <= 183 or op_p2 == 237:
                work_p2.append(ins_p2.uncond_jump_target())
            elif 184 <= op_p2 <= 199 or op_p2 in (238, 239):
                work_p2.append(ins_p2.next_pc)
                work_p2.append(ins_p2.cond_jump_target())
            else:
                work_p2.append(ins_p2.next_pc)

    has_fast_loop_pin = fast_entry_lbl in ("fl_inj_chk", "fl_ado_chk", "fl_kvd_chk")
    return (
        "\n".join(out),
        bool(osr_pcs),
        has_fast_loop_pin,
        has_back_edge,
        residual_method_sends,
        has_sfloat_ops,
        zero_send_outer_reachable,
    )


def _escape_ir_str(s: str) -> str:
    return s.replace("\\", "\\\\").replace('"', '\\"')


def _annotate_method_debug_info(
    m_ir: str,
    fn_name: str,
    display_name: str,
    method_line: int,
    file_md: int,
    cu_md: int,
    sub_ty_md: int,
    next_md: List[int],
    dbg_nodes: List[str],
) -> str:
    """Attach LLVM DWARF !DISubprogram + per-bytecode-PC !DILocation metadata to @fn_name."""
    sp_id = next_md[0]
    next_md[0] += 1
    esc_disp = _escape_ir_str(display_name)
    esc_link = _escape_ir_str(fn_name)
    dbg_nodes.append(
        f'!{sp_id} = distinct !DISubprogram(name: "{esc_disp}", linkageName: "{esc_link}", '
        f"scope: !{file_md}, file: !{file_md}, line: {method_line}, type: !{sub_ty_md}, "
        f"scopeLine: {method_line}, flags: DIFlagPrototyped, "
        f"spFlags: DISPFlagLocalToUnit | DISPFlagDefinition | DISPFlagOptimized, unit: !{cu_md})"
    )

    loc_cache: Dict[int, int] = {}

    def get_loc(line_no: int) -> int:
        lid = loc_cache.get(line_no)
        if lid is None:
            lid = next_md[0]
            next_md[0] += 1
            loc_cache[line_no] = lid
            dbg_nodes.append(
                f"!{lid} = !DILocation(line: {line_no}, column: 1, scope: !{sp_id})"
            )
        return lid

    out_lines: List[str] = []
    in_fn = False
    in_switch = False
    cur_line = 1
    pc_lbl_re = re.compile(r"^(?:v\d+_)?pc_(\d+)_")
    fn_hdr_needle = f"@{fn_name}("
    for ln in m_ir.splitlines():
        s = ln.strip()
        if not in_fn:
            if s.startswith("define ") and fn_hdr_needle in s and s.endswith("{"):
                in_fn = True
                cur_line = 1
                out_lines.append(ln[:-1].rstrip() + f" !dbg !{sp_id} {{")
            else:
                out_lines.append(ln)
            continue

        if s == "}":
            in_fn = False
            in_switch = False
            out_lines.append(ln)
            continue

        if not s or s.startswith(";"):
            out_lines.append(ln)
            continue

        if not ln.startswith(" ") and s.endswith(":"):
            m_pc = pc_lbl_re.match(s)
            if m_pc:
                cur_line = int(m_pc.group(1)) + 1
            out_lines.append(ln)
            continue

        if in_switch:
            if s == "]":
                in_switch = False
                lid = get_loc(cur_line)
                out_lines.append(f"{ln}, !dbg !{lid}")
            else:
                out_lines.append(ln)
            continue

        if s.startswith("switch ") and s.endswith("["):
            in_switch = True
            out_lines.append(ln)
            continue

        lid = get_loc(cur_line)
        out_lines.append(f"{ln}, !dbg !{lid}")

    return "\n".join(out_lines)


def generate_aot_ir(
    canonical_ll: str,
    profile_json: str,
    target: str,
    target_os: str,
    address32: bool,
    with_jit: bool,
    debug_info: bool = False,
    pin_policy: str = "auto",
) -> str:
    if pin_policy not in ("auto", "m6", "none"):
        raise ValueError(f"Invalid pin_policy {pin_policy!r} (expected 'auto', 'm6', or 'none')")
    funcs, prof_map, llvm_decls = parse_canonical_ll(canonical_ll)
    with open(profile_json, "r", encoding="utf-8") as pf:
        profile = json.load(pf)
    if not isinstance(profile, dict):
        raise ValueError("AOT profile JSON root must be an object")
    raw_methods = profile.get("methods")
    if not isinstance(raw_methods, list):
        raise ValueError("AOT profile JSON 'methods' must be a list")
    is_wasm = target == "wasm64"
    use_jit = with_jit and not is_wasm
    active_target = "wasm" if is_wasm else "native"
    seen_ids: Set[str] = set()
    methods = []
    for m in raw_methods:
        validate_profile_entry_schema(m)
        mid = m["id"]
        if mid in seen_ids:
            raise ValueError(f"Duplicate AOT method id {mid!r} in profile")
        seen_ids.add(mid)
        m_tgt = m.get("aot_target", "all")
        if m_tgt in ("all", active_target):
            methods.append(m)
    if len(methods) > 512:
        raise ValueError(
            f"AOT profile has {len(methods)} methods for {active_target} (limit is 512 for 1024-slot g_aot_htab and 12-bit aidx)"
        )
    if debug_info and is_wasm:
        raise ValueError("--debug-info is native-only (use -DWASM_LLVM_IR_NAMES=ON for WebAssembly)")
    nw = "" if is_wasm else " nounwind"
    hdr_key = ("wasm64", "emscripten") if is_wasm else (target, target_os)
    cc = "ghccc" if target == "x86_64" else "preserve_nonecc"

    # Prefer target datalayout/triple from canonical.ll when it matches the requested target
    # (prevents datalayout drift across emsdk/LLVM upgrades while still supporting cross-ISA).
    target_hdr = TARGET_HEADERS[hdr_key]
    can_dl = None
    can_tr = None
    with open(canonical_ll, "r", encoding="utf-8") as cf:
        for ln in cf:
            if ln.startswith("target datalayout = "):
                can_dl = ln.strip()
            elif ln.startswith("target triple = "):
                can_tr = ln.strip()
            elif ln.startswith("define "):
                break
    if can_dl and can_tr:
        tr_low = can_tr.lower()
        tr_matches = (
            (is_wasm and "wasm64" in tr_low)
            or (
                not is_wasm
                and (
                    (target == "x86_64" and "x86_64" in tr_low)
                    or (target == "aarch64" and ("aarch64" in tr_low or "arm64" in tr_low))
                )
                and (
                    (target_os == "linux" and "linux" in tr_low)
                    or (target_os == "darwin" and ("apple" in tr_low or "darwin" in tr_low or "macos" in tr_low))
                )
            )
        )
        if tr_matches:
            target_hdr = f"{can_dl}\n{can_tr}"

    parts: List[str] = [
        f"; Generated by src/llvmir/tools/lower_pass3_aot.py from {os.path.basename(canonical_ll)}",
        f"; Pass 3: Offline Whole-Method AOT ({target}/{target_os}, address32={address32}, with_jit={use_jit}, methods={len(methods)})",
        'source_filename = "llvmir_pass3_aot.ll"',
        target_hdr,
        "",
        "%struct.LLVMIRAotEntry = type { i64, i64, i32, i32, ptr, ptr, ptr }",
        "",
    ]

    if is_wasm:
        parts.append("@ioHeartbeatPollCountdown = external global i32, align 4")
    if use_jit:
        parts.append(
            f"declare {cc} i64 @llvmir_aot_exec_e0(ptr, ptr, ptr, ptr, i64, i64) nounwind"
        )
        parts.append(
            f"declare i32 @llvmir_rt_aot_tierup_jit(ptr, ptr, ptr, ptr, i64, ptr, i32) cold noinline{nw}"
        )
        parts.append("@llvmir_aot_chunks = external global [256 x ptr], align 8")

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
        f"declare i32  @llvmir_aot_try_adopt_word_ci(ptr, i32) cold noinline{nw}",
        f"declare i32  @llvmir_aot_is_bitxor_sel(ptr, i64) cold noinline{nw}",
        f"declare i32  @llvmir_aot_verify_ksel(ptr, i64, i32) cold noinline{nw}",
        "@llvmir_aot_ksel = external global [16 x i64], align 8",
        "",
    ])
    for decl in llvm_decls:
        parts.append(decl)
    for intr_sym, intr_decl in (
        ("@llvm.sadd.with.overflow.i64", "declare { i64, i1 } @llvm.sadd.with.overflow.i64(i64, i64)"),
        ("@llvm.ssub.with.overflow.i64", "declare { i64, i1 } @llvm.ssub.with.overflow.i64(i64, i64)"),
        ("@llvm.smul.with.overflow.i64", "declare { i64, i1 } @llvm.smul.with.overflow.i64(i64, i64)"),
        ("@llvm.sqrt.f64", "declare double @llvm.sqrt.f64(double)"),
    ):
        if not any(intr_sym in d for d in llvm_decls):
            parts.append(intr_decl)
    parts.append("")

    # Emit exact bytecode constant arrays for byte-for-byte memcmp verification
    for m in methods:
        mid = m["id"]
        bc = m["bytecodes"]
        arr_elems = ", ".join(f"i8 {b}" for b in bc)
        parts.append(f"@llvmir_aot_bc_{mid} = private unnamed_addr constant [{len(bc)} x i8] [ {arr_elems} ], align 1")
    parts.append("")

    # Emit shared AOT runtime helpers
    parts.append(emit_shared_helpers(target, address32, use_jit))
    parts.append("")

    # Emit all AOT method functions
    has_osr_map: Dict[int, bool] = {}
    has_fl_map: Dict[int, bool] = {}
    has_back_edge_map: Dict[int, bool] = {}
    residual_sends_map: Dict[int, int] = {}
    has_sfloat_ops_map: Dict[int, bool] = {}
    zero_send_outer_map: Dict[int, bool] = {}
    loop_md_nodes: List[str] = []
    dbg_nodes: List[str] = []
    next_md = [8]  # !0..!1 branch_weights, !2..!7 DWARF CU/file/flags when debug_info=True
    for m_idx, m in enumerate(methods):
        (
            m_ir,
            has_osr,
            has_fl,
            has_back_edge,
            res_method_sends,
            has_sfloat_ops,
            zero_send_outer,
        ) = lower_method_aot(
            m,
            funcs,
            prof_map,
            target,
            address32,
            use_jit,
            next_md=next_md,
            loop_md_nodes=loop_md_nodes,
        )
        if debug_info:
            m_ir = _annotate_method_debug_info(
                m_ir,
                fn_name=f"llvmir_aot_fn_{m['id']}",
                display_name=m["name"],
                method_line=m_idx + 1,
                file_md=2,
                cu_md=3,
                sub_ty_md=4,
                next_md=next_md,
                dbg_nodes=dbg_nodes,
            )
        has_osr_map[m["id"]] = has_osr
        has_fl_map[m["id"]] = has_fl
        has_back_edge_map[m["id"]] = has_back_edge
        residual_sends_map[m["id"]] = res_method_sends
        has_sfloat_ops_map[m["id"]] = has_sfloat_ops
        zero_send_outer_map[m["id"]] = zero_send_outer
        parts.append(m_ir)
        parts.append("")

    # Emit exported AOT table (matched by FNV-1a 64-bit hash + header_oop + bc_len + memcmp!)
    tbl_entries: List[str] = []
    for idx_m, m in enumerate(methods):
        mid = m["id"]
        h64 = _parse_uint64_field(m["fnv1a_64"], "fnv1a_64", m.get("name", mid))
        # Signed 64-bit representation for LLVM IR i64 literal
        h64_s = h64 - (1 << 64) if h64 >= (1 << 63) else h64
        hd = _parse_uint64_field(m["header_oop"], "header_oop", m.get("name", mid))
        hd_s = hd - (1 << 64) if hd >= (1 << 63) else hd
        blen = len(m["bytecodes"])
        bc_m = m["bytecodes"]
        dec_insns, _ = decode_method_bytecodes(bc_m)
        m_name = m["name"]
        has_m4b_hints = (
            bool(m.get("specializations"))
            or m.get("aot_unroll") is not None
            or bool(m.get("aot_vectorize"))
        )
        is_root_extra = (
            any(ins.op in (107, 126, 127) for ins in dec_insns)
            or m_name in ("Integer>>#benchFib", "Integer>>#gcd:", "SmallInteger>>#gcd:")
            or m_name.startswith("Rectangle>>#")
        )
        if use_jit:
            if pin_policy == "m6":
                pin_jit = bool(has_fl_map[mid] or has_m4b_hints)
            elif pin_policy == "none":
                pin_jit = False
            else:
                pin_jit = bool(
                    has_fl_map[mid]
                    or (
                        has_m4b_hints
                        and blen <= AOT_PIN_MAX_BC_LEN
                        and (
                            (
                                residual_sends_map[mid] == 0
                                and (has_back_edge_map[mid] or has_sfloat_ops_map[mid])
                            )
                            or zero_send_outer_map[mid]
                        )
                    )
                )
        else:
            pin_jit = False
        mflags = (
            (1 if has_osr_map[mid] else 0)
            | (2 if (has_fl_map[mid] or has_m4b_hints) else 0)
            | (4 if is_root_extra else 0)
            | (8 if pin_jit else 0)
        )
        jit_e0_sym = f"@llvmir_aot_e0_{mid}" if use_jit else "null"
        sep = "," if idx_m < len(methods) - 1 else ""
        tbl_entries.append(
            f"  %struct.LLVMIRAotEntry {{ i64 {h64_s}, i64 {hd_s}, i32 {blen}, i32 {mflags}, ptr @llvmir_aot_bc_{mid}, ptr @llvmir_aot_fn_{mid}, ptr {jit_e0_sym} }}{sep} ; pin={1 if pin_jit else 0}"
        )

    n_m = len(methods)
    parts.append(f"@llvmir_aot_table = dso_local constant [{n_m} x %struct.LLVMIRAotEntry] [")
    parts.append("\n".join(tbl_entries))
    parts.append("], align 8")
    parts.append(f"@llvmir_aot_table_count = dso_local constant i32 {n_m}, align 4")
    # Compile-time 1024-bit Bloom prefilter on (header_oop, bc_len, bc[0]) + max_bclen
    # so llvmir_aot_lookup_index rejects >97% of non-AOT methods before running FNV-1a.
    bloom_words = [0] * 16
    max_bclen = 0
    u64_mask = (1 << 64) - 1
    for m in methods:
        bc = m["bytecodes"]
        blen = len(bc)
        if blen > max_bclen:
            max_bclen = blen
        hd_u = _parse_uint64_field(m["header_oop"], "header_oop", m.get("name", "")) & u64_mask
        b0 = bc[0] if blen > 0 else 0
        bk = (hd_u ^ (blen << 32) ^ (b0 << 48)) & u64_mask
        bb1 = ((bk * 0x9E3779B97F4A7C15) & u64_mask) >> 54
        bb2 = (((bk ^ (bk >> 29)) * 0xBF58476D1CE4E5B9) & u64_mask) >> 54
        bloom_words[bb1 >> 6] |= 1 << (bb1 & 63)
        bloom_words[bb2 >> 6] |= 1 << (bb2 & 63)
    bloom_elems = ", ".join(
        f"i64 {w - (1 << 64) if w >= (1 << 63) else w}" for w in bloom_words
    )
    parts.append(f"@llvmir_aot_bloom = dso_local constant [16 x i64] [ {bloom_elems} ], align 8")
    parts.append(f"@llvmir_aot_max_bclen = dso_local constant i32 {max_bclen}, align 4")
    parts.append("")
    parts.append('!0 = !{!"branch_weights", i32 2000, i32 1}')
    parts.append('!1 = !{!"branch_weights", i32 1, i32 2000}')
    if loop_md_nodes:
        parts.extend(loop_md_nodes)
    if debug_info:
        prof_file = _escape_ir_str(os.path.basename(profile_json))
        prof_dir = _escape_ir_str(os.path.dirname(os.path.abspath(profile_json)))
        parts.extend([
            "!llvm.dbg.cu = !{!3}",
            "!llvm.module.flags = !{!6, !7}",
            f'!2 = !DIFile(filename: "{prof_file}", directory: "{prof_dir}")',
            '!3 = distinct !DICompileUnit(language: DW_LANG_C99, file: !2, producer: "Pharo LLVM-IR Pass 3 AOT", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, splitDebugInlining: false, nameTableKind: None)',
            "!4 = !DISubroutineType(types: !5)",
            "!5 = !{}",
            '!6 = !{i32 7, !"Dwarf Version", i32 4}',
            '!7 = !{i32 2, !"Debug Info Version", i32 3}',
        ])
        parts.extend(dbg_nodes)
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
    ap.add_argument("--pin-policy", choices=["auto", "m6", "none"], default="auto", help="Native --with-jit AOT pin policy (bit 8)")
    ap.add_argument("--debug-info", action="store_true", help="Native: emit lightweight DWARF subprogram + bytecode-PC line metadata")
    ap.add_argument("-o", "--output", required=True, help="Output AOT LLVM IR (.ll)")
    args = ap.parse_args()

    ir_text = generate_aot_ir(
        args.canonical_ll,
        args.profile_json,
        target=args.target,
        target_os=args.os,
        address32=args.address32,
        with_jit=args.with_jit,
        debug_info=args.debug_info,
        pin_policy=args.pin_policy,
    )
    try:
        prev = open(args.output, "r", encoding="utf-8").read()
    except OSError:
        prev = None
    if prev != ir_text:
        open(args.output, "w", encoding="utf-8").write(ir_text)


if __name__ == "__main__":
    main()
