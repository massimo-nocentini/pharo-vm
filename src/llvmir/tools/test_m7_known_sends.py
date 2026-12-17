#!/usr/bin/env python3
"""Unit, schema, golden IR, verifier, opt -O2, and P2 pinning tests for Milestone M7:
  Layer A Hot Primitives + Layer B Known-Send Templates + P2 Cost-Aware Hybrid AOT Pinning
"""
import contextlib
import io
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


def find_canonical_ll():
    if "LLVMIR_CANONICAL_LL" in os.environ:
        env_p = os.environ["LLVMIR_CANONICAL_LL"]
        if not env_p:
            return None
        if not os.path.isfile(env_p):
            raise RuntimeError(f"LLVMIR_CANONICAL_LL is set but does not exist: {env_p}")
        return env_p
    candidates = [
        os.path.join(REPO_ROOT, "build", "stack-llvm-jit-aot", "llvmir", "canonical.ll"),
        os.path.join(REPO_ROOT, "build", "stack-llvm-aot", "llvmir", "canonical.ll"),
        os.path.join(REPO_ROOT, "build-llvmir-hybrid", "llvmir", "canonical.ll"),
        os.path.join(REPO_ROOT, "build-wasm", "cmake", "llvmir", "canonical.ll"),
    ]
    for p in candidates:
        if os.path.isfile(p):
            return p
    return None


def find_opt_bin():
    env_p = os.environ.get("LLVMIR_OPT", "")
    if env_p:
        if not (os.path.isfile(env_p) and os.access(env_p, os.X_OK)):
            raise RuntimeError(f"LLVMIR_OPT is set but is not an executable file: {env_p}")
        return env_p
    for cand in (
        os.path.expanduser("~/.local/opt/llvm/bin/opt"),
        "/usr/local/opt/llvm/bin/opt",
        shutil.which("opt"),
        shutil.which("opt-19"),
        shutil.which("opt-18"),
        shutil.which("opt-17"),
    ):
        if cand and os.path.isfile(cand):
            return cand
    return None


CANONICAL_LL = find_canonical_ll()
OPT_BIN = find_opt_bin()
M6_PROFILE = os.path.join(REPO_ROOT, "src", "llvmir", "profiles", "aot_batteries_m6.json")
CORE_PROFILE = os.path.join(REPO_ROOT, "src", "llvmir", "profiles", "aot_core_profile.json")
RUNTIME_BRIDGE = os.path.join(REPO_ROOT, "src", "llvmir", "src", "runtime_bridge.inc")


def make_header_oop(num_args: int, num_temps: int, num_lits: int = 12) -> str:
    hd = (1 << 63) | ((num_args & 0xF) << 27) | ((num_temps & 0x3F) << 21) | ((num_lits & 0x7FFF) << 3) | 1
    return f"0x{hd:016x}"


