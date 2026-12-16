#!/usr/bin/env python3
"""Unit, IR golden, verifier, and LLVM opt unroll tests for Milestone M4b:
  <llvmAotType:as:>, <llvmAotUnroll:>, <llvmAotVectorize>
"""
import contextlib
import io
import itertools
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

import extract_aot_profile as eap
import lower_pass3_aot as lp3
import verify_ir as vir


def make_header_oop(num_args: int, num_temps: int, num_lits: int = 2) -> str:
    hd = (1 << 63) | ((num_args & 0xF) << 27) | ((num_temps & 0x3F) << 21) | ((num_lits & 0x7FFF) << 3) | 1
    return f"0x{hd:016x}"


def make_entry(
    name: str,
    bc: list,
    num_args: int,
    num_temps: int,
    num_lits: int = 2,
    **extra,
) -> dict:
    hd_hex = make_header_oop(num_args, num_temps, num_lits)
    hd_int = int(hd_hex, 16)
    entry = {
        "name": name,
        "header_oop": hd_hex,
        "num_args": num_args,
        "num_temps": num_temps,
        "num_literals": num_lits,
        "bc_start": (hd_int & 0x3FFF8) + 16,
        "bc_len": len(bc),
        "fnv1a_64": f"0x{eap.fnv1a_64(hd_int, bc):016x}",
        "bytecodes": list(bc),
    }
    entry.update(extra)
    return entry


# Pure SistaV1 loop: sum := 0. 1 to: bytes size do: [:i | sum := sum + (bytes at: i)]. ^sum
# args: bytes(0); temps: bytes(0), i(1), sum(2)
BYTE_SUM_BC = [
    80, 210,              # 0..1: sum := 0
    81, 209,              # 2..3: i := 1
    65, 64, 114, 100,     # 4..7: i <= bytes size
    239, 14,              # 8..9: jumpFalse -> 24
    66, 64, 65, 112, 96, 210,  # 10..15: sum := sum + (bytes at: i)
    65, 81, 96, 209,      # 16..19: i := i + 1
    225, 255, 237, 236,   # 20..23: jump -20 -> 4
    66, 92,               # 24..25: ^ sum
]

# Pure SistaV1 SmallInteger reduction loop: acc := 0. i := 1. [i <= n] whileTrue: [acc := acc + i. i := i + 1]. ^acc
# args: n(0); temps: n(0), i(1), acc(2)
SMI_SUM_BC = [
    80, 210,              # 0..1: acc := 0
    81, 209,              # 2..3: i := 1
    65, 64, 100,          # 4..6: i <= n
    239, 12,              # 7..8: jumpFalse -> 21
    66, 65, 96, 210,      # 9..12: acc := acc + i
    65, 81, 96, 209,      # 13..16: i := i + 1
    225, 255, 237, 239,   # 17..20: jump -17 -> 4
    66, 92,               # 21..22: ^ acc
]

# Nested loop (outer i=1..n, inner j=1..n, acc := acc + 1): outer header=4, inner header=11
# args: n(0); temps: n(0), i(1), j(2), acc(3)
NESTED_LOOP_BC = [
    80, 211,              # 0..1: acc := 0
    81, 209,              # 2..3: i := 1
    65, 64, 100,          # 4..6: i <= n
    239, 25,              # 7..8: jumpFalse -> 34
    81, 210,              # 9..10: j := 1
    66, 64, 100,          # 11..13: j <= n
    239, 12,              # 14..15: jumpFalse -> 28
    67, 81, 96, 211,      # 16..19: acc := acc + 1
    66, 81, 96, 210,      # 20..23: j := j + 1
    225, 255, 237, 239,   # 24..27: jump -17 -> 11 (inner back-edge)
    65, 81, 96, 209,      # 28..31: i := i + 1
    225, 255, 237, 226,   # 32..35: wait, adjust jump target below
]
# Recompute exact offsets for NESTED_LOOP_BC:
# pc 0..1: 80, 211
# pc 2..3: 81, 209
# pc 4..6: 65, 64, 100
# pc 7..8: 239, 27  -> 9 + 27 = 36
# pc 9..10: 81, 210
# pc 11..13: 66, 64, 100
# pc 14..15: 239, 12 -> 16 + 12 = 28
# pc 16..19: 67, 81, 96, 211
# pc 20..23: 66, 81, 96, 210
# pc 24..27: 225, 255, 237, 239 (next=28, off=239-256=-17 -> 11)
# pc 28..31: 65, 81, 96, 209
# pc 32..35: 225, 255, 237, 224 (next=36, off=224-256=-32 -> 4)
# pc 36..37: 67, 92
NESTED_LOOP_BC = [
    80, 211,
    81, 209,
    65, 64, 100,
    239, 27,
    81, 210,
    66, 64, 100,
    239, 12,
    67, 81, 96, 211,
    66, 81, 96, 210,
    225, 255, 237, 239,
    65, 81, 96, 209,
    225, 255, 237, 224,
    67, 92,
]

