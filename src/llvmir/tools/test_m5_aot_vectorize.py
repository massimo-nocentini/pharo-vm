#!/usr/bin/env python3
"""Unit, IR lint, verifier, and cross-ISA opt/llc vectorization tests for Milestone M5:
  Strip-Mined Auto-Vectorization for <llvmAotVectorize> + #Float32Array, #Float64Array, #WordArray
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(TOOLS_DIR, "..", "..", ".."))
if TOOLS_DIR not in sys.path:
    sys.path.insert(0, TOOLS_DIR)

import lower_pass3_aot as lp3
import verify_ir as vir


def make_header_oop(num_args: int, num_temps: int, num_lits: int = 4) -> str:
    hd = (1 << 63) | ((num_args & 0xF) << 27) | ((num_temps & 0x3F) << 21) | ((num_lits & 0x7FFF) << 3) | 1
    return f"0x{hd:016x}"


def make_entry(
    name: str,
    bc: list,
    num_args: int,
    num_temps: int,
    num_lits: int = 4,
    **extra,
) -> dict:
    hd_hex = make_header_oop(num_args, num_temps, num_lits)
    hd_int = int(hd_hex, 16)
    entry = {
        "id": "m000_test",
        "name": name,
        "header_oop": hd_hex,
        "num_args": num_args,
        "num_temps": num_temps,
        "num_literals": num_lits,
        "bc_start": (hd_int & 0x3FFF8) + 16,
        "bc_len": len(bc),
        "fnv1a_64": f"0x{lp3.fnv1a_64(hd_int, bc):016x}",
        "bytecodes": list(bc),
    }
    entry.update(extra)
    return entry


# Exact OpalCompiler SistaV1 bytecodes for v1 kernels (probed from Pharo 15):
# 1. f32Add: a and: b into: c  (args=3, temps=5)
#    1 to: a size do: [:i | c at: i put: (a at: i) + (b at: i)]. ^ c
F_ADD_BC = [
    64, 114, 211, 81, 245, 4, 68, 67, 100, 239, 19,
    66, 68, 64, 68, 112, 65, 68, 112, 96, 113, 216,
    68, 81, 96, 212, 225, 255, 237, 232, 216, 66, 92,
]

# 2. f32Scale: a by: s into: c  (args=3, temps=5)
#    1 to: a size do: [:i | c at: i put: (a at: i) * s]. ^ c
F_SCALE_BC = [
    64, 114, 211, 81, 245, 4, 68, 67, 100, 239, 17,
    66, 68, 64, 68, 112, 65, 104, 113, 216,
    68, 81, 96, 212, 225, 255, 237, 234, 216, 66, 92,
]

# 3. f64Axpy: x a: a y: y n: n  (args=4, temps=5)
#    1 to: n do: [:i | y at: i put: (x at: i) * a + (y at: i)]. ^ y
F64_AXPY_BC = [
    81, 245, 4, 68, 67, 100, 239, 21,
    66, 68, 64, 68, 112, 65, 104, 66, 68, 112, 96, 113, 216,
    68, 81, 96, 212, 225, 255, 237, 230, 216, 66, 92,
]

# 4. f64Div: a by: d into: c  (args=3, temps=5)
#    1 to: a size do: [:i | c at: i put: (a at: i) / d]. ^ c
F64_DIV_BC = [
    64, 114, 211, 81, 245, 4, 68, 67, 100, 239, 17,
    66, 68, 64, 68, 112, 65, 105, 113, 216,
    68, 81, 96, 212, 225, 255, 237, 234, 216, 66, 92,
]

# 5. wordXor / byteXor: a and: b into: c  (args=3, temps=5)
#    1 to: a size do: [:i | c at: i put: ((a at: i) bitXor: (b at: i))]. ^ c
INT_XOR_BC = [
    64, 114, 211, 81, 245, 4, 68, 67, 100, 239, 19,
    66, 68, 64, 68, 112, 65, 68, 112, 144, 113, 216,
    68, 81, 96, 212, 225, 255, 237, 232, 216, 66, 92,
]

# 6. wordSum / byteSum: a  (args=1, temps=4)
#    | s | s := 0. 1 to: a size do: [:i | s := s + (a at: i)]. ^ s
INT_SUM_BC = [
    80, 209, 64, 114, 210, 81, 245, 3, 67, 66, 100, 239, 14,
    65, 64, 67, 112, 96, 209,
    67, 81, 96, 211, 225, 255, 237, 237, 216, 65, 92,
]

# 7. byteCount: a target: t  (args=2, temps=5)
#    | c | c := 0. 1 to: a size do: [:i | (a at: i) = t ifTrue: [c := c + 1]]. ^ c
BYTE_COUNT_BC = [
    80, 210, 64, 114, 211, 81, 245, 4, 68, 67, 100, 239, 22,
    64, 68, 112, 65, 102, 197, 66, 81, 96, 245, 2, 176, 79, 216,
    68, 81, 96, 212, 225, 255, 237, 229, 216, 66, 92,
]

# --- Negative tests (MUST NOT emit strip-mined vector loop!) ---
# N1. Float64Array sum reduction (MUST stay scalar for IEEE-754 bit-exactness!)
#     | s | s := 0.0 (lit 0). 1 to: a size do: [:i | s := s + (a at: i)]. ^ s
F64_SUM_BC = [
    32, 209, 64, 114, 210, 81, 245, 3, 67, 66, 100, 239, 14,
    65, 64, 67, 112, 96, 209,
    67, 81, 96, 211, 225, 255, 237, 237, 216, 65, 92,
]

# N2. Overflowing ByteArray store: 1 to: a size do: [:i | c at: i put: (a at: i) + 1]. ^ c
#     (args=2, temps=4: a(0), c(1), lim(2), i(3))
BYTE_OVF_STORE_BC = [
    64, 114, 210, 81, 245, 3, 67, 66, 100, 239, 17,
    65, 67, 64, 67, 112, 81, 96, 113, 216,
    67, 81, 96, 211, 225, 255, 237, 234, 216, 65, 92,
]

# N3. Loop-varying float divisor: 1 to: a size do: [:i | c at: i put: (a at: i) / (b at: i)]. ^ c
F64_VARDIV_BC = [
    64, 114, 211, 81, 245, 4, 68, 67, 100, 239, 19,
    66, 68, 64, 68, 112, 65, 68, 112, 105, 113, 216,
    68, 81, 96, 212, 225, 255, 237, 232, 216, 66, 92,
]

# N4 (C1-a). ByteArray integer division comparison (exact Pharo 15 OpalCompiler bytecodes):
#     | c | c := 0. 1 to: a size do: [:i | ((a at: i) / 10) = 0.1 ifTrue: [c := c + 1]]. ^ c
BYTE_DIV_CMP_BC = [
    80, 209, 64, 114, 210, 81, 245, 3, 67, 66, 100, 239, 24,
    64, 67, 112, 32, 105, 33, 102, 197, 65, 81, 96, 245, 1, 176, 79, 216,
    67, 81, 96, 211, 225, 255, 237, 227, 216, 65, 92,
]
# Variant with inline pushInt 10 (op 232 10) instead of pushLit 0:
BYTE_DIV_CMP_PUSHINT_BC = [
    80, 209, 64, 114, 210, 81, 245, 3, 67, 66, 100, 239, 25,
    64, 67, 112, 232, 10, 105, 33, 102, 197, 65, 81, 96, 245, 1, 176, 79, 216,
    67, 81, 96, 211, 225, 255, 237, 226, 216, 65, 92,
]

# N5 (C1-b). ByteArray integer division stored into Float64Array (exact Pharo 15 bytecodes):
#     1 to: a size do: [:i | c at: i put: (a at: i) / 2]. ^ c
BYTE_DIV_TO_F64_BC = [
    64, 114, 210, 81, 245, 3, 67, 66, 100, 239, 17,
    65, 67, 64, 67, 112, 32, 105, 113, 216,
    67, 81, 96, 211, 225, 255, 237, 234, 216, 65, 92,
]
# Variant with inline pushInt 2 (op 232 2):
BYTE_DIV_TO_F64_PUSHINT_BC = [
    64, 114, 210, 81, 245, 3, 67, 66, 100, 239, 18,
    65, 67, 64, 67, 112, 232, 2, 105, 113, 216,
    67, 81, 96, 211, 225, 255, 237, 233, 216, 65, 92,
]

# N6 (C2-a). ReLU with SmallInteger 0 arm into Float64Array (exact Pharo 15 bytecodes):
#     1 to: x size do: [:i | c at: i put: ((x at: i) > 0.0 ifTrue: [x at: i] ifFalse: [0])]. ^ c
F64_RELU_INT_ZERO_BC = [
    64, 114, 210, 81, 245, 3, 67, 66, 100, 239, 23,
    65, 67, 64, 67, 112, 32, 99, 195, 64, 67, 112, 176, 80, 113, 216,
    67, 81, 96, 211, 225, 255, 237, 228, 216, 65, 92,
]

# Positive ReLU with Float 0.0 literal arm (MUST vectorize with float_strict guard on lit_0!):
#     1 to: x size do: [:i | c at: i put: ((x at: i) > 0.0 ifTrue: [x at: i] ifFalse: [0.0])]. ^ c
F64_RELU_FLOAT_ZERO_BC = [
    64, 114, 210, 81, 245, 3, 67, 66, 100, 239, 23,
    65, 67, 64, 67, 112, 32, 99, 195, 64, 67, 112, 176, 32, 113, 216,
    67, 81, 96, 211, 225, 255, 237, 228, 216, 65, 92,
]

# N7 (C2-b). Chained Float32Array>>#at:put: returning SmallInteger into Float64Array>>#at:put::
#     1 to: f32 size do: [:i | d at: i put: (f32 at: i put: 3)]. ^ d   (inline pushInt 3: op 232 3)
F32_PUT_INT3_TO_F64_BC = [
    64, 114, 210, 81, 245, 3, 67, 66, 100, 239, 17,
    65, 67, 64, 67, 232, 3, 113, 113, 216,
    67, 81, 96, 211, 225, 255, 237, 234, 216, 65, 92,
]
# Exact Pharo 15 OpalCompiler bytecodes for `d at: i put: (f32 at: i put: 1)` (op 81 = pushOne):
F32_PUT_ONE_TO_F64_BC = [
    64, 114, 210, 81, 245, 3, 67, 66, 100, 239, 16,
    65, 67, 64, 67, 81, 113, 113, 216,
    67, 81, 96, 211, 225, 255, 237, 235, 216, 65, 92,
]
# Exact Pharo 15 OpalCompiler bytecodes for `d at: i put: (f32 at: i put: 3)` where 3 is pushLit 0:
# (Identical bytecode to `3.0`, so preheader MUST enforce float_strict / allow_smi=False on lit_0!)
F32_PUT_LIT_TO_F64_BC = [
    64, 114, 210, 81, 245, 3, 67, 66, 100, 239, 16,
    65, 67, 64, 67, 32, 113, 113, 216,
    67, 81, 96, 211, 225, 255, 237, 235, 216, 65, 92,
]

# M6 test: size-only array `szArr` is NOT indexed (only queried for #size), while `a` IS indexed:
#     | s | s := 0. 1 to: n do: [:i | s := s + ((a at: i) bitAnd: (szArr size bitAnd: 255))]. ^ s
SIZE_ONLY_SUM_BC = [
    80, 211, 81, 245, 4, 68, 66, 100, 239, 19,
    67, 64, 68, 112, 65, 114, 32, 110, 110, 96, 211,
    68, 81, 96, 212, 225, 255, 237, 232, 216, 67, 92,
]


def find_canonical_ll() -> str:
    if "LLVMIR_CANONICAL_LL" in os.environ:
        env_p = os.environ["LLVMIR_CANONICAL_LL"]
        if not env_p:
            return ""
        if not os.path.isfile(env_p):
            raise RuntimeError(f"LLVMIR_CANONICAL_LL is set but does not exist: {env_p}")
        return env_p
    for cand in (
        os.path.join(REPO_ROOT, "build", "stack-llvm-jit-aot", "llvmir", "canonical.ll"),
        os.path.join(REPO_ROOT, "build-llvmir-hybrid", "llvmir", "canonical.ll"),
    ):
        if os.path.isfile(cand):
            return cand
    return ""


def find_llvm_tool(name: str) -> str:
    env_var = f"LLVMIR_{name.upper()}"
    env_p = os.environ.get(env_var, "")
    if env_p:
        if not (os.path.isfile(env_p) and os.access(env_p, os.X_OK)):
            raise RuntimeError(f"{env_var} is set but is not an executable file: {env_p}")
        return env_p
    for p in (
        os.path.expanduser(f"~/.local/opt/llvm/bin/{name}"),
        f"/usr/local/opt/llvm/bin/{name}",
        shutil.which(name) or "",
    ):
        if p and os.path.isfile(p) and os.access(p, os.X_OK):
            return p
    return ""


CANONICAL_LL = find_canonical_ll()
OPT_BIN = find_llvm_tool("opt")
LLC_BIN = find_llvm_tool("llc")


class TestM5SchemaAndMatching(unittest.TestCase):
    def test_m5_types_in_allowed_schema(self):
        for idx, t in enumerate(("Float32Array", "Float64Array", "WordArray")):
            self.assertIn(t, lp3.ALLOWED_AOT_TYPES)
            self.assertIn(t, lp3.VEC_ARRAY_TYPES)
            entry = make_entry(
                f"M5Schema>>#vec_{t}:and:into:",
                F_ADD_BC,
                3,
                5,
                id=f"m{idx:03d}_schema_{t}",
                specializations=[{"types": {"0": t, "1": t, "2": t}, "vectorize": True}],
            )
            gen_u, gen_v, specs = lp3.validate_profile_entry_schema(entry)
            self.assertIsNone(gen_u)
            self.assertFalse(gen_v)
            self.assertEqual(len(specs), 1)
            self.assertEqual(specs[0]["types"], {"0": t, "1": t, "2": t})
            self.assertTrue(specs[0]["vectorize"])


class TestM5VectorizationAndCrossISA(unittest.TestCase):
    def _build_m5_profile(self, td: str) -> str:
        prof = {
            "format_version": 1,
            "methods": [
                make_entry(
                    "M5>>#f32Add:and:into:", F_ADD_BC, 3, 5, id="m000_f32Add",
                    specializations=[{"types": {"0": "Float32Array", "1": "Float32Array", "2": "Float32Array"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#f32Scale:by:into:", F_SCALE_BC, 3, 5, id="m001_f32Scale",
                    specializations=[{"types": {"0": "Float32Array", "1": "SmallFloat64", "2": "Float32Array"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#f64Add:and:into:", F_ADD_BC, 3, 5, id="m002_f64Add",
                    specializations=[{"types": {"0": "Float64Array", "1": "Float64Array", "2": "Float64Array"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#f64Axpy:a:y:n:", F64_AXPY_BC, 4, 5, id="m003_f64Axpy",
                    specializations=[{"types": {"0": "Float64Array", "1": "SmallFloat64", "2": "Float64Array", "3": "SmallInteger"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#f64Div:by:into:", F64_DIV_BC, 3, 5, id="m004_f64Div",
                    specializations=[{"types": {"0": "Float64Array", "1": "SmallFloat64", "2": "Float64Array"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#wordXor:and:into:", INT_XOR_BC, 3, 5, id="m005_wordXor",
                    specializations=[{"types": {"0": "WordArray", "1": "WordArray", "2": "WordArray"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#wordSum:", INT_SUM_BC, 1, 4, id="m006_wordSum",
                    specializations=[{"types": {"0": "WordArray"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#byteXor:and:into:", INT_XOR_BC, 3, 5, id="m007_byteXor",
                    specializations=[{"types": {"0": "ByteArray", "1": "ByteArray", "2": "ByteArray"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#byteCount:target:", BYTE_COUNT_BC, 2, 5, id="m008_byteCount",
                    specializations=[{"types": {"0": "ByteArray", "1": "SmallInteger"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#byteSum:", INT_SUM_BC, 1, 4, id="m009_byteSum",
                    specializations=[{"types": {"0": "ByteArray"}, "vectorize": True}],
                ),
                # Negative cases: MUST NOT vectorize!
                make_entry(
                    "M5>>#f64Sum:", F64_SUM_BC, 1, 4, id="m010_f64Sum_reject",
                    specializations=[{"types": {"0": "Float64Array"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#byteOvf:into:", BYTE_OVF_STORE_BC, 2, 4, id="m011_byteOvf_reject",
                    specializations=[{"types": {"0": "ByteArray", "1": "ByteArray"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#f64VarDiv:by:into:", F64_VARDIV_BC, 3, 5, id="m012_f64VarDiv_reject",
                    specializations=[{"types": {"0": "Float64Array", "1": "Float64Array", "2": "Float64Array"}, "vectorize": True}],
                ),
                # C1 negative cases: SmallInteger / SmallInteger MUST NOT become fdiv!
                make_entry(
                    "M5>>#byteDivCmp:", BYTE_DIV_CMP_BC, 1, 4, id="m013_byteDivCmp_reject",
                    specializations=[{"types": {"0": "ByteArray"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#byteDivCmpPushInt:", BYTE_DIV_CMP_PUSHINT_BC, 1, 4, id="m014_byteDivCmpPushInt_reject",
                    specializations=[{"types": {"0": "ByteArray"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#byteDivToF64:into:", BYTE_DIV_TO_F64_BC, 2, 4, id="m015_byteDivToF64_reject",
                    specializations=[{"types": {"0": "ByteArray", "1": "Float64Array"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#byteDivToF64PushInt:into:", BYTE_DIV_TO_F64_PUSHINT_BC, 2, 4, id="m016_byteDivToF64PushInt_reject",
                    specializations=[{"types": {"0": "ByteArray", "1": "Float64Array"}, "vectorize": True}],
                ),
                # C2 negative cases: no integer coercion in float select or Float64Array>>#at:put:
                make_entry(
                    "M5>>#f64ReluIntZero:into:", F64_RELU_INT_ZERO_BC, 2, 4, id="m017_f64ReluIntZero_reject",
                    specializations=[{"types": {"0": "Float64Array", "1": "Float64Array"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#f32PutInt3ToF64:into:", F32_PUT_INT3_TO_F64_BC, 2, 4, id="m018_f32PutInt3ToF64_reject",
                    specializations=[{"types": {"0": "Float32Array", "1": "Float64Array"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#f32PutOneToF64:into:", F32_PUT_ONE_TO_F64_BC, 2, 4, id="m019_f32PutOneToF64_reject",
                    specializations=[{"types": {"0": "Float32Array", "1": "Float64Array"}, "vectorize": True}],
                ),
                # C2 strict-float literal cases (vectorizable ONLY with float_strict / allow_smi=False guard on lit_0!)
                make_entry(
                    "M5>>#f32PutLitToF64:into:", F32_PUT_LIT_TO_F64_BC, 2, 4, id="m020_f32PutLitToF64_strict",
                    specializations=[{"types": {"0": "Float32Array", "1": "Float64Array"}, "vectorize": True}],
                ),
                make_entry(
                    "M5>>#f64ReluFloatZero:into:", F64_RELU_FLOAT_ZERO_BC, 2, 4, id="m021_f64ReluFloatZero",
                    specializations=[{"types": {"0": "Float64Array", "1": "Float64Array"}, "vectorize": True}],
                ),
                # m6: size-only array must NOT get an n <= len bounds check
                make_entry(
                    "M5>>#sizeOnlySum:sz:n:", SIZE_ONLY_SUM_BC, 3, 5, id="m022_sizeOnlySum",
                    specializations=[{"types": {"0": "ByteArray", "1": "ByteArray", "2": "SmallInteger"}, "vectorize": True}],
                ),
            ],
        }
        pp = os.path.join(td, "m5_profile.json")
        with open(pp, "w", encoding="utf-8") as f:
            json.dump(prof, f, indent=2)
        return pp

    @unittest.skipUnless(
        bool(CANONICAL_LL) and bool(OPT_BIN) and bool(LLC_BIN),
        "canonical.ll, opt, or llc not available",
    )
    def test_ir_verify_lint_opt_and_cross_isa_llc(self):
        canon_ll = find_canonical_ll()
        opt_bin = find_llvm_tool("opt")
        llc_bin = find_llvm_tool("llc")

        positive_ids = [
            "m000_f32Add",
            "m001_f32Scale",
            "m002_f64Add",
            "m003_f64Axpy",
            "m004_f64Div",
            "m005_wordXor",
            "m006_wordSum",
            "m007_byteXor",
            "m008_byteCount",
            "m009_byteSum",
            "m021_f64ReluFloatZero",
            "m022_sizeOnlySum",
        ]
        negative_ids = [
            "m010_f64Sum_reject",
            "m011_byteOvf_reject",
            "m012_f64VarDiv_reject",
            "m013_byteDivCmp_reject",
            "m014_byteDivCmpPushInt_reject",
            "m015_byteDivToF64_reject",
            "m016_byteDivToF64PushInt_reject",
            "m017_f64ReluIntZero_reject",
            "m018_f32PutInt3ToF64_reject",
            "m019_f32PutOneToF64_reject",
        ]

        targets = [
            ("x86_64", "linux", False, True, "x86_64-unknown-linux-gnu", ""),
            ("aarch64", "linux", False, True, "aarch64-unknown-linux-gnu", ""),
            ("wasm64", "emscripten", True, False, "wasm64-unknown-emscripten", "+simd128"),
        ]
        fast_math_re = re.compile(r"\b(fast|contract|reassoc|nnan|ninf|nsz|arcp|afn)\b")

        with tempfile.TemporaryDirectory(prefix="m5_vec_") as td:
            prof_path = self._build_m5_profile(td)
            for target, target_os, addr32, with_jit, triple, mattr in targets:
                ir_text = lp3.generate_aot_ir(
                    canon_ll,
                    prof_path,
                    target=target,
                    target_os=target_os,
                    address32=addr32,
                    with_jit=with_jit,
                    debug_info=False,
                )
                ll_path = os.path.join(td, f"m5_{target}.ll")
                bc_path = os.path.join(td, f"m5_{target}.bc")
                with open(ll_path, "w", encoding="utf-8") as f:
                    f.write(ir_text)

                # 1. verify_ir --mode pass3-aot
                mod = vir.parse_ir_text(ir_text)
                errs, _stats = vir.verify_pass3_aot(mod, target=target, canonical_path=None)
                self.assertEqual(errs, [], f"{target}: verify_ir failed: {errs}")

                # 2. opt -passes=verify
                res_v = subprocess.run([opt_bin, "-passes=verify", "-disable-output", ll_path], capture_output=True, text=True)
                self.assertEqual(res_v.returncode, 0, f"{target}: opt verify failed:\n{res_v.stderr}")

                # 3. Check positive kernels emitted strip-mined inner loops with ZERO volatile & ZERO fast-math!
                #    Also verify M1: poll-resume block (_vec_ev_stay) checks guards and branches to
                #    {v_prefix}pc_{hdr}_scalar (NOT directly to untyped pc_{hdr}_entry, and NOT back into _vec_outer!).
                for mid in positive_ids:
                    fn = mod.funcs[f"llvmir_aot_fn_{mid}"]
                    inner_blks = [b for b in fn.block_order if b.endswith("_vec_inner")]
                    self.assertEqual(len(inner_blks), 1, f"{target}/{mid}: expected 1 _vec_inner block, got {inner_blks}")
                    for _, ins in fn.blocks[inner_blks[0]]:
                        self.assertNotIn("volatile", ins, f"{target}/{mid}: volatile in inner loop: {ins}")
                        self.assertIsNone(fast_math_re.search(ins), f"{target}/{mid}: fast-math in inner loop: {ins}")
                        self.assertIsNone(vir.VEC_FAST_MATH_RE.search(ins), f"{target}/{mid}: VEC_FAST_MATH_RE hit: {ins}")

                    # M1 poll-resume verification
                    ev_stay_blks = [b for b in fn.block_order if b.endswith("_vec_ev_stay")]
                    self.assertEqual(len(ev_stay_blks), 1, f"{target}/{mid}: expected 1 _vec_ev_stay block")
                    ev_stay = ev_stay_blks[0]
                    m_hdr = re.match(r"^(v\d+_)pc_(\d+)_vec_ev_stay$", ev_stay)
                    self.assertIsNotNone(m_hdr, f"{target}/{mid}: unexpected _vec_ev_stay label {ev_stay}")
                    v_pref, hdr_s = m_hdr.group(1), m_hdr.group(2)
                    scalar_hdr = f"{v_pref}pc_{hdr_s}_scalar"
                    gen_hdr = f"pc_{hdr_s}_entry"
                    vec_entry = f"{v_pref}pc_{hdr_s}_entry"
                    vec_outer = f"{v_pref}pc_{hdr_s}_vec_outer"
                    # Must NOT unconditionally jump straight to generic pc_{hdr}_entry
                    stay_term = fn.blocks[ev_stay][-1][1]
                    self.assertNotEqual(
                        stay_term.strip(),
                        f"br label %{gen_hdr}",
                        f"{target}/{mid}: M1 regression — {ev_stay} jumps directly to untyped {gen_hdr}",
                    )
                    # BFS across guard-chain blocks emitted after ev_stay until leaving the guard chain
                    succs = vir._build_cfg(fn)
                    visited = set()
                    work = [ev_stay]
                    exit_targets = set()
                    while work:
                        cur = work.pop()
                        if cur in visited:
                            continue
                        visited.add(cur)
                        for dst in succs.get(cur, ()):
                            if dst in (scalar_hdr, gen_hdr, vec_entry, vec_outer) or dst.endswith(("_entry", "_scalar", "_outer")):
                                exit_targets.add(dst)
                            else:
                                work.append(dst)
                    self.assertIn(
                        scalar_hdr,
                        exit_targets,
                        f"{target}/{mid}: M1 — {ev_stay} guard chain never reaches {scalar_hdr} (got {exit_targets})",
                    )
                    self.assertIn(
                        gen_hdr,
                        exit_targets,
                        f"{target}/{mid}: M1 — {ev_stay} guard chain never falls back to {gen_hdr} (got {exit_targets})",
                    )
                    self.assertNotIn(vec_outer, exit_targets, f"{target}/{mid}: M1 — {ev_stay} re-enters {vec_outer}!")
                    self.assertNotIn(vec_entry, exit_targets, f"{target}/{mid}: M1 — {ev_stay} re-enters {vec_entry}!")

                # 4. Check negative kernels did NOT emit strip-mined vector loops!
                for mid in negative_ids:
                    fn = mod.funcs[f"llvmir_aot_fn_{mid}"]
                    inner_blks = [b for b in fn.block_order if "_vec_" in b]
                    self.assertEqual(inner_blks, [], f"{target}/{mid}: unexpectedly vectorized: {inner_blks}")

                # 4b. Check C2 float_strict preheader guards (NO uf_smi / sitofp in vector preheader!)
                for mid in ("m020_f32PutLitToF64_strict", "m021_f64ReluFloatZero"):
                    fn = mod.funcs[f"llvmir_aot_fn_{mid}"]
                    outer_blks = [b for b in fn.block_order if b.endswith("_vec_outer")]
                    self.assertEqual(len(outer_blks), 1, f"{target}/{mid}: expected 1 _vec_outer block")
                    outer_b = outer_blks[0]
                    entry_b = outer_b[:-len("_vec_outer")] + "_entry"
                    i_ent = fn.block_order.index(entry_b)
                    i_out = fn.block_order.index(outer_b)
                    preheader_blks = fn.block_order[i_ent:i_out]
                    self.assertTrue(
                        any("uf_sf" in b for b in preheader_blks),
                        f"{target}/{mid}: expected float unbox guard in vector preheader {preheader_blks}",
                    )
                    self.assertFalse(
                        any("uf_smi" in b for b in preheader_blks),
                        f"{target}/{mid}: C2 regression — strict float literal must NOT allow SmallInteger in vector preheader (got {preheader_blks})",
                    )

                # 4c. Check m6: size-only array in m022_sizeOnlySum has NO bounds check (only 1 vab_ok block!)
                fn_m6 = mod.funcs["llvmir_aot_fn_m022_sizeOnlySum"]
                vab_blks = [b for b in fn_m6.block_order if "vab_ok" in b]
                self.assertEqual(
                    len(vab_blks),
                    1,
                    f"{target}/m022_sizeOnlySum: m6 — expected exactly 1 indexed-array bounds check, got {vab_blks}",
                )

                # 5. Check WordArray lazy adoption call and HotState offsets
                use_jit_offs = with_jit and target != "wasm64"
                exp_f32_off = 456 if use_jit_offs else 336
                exp_f64_off = 460 if use_jit_offs else 340
                exp_word_off = 464 if use_jit_offs else 344
                self.assertIn(f"getelementptr inbounds i8, ptr %vm, i64 {exp_f32_off}", ir_text, target)
                self.assertIn(f"getelementptr inbounds i8, ptr %vm, i64 {exp_f64_off}", ir_text, target)
                self.assertIn(f"getelementptr inbounds i8, ptr %vm, i64 {exp_word_off}", ir_text, target)
                self.assertIn("@llvmir_aot_try_adopt_word_ci(", ir_text, target)
                self.assertIn("@llvmir_aot_is_bitxor_sel(", ir_text, target)

                # 6. opt -O3 -pass-remarks=loop-vectorize MUST report "vectorized loop" for ALL 10 positive kernels
                #    and ZERO "loop not vectorized" warnings!
                opt_cmd = [opt_bin, "-O3", "-pass-remarks=loop-vectorize", ll_path, "-o", bc_path]
                if mattr:
                    opt_cmd.insert(2, f"-mattr={mattr}")
                res_opt = subprocess.run(opt_cmd, capture_output=True, text=True)
                self.assertEqual(res_opt.returncode, 0, f"{target}: opt -O3 failed:\n{res_opt.stderr}")
                self.assertNotIn("loop not vectorized", res_opt.stderr, f"{target}: unexpected vectorization warning:\n{res_opt.stderr}")
                # Check per-function vectorization in optimized IR (vector instructions <N x ...> inside each positive fn!)
                opt_ll_path = os.path.join(td, f"m5_{target}_opt.ll")
                res_dis = subprocess.run([opt_bin, "-S", bc_path, "-o", opt_ll_path], capture_output=True, text=True)
                self.assertEqual(res_dis.returncode, 0, f"{target}: opt -S failed")
                opt_mod = vir.parse_ir_text(open(opt_ll_path, "r", encoding="utf-8").read())
                vec_ty_re = re.compile(r"<\d+\s+x\s+(?:float|double|i32|i16|i8|i64)>")
                for mid in positive_ids:
                    ofn = opt_mod.funcs[f"llvmir_aot_fn_{mid}"]
                    fn_body = "\n".join(ins for b in ofn.block_order for _, ins in ofn.blocks[b])
                    self.assertRegex(fn_body, vec_ty_re, f"{target}/{mid}: optimized IR has no vector ops!")
                vec_remarks = [ln for ln in res_opt.stderr.splitlines() if "vectorized loop" in ln]
                self.assertGreaterEqual(
                    len(vec_remarks),
                    len(positive_ids),
                    f"{target}: expected >= {len(positive_ids)} vectorized loops, got {len(vec_remarks)}:\n{res_opt.stderr}",
                )

                # 7. llc cross-ISA SIMD instruction verification!
                llc_cmd = [llc_bin, f"-mtriple={triple}", "-O3", bc_path, "-o", "-"]
                if mattr:
                    llc_cmd.insert(2, f"-mattr={mattr}")
                res_llc = subprocess.run(llc_cmd, capture_output=True, text=True)
                self.assertEqual(res_llc.returncode, 0, f"{target}: llc failed:\n{res_llc.stderr}")
                asm = res_llc.stdout
                if target == "x86_64":
                    for pat in (r"\baddps\b", r"\bmulpd\b", r"\baddpd\b", r"\bdivpd\b", r"\bpxor\b", r"\bpadd[dq]\b"):
                        self.assertRegex(asm, pat, f"x86_64 missing SIMD instruction matching {pat}")
                elif target == "aarch64":
                    for pat in (r"\bfadd\s+v\d+\.4s", r"\bfadd\s+v\d+\.2d", r"\bfmul\s+v\d+\.2d", r"\bfdiv\s+v\d+\.2d", r"\beor\s+v\d+\.16b", r"\badd\s+v\d+\.(?:4s|2d|16b)"):
                        self.assertRegex(asm, pat, f"aarch64 missing NEON instruction matching {pat}")
                else:  # wasm64+simd128
                    for pat in (r"\bf32x4\.add\b", r"\bf64x2\.add\b", r"\bf64x2\.mul\b", r"\bf64x2\.div\b", r"\bv128\.xor\b", r"\bi(?:32x4|64x2)\.add\b"):
                        self.assertRegex(asm, pat, f"wasm64+simd128 missing SIMD128 instruction matching {pat}")


if __name__ == "__main__":
    unittest.main()
