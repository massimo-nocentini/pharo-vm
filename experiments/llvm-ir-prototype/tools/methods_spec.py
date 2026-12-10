#!/usr/bin/env python3
"""methods_spec.py - Real Pharo SistaV1 bytecode assembler for the prototype's
benchmarks and correctness tests (tinyBenchmarks: benchFib, sieve, sumLoop,
plus ivar/object, cross-tier interop, and Spur GC relocation tests).

Emits:
  - build/benchmark_methods.h  (C byte arrays + selector IDs for native & Wasm)
  - build/methods.json         (consumed by Pass 3 tools/lower_aot.py)
"""

import argparse
import json
from typing import Dict, List, Tuple

# Exact SistaV1 opcodes matching include/vm_types.h
OP = {
    "PUSH_IVAR_0": 0, "PUSH_IVAR_1": 1, "PUSH_IVAR_2": 2, "PUSH_IVAR_3": 3,
    "PUSH_LIT_0": 32, "PUSH_LIT_1": 33, "PUSH_LIT_2": 34, "PUSH_LIT_3": 35,
    "PUSH_TEMP_0": 64, "PUSH_TEMP_1": 65, "PUSH_TEMP_2": 66, "PUSH_TEMP_3": 67,
    "PUSH_TEMP_4": 68, "PUSH_TEMP_5": 69, "PUSH_TEMP_6": 70, "PUSH_TEMP_7": 71,
    "PUSH_RCVR": 76, "PUSH_TRUE": 77, "PUSH_FALSE": 78, "PUSH_NIL": 79,
    "PUSH_ZERO": 80, "PUSH_ONE": 81, "DUP": 83,
    "RETURN_RCVR": 88, "RETURN_TRUE": 89, "RETURN_FALSE": 90, "RETURN_NIL": 91, "RETURN_TOP": 92,
    "SEND_ADD": 96, "SEND_SUB": 97, "SEND_LT": 98, "SEND_GT": 99,
    "SEND_LE": 100, "SEND_GE": 101, "SEND_EQ": 102, "SEND_NE": 103, "SEND_MUL": 104,
    "SEND_AT": 112, "SEND_AT_PUT": 113, "SEND_SIZE": 114,
    "SEND_0ARG_0": 128, "SEND_0ARG_1": 129,
    "SEND_1ARG_0": 144, "SEND_1ARG_1": 145,
    "SEND_2ARG_0": 160,
    "POP_IVAR_0": 200, "POP_IVAR_1": 201, "POP_IVAR_2": 202, "POP_IVAR_3": 203,
    "POP_TEMP_0": 208, "POP_TEMP_1": 209, "POP_TEMP_2": 210, "POP_TEMP_3": 211,
    "POP_TEMP_4": 212, "POP_TEMP_5": 213, "POP_TEMP_6": 214, "POP_TEMP_7": 215,
    "POP": 216,
    "EXT_B": 225,
    "PUSH_LIT_U8": 228, "PUSH_TEMP_U8": 229, "PUSH_INT_U8": 232,
    "JUMP_FWD_U8": 237, "JUMP_TRUE_U8": 238, "JUMP_FALSE_U8": 239,
    "POP_TEMP_U8": 242, "STORE_TEMP_U8": 245,
}

# Selector IDs
SEL = {
    "benchFib":   1,
    "sieve":      2,
    "sumLoop":    3,
    "pointStep":  4,
    "mixedTop":   5,
    "mixedMid":   6,
    "mixedLeaf":  7,
    "gcLitRead":  8,
}

# Class IDs (matching include/vm_types.h)
CLS = {
    "SmallInteger": 1,
    "Array":        4,
    "Point":        5,
    "BenchRcvr":    6,
}


def smi(v: int) -> int:
    return (v << 3) | 1