# Float add/mul: ^ (a + b) * a   (args: a(0), b(1); temps: 2)
FLOAT_ARITH_BC = [
    64, 65, 96,           # a + b
    64, 104,              # * a
    92,                   # ^ top
]

# Send inside loop (to test post-reload specialization re-guard!):
# args: arr(0), cb(1); temps: arr(0), cb(1), i(2), sum(3)
LOOP_WITH_SEND_BC = [
    80, 211,              # 0..1: sum := 0
    81, 210,              # 2..3: i := 1
    66, 64, 114, 100,     # 4..7: i <= arr size
    239, 18,              # 8..9: jumpFalse -> 28
    65, 121, 216,         # 10..12: cb value; pop
    67, 64, 66, 112, 96, 211,  # 13..18: sum := sum + (arr at: i)
    66, 81, 96, 210,      # 19..22: i := i + 1
    225, 255, 237, 232,   # 23..26: next=27, off=-24 -> 3? Wait: next=27, want 4 -> off=-23 = 233
    67, 92,               # 27..28 -> adjust!
]
# Exact offsets for LOOP_WITH_SEND_BC:
# 0..1: 80, 211
# 2..3: 81, 210
# 4..7: 66, 64, 114, 100
# 8..9: 239, 17 -> next=10, target=27
# 10..12: 65, 121, 216
# 13..18: 67, 64, 66, 112, 96, 211
# 19..22: 66, 81, 96, 210
# 23..26: 225, 255, 237, 233 (next=27, off=233-256=-23 -> 4)
# 27..28: 67, 92
LOOP_WITH_SEND_BC = [
    80, 211,
    81, 210,
    66, 64, 114, 100,
    239, 17,
    65, 121, 216,
    67, 64, 66, 112, 96, 211,
    66, 81, 96, 210,
    225, 255, 237, 233,
    67, 92,
]


def find_canonical_ll() -> str:
    env_p = os.environ.get("LLVMIR_CANONICAL_LL", "")
    if env_p:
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


def find_opt_bin() -> str:
    env_p = os.environ.get("LLVMIR_OPT", "")
    if env_p:
        if not (os.path.isfile(env_p) and os.access(env_p, os.X_OK)):
            raise RuntimeError(f"LLVMIR_OPT is set but is not an executable file: {env_p}")
        return env_p
    for p in (
        os.path.expanduser("~/.local/opt/llvm/bin/opt"),
        "/usr/local/opt/llvm/bin/opt",
        shutil.which("opt") or "",
    ):
        if p and os.path.isfile(p) and os.access(p, os.X_OK):
            return p
    return ""


CANONICAL_LL = find_canonical_ll()
OPT_BIN = find_opt_bin()


# C1 regression: ^ bytes at: self idx   (args: bytes(0); temps: bytes(0))
# Stack at pc 2 (send #idx): [bytes(%stk.0), self(%stk.1)] -> surviving=1 -> %stk.0 aliases %tmp.0!
C1_STACK_ALIAS_BC = [
    64,   # 0: pushTemp 0 (bytes)
    76,   # 1: pushReceiver (self)
    128,  # 2: send literal 0 (#idx), 0 args
    112,  # 3: special send at:
    92,   # 4: returnTop
]

# C1 OSR + temp-alias regression:
# copy := bytes. sum := 0. i := 1. [i <= copy size] whileTrue: [self tick. sum := sum + (copy at: i). i := i + 1]. ^sum
# args: bytes(0); temps: bytes(0), copy(1), i(2), sum(3)
# 0..1: 64, 209 (copy := bytes)
# 2..3: 80, 211 (sum := 0)
# 4..5: 81, 210 (i := 1)
# 6..9: 66, 65, 114, 100 (i <= copy size)
# 10..11: 239, 17 (next=12, jumpFalse -> 29)
# 12..14: 76, 128, 216 (self tick; pop)
# 15..20: 67, 65, 66, 112, 96, 211 (sum := sum + (copy at: i))
# 21..24: 66, 81, 96, 210 (i := i + 1)
# 25..28: 225, 255, 237, 233 (next=29, off=233-256=-23 -> 6)
# 29..30: 67, 92 (^ sum)
C1_TEMP_ALIAS_LOOP_BC = [
    64, 209,
    80, 211,
    81, 210,
    66, 65, 114, 100,
    239, 17,
    76, 128, 216,
    67, 65, 66, 112, 96, 211,
    66, 81, 96, 210,
    225, 255, 237, 233,
    67, 92,
]


