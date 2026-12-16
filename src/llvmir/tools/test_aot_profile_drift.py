#!/usr/bin/env python3
"""Unit and integration tests for Pass 3 AOT profile <llvmAot> pragma drift enforcement
in check_aot_profile_drift.py.
"""
import contextlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(TOOLS_DIR, "..", "..", ".."))
if TOOLS_DIR not in sys.path:
    sys.path.insert(0, TOOLS_DIR)

import check_aot_profile_drift as drift  # noqa: E402
import extract_aot_profile as eap  # noqa: E402

PROFILE_PATH = os.path.join(REPO_ROOT, "src", "llvmir", "profiles", "aot_core_profile.json")
DRIFT_SCRIPT = os.path.join(TOOLS_DIR, "check_aot_profile_drift.py")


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


# Valid SistaV1 bytecodes for unit tests
CURATED_BC = [76, 92]  # ^ self
PRAGMA_BC_A = [64, 81, 96, 92]  # ^ arg0 + 1
PRAGMA_BC_B = [64, 80, 96, 92]  # ^ arg0 + 0
PRAGMA_BC_DRIFT = [64, 81, 97, 92]  # ^ arg0 - 1


def find_vm_path() -> str:
    env_p = os.environ.get("LLVMIR_VM", "")
    if env_p:
        if not (os.path.isfile(env_p) and os.access(env_p, os.X_OK)):
            raise RuntimeError(f"LLVMIR_VM is set but is not an executable file: {env_p}")
        return env_p
    candidates = [
        os.path.join(REPO_ROOT, "build", "stack-llvm-jit-aot", "build", "vm", "pharo"),
        os.path.join(REPO_ROOT, "build-llvmir-hybrid", "build", "vm", "pharo"),
        os.path.join(
            REPO_ROOT,
            "build-llvmir-hybrid",
            "build",
            "vm",
            "Pharo.app",
            "Contents",
            "MacOS",
            "Pharo",
        ),
    ]
    for p in candidates:
        if p and os.path.isfile(p) and os.access(p, os.X_OK):
            return p
    return ""


def find_image_path() -> str:
    env_p = os.environ.get("LLVMIR_IMAGE", "")
    if env_p:
        if not os.path.isfile(env_p):
            raise RuntimeError(f"LLVMIR_IMAGE is set but does not exist: {env_p}")
        return env_p
    candidates = [
        os.path.join(REPO_ROOT, "build-wasm", "images", "p15-b117", "Pharo15.0-SNAPSHOT-64bit-053a562682.image"),
        os.path.join(REPO_ROOT, "build-wasm", "image", "stock-p15", "Pharo.image"),
        os.path.join(REPO_ROOT, "build-wasm", "images", "p14", "Pharo14.0-SNAPSHOT-64bit-74f3a1b398.image"),
        os.path.join(REPO_ROOT, "build-wasm", "image", "stock-p13", "Pharo.image"),
        os.path.join(REPO_ROOT, "build-wasm", "images", "Pharo12.0-SNAPSHOT-64bit-7d5f14cb47.image"),
    ]
    for p in candidates:
        if p and os.path.isfile(p):
            return p
    return ""


def copy_image_disposable(src_image: str, dst_dir: str) -> str:
    """Copy a Pharo .image (and sibling .changes) and symlink .sources into dst_dir."""
    src_dir = os.path.dirname(os.path.abspath(src_image))
    base = os.path.basename(src_image)
    stem = base[:-6] if base.endswith(".image") else base
    dst_image = os.path.join(dst_dir, base)
    shutil.copy2(src_image, dst_image)
    src_changes = os.path.join(src_dir, stem + ".changes")
    if os.path.isfile(src_changes):
        shutil.copy2(src_changes, os.path.join(dst_dir, stem + ".changes"))
    for fn in os.listdir(src_dir):
        if fn.endswith(".sources"):
            src_f = os.path.join(src_dir, fn)
            dst_f = os.path.join(dst_dir, fn)
            if os.path.isfile(src_f) and not os.path.exists(dst_f):
                os.symlink(src_f, dst_f)
    return dst_image