class SistaV1Asm:
    """Tiny symbolic assembler emitting exact Pharo SistaV1 bytecodes."""

    def __init__(self):
        self.buf: List[int] = []
        self.labels: Dict[str, int] = {}
        self.fixups: List[Tuple[int, str, str]] = []  # (pos, kind, label)

    def label(self, name: str):
        self.labels[name] = len(self.buf)

    def emit(self, op_name: str, imm: int = None):
        self.buf.append(OP[op_name])
        if imm is not None:
            assert 0 <= imm <= 255
            self.buf.append(imm)

    def jump_fwd(self, op_name: str, target: str):
        pos = len(self.buf)
        self.buf.append(OP[op_name])
        self.buf.append(0)
        self.fixups.append((pos, "u8", target))

    def jump_back(self, target: str):
        pos = len(self.buf)
        self.buf.extend([OP["EXT_B"], 0, OP["JUMP_FWD_U8"], 0])
        self.fixups.append((pos, "extb", target))

    def finish(self) -> List[int]:
        for pos, kind, name in self.fixups:
            t = self.labels[name]
            if kind == "u8":
                delta = t - (pos + 2)
                assert 0 <= delta <= 255, f"u8 jump out of range: {delta} for {name}"
                self.buf[pos + 1] = delta
            elif kind == "extb":
                delta = t - (pos + 4)
                assert -32768 <= delta <= 32767
                hi = (delta >> 8) & 0xFF
                lo = delta & 0xFF
                # Adjust because hi is signed and lo is unsigned: delta = (signed hi)*256 + (unsigned lo)
                # Python's >> 8 floors toward -inf, so hi*256 + lo == delta always!
                self.buf[pos + 1] = hi
                self.buf[pos + 3] = lo
        return list(self.buf)