class TestM4bSchemaAndMerge(unittest.TestCase):
    def test_existing_core_profile_valid(self):
        prof_path = os.path.join(REPO_ROOT, "src", "llvmir", "profiles", "aot_core_profile.json")
        with open(prof_path, "r", encoding="utf-8") as f:
            prof = json.load(f)
        self.assertGreater(len(prof["methods"]), 100)
        for it in prof["methods"]:
            norm, err = eap._validate_and_normalize_entry(it)
            self.assertIsNone(err, f"Failed on {it['name']}: {err}")
            self.assertNotIn("specializations", norm)
            self.assertNotIn("aot_unroll", norm)
            self.assertNotIn("aot_vectorize", norm)

    def test_valid_specializations_and_loop_hints(self):
        for t in eap.ALLOWED_AOT_TYPES:
            e = make_entry(
                "MyBench>>#sum:",
                BYTE_SUM_BC,
                1,
                3,
                specializations=[{"types": {"self": t, "0": t}, "unroll": 4, "vectorize": True, "sources": ["p15"]}],
            )
            norm, err = eap._validate_and_normalize_entry(e)
            self.assertIsNone(err, f"Type {t} rejected: {err}")
            self.assertEqual(list(norm["specializations"][0]["types"].items()), [("self", t), ("0", t)])
            self.assertEqual(norm["specializations"][0]["unroll"], 4)
            self.assertTrue(norm["specializations"][0]["vectorize"])

        # Top-level generic unroll=1 (disable) and unroll=32 (max)
        for u in (1, 2, 16, 32):
            e = make_entry("MyBench>>#sum:", BYTE_SUM_BC, 1, 3, aot_unroll=u, aot_vectorize=True)
            norm, err = eap._validate_and_normalize_entry(e)
            self.assertIsNone(err)
            self.assertEqual(norm["aot_unroll"], u)
            self.assertTrue(norm["aot_vectorize"])

        # aot_vectorize=False omitted
        e = make_entry("MyBench>>#sum:", BYTE_SUM_BC, 1, 3, aot_vectorize=False)
        norm, err = eap._validate_and_normalize_entry(e)
        self.assertIsNone(err)
        self.assertNotIn("aot_vectorize", norm)

    def test_reject_invalid_schema(self):
        bad_cases = [
            # Invalid type name
            {"specializations": [{"types": {"0": "Float"}}]},
            {"specializations": [{"types": {"0": "Object"}}]},
            {"specializations": [{"types": {"0": "String"}}]},
            {"specializations": [{"types": {"0": 123}}]},
            # Empty types
            {"specializations": [{"types": {}}]},
            # Out-of-range / malformed arg indices (num_args = 1 -> only "self" or "0")
            {"specializations": [{"types": {"1": "SmallInteger"}}]},
            {"specializations": [{"types": {"-1": "SmallInteger"}}]},
            {"specializations": [{"types": {"00": "SmallInteger"}}]},
            {"specializations": [{"types": {"x": "SmallInteger"}}]},
            # Minor #1: non-ASCII Unicode digits must be rejected cleanly without ValueError
            {"specializations": [{"types": {"\u00b2": "SmallInteger"}}]},
            {"specializations": [{"types": {"\u0661": "SmallInteger"}}]},
            # Unroll out of 1..32 or wrong type
            {"aot_unroll": 0},
            {"aot_unroll": -1},
            {"aot_unroll": 33},
            {"aot_unroll": True},
            {"aot_unroll": False},
            {"aot_unroll": "4"},
            {"specializations": [{"types": {"0": "ByteArray"}, "unroll": 0}]},
            {"specializations": [{"types": {"0": "ByteArray"}, "unroll": 33}]},
            {"specializations": [{"types": {"0": "ByteArray"}, "unroll": True}]},
            # Vectorize wrong type
            {"aot_vectorize": 1},
            {"aot_vectorize": "true"},
            {"specializations": [{"types": {"0": "ByteArray"}, "vectorize": 1}]},
            # Unknown key
            {"specializations": [{"types": {"0": "ByteArray"}, "extra_bogus": 1}]},
        ]
        for extra in bad_cases:
            e = make_entry("MyBench>>#sum:", BYTE_SUM_BC, 1, 3, **extra)
            norm, err = eap._validate_and_normalize_entry(e)
            self.assertIsNone(norm, f"Expected rejection for {extra}")
            self.assertIsNotNone(err, f"Expected error message for {extra}")

    def test_dedup_twin_and_all_6_permutations_byte_identical(self):
        # 3 profiles sharing identical (header_oop, bytecodes) with overlapping & conflicting hints
        p1 = {
            "format_version": 1,
            "methods": [
                make_entry(
                    "KernelA>>#sum:",
                    BYTE_SUM_BC,
                    1,
                    3,
                    aot_unroll=4,
                    aot_vectorize=True,
                    specializations=[
                        {"types": {"0": "ByteArray"}, "unroll": 4, "vectorize": True, "sources": ["p1"]},
                        {"types": {"0": "Array"}, "unroll": 2, "sources": ["p1"]},
                    ],
                    sources=["p1"],
                    aliases=["KernelA>>#sum:"],
                ),
            ],
        }
        p2 = {
            "format_version": 1,
            "methods": [
                make_entry(
                    "KernelB>>#sum:",
                    BYTE_SUM_BC,
                    1,
                    3,
                    aot_unroll=8,  # conflicts with 4 -> must drop across ALL 6 permutations!
                    aot_vectorize=False,  # conflicts with True -> must drop across ALL 6 permutations!
                    specializations=[
                        {"types": {"0": "ByteArray"}, "unroll": 4, "vectorize": True, "sources": ["p2"]},  # agrees!
                        {"types": {"0": "Array"}, "unroll": 8, "sources": ["p2"]},  # conflicts (2 vs 8) -> drop unroll!
                        {"types": {"0": "ByteString", "self": "SmallInteger"}, "unroll": 4, "sources": ["p2"]},
                    ],
                    sources=["p2"],
                    aliases=["KernelB>>#sum:"],
                ),
            ],
        }
        p3 = {
            "format_version": 1,
            "methods": [
                make_entry(
                    "KernelC>>#sum:",
                    BYTE_SUM_BC,
                    1,
                    3,
                    aot_unroll=4,  # agrees with p1, conflicts with p2 -> still MUST stay dropped!
                    aot_vectorize=True,
                    specializations=[
                        {"types": {"0": "ByteArray"}, "unroll": 4, "vectorize": True, "sources": ["p3"]},
                        {"types": {"0": "Array"}, "unroll": 2, "sources": ["p3"]},  # conflicts with p2 -> stays dropped!
                    ],
                    sources=["p3"],
                    aliases=["KernelC>>#sum:"],
                ),
            ],
        }

        canon_ll = find_canonical_ll()
        with tempfile.TemporaryDirectory() as td:
            paths = []
            for idx, prof in enumerate((p1, p2, p3), start=1):
                pp = os.path.join(td, f"p{idx}.json")
                with open(pp, "w", encoding="utf-8") as f:
                    json.dump(prof, f)
                paths.append(pp)

            json_outputs = []
            ir_outputs = []
            for perm_i, perm in enumerate(itertools.permutations(paths)):
                out_json = os.path.join(td, f"merged_{perm_i}.json")
                res = subprocess.run(
                    [
                        sys.executable,
                        os.path.join(TOOLS_DIR, "extract_aot_profile.py"),
                        "--merge-profile", perm[0],
                        "--merge-profile", perm[1],
                        "--merge-profile", perm[2],
                        "-o", out_json,
                    ],
                    capture_output=True,
                    text=True,
                    check=True,
                )
                self.assertIn("conflicting", res.stderr)
                with open(out_json, "r", encoding="utf-8") as rf:
                    raw_json = rf.read()
                json_outputs.append(raw_json)
                if canon_ll:
                    ir_text = lp3.generate_aot_ir(
                        canon_ll, out_json, target="x86_64", target_os="linux", address32=False, with_jit=True
                    )
                    ir_outputs.append(ir_text)

            # All 6 permutations MUST produce byte-identical JSON AND byte-identical IR!
            for i in range(1, 6):
                self.assertEqual(json_outputs[0], json_outputs[i], f"JSON diverged on permutation {i}")
                if ir_outputs:
                    self.assertEqual(ir_outputs[0], ir_outputs[i], f"IR diverged on permutation {i}")

            merged = json.loads(json_outputs[0])
            self.assertEqual(len(merged["methods"]), 1)
            m = merged["methods"][0]
            self.assertEqual(m["name"], "KernelA>>#sum:")
            self.assertEqual(m["sources"], ["p1", "p2", "p3"])
            self.assertEqual(m["aliases"], ["KernelA>>#sum:", "KernelB>>#sum:", "KernelC>>#sum:"])
            # Conflicting generic unroll (4 vs 8 vs 4) dropped; opt-in vectorize (True | False | True) preserved!
            self.assertNotIn("aot_unroll", m)
            self.assertTrue(m["aot_vectorize"])
            # 3 specs ordered by (-len(types), canonical (self-first, numeric) key order)
            specs = m["specializations"]
            self.assertEqual(len(specs), 3)
            # Most specific first (2 typed params) with "self" before "0"
            self.assertEqual(list(specs[0]["types"].items()), [("self", "SmallInteger"), ("0", "ByteString")])
            self.assertEqual(specs[0]["unroll"], 4)
            # Array spec: conflicting unroll (2 vs 8) dropped
            self.assertEqual(specs[1]["types"], {"0": "Array"})
            self.assertNotIn("unroll", specs[1])
            self.assertEqual(specs[1]["sources"], ["p1", "p2", "p3"])
            # ByteArray spec: identical unroll=4, vectorize=True preserved!
            self.assertEqual(specs[2]["types"], {"0": "ByteArray"})
            self.assertEqual(specs[2]["unroll"], 4)
            self.assertTrue(specs[2]["vectorize"])
            self.assertEqual(specs[2]["sources"], ["p1", "p2", "p3"])

    def test_merge_absent_no_opinion_and_3way_conflict_all_permutations(self):
        # Moderate #2: absent (None / omitted vectorize) means "no opinion", NEVER a conflict!
        # Test unhinted + hinted + unhinted across all 6 permutations for BOTH generic and per-spec hints.
        p_unhinted1 = {
            "format_version": 1,
            "methods": [
                make_entry(
                    "Core>>#sum:",
                    BYTE_SUM_BC,
                    1,
                    3,
                    specializations=[{"types": {"0": "ByteArray"}, "sources": ["core1"]}],
                    sources=["core1"],
                    aliases=["Core>>#sum:"],
                )
            ],
        }
        p_hinted = {
            "format_version": 1,
            "methods": [
                make_entry(
                    "Core>>#sum:",
                    BYTE_SUM_BC,
                    1,
                    3,
                    aot_unroll=4,
                    aot_vectorize=True,
                    specializations=[
                        {"types": {"0": "ByteArray"}, "unroll": 4, "vectorize": True, "sources": ["app"]}
                    ],
                    sources=["app"],
                    aliases=["Core>>#sum:"],
                )
            ],
        }
        p_unhinted2 = {
            "format_version": 1,
            "methods": [
                make_entry(
                    "Core>>#sum:",
                    BYTE_SUM_BC,
                    1,
                    3,
                    sources=["core2"],
                    aliases=["Core>>#sum:"],
                )
            ],
        }
        with tempfile.TemporaryDirectory() as td:
            paths = []
            for idx, prof in enumerate((p_unhinted1, p_hinted, p_unhinted2), start=1):
                pp = os.path.join(td, f"u{idx}.json")
                with open(pp, "w", encoding="utf-8") as f:
                    json.dump(prof, f)
                paths.append(pp)

            outs = []
            for pi, perm in enumerate(itertools.permutations(paths)):
                out_json = os.path.join(td, f"out_u_{pi}.json")
                res = subprocess.run(
                    [
                        sys.executable,
                        os.path.join(TOOLS_DIR, "extract_aot_profile.py"),
                        "--merge-profile", perm[0],
                        "--merge-profile", perm[1],
                        "--merge-profile", perm[2],
                        "-o", out_json,
                    ],
                    capture_output=True,
                    text=True,
                    check=True,
                )
                self.assertNotIn("conflicting", res.stderr)
                with open(out_json, "r", encoding="utf-8") as rf:
                    outs.append(rf.read())
            for i in range(1, len(outs)):
                self.assertEqual(outs[0], outs[i], f"Unhinted+hinted merge diverged on perm {i}")
            m = json.loads(outs[0])["methods"][0]
            self.assertEqual(m["aot_unroll"], 4)
            self.assertTrue(m["aot_vectorize"])
            self.assertEqual(m["specializations"][0]["unroll"], 4)
            self.assertTrue(m["specializations"][0]["vectorize"])

        # Now test 4 + 8 + None (conflict even with absent entry) AND 4 + 8 + 4 across all 6 permutations!
        for label, vals in (("4_8_none", (4, 8, None)), ("4_8_4", (4, 8, 4))):
            with tempfile.TemporaryDirectory() as td:
                paths = []
                for idx, uv in enumerate(vals, start=1):
                    extra_m = {"aot_unroll": uv} if uv is not None else {}
                    sp = {"types": {"0": "ByteArray"}, "sources": [f"s{idx}"]}
                    if uv is not None:
                        sp["unroll"] = uv
                    prof = {
                        "format_version": 1,
                        "methods": [
                            make_entry(
                                "Core>>#sum:",
                                BYTE_SUM_BC,
                                1,
                                3,
                                specializations=[sp],
                                sources=[f"s{idx}"],
                                aliases=["Core>>#sum:"],
                                **extra_m,
                            )
                        ],
                    }
                    pp = os.path.join(td, f"{label}_{idx}.json")
                    with open(pp, "w", encoding="utf-8") as f:
                        json.dump(prof, f)
                    paths.append(pp)

                outs = []
                for pi, perm in enumerate(itertools.permutations(paths)):
                    out_json = os.path.join(td, f"{label}_out_{pi}.json")
                    res = subprocess.run(
                        [
                            sys.executable,
                            os.path.join(TOOLS_DIR, "extract_aot_profile.py"),
                            "--merge-profile", perm[0],
                            "--merge-profile", perm[1],
                            "--merge-profile", perm[2],
                            "-o", out_json,
                        ],
                        capture_output=True,
                        text=True,
                        check=True,
                    )
                    self.assertIn("conflicting", res.stderr)
                    with open(out_json, "r", encoding="utf-8") as rf:
                        outs.append(rf.read())
                for i in range(1, len(outs)):
                    self.assertEqual(outs[0], outs[i], f"{label} merge diverged on perm {i}")
                m = json.loads(outs[0])["methods"][0]
                self.assertNotIn("aot_unroll", m, label)
                self.assertNotIn("unroll", m["specializations"][0], label)

    def test_canonical_types_key_order_and_spec_sorting(self):
        # Verify exact parity with llvm.st LLVMAOTProfileExporter:
        # - "self" comes before numeric keys; numeric keys sort numerically ("2" before "10")
        # - {self: Array, 0: SmallInteger} sorts BEFORE {self: ByteArray, 0: Array}
        # - {2: SmallInteger} sorts BEFORE {10: SmallInteger}
        # Method with 11 args (indices 0..10), simple ^ self (bc = [88])
        e = make_entry(
            "ManyArgs>>#m:",
            [88],
            11,
            11,
            specializations=[
                {"types": {"0": "Array", "self": "ByteArray"}, "sources": ["s1"]},
                {"types": {"10": "SmallInteger"}, "sources": ["s2"]},
                {"types": {"0": "SmallInteger", "self": "Array"}, "sources": ["s3"]},
                {"types": {"2": "SmallInteger"}, "sources": ["s4"]},
            ],
        )
        norm, err = eap._validate_and_normalize_entry(e)
        self.assertIsNone(err)
        specs = norm["specializations"]
        self.assertEqual(len(specs), 4)
        self.assertEqual(list(specs[0]["types"].items()), [("self", "Array"), ("0", "SmallInteger")])
        self.assertEqual(list(specs[1]["types"].items()), [("self", "ByteArray"), ("0", "Array")])
        self.assertEqual(list(specs[2]["types"].items()), [("2", "SmallInteger")])
        self.assertEqual(list(specs[3]["types"].items()), [("10", "SmallInteger")])

        # Also check single-spec key order with self, 10, 2, 0
        e2 = make_entry(
            "ManyArgs>>#m2:",
            [88],
            11,
            11,
            specializations=[
                {"types": {"10": "Array", "2": "ByteArray", "0": "SmallInteger", "self": "ByteString"}}
            ],
        )
        norm2, err2 = eap._validate_and_normalize_entry(e2)
        self.assertIsNone(err2)
        self.assertEqual(
            list(norm2["specializations"][0]["types"].keys()),
            ["self", "0", "2", "10"],
        )

    def test_cap_at_4_specializations(self):
        specs = [{"types": {"0": t}, "sources": [f"s_{t}"]} for t in eap.ALLOWED_AOT_TYPES]
        self.assertEqual(len(specs), 8)
        e = make_entry("MyBench>>#sum:", BYTE_SUM_BC, 1, 3, specializations=specs)
        stderr_buf = io.StringIO()
        with contextlib.redirect_stderr(stderr_buf):
            norm, err = eap._validate_and_normalize_entry(e)
        self.assertIsNone(err)
        self.assertEqual(len(norm["specializations"]), 4)
        self.assertIn("capping specializations", stderr_buf.getvalue())


