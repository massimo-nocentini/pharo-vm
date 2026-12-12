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
from typing import Dict, List, Tuple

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
    if n == 0 or n > 512:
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
            # Allow extB on 232 (pushInt), 237 (jump), 238 (jumpTrue), 239 (jumpFalse), 240/243 (ivar store)
            if op not in (232, 237, 238, 239):
                return False, f"extB on op {op}"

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


def extract_from_image(vm_path: str, image_path: str, img_tag: str) -> List[dict]:
    lines_st = [
        "| specs out |",
        "specs := {",
    ]
    for cls_name, is_meta, sel in CURATED_METHODS:
        sel_esc = sel.replace("'", "''")
        meta_str = "true" if is_meta else "false"
        lines_st.append(f"  {{ '{cls_name}'. {meta_str}. '{sel_esc}' }}.")
    lines_st.extend([
        "}.",
        "out := WriteStream on: String new.",
        "specs do: [ :sp |",
        "  | cls m |",
        "  cls := Smalltalk at: sp first asSymbol ifAbsent: [ nil ].",
        "  cls ifNotNil: [",
        "    sp second ifTrue: [ cls := cls class ].",
        "    m := cls compiledMethodAt: sp third asSymbol ifAbsent: [ nil ].",
        "    (m notNil and: [ m primitive = 0 ]) ifTrue: [",
        "      out nextPutAll: 'AOTM|';",
        "        nextPutAll: sp first; nextPut: $|;",
        "        nextPutAll: (sp second ifTrue: ['1'] ifFalse: ['0']); nextPut: $|;",
        "        nextPutAll: sp third; nextPut: $|;",
        "        nextPutAll: m header asString; nextPut: $|;",
        "        nextPutAll: m numArgs asString; nextPut: $|;",
        "        nextPutAll: m numTemps asString; nextPut: $|;",
        "        nextPutAll: m numLiterals asString; nextPut: $|;",
        "        nextPutAll: m initialPC asString; nextPut: $|;",
        "        nextPutAll: m endPC asString; nextPut: $|;",
        "        nextPutAll: m basicSize asString; nextPut: $|.",
        "      m initialPC to: m endPC do: [ :i |",
        "        i > m initialPC ifTrue: [ out nextPut: $, ].",
        "        out nextPutAll: (m at: i) asString ].",
        "      out lf ] ] ].",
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

    extracted = []
    for ln in res.stdout.splitlines():
        if not ln.startswith("AOTM|"):
            continue
        parts = ln.split("|")
        if len(parts) != 12:
            continue
        _, cls_name, is_meta, sel, hd_s, na_s, nt_s, nl_s, init_pc_s, end_pc_s, bsz_s, bc_s = parts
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
            continue
        header_oop = ((hd_int << 3) & 0xFFFFFFFFFFFFFFFF) | 1
        bc_start = (header_oop & 0x3FFF8) + 16
        if bc_start != init_pc + 7:
            continue
        # Only pure Smalltalk SistaV1 methods (signFlag=1, hasPrim=0)
        if (header_oop >> 63) != 1 or (header_oop & 0x80000) != 0:
            continue
        ok, reason = decode_and_validate_sistav1(bc, nt)
        if not ok:
            print(f"  [skip {img_tag}] {cls_name}{' class' if is_meta == '1' else ''}>>#{sel}: {reason}", file=sys.stderr)
            continue
        name = f"{cls_name}{' class' if is_meta == '1' else ''}>>#{sel}"
        extracted.append({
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
        })
    return extracted


def sanitize_id(name: str, idx: int) -> str:
    s = re.sub(r"[^a-zA-Z0-9]+", "_", name).strip("_")
    return f"m{idx:03d}_{s[:48]}"


def main() -> None:
    ap = argparse.ArgumentParser(description="Extract curated hot methods for Pass 3 Offline AOT")
    ap.add_argument("--vm", required=True, help="Path to native Pharo VM binary")
    ap.add_argument("--image", action="append", required=True, help="tag=path/to/Pharo.image")
    ap.add_argument("-o", "--output", required=True, help="Output profile JSON path")
    args = ap.parse_args()

    by_key: Dict[Tuple[str, Tuple[int, ...]], dict] = {}
    order: List[Tuple[str, Tuple[int, ...]]] = []

    for spec in args.image:
        tag, path = spec.split("=", 1)
        print(f"Extracting from {tag} ({path})...", file=sys.stderr)
        items = extract_from_image(args.vm, path, tag)
        print(f"  extracted {len(items)} valid pure-Smalltalk methods from {tag}", file=sys.stderr)
        for it in items:
            key = (it["header_oop"], tuple(it["bytecodes"]))
            if key not in by_key:
                entry = dict(it)
                entry["sources"] = [tag]
                entry["aliases"] = [it["name"]]
                del entry["source"]
                by_key[key] = entry
                order.append(key)
            else:
                e = by_key[key]
                if tag not in e["sources"]:
                    e["sources"].append(tag)
                if it["name"] not in e["aliases"]:
                    e["aliases"].append(it["name"])

    methods = []
    for idx, key in enumerate(order):
        e = by_key[key]
        e["id"] = sanitize_id(e["name"], idx)
        methods.append(e)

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