def build_all_methods() -> List[dict]:
    methods = []

    # 1. Integer>>benchFib (Pharo tinyBenchmarks recursive Fibonacci):
    #    self < 2 ifTrue: [ ^ 1 ].
    #    ^ (self - 1) benchFib + (self - 2) benchFib + 1
    #    literals[0] = SEL["benchFib"]
    a = SistaV1Asm()
    a.emit("PUSH_RCVR")
    a.emit("PUSH_INT_U8", 2)
    a.emit("SEND_LT")
    a.jump_fwd("JUMP_FALSE_U8", "recurse")
    a.emit("RETURN_TOP")  # wait: return 1! Let's push 1 then returnTop
    # Rebuild cleanly:
    a = SistaV1Asm()
    a.emit("PUSH_RCVR")
    a.emit("PUSH_INT_U8", 2)
    a.emit("SEND_LT")
    a.jump_fwd("JUMP_FALSE_U8", "recurse")
    a.emit("PUSH_ONE")
    a.emit("RETURN_TOP")
    a.label("recurse")
    a.emit("PUSH_RCVR")
    a.emit("PUSH_ONE")
    a.emit("SEND_SUB")
    a.emit("SEND_0ARG_0")      # (self - 1) benchFib
    a.emit("PUSH_RCVR")
    a.emit("PUSH_INT_U8", 2)
    a.emit("SEND_SUB")
    a.emit("SEND_0ARG_0")      # (self - 2) benchFib
    a.emit("SEND_ADD")
    a.emit("PUSH_ONE")
    a.emit("SEND_ADD")
    a.emit("RETURN_TOP")
    methods.append({
        "name": "benchFib",
        "owner_class": CLS["SmallInteger"],
        "selector_id": SEL["benchFib"],
        "num_args": 0,
        "num_temps": 0,
        "literals": [SEL["benchFib"]],
        "num_ics": 1,
        "bytecodes": a.finish(),
    })

    # 2. BenchRcvr>>sieve: flags size: size  (Pharo tinyBenchmarks Eratosthenes sieve, 1 iter)
    #    Args:  t0 = flags (Array of size 8191, pre-filled with true), t1 = size (8191)
    #    Locals: t2 = count, t3 = i, t4 = prime, t5 = k
    #    count := 0. i := 1.
    #    [ i <= size ] whileTrue: [
    #      (flags at: i) ifTrue: [
    #        prime := i + 1.
    #        k := i + prime.
    #        [ k <= size ] whileTrue: [
    #          flags at: k put: false.
    #          k := k + prime ].
    #        count := count + 1 ].
    #      i := i + 1 ].
    #    ^ count
    #    (Matches Pharo's Integer>>benchmark prime sieve: size=8191 -> 1899 primes!)
    a = SistaV1Asm()
    a.emit("PUSH_ZERO"); a.emit("POP_TEMP_2")          # count := 0
    a.emit("PUSH_ONE");  a.emit("POP_TEMP_3")          # i := 1
    a.label("outer_cond")
    a.emit("PUSH_TEMP_3")                              # i
    a.emit("PUSH_TEMP_1")                              # size
    a.emit("SEND_LE")
    a.jump_fwd("JUMP_FALSE_U8", "outer_done")
    a.emit("PUSH_TEMP_0")                              # flags
    a.emit("PUSH_TEMP_3")                              # i
    a.emit("SEND_AT")
    a.jump_fwd("JUMP_FALSE_U8", "not_prime")
    # prime := i + i + 1 (classic Byte benchmark: prime = i + i + 1, k = i + prime)
    a.emit("PUSH_TEMP_3"); a.emit("PUSH_TEMP_3"); a.emit("SEND_ADD")
    a.emit("PUSH_ONE"); a.emit("SEND_ADD")
    a.emit("POP_TEMP_4")                               # prime := i + i + 1
    a.emit("PUSH_TEMP_3"); a.emit("PUSH_TEMP_4"); a.emit("SEND_ADD")
    a.emit("POP_TEMP_5")                               # k := i + prime
    a.label("inner_cond")
    a.emit("PUSH_TEMP_5"); a.emit("PUSH_TEMP_1"); a.emit("SEND_LE")
    a.jump_fwd("JUMP_FALSE_U8", "inner_done")
    a.emit("PUSH_TEMP_0"); a.emit("PUSH_TEMP_5"); a.emit("PUSH_FALSE")
    a.emit("SEND_AT_PUT"); a.emit("POP")
    a.emit("PUSH_TEMP_5"); a.emit("PUSH_TEMP_4"); a.emit("SEND_ADD")
    a.emit("POP_TEMP_5")                               # k := k + prime
    a.jump_back("inner_cond")
    a.label("inner_done")
    a.emit("PUSH_TEMP_2"); a.emit("PUSH_ONE"); a.emit("SEND_ADD")
    a.emit("POP_TEMP_2")                               # count := count + 1
    a.label("not_prime")
    a.emit("PUSH_TEMP_3"); a.emit("PUSH_ONE"); a.emit("SEND_ADD")
    a.emit("POP_TEMP_3")                               # i := i + 1
    a.jump_back("outer_cond")
    a.label("outer_done")
    a.emit("PUSH_TEMP_2")
    a.emit("RETURN_TOP")
    methods.append({
        "name": "sieve",
        "owner_class": CLS["BenchRcvr"],
        "selector_id": SEL["sieve"],
        "num_args": 2,
        "num_temps": 6,
        "literals": [],
        "num_ics": 0,
        "bytecodes": a.finish(),
    })

    # 3. BenchRcvr>>sumLoop: n (tight arithmetic loop stressing dispatch, TOS caching & fusion)
    #    Args: t0 = n; Locals: t1 = sum, t2 = i
    #    sum := 0. i := 1.
    #    [ i <= n ] whileTrue: [ sum := sum + i. i := i + 1 ].
    #    ^ sum
    a = SistaV1Asm()
    a.emit("PUSH_ZERO"); a.emit("POP_TEMP_1")
    a.emit("PUSH_ONE");  a.emit("POP_TEMP_2")
    a.label("loop")
    a.emit("PUSH_TEMP_2"); a.emit("PUSH_TEMP_0"); a.emit("SEND_LE")
    a.jump_fwd("JUMP_FALSE_U8", "done")
    a.emit("PUSH_TEMP_1"); a.emit("PUSH_TEMP_2"); a.emit("SEND_ADD")
    a.emit("POP_TEMP_1")
    a.emit("PUSH_TEMP_2"); a.emit("PUSH_ONE"); a.emit("SEND_ADD")
    a.emit("POP_TEMP_2")
    a.jump_back("loop")
    a.label("done")
    a.emit("PUSH_TEMP_1")
    a.emit("RETURN_TOP")
    methods.append({
        "name": "sumLoop",
        "owner_class": CLS["BenchRcvr"],
        "selector_id": SEL["sumLoop"],
        "num_args": 1,
        "num_temps": 3,
        "literals": [],
        "num_ics": 0,
        "bytecodes": a.finish(),
    })

    # 4. Point>>pointStep: dx (exercises ivar read/write + arithmetic + returnTop)
    #    x := x + dx. y := y + x. ^ y
    a = SistaV1Asm()
    a.emit("PUSH_IVAR_0"); a.emit("PUSH_TEMP_0"); a.emit("SEND_ADD"); a.emit("POP_IVAR_0")
    a.emit("PUSH_IVAR_1"); a.emit("PUSH_IVAR_0"); a.emit("SEND_ADD"); a.emit("POP_IVAR_1")
    a.emit("PUSH_IVAR_1")
    a.emit("RETURN_TOP")
    methods.append({
        "name": "pointStep",
        "owner_class": CLS["Point"],
        "selector_id": SEL["pointStep"],
        "num_args": 1,
        "num_temps": 1,
        "literals": [],
        "num_ics": 0,
        "bytecodes": a.finish(),
    })

    # 5-7. Mixed-tier interop + thisContext stack-walk chain:
    #    mixedTop(n) -> self mixedMid: n + 1 -> self mixedLeaf: m * 2 (runs loop to hit safepoint)
    a = SistaV1Asm()
    a.emit("PUSH_RCVR")
    a.emit("PUSH_TEMP_0"); a.emit("PUSH_ONE"); a.emit("SEND_ADD")
    a.emit("SEND_1ARG_0")      # self mixedMid: n + 1
    a.emit("RETURN_TOP")
    methods.append({
        "name": "mixedTop",
        "owner_class": CLS["BenchRcvr"],
        "selector_id": SEL["mixedTop"],
        "num_args": 1,
        "num_temps": 1,
        "literals": [SEL["mixedMid"]],
        "num_ics": 1,
        "bytecodes": a.finish(),
    })

    a = SistaV1Asm()
    a.emit("PUSH_RCVR")
    a.emit("PUSH_TEMP_0"); a.emit("PUSH_INT_U8", 2); a.emit("SEND_MUL")
    a.emit("SEND_1ARG_0")      # self mixedLeaf: m * 2
    a.emit("PUSH_INT_U8", 5)
    a.emit("SEND_ADD")
    a.emit("RETURN_TOP")
    methods.append({
        "name": "mixedMid",
        "owner_class": CLS["BenchRcvr"],
        "selector_id": SEL["mixedMid"],
        "num_args": 1,
        "num_temps": 1,
        "literals": [SEL["mixedLeaf"]],
        "num_ics": 1,
        "bytecodes": a.finish(),
    })

    # mixedLeaf(x): loops 10 times (triggers safepoint when countdown=1) then returns x + 10
    a = SistaV1Asm()
    a.emit("PUSH_ZERO"); a.emit("POP_TEMP_1")
    a.label("lp")
    a.emit("PUSH_TEMP_1"); a.emit("PUSH_INT_U8", 10); a.emit("SEND_LT")
    a.jump_fwd("JUMP_FALSE_U8", "end")
    a.emit("PUSH_TEMP_1"); a.emit("PUSH_ONE"); a.emit("SEND_ADD"); a.emit("POP_TEMP_1")
    a.jump_back("lp")
    a.label("end")
    a.emit("PUSH_TEMP_0"); a.emit("PUSH_TEMP_1"); a.emit("SEND_ADD")
    a.emit("RETURN_TOP")
    methods.append({
        "name": "mixedLeaf",
        "owner_class": CLS["BenchRcvr"],
        "selector_id": SEL["mixedLeaf"],
        "num_args": 1,
        "num_temps": 2,
        "literals": [],
        "num_ics": 0,
        "bytecodes": a.finish(),
    })

    # 8. BenchRcvr>>gcLitRead: idx (reads literal[0] — a heap Array — at: idx)
    #    Tests Spur moving GC relocating literal[0] and updating W^X JIT data pool!
    a = SistaV1Asm()
    a.emit("PUSH_LIT_0")
    a.emit("PUSH_TEMP_0")
    a.emit("SEND_AT")
    a.emit("RETURN_TOP")
    methods.append({
        "name": "gcLitRead",
        "owner_class": CLS["BenchRcvr"],
        "selector_id": SEL["gcLitRead"],
        "num_args": 1,
        "num_temps": 1,
        "literals": [0],  # patched at runtime with heap Array oop
        "num_ics": 0,
        "bytecodes": a.finish(),
    })

    return methods