class TestM4bIRAndOptUnroll(unittest.TestCase):
    def _build_test_profile(self, td: str) -> str:
        prof = {
            "format_version": 1,
            "methods": [
                make_entry(
                    "Bench>>#byteSum:",
                    BYTE_SUM_BC,
                    1,
                    3,
                    id="m000_Bench_byteSum",
                    specializations=[
                        {"types": {"0": "ByteArray"}, "unroll": 4, "vectorize": True, "sources": ["test"]},
                        {"types": {"0": "Array"}, "unroll": 2, "sources": ["test"]},
                    ],
                ),
                make_entry(
                    "Bench>>#smiSum:",
                    SMI_SUM_BC,
                    1,
                    3,
                    id="m001_Bench_smiSum",
                    specializations=[
                        {"types": {"0": "SmallInteger"}, "unroll": 4, "sources": ["test"]},
                    ],
                ),
                make_entry(
                    "Bench>>#nested:",
                    NESTED_LOOP_BC,
                    1,
                    4,
                    id="m002_Bench_nested",
                    aot_unroll=1,  # unroll.disable on generic innermost loop only!
                ),
                make_entry(
                    "Bench>>#floatCalc:and:",
                    FLOAT_ARITH_BC,
                    2,
                    2,
                    id="m003_Bench_floatCalc",
                    specializations=[
                        {"types": {"0": "SmallFloat64", "1": "SmallFloat64"}, "sources": ["test"]},
                    ],
                ),
                make_entry(
                    "Bench>>#loopWithSend:cb:",
                    LOOP_WITH_SEND_BC,
                    2,
                    4,
                    id="m004_Bench_loopWithSend",
                    specializations=[
                        {"types": {"0": "ByteArray"}, "unroll": 4, "sources": ["test"]},
                    ],
                ),
                make_entry(
                    "Bench>>#c1StackAlias:",
                    C1_STACK_ALIAS_BC,
                    1,
                    1,
                    id="m005_Bench_c1StackAlias",
                    specializations=[
                        {"types": {"0": "ByteArray"}, "sources": ["test"]},
                    ],
                ),
                make_entry(
                    "Bench>>#c1TempAliasLoop:",
                    C1_TEMP_ALIAS_LOOP_BC,
                    1,
                    4,
                    id="m006_Bench_c1TempAliasLoop",
                    specializations=[
                        {"types": {"0": "ByteArray"}, "unroll": 4, "sources": ["test"]},
                    ],
                ),
            ],
        }
        pp = os.path.join(td, "m4b_test_profile.json")
        with open(pp, "w", encoding="utf-8") as f:
            json.dump(prof, f, indent=2)
        return pp

    @unittest.skipUnless(bool(CANONICAL_LL) and bool(OPT_BIN), "canonical.ll or opt not built")
    def test_ir_golden_all_targets_and_debug_info(self):
        canon_ll = find_canonical_ll()
        opt_bin = find_opt_bin()
        configs = [
            ("x86_64", "linux", False, True, False),
            ("x86_64", "linux", False, False, False),
            ("x86_64", "linux", False, True, True),  # --debug-info!
            ("aarch64", "linux", False, True, False),
            ("aarch64", "darwin", False, False, False),
            ("wasm64", "emscripten", False, False, False),
            ("wasm64", "emscripten", True, False, False),
            ("wasm64", "emscripten", False, True, False),  # Minor #2: with_jit ignored on wasm64!
        ]
        with tempfile.TemporaryDirectory() as td:
            prof_path = self._build_test_profile(td)
            for target, target_os, addr32, with_jit, dbg in configs:
                tag = f"{target}_{target_os}_a32={int(addr32)}_jit={int(with_jit)}_dbg={int(dbg)}"
                ir_text = lp3.generate_aot_ir(
                    canon_ll,
                    prof_path,
                    target=target,
                    target_os=target_os,
                    address32=addr32,
                    with_jit=with_jit,
                    debug_info=dbg,
                )

                # 1. Zero function-level mustprogress anywhere (only bounded <=256 strip-mined inner loops carry llvm.loop.mustprogress)!
                self.assertFalse(
                    re.search(r"^define\b[^\n]*\bmustprogress\b", ir_text, re.MULTILINE),
                    f"{tag}: forbidden function-level mustprogress found",
                )

                # 2. Zero ret i64 15 (AOT_DECLINE_SENTINEL) inside any @llvmir_aot_fn_*!
                mod = vir.parse_ir_text(ir_text)
                for fn in mod.funcs.values():
                    if not fn.name.startswith("llvmir_aot_fn_"):
                        continue
                    for blk in fn.block_order:
                        for _, ins in fn.blocks[blk]:
                            self.assertFalse(
                                re.match(r"^ret\s+i64\s+15\b", ins),
                                f"{tag}: forbidden ret i64 15 in @{fn.name}:{blk}",
                            )

                # 3. Verify HotState classIndex offsets match spur64_types.h
                use_jit_offs = with_jit and target != "wasm64"
                exp_arr_off = 440 if use_jit_offs else 320
                exp_barr_off = 444 if use_jit_offs else 324
                fn_bs = mod.funcs["llvmir_aot_fn_m000_Bench_byteSum"]
                bs_text = "\n".join(ins for blk in fn_bs.block_order for _, ins in fn_bs.blocks[blk])
                self.assertIn(f"getelementptr inbounds i8, ptr %vm, i64 {exp_arr_off}", bs_text, tag)
                self.assertIn(f"getelementptr inbounds i8, ptr %vm, i64 {exp_barr_off}", bs_text, tag)
                self.assertIn("spec_chk_1", fn_bs.blocks, tag)
                self.assertIn("spec_chk_2", fn_bs.blocks, tag)
                self.assertIn("osr_spec_chk_4_1", fn_bs.blocks, tag)
                self.assertIn("osr_spec_chk_4_2", fn_bs.blocks, tag)
                self.assertIn("v1_pc_0_entry", fn_bs.blocks, tag)
                self.assertIn("v2_pc_0_entry", fn_bs.blocks, tag)

                # 4. Verify BOTH latches of v1_pc_4_scalar (and v2_pc_4_entry) share the EXACT SAME !llvm.loop !Lk!
                for hdr_lbl in ("v1_pc_4_scalar", "v2_pc_4_entry"):
                    latch_mds = []
                    for blk in fn_bs.block_order:
                        for _, ins in fn_bs.blocks[blk]:
                            if f"label %{hdr_lbl}" in ins and "!llvm.loop !" in ins:
                                m_md = re.search(r"!llvm\.loop\s+!(\d+)", ins)
                                self.assertIsNotNone(m_md, f"{tag}: missing loop md in {ins}")
                                latch_mds.append(int(m_md.group(1)))
                    self.assertEqual(len(latch_mds), 2, f"{tag}: expected 2 latches with !llvm.loop on {hdr_lbl}, got {latch_mds}")
                    self.assertEqual(latch_mds[0], latch_mds[1], f"{tag}: latch metadata IDs differ on {hdr_lbl}: {latch_mds}")

                # 5. Verify nested loop only attaches !llvm.loop to INNER header (pc_11_entry), NOT outer (pc_4_entry)!
                fn_nest = mod.funcs["llvmir_aot_fn_m002_Bench_nested"]
                inner_mds = []
                outer_mds = []
                for blk in fn_nest.block_order:
                    for _, ins in fn_nest.blocks[blk]:
                        if "!llvm.loop !" in ins:
                            if "label %pc_11_entry" in ins:
                                inner_mds.append(ins)
                            if "label %pc_4_entry" in ins:
                                outer_mds.append(ins)
                self.assertEqual(len(inner_mds), 2, f"{tag}: inner loop must have 2 !llvm.loop latches")
                self.assertEqual(len(outer_mds), 0, f"{tag}: outer loop must NOT have !llvm.loop")
                self.assertIn('!"llvm.loop.unroll.disable"', ir_text, tag)
                self.assertIn('!"llvm.loop.unroll.count", i32 4', ir_text, tag)
                self.assertIn('!"llvm.loop.vectorize.enable", i1 true', ir_text, tag)

                # 6. Verify ZERO duplicate metadata ID definitions (including under --debug-info!)
                md_defs = re.findall(r"^!(\d+)\s*=", ir_text, re.MULTILINE)
                self.assertEqual(len(md_defs), len(set(md_defs)), f"{tag}: duplicate metadata IDs!")

                # 7. C1 alias identity check: after send reload in c1StackAlias:, %stk.0 MUST be
                #    checked with `icmp eq i64` against owner %tmp.0 before branching to v1_pc_3_entry!
                fn_c1s = mod.funcs["llvmir_aot_fn_m005_Bench_c1StackAlias"]
                # Find the post-reload check block(s) leading to v1_pc_3_entry (failing to pc_3_entry)
                c1s_alias_checked = False
                for blk in fn_c1s.block_order:
                    insns_b = [ins for _, ins in fn_c1s.blocks[blk]]
                    btxt = "\n".join(insns_b)
                    if "load i64, ptr %stk.0" in btxt and "load i64, ptr %tmp.0" in btxt and "icmp eq i64" in btxt:
                        if "label %v1_pc_3_entry" in btxt and "label %pc_3_entry" in btxt:
                            c1s_alias_checked = True
                            break
                self.assertTrue(
                    c1s_alias_checked,
                    f"{tag}: C1 regression! Missing post-reload `icmp eq i64 %stk.0, %tmp.0` check before v1_pc_3_entry",
                )

                # Also verify C1 temp-alias identity check at BOTH OSR entry (osr_spec_chk_6_1 -> v1_pc_6_entry)
                # AND post-send reload (leading to v1_pc_15_entry) in c1TempAliasLoop:!
                fn_c1t = mod.funcs["llvmir_aot_fn_m006_Bench_c1TempAliasLoop"]
                c1t_osr_checked = False
                c1t_reload_checked = False
                for blk in fn_c1t.block_order:
                    btxt = "\n".join(ins for _, ins in fn_c1t.blocks[blk])
                    if "load i64, ptr %tmp.1" in btxt and "load i64, ptr %tmp.0" in btxt and "icmp eq i64" in btxt:
                        if "label %v1_pc_6_entry" in btxt and "label %pc_6_entry" in btxt:
                            c1t_osr_checked = True
                        if "label %v1_pc_14_entry" in btxt and "label %pc_14_entry" in btxt:
                            c1t_reload_checked = True
                self.assertTrue(
                    c1t_osr_checked,
                    f"{tag}: C1 regression! Missing OSR/back-edge `icmp eq i64 %tmp.1, %tmp.0` check before v1_pc_6_entry",
                )
                self.assertTrue(
                    c1t_reload_checked,
                    f"{tag}: C1 regression! Missing post-send reload `icmp eq i64 %tmp.1, %tmp.0` check before v1_pc_14_entry",
                )

                # 8. Minor #2: on wasm64 even if with_jit=True is passed, NO JIT symbols or JIT offsets!
                if target == "wasm64":
                    self.assertNotIn("@llvmir_aot_exec_e0", ir_text, tag)
                    self.assertNotIn("@llvmir_rt_aot_tierup_jit", ir_text, tag)

                # 9. Run verify_ir.verify_pass3_aot!
                errs, _ = vir.verify_pass3_aot(mod, target, canon_ll)
                self.assertEqual(errs, [], f"{tag}: verify_pass3_aot failed: {errs}")

                # 10. Run real LLVM `opt -passes=verify`!
                ll_path = os.path.join(td, f"{tag}.ll")
                with open(ll_path, "w", encoding="utf-8") as f:
                    f.write(ir_text)
                vres = subprocess.run(
                    [opt_bin, "-passes=verify", "-disable-output", ll_path],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(vres.returncode, 0, f"{tag}: opt -passes=verify failed:\n{vres.stderr}")

    @unittest.skipUnless(bool(CANONICAL_LL) and bool(OPT_BIN), "canonical.ll or opt not built")
    def test_opt_actually_unrolls_hinted_loop(self):
        canon_ll = find_canonical_ll()
        opt_bin = find_opt_bin()
        with tempfile.TemporaryDirectory() as td:
            prof_path = self._build_test_profile(td)
            ir_text = lp3.generate_aot_ir(
                canon_ll,
                prof_path,
                target="x86_64",
                target_os="linux",
                address32=False,
                with_jit=True,
            )
            ll_path = os.path.join(td, "unroll_check.ll")
            with open(ll_path, "w", encoding="utf-8") as f:
                f.write(ir_text)
            res = subprocess.run(
                [
                    opt_bin,
                    "-O3",
                    "-unroll-runtime-multi-exit",
                    "-pass-remarks=loop-unroll",
                    "-disable-output",
                    ll_path,
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            remarks = res.stderr
            # Expect unrolling remark for our hinted loops (factor 4)!
            self.assertRegex(
                remarks,
                r"unrolled loop by a factor of 4",
                f"Expected LLVM opt to report unrolling by factor 4! Remarks were:\n{remarks}",
            )


if __name__ == "__main__":
    unittest.main(verbosity=2)