class TestPragmaParityUnit(unittest.TestCase):
    def test_missing_entry_reports_missing(self):
        want = make_entry("MyClass>>#foo:", PRAGMA_BC_A, 1, 1)
        reasons = drift.check_pragma_parity(want, None)
        self.assertEqual(reasons, ["missing from profile"])

    def test_exact_match_with_hints_and_specs(self):
        entry = make_entry(
            "MyClass>>#foo:",
            PRAGMA_BC_A,
            1,
            1,
            aot_target="native",
            aot_unroll=4,
            aot_vectorize=True,
            specializations=[
                {"types": {"0": "Float64Array"}, "unroll": 4, "vectorize": True},
            ],
        )
        self.assertEqual(drift.check_pragma_parity(entry, dict(entry), target_filter="all"), [])
        self.assertEqual(drift.check_pragma_parity(entry, dict(entry), target_filter="native"), [])

    def test_aot_target_parity(self):
        want_all = make_entry("MyClass>>#foo:", PRAGMA_BC_A, 1, 1)
        have_native = make_entry("MyClass>>#foo:", PRAGMA_BC_A, 1, 1, aot_target="native")
        have_all = make_entry("MyClass>>#foo:", PRAGMA_BC_A, 1, 1)
        want_native = make_entry("MyClass>>#foo:", PRAGMA_BC_A, 1, 1, aot_target="native")
        want_wasm = make_entry("MyClass>>#foo:", PRAGMA_BC_A, 1, 1, aot_target="wasm")

        # Profile has native, pragma wants all -> mismatch when target=all, ok when target=native
        self.assertTrue(drift.check_pragma_parity(want_all, have_native, target_filter="all"))
        self.assertEqual(drift.check_pragma_parity(want_all, have_native, target_filter="native"), [])
        # Profile has all -> covers native and wasm
        self.assertEqual(drift.check_pragma_parity(want_native, have_all, target_filter="all"), [])
        self.assertEqual(drift.check_pragma_parity(want_wasm, have_all, target_filter="all"), [])
        # Profile has native, pragma wants wasm -> mismatch
        self.assertTrue(drift.check_pragma_parity(want_wasm, have_native, target_filter="all"))

    def test_loop_hints_and_specialization_drift(self):
        want = make_entry(
            "MyClass>>#foo:",
            PRAGMA_BC_A,
            1,
            1,
            aot_unroll=8,
            aot_vectorize=True,
            specializations=[
                {"types": {"0": "Float64Array"}, "unroll": 4, "vectorize": True},
                {"types": {"0": "ByteArray"}, "vectorize": True},
            ],
        )
        have = make_entry(
            "MyClass>>#foo:",
            PRAGMA_BC_A,
            1,
            1,
            aot_unroll=4,
            specializations=[
                {"types": {"0": "Float64Array"}, "unroll": 2},
            ],
        )
        reasons = drift.check_pragma_parity(want, have)
        joined = "\n".join(reasons)
        self.assertIn("aot_unroll mismatch", joined)
        self.assertIn("aot_vectorize missing", joined)
        self.assertIn("unroll mismatch", joined)
        self.assertIn("vectorize missing", joined)
        self.assertIn("missing specialization {'0': 'ByteArray'}", joined)

    def test_deduplicate_multi_specialization_twins(self):
        twin1 = make_entry(
            "ClassA>>#sum:",
            PRAGMA_BC_A,
            1,
            1,
            specializations=[{"types": {"0": "ByteArray"}, "vectorize": True, "sources": ["img"]}],
        )
        twin2 = make_entry(
            "ClassB>>#sum:",
            PRAGMA_BC_A,
            1,
            1,
            specializations=[{"types": {"0": "WordArray"}, "vectorize": True, "sources": ["img"]}],
        )
        merged = drift.deduplicate_pragma_entries([twin1, twin2], "img")
        self.assertEqual(len(merged), 1)
        specs = merged[0]["specializations"]
        self.assertEqual(len(specs), 2)
        sigs = [sp["types"] for sp in specs]
        self.assertIn({"0": "ByteArray"}, sigs)
        self.assertIn({"0": "WordArray"}, sigs)
        self.assertEqual(drift.check_pragma_parity(merged[0], merged[0]), [])

    def test_strict_exact_parity_catches_narrowing_and_removals(self):
        have = make_entry(
            "MyClass>>#foo:",
            PRAGMA_BC_A,
            1,
            1,
            aot_unroll=4,
            aot_vectorize=True,
            specializations=[
                {"types": {"0": "Float64Array"}, "unroll": 4, "vectorize": True},
                {"types": {"0": "ByteArray"}},
            ],
        )
        # Narrowed target (all -> native), removed generic unroll/vectorize, removed ByteArray spec,
        # removed Float64Array unroll/vectorize:
        want = make_entry(
            "MyClass>>#foo:",
            PRAGMA_BC_A,
            1,
            1,
            aot_target="native",
            specializations=[
                {"types": {"0": "Float64Array"}},
            ],
        )
        # Non-strict (superset allowed for multi-source profiles): passes!
        self.assertEqual(drift.check_pragma_parity(want, have, strict_exact=False), [])
        # Strict exact (all sources audited): catches every single narrowing/removal!
        reasons = drift.check_pragma_parity(want, have, strict_exact=True)
        joined = "\n".join(reasons)
        self.assertIn("aot_target mismatch", joined)
        self.assertIn("aot_unroll mismatch", joined)
        self.assertIn("unexpected aot_vectorize", joined)
        self.assertIn("unroll mismatch", joined)
        self.assertIn("unexpected vectorize", joined)
        self.assertIn("unexpected specialization {'0': 'ByteArray'}", joined)


