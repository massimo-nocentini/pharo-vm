#!/usr/bin/env python3
"""extract_aot_profile.py - Extract & deduplicate curated hot SistaV1 methods
from one or more Pharo images into a deterministic JSON profile for Pass 3 AOT.

Usage:
    python3 src/llvmir/tools/extract_aot_profile.py \
        --vm build/stack-llvm-jit/build/vm/pharo \
        --image p12=build-wasm/image/stock/Pharo.image \
        --image p13=build-wasm/image/stock-p13/Pharo.image \
        --image p15=build-wasm/image/stock-p15/Pharo.image \
        --image gtoolkit=build-wasm/image/stock-gtoolkit/Pharo.image \
        -o src/llvmir/profiles/aot_core_profile.json
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from typing import Dict, List, Optional, Set, Tuple

# Curated hot method list: (ClassName, isClassSide, Selector)
# Covers:
#   1. Core benchmarks & arithmetic/magnitude/geometry kernel
#   2. Collections, Dictionaries, Sets, Strings, Streams
#   3. GToolkit / Bloc / Sparta hot layout & rendering methods
CURATED_METHODS: List[Tuple[str, bool, str]] = [
    # --- Benchmarks & Core Kernel ---
    ("Integer", False, "benchmark"),
    ("Integer", False, "benchFib"),
    ("Integer", False, "timesRepeat:"),
    ("Integer", False, "gcd:"),
    ("Number", False, "to:do:"),
    ("Number", False, "asPoint"),
    ("Number", False, "abs"),
    ("Number", False, "negated"),
    ("Magnitude", False, "max:"),
    ("Magnitude", False, "min:"),
    ("Magnitude", False, "min:max:"),
    ("Magnitude", False, "between:and:"),
    ("SmallInteger", False, "maxVal"),
    ("SmallInteger", False, "gcd:"),
    ("SmallInteger", False, "hashMultiply"),
    ("Float", False, "abs"),
    ("Float", False, "negated"),
    ("Object", False, "="),
    ("Object", False, "~="),
    ("Object", False, "yourself"),
    ("Object", False, "isNil"),
    ("Object", False, "notNil"),
    ("Object", False, "isPoint"),
    ("Object", False, "ifNil:"),
    ("Object", False, "ifNotNil:"),
    ("UndefinedObject", False, "isNil"),
    ("UndefinedObject", False, "notNil"),
    ("UndefinedObject", False, "ifNil:"),
    ("UndefinedObject", False, "ifNotNil:"),
    ("True", False, "not"),
    ("False", False, "not"),
    ("Character", False, "<"),
    ("Character", False, ">"),
    ("Character", False, "<="),
    ("Character", False, ">="),
    ("Character", False, "isDigit"),
    ("Character", False, "isLetter"),
    ("Character", False, "isSeparator"),
    ("Character", False, "isAlphaNumeric"),
    ("Character", False, "isUppercase"),
    ("Character", False, "isLowercase"),
    ("Character", False, "asLowercase"),
    ("Character", False, "asUppercase"),
    ("Character", False, "hash"),

    # --- Point & Rectangle Geometry ---
    ("Point", False, "+"),
    ("Point", False, "-"),
    ("Point", False, "*"),
    ("Point", False, "/"),
    ("Point", False, "="),
    ("Point", False, "<"),
    ("Point", False, "<="),
    ("Point", False, ">"),
    ("Point", False, ">="),
    ("Point", False, "max:"),
    ("Point", False, "min:"),
    ("Point", False, "abs"),
    ("Point", False, "negated"),
    ("Point", False, "rounded"),
    ("Point", False, "truncated"),
    ("Point", False, "setX:setY:"),
    ("Point", False, "corner:"),
    ("Point", False, "extent:"),
    ("Point", False, "isPoint"),
    ("Point", False, "asMargin"),
    ("Point", False, "dotProduct:"),
    ("Point", False, "hash"),
    ("Point", False, "isZero"),
    ("Point", True, "x:y:"),
    ("Rectangle", False, "setOrigin:corner:"),
    ("Rectangle", False, "setPoint:point:"),
    ("Rectangle", False, "left"),
    ("Rectangle", False, "right"),
    ("Rectangle", False, "top"),
    ("Rectangle", False, "bottom"),
    ("Number", False, "asMargin"),
    ("Margin", True, "fromNumber:"),
    ("Margin", True, "fromPoint:"),
    ("Margin", False, "fromPoint:"),
    ("Margin", False, "expandRectangle:"),
    ("Margin", False, "insetRectangle:"),
    ("Rectangle", True, "left:right:top:bottom:"),
    ("Rectangle", False, "width"),
    ("Rectangle", False, "height"),
    ("Rectangle", False, "extent"),
    ("Rectangle", False, "containsPoint:"),
    ("Rectangle", False, "intersects:"),
    ("Rectangle", False, "intersect:"),
    ("Rectangle", False, "merge:"),
    ("Rectangle", False, "translateBy:"),
    ("Rectangle", False, "insetBy:"),
    ("Rectangle", False, "expandBy:"),
    ("Rectangle", False, "="),
    ("Rectangle", True, "origin:corner:"),
    ("Rectangle", True, "origin:extent:"),

    # --- Collections, Dictionaries, Sets, Strings, Streams ---
    ("Association", True, "key:value:"),
    ("Association", False, "key:value:"),
    ("Association", False, "value:"),
    ("Association", False, "="),
    ("HashedCollection", False, "findElementOrNil:"),
    ("HashedCollection", False, "fullCheck"),
    ("HashedCollection", False, "atNewIndex:put:"),
    ("Dictionary", False, "scanFor:"),
    ("Dictionary", False, "at:"),
    ("Dictionary", False, "at:ifAbsent:"),
    ("Dictionary", False, "at:ifPresent:"),
    ("Dictionary", False, "at:ifAbsentPut:"),
    ("Dictionary", False, "at:put:"),
    ("Dictionary", False, "includesKey:"),
    ("Dictionary", False, "associationsDo:"),
    ("Dictionary", False, "keysAndValuesDo:"),
    ("Dictionary", False, "valuesDo:"),
    ("Dictionary", False, "do:"),
    ("IdentityDictionary", False, "scanFor:"),
    ("Set", False, "scanFor:"),
    ("Set", False, "includes:"),
    ("Set", False, "add:"),
    ("Set", False, "do:"),
    ("Collection", False, "inject:into:"),
    ("SequenceableCollection", False, "atAllPut:"),
    ("SequenceableCollection", False, "from:to:put:"),
    ("SequenceableCollection", False, "do:"),
    ("SequenceableCollection", False, "doWithIndex:"),
    ("SequenceableCollection", False, "withIndexDo:"),
    ("SequenceableCollection", False, "collect:"),
    ("SequenceableCollection", False, "inject:into:"),
    ("SequenceableCollection", False, "indexOf:startingAt:ifAbsent:"),
    ("SequenceableCollection", False, "includes:"),
    ("SequenceableCollection", False, "first"),
    ("SequenceableCollection", False, "last"),
    ("SequenceableCollection", False, "isEmpty"),
    ("SequenceableCollection", False, "copyFrom:to:"),
    ("SequenceableCollection", False, "="),
    ("OrderedCollection", False, "addLast:"),
    ("OrderedCollection", False, "add:"),
    ("OrderedCollection", False, "at:"),
    ("OrderedCollection", False, "at:put:"),
    ("OrderedCollection", False, "size"),
    ("OrderedCollection", False, "do:"),
    ("OrderedCollection", False, "isEmpty"),
    ("OrderedCollection", False, "resetTo:"),
    ("Interval", False, "do:"),
    ("Interval", False, "size"),
    ("Interval", False, "at:"),
    ("String", False, "="),
    ("String", False, "beginsWith:"),
    ("String", False, "endsWith:"),
    ("String", False, "findString:startingAt:caseSensitive:"),
    ("String", False, "indexOf:startingAt:ifAbsent:"),
    ("ByteString", False, "="),
    ("ByteString", False, "hash"),
    ("ByteSymbol", False, "="),
    ("PositionableStream", False, "atEnd"),
    ("PositionableStream", False, "peek"),
    ("PositionableStream", False, "position:"),
    ("ReadStream", False, "next"),
    ("WriteStream", False, "nextPut:"),
    ("WriteStream", False, "nextPutAll:"),
    ("WriteStream", False, "contents"),

    # --- GToolkit / Bloc / Sparta Hot Layout & Geometry ---
    ("BlBounds", False, "left:top:right:bottom:"),
    ("BlBounds", False, "origin:extent:"),
    ("BlBounds", False, "origin:corner:"),
    ("BlBounds", False, "width"),
    ("BlBounds", False, "height"),
    ("BlBounds", False, "extent"),
    ("BlBounds", False, "origin"),
    ("BlBounds", False, "corner"),
    ("BlBounds", False, "translateBy:"),
    ("BlBounds", False, "translateX:Y:"),
    ("BlBounds", False, "expandBy:"),
    ("BlBounds", False, "expandByNumber:"),
    ("BlBounds", False, "expandByPoint:"),
    ("BlBounds", False, "expandByMargin:"),
    ("BlBounds", False, "insetBy:"),
    ("BlBounds", False, "merge:"),
    ("BlBounds", False, "intersect:"),
    ("BlBounds", False, "intersects:"),
    ("BlBounds", False, "containsPoint:"),
    ("BlBounds", False, "asRectangle"),
    ("BlBounds", False, "bounds:"),
    ("BlBounds", False, "="),
    ("BlInsets", False, "width"),
    ("BlInsets", False, "height"),
    ("BlInsets", False, "expand:"),
    ("BlInsets", False, "inset:"),
    ("BlInsets", False, "top:right:bottom:left:"),
    ("BlMatrix2D", False, "transformBounds:"),
    ("BlMatrix2D", False, "transformX:Y:"),
    ("BlMatrix2D", False, "transformPoint:"),
    ("BlMatrix2D", False, "multiplyBy:"),
    ("BlMatrix2D", False, "translateByX:Y:"),
    ("BlMatrix2D", False, "scaleByX:Y:"),
    ("BlMatrix2D", False, "isIdentity"),
    ("BlMatrix2D", False, "isPureTranslation"),
    ("BlMeasurementSpec", False, "sizeFor:maxSize:"),
    ("BlMeasurementSpec", False, "isExact"),
    ("BlMeasurementSpec", False, "isAtMost"),
    ("BlMeasurementSpec", False, "isUnspecified"),
    ("BlMeasurementSpec", False, "="),
    ("BlChildrenArray", False, "do:"),
    ("BlElement", False, "childrenDo:"),
    ("BlElement", False, "hasChildren"),
    ("BlElement", False, "isAttachedToSceneGraph"),
    ("BlElement", False, "styles"),
    ("BlElement", False, "userData"),
    ("BlElement", False, "position"),
    ("BlElement", False, "extent"),
    ("BlElement", False, "width"),
    ("BlElement", False, "height"),
    ("PharoGToolkitParagraph", False, "measureLineWidth:"),
    ("PharoGToolkitParagraph", False, "computeLines"),
]

# Allowed declarative <llvmAotType:as:> types and loop hint limits (M4b/M5)
ALLOWED_AOT_TYPES: Tuple[str, ...] = (
    "SmallInteger",
    "SmallFloat64",
    "Array",
    "ByteArray",
    "ByteString",
    "Float32Array",
    "Float64Array",
    "WordArray",
)
ALLOWED_AOT_TYPE_SET = frozenset(ALLOWED_AOT_TYPES)
MIN_AOT_UNROLL = 1
MAX_AOT_UNROLL = 32
MAX_AOT_SPECIALIZATIONS = 4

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

# Bytecodes supported natively by lower_pass3_aot.py (from canonical.ll)
SUPPORTED_SIMPLE_OPS = set(
    list(range(0, 84))       # pushes + dup
    + list(range(88, 93))    # method returns (no block returns 93/94)
    + [95]                   # ext_nop
    + list(range(96, 176))   # special + literal sends
    + list(range(176, 217))  # short jumps, pop_store, pop
    + [226, 227, 228, 229, 231, 232, 233, 234, 235, 237, 238, 239, 240, 242, 243, 245, 249, 251, 252, 253]
)


def fnv1a_64(header_oop: int, bc_bytes: List[int]) -> int:
    h = 0xCBF29CE484222325
    prime = 0x100000001B3
    mask = 0xFFFFFFFFFFFFFFFF
    # Mix header_oop (8 bytes LE), bc_len (4 bytes LE), then bc_bytes
    for b in header_oop.to_bytes(8, "little"):
        h = ((h ^ b) * prime) & mask
    for b in len(bc_bytes).to_bytes(4, "little"):
        h = ((h ^ b) * prime) & mask
    for b in bc_bytes:
        h = ((h ^ b) * prime) & mask
    return h


def decode_and_validate_sistav1(bc: List[int], num_temps: int) -> Tuple[bool, str]:
    """Validate SistaV1 bytecode stream is closed, supported, and has consistent stack depth."""
    n = len(bc)
    if n == 0 or n > 1024:
        return False, f"len={n}"

    # Decode into instructions
    insns: Dict[int, Tuple[int, int, str, int, List[int]]] = {}
    pc = 0
    while pc < n:
        start_pc = pc
        ext_a = 0
        ext_b = 0
        has_ext_a = False
        has_ext_b = False
        while pc < n and bc[pc] in (224, 225):
            if pc + 1 >= n:
                return False, "truncated ext"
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
        if pc >= n:
            return False, "dangling ext"
        op = bc[pc]
        if op < 224:
            blen = (pc - start_pc) + 1
            raw_args = []
        elif op < 248:
            if pc + 1 >= n:
                return False, "truncated 2-byte"
            blen = (pc - start_pc) + 2
            raw_args = [bc[pc + 1]]
        else:
            if pc + 2 >= n:
                return False, "truncated 3-byte"
            blen = (pc - start_pc) + 3
            raw_args = [bc[pc + 1], bc[pc + 2]]

        # Validate supported op + extension combinations
        if op not in SUPPORTED_SIMPLE_OPS:
            return False, f"unsupported op {op}"
        if has_ext_a:
            # Allow extA on 226..228, 233, 234, 235, 240, 243, 249
            if op not in (226, 227, 228, 233, 234, 235, 240, 243, 249):
                return False, f"extA on op {op}"
            # Skip extA on 235/249 for simplicity (rare)
            if op in (235, 249):
                return False, f"extA on op {op}"
        if has_ext_b:
            # Allow extB on 232 (pushInt), 234 (extSend, extB in 0..31), 237 (jump), 238 (jumpTrue), 239 (jumpFalse)
            if op not in (232, 234, 237, 238, 239):
                return False, f"extB on op {op}"
            if op == 234 and not (0 <= ext_b <= 31):
                return False, f"extB ({ext_b}) out of range 0..31 on op 234"

        insns[start_pc] = (op, blen, f"{ext_a}:{ext_b}:{int(has_ext_a)}:{int(has_ext_b)}", start_pc + blen, raw_args)
        pc = start_pc + blen

    # Static stack depth & CFG closure verification
    # Special selector nargs (96..127)
    SPECIAL_NARGS = {
        96: 1, 97: 1, 98: 1, 99: 1, 100: 1, 101: 1, 102: 1, 103: 1,
        104: 1, 105: 1, 106: 1, 107: 1, 108: 1, 109: 1, 110: 1, 111: 1,
        112: 1, 113: 2, 114: 0, 115: 0, 116: 1, 117: 0, 118: 1, 119: 0,
        120: 1, 121: 0, 122: 1, 123: 1, 124: 0, 125: 1, 126: 0, 127: 0,
    }

    depth_at: Dict[int, int] = {0: 0}
    work = [0]
    while work:
        cur = work.pop()
        if cur not in insns:
            return False, f"bad target pc {cur}"
        op, blen, ext_s, nxt, rargs = insns[cur]
        ext_a_s, ext_b_s, hea_s, heb_s = ext_s.split(":")
        ext_a, ext_b = int(ext_a_s), int(ext_b_s)
        d = depth_at[cur]

        succs: List[int] = []
        if 0 <= op <= 83:
            d_out = d + 1
            succs = [nxt]
        elif 88 <= op <= 91:
            d_out = d
            succs = []
        elif op == 92:
            if d < 1:
                return False, "stack underflow on returnTop"
            d_out = d - 1
            succs = []
        elif op == 95:
            d_out = d
            succs = [nxt]
        elif 96 <= op <= 127:
            na = SPECIAL_NARGS[op]
            if d < na + 1:
                return False, f"underflow op {op}"
            d_out = d - na
            succs = [nxt]
        elif 128 <= op <= 143:
            if d < 1:
                return False, "underflow send0"
            d_out = d
            succs = [nxt]
        elif 144 <= op <= 159:
            if d < 2:
                return False, "underflow send1"
            d_out = d - 1
            succs = [nxt]
        elif 160 <= op <= 175:
            if d < 3:
                return False, "underflow send2"
            d_out = d - 2
            succs = [nxt]
        elif 176 <= op <= 183:
            d_out = d
            succs = [nxt + (op & 7) + 1]
        elif 184 <= op <= 199:
            if d < 1:
                return False, "underflow short cond jump"
            d_out = d - 1
            succs = [nxt, nxt + (op & 7) + 1]
        elif 200 <= op <= 216:
            if d < 1:
                return False, f"underflow pop/store {op}"
            d_out = d - 1
            succs = [nxt]
        elif op in (226, 227, 228, 229, 232, 233):
            d_out = d + 1
            succs = [nxt]
        elif op == 231:
            n_arr = rargs[0]
            k = n_arr & 127
            if n_arr > 127:
                if d < k:
                    return False, "underflow pushNewArray"
                d_out = d - k + 1
            else:
                d_out = d + 1
            succs = [nxt]
        elif op in (234, 235):
            if int(heb_s) and ext_b < 0:
                return False, f"negative extB ({ext_b}) on ext send {op}"
            if op == 234 and int(heb_s) and ext_b > 31:
                return False, f"extB ({ext_b}) > 31 on ext send 234"
            if op == 235 and int(heb_s) and ext_b >= 64:
                return False, f"directedSuperclassSend (extB={ext_b}) unsupported"
            b = rargs[0]
            na = (b & 7) + ((ext_b << 3) if int(heb_s) else 0)
            if d < na + 1:
                return False, f"underflow ext send {op}"
            d_out = d - na
            succs = [nxt]
        elif op == 237:
            off = rargs[0] + (ext_b << 8 if int(heb_s) else 0)
            d_out = d
            succs = [nxt + off]
        elif op in (238, 239):
            if d < 1:
                return False, f"underflow ext cond jump {op}"
            off = rargs[0] + (ext_b << 8 if int(heb_s) else 0)
            d_out = d - 1
            succs = [nxt, nxt + off]
        elif op in (240, 242):
            if d < 1:
                return False, f"underflow popStore {op}"
            d_out = d - 1
            succs = [nxt]
        elif op in (243, 245):
            if d < 1:
                return False, f"underflow store {op}"
            d_out = d
            succs = [nxt]
        elif op == 249:
            b2 = rargs[1]
            nc = b2 & 63
            pop_n = nc + (1 if (b2 & 128) else 0)
            if d < pop_n:
                return False, "underflow pushFullClosure"
            d_out = d - pop_n + 1
            succs = [nxt]
        elif op == 251:
            d_out = d + 1
            succs = [nxt]
        elif op == 252:
            if d < 1:
                return False, "underflow storeRemoteTemp"
            d_out = d
            succs = [nxt]
        elif op == 253:
            if d < 1:
                return False, "underflow popStoreRemoteTemp"
            d_out = d - 1
            succs = [nxt]
        else:
            return False, f"unhandled op {op}"

        if d_out > 48:
            return False, f"max stack depth {d_out} > 48"
        for s in succs:
            if s < 0 or s >= n:
                return False, f"out-of-bounds successor {s} (len={n})"
            if s in depth_at:
                if depth_at[s] != d_out:
                    return False, f"depth mismatch at pc {s}: {depth_at[s]} vs {d_out}"
            else:
                depth_at[s] = d_out
                work.append(s)

    return True, "ok"


def _target_matches(declared: str, requested: str) -> bool:
    if requested == "all":
        return True
    return declared == "all" or declared == requested


def _merge_targets(existing: str, incoming: str) -> str:
    if existing == incoming:
        return existing
    return "all"


def _validate_unroll_value(val: object) -> Tuple[Optional[int], Optional[str]]:
    if isinstance(val, bool) or not isinstance(val, int):
        return None, f"invalid unroll value (must be int in {MIN_AOT_UNROLL}..{MAX_AOT_UNROLL}): {val!r}"
    if val < MIN_AOT_UNROLL or val > MAX_AOT_UNROLL:
        return None, f"unroll value {val} outside allowed range {MIN_AOT_UNROLL}..{MAX_AOT_UNROLL}"
    return val, None


def _type_param_sort_key(k: str) -> Tuple[int, int]:
    """Canonical parameter key order matching llvm.st LLVMAOTProfileExporter:
    'self' first (0, -1), then numeric arg indices (1, int(k)) ascending.
    """
    if k == "self":
        return (0, -1)
    return (1, int(k))


def _canonical_types_dict(types_map: Dict[str, str]) -> Dict[str, str]:
    return {k: types_map[k] for k in sorted(types_map.keys(), key=_type_param_sort_key)}


def _canonical_type_sig(types_map: Dict[str, str]) -> Tuple[Tuple[str, str], ...]:
    return tuple((k, types_map[k]) for k in sorted(types_map.keys(), key=_type_param_sort_key))


def _validate_spec_types(types_obj: object, num_args: int) -> Tuple[Optional[Dict[str, str]], Optional[str]]:
    if not isinstance(types_obj, dict) or not types_obj:
        return None, "specialization 'types' must be a non-empty object"
    norm_types: Dict[str, str] = {}
    for k, v in types_obj.items():
        if not isinstance(k, str):
            return None, f"specialization param key must be string, got {k!r}"
        if k != "self":
            if not (k.isascii() and k.isdigit() and k == str(int(k))):
                return None, f"invalid specialization param key {k!r} (expected 'self' or '0'..'{num_args - 1}')"
            idx = int(k)
            if idx < 0 or idx >= num_args:
                return None, f"specialization param index {idx} out of range for num_args={num_args}"
        if not isinstance(v, str) or v not in ALLOWED_AOT_TYPE_SET:
            return None, f"invalid specialization type {v!r} for param {k!r} (allowed: {', '.join(ALLOWED_AOT_TYPES)})"
        norm_types[k] = v
    return _canonical_types_dict(norm_types), None


def _validate_specialization(sp: object, num_args: int) -> Tuple[Optional[dict], Optional[str]]:
    if not isinstance(sp, dict):
        return None, "specialization entry must be an object"
    unknown_keys = set(sp.keys()) - {"types", "unroll", "vectorize", "sources"}
    if unknown_keys:
        return None, f"unknown specialization keys: {sorted(unknown_keys)}"
    if "types" not in sp:
        return None, "specialization missing required 'types'"
    norm_types, err = _validate_spec_types(sp["types"], num_args)
    if err is not None:
        return None, err
    rec: dict = {"types": norm_types}
    if "unroll" in sp and sp["unroll"] is not None:
        u, uerr = _validate_unroll_value(sp["unroll"])
        if uerr is not None:
            return None, uerr
        rec["unroll"] = u
    if "vectorize" in sp and sp["vectorize"] is not None:
        if not isinstance(sp["vectorize"], bool):
            return None, f"invalid specialization vectorize flag (must be bool): {sp['vectorize']!r}"
        if sp["vectorize"]:
            rec["vectorize"] = True
    if "sources" in sp and sp["sources"] is not None:
        if not isinstance(sp["sources"], list) or not all(isinstance(s, str) and s for s in sp["sources"]):
            return None, "specialization 'sources' must be a list of non-empty strings"
        rec["sources"] = sorted(set(sp["sources"]))
    return rec, None


def _spec_sort_key(sig: Tuple[Tuple[str, str], ...]) -> Tuple[int, Tuple[Tuple[int, int, str], ...]]:
    return (
        -len(sig),
        tuple((0 if k == "self" else 1, -1 if k == "self" else int(k), v) for k, v in sig),
    )


def _merge_unroll_hint(
    cur_val: Optional[int], cur_conflict: bool, incoming: Optional[int]
) -> Tuple[Optional[int], bool, bool]:
    """Commutative & associative lattice merge for loop unroll hints.
    Absent (None) means 'no opinion'; two distinct concrete ints conflict and drop permanently.
    Returns (new_val, new_conflict, just_conflicted).
    """
    if incoming is None:
        return cur_val, cur_conflict, False
    if cur_conflict:
        return None, True, False
    if cur_val is None:
        return incoming, False, False
    if cur_val == incoming:
        return cur_val, False, False
    return None, True, True


def _validate_known_send_literals(
    raw: object, num_literals: int, method_name: str
) -> Optional[List[List[object]]]:
    """Validate and normalize optional 'known_send_literals' field.
    Returns sorted deduplicated [[idx, sel], ...] (possibly empty), or None if malformed (with warning).
    """
    if not isinstance(raw, list):
        print(
            f"  [warn] {method_name}: malformed known_send_literals (expected list); dropping field",
            file=sys.stderr,
        )
        return None
    by_idx: Dict[int, str] = {}
    for item in raw:
        if not isinstance(item, (list, tuple)) or len(item) != 2:
            print(
                f"  [warn] {method_name}: malformed known_send_literals entry {item!r}; dropping field",
                file=sys.stderr,
            )
            return None
        idx, sel = item[0], item[1]
        if isinstance(idx, bool) or not isinstance(idx, int) or idx < 0 or idx >= num_literals:
            print(
                f"  [warn] {method_name}: out-of-range known_send_literals index {idx!r} (num_literals={num_literals}); dropping field",
                file=sys.stderr,
            )
            return None
        if not isinstance(sel, str) or sel not in KNOWN_SEND_KINDS:
            print(
                f"  [warn] {method_name}: unknown known_send_literals selector {sel!r}; dropping field",
                file=sys.stderr,
            )
            return None
        if idx in by_idx and by_idx[idx] != sel:
            print(
                f"  [warn] {method_name}: conflicting known_send_literals at idx {idx} ({by_idx[idx]!r} vs {sel!r}); dropping field",
                file=sys.stderr,
            )
            return None
        by_idx[idx] = sel
    return [[idx, by_idx[idx]] for idx in sorted(by_idx.keys())]


def _validate_and_normalize_entry(it: dict) -> Tuple[Optional[dict], Optional[str]]:
    """Validate a profile JSON entry against its header_oop and bytecodes, returning a normalized copy."""
    try:
        raw_hd = it["header_oop"]
        header_oop = int(raw_hd, 16) if isinstance(raw_hd, str) else int(raw_hd)
        bc = [int(b) for b in it["bytecodes"]]
    except (KeyError, TypeError, ValueError) as exc:
        return None, f"malformed header_oop/bytecodes: {exc}"

    if header_oop < 0 or header_oop > 0xFFFFFFFFFFFFFFFF:
        return None, f"header_oop out of u64 range: {header_oop:#x}"
    if (header_oop & 7) != 1:
        return None, f"header_oop missing Spur64 SmallInteger tag: {header_oop:#x}"
    if (header_oop >> 63) != 1:
        return None, "header_oop signFlag != 1 (not SistaV1)"
    if (header_oop & 0x80000) != 0:
        return None, "header_oop has primitive bit set"
    if any(b < 0 or b > 255 for b in bc):
        return None, "bytecode value outside 0..255"

    exp_args = (header_oop >> 27) & 0xF
    exp_temps = (header_oop >> 21) & 0x3F
    exp_lits = (header_oop >> 3) & 0x7FFF
    exp_bc_start = (header_oop & 0x3FFF8) + 16
    exp_bc_len = len(bc)
    exp_hash = f"0x{fnv1a_64(header_oop, bc):016x}"
    exp_hd_hex = f"0x{header_oop:016x}"

    for field, expected in (
        ("num_args", exp_args),
        ("num_temps", exp_temps),
        ("num_literals", exp_lits),
        ("bc_start", exp_bc_start),
        ("bc_len", exp_bc_len),
    ):
        if field in it and int(it[field]) != expected:
            return None, f"{field} mismatch: got {it[field]}, expected {expected} from header_oop"
    if "fnv1a_64" in it:
        try:
            got_hash_int = int(str(it["fnv1a_64"]), 16)
        except ValueError:
            return None, f"invalid fnv1a_64: {it['fnv1a_64']!r}"
        if f"0x{got_hash_int:016x}" != exp_hash:
            return None, f"fnv1a_64 mismatch: got {it['fnv1a_64']}, expected {exp_hash}"

    aot_target = it.get("aot_target", "all")
    if aot_target not in ("all", "native", "wasm"):
        return None, f"invalid aot_target: {aot_target!r}"

    aot_unroll: Optional[int] = None
    if "aot_unroll" in it and it["aot_unroll"] is not None:
        aot_unroll, uerr = _validate_unroll_value(it["aot_unroll"])
        if uerr is not None:
            return None, uerr

    aot_vectorize = False
    if "aot_vectorize" in it and it["aot_vectorize"] is not None:
        if not isinstance(it["aot_vectorize"], bool):
            return None, f"invalid aot_vectorize (must be bool): {it['aot_vectorize']!r}"
        aot_vectorize = it["aot_vectorize"]

    norm_specs: List[dict] = []
    if "specializations" in it and it["specializations"] is not None:
        if not isinstance(it["specializations"], list):
            return None, "'specializations' must be a list"
        spec_by_sig: Dict[Tuple[Tuple[str, str], ...], dict] = {}
        for raw_sp in it["specializations"]:
            sp, serr = _validate_specialization(raw_sp, exp_args)
            if serr is not None:
                return None, serr
            sig = _canonical_type_sig(sp["types"])
            if sig not in spec_by_sig:
                spec_by_sig[sig] = {
                    "types": dict(sig),
                    "sources": set(sp.get("sources", [])),
                    "unroll": sp.get("unroll"),
                    "unroll_conflict": False,
                    "vectorize": bool(sp.get("vectorize", False)),
                }
            else:
                cur = spec_by_sig[sig]
                cur["sources"] |= set(sp.get("sources", []))
                in_u = sp.get("unroll")
                in_v = bool(sp.get("vectorize", False))
                new_u, new_uc, conflicted = _merge_unroll_hint(cur["unroll"], cur["unroll_conflict"], in_u)
                if conflicted:
                    print(
                        f"  [warn] {it.get('name', '<unnamed>')} spec {dict(sig)}: conflicting unroll ({cur['unroll']!r} vs {in_u!r}); dropping hint",
                        file=sys.stderr,
                    )
                cur["unroll"] = new_u
                cur["unroll_conflict"] = new_uc
                cur["vectorize"] = cur["vectorize"] or in_v
        ordered_sigs = sorted(spec_by_sig.keys(), key=_spec_sort_key)
        if len(ordered_sigs) > MAX_AOT_SPECIALIZATIONS:
            print(
                f"  [warn] {it.get('name', '<unnamed>')}: capping specializations from {len(ordered_sigs)} to {MAX_AOT_SPECIALIZATIONS}",
                file=sys.stderr,
            )
            ordered_sigs = ordered_sigs[:MAX_AOT_SPECIALIZATIONS]
        for sig in ordered_sigs:
            cur = spec_by_sig[sig]
            srec: dict = {"types": dict(sig)}
            if not cur["unroll_conflict"] and cur["unroll"] is not None:
                srec["unroll"] = cur["unroll"]
            if cur["vectorize"]:
                srec["vectorize"] = True
            if cur["sources"]:
                srec["sources"] = sorted(cur["sources"])
            norm_specs.append(srec)

    norm_ksels: Optional[List[List[object]]] = None
    if "known_send_literals" in it and it["known_send_literals"] is not None:
        norm_ksels = _validate_known_send_literals(
            it["known_send_literals"], exp_lits, str(it.get("name", "<unnamed>"))
        )

    ok, reason = decode_and_validate_sistav1(bc, exp_temps)
    if not ok:
        return None, reason

    norm = dict(it)
    norm["header_oop"] = exp_hd_hex
    norm["num_args"] = exp_args
    norm["num_temps"] = exp_temps
    norm["num_literals"] = exp_lits
    norm["bc_start"] = exp_bc_start
    norm["bc_len"] = exp_bc_len
    norm["fnv1a_64"] = exp_hash
    norm["bytecodes"] = bc
    if aot_target == "all":
        norm.pop("aot_target", None)
    else:
        norm["aot_target"] = aot_target
    if aot_unroll is not None:
        norm["aot_unroll"] = aot_unroll
    else:
        norm.pop("aot_unroll", None)
    if aot_vectorize:
        norm["aot_vectorize"] = True
    else:
        norm.pop("aot_vectorize", None)
    if norm_specs:
        norm["specializations"] = norm_specs
    else:
        norm.pop("specializations", None)
    if norm_ksels:
        norm["known_send_literals"] = norm_ksels
    else:
        norm.pop("known_send_literals", None)
    return norm, None


def extract_from_image(
    vm_path: str,
    image_path: str,
    img_tag: str,
    include_curated: bool = True,
    include_pragmas: bool = True,
    target_filter: str = "all",
    skipped_out: Optional[List[dict]] = None,
) -> List[dict]:
    def _record_skip(name: str, reason: str) -> None:
        if skipped_out is not None:
            skipped_out.append({"name": name, "reason": reason})

    known_sels_st = " ".join(f"#'{s}'" for s in KNOWN_SEND_KINDS.keys())
    lines_st = [
        "| out specs seen emitMethod pragmaMethods tab allowedTypes knownSels |",
        "tab := Character tab.",
        "allowedTypes := #( #SmallInteger #SmallFloat64 #Array #ByteArray #ByteString #Float32Array #Float64Array #WordArray ).",
        f"knownSels := #( {known_sels_st} ).",
        "out := WriteStream on: String new.",
        "seen := IdentitySet new.",
        "emitMethod := [ :cls :m :aotTarget |",
        "  (m notNil and: [ (seen includes: m) not ]) ifTrue: [",
        "    m primitive = 0",
        "      ifTrue: [",
        "        | isMeta clsName typePs unrollPs vecPs hintErr typeMap unrollVal vecVal hintJson kselStr |",
        "        seen add: m.",
        "        isMeta := cls isMeta.",
        "        clsName := cls instanceSide name asString.",
        "        typePs := m pragmas select: [ :p | p selector == #llvmAotType:as: ].",
        "        unrollPs := m pragmas select: [ :p | p selector == #llvmAotUnroll: ].",
        "        vecPs := m pragmas select: [ :p | p selector == #llvmAotVectorize ].",
        "        hintErr := nil.",
        "        typeMap := Dictionary new.",
        "        unrollVal := nil.",
        "        vecVal := false.",
        "        unrollPs size > 1 ifTrue: [ hintErr := 'duplicate <llvmAotUnroll:> pragma' ].",
        "        (hintErr isNil and: [ unrollPs size = 1 ]) ifTrue: [",
        "          | u |",
        "          u := unrollPs first arguments first.",
        "          ((u isKindOf: SmallInteger) and: [ u >= 1 and: [ u <= 32 ] ])",
        "            ifTrue: [ unrollVal := u ]",
        "            ifFalse: [ hintErr := 'invalid <llvmAotUnroll:> value ' , u printString ] ].",
        "        (hintErr isNil and: [ vecPs size > 1 ]) ifTrue: [ hintErr := 'duplicate <llvmAotVectorize> pragma' ].",
        "        (hintErr isNil and: [ vecPs size = 1 ]) ifTrue: [ vecVal := true ].",
        "        (hintErr isNil and: [ typePs notEmpty ]) ifTrue: [",
        "          | argNames |",
        "          argNames := [ m ast arguments collect: [ :a | a name asSymbol ] ] on: Error do: [ #() ].",
        "          typePs do: [ :tp |",
        "            hintErr isNil ifTrue: [",
        "              | pName tName pKey aIdx |",
        "              pName := tp arguments first.",
        "              tName := tp arguments second.",
        "              (pName isSymbol and: [ tName isSymbol ])",
        "                ifFalse: [ hintErr := 'non-symbol <llvmAotType:as:> argument' ]",
        "                ifTrue: [",
        "                  (allowedTypes identityIncludes: tName)",
        "                    ifFalse: [ hintErr := 'unsupported <llvmAotType:as:> type ' , tName printString ]",
        "                    ifTrue: [",
        "                      pName == #self",
        "                        ifTrue: [ pKey := 'self' ]",
        "                        ifFalse: [",
        "                          aIdx := argNames indexOf: pName ifAbsent: [ 0 ].",
        "                          aIdx = 0",
        "                            ifTrue: [ hintErr := 'unknown or non-argument param ' , pName printString , ' in <llvmAotType:as:>' ]",
        "                            ifFalse: [ pKey := (aIdx - 1) asString ] ].",
        "                      (hintErr isNil and: [ typeMap includesKey: pKey ])",
        "                        ifTrue: [ hintErr := 'duplicate <llvmAotType:as:> for ' , pName asString ].",
        "                      hintErr isNil ifTrue: [ typeMap at: pKey put: tName asString ] ] ] ] ] ].",
        "        hintErr notNil",
        "          ifTrue: [",
        "            out nextPutAll: 'AOTS'; nextPut: tab;",
        "              nextPutAll: cls name asString; nextPutAll: '>>#'; nextPutAll: m selector asString; nextPut: tab;",
        "              nextPutAll: hintErr; lf ]",
        "          ifFalse: [",
        "            hintJson := String streamContents: [ :hs |",
        "              | needComma |",
        "              needComma := false.",
        "              hs nextPut: ${.",
        "              typeMap notEmpty ifTrue: [",
        "                | tKeys |",
        "                hs nextPutAll: '\"types\":{'.",
        "                tKeys := typeMap keys asArray sorted: [ :a :b |",
        "                  a = b ifTrue: [ true ] ifFalse: [",
        "                    a = 'self' ifTrue: [ true ] ifFalse: [",
        "                      b = 'self' ifTrue: [ false ] ifFalse: [ a asInteger <= b asInteger ] ] ] ].",
        "                1 to: tKeys size do: [ :ti |",
        "                  | tk |",
        "                  ti > 1 ifTrue: [ hs nextPut: $, ].",
        "                  tk := tKeys at: ti.",
        "                  hs nextPut: $\"; nextPutAll: tk; nextPutAll: '\":\"'; nextPutAll: (typeMap at: tk); nextPut: $\" ].",
        "                hs nextPut: $}.",
        "                needComma := true ].",
        "              unrollVal notNil ifTrue: [",
        "                needComma ifTrue: [ hs nextPut: $, ].",
        "                hs nextPutAll: '\"unroll\":'; nextPutAll: unrollVal asString.",
        "                needComma := true ].",
        "              vecVal ifTrue: [",
        "                needComma ifTrue: [ hs nextPut: $, ].",
        "                hs nextPutAll: '\"vectorize\":true' ].",
        "              hs nextPut: $} ].",
        "            kselStr := String streamContents: [ :ks |",
        "              | first litMax |",
        "              first := true.",
        "              litMax := (m numLiterals - 2) max: 0.",
        "              1 to: litMax do: [ :li |",
        "                | lit |",
        "                lit := m literalAt: li.",
        "                (lit isSymbol and: [ knownSels identityIncludes: lit ]) ifTrue: [",
        "                  first ifFalse: [ ks nextPut: $, ].",
        "                  ks nextPutAll: (li - 1) asString; nextPut: $:; nextPutAll: lit asString.",
        "                  first := false ] ] ].",
        "            out nextPutAll: 'AOTM'; nextPut: tab;",
        "              nextPutAll: clsName; nextPut: tab;",
        "              nextPutAll: (isMeta ifTrue: ['1'] ifFalse: ['0']); nextPut: tab;",
        "              nextPutAll: m selector asString; nextPut: tab;",
        "              nextPutAll: m header asString; nextPut: tab;",
        "              nextPutAll: m numArgs asString; nextPut: tab;",
        "              nextPutAll: m numTemps asString; nextPut: tab;",
        "              nextPutAll: m numLiterals asString; nextPut: tab;",
        "              nextPutAll: m initialPC asString; nextPut: tab;",
        "              nextPutAll: m endPC asString; nextPut: tab;",
        "              nextPutAll: m basicSize asString; nextPut: tab.",
        "            m initialPC to: m endPC do: [ :i |",
        "              i > m initialPC ifTrue: [ out nextPut: $, ].",
        "              out nextPutAll: (m at: i) asString ].",
        "            out nextPut: tab; nextPutAll: aotTarget; nextPut: tab; nextPutAll: hintJson; nextPut: tab; nextPutAll: kselStr; lf ] ]",
        "      ifFalse: [",
        "        out nextPutAll: 'AOTS'; nextPut: tab;",
        "          nextPutAll: cls name asString; nextPutAll: '>>#'; nextPutAll: m selector asString; nextPut: tab;",
        "          nextPutAll: 'primitive '; nextPutAll: m primitive asString; lf ] ] ].",
    ]
    if include_curated:
        lines_st.append("specs := {")
        for cls_name, is_meta, sel in CURATED_METHODS:
            sel_esc = sel.replace("'", "''")
            meta_str = "true" if is_meta else "false"
            lines_st.append(f"  {{ '{cls_name}'. {meta_str}. '{sel_esc}' }}.")
        lines_st.extend([
            "}.",
            "specs do: [ :sp |",
            "  | cls m |",
            "  cls := Smalltalk at: sp first asSymbol ifAbsent: [ nil ].",
            "  cls ifNotNil: [",
            "    sp second ifTrue: [ cls := cls class ].",
            "    m := cls compiledMethodAt: sp third asSymbol ifAbsent: [ nil ].",
            "    (m notNil and: [ m primitive = 0 ]) ifTrue: [",
            "      emitMethod value: cls value: m value: 'all' ] ] ].",
            "Stdio stdout nextPutAll: out contents; flush.",
            "out := WriteStream on: String new.",
        ])
    if include_pragmas:
        lines_st.extend([
            "pragmaMethods := OrderedCollection new.",
            "Smalltalk globals allClassesAndTraits do: [ :ct |",
            "  [ { ct. ct classSide } do: [ :beh |",
            "    beh localMethods do: [ :m |",
            "      | ps |",
            "      ps := m pragmas select: [ :p | p selector == #llvmAot or: [ p selector == #llvmAot: ] ].",
            "      ps notEmpty ifTrue: [",
            "        ps size > 1",
            "          ifTrue: [",
            "            out nextPutAll: 'AOTS'; nextPut: tab;",
            "              nextPutAll: beh name asString; nextPutAll: '>>#'; nextPutAll: m selector asString; nextPut: tab;",
            "              nextPutAll: 'duplicate <llvmAot> pragma'; lf ]",
            "          ifFalse: [",
            "            | p tgt |",
            "            p := ps first.",
            "            tgt := p selector == #llvmAot ifTrue: [ #all ] ifFalse: [ p arguments first ].",
            "            (#( #all #native #wasm ) includes: tgt)",
            "              ifTrue: [ pragmaMethods add: { beh. m. tgt asString } ]",
            "              ifFalse: [",
            "                out nextPutAll: 'AOTS'; nextPut: tab;",
            "                  nextPutAll: beh name asString; nextPutAll: '>>#'; nextPutAll: m selector asString; nextPut: tab;",
            "                  nextPutAll: 'invalid <llvmAot:> target '; nextPutAll: tgt printString; lf ] ] ] ] ] ]",
            "    on: Error do: [ :ex |",
            "      | msg |",
            "      msg := [ ex description asString ] on: Error do: [ ex class name asString ].",
            "      msg := ((msg copyReplaceAll: String cr with: ' ') copyReplaceAll: String lf with: ' ') copyReplaceAll: (String with: tab) with: ' '.",
            "      out nextPutAll: 'AOTS'; nextPut: tab;",
            "        nextPutAll: ([ ct name asString ] on: Error do: [ '<unknown>' ]); nextPut: tab;",
            "        nextPutAll: 'scan error: '; nextPutAll: msg; lf ] ].",
            "pragmaMethods := pragmaMethods sorted: [ :a :b |",
            "  (a first name asString , '>>#' , a second selector asString) <= (b first name asString , '>>#' , b second selector asString) ].",
            "pragmaMethods do: [ :rec |",
            "  emitMethod value: rec first value: rec second value: rec third ].",
        ])
    lines_st.extend([
        "Stdio stdout nextPutAll: out contents; flush.",
        "Smalltalk snapshot: false andQuit: true.",
    ])

    with tempfile.NamedTemporaryFile("w", suffix=".st", delete=False) as tf:
        tf.write("\n".join(lines_st) + "\n")
        st_path = tf.name

    try:
        res = subprocess.run(
            [vm_path, "--headless", image_path, "--no-default-preferences", "st", st_path],
            capture_output=True,
            text=True,
            timeout=60,
            check=False,
        )
    finally:
        os.unlink(st_path)

    if res.returncode != 0:
        err_tail = (res.stderr or res.stdout or "").strip()[-400:]
        raise RuntimeError(f"VM extraction failed for {img_tag} (rc={res.returncode}): {err_tail}")

    extracted = []
    for ln in res.stdout.splitlines():
        if ln.startswith("AOTS\t"):
            sp = ln.split("\t", 2)
            if len(sp) >= 3:
                print(f"  [skip {img_tag}] {sp[1]}: {sp[2]}", file=sys.stderr)
                _record_skip(sp[1], sp[2])
            continue
        if not ln.startswith("AOTM\t"):
            continue
        parts = ln.split("\t")
        if len(parts) not in (13, 14, 15):
            _record_skip("<malformed AOTM>", f"unexpected field count {len(parts)}")
            continue
        (
            _,
            cls_name,
            is_meta,
            sel,
            hd_s,
            na_s,
            nt_s,
            nl_s,
            init_pc_s,
            end_pc_s,
            bsz_s,
            bc_s,
            aot_target,
        ) = parts[:13]
        hints_raw = parts[13].strip() if len(parts) >= 14 else ""
        ksel_raw = parts[14].strip() if len(parts) >= 15 else ""
        name = f"{cls_name}{' class' if is_meta == '1' else ''}>>#{sel}"
        if aot_target not in ("all", "native", "wasm"):
            reason = f"invalid aot_target {aot_target!r}"
            print(f"  [skip {img_tag}] {name}: {reason}", file=sys.stderr)
            _record_skip(name, reason)
            continue
        if not _target_matches(aot_target, target_filter):
            continue
        hd_int = int(hd_s)
        na = int(na_s)
        nt = int(nt_s)
        nl = int(nl_s)
        init_pc = int(init_pc_s)
        end_pc = int(end_pc_s)
        bsz = int(bsz_s)
        bc = [int(x) for x in bc_s.split(",") if x]
        # Verify Pharo 5-byte trailer convention
        if bsz - end_pc != 5:
            reason = f"non-5-byte trailer (basicSize={bsz}, endPC={end_pc})"
            print(f"  [skip {img_tag}] {name}: {reason}", file=sys.stderr)
            _record_skip(name, reason)
            continue
        header_oop = ((hd_int << 3) & 0xFFFFFFFFFFFFFFFF) | 1
        bc_start = (header_oop & 0x3FFF8) + 16
        if bc_start != init_pc + 7:
            reason = f"bc_start mismatch (bc_start={bc_start}, initialPC={init_pc})"
            print(f"  [skip {img_tag}] {name}: {reason}", file=sys.stderr)
            _record_skip(name, reason)
            continue
        # Only pure Smalltalk SistaV1 methods (signFlag=1, hasPrim=0)
        if (header_oop >> 63) != 1 or (header_oop & 0x80000) != 0:
            reason = "not pure Smalltalk SistaV1 (signFlag!=1 or hasPrim!=0)"
            print(f"  [skip {img_tag}] {name}: {reason}", file=sys.stderr)
            _record_skip(name, reason)
            continue
        ok, reason = decode_and_validate_sistav1(bc, nt)
        if not ok:
            print(f"  [skip {img_tag}] {name}: {reason}", file=sys.stderr)
            _record_skip(name, reason)
            continue
        entry = {
            "name": name,
            "source": img_tag,
            "header_oop": f"0x{header_oop:016x}",
            "num_args": na,
            "num_temps": nt,
            "num_literals": nl,
            "bc_start": bc_start,
            "bc_len": len(bc),
            "fnv1a_64": f"0x{fnv1a_64(header_oop, bc):016x}",
            "bytecodes": bc,
        }
        if aot_target != "all":
            entry["aot_target"] = aot_target
        if hints_raw and hints_raw != "{}":
            try:
                hints = json.loads(hints_raw)
            except json.JSONDecodeError as exc:
                reason = f"malformed hints JSON: {exc}"
                print(f"  [skip {img_tag}] {name}: {reason}", file=sys.stderr)
                _record_skip(name, reason)
                continue
            if not isinstance(hints, dict):
                reason = "hints JSON must be object"
                print(f"  [skip {img_tag}] {name}: {reason}", file=sys.stderr)
                _record_skip(name, reason)
                continue
            h_types = hints.get("types")
            h_unroll = hints.get("unroll")
            h_vec = hints.get("vectorize", False)
            if h_unroll is not None:
                h_unroll, uerr = _validate_unroll_value(h_unroll)
                if uerr is not None:
                    print(f"  [skip {img_tag}] {name}: {uerr}", file=sys.stderr)
                    _record_skip(name, uerr)
                    continue
            if not isinstance(h_vec, bool):
                reason = f"invalid vectorize flag {h_vec!r}"
                print(f"  [skip {img_tag}] {name}: {reason}", file=sys.stderr)
                _record_skip(name, reason)
                continue
            if h_types:
                norm_types, terr = _validate_spec_types(h_types, na)
                if terr is not None:
                    print(f"  [skip {img_tag}] {name}: {terr}", file=sys.stderr)
                    _record_skip(name, terr)
                    continue
                spec_rec: dict = {"types": norm_types}
                if h_unroll is not None:
                    spec_rec["unroll"] = h_unroll
                if h_vec:
                    spec_rec["vectorize"] = True
                spec_rec["sources"] = [img_tag]
                entry["specializations"] = [spec_rec]
            else:
                if h_unroll is not None:
                    entry["aot_unroll"] = h_unroll
                if h_vec:
                    entry["aot_vectorize"] = True
        if ksel_raw:
            raw_pairs = []
            ksel_ok = True
            for tok in ksel_raw.split(","):
                if ":" not in tok:
                    ksel_ok = False
                    break
                idx_s, ksel_name = tok.split(":", 1)
                try:
                    raw_pairs.append([int(idx_s), ksel_name])
                except ValueError:
                    ksel_ok = False
                    break
            if ksel_ok:
                norm_ksels = _validate_known_send_literals(raw_pairs, nl, name)
                if norm_ksels:
                    entry["known_send_literals"] = norm_ksels
            else:
                print(
                    f"  [warn {img_tag}] {name}: malformed known_send_literals field {ksel_raw!r}; dropping field",
                    file=sys.stderr,
                )
        extracted.append(entry)
    return extracted


def sanitize_id(name: str, idx: int) -> str:
    s = re.sub(r"[^a-zA-Z0-9]+", "_", name).strip("_")
    return f"m{idx:03d}_{s[:48]}"


def _merge_entry(
    by_key: Dict[Tuple[str, Tuple[int, ...]], dict],
    order: List[Tuple[str, Tuple[int, ...]]],
    it: dict,
    sources: List[str],
    aliases: List[str],
    from_image: bool = False,
) -> None:
    key = (it["header_oop"], tuple(it["bytecodes"]))
    incoming_tgt = it.get("aot_target", "all")
    in_gen_u = it.get("aot_unroll")
    in_gen_v = bool(it.get("aot_vectorize", False))
    in_specs = it.get("specializations") or []
    in_ksel_raw = it.get("known_send_literals")
    in_ksel_set: Optional[Set[Tuple[int, str]]] = (
        {(int(p[0]), str(p[1])) for p in in_ksel_raw}
        if in_ksel_raw is not None
        else None
    )

    if key not in by_key:
        entry = dict(it)
        entry["sources"] = sorted(set(sources))
        entry["aliases"] = sorted(set(aliases))
        entry.pop("source", None)
        entry.pop("aot_unroll", None)
        entry.pop("aot_vectorize", None)
        entry.pop("specializations", None)
        entry.pop("known_send_literals", None)
        if incoming_tgt == "all":
            entry.pop("aot_target", None)
        else:
            entry["aot_target"] = incoming_tgt
        entry["_from_image"] = from_image
        entry["_gen_unroll"] = in_gen_u
        entry["_gen_unroll_conflict"] = False
        entry["_gen_vec"] = in_gen_v
        entry["_ksel_set"] = set(in_ksel_set) if in_ksel_set is not None else None
        spec_by_sig: Dict[Tuple[Tuple[str, str], ...], dict] = {}
        for sp in in_specs:
            sig = _canonical_type_sig(sp["types"])
            sp_srcs = set(sp.get("sources") or sources)
            spec_by_sig[sig] = {
                "types": dict(sig),
                "sources": sp_srcs,
                "unroll": sp.get("unroll"),
                "unroll_conflict": False,
                "vectorize": bool(sp.get("vectorize", False)),
            }
        entry["_spec_by_sig"] = spec_by_sig
        by_key[key] = entry
        order.append(key)
    else:
        e = by_key[key]
        e["sources"] = sorted(set(e["sources"]) | set(sources))
        e["aliases"] = sorted(set(e["aliases"]) | set(aliases))
        if not e["_from_image"] and not from_image:
            # Canonical order-independent name when merging profiles without --image
            if it["name"] < e["name"]:
                e["name"] = it["name"]
        merged_tgt = _merge_targets(e.get("aot_target", "all"), incoming_tgt)
        if merged_tgt == "all":
            e.pop("aot_target", None)
        else:
            e["aot_target"] = merged_tgt

        # Order-independent merge of generic-body loop hints:
        # Absent (None / False) = no opinion; distinct concrete unroll values conflict & drop permanently;
        # vectorize = union of opt-in booleans.
        new_gu, new_guc, g_conf = _merge_unroll_hint(e["_gen_unroll"], e["_gen_unroll_conflict"], in_gen_u)
        if g_conf:
            print(
                f"  [warn merge] {e['name']}: conflicting aot_unroll ({e['_gen_unroll']!r} vs {in_gen_u!r}); dropping hint",
                file=sys.stderr,
            )
        e["_gen_unroll"] = new_gu
        e["_gen_unroll_conflict"] = new_guc
        e["_gen_vec"] = e["_gen_vec"] or in_gen_v
        # Order-independent intersection merge of known_send_literals (absent = no opinion)
        if in_ksel_set is not None:
            if e["_ksel_set"] is None:
                e["_ksel_set"] = set(in_ksel_set)
            else:
                e["_ksel_set"] = e["_ksel_set"] & in_ksel_set

        # Order-independent merge of specializations (union by exact types signature)
        spec_by_sig = e["_spec_by_sig"]
        for sp in in_specs:
            sig = _canonical_type_sig(sp["types"])
            sp_srcs = set(sp.get("sources") or sources)
            sp_u = sp.get("unroll")
            sp_v = bool(sp.get("vectorize", False))
            if sig not in spec_by_sig:
                spec_by_sig[sig] = {
                    "types": dict(sig),
                    "sources": sp_srcs,
                    "unroll": sp_u,
                    "unroll_conflict": False,
                    "vectorize": sp_v,
                }
            else:
                cur = spec_by_sig[sig]
                cur["sources"] |= sp_srcs
                new_su, new_suc, s_conf = _merge_unroll_hint(cur["unroll"], cur["unroll_conflict"], sp_u)
                if s_conf:
                    print(
                        f"  [warn merge] {e['name']} spec {dict(sig)}: conflicting unroll ({cur['unroll']!r} vs {sp_u!r}); dropping hint",
                        file=sys.stderr,
                    )
                cur["unroll"] = new_su
                cur["unroll_conflict"] = new_suc
                cur["vectorize"] = cur["vectorize"] or sp_v


def _finalize_entry(e: dict) -> dict:
    gen_u = e.pop("_gen_unroll", None)
    gen_u_conf = e.pop("_gen_unroll_conflict", False)
    gen_v = e.pop("_gen_vec", False)
    ksel_set: Optional[Set[Tuple[int, str]]] = e.pop("_ksel_set", None)
    spec_by_sig: Dict[Tuple[Tuple[str, str], ...], dict] = e.pop("_spec_by_sig", {})
    e.pop("_from_image", None)

    if not gen_u_conf and gen_u is not None:
        e["aot_unroll"] = gen_u
    else:
        e.pop("aot_unroll", None)
    if gen_v:
        e["aot_vectorize"] = True
    else:
        e.pop("aot_vectorize", None)

    if spec_by_sig:
        ordered_sigs = sorted(spec_by_sig.keys(), key=_spec_sort_key)
        if len(ordered_sigs) > MAX_AOT_SPECIALIZATIONS:
            print(
                f"  [warn merge] {e['name']}: capping specializations from {len(ordered_sigs)} to {MAX_AOT_SPECIALIZATIONS}",
                file=sys.stderr,
            )
            ordered_sigs = ordered_sigs[:MAX_AOT_SPECIALIZATIONS]
        specs_out: List[dict] = []
        for sig in ordered_sigs:
            cur = spec_by_sig[sig]
            rec: dict = {"types": dict(sig)}
            if not cur["unroll_conflict"] and cur["unroll"] is not None:
                rec["unroll"] = cur["unroll"]
            if cur["vectorize"]:
                rec["vectorize"] = True
            if cur["sources"]:
                rec["sources"] = sorted(cur["sources"])
            specs_out.append(rec)
        e["specializations"] = specs_out
    else:
        e.pop("specializations", None)
    if ksel_set:
        e["known_send_literals"] = [[i, s] for i, s in sorted(ksel_set)]
    else:
        e.pop("known_send_literals", None)
    return e


def main() -> None:
    ap = argparse.ArgumentParser(description="Extract curated and <llvmAot>-annotated hot methods for Pass 3 Offline AOT")
    ap.add_argument("--vm", default=None, help="Path to native Pharo VM binary (required when --image is given)")
    ap.add_argument("--image", action="append", default=[], help="tag=path/to/Pharo.image")
    ap.add_argument("--merge-profile", action="append", default=[], help="Existing AOT profile JSON to merge (e.g. exported from llvm.st)")
    ap.add_argument("--no-pragmas", action="store_true", help="Disable declarative <llvmAot>/<llvmAot:> pragma discovery")
    ap.add_argument("--pragmas-only", action="store_true", help="Extract only <llvmAot>/<llvmAot:> pragma methods (skip CURATED_METHODS)")
    ap.add_argument("--target", choices=["all", "native", "wasm"], default="all", help="Filter <llvmAot:> target (default: all)")
    ap.add_argument("-o", "--output", required=True, help="Output profile JSON path")
    args = ap.parse_args()

    if not args.image and not args.merge_profile:
        ap.error("At least one --image or --merge-profile is required")
    if args.image and not args.vm:
        ap.error("--vm is required when --image is provided")
    if args.no_pragmas and args.pragmas_only:
        ap.error("--no-pragmas and --pragmas-only are mutually exclusive")

    by_key: Dict[Tuple[str, Tuple[int, ...]], dict] = {}
    order: List[Tuple[str, Tuple[int, ...]]] = []

    # Process --image sources FIRST so curated canonical names/ids (used by lower_pass3_aot fast paths) are never overridden by merged aliases
    for spec in args.image:
        tag, path = spec.split("=", 1)
        print(f"Extracting from {tag} ({path})...", file=sys.stderr)
        items = extract_from_image(
            args.vm,
            path,
            tag,
            include_curated=not args.pragmas_only,
            include_pragmas=not args.no_pragmas,
            target_filter=args.target,
        )
        print(f"  extracted {len(items)} valid pure-Smalltalk methods from {tag}", file=sys.stderr)
        for it in items:
            _merge_entry(by_key, order, it, [tag], [it["name"]], from_image=True)

    for prof_path in args.merge_profile:
        with open(prof_path, "r", encoding="utf-8") as f:
            prof = json.load(f)
        for it in prof.get("methods", []):
            norm, err = _validate_and_normalize_entry(it)
            if err is not None:
                print(f"  [skip merge {prof_path}] {it.get('name', '<unnamed>')}: {err}", file=sys.stderr)
                continue
            it_tgt = norm.get("aot_target", "all")
            if not _target_matches(it_tgt, args.target):
                continue
            _merge_entry(
                by_key,
                order,
                norm,
                norm.get("sources", [os.path.basename(prof_path)]),
                norm.get("aliases", [norm["name"]]),
                from_image=False,
            )

    if not args.image:
        order.sort(key=lambda k: (by_key[k]["name"], k[0], k[1]))

    methods = []
    for idx, key in enumerate(order):
        e = _finalize_entry(by_key[key])
        e["id"] = sanitize_id(e["name"], idx)
        methods.append(e)

    native_count = sum(1 for m in methods if m.get("aot_target", "all") in ("all", "native"))
    wasm_count = sum(1 for m in methods if m.get("aot_target", "all") in ("all", "wasm"))
    if native_count > 512 or wasm_count > 512:
        raise SystemExit(
            f"ERROR: AOT profile exceeds 512-method table cap (native={native_count}, wasm={wasm_count})"
        )

    profile = {
        "format_version": 1,
        "description": "Curated core + benchmark + Collections/Strings/Kernel + GToolkit/Bloc hot methods for Pass 3 Offline Whole-Method AOT",
        "method_count": len(methods),
        "methods": methods,
    }
    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "w", encoding="utf-8") as f:
        json.dump(profile, f, indent=2)
        f.write("\n")
    print(f"Wrote {len(methods)} unique AOT methods to {args.output}", file=sys.stderr)


if __name__ == "__main__":
    main()