def emit_c_header(methods: List[dict]) -> str:
    lines = [
        "/* Auto-generated by tools/methods_spec.py - Pharo SistaV1 benchmark methods */",
        "#ifndef PHARO_LLVM_PROTO_BENCHMARK_METHODS_H",
        "#define PHARO_LLVM_PROTO_BENCHMARK_METHODS_H",
        "",
        '#include "vm_types.h"',
        "",
    ]
    for name, sid in SEL.items():
        lines.append(f"#define SEL_{name.upper()} {sid}U")
    lines.append("")
    for m in methods:
        bcs = ", ".join(str(b) for b in m["bytecodes"])
        lines.append(f"static const uint8_t bc_bytes_{m['name']}[] = {{ {bcs} }};")
    lines.append("")
    lines.append("#endif /* PHARO_LLVM_PROTO_BENCHMARK_METHODS_H */")
    return "\n".join(lines) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--header", required=True)
    ap.add_argument("--json", required=True)
    args = ap.parse_args()

    methods = build_all_methods()
    with open(args.header, "w", encoding="utf-8") as f:
        f.write(emit_c_header(methods))
    with open(args.json, "w", encoding="utf-8") as f:
        json.dump(methods, f, indent=2)
    print(f"methods_spec: emitted {len(methods)} SistaV1 methods -> {args.header}, {args.json}")


if __name__ == "__main__":
    main()