class TestDriftCliUnit(unittest.TestCase):
    def _run_main(self, argv, fake_extract):
        out = io.StringIO()
        err = io.StringIO()
        with mock.patch.object(drift, "extract_from_image", side_effect=fake_extract):
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                rc = drift.main(argv)
        return rc, out.getvalue(), err.getvalue()

    def test_stock_zero_pragmas_passes(self):
        curated = make_entry("Object>>#yourself", CURATED_BC, 0, 0, id="m000_Object_yourself", sources=["stock"])
        with tempfile.TemporaryDirectory() as td:
            prof_p = os.path.join(td, "prof.json")
            img_p = os.path.join(td, "Pharo.image")
            open(img_p, "wb").close()
            with open(prof_p, "w", encoding="utf-8") as f:
                json.dump({"format_version": 1, "method_count": 1, "methods": [curated]}, f)

            def fake_ext(vm, img, tag, include_curated=True, include_pragmas=True, target_filter="all", skipped_out=None):
                if include_pragmas and not include_curated:
                    return []
                return [dict(curated)]

            rc, out, err = self._run_main(
                ["--vm", "/bin/true", "--profile", prof_p, "--image", f"stock={img_p}", "--check-pragmas"],
                fake_ext,
            )
            self.assertEqual(rc, 0, f"stderr={err}\nstdout={out}")
            self.assertIn("0/0 (no <llvmAot> methods)", out)

    def test_default_without_check_pragmas_backward_compatible(self):
        curated = make_entry("Object>>#yourself", CURATED_BC, 0, 0, id="m000_Object_yourself", sources=["stock"])
        calls = []
        with tempfile.TemporaryDirectory() as td:
            prof_p = os.path.join(td, "prof.json")
            img_p = os.path.join(td, "Pharo.image")
            open(img_p, "wb").close()
            with open(prof_p, "w", encoding="utf-8") as f:
                json.dump({"format_version": 1, "method_count": 1, "methods": [curated]}, f)

            def fake_ext(vm, img, tag, include_curated=True, include_pragmas=True, target_filter="all", skipped_out=None):
                calls.append((include_curated, include_pragmas, target_filter))
                return [dict(curated)]

            rc, out, err = self._run_main(
                ["--vm", "/bin/true", "--profile", prof_p, "--image", f"stock={img_p}"],
                fake_ext,
            )
            self.assertEqual(rc, 0, f"stderr={err}\nstdout={out}")
            self.assertEqual(calls, [(True, False, "all")])
            self.assertNotIn("pragma AOT match", out)

    def test_pragma_drift_fail_and_refresh_roundtrip(self):
        curated = make_entry(
            "Object>>#yourself",
            CURATED_BC,
            0,
            0,
            id="m000_Object_yourself",
            sources=["p12", "p13", "p15", "gtoolkit"],
        )
        # Profile entry has an unaudited source ("other"), so --refresh merges non-destructively!
        prof_pragma = make_entry(
            "Kernel>>#vecAdd:",
            PRAGMA_BC_A,
            1,
            1,
            id="m001_Kernel_vecAdd",
            sources=["other"],
            specializations=[{"types": {"0": "ByteArray"}, "sources": ["other"]}],
        )
        # Image "app" has:
        #   1. Kernel>>#vecAdd: same bytecode, now with Float64Array + vectorize + unroll=4 (spec drift)
        #   2. Kernel>>#driftedBody: new/drifted bytecode not in profile (bytecode drift)
        img_pragma_1 = make_entry(
            "Kernel>>#vecAdd:",
            PRAGMA_BC_A,
            1,
            1,
            specializations=[{"types": {"0": "Float64Array"}, "unroll": 4, "vectorize": True, "sources": ["app"]}],
        )
        img_pragma_2 = make_entry(
            "Kernel>>#driftedBody:",
            PRAGMA_BC_DRIFT,
            1,
            1,
            aot_target="native",
            aot_unroll=8,
            aot_vectorize=True,
        )

        with tempfile.TemporaryDirectory() as td:
            prof_p = os.path.join(td, "prof.json")
            img_p = os.path.join(td, "App.image")
            open(img_p, "wb").close()
            with open(prof_p, "w", encoding="utf-8") as f:
                json.dump({"format_version": 1, "method_count": 2, "methods": [curated, prof_pragma]}, f)

            def fake_ext(vm, img, tag, include_curated=True, include_pragmas=True, target_filter="all", skipped_out=None):
                if include_pragmas and not include_curated:
                    return [dict(img_pragma_1), dict(img_pragma_2)]
                return [dict(curated)]

            # 1. Audit MUST FAIL and name both drifted methods
            rc, out, err = self._run_main(
                ["--vm", "/bin/true", "--profile", prof_p, "--image", f"app={img_p}", "--check-pragmas"],
                fake_ext,
            )
            self.assertEqual(rc, 1)
            self.assertIn("Kernel>>#vecAdd:", out)
            self.assertIn("Kernel>>#driftedBody:", out)
            self.assertIn("pragma match rate", err)

            # 2. Refresh merges non-destructively (keeps unaudited "other"'s ByteArray spec AND adds Float64Array + driftedBody)
            rc, out, err = self._run_main(
                ["--vm", "/bin/true", "--profile", prof_p, "--image", f"app={img_p}", "--check-pragmas", "--refresh"],
                fake_ext,
            )
            self.assertEqual(rc, 0, f"stderr={err}\nstdout={out}")
            with open(prof_p, "r", encoding="utf-8") as f:
                refreshed = json.load(f)
            self.assertEqual(refreshed["method_count"], 3)
            by_name = {m["name"]: m for m in refreshed["methods"]}
            # m3: Untouched curated entry kept verbatim (original non-alphabetical sources order preserved!)
            self.assertEqual(by_name["Object>>#yourself"]["sources"], ["p12", "p13", "p15", "gtoolkit"])
            self.assertIn("Kernel>>#vecAdd:", by_name)
            vec_specs = by_name["Kernel>>#vecAdd:"]["specializations"]
            self.assertEqual(len(vec_specs), 2)
            self.assertIn({"0": "ByteArray"}, [s["types"] for s in vec_specs])
            self.assertIn({"0": "Float64Array"}, [s["types"] for s in vec_specs])
            self.assertIn("Kernel>>#driftedBody:", by_name)
            self.assertEqual(by_name["Kernel>>#driftedBody:"]["aot_target"], "native")
            self.assertEqual(by_name["Kernel>>#driftedBody:"]["aot_unroll"], 8)
            self.assertTrue(by_name["Kernel>>#driftedBody:"]["aot_vectorize"])

            # 3. Subsequent audit MUST PASS 100%
            rc, out, err = self._run_main(
                ["--vm", "/bin/true", "--profile", prof_p, "--image", f"app={img_p}", "--check-pragmas"],
                fake_ext,
            )
            self.assertEqual(rc, 0, f"stderr={err}\nstdout={out}")
            self.assertIn("2/2 (100.00%)", out)

    def test_m1_narrowing_and_hint_removal_fails_and_refresh_repairs(self):
        curated = make_entry(
            "Object>>#yourself",
            CURATED_BC,
            0,
            0,
            id="m000_Object_yourself",
            sources=["p12", "p13", "p15", "gtoolkit"],
        )
        prof_pragma = make_entry(
            "Kernel>>#compute:",
            PRAGMA_BC_A,
            1,
            1,
            id="m001_Kernel_compute",
            sources=["app"],
            aot_unroll=4,
            aot_vectorize=True,
            specializations=[
                {"types": {"0": "ByteArray"}, "vectorize": True, "sources": ["app"]},
                {"types": {"0": "WordArray"}, "sources": ["app"]},
            ],
        )
        # Image "app" narrowed <llvmAot> -> <llvmAot: #native>, removed <llvmAotVectorize>,
        # removed <llvmAotUnroll: 4>, and removed WordArray specialization!
        img_narrowed = make_entry(
            "Kernel>>#compute:",
            PRAGMA_BC_A,
            1,
            1,
            aot_target="native",
            specializations=[
                {"types": {"0": "ByteArray"}, "sources": ["app"]},
            ],
        )
        with tempfile.TemporaryDirectory() as td:
            prof_p = os.path.join(td, "prof.json")
            img_p = os.path.join(td, "App.image")
            open(img_p, "wb").close()
            with open(prof_p, "w", encoding="utf-8") as f:
                json.dump({"format_version": 1, "method_count": 2, "methods": [curated, prof_pragma]}, f)

            def fake_ext(vm, img, tag, include_curated=True, include_pragmas=True, target_filter="all", skipped_out=None):
                if include_pragmas and not include_curated:
                    return [dict(img_narrowed)]
                return [dict(curated)]

            # 1. Audit MUST FAIL because all sources (["app"]) are audited -> strict exact parity!
            rc, out, err = self._run_main(
                ["--vm", "/bin/true", "--profile", prof_p, "--image", f"app={img_p}", "--check-pragmas"],
                fake_ext,
            )
            self.assertEqual(rc, 1)
            self.assertIn("aot_target mismatch", out)
            self.assertIn("aot_unroll mismatch", out)
            self.assertIn("unexpected aot_vectorize", out)
            self.assertIn("unexpected specialization {'0': 'WordArray'}", out)

            # 2. --refresh repairs narrowed target and removed hints/specs cleanly
            rc, out, err = self._run_main(
                ["--vm", "/bin/true", "--profile", prof_p, "--image", f"app={img_p}", "--check-pragmas", "--refresh"],
                fake_ext,
            )
            self.assertEqual(rc, 0, f"stderr={err}\nstdout={out}")
            with open(prof_p, "r", encoding="utf-8") as f:
                refreshed = json.load(f)
            by_name = {m["name"]: m for m in refreshed["methods"]}
            # m3: untouched curated entry stays verbatim
            self.assertEqual(by_name["Object>>#yourself"], curated)
            cm = by_name["Kernel>>#compute:"]
            self.assertEqual(cm["aot_target"], "native")
            self.assertNotIn("aot_unroll", cm)
            self.assertNotIn("aot_vectorize", cm)
            self.assertEqual(len(cm["specializations"]), 1)
            self.assertEqual(cm["specializations"][0]["types"], {"0": "ByteArray"})
            self.assertNotIn("vectorize", cm["specializations"][0])

            # 3. Subsequent audit MUST PASS 100%
            rc, out, err = self._run_main(
                ["--vm", "/bin/true", "--profile", prof_p, "--image", f"app={img_p}", "--check-pragmas"],
                fake_ext,
            )
            self.assertEqual(rc, 0, f"stderr={err}\nstdout={out}")
            self.assertIn("1/1 (100.00%)", out)

    def test_m1_multi_image_combined_exact_parity_and_refresh(self):
        curated = make_entry("Object>>#yourself", CURATED_BC, 0, 0, id="m000_Object_yourself", sources=["img1", "img2"])
        prof_pragma = make_entry(
            "Kernel>>#multi:",
            PRAGMA_BC_A,
            1,
            1,
            id="m001_Kernel_multi",
            sources=["img1", "img2"],
            aot_vectorize=True,
            specializations=[
                {"types": {"0": "ByteArray"}, "sources": ["img1"]},
                {"types": {"0": "WordArray"}, "sources": ["img2"]},
                {"types": {"0": "Float64Array"}, "sources": ["img1"]},  # stale: neither img1 nor img2 wants it
            ],
        )
        img1_pragma = make_entry(
            "Kernel>>#multi:",
            PRAGMA_BC_A,
            1,
            1,
            specializations=[{"types": {"0": "ByteArray"}, "sources": ["img1"]}],
        )
        img2_pragma = make_entry(
            "Kernel>>#multi:",
            PRAGMA_BC_A,
            1,
            1,
            specializations=[{"types": {"0": "WordArray"}, "sources": ["img2"]}],
        )
        with tempfile.TemporaryDirectory() as td:
            prof_p = os.path.join(td, "prof.json")
            img1_p = os.path.join(td, "Img1.image")
            img2_p = os.path.join(td, "Img2.image")
            open(img1_p, "wb").close()
            open(img2_p, "wb").close()
            with open(prof_p, "w", encoding="utf-8") as f:
                json.dump({"format_version": 1, "method_count": 2, "methods": [curated, prof_pragma]}, f)

            def fake_ext(vm, img, tag, include_curated=True, include_pragmas=True, target_filter="all", skipped_out=None):
                if include_pragmas and not include_curated:
                    return [dict(img1_pragma)] if tag == "img1" else [dict(img2_pragma)]
                return [dict(curated)]

            # Auditing img1 alone passes (img2 is unaudited -> superset allowed)
            rc, out, err = self._run_main(
                ["--vm", "/bin/true", "--profile", prof_p, "--image", f"img1={img1_p}", "--check-pragmas"],
                fake_ext,
            )
            self.assertEqual(rc, 0, f"stderr={err}\nstdout={out}")

            # Auditing BOTH img1 & img2 FAILS combined exact parity (stale aot_vectorize & Float64Array)
            rc, out, err = self._run_main(
                [
                    "--vm", "/bin/true",
                    "--profile", prof_p,
                    "--image", f"img1={img1_p}",
                    "--image", f"img2={img2_p}",
                    "--check-pragmas",
                ],
                fake_ext,
            )
            self.assertEqual(rc, 1)
            self.assertIn("FAIL [combined]: pragma drift", err)
            self.assertIn("unexpected aot_vectorize", err)
            self.assertIn("unexpected specialization {'0': 'Float64Array'}", err)

            # --refresh repairs combined entry cleanly
            rc, out, err = self._run_main(
                [
                    "--vm", "/bin/true",
                    "--profile", prof_p,
                    "--image", f"img1={img1_p}",
                    "--image", f"img2={img2_p}",
                    "--check-pragmas",
                    "--refresh",
                ],
                fake_ext,
            )
            self.assertEqual(rc, 0, f"stderr={err}\nstdout={out}")
            with open(prof_p, "r", encoding="utf-8") as f:
                refreshed = json.load(f)
            cm = {m["name"]: m for m in refreshed["methods"]}["Kernel>>#multi:"]
            self.assertNotIn("aot_vectorize", cm)
            self.assertEqual([s["types"] for s in cm["specializations"]], [{"0": "ByteArray"}, {"0": "WordArray"}])

            # Subsequent combined audit passes 100%
            rc, out, err = self._run_main(
                [
                    "--vm", "/bin/true",
                    "--profile", prof_p,
                    "--image", f"img1={img1_p}",
                    "--image", f"img2={img2_p}",
                    "--check-pragmas",
                ],
                fake_ext,
            )
            self.assertEqual(rc, 0, f"stderr={err}\nstdout={out}")

    def test_m2_rejected_pragma_fails_audit_and_refresh(self):
        curated = make_entry("Object>>#yourself", CURATED_BC, 0, 0, id="m000_Object_yourself", sources=["app"])
        with tempfile.TemporaryDirectory() as td:
            prof_p = os.path.join(td, "prof.json")
            img_p = os.path.join(td, "App.image")
            rep_p = os.path.join(td, "report.json")
            open(img_p, "wb").close()
            orig_payload = {"format_version": 1, "method_count": 1, "methods": [curated]}
            with open(prof_p, "w", encoding="utf-8") as f:
                json.dump(orig_payload, f)
            with open(prof_p, "r", encoding="utf-8") as f:
                orig_raw = f.read()

            def fake_ext(vm, img, tag, include_curated=True, include_pragmas=True, target_filter="all", skipped_out=None):
                if include_pragmas and not include_curated:
                    if skipped_out is not None:
                        skipped_out.append({
                            "name": "Bad>>#typo:",
                            "reason": "unsupported <llvmAotType:as:> type #Bytearray",
                        })
                    return []
                return [dict(curated)]

            # Audit MUST FAIL (0/1, NOT 0/0!)
            rc, out, err = self._run_main(
                [
                    "--vm", "/bin/true",
                    "--profile", prof_p,
                    "--image", f"app={img_p}",
                    "--check-pragmas",
                    "--json-out", rep_p,
                ],
                fake_ext,
            )
            self.assertEqual(rc, 1)
            self.assertIn("0/1 (0.00%)", out)
            self.assertIn("pragma rejected: Bad>>#typo: (unsupported <llvmAotType:as:> type #Bytearray)", out)
            self.assertIn("rejected during extraction", err)
            with open(rep_p, "r", encoding="utf-8") as f:
                rep = json.load(f)
            self.assertEqual(len(rep["images"]["app"]["pragma_rejected"]), 1)

            # --refresh MUST ALSO FAIL and NOT overwrite profile
            rc, out, err = self._run_main(
                ["--vm", "/bin/true", "--profile", prof_p, "--image", f"app={img_p}", "--check-pragmas", "--refresh"],
                fake_ext,
            )
            self.assertEqual(rc, 1)
            with open(prof_p, "r", encoding="utf-8") as f:
                self.assertEqual(f.read(), orig_raw)

    def test_m3_unroll_conflict_with_unaudited_source_fails_refresh_without_overwrite(self):
        curated = make_entry("Object>>#yourself", CURATED_BC, 0, 0, id="m000_Object_yourself", sources=["other"])
        prof_pragma = make_entry(
            "Kernel>>#loop:",
            PRAGMA_BC_A,
            1,
            1,
            id="m001_Kernel_loop",
            sources=["other"],
            aot_unroll=4,
            specializations=[{"types": {"0": "ByteArray"}, "unroll": 4, "sources": ["other"]}],
        )
        img_conflict = make_entry(
            "Kernel>>#loop:",
            PRAGMA_BC_A,
            1,
            1,
            aot_unroll=8,
            specializations=[{"types": {"0": "ByteArray"}, "unroll": 8, "sources": ["app"]}],
        )
        with tempfile.TemporaryDirectory() as td:
            prof_p = os.path.join(td, "prof.json")
            img_p = os.path.join(td, "App.image")
            open(img_p, "wb").close()
            with open(prof_p, "w", encoding="utf-8") as f:
                json.dump({"format_version": 1, "method_count": 2, "methods": [curated, prof_pragma]}, f)
            with open(prof_p, "r", encoding="utf-8") as f:
                orig_raw = f.read()

            def fake_ext(vm, img, tag, include_curated=True, include_pragmas=True, target_filter="all", skipped_out=None):
                if include_pragmas and not include_curated:
                    return [dict(img_conflict)]
                return [dict(curated)]

            rc, out, err = self._run_main(
                ["--vm", "/bin/true", "--profile", prof_p, "--image", f"app={img_p}", "--check-pragmas", "--refresh"],
                fake_ext,
            )
            self.assertEqual(rc, 1)
            self.assertIn("post-merge parity", err)
            self.assertIn("refusing to write refreshed profile", err)
            with open(prof_p, "r", encoding="utf-8") as f:
                self.assertEqual(f.read(), orig_raw)

    def test_m3_fifth_spec_dropped_by_cap_fails_refresh_without_overwrite(self):
        curated = make_entry("Object>>#yourself", CURATED_BC, 0, 0, id="m000_Object_yourself", sources=["other"])
        prof_pragma = make_entry(
            "Kernel>>#many:",
            PRAGMA_BC_A,
            1,
            1,
            id="m001_Kernel_many",
            sources=["other"],
            specializations=[
                {"types": {"0": "Array"}, "sources": ["other"]},
                {"types": {"0": "ByteArray"}, "sources": ["other"]},
                {"types": {"0": "ByteString"}, "sources": ["other"]},
                {"types": {"0": "Float32Array"}, "sources": ["other"]},
            ],
        )
        img_fifth = make_entry(
            "Kernel>>#many:",
            PRAGMA_BC_A,
            1,
            1,
            specializations=[{"types": {"0": "WordArray"}, "sources": ["app"]}],
        )
        with tempfile.TemporaryDirectory() as td:
            prof_p = os.path.join(td, "prof.json")
            img_p = os.path.join(td, "App.image")
            open(img_p, "wb").close()
            with open(prof_p, "w", encoding="utf-8") as f:
                json.dump({"format_version": 1, "method_count": 2, "methods": [curated, prof_pragma]}, f)
            with open(prof_p, "r", encoding="utf-8") as f:
                orig_raw = f.read()

            def fake_ext(vm, img, tag, include_curated=True, include_pragmas=True, target_filter="all", skipped_out=None):
                if include_pragmas and not include_curated:
                    return [dict(img_fifth)]
                return [dict(curated)]

            rc, out, err = self._run_main(
                ["--vm", "/bin/true", "--profile", prof_p, "--image", f"app={img_p}", "--check-pragmas", "--refresh"],
                fake_ext,
            )
            self.assertEqual(rc, 1)
            self.assertIn("missing specialization {'0': 'WordArray'}", err)
            with open(prof_p, "r", encoding="utf-8") as f:
                self.assertEqual(f.read(), orig_raw)

    def test_m1_bad_explicit_env_vars_fail_loudly(self):
        with mock.patch.dict(os.environ, {"LLVMIR_VM": "/nonexistent/pharo_vm_bin"}):
            with self.assertRaises(RuntimeError):
                find_vm_path()
        with mock.patch.dict(os.environ, {"LLVMIR_IMAGE": "/nonexistent/Pharo.image"}):
            with self.assertRaises(RuntimeError):
                find_image_path()

        for test_script in ("test_m4_aot_spec.py", "test_m5_aot_vectorize.py"):
            env = dict(os.environ)
            env["LLVMIR_CANONICAL_LL"] = "/nonexistent/canonical.ll"
            res = subprocess.run(
                [sys.executable, "-I", os.path.join(TOOLS_DIR, test_script)],
                capture_output=True,
                text=True,
                env=env,
                timeout=30,
                check=False,
            )
            self.assertNotEqual(res.returncode, 0, f"{test_script} silently skipped on bad LLVMIR_CANONICAL_LL")
            self.assertIn("LLVMIR_CANONICAL_LL is set but does not exist", res.stderr)

    def test_per_target_512_cap_enforced_on_refresh(self):
        # 512 native-only methods + 1 new native pragma method -> exceeds native 512 cap!
        methods = []
        for i in range(512):
            bc = [232, i & 0xFF, 232, (i >> 8) & 0xFF, 96, 92]
            methods.append(
                make_entry(
                    f"Cap>>#m{i}",
                    bc,
                    0,
                    0,
                    id=f"m{i:03d}_Cap_m{i}",
                    aot_target="native",
                    sources=["app"],
                )
            )
        new_wasm = make_entry("Cap>>#wasmOk:", PRAGMA_BC_A, 1, 1, aot_target="wasm")
        new_native = make_entry("Cap>>#nativeOver:", PRAGMA_BC_B, 1, 1, aot_target="native")

        with tempfile.TemporaryDirectory() as td:
            prof_p = os.path.join(td, "prof.json")
            img_p = os.path.join(td, "App.image")
            open(img_p, "wb").close()
            with open(prof_p, "w", encoding="utf-8") as f:
                json.dump({"format_version": 1, "method_count": len(methods), "methods": methods}, f)

            # Adding 1 wasm-only entry succeeds (native=512, wasm=1 <= 512)!
            def fake_ext_wasm(vm, img, tag, include_curated=True, include_pragmas=True, target_filter="all", skipped_out=None):
                if include_pragmas and not include_curated:
                    return [dict(new_wasm)]
                return [dict(methods[0])]

            rc, out, err = self._run_main(
                ["--vm", "/bin/true", "--profile", prof_p, "--image", f"app={img_p}", "--check-pragmas", "--refresh"],
                fake_ext_wasm,
            )
            self.assertEqual(rc, 0, f"stderr={err}\nstdout={out}")

            # Adding 1 native entry exceeds native=513 > 512 cap -> MUST FAIL!
            def fake_ext_native(vm, img, tag, include_curated=True, include_pragmas=True, target_filter="all", skipped_out=None):
                if include_pragmas and not include_curated:
                    return [dict(new_native)]
                return [dict(methods[0])]

            rc, out, err = self._run_main(
                ["--vm", "/bin/true", "--profile", prof_p, "--image", f"app={img_p}", "--check-pragmas", "--refresh"],
                fake_ext_native,
            )
            self.assertEqual(rc, 1)
            self.assertIn("per-target cap", err)


