#!/usr/bin/env python3
"""Unit, IR golden, verifier, and LLVM opt unroll tests for Milestone M4b:
  <llvmAotType:as:>, <llvmAotUnroll:>, <llvmAotVectorize>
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


class TestM4bLowererValidation(unittest.TestCase):
    def test_existing_core_profile_valid(self):
        prof_path = os.path.join(REPO_ROOT, "src", "llvmir", "profiles", "aot_core_profile.json")
        with open(prof_path, "r", encoding="utf-8") as f:
            prof = json.load(f)
        self.assertGreater(len(prof["methods"]), 100)
        for it in prof["methods"]:
            hd_int = int(it["header_oop"], 16)
            bc = it["bytecodes"]
            self.assertEqual(hd_int & 7, 1, f"{it['name']}: missing Smi tag 1")
            self.assertEqual(hd_int >> 63, 1, f"{it['name']}: missing SistaV1 signFlag=1")
            self.assertEqual(hd_int & 0x80000, 0, f"{it['name']}: unexpected hasPrim!=0")
            self.assertEqual(it["num_args"], (hd_int >> 27) & 0xF, it["name"])
            self.assertEqual(it["num_temps"], (hd_int >> 21) & 0x3F, it["name"])
            self.assertEqual(it["num_literals"], (hd_int >> 3) & 0x7FFF, it["name"])
            self.assertEqual(it["bc_start"], (hd_int & 0x3FFF8) + 16, it["name"])
            self.assertEqual(it["bc_len"], len(bc))
            self.assertLessEqual(len(bc), lp3.AOT_MAX_BC_LEN)
            self.assertEqual(it["fnv1a_64"].lower(), f"0x{lp3.fnv1a_64(hd_int, bc):016x}")
            gen_u, gen_v, specs = lp3.validate_profile_entry_schema(it)
            self.assertIsNone(gen_u)
            self.assertFalse(gen_v)
            self.assertEqual(specs, [])
            insns, by_pc = lp3.decode_method_bytecodes(bc)
            lp3.compute_stack_depths(insns, by_pc, len(bc))
            self.assertNotIn("specializations", it)
            self.assertNotIn("aot_unroll", it)
            self.assertNotIn("aot_vectorize", it)

    def test_valid_specializations_and_loop_hints(self):
        for t in lp3.ALLOWED_AOT_TYPES:
            e = make_entry(
                "MyBench>>#sum:",
                BYTE_SUM_BC,
                1,
                3,
                specializations=[{"types": {"self": t, "0": t}, "unroll": 4, "vectorize": True, "sources": ["p15"]}],
            )
            gen_u, gen_v, specs = lp3.validate_profile_entry_schema(e)
            self.assertIsNone(gen_u)
            self.assertFalse(gen_v)
            self.assertEqual(len(specs), 1)
            self.assertEqual(specs[0]["types"], {"self": t, "0": t})
            self.assertEqual(specs[0]["unroll"], 4)
            self.assertTrue(specs[0]["vectorize"])

        for u in (1, 2, 16, 32):
            e = make_entry("MyBench>>#sum:", BYTE_SUM_BC, 1, 3, aot_unroll=u, aot_vectorize=True, aot_target="native")
            gen_u, gen_v, specs = lp3.validate_profile_entry_schema(e)
            self.assertEqual(gen_u, u)
            self.assertTrue(gen_v)
            self.assertEqual(specs, [])

        e_false = make_entry("MyBench>>#sum:", BYTE_SUM_BC, 1, 3, aot_vectorize=False, aot_target="all")
        gen_u, gen_v, specs = lp3.validate_profile_entry_schema(e_false)
        self.assertIsNone(gen_u)
        self.assertFalse(gen_v)
        self.assertEqual(specs, [])

    def test_cap_at_4_specializations(self):
        specs_in = [{"types": {"0": t}, "sources": [f"s_{t}"]} for t in sorted(lp3.ALLOWED_AOT_TYPES)]
        self.assertEqual(len(specs_in), 8)
        e = make_entry("MyBench>>#sum:", BYTE_SUM_BC, 1, 3, specializations=specs_in)
        _gen_u, _gen_v, specs_out = lp3.validate_profile_entry_schema(e)
        self.assertEqual(len(specs_out), lp3.MAX_AOT_SPECIALIZATIONS)
        self.assertEqual(specs_out, specs_in[:4])

    def test_lowerer_rejects_invalid_schema(self):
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
            # Non-ASCII Unicode digits must be rejected cleanly
            {"specializations": [{"types": {"\u00b2": "SmallInteger"}}]},
            {"specializations": [{"types": {"\u0661": "SmallInteger"}}]},
            # Unroll out of 1..32 or wrong type
            {"aot_unroll": 0},
            {"aot_unroll": -1},
            {"aot_unroll": 33},
            {"aot_unroll": True},
            {"aot_unroll": False},
            {"aot_unroll": "4"},
            {"aot_unroll": None},
            {"specializations": [{"types": {"0": "ByteArray"}, "unroll": 0}]},
            {"specializations": [{"types": {"0": "ByteArray"}, "unroll": 33}]},
            {"specializations": [{"types": {"0": "ByteArray"}, "unroll": True}]},
            # Vectorize wrong type (strict bool only!)
            {"aot_vectorize": 1},
            {"aot_vectorize": "true"},
            {"aot_vectorize": "false"},
            {"aot_vectorize": None},
            {"specializations": [{"types": {"0": "ByteArray"}, "vectorize": 1}]},
            # Unknown key in specialization dict
            {"specializations": [{"types": {"0": "ByteArray"}, "extra_bogus": 1}]},
            # Invalid aot_target / specializations container
            {"aot_target": None},
            {"aot_target": 123},
            {"aot_target": "bogus"},
            {"specializations": None},
            {"specializations": "not-a-list"},
        ]
        for idx, extra in enumerate(bad_cases):
            e = make_entry("MyBench>>#sum:", BYTE_SUM_BC, 1, 3, id=f"m{idx:03d}_bad", **extra)
            with self.assertRaises(ValueError, msg=f"Expected ValueError for {extra}"):
                lp3.validate_profile_entry_schema(e)

        # Required identity/hash fields: id, name, fnv1a_64 (raise ValueError, never KeyError)
        for req_key in ("id", "name", "fnv1a_64"):
            e = make_entry("MyBench>>#sum:", BYTE_SUM_BC, 1, 3, id="m000_req")
            del e[req_key]
            with self.assertRaises(ValueError, msg=f"Expected ValueError when {req_key!r} is missing"):
                lp3.validate_profile_entry_schema(e)
        for bad_id in ("", "bad-id", "has space", "a.b", 123, None):
            e = make_entry("MyBench>>#sum:", BYTE_SUM_BC, 1, 3, id=bad_id)
            with self.assertRaises(ValueError, msg=f"Expected ValueError for invalid id {bad_id!r}"):
                lp3.validate_profile_entry_schema(e)
        for bad_name in ("", "   ", 123, None):
            e = make_entry("MyBench>>#sum:", BYTE_SUM_BC, 1, 3, id="m000_badname")
            e["name"] = bad_name
            with self.assertRaises(ValueError, msg=f"Expected ValueError for invalid name {bad_name!r}"):
                lp3.validate_profile_entry_schema(e)

        # Also verify end-to-end rejection through generate_aot_ir when canonical.ll is available
        if CANONICAL_LL:
            with tempfile.TemporaryDirectory() as td:
                for idx, extra in enumerate(bad_cases[:6]):
                    e = make_entry("MyBench>>#sum:", BYTE_SUM_BC, 1, 3, id=f"m{idx:03d}_bad", **extra)
                    pp = os.path.join(td, f"bad_{idx}.json")
                    with open(pp, "w", encoding="utf-8") as f:
                        json.dump({"format_version": 1, "methods": [e]}, f)
                    with self.assertRaises(ValueError, msg=f"Expected generate_aot_ir ValueError for {extra}"):
                        lp3.generate_aot_ir(
                            CANONICAL_LL, pp, target="x86_64", target_os="linux", address32=False, with_jit=True
                        )
                # Duplicate id must raise ValueError cleanly
                e1 = make_entry("MyBench>>#sum1:", BYTE_SUM_BC, 1, 3, id="m000_dup")
                e2 = make_entry("MyBench>>#sum2:", SMI_SUM_BC, 1, 3, id="m000_dup")
                pp_dup = os.path.join(td, "dup_id.json")
                with open(pp_dup, "w", encoding="utf-8") as f:
                    json.dump({"format_version": 1, "methods": [e1, e2]}, f)
                with self.assertRaises(ValueError, msg="Expected ValueError on duplicate id"):
                    lp3.generate_aot_ir(
                        CANONICAL_LL, pp_dup, target="x86_64", target_os="linux", address32=False, with_jit=True
                    )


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


class TestM6ExtSendWithExtB(unittest.TestCase):
    # Method: ^ self m8: a1 b: a2 c: a3 d: a4 e: a5 f: a6 g: a7 h: a8
    # args: 8 (temps 0..7); pushes self (76) + temps 0..7 (64..71), extB=1 (225, 1), extSend lit=0 nargs_lo=0 (234, 0), returnTop (92)
    EXT_SEND_8_BC = [
        76, 64, 65, 66, 67, 68, 69, 70, 71,
        225, 1, 234, (0 << 3) | 0,
        92,
    ]
    # Method: ^ self m10: a1 ... j: a10  (nargs = 10 = (1 << 3) + 2, litIdx = 1)
    EXT_SEND_10_BC = [
        76, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73,
        225, 1, 234, (1 << 3) | 2,
        92,
    ]
    # Combined extA=1 + extB=1 on op 234: litIdx = 2 + (1 << 5) = 34, nargs = 2 + (1 << 3) = 10
    EXT_SEND_10_EXTA_BC = [
        76, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73,
        224, 1, 225, 1, 234, (2 << 3) | 2,
        92,
    ]

    def test_decode_and_validate_ext_send_ext_b(self):
        # Negative extB (-1 = 255 signed) on op 234 MUST be rejected
        neg_bc = [76, 64, 225, 255, 234, 0, 92]
        insns_neg, by_pc_neg = lp3.decode_method_bytecodes(neg_bc)
        with self.assertRaises(ValueError):
            lp3.compute_stack_depths(insns_neg, by_pc_neg, len(neg_bc))

        # extB = 32 (> 31, would overflow 8-bit nargs field in meta) MUST be rejected
        big_bc = [76, 64, 225, 32, 234, 0, 92]
        insns_big, by_pc_big = lp3.decode_method_bytecodes(big_bc)
        with self.assertRaises(ValueError):
            lp3.compute_stack_depths(insns_big, by_pc_big, len(big_bc))

        # Stack depths match expected: 8-arg -> peak 9, 10-arg -> peak 11
        insns8, by_pc8 = lp3.decode_method_bytecodes(self.EXT_SEND_8_BC)
        depths8, max_d8 = lp3.compute_stack_depths(insns8, by_pc8, len(self.EXT_SEND_8_BC))
        self.assertEqual(depths8[9], 9)
        self.assertEqual(depths8[13], 1)
        self.assertEqual(max_d8, 9)

        insns10, by_pc10 = lp3.decode_method_bytecodes(self.EXT_SEND_10_BC)
        depths10, max_d10 = lp3.compute_stack_depths(insns10, by_pc10, len(self.EXT_SEND_10_BC))
        self.assertEqual(depths10[11], 11)
        self.assertEqual(depths10[15], 1)
        self.assertEqual(max_d10, 11)

        insns10a, by_pc10a = lp3.decode_method_bytecodes(self.EXT_SEND_10_EXTA_BC)
        depths10a, max_d10a = lp3.compute_stack_depths(insns10a, by_pc10a, len(self.EXT_SEND_10_EXTA_BC))
        self.assertEqual(depths10a[11], 11)
        self.assertEqual(depths10a[17], 1)
        self.assertEqual(max_d10a, 11)

    @unittest.skipUnless(bool(CANONICAL_LL) and bool(OPT_BIN), "canonical.ll or opt not built")
    def test_ext_send_ext_b_ir_golden_and_verify(self):
        canon_ll = find_canonical_ll()
        opt_bin = find_opt_bin()
        with tempfile.TemporaryDirectory() as td:
            prof = {
                "format_version": 1,
                "methods": [
                    make_entry("ExtSendBench>>#send8:", self.EXT_SEND_8_BC, 8, 8, num_lits=4, id="m000_ExtSendBench_send8"),
                    make_entry("ExtSendBench>>#send10:", self.EXT_SEND_10_BC, 10, 10, num_lits=4, id="m001_ExtSendBench_send10"),
                    make_entry("ExtSendBench>>#send10ExtA:", self.EXT_SEND_10_EXTA_BC, 10, 10, num_lits=40, id="m002_ExtSendBench_send10ExtA"),
                    make_entry("ExtSendBench>>#smiSum:", SMI_SUM_BC, 1, 3, id="m003_ExtSendBench_smiSum"),
                ],
            }
            prof_path = os.path.join(td, "ext_send_profile.json")
            with open(prof_path, "w", encoding="utf-8") as f:
                json.dump(prof, f)

            for target, target_os, addr32, with_jit in [
                ("x86_64", "linux", False, True),
                ("aarch64", "linux", False, False),
                ("wasm64", "emscripten", True, False),
            ]:
                tag = f"{target}_{'jit' if with_jit else 'nojit'}"
                ir_text = lp3.generate_aot_ir(
                    canon_ll,
                    prof_path,
                    target=target,
                    target_os=target_os,
                    address32=addr32,
                    with_jit=with_jit,
                )
                mod = vir.parse_ir_text(ir_text)

                # Verify meta = zext(%depth) | (8 << 8 = 2048) for 8-arg extSend
                fn8 = mod.funcs["llvmir_aot_fn_m000_ExtSendBench_send8"]
                ir8 = "\n".join(ins for b in fn8.block_order for _, ins in fn8.blocks[b])
                self.assertRegex(ir8, r"or i64 %\S+, 2048\b", f"{tag}: expected meta or 2048 for 8-arg extSend")
                self.assertIn("@llvmir_aot_send_tag(", ir8, tag)

                # Verify meta = zext(%depth) | (10 << 8 = 2560) for 10-arg extSend
                fn10 = mod.funcs["llvmir_aot_fn_m001_ExtSendBench_send10"]
                ir10 = "\n".join(ins for b in fn10.block_order for _, ins in fn10.blocks[b])
                self.assertRegex(ir10, r"or i64 %\S+, 2560\b", f"{tag}: expected meta or 2560 for 10-arg extSend")
                self.assertIn("@llvmir_aot_send_tag(", ir10, tag)

                # Verify combined extA=1 + extB=1: literal offset 16 + 34*8 = 288 and meta or 2560
                fn10a = mod.funcs["llvmir_aot_fn_m002_ExtSendBench_send10ExtA"]
                ir10a = "\n".join(ins for b in fn10a.block_order for _, ins in fn10a.blocks[b])
                self.assertRegex(ir10a, r"or i64 %\S+, 2560\b", f"{tag}: expected meta or 2560 for extA+extB extSend")
                self.assertIn("288", ir10a, f"{tag}: expected literal byte offset 288 (litIdx=34) for extA=1 extSend")

                # Verify with verify_ir --mode pass3-aot
                errs, _ = vir.verify_pass3_aot(mod, target, canon_ll)
                self.assertEqual(errs, [], f"{tag}: verify_pass3_aot failed: {errs}")

                # Verify with LLVM opt -passes=verify
                ll_path = os.path.join(td, f"ext_send_{tag}.ll")
                with open(ll_path, "w", encoding="utf-8") as f:
                    f.write(ir_text)
                vres = subprocess.run(
                    [opt_bin, "-passes=verify", "-disable-output", ll_path],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(vres.returncode, 0, f"{tag}: opt -passes=verify failed:\n{vres.stderr}")

                # M6 hybrid regression: Entry-0 stubs must always pass i64 0 (never %tos)
                if with_jit:
                    e0_fn = mod.funcs["llvmir_aot_e0_m000_ExtSendBench_send8"]
                    e0_ir = "\n".join(ins for b in e0_fn.block_order for _, ins in e0_fn.blocks[b])
                    self.assertIn(
                        "@llvmir_aot_exec_e0(ptr %vm, ptr @llvmir_aot_fn_m000_ExtSendBench_send8, ptr %sp, ptr %fp, i64 0, i64 %method)",
                        e0_ir,
                        tag,
                    )

    @unittest.skipUnless(bool(CANONICAL_LL), "canonical.ll not built")
    def test_hybrid_jit_out_entry_cleared_and_aot_e0_zero_dpc(self):
        """Regression for Hybrid JIT+AOT stale jitOutEntry across AOT bailouts."""
        import lower_pass1 as lp1

        canon_ll = find_canonical_ll()
        p1_ir = lp1.generate_pass1_ir(canon_ll, jit=True, arch="x86_64", target_os="linux", aot=True)
        mod = vir.parse_ir_text(p1_ir)

        # @llvmir_aot_exec_e0(_impl) must clear OFF_JIT_OUTENT on entry before calling %aot_fn
        e0_exec = mod.funcs.get("llvmir_aot_exec_e0_impl") or mod.funcs["llvmir_aot_exec_e0"]
        entry_insns = [ins for _, ins in e0_exec.blocks["entry"]]
        self.assertTrue(
            any("store ptr null, ptr %p_cje" in ins for ins in entry_insns),
            "llvmir_aot_exec_e0 entry must clear st->jitOutEntry",
        )
        # Every Pass 1 thunk consuming OFF_JIT_OUTENT must clear it to null
        for fn_name in (
            "llvmir_jit_thunk_compile",
            "llvmir_jit_thunk_compile_block",
            "llvmir_jit_prim_fallback_slow_dispatch",
            "llvmir_thunk_arith_mixed_s0",
            "llvmir_thunk_call_prim",
        ):
            fn = mod.funcs.get(fn_name + "_impl") or mod.funcs[fn_name]
            all_ins = "\n".join(ins for b in fn.block_order for _, ins in fn.blocks[b])
            self.assertIn("store ptr null, ptr %p_je", all_ins, f"{fn_name} must clear jitOutEntry")
        # x86-64 mode-5 asm wrapper must also clear OFF_JIT_OUTENT
        self.assertIn(f"movq $0, {lp1.OFF_JIT_OUTENT}(%r13)", p1_ir)
        # AArch64 mode-5 asm wrapper must also clear OFF_JIT_OUTENT (and entry clear in _impl)
        p1_arm64 = lp1.generate_pass1_ir(canon_ll, jit=True, arch="aarch64", target_os="linux", aot=True)
        self.assertIn(f"str xzr, [x20, #{lp1.OFF_JIT_OUTENT}]", p1_arm64)
        mod_arm64 = vir.parse_ir_text(p1_arm64)
        e0_arm64 = mod_arm64.funcs.get("llvmir_aot_exec_e0_impl") or mod_arm64.funcs["llvmir_aot_exec_e0"]
        self.assertTrue(
            any("store ptr null, ptr %p_cje" in ins for _, ins in e0_arm64.blocks["entry"]),
            "AArch64 llvmir_aot_exec_e0_impl entry must clear st->jitOutEntry",
        )

    @unittest.skipUnless(bool(CANONICAL_LL) and bool(OPT_BIN), "canonical.ll or opt not built")
    def test_push_new_array_pop_into_array_stack_depth(self):
        """Regression for op 231 (pushNewArrayWith: popIntoArray > 127) merge-block stack depth.

        When n_arr > 127 (e.g. `{ a. b }` -> [64, 65, 231, 130, 92]), the dead n_arr <= 127
        branch skips vm_stack_drop_dyn and reaches the merge block earlier in BFS; the lowered
        IR must store the newly allocated Array into %stk.0 (not %stk.2) so `returnTop` reads
        the Array rather than the stale first element!
        """
        canon_ll = find_canonical_ll()
        opt_bin = find_opt_bin()
        # Method: `pair: a with: b ^ { a. b }` -> pushTemp0, pushTemp1, pushNewArray(pop=1,n=2), returnTop
        pair_bc = [64, 65, 231, 130, 92]
        with tempfile.TemporaryDirectory() as td:
            prof = {
                "format_version": 1,
                "methods": [
                    make_entry("ArrayPairBench>>#pair:with:", pair_bc, 2, 2, num_lits=2, id="m000_ArrayPairBench_pair_with"),
                ],
            }
            prof_path = os.path.join(td, "pair_profile.json")
            with open(prof_path, "w", encoding="utf-8") as f:
                json.dump(prof, f)
            ir_text = lp3.generate_aot_ir(canon_ll, prof_path, target="x86_64", target_os="linux", address32=False, with_jit=True)
            mod = vir.parse_ir_text(ir_text)
            fn = mod.funcs["llvmir_aot_fn_m000_ArrayPairBench_pair_with"]
            ret_insns = "\n".join(ins for _, ins in fn.blocks["pc_4_b_0"])
            self.assertIn("load i64, ptr %stk.0", ret_insns)
            # Find the merge block of pc_2 (op 231) that stores the newly allocated array
            pc2_stores = [
                ins
                for b in fn.block_order
                if b.startswith("pc_2_b_")
                for _, ins in fn.blocks[b]
                if "store i64 %pc_2_" in ins and ", ptr %stk." in ins
            ]
            self.assertTrue(pc2_stores, "Expected store of new array into %stk slot")
            self.assertTrue(
                all(", ptr %stk.0," in s for s in pc2_stores),
                f"Expected op 231 popIntoArray=130 to store into %stk.0, got: {pc2_stores}",
            )
            ll_path = os.path.join(td, "pair.ll")
            with open(ll_path, "w", encoding="utf-8") as f:
                f.write(ir_text)
            vres = subprocess.run([opt_bin, "-passes=verify", "-disable-output", ll_path], capture_output=True, text=True, check=False)
            self.assertEqual(vres.returncode, 0, vres.stderr)


class TestM9bExtAClosureAndAtCacheGuard(unittest.TestCase):
    # pushTemp 0 (64), extA=1 (224, 1) + pushFullClosure lit=258 (249, 2, 1 [nc=1, ignoreContext=0]),
    # send #value (121), returnTop (92)
    EXTA_FULL_CLOSURE_BC = [64, 224, 1, 249, 2, 1, 121, 92]

    def test_pass1_never_enters_bc_push_full_closure_with_extA(self):
        import lower_pass1 as lp1

        # Opcode 224 (extA) MUST stay unmapped in Pass 1 (both native and Wasm share OPCODE_TABLE)
        # so Pass 1 routes 224 -> @llvmir_thunk_generic_s{0,1} -> interpretGeneric.
        self.assertNotIn(224, lp1.OPCODE_TABLE)
        self.assertEqual(lp1.OPCODE_TABLE[249], ("bc_push_full_closure", 0))

        # prepare_interp.py must loop extABytecode (224) back to llvmirGenericExt inside
        # interpretGeneric so 224 + 249 always execute together before returning to Pass 1.
        with open(os.path.join(TOOLS_DIR, "prepare_interp.py"), "r", encoding="utf-8") as f:
            prep_src = f.read()
        self.assertIn('("extABytecode", "case 225:")', prep_src)
        self.assertIn("goto llvmirGenericExt;", prep_src)

    @unittest.skipUnless(bool(CANONICAL_LL) and bool(OPT_BIN), "canonical.ll or opt not built")
    def test_aot_extA_push_full_closure_over_256_lits_and_bailout(self):
        canon_ll = find_canonical_ll()
        opt_bin = find_opt_bin()
        insns, by_pc = lp3.decode_method_bytecodes(self.EXTA_FULL_CLOSURE_BC)
        self.assertEqual([ins.pc for ins in insns], [0, 1, 6, 7])
        ins_cl = by_pc[1]
        self.assertEqual(ins_cl.op, 249)
        self.assertTrue(ins_cl.has_ext_a)
        self.assertEqual(ins_cl.ext_a, 1)
        self.assertEqual(ins_cl.blen, 5)
        self.assertEqual(ins_cl.next_pc, 6)
        depths, max_d = lp3.compute_stack_depths(insns, by_pc, len(self.EXTA_FULL_CLOSURE_BC))
        self.assertEqual(depths[1], 1)
        self.assertEqual(depths[6], 1)
        self.assertEqual(max_d, 1)

        with tempfile.TemporaryDirectory() as td:
            entry = make_entry(
                "ExtAClosureBench>>#makeAndRun:",
                self.EXTA_FULL_CLOSURE_BC,
                1,
                1,
                num_lits=265,
                id="m000_ExtAClosureBench_makeAndRun",
            )
            bc_start = entry["bc_start"]
            prof_path = os.path.join(td, "exta_closure_profile.json")
            with open(prof_path, "w", encoding="utf-8") as f:
                json.dump(
                    {
                        "format_version": 1,
                        "methods": [
                            entry,
                            make_entry("ExtAClosureBench>>#smiSum:", SMI_SUM_BC, 1, 3, id="m001_ExtAClosureBench_smiSum"),
                        ],
                    },
                    f,
                )

            for target, target_os, addr32, with_jit in [
                ("x86_64", "linux", False, True),
                ("aarch64", "linux", False, False),
                ("wasm64", "emscripten", True, False),
            ]:
                tag = f"{target}_{'jit' if with_jit else 'nojit'}"
                ir_text = lp3.generate_aot_ir(
                    canon_ll,
                    prof_path,
                    target=target,
                    target_os=target_os,
                    address32=addr32,
                    with_jit=with_jit,
                )
                mod = vir.parse_ir_text(ir_text)
                fn = mod.funcs["llvmir_aot_fn_m000_ExtAClosureBench_makeAndRun"]

                # Literal index must be (ext_a << 8) | litLo = (1 << 8) | 2 = 258
                pc1_ir = "\n".join(
                    ins for b in fn.block_order if b.startswith("pc_1_") for _, ins in fn.blocks[b]
                )
                self.assertIn("add i32 258, 0", pc1_ir, f"{tag}: expected extended literal index 258")
                self.assertIn("br label %pc_6_entry", pc1_ir, f"{tag}: expected dispatch to pc_6_entry")

                # Both bailouts (unmarried frame marriage & generic/Eden full) must resume at cur_pc=1 (the 224 prefix!)
                # so Pass 1 executes 224+249 together in interpretGeneric.
                expected_ip_off = bc_start + 1
                self.assertRegex(
                    pc1_ir,
                    rf"getelementptr i8, ptr %\S+, i64 {expected_ip_off}\s+call void @llvmir_aot_bail_generic\(",
                    f"{tag}: expected @llvmir_aot_bail_generic to pass IP offset bc_start+1={expected_ip_off} (224 prefix)",
                )
                self.assertRegex(
                    pc1_ir,
                    rf"getelementptr i8, ptr %\S+, i64 {expected_ip_off}\s+call void @llvmir_aot_bail_marry_cl\(",
                    f"{tag}: expected @llvmir_aot_bail_marry_cl to pass IP offset bc_start+1={expected_ip_off} (224 prefix)",
                )

                errs, _ = vir.verify_pass3_aot(mod, target, canon_ll)
                self.assertEqual(errs, [], f"{tag}: verify_pass3_aot failed: {errs}")

                ll_path = os.path.join(td, f"exta_cl_{tag}.ll")
                with open(ll_path, "w", encoding="utf-8") as f:
                    f.write(ir_text)
                vres = subprocess.run(
                    [opt_bin, "-passes=verify", "-disable-output", ll_path],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(vres.returncode, 0, f"{tag}: opt -passes=verify failed:\n{vres.stderr}")

    def test_runtime_bridge_at_cache_guards_lookup_class_tag(self):
        rb_path = os.path.join(REPO_ROOT, "src", "llvmir", "src", "runtime_bridge.inc")
        with open(rb_path, "r", encoding="utf-8") as f:
            rb = f.read()
        self.assertRegex(
            rb,
            r"llvmir_aot_populate_at_cache\(Oop rcvr,\s*Oop sel,\s*sqIntptr_t pf,\s*uint32_t lookup_class_tag\)",
        )
        self.assertIn("ci != lookup_class_tag", rb)
        self.assertIn("uint32_t class_before = (uint32_t)arg_mc_entry[MethodCacheClass];", rb)
        self.assertIn("llvmir_aot_populate_at_cache(rcvr_before, sel_before, pf, class_before);", rb)
        self.assertIn(
            "llvmir_aot_populate_at_cache(rcvr_before, arg_selector, (sqIntptr_t)primitiveFunctionPointer, arg_class_tag);",
            rb,
        )


if __name__ == "__main__":
    unittest.main(verbosity=2)