def make_entry(
    name: str,
    bc: list,
    num_args: int,
    num_temps: int,
    num_lits: int = 12,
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


# Synthetic SistaV1 bytecodes covering ALL 11 Layer B templates:
# 1) P1 byteAt: (lit 0, 1 arg) + byteAt:put: (lit 1, 2 args) in a loop
#    args: src(0), dst(1), n(2); temps: 0..3 (i=3)
#    i := 1. [i <= n] whileTrue: [dst byteAt: i put: (src byteAt: i). i := i + 1]. ^ dst
P1_BYTE_LOOP_BC = [
    81, 211,                    # 0..1: i := 1
    67, 66, 100,                # 2..4: i <= n
    239, 13,                    # 5..6: jumpFalse -> 20
    65, 67, 64, 67, 144, 161, 216,  # 7..13: dst byteAt: i put: (src byteAt: i); pop
    67, 81, 96, 211,            # 14..17: i := i + 1
    225, 255, 237, 236,         # 18..21: jump -20 -> 2 (wait: next=22, 22-20=2!)
    65, 92,                     # 22..23: ^ dst
]
# Fix jumpFalse offset: at pc 5, blen=2, next_pc=7; target=22 => off=15!
P1_BYTE_LOOP_BC[6] = 15

# 2) P1 basicAt: (lit 0, 1 arg) + basicAt:put: (lit 1, 2 args) (including extSend op 234!)
#    args: src(0), dst(1), idx(2); temps: 0..2
#    ^ dst basicAt: idx put: (src basicAt: idx)
P1_BASIC_AT_BC = [
    65, 66, 64, 66,
    234, (0 << 3) | 1,          # extSend lit 0, nargs 1 (basicAt:)
    234, (1 << 3) | 2,          # extSend lit 1, nargs 2 (basicAt:put:)
    92,                         # returnTop
]

# 3) P3 bitXor: (lit 0), min: (lit 1), max: (lit 2), between:and: (lit 3, fused with jumpFalse + unfused!)
#    args: a(0), b(1), c(2); temps: 0..2
#    ((a bitXor: b) min: c) max: a -> t; (a between: b and: c) ifTrue: [^ b between: a and: c]. ^ c
P3_INT_OPS_BC = [
    64, 65, 144,                # 0..2: a bitXor: b (lit 0)
    66, 145,                    # 3..4: ... min: c (lit 1)
    64, 146,                    # 5..6: ... max: a (lit 2)
    216,                        # 7: pop
    64, 65, 66, 163,            # 8..11: a between: b and: c (lit 3)
    196,                        # 12: jumpFalseShort +5 -> 18 (fused!)
    65, 64, 66, 163,            # 13..16: b between: a and: c (unfused!)
    92,                         # 17: returnTop
    66, 92,                     # 18..19: ^ c
]

# 4) P3 asFloat (lit 0), squared (lit 1), sqrt (lit 2), min: (lit 3), max: (lit 4)
#    args: n(0), f(1); temps: 0..1
#    ^ ((n asFloat squared sqrt) min: (f squared)) max: f
P3_FLOAT_OPS_BC = [
    64, 128,                    # n asFloat (lit 0)
    129,                        # ... squared (lit 1)
    130,                        # ... sqrt (lit 2)
    65, 129,                    # f squared (lit 1)
    147,                        # ... min: ... (lit 3)
    65, 148,                    # ... max: f (lit 4)
    92,                         # returnTop
]


class TestM7SchemaAndEnumParity(unittest.TestCase):
    def test_c_enum_parity_with_python_known_send_kinds(self):
        """Parse LLVMIR_KSEL_* enum directly from runtime_bridge.inc and assert exact 1:1 parity."""
        with open(RUNTIME_BRIDGE, "r", encoding="utf-8") as f:
            c_src = f.read()
        enum_m = re.search(r"enum\s*\{([^}]*LLVMIR_KSEL_COUNT[^}]*)\};", c_src, re.S)
        self.assertIsNotNone(enum_m, "Could not find LLVMIR_KSEL_* enum in runtime_bridge.inc")
        body = enum_m.group(1)
        c_entries = re.findall(
            r"(LLVMIR_KSEL_[A-Z0-9_]+)\s*=\s*(\d+)U\s*,?\s*(?:/\*\s*\"([^\"]+)\"\s*\*/)?",
            body,
        )
        c_count = None
        c_by_sel = {}
        for cname, val_s, sel in c_entries:
            val = int(val_s)
            if cname == "LLVMIR_KSEL_COUNT":
                c_count = val
            else:
                self.assertTrue(sel, f"Missing selector comment for {cname} in runtime_bridge.inc")
                c_by_sel[sel] = val
        self.assertEqual(c_count, len(lp3.KNOWN_SEND_KINDS))
        self.assertEqual(len(c_by_sel), len(lp3.KNOWN_SEND_KINDS))
        for sel, (kind_id, nargs) in lp3.KNOWN_SEND_KINDS.items():
            self.assertIn(sel, c_by_sel, f"Selector {sel!r} missing in runtime_bridge.inc enum")
            self.assertEqual(c_by_sel[sel], kind_id, f"Enum ID mismatch for {sel!r}")
            self.assertEqual(sel.count(":"), nargs, f"Arity mismatch for {sel!r}")

    def test_known_send_literals_parsing_unconditional(self):
        """Unconditional (no canonical.ll required) unit tests for known_send_literals validation/parsing."""
        # Absent -> empty map, no warning
        e_absent = make_entry("M7Uncond>>#absent:", P3_INT_OPS_BC, 3, 3, num_lits=6, id="m000_absent")
        lp3.validate_profile_entry_schema(e_absent)
        buf = io.StringIO()
        with contextlib.redirect_stderr(buf):
            parsed = lp3.parse_known_send_literals(e_absent, 6)
        self.assertEqual(parsed, {})
        self.assertNotIn("WARNING:", buf.getvalue())

        # Valid unsorted with duplicates -> normalized map, no warning
        e_valid = make_entry(
            "M7Uncond>>#valid:",
            P3_INT_OPS_BC,
            3,
            3,
            num_lits=6,
            id="m001_valid",
            known_send_literals=[[3, "between:and:"], [0, "bitXor:"], [0, "bitXor:"], [1, "min:"]],
        )
        lp3.validate_profile_entry_schema(e_valid)
        buf = io.StringIO()
        with contextlib.redirect_stderr(buf):
            parsed = lp3.parse_known_send_literals(e_valid, 6)
        self.assertEqual(
            parsed,
            {
                0: ("bitXor:", 4, 1),
                1: ("min:", 5, 1),
                3: ("between:and:", 7, 2),
            },
        )
        self.assertNotIn("WARNING:", buf.getvalue())

        # Empty list -> empty map, no warning
        e_empty = make_entry(
            "M7Uncond>>#empty:", P3_INT_OPS_BC, 3, 3, num_lits=6, id="m002_empty", known_send_literals=[]
        )
        lp3.validate_profile_entry_schema(e_empty)
        buf = io.StringIO()
        with contextlib.redirect_stderr(buf):
            parsed = lp3.parse_known_send_literals(e_empty, 6)
        self.assertEqual(parsed, {})
        self.assertNotIn("WARNING:", buf.getvalue())

        # Malformed shapes -> warn to stderr and return empty map
        bad_cases = [
            "not-a-list",
            [[0]],
            [[True, "bitXor:"]],
            [[-1, "bitXor:"]],
            [[6, "bitXor:"]],
            [[0, "notWhitelisted:"]],
            [[0, "bitXor:"], [0, "min:"]],
        ]
        for idx, bad in enumerate(bad_cases):
            eb = make_entry(
                "M7Uncond>>#bad:", P3_INT_OPS_BC, 3, 3, num_lits=6, id=f"m01{idx}_bad", known_send_literals=bad
            )
            buf = io.StringIO()
            with contextlib.redirect_stderr(buf):
                parsed = lp3.parse_known_send_literals(eb, 6)
            self.assertEqual(parsed, {}, f"Expected empty map for malformed {bad!r}")
            self.assertIn("WARNING: dropping malformed known_send_literals", buf.getvalue())

    @unittest.skipUnless(bool(CANONICAL_LL), "canonical.ll not built")
    def test_known_send_literals_malformed_drop_in_lowerer(self):
        # Valid unsorted with duplicate -> lowers with Layer B templates and no warning
        with tempfile.TemporaryDirectory(prefix="m7_ksel_") as td:
            e = make_entry(
                "M7Norm>>#a:b:c:",
                P3_INT_OPS_BC,
                3,
                3,
                num_lits=6,
                id="m000_M7Norm_abc",
                known_send_literals=[[3, "between:and:"], [0, "bitXor:"], [0, "bitXor:"], [1, "min:"]],
            )
            pp = os.path.join(td, "valid.json")
            with open(pp, "w", encoding="utf-8") as f:
                json.dump({"format_version": 1, "methods": [e]}, f)
            buf = io.StringIO()
            with contextlib.redirect_stderr(buf):
                ir_text = lp3.generate_aot_ir(
                    CANONICAL_LL, pp, target="x86_64", target_os="linux", address32=False, with_jit=True
                )
            self.assertNotIn("WARNING:", buf.getvalue())
            self.assertIn("call i32 @llvmir_aot_verify_ksel(", ir_text)

            # Empty list -> lowers cleanly with no warning and no @llvmir_aot_verify_ksel call
            e_empty = make_entry(
                "M7Norm>>#empty:", P3_INT_OPS_BC, 3, 3, num_lits=6, id="m000_M7Norm_empty", known_send_literals=[]
            )
            pp_e = os.path.join(td, "empty.json")
            with open(pp_e, "w", encoding="utf-8") as f:
                json.dump({"format_version": 1, "methods": [e_empty]}, f)
            buf = io.StringIO()
            with contextlib.redirect_stderr(buf):
                ir_e = lp3.generate_aot_ir(
                    CANONICAL_LL, pp_e, target="x86_64", target_os="linux", address32=False, with_jit=True
                )
            self.assertNotIn("WARNING:", buf.getvalue())
            self.assertNotIn("call i32 @llvmir_aot_verify_ksel(", ir_e)

            # Malformed shapes -> warn to stderr, drop field cleanly (lowering still succeeds),
            # and MUST NOT emit any call to @llvmir_aot_verify_ksel in generated IR!
            bad_cases = [
                "not-a-list",
                [[0]],
                [[True, "bitXor:"]],
                [[-1, "bitXor:"]],
                [[6, "bitXor:"]],  # out of range for num_lits=6
                [[0, "notWhitelisted:"]],
                [[0, "bitXor:"], [0, "min:"]],  # conflicting selector at same index
            ]
            for idx, bad in enumerate(bad_cases):
                eb = make_entry(
                    "M7Bad>>#x:y:z:", P3_INT_OPS_BC, 3, 3, num_lits=6, id=f"m{idx:03d}_M7Bad", known_send_literals=bad
                )
                pp_b = os.path.join(td, f"bad_{idx}.json")
                with open(pp_b, "w", encoding="utf-8") as f:
                    json.dump({"format_version": 1, "methods": [eb]}, f)
                buf = io.StringIO()
                with contextlib.redirect_stderr(buf):
                    ir_b = lp3.generate_aot_ir(
                        CANONICAL_LL, pp_b, target="x86_64", target_os="linux", address32=False, with_jit=True
                    )
                self.assertIn("WARNING: dropping malformed known_send_literals", buf.getvalue(), f"Expected warning for {bad!r}")
                self.assertIn(f"@llvmir_aot_fn_m{idx:03d}_M7Bad", ir_b)
                self.assertNotIn("call i32 @llvmir_aot_verify_ksel(", ir_b, f"Malformed {bad!r} must NOT emit @llvmir_aot_verify_ksel call")

    def test_backward_compat_existing_profiles(self):
        """Existing profiles without known_send_literals remain 100% valid."""
        for ppath in (CORE_PROFILE, M6_PROFILE):
            if not os.path.isfile(ppath):
                continue
            with open(ppath, "r", encoding="utf-8") as f:
                prof = json.load(f)
            self.assertGreater(len(prof["methods"]), 0)
            for m in prof["methods"]:
                hd_int = int(m["header_oop"], 16)
                bc = m["bytecodes"]
                self.assertEqual(hd_int & 7, 1, f"{m['name']}: missing Smi tag 1")
                self.assertEqual(hd_int >> 63, 1, f"{m['name']}: missing SistaV1 signFlag=1")
                self.assertEqual(hd_int & 0x80000, 0, f"{m['name']}: unexpected hasPrim!=0")
                self.assertEqual(m["num_args"], (hd_int >> 27) & 0xF, m["name"])
                self.assertEqual(m["num_temps"], (hd_int >> 21) & 0x3F, m["name"])
                self.assertEqual(m["num_literals"], (hd_int >> 3) & 0x7FFF, m["name"])
                self.assertEqual(m["bc_start"], (hd_int & 0x3FFF8) + 16, m["name"])
                self.assertEqual(m["bc_len"], len(bc))
                self.assertLessEqual(len(bc), lp3.AOT_MAX_BC_LEN)
                self.assertEqual(m["fnv1a_64"].lower(), f"0x{lp3.fnv1a_64(hd_int, bc):016x}")
                lp3.validate_profile_entry_schema(m)
                insns, by_pc = lp3.decode_method_bytecodes(bc)
                lp3.compute_stack_depths(insns, by_pc, len(bc))


class TestM7GoldenIRAndOpt(unittest.TestCase):
    @unittest.skipUnless(bool(CANONICAL_LL) and bool(OPT_BIN), "canonical.ll or opt not built")
    def test_all_11_layer_b_and_layer_a_cross_target_verify(self):
        """Verify golden IR, verify_ir --mode pass3-aot, and opt -passes=verify across x86_64, aarch64, wasm64."""
        methods = [
            make_entry(
                "M7All>>#byteCopy:into:n:",
                P1_BYTE_LOOP_BC,
                3,
                4,
                num_lits=4,
                id="m000_M7All_byteCopy",
                known_send_literals=[[0, "byteAt:"], [1, "byteAt:put:"]],
                specializations=[{"types": {"0": "ByteString", "1": "ByteArray", "2": "SmallInteger"}}],
            ),
            make_entry(
                "M7All>>#basicCopy:into:at:",
                P1_BASIC_AT_BC,
                3,
                3,
                num_lits=4,
                id="m001_M7All_basicCopy",
                known_send_literals=[[0, "basicAt:"], [1, "basicAt:put:"]],
                specializations=[
                    {"types": {"0": "Array", "1": "Array", "2": "SmallInteger"}},
                    {"types": {"0": "WordArray", "1": "WordArray", "2": "SmallInteger"}},
                ],
            ),
            make_entry(
                "M7All>>#intOps:b:c:",
                P3_INT_OPS_BC,
                3,
                3,
                num_lits=6,
                id="m002_M7All_intOps",
                known_send_literals=[[0, "bitXor:"], [1, "min:"], [2, "max:"], [3, "between:and:"]],
                specializations=[{"types": {"0": "SmallInteger", "1": "SmallInteger", "2": "SmallInteger"}}],
            ),
            make_entry(
                "M7All>>#floatOps:f:",
                P3_FLOAT_OPS_BC,
                2,
                2,
                num_lits=6,
                id="m003_M7All_floatOps",
                known_send_literals=[[0, "asFloat"], [1, "squared"], [2, "sqrt"], [3, "min:"], [4, "max:"]],
                specializations=[{"types": {"0": "SmallInteger", "1": "SmallFloat64"}}],
            ),
        ]
        with tempfile.TemporaryDirectory(prefix="m7_ir_") as td:
            prof_path = os.path.join(td, "m7_all.json")
            with open(prof_path, "w", encoding="utf-8") as f:
                json.dump({"format_version": 1, "methods": methods}, f)

            configs = [
                ("x86_64", "linux", False, True, 468, 472, 480, 488, 496, 504),
                ("x86_64", "linux", False, False, 348, 352, 360, 368, 376, 384),
                ("aarch64", "linux", False, True, 468, 472, 480, 488, 496, 504),
                ("wasm64", "emscripten", True, False, 348, 352, 360, 368, 376, 384),
            ]
            for target, os_name, addr32, with_jit, off_sf, off_bx, off_af, off_sq, off_ia, off_iap in configs:
                ir_text = lp3.generate_aot_ir(
                    CANONICAL_LL, prof_path, target=target, target_os=os_name, address32=addr32, with_jit=with_jit
                )
                # Layer A anchors in @llvmir_aot_send_tag and @llvmir_aot_send_0
                for lbl in (
                    "chk_pat:",
                    "chk_patput:",
                    "chk_pintat:",
                    "chk_pintatput:",
                    "chk_pbitxor:",
                    "chk_pasfloat:",
                    "chk_psfsqrt:",
                    "chk_hp0:",
                    "chk_hp0_sq:",
                ):
                    self.assertIn(lbl, ir_text, f"Missing Layer A block {lbl} on {target}/jit={with_jit}")
                for off in (160, 176, off_bx, off_af, off_sq, off_ia, off_iap):
                    self.assertIn(f"getelementptr inbounds i8, ptr %vm, i64 {off}", ir_text)
                # Layer A IntegerArray signed 32-bit sign-extension & range-check anchors
                self.assertIn("%pia_s64 = sext i32 ", ir_text)
                self.assertIn("%piap_v32 = trunc i64 %piap_vn to i32", ir_text)
                self.assertIn("%piap_v64 = sext i32 %piap_v32 to i64", ir_text)
                self.assertIn("%piap_vok = icmp eq i64 %piap_v64, %piap_vn", ir_text)
                # Layer B anchors
                self.assertIn("@llvmir_aot_ksel = external global [16 x i64], align 8", ir_text)
                self.assertIn("@llvmir_aot_verify_ksel(", ir_text)
                self.assertIn("@llvm.sqrt.f64(", ir_text)
                self.assertIn(f"getelementptr inbounds i8, ptr %vm, i64 {off_sf}", ir_text)
                # Ensure all 11 kind IDs (0..10) appear in verify_ksel calls
                for k in range(11):
                    self.assertIn(f", i32 {k})", ir_text, f"Missing Layer B kind {k} on {target}")
                # Check verify_ir --mode pass3-aot
                mod = vir.parse_ir_text(ir_text)
                errs, _stats = vir.verify_pass3_aot(mod, target=target, canonical_path=None)
                self.assertEqual(errs, [], f"verify_ir failed on {target}/jit={with_jit}: {errs}")
                # Check LLVM opt -passes=verify
                ll_path = os.path.join(td, f"m7_{target}_{int(with_jit)}.ll")
                with open(ll_path, "w", encoding="utf-8") as f:
                    f.write(ir_text)
                vres = subprocess.run(
                    [OPT_BIN, "-passes=verify", "-disable-output", ll_path],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(vres.returncode, 0, f"opt -passes=verify failed on {target}: {vres.stderr}")

    @unittest.skipUnless(bool(CANONICAL_LL) and bool(OPT_BIN) and os.path.isfile(M6_PROFILE), "deps missing")
    def test_opt_o2_hilbert_zero_sends_in_hot_loop(self):
        """After opt -O2, RTPackedTreeCollection>>#hilbertX:y: v1 hot loop has ZERO @llvmir_aot_send* calls."""
        with open(M6_PROFILE, "r", encoding="utf-8") as f:
            prof = json.load(f)
        hilbert = next(dict(m) for m in prof["methods"] if m["name"] == "RTPackedTreeCollection>>#hilbertX:y:")
        hilbert["known_send_literals"] = [[2, "bitXor:"]]
        with tempfile.TemporaryDirectory(prefix="m7_hilbert_") as td:
            prof_path = os.path.join(td, "hilbert.json")
            with open(prof_path, "w", encoding="utf-8") as f:
                json.dump({"format_version": 1, "methods": [hilbert]}, f)
            ir_text = lp3.generate_aot_ir(
                CANONICAL_LL, prof_path, target="x86_64", target_os="linux", address32=False, with_jit=True
            )
            ll_in = os.path.join(td, "hilbert_in.ll")
            ll_opt = os.path.join(td, "hilbert_opt.ll")
            with open(ll_in, "w", encoding="utf-8") as f:
                f.write(ir_text)
            ores = subprocess.run([OPT_BIN, "-O2", "-S", ll_in, "-o", ll_opt], capture_output=True, text=True, check=False)
            self.assertEqual(ores.returncode, 0, ores.stderr)
            with open(ll_opt, "r", encoding="utf-8") as f:
                opt_text = f.read()
            mod = vir.parse_ir_text(opt_text)
            fn_name = f"llvmir_aot_fn_{hilbert['id']}"
            self.assertIn(fn_name, mod.funcs)
            fn = mod.funcs[fn_name]
            succs = vir._build_cfg(fn)
            cycles = vir._find_cycles_tarjan(set(fn.block_order), succs)
            v1_cycles = [c for c in cycles if any("v1_" in b for b in c)]
            self.assertTrue(v1_cycles, f"Expected a v1 loop cycle in optimized {fn_name}; cycles={cycles}")
            for scc in v1_cycles:
                for blk in scc:
                    for _ln, ins in fn.blocks[blk]:
                        self.assertNotIn(
                            "@llvmir_aot_send_",
                            ins,
                            f"Unexpected @llvmir_aot_send* call inside optimized v1 Hilbert loop block {blk}: {ins}",
                        )


class TestM7P2CostAwarePinning(unittest.TestCase):
    @staticmethod
    def _parse_table_flags(ir_text: str):
        """Return list of (mid, flags, pin_comment) from @llvmir_aot_table."""
        m_tbl = re.search(
            r"@llvmir_aot_table\s*=\s*dso_local\s+constant\s*\[\d+\s*x\s*%struct\.LLVMIRAotEntry\]\s*\[(.*?)\],\s*align\s*8",
            ir_text,
            re.S,
        )
        assert m_tbl is not None, "Missing @llvmir_aot_table"
        entries = []
        for ln in m_tbl.group(1).splitlines():
            ln = ln.strip()
            if not ln:
                continue
            em = re.search(
                r"i32\s+\d+,\s*i32\s+(\d+),\s*ptr\s+@llvmir_aot_bc_([A-Za-z0-9_]+),.*?;\s*pin=([01])",
                ln,
            )
            assert em is not None, f"Unrecognized table entry line: {ln}"
            entries.append((em.group(2), int(em.group(1)), int(em.group(3))))
        return entries

    @unittest.skipUnless(bool(CANONICAL_LL) and os.path.isfile(M6_PROFILE), "deps missing")
    def test_wasm_and_native_nojit_flags_identical_to_m6(self):
        """Wasm and native-without-JIT @llvmir_aot_table flags must match M6 bits 0..2 verbatim (bit 8 == 0)."""
        with open(M6_PROFILE, "r", encoding="utf-8") as f:
            prof = json.load(f)
        methods = prof["methods"]
        self.assertEqual(len(methods), 180)

        # Compute expected M6 bits 0..2 directly from profile + bytecode properties
        ir_wasm = lp3.generate_aot_ir(
            CANONICAL_LL, M6_PROFILE, target="wasm64", target_os="emscripten", address32=True, with_jit=False
        )
        ir_nojit = lp3.generate_aot_ir(
            CANONICAL_LL, M6_PROFILE, target="x86_64", target_os="linux", address32=False, with_jit=False
        )
        ir_jit_m6 = lp3.generate_aot_ir(
            CANONICAL_LL, M6_PROFILE, target="x86_64", target_os="linux", address32=False, with_jit=True, pin_policy="m6"
        )
        ir_jit_none = lp3.generate_aot_ir(
            CANONICAL_LL, M6_PROFILE, target="x86_64", target_os="linux", address32=False, with_jit=True, pin_policy="none"
        )

        wasm_tbl = self._parse_table_flags(ir_wasm)
        nojit_tbl = self._parse_table_flags(ir_nojit)
        m6_tbl = self._parse_table_flags(ir_jit_m6)
        none_tbl = self._parse_table_flags(ir_jit_none)

        self.assertEqual(len(wasm_tbl), 180)
        self.assertEqual(len(nojit_tbl), 180)
        for (mid_w, fl_w, pin_w), (mid_n, fl_n, pin_n), (mid_m6, fl_m6, pin_m6), (mid_no, fl_no, pin_no) in zip(
            wasm_tbl, nojit_tbl, m6_tbl, none_tbl
        ):
            self.assertEqual(mid_w, mid_n)
            self.assertEqual(mid_w, mid_m6)
            self.assertEqual(mid_w, mid_no)
            # Wasm & native-without-JIT: identical to M6 (no bit 8!)
            self.assertEqual(fl_w, fl_n)
            self.assertEqual(fl_w & 8, 0)
            self.assertEqual(pin_w, 0)
            self.assertEqual(pin_n, 0)
            # Bits 0..2 unchanged across ALL modes
            self.assertEqual(fl_m6 & 7, fl_n)
            self.assertEqual(fl_no & 7, fl_n)
            # pin_policy=m6 sets bit 8 iff bit 2 is set
            self.assertEqual(bool(fl_m6 & 8), bool(fl_m6 & 2))
            self.assertEqual(pin_m6, 1 if (fl_m6 & 2) else 0)
            # pin_policy=none never sets bit 8
            self.assertEqual(fl_no & 8, 0)
            self.assertEqual(pin_no, 0)

    @unittest.skipUnless(bool(CANONICAL_LL) and os.path.isfile(M6_PROFILE), "deps missing")
    def test_auto_pin_policy_hilbert_and_fast_loops_vs_leaf_and_send_heavy(self):
        """Under --with-jit --pin-policy auto, bit 8 is set for zero-send loops, FP leaves & fast-loops, NOT int leaves/send-heavy."""
        with open(M6_PROFILE, "r", encoding="utf-8") as f:
            prof = json.load(f)
        methods = prof["methods"]
        id_to_name = {m["id"]: m["name"] for m in methods}

        ir_auto = lp3.generate_aot_ir(
            CANONICAL_LL, M6_PROFILE, target="x86_64", target_os="linux", address32=False, with_jit=True, pin_policy="auto"
        )
        tbl = self._parse_table_flags(ir_auto)
        by_name = {id_to_name[mid]: (fl, pin) for mid, fl, pin in tbl}

        # MUST be pinned (bit 8 == 8, pin == 1): zero whole-method un-inlined sends + loops
        # within AOT_PIN_MAX_BC_LEN (256 B), fast-loops, specialized zero-send FP leaf, or
        # reachable zero-send outermost loop w/ <=1 unary guard send
        expected_pinned = {
            "RTPackedTreeCollection>>#hilbertX:y:",
            "RTreeCollection>>#hilbertX:y:order:",
            "SimdCSVSmalltalk>>#integer",
            "Collection>>#inject:into:",
            "Dictionary>>#associationsDo:",
            "Dictionary>>#keysAndValuesDo:",
            "ModernCairoStamps class>>#segmentDistanceX:y:x1:y1:x2:y2:",
            "FzfNormalizer class>>#isPureAscii:",
        }
        actual_pinned = {name for name, (_fl, pin) in by_name.items() if pin == 1}
        self.assertEqual(len(actual_pinned), 8, f"Expected exactly 8 pinned methods under auto, got {sorted(actual_pinned)}")
        self.assertEqual(actual_pinned, expected_pinned)
        for name in expected_pinned:
            fl, pin = by_name[name]
            self.assertEqual(pin, 1, f"Expected pin=1 for {name}, got flags={fl}")
            self.assertNotEqual(fl & 8, 0, f"Expected bit 8 set for {name}, got flags={fl}")

        # MUST NOT be pinned (bit 8 == 0, pin == 0): oversized (>256 B) multi-loop methods,
        # integer leaf methods, & send-heavy loops!
        for name in (
            "SimdCSVNumbers class>>#integerFrom:",
            "ModernCairoStamps class>>#premultipliedWordAlpha:red:green:blue:",
            "FzfAlgorithm>>#fuzzyMatchV2:pattern:caseSensitive:normalize:forward:withPositions:slab:",
            "FzfAlgorithm>>#fuzzyMatchV2MatrixAndBacktracePattern:h0:c0:b:f:t:firstIdx:lastIdx:forward:withPositions:slab:",
            "FzfAlgorithm>>#asciiFuzzyBoundsFor:pattern:caseSensitive:normalize:",
            "FzfAlgorithm>>#calculateScore:pattern:start:end:caseSensitive:normalize:withPositions:",
            "SimdCSVSmalltalk>>#scan",
        ):
            fl, pin = by_name[name]
            self.assertEqual(pin, 0, f"Expected pin=0 for {name}, got flags={fl}")
            self.assertEqual(fl & 8, 0, f"Expected bit 8 clear for {name}, got flags={fl}")


class TestM8aBytecodeCapAndFinishers(unittest.TestCase):
    @staticmethod
    def _make_valid_bc(length: int) -> list:
        """Build a valid SistaV1 bytecode stream of exact length >= 2 (ext_nop* + returnSelf)."""
        assert length >= 1
        return [95] * (length - 1) + [88]

    def test_1024_byte_cap_accepts_514_and_1024_rejects_1025(self):
        self.assertEqual(lp3.AOT_MAX_BC_LEN, 1024)
        for ok_len in (513, 514, 1024):
            bc = self._make_valid_bc(ok_len)
            entry = make_entry(f"M8Cap>>#len{ok_len}", bc, 0, 1, num_lits=4, id=f"m000_len{ok_len}")
            lp3.validate_profile_entry_schema(entry)
            insns, by_pc = lp3.decode_method_bytecodes(bc)
            lp3.compute_stack_depths(insns, by_pc, len(bc))

        # Unconditionally verify 1025-byte rejection even when canonical.ll is not built
        bc_1025 = self._make_valid_bc(1025)
        entry_1025 = make_entry("M8Cap>>#len1025", bc_1025, 0, 1, num_lits=4, id="m000_len1025")
        with self.assertRaises(ValueError) as ctx:
            lp3.validate_profile_entry_schema(entry_1025)
        self.assertIn("1025", str(ctx.exception))

        if CANONICAL_LL:
            with tempfile.TemporaryDirectory(prefix="m8_cap_") as td:
                for ok_len in (513, 514, 1024):
                    bc = self._make_valid_bc(ok_len)
                    entry = make_entry(f"M8Cap>>#len{ok_len}", bc, 0, 1, num_lits=4, id=f"m000_len{ok_len}")
                    pp = os.path.join(td, f"len{ok_len}.json")
                    with open(pp, "w", encoding="utf-8") as f:
                        json.dump({"format_version": 1, "methods": [entry]}, f)
                    ir_text = lp3.generate_aot_ir(
                        CANONICAL_LL, pp, target="x86_64", target_os="linux", address32=False, with_jit=True
                    )
                    self.assertIn(f"@llvmir_aot_max_bclen = dso_local constant i32 {ok_len}, align 4", ir_text)

                pp_1025 = os.path.join(td, "len1025.json")
                with open(pp_1025, "w", encoding="utf-8") as f:
                    json.dump({"format_version": 1, "methods": [entry_1025]}, f)
                with self.assertRaises(ValueError) as ctx_ir:
                    lp3.generate_aot_ir(
                        CANONICAL_LL, pp_1025, target="x86_64", target_os="linux", address32=False, with_jit=True
                    )
                self.assertIn("1025", str(ctx_ir.exception))

    @unittest.skipUnless(bool(CANONICAL_LL) and bool(OPT_BIN), "canonical.ll or opt not built")
    def test_514_byte_method_lowers_and_verifies(self):
        # 514-byte method with a back-edge loop at the tail (tests OSR > 512 B too!)
        # 490 ext_nop bytes + P1_BYTE_LOOP_BC (24 bytes) = 514 bytes
        bc_514 = [95] * (514 - len(P1_BYTE_LOOP_BC)) + list(P1_BYTE_LOOP_BC)
        self.assertEqual(len(bc_514), 514)
        entry = make_entry("M8Cap>>#m514", bc_514, 3, 4, num_lits=4, id="m000_M8Cap_m514")
        with tempfile.TemporaryDirectory(prefix="m8_514_") as td:
            prof_path = os.path.join(td, "m514.json")
            with open(prof_path, "w", encoding="utf-8") as f:
                json.dump({"format_version": 1, "methods": [entry]}, f)
            ir_text = lp3.generate_aot_ir(
                CANONICAL_LL, prof_path, target="x86_64", target_os="linux", address32=False, with_jit=True
            )
            self.assertIn("@llvmir_aot_max_bclen = dso_local constant i32 514, align 4", ir_text)
            mod = vir.parse_ir_text(ir_text)
            errs, _ = vir.verify_pass3_aot(mod, target="x86_64", canonical_path=None)
            self.assertEqual(errs, [], f"verify_ir failed on 514B method: {errs}")
            ll_path = os.path.join(td, "m514.ll")
            with open(ll_path, "w", encoding="utf-8") as f:
                f.write(ir_text)
            vres = subprocess.run(
                [OPT_BIN, "-passes=verify", "-disable-output", ll_path],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(vres.returncode, 0, vres.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