VM_PATH = find_vm_path()
IMAGE_PATH = find_image_path()


@unittest.skipUnless(
    bool(VM_PATH) and bool(IMAGE_PATH) and os.path.isfile(PROFILE_PATH),
    "Pharo VM, image, or aot_core_profile.json not available for integration test",
)
class TestPragmaDriftIntegration(unittest.TestCase):
    def _run_st(self, image_path: str, script: str) -> subprocess.CompletedProcess:
        with tempfile.NamedTemporaryFile("w", suffix=".st", delete=False) as tf:
            tf.write(script)
            st_path = tf.name
        try:
            return subprocess.run(
                [VM_PATH, "--headless", image_path, "--no-default-preferences", "st", st_path],
                capture_output=True,
                text=True,
                timeout=120,
                check=False,
            )
        finally:
            os.unlink(st_path)

    def _run_drift_cli(self, *args: str) -> subprocess.CompletedProcess:
        return subprocess.run(
            [sys.executable, "-I", DRIFT_SCRIPT, *args],
            capture_output=True,
            text=True,
            timeout=120,
            check=False,
        )

    def test_stock_image_check_pragmas_passes(self):
        with tempfile.TemporaryDirectory(prefix="aot_drift_stock_") as td:
            img = copy_image_disposable(IMAGE_PATH, td)
            res = self._run_drift_cli(
                "--vm", VM_PATH,
                "--profile", PROFILE_PATH,
                "--image", f"stock={img}",
                "--check-pragmas",
                "--min-match-rate", "95.0",
            )
            self.assertEqual(res.returncode, 0, f"stderr:\n{res.stderr}\nstdout:\n{res.stdout}")
            self.assertIn("0/0 (no <llvmAot> methods)", res.stdout)

    def test_pragma_match_drift_and_refresh_roundtrip(self):
        install_fixture_st = """\
| cls |
cls := (Object << #LLVMDriftTestFixture
    slots: {};
    package: 'Unclassified') install.
cls compile: 'sumBytes: a
    <llvmAot>
    <llvmAotType: #a as: #ByteArray>
    <llvmAotVectorize>
    | s |
    s := 0.
    1 to: a size do: [ :i | s := s + (a at: i) ].
    ^ s'.
cls compile: 'scaleF64: a by: s into: c
    <llvmAot>
    <llvmAotType: #a as: #Float64Array>
    <llvmAotType: #s as: #SmallFloat64>
    <llvmAotType: #c as: #Float64Array>
    <llvmAotVectorize>
    1 to: a size do: [ :i | c at: i put: (a at: i) * s ].
    ^ c'.
cls compile: 'loopAccum: n
    <llvmAot: #native>
    <llvmAotType: #n as: #SmallInteger>
    <llvmAotUnroll: 4>
    | acc |
    acc := 0.
    1 to: n do: [ :i | acc := acc + i + 1 ].
    ^ acc'.
Smalltalk snapshot: true andQuit: true.
"""
        mutate_bytecode_st = """\
(Smalltalk at: #LLVMDriftTestFixture) compile: 'loopAccum: n
    <llvmAot: #native>
    <llvmAotType: #n as: #SmallInteger>
    <llvmAotUnroll: 4>
    | acc |
    acc := 0.
    1 to: n do: [ :i | acc := acc + i + 2 ].
    ^ acc'.
Smalltalk snapshot: true andQuit: true.
"""
        with tempfile.TemporaryDirectory(prefix="aot_drift_pragma_") as td:
            img = copy_image_disposable(IMAGE_PATH, td)
            prof_p = os.path.join(td, "temp_aot_profile.json")
            shutil.copy2(PROFILE_PATH, prof_p)

            # 1. Install <llvmAot> fixture methods in disposable image and save
            r_inst = self._run_st(img, install_fixture_st)
            self.assertEqual(r_inst.returncode, 0, f"Install failed:\n{r_inst.stderr}\n{r_inst.stdout}")

            # 2. Before refresh, --check-pragmas MUST FAIL and name all 3 methods
            r_miss = self._run_drift_cli(
                "--vm", VM_PATH,
                "--profile", prof_p,
                "--image", f"fixture={img}",
                "--check-pragmas",
            )
            self.assertEqual(r_miss.returncode, 1, f"Expected failure on missing pragmas:\n{r_miss.stdout}")
            for mname in (
                "LLVMDriftTestFixture>>#sumBytes:",
                "LLVMDriftTestFixture>>#scaleF64:by:into:",
                "LLVMDriftTestFixture>>#loopAccum:",
            ):
                self.assertIn(mname, r_miss.stdout)

            # 3. --check-pragmas --refresh merges all 3 pragma methods + specializations
            r_ref1 = self._run_drift_cli(
                "--vm", VM_PATH,
                "--profile", prof_p,
                "--image", f"fixture={img}",
                "--check-pragmas",
                "--refresh",
            )
            self.assertEqual(r_ref1.returncode, 0, f"Refresh failed:\n{r_ref1.stderr}\n{r_ref1.stdout}")

            # 4. Subsequent --check-pragmas audit MUST PASS 100% (3/3)
            r_ok = self._run_drift_cli(
                "--vm", VM_PATH,
                "--profile", prof_p,
                "--image", f"fixture={img}",
                "--check-pragmas",
            )
            self.assertEqual(r_ok.returncode, 0, f"Audit failed:\n{r_ok.stderr}\n{r_ok.stdout}")
            self.assertIn("3/3 (100.00%)", r_ok.stdout)

            # 5. Specialization drift: drop vectorize from scaleF64:by:into: and alter sumBytes: type in temp profile
            with open(prof_p, "r", encoding="utf-8") as f:
                prof_data = json.load(f)
            for m in prof_data["methods"]:
                if m["name"] == "LLVMDriftTestFixture>>#scaleF64:by:into:":
                    m["specializations"][0].pop("vectorize", None)
                elif m["name"] == "LLVMDriftTestFixture>>#sumBytes:":
                    m["specializations"][0]["types"] = {"0": "WordArray"}
            with open(prof_p, "w", encoding="utf-8") as f:
                json.dump(prof_data, f, indent=2)

            r_spec_drift = self._run_drift_cli(
                "--vm", VM_PATH,
                "--profile", prof_p,
                "--image", f"fixture={img}",
                "--check-pragmas",
            )
            self.assertEqual(r_spec_drift.returncode, 1, f"Expected specialization drift fail:\n{r_spec_drift.stdout}")
            self.assertIn("LLVMDriftTestFixture>>#scaleF64:by:into:", r_spec_drift.stdout)
            self.assertIn("vectorize missing", r_spec_drift.stdout)
            self.assertIn("LLVMDriftTestFixture>>#sumBytes:", r_spec_drift.stdout)
            self.assertIn("missing specialization {'0': 'ByteArray'}", r_spec_drift.stdout)

            # 6. Bytecode drift: recompile loopAccum: in disposable image
            r_mut = self._run_st(img, mutate_bytecode_st)
            self.assertEqual(r_mut.returncode, 0, f"Mutate failed:\n{r_mut.stderr}\n{r_mut.stdout}")

            r_bc_drift = self._run_drift_cli(
                "--vm", VM_PATH,
                "--profile", prof_p,
                "--image", f"fixture={img}",
                "--check-pragmas",
            )
            self.assertEqual(r_bc_drift.returncode, 1)
            self.assertIn("LLVMDriftTestFixture>>#loopAccum:", r_bc_drift.stdout)

            # 7. --check-pragmas --refresh merges BOTH bytecode drift AND specialization drift
            r_ref2 = self._run_drift_cli(
                "--vm", VM_PATH,
                "--profile", prof_p,
                "--image", f"fixture={img}",
                "--check-pragmas",
                "--refresh",
            )
            self.assertEqual(r_ref2.returncode, 0, f"Second refresh failed:\n{r_ref2.stderr}\n{r_ref2.stdout}")

            # 8. Final --check-pragmas audit passes 100% (3/3)
            r_final = self._run_drift_cli(
                "--vm", VM_PATH,
                "--profile", prof_p,
                "--image", f"fixture={img}",
                "--check-pragmas",
            )
            self.assertEqual(r_final.returncode, 0, f"Final audit failed:\n{r_final.stderr}\n{r_final.stdout}")
            self.assertIn("3/3 (100.00%)", r_final.stdout)

    def test_m2_rejected_typo_and_primitive_pragmas_fail_audit(self):
        install_bad_st = """\
| cls |
cls := (Object << #LLVMDriftBadPragmaFixture
    slots: {};
    package: 'Unclassified') install.
cls compile: 'typoType: x
    <llvmAot>
    <llvmAotType: #x as: #Bytearray>
    ^ x size'.
cls compile: 'primMethod: x
    <llvmAot>
    <primitive: 1>
    ^ x'.
Smalltalk snapshot: true andQuit: true.
"""
        with tempfile.TemporaryDirectory(prefix="aot_drift_badpragma_") as td:
            img = copy_image_disposable(IMAGE_PATH, td)
            r_inst = self._run_st(img, install_bad_st)
            self.assertEqual(r_inst.returncode, 0, f"Install failed:\n{r_inst.stderr}\n{r_inst.stdout}")

            res = self._run_drift_cli(
                "--vm", VM_PATH,
                "--profile", PROFILE_PATH,
                "--image", f"bad={img}",
                "--check-pragmas",
            )
            self.assertEqual(res.returncode, 1, f"Expected failure on rejected pragmas:\n{res.stdout}")
            self.assertIn("0/2 (0.00%)", res.stdout)
            self.assertIn("pragma rejected: LLVMDriftBadPragmaFixture>>#typoType:", res.stdout)
            self.assertIn("#Bytearray", res.stdout)
            self.assertIn("pragma rejected: LLVMDriftBadPragmaFixture>>#primMethod:", res.stdout)
            self.assertIn("primitive 1", res.stdout)
            self.assertIn("rejected during extraction", res.stderr)


if __name__ == "__main__":
    unittest.main()
