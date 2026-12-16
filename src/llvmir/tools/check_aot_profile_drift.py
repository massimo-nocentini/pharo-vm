#!/usr/bin/env python3
"""check_aot_profile_drift.py - Workload-driven Pass 3 AOT profile drift check & refresh (Item 5).

Audits `src/llvmir/profiles/aot_core_profile.json` against one or more Pharo images
(e.g., Pharo 12, 13, 14, 15 b117, GToolkit):
  1. Static curated match rate: extracts all curated pure-Smalltalk SistaV1 methods
     via `extract_aot_profile.extract_from_image` and checks their `(header_oop, bytecodes)`
     hashes against the profile, reporting both method match rate and unique key coverage.
  2. Dynamic workload hit probe (--workload): runs a reproducible Collections, Streams,
     Geometry, Benchmark, and OpalCompiler workload with `LLVMIR_AOT_STATS=1` and verifies
     exit code, exact checksum (`EXPECTED_WORKLOAD_SUM = 78174`), and live Pass 3 AOT matches.
  3. Workload-driven candidate discovery (--discover): samples the workload with
     `MessageTally`, computes exclusive (self) sample counts for `CompiledMethod`s only
     (excluding `CompiledBlock`s), filters pure-Smalltalk SistaV1 methods through
     `decode_and_validate_sistav1`, and ranks top hot AOT-eligible methods not yet in profile.
  4. Drift gate (--min-match-rate): exits non-zero if any image drops below threshold
     (bypassed for the match-rate check only when `--refresh` is specified).
  5. Non-destructive refresh (--refresh): atomically merges drifted/new curated method
     variants into the profile JSON after auditing all images (only if no checks failed,
     enforcing the 512-entry `g_aot_htab` cap).

Usage:
    python3 src/llvmir/tools/check_aot_profile_drift.py \
        --vm build/stack-llvm-jit-aot/build/vm/pharo \
        --profile src/llvmir/profiles/aot_core_profile.json \
        --image p12=build-wasm/images/Pharo12.0-SNAPSHOT-64bit-7d5f14cb47.image \
        --image p13=build-wasm/image/stock-p13/Pharo.image \
        --image p14=build-wasm/images/p14/Pharo14.0-SNAPSHOT-64bit-74f3a1b398.image \
        --image p15-b117=build-wasm/images/p15-b117/Pharo15.0-SNAPSHOT-64bit-053a562682.image \
        --workload --discover --min-match-rate 95.0
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from typing import Dict, List, Optional, Set, Tuple

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

from extract_aot_profile import (  # noqa: E402
    _canonical_type_sig,
    _finalize_entry,
    _merge_entry,
    decode_and_validate_sistav1,
    extract_from_image,
    fnv1a_64,
    sanitize_id,
)

MAX_AOT_TABLE = 512  # runtime_bridge.inc asserts llvmir_aot_table_count <= 512 (half of 1024-slot htab)
EXPECTED_WORKLOAD_SUM = 78174

WORKLOAD_SMALLTALK = """\
| dict set pts sum stream compiled |
dict := Dictionary new: 256.
1 to: 200 do: [ :i | dict at: i put: (i * 3 + 1) ].
sum := 0.
1 to: 200 do: [ :i | sum := sum + (dict at: i ifAbsent: [ 0 ]) ].
set := Set new.
1 to: 100 do: [ :i | set add: (i \\\\ 37) ].
pts := (1 to: 100) collect: [ :i | (i @ (i * 2)) + (3 @ 4) ].
pts do: [ :p | sum := sum + p x + p y ].
stream := WriteStream on: (String new: 256).
1 to: 40 do: [ :i | stream nextPutAll: 'item_'; print: i; space ].
compiled := 0.
(Point methods first: (20 min: Point methods size)) do: [ :m |
  m methodClass compiler source: m sourceCode; compile.
  compiled := compiled + 1 ].
sum := sum + (12 benchFib) + (1 benchmark) + stream contents size + compiled.
Stdio stdout nextPutAll: 'WORKLOAD_SUM='; print: sum; lf; flush.
Smalltalk snapshot: false andQuit: true.
"""

DISCOVER_SMALLTALK = """\
| tally counts visit sorted tab |
tab := Character tab.
tally := MessageTally new.
tally spyEvery: 1 on: [
  | dict set pts sum stream |
  5 timesRepeat: [
    dict := Dictionary new: 256.
    1 to: 200 do: [ :i | dict at: i put: (i * 3 + 1) ].
    sum := 0.
    1 to: 200 do: [ :i | sum := sum + (dict at: i ifAbsent: [ 0 ]) ].
    set := Set new.
    1 to: 100 do: [ :i | set add: (i \\\\ 37) ].
    pts := (1 to: 100) collect: [ :i | (i @ (i * 2)) + (3 @ 4) ].
    pts do: [ :p | sum := sum + p x + p y ].
    stream := WriteStream on: (String new: 256).
    1 to: 40 do: [ :i | stream nextPutAll: 'item_'; print: i; space ].
    (Point methods first: (20 min: Point methods size)) do: [ :m |
      m methodClass compiler source: m sourceCode; compile ].
  ].
].
counts := IdentityDictionary new.
visit := [ :node |
  | childSum selfTally |
  childSum := node receivers inject: 0 into: [ :acc :r | acc + r tally ].
  selfTally := (node tally - childSum) max: 0.
  (selfTally > 0 and: [ node method notNil and: [ node method isCompiledMethod ] ]) ifTrue: [
    counts at: node method put: ((counts at: node method ifAbsent: [ 0 ]) + selfTally) ].
  node receivers do: visit ].
visit value: tally.
sorted := counts associations sorted: [ :a :b | a value > b value ].
(sorted first: (40 min: sorted size)) do: [ :assoc |
  | m cls isMeta bc |
  m := assoc key.
  cls := m methodClass.
  (m primitive = 0 and: [ m selector ~= #DoIt and: [ cls notNil ] ]) ifTrue: [
    isMeta := cls isMeta ifTrue: [ 1 ] ifFalse: [ 0 ].
    bc := String streamContents: [ :s |
      m initialPC to: m endPC do: [ :pc |
        pc > m initialPC ifTrue: [ s nextPut: $, ].
        s print: (m at: pc) ] ].
    Stdio stdout
      nextPutAll: 'DISC'; nextPut: tab; print: assoc value;
      nextPut: tab; nextPutAll: cls instanceSide name;
      nextPut: tab; print: isMeta;
      nextPut: tab; nextPutAll: m selector asString;
      nextPut: tab; print: m header;
      nextPut: tab; print: m numArgs;
      nextPut: tab; print: m numTemps;
      nextPut: tab; print: m numLiterals;
      nextPut: tab; print: m initialPC;
      nextPut: tab; print: m endPC;
      nextPut: tab; print: m basicSize;
      nextPut: tab; nextPutAll: bc; lf ] ].
Stdio stdout flush.
Smalltalk snapshot: false andQuit: true.
"""


def run_aot_workload(vm_path: str, image_path: str, timeout: int = 120) -> Dict[str, object]:
    with tempfile.NamedTemporaryFile("w", suffix=".st", delete=False) as tf:
        tf.write(WORKLOAD_SMALLTALK)
        st_path = tf.name
    env = dict(os.environ)
    env["LLVMIR_AOT_STATS"] = "1"
    try:
        res = subprocess.run(
            [vm_path, "--headless", image_path, "--no-default-preferences", "st", st_path],
            capture_output=True,
            text=True,
            env=env,
            timeout=timeout,
            check=False,
        )
    except subprocess.TimeoutExpired:
        return {
            "returncode": None,
            "timed_out": True,
            "workload_sum": None,
            "aot_lines": [],
            "stats": {},
        }
    finally:
        os.unlink(st_path)

    combined = (res.stdout or "") + "\n" + (res.stderr or "")
    aot_lines = [
        ln.strip()
        for ln in combined.splitlines()
        if "[LLVM-IR Pass 3 AOT]" in ln or "WORKLOAD_SUM=" in ln
    ]
    stats: Dict[str, int] = {}
    workload_sum: Optional[int] = None
    for ln in combined.splitlines():
        if "[LLVM-IR Pass 3 AOT]" in ln:
            for key in (
                "table",
                "matches",
                "first_calls",
                "osr",
                "prim_stay",
                "prim_bail",
                "miss_stay",
                "miss_bail",
                "invals",
            ):
                m = re.search(rf"\b{key}=(\d+)\b", ln)
                if m:
                    stats[key] = int(m.group(1))
        m_sum = re.search(r"WORKLOAD_SUM=(-?\d+)", ln)
        if m_sum:
            workload_sum = int(m_sum.group(1))
    return {
        "returncode": res.returncode,
        "timed_out": False,
        "workload_sum": workload_sum,
        "aot_lines": aot_lines,
        "stats": stats,
    }


def discover_hot_candidates(
    vm_path: str,
    image_path: str,
    existing_by_key: Dict[Tuple[int, Tuple[int, ...]], dict],
    top_n: int = 10,
    timeout: int = 120,
) -> Dict[str, object]:
    with tempfile.NamedTemporaryFile("w", suffix=".st", delete=False) as tf:
        tf.write(DISCOVER_SMALLTALK)
        st_path = tf.name
    try:
        res = subprocess.run(
            [vm_path, "--headless", image_path, "--no-default-preferences", "st", st_path],
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
    except subprocess.TimeoutExpired:
        return {
            "returncode": None,
            "timed_out": True,
            "in_profile_count": 0,
            "candidate_count": 0,
            "skipped_count": 0,
            "top_candidates": [],
            "top_in_profile": [],
        }
    finally:
        os.unlink(st_path)

    in_profile: List[dict] = []
    candidates: List[dict] = []
    skipped: List[dict] = []

    for ln in (res.stdout or "").splitlines():
        if not ln.startswith("DISC\t"):
            continue
        parts = ln.split("\t")
        if len(parts) != 13:
            continue
        (
            _,
            tally_s,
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
        ) = parts
        tally = int(tally_s)
        hd_int = int(hd_s)
        nt = int(nt_s)
        init_pc = int(init_pc_s)
        end_pc = int(end_pc_s)
        bsz = int(bsz_s)
        bc = [int(x) for x in bc_s.split(",") if x]
        name = f"{cls_name}{' class' if is_meta == '1' else ''}>>#{sel}"
        if bsz - end_pc != 5:
            skipped.append({"name": name, "self_tally": tally, "reason": "non-5-byte-trailer"})
            continue
        header_oop = ((hd_int << 3) & 0xFFFFFFFFFFFFFFFF) | 1
        bc_start = (header_oop & 0x3FFF8) + 16
        if bc_start != init_pc + 7 or (header_oop >> 63) != 1 or (header_oop & 0x80000) != 0:
            skipped.append({"name": name, "self_tally": tally, "reason": "not-pure-sistav1"})
            continue
        ok, reason = decode_and_validate_sistav1(bc, nt)
        if not ok:
            skipped.append({"name": name, "self_tally": tally, "reason": reason})
            continue
        k = (header_oop, tuple(bc))
        rec = {
            "name": name,
            "self_tally": tally,
            "bc_len": len(bc),
            "fnv1a_64": f"0x{fnv1a_64(header_oop, bc):016x}",
        }
        if k in existing_by_key:
            in_profile.append(rec)
        else:
            candidates.append(rec)

    return {
        "returncode": res.returncode,
        "timed_out": False,
        "in_profile_count": len(in_profile),
        "candidate_count": len(candidates),
        "skipped_count": len(skipped),
        "top_candidates": candidates[:top_n],
        "top_in_profile": in_profile[:top_n],
    }


def load_profile(path: str) -> dict:
    with open(path, "r", encoding="utf-8") as f:
        return json.load(f)


def parse_header_oop(val: object) -> int:
    if isinstance(val, int):
        return val
    return int(str(val), 16)


def normalize_header_oop_hex(val: object) -> str:
    return f"0x{parse_header_oop(val):016x}"


def method_key(entry: dict) -> Tuple[int, Tuple[int, ...]]:
    return (parse_header_oop(entry["header_oop"]), tuple(entry["bytecodes"]))


def deduplicate_pragma_entries(raw_items: List[dict], tag: str) -> List[dict]:
    """Deduplicate extracted pragma methods with _merge_entry + _finalize_entry
    so multi-specialization twins compare cleanly against a merged profile.
    """
    by_key: Dict[Tuple[str, Tuple[int, ...]], dict] = {}
    order: List[Tuple[str, Tuple[int, ...]]] = []
    for it in raw_items:
        it_copy = dict(it)
        it_copy["header_oop"] = normalize_header_oop_hex(it_copy["header_oop"])
        _merge_entry(by_key, order, it_copy, [tag], [it_copy["name"]], from_image=True)
    return [_finalize_entry(by_key[k]) for k in order]


def check_pragma_parity(
    want: dict,
    have: Optional[dict],
    target_filter: str = "all",
    strict_exact: bool = False,
) -> List[str]:
    """Check exact (header_oop, bytecodes) presence and specialization/loop-hint parity.

    When strict_exact=True (all sources of the profile entry are audited), requires exact
    equality on aot_target, aot_unroll, aot_vectorize, and normalized specializations
    (catching narrowed targets or removed hints/specializations).
    When strict_exact=False, checks that the profile is a compatible superset of want.

    Returns a list of mismatch descriptions (empty list means 100% parity).
    """
    if have is None:
        return ["missing from profile"]

    reasons: List[str] = []

    want_tgt = want.get("aot_target", "all")
    have_tgt = have.get("aot_target", "all")
    if strict_exact:
        if have_tgt != want_tgt:
            reasons.append(f"aot_target mismatch (want={want_tgt!r}, profile={have_tgt!r})")
    else:
        eff_req = target_filter if target_filter != "all" else want_tgt
        if eff_req == "all":
            if have_tgt != "all":
                reasons.append(f"aot_target mismatch (want={want_tgt!r}, profile={have_tgt!r})")
        else:
            if have_tgt not in ("all", eff_req):
                reasons.append(f"aot_target mismatch (want={want_tgt!r}, profile={have_tgt!r})")

    want_u = want.get("aot_unroll")
    have_u = have.get("aot_unroll")
    if strict_exact:
        if have_u != want_u:
            reasons.append(f"aot_unroll mismatch (want={want_u!r}, profile={have_u!r})")
    else:
        if want_u is not None and have_u != want_u:
            reasons.append(f"aot_unroll mismatch (want={want_u!r}, profile={have_u!r})")

    want_v = bool(want.get("aot_vectorize", False))
    have_v = bool(have.get("aot_vectorize", False))
    if strict_exact:
        if have_v != want_v:
            if want_v:
                reasons.append("aot_vectorize missing in profile")
            else:
                reasons.append("unexpected aot_vectorize in profile")
    else:
        if want_v and not have_v:
            reasons.append("aot_vectorize missing in profile")

    want_specs = want.get("specializations") or []
    have_specs = have.get("specializations") or []
    have_by_sig = {
        _canonical_type_sig(sp["types"]): sp
        for sp in have_specs
        if isinstance(sp, dict) and isinstance(sp.get("types"), dict)
    }
    want_sigs = set()
    for wsp in want_specs:
        sig = _canonical_type_sig(wsp["types"])
        want_sigs.add(sig)
        sig_dict = dict(sig)
        if sig not in have_by_sig:
            reasons.append(f"missing specialization {sig_dict}")
            continue
        hsp = have_by_sig[sig]
        wsu = wsp.get("unroll")
        hsu = hsp.get("unroll")
        if strict_exact:
            if hsu != wsu:
                reasons.append(f"specialization {sig_dict} unroll mismatch (want={wsu!r}, profile={hsu!r})")
        else:
            if wsu is not None and hsu != wsu:
                reasons.append(f"specialization {sig_dict} unroll mismatch (want={wsu!r}, profile={hsu!r})")
        wsv = bool(wsp.get("vectorize", False))
        hsv = bool(hsp.get("vectorize", False))
        if strict_exact:
            if hsv != wsv:
                if wsv:
                    reasons.append(f"specialization {sig_dict} vectorize missing in profile")
                else:
                    reasons.append(f"specialization {sig_dict} unexpected vectorize in profile")
        else:
            if wsv and not hsv:
                reasons.append(f"specialization {sig_dict} vectorize missing in profile")

    if strict_exact:
        for sig in have_by_sig:
            if sig not in want_sigs:
                reasons.append(f"unexpected specialization {dict(sig)} in profile")

    return reasons


def atomic_write_json(path: str, payload: dict) -> None:
    target = os.path.abspath(path)
    parent = os.path.dirname(target)
    os.makedirs(parent, exist_ok=True)
    fd, tmp_path = tempfile.mkstemp(prefix=".aot_profile_", suffix=".tmp", dir=parent)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            json.dump(payload, f, indent=2)
            f.write("\n")
        os.replace(tmp_path, target)
    except Exception:
        if os.path.exists(tmp_path):
            os.unlink(tmp_path)
        raise


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(
        description="Pass 3 AOT profile drift audit, workload discovery, and non-destructive refresh"
    )
    ap.add_argument("--vm", required=True, help="Path to native LLVM-IR Pharo VM binary")
    ap.add_argument(
        "--profile",
        default="src/llvmir/profiles/aot_core_profile.json",
        help="Path to Pass 3 AOT profile JSON",
    )
    ap.add_argument("--image", action="append", required=True, help="tag=path/to/Pharo.image")
    ap.add_argument("--workload", action="store_true", help="Also run LLVMIR_AOT_STATS=1 workload probe")
    ap.add_argument(
        "--discover",
        action="store_true",
        help="Run MessageTally on the workload to rank top AOT-eligible candidates (by self time) not yet in --profile",
    )
    ap.add_argument(
        "--check-pragmas",
        action="store_true",
        help="Audit <llvmAot>/<llvmAot:> pragma-annotated methods (bytecode, target, specializations, loop hints) against --profile",
    )
    ap.add_argument(
        "--min-pragma-match-rate",
        type=float,
        default=100.0,
        help="Minimum <llvmAot> pragma match percentage per image when --check-pragmas is set (default: 100.0; bypassed when --refresh is set; images with 0 pragma methods pass)",
    )
    ap.add_argument(
        "--target",
        choices=["all", "native", "wasm"],
        default="all",
        help="Target filter for <llvmAot:> pragma extraction/matching (default: all)",
    )
    ap.add_argument(
        "--min-match-rate",
        type=float,
        default=95.0,
        help="Minimum static curated match percentage per image in audit mode (default: 95.0; bypassed when --refresh is set)",
    )
    ap.add_argument(
        "--min-workload-matches",
        type=int,
        default=1,
        help="Minimum runtime AOT method matches when --workload is enabled (default: 1)",
    )
    ap.add_argument(
        "--refresh",
        action="store_true",
        help="Merge drifted/new curated (and with --check-pragmas, pragma) method variants non-destructively into --profile after auditing all images",
    )
    ap.add_argument(
        "--update-sources",
        action="store_true",
        help="With --refresh, also write back when only source/alias tags changed (default: only on new variants)",
    )
    ap.add_argument("--json-out", default=None, help="Optional JSON report output path")
    args = ap.parse_args(argv)

    image_specs: List[Tuple[str, str]] = []
    for spec in args.image:
        if "=" not in spec:
            print(f"ERROR: --image must be tag=path, got: {spec}", file=sys.stderr)
            return 2
        tag, img_path = spec.split("=", 1)
        if not os.path.exists(img_path):
            print(f"ERROR: image not found: {img_path}", file=sys.stderr)
            return 2
        image_specs.append((tag, img_path))
    audited_tags: Set[str] = {tag for tag, _ in image_specs}

    profile = load_profile(args.profile)
    existing_by_key: Dict[Tuple[int, Tuple[int, ...]], dict] = {}
    existing_order: List[Tuple[int, Tuple[int, ...]]] = []
    for m in profile.get("methods", []):
        k = method_key(m)
        if k not in existing_by_key:
            existing_by_key[k] = m
            existing_order.append(k)

    report: Dict[str, object] = {
        "profile": args.profile,
        "profile_method_count": len(existing_order),
        "images": {},
        "added_methods": [],
    }
    failed = False
    pending_added: Dict[Tuple[int, Tuple[int, ...]], dict] = {}
    pending_added_order: List[Tuple[int, Tuple[int, ...]]] = []
    audited_pragmas_by_image: List[Tuple[str, List[dict]]] = []
    all_pragma_by_key: Dict[Tuple[int, Tuple[int, ...]], List[Tuple[str, dict]]] = {}
    all_pragma_order: List[Tuple[int, Tuple[int, ...]]] = []
    refresh_pragma_keys: Set[Tuple[int, Tuple[int, ...]]] = set()
    pending_meta_sources: Dict[Tuple[int, Tuple[int, ...]], List[str]] = {}
    pending_meta_aliases: Dict[Tuple[int, Tuple[int, ...]], List[str]] = {}
    seen_profile_keys: Set[Tuple[int, Tuple[int, ...]]] = set()

    for tag, img_path in image_specs:
        try:
            extracted = extract_from_image(args.vm, img_path, tag, include_pragmas=False)
        except (subprocess.TimeoutExpired, RuntimeError) as exc:
            print(f"FAIL [{tag}]: extraction failed: {exc}", file=sys.stderr)
            report["images"][tag] = {"path": img_path, "error": str(exc)}
            failed = True
            continue

        matched = 0
        matched_keys: Set[Tuple[int, Tuple[int, ...]]] = set()
        drifted: List[dict] = []
        for it in extracted:
            k = method_key(it)
            if k in existing_by_key:
                matched += 1
                matched_keys.add(k)
                seen_profile_keys.add(k)
                if args.refresh:
                    e = existing_by_key[k]
                    if tag not in e.get("sources", []) and tag not in pending_meta_sources.get(k, []):
                        pending_meta_sources.setdefault(k, []).append(tag)
                    if it["name"] not in e.get("aliases", [e["name"]]) and it["name"] not in pending_meta_aliases.get(k, []):
                        pending_meta_aliases.setdefault(k, []).append(it["name"])
            else:
                drifted.append(
                    {
                        "name": it["name"],
                        "header_oop": it["header_oop"],
                        "bc_len": it["bc_len"],
                        "fnv1a_64": it["fnv1a_64"],
                    }
                )
                if args.refresh:
                    if k not in pending_added:
                        entry = dict(it)
                        entry["sources"] = [tag]
                        entry["aliases"] = [it["name"]]
                        entry.pop("source", None)
                        pending_added[k] = entry
                        pending_added_order.append(k)
                    else:
                        pe = pending_added[k]
                        if tag not in pe["sources"]:
                            pe["sources"].append(tag)
                        if it["name"] not in pe["aliases"]:
                            pe["aliases"].append(it["name"])

        total = len(extracted)
        rate = (100.0 * matched / total) if total > 0 else 0.0
        print(
            f"[{tag}] static curated AOT match: {matched}/{total} ({rate:.2f}%)"
            f" | unique_keys={len(matched_keys)} | drifted/new: {len(drifted)}"
        )
        for d in drifted[:15]:
            print(f"    drift: {d['name']} (bc_len={d['bc_len']}, fnv1a_64={d['fnv1a_64']})")
        if len(drifted) > 15:
            print(f"    ... and {len(drifted) - 15} more")

        img_report: Dict[str, object] = {
            "path": img_path,
            "extracted_count": total,
            "matched_count": matched,
            "unique_keys_matched": len(matched_keys),
            "match_rate_pct": round(rate, 2),
            "drifted": drifted,
        }

        if args.check_pragmas:
            pragma_skipped: List[dict] = []
            try:
                raw_pragmas = extract_from_image(
                    args.vm,
                    img_path,
                    tag,
                    include_curated=False,
                    include_pragmas=True,
                    target_filter=args.target,
                    skipped_out=pragma_skipped,
                )
            except (subprocess.TimeoutExpired, RuntimeError) as exc:
                print(f"FAIL [{tag}]: pragma extraction failed: {exc}", file=sys.stderr)
                img_report["pragmas"] = {"error": str(exc)}
                img_report["pragma_rejected"] = pragma_skipped
                failed = True
            else:
                pragma_entries = deduplicate_pragma_entries(raw_pragmas, tag)
                audited_pragmas_by_image.append((tag, pragma_entries))
                p_matched = 0
                p_drifted: List[dict] = []
                for pe in pragma_entries:
                    pk = method_key(pe)
                    if pk not in all_pragma_by_key:
                        all_pragma_by_key[pk] = []
                        all_pragma_order.append(pk)
                    all_pragma_by_key[pk].append((tag, pe))
                    have = existing_by_key.get(pk)
                    strict_img = (
                        args.target == "all"
                        and have is not None
                        and set(have.get("sources", [])).issubset({tag})
                    )
                    reasons = check_pragma_parity(
                        pe, have, target_filter=args.target, strict_exact=strict_img
                    )
                    if not reasons:
                        p_matched += 1
                        seen_profile_keys.add(pk)
                        if args.refresh and have is not None:
                            if tag not in have.get("sources", []) and tag not in pending_meta_sources.get(pk, []):
                                pending_meta_sources.setdefault(pk, []).append(tag)
                            for al in pe.get("aliases", [pe["name"]]):
                                if al not in have.get("aliases", [have["name"]]) and al not in pending_meta_aliases.get(pk, []):
                                    pending_meta_aliases.setdefault(pk, []).append(al)
                    else:
                        if have is not None:
                            seen_profile_keys.add(pk)
                        p_drifted.append(
                            {
                                "name": pe["name"],
                                "aliases": pe.get("aliases", [pe["name"]]),
                                "header_oop": pe["header_oop"],
                                "bc_len": pe["bc_len"],
                                "fnv1a_64": pe["fnv1a_64"],
                                "reasons": reasons,
                            }
                        )
                        if args.refresh:
                            refresh_pragma_keys.add(pk)

                p_total = len(pragma_entries) + len(pragma_skipped)
                if p_total == 0:
                    print(f"  [{tag}] pragma AOT match: 0/0 (no <llvmAot> methods)")
                    p_rate: Optional[float] = None
                else:
                    p_rate = 100.0 * p_matched / p_total
                    print(
                        f"  [{tag}] pragma AOT match: {p_matched}/{p_total} ({p_rate:.2f}%)"
                        f" | target={args.target} | drifted/new: {len(p_drifted)}"
                        f" | rejected: {len(pragma_skipped)}"
                    )
                    for d in p_drifted[:15]:
                        print(f"    pragma drift: {d['name']} ({'; '.join(d['reasons'])})")
                    if len(p_drifted) > 15:
                        print(f"    ... and {len(p_drifted) - 15} more")
                    for r in pragma_skipped:
                        print(f"    pragma rejected: {r['name']} ({r['reason']})")
                    if pragma_skipped:
                        print(
                            f"FAIL [{tag}]: {len(pragma_skipped)} <llvmAot> method(s) rejected during extraction",
                            file=sys.stderr,
                        )
                        failed = True
                    if not args.refresh and p_rate < args.min_pragma_match_rate:
                        print(
                            f"FAIL [{tag}]: pragma match rate {p_rate:.2f}% < min threshold {args.min_pragma_match_rate:.2f}%",
                            file=sys.stderr,
                        )
                        failed = True

                img_report["pragma_rejected"] = pragma_skipped
                img_report["pragmas"] = {
                    "target_filter": args.target,
                    "extracted_raw_count": len(raw_pragmas),
                    "unique_key_count": p_total,
                    "matched_count": p_matched,
                    "match_rate_pct": round(p_rate, 2) if p_rate is not None else None,
                    "drifted": p_drifted,
                    "rejected": pragma_skipped,
                }

        if args.workload:
            wl = run_aot_workload(args.vm, img_path)
            img_report["workload"] = wl
            st = wl["stats"]
            print(
                f"  [{tag}] runtime workload rc={wl['returncode']} timed_out={wl['timed_out']}"
                f" sum={wl['workload_sum']} (expected={EXPECTED_WORKLOAD_SUM})"
                f" | matches={st.get('matches', 0)} first_calls={st.get('first_calls', 0)}"
                f" osr={st.get('osr', 0)} prim_stay={st.get('prim_stay', 0)} invals={st.get('invals', 0)}"
            )
            if wl["timed_out"] or wl["returncode"] != 0 or wl["workload_sum"] != EXPECTED_WORKLOAD_SUM:
                print(
                    f"FAIL [{tag}]: workload failed (rc={wl['returncode']}, timed_out={wl['timed_out']},"
                    f" sum={wl['workload_sum']}, expected={EXPECTED_WORKLOAD_SUM})",
                    file=sys.stderr,
                )
                failed = True
            elif st.get("matches", 0) < args.min_workload_matches:
                print(
                    f"FAIL [{tag}]: runtime AOT matches {st.get('matches', 0)} < {args.min_workload_matches}",
                    file=sys.stderr,
                )
                failed = True

        if args.discover:
            disc = discover_hot_candidates(args.vm, img_path, existing_by_key)
            img_report["discovery"] = disc
            print(
                f"  [{tag}] MessageTally discovery (self time): in_profile={disc['in_profile_count']}"
                f" candidates={disc['candidate_count']} skipped={disc['skipped_count']}"
            )
            for c in disc["top_candidates"][:5]:
                print(f"    candidate: {c['name']} (self_tally={c['self_tally']}, bc_len={c['bc_len']})")
            if disc["timed_out"] or disc["returncode"] != 0:
                print(
                    f"FAIL [{tag}]: discovery failed (rc={disc['returncode']}, timed_out={disc['timed_out']})",
                    file=sys.stderr,
                )
                failed = True

        if total == 0:
            print(f"FAIL [{tag}]: extracted 0 curated methods", file=sys.stderr)
            failed = True
        elif not args.refresh and rate < args.min_match_rate:
            print(
                f"FAIL [{tag}]: match rate {rate:.2f}% < min threshold {args.min_match_rate:.2f}%",
                file=sys.stderr,
            )
            failed = True

        report["images"][tag] = img_report

    # Multi-image combined exact-parity check (M1): when all sources of a profile entry
    # are in audited_tags across multiple --image arguments, verify exact combined parity.
    combined_pragma_by_key: Dict[Tuple[int, Tuple[int, ...]], dict] = {}
    if args.check_pragmas and all_pragma_order:
        for pk in all_pragma_order:
            tmp_by: Dict[Tuple[str, Tuple[int, ...]], dict] = {}
            tmp_ord: List[Tuple[str, Tuple[int, ...]]] = []
            for ptag, pe in all_pragma_by_key[pk]:
                pe_copy = dict(pe)
                pe_copy["header_oop"] = normalize_header_oop_hex(pe_copy["header_oop"])
                _merge_entry(
                    tmp_by,
                    tmp_ord,
                    pe_copy,
                    pe_copy.get("sources", [ptag]),
                    pe_copy.get("aliases", [pe_copy["name"]]),
                    from_image=True,
                )
            combined_pragma_by_key[pk] = _finalize_entry(tmp_by[tmp_ord[0]])

        if len(image_specs) > 1 and args.target == "all":
            combined_drifted: List[dict] = []
            for pk in all_pragma_order:
                have = existing_by_key.get(pk)
                if have is None or not set(have.get("sources", [])).issubset(audited_tags):
                    continue
                combined_pe = combined_pragma_by_key[pk]
                c_reasons = check_pragma_parity(
                    combined_pe, have, target_filter=args.target, strict_exact=True
                )
                if c_reasons:
                    combined_drifted.append({"name": combined_pe["name"], "reasons": c_reasons})
                    if args.refresh:
                        refresh_pragma_keys.add(pk)
                    else:
                        print(
                            f"FAIL [combined]: pragma drift: {combined_pe['name']} ({'; '.join(c_reasons)})",
                            file=sys.stderr,
                        )
                        failed = True
            if combined_drifted:
                report["combined_pragma_drift"] = combined_drifted

    unreferenced = [existing_by_key[k]["name"] for k in existing_order if k not in seen_profile_keys]
    report["unreferenced_profile_entries"] = len(unreferenced)
    print(
        f"[summary] profile={len(existing_order)}/{MAX_AOT_TABLE} slots"
        f" | matched_across_images={len(seen_profile_keys)}"
        f" | unreferenced_in_audited_set={len(unreferenced)}"
    )

    has_meta_updates = bool(pending_meta_sources or pending_meta_aliases)
    if args.refresh:
        if failed:
            print("Skipping --refresh write because one or more checks failed.", file=sys.stderr)
        elif refresh_pragma_keys or pending_added_order or (args.update_sources and has_meta_updates):
            methods: List[dict] = []
            updated_pragma_names: List[str] = []

            # 1. Process existing entries: keep untouched entries verbatim (m3); only update
            #    entries with pragma drift or explicit --update-sources metadata changes.
            for idx, k in enumerate(existing_order):
                orig = existing_by_key[k]
                is_pragma_touched = k in refresh_pragma_keys
                is_meta_touched = args.update_sources and (
                    k in pending_meta_sources or k in pending_meta_aliases
                )
                if not is_pragma_touched and not is_meta_touched:
                    methods.append(orig)
                    continue

                if is_pragma_touched:
                    src_list = list(orig.get("sources", []))
                    alias_list = list(orig.get("aliases", [orig["name"]]))
                    if args.update_sources:
                        for t in pending_meta_sources.get(k, []):
                            if t not in src_list:
                                src_list.append(t)
                        for a in pending_meta_aliases.get(k, []):
                            if a not in alias_list:
                                alias_list.append(a)
                    all_sources_audited = (
                        args.target == "all" and set(src_list).issubset(audited_tags)
                    )
                    if all_sources_audited:
                        # M1: All sources of this entry are audited -> replace pragma hints/specs
                        # cleanly from the audited image(s) so narrowing/removals are repaired.
                        fresh = combined_pragma_by_key[k]
                        e_new = dict(orig)
                        for t in fresh.get("sources", []):
                            if t not in src_list:
                                src_list.append(t)
                        for a in fresh.get("aliases", []):
                            if a not in alias_list:
                                alias_list.append(a)
                        e_new["sources"] = src_list
                        e_new["aliases"] = alias_list
                        for fld in ("aot_target", "aot_unroll", "aot_vectorize", "specializations"):
                            if fld in fresh:
                                e_new[fld] = fresh[fld]
                            else:
                                e_new.pop(fld, None)
                        if "id" not in e_new:
                            e_new["id"] = sanitize_id(e_new["name"], idx)
                        methods.append(e_new)
                    else:
                        # Unaudited sources remain -> non-destructive merge with incoming pragmas.
                        tmp_by: Dict[Tuple[str, Tuple[int, ...]], dict] = {}
                        tmp_ord: List[Tuple[str, Tuple[int, ...]]] = []
                        e_copy = dict(orig)
                        e_copy["header_oop"] = normalize_header_oop_hex(e_copy["header_oop"])
                        _merge_entry(tmp_by, tmp_ord, e_copy, src_list, alias_list, from_image=True)
                        for ptag, pe in all_pragma_by_key.get(k, []):
                            pe_copy = dict(pe)
                            pe_copy["header_oop"] = normalize_header_oop_hex(pe_copy["header_oop"])
                            _merge_entry(
                                tmp_by,
                                tmp_ord,
                                pe_copy,
                                pe_copy.get("sources", [ptag]),
                                pe_copy.get("aliases", [pe_copy["name"]]),
                                from_image=True,
                            )
                        fe = _finalize_entry(tmp_by[tmp_ord[0]])
                        fe["id"] = orig.get("id") or sanitize_id(fe["name"], idx)
                        methods.append(fe)
                    if orig["name"] not in updated_pragma_names:
                        updated_pragma_names.append(orig["name"])
                else:
                    # Meta-only update (--update-sources)
                    e_new = dict(orig)
                    src_list = list(e_new.get("sources", []))
                    alias_list = list(e_new.get("aliases", [e_new["name"]]))
                    for t in pending_meta_sources.get(k, []):
                        if t not in src_list:
                            src_list.append(t)
                    for a in pending_meta_aliases.get(k, []):
                        if a not in alias_list:
                            alias_list.append(a)
                    e_new["sources"] = src_list
                    e_new["aliases"] = alias_list
                    if "id" not in e_new:
                        e_new["id"] = sanitize_id(e_new["name"], idx)
                    methods.append(e_new)

            # 2. Merge & append brand-new curated and/or pragma entries.
            new_by: Dict[Tuple[str, Tuple[int, ...]], dict] = {}
            new_ord: List[Tuple[str, Tuple[int, ...]]] = []
            for k in pending_added_order:
                pe = dict(pending_added[k])
                pe["header_oop"] = normalize_header_oop_hex(pe["header_oop"])
                _merge_entry(
                    new_by,
                    new_ord,
                    pe,
                    pe.get("sources", []),
                    pe.get("aliases", [pe["name"]]),
                    from_image=True,
                )
            for pk in all_pragma_order:
                if pk in existing_by_key or pk not in refresh_pragma_keys:
                    continue
                for ptag, pe in all_pragma_by_key[pk]:
                    pe_copy = dict(pe)
                    pe_copy["header_oop"] = normalize_header_oop_hex(pe_copy["header_oop"])
                    _merge_entry(
                        new_by,
                        new_ord,
                        pe_copy,
                        pe_copy.get("sources", [ptag]),
                        pe_copy.get("aliases", [pe_copy["name"]]),
                        from_image=True,
                    )

            added_names: List[str] = []
            for pk_str in new_ord:
                fe = _finalize_entry(new_by[pk_str])
                fe["id"] = sanitize_id(fe["name"], len(methods))
                methods.append(fe)
                added_names.append(fe["name"])

            native_count = sum(1 for m in methods if m.get("aot_target", "all") in ("all", "native"))
            wasm_count = sum(1 for m in methods if m.get("aot_target", "all") in ("all", "wasm"))
            if native_count > MAX_AOT_TABLE or wasm_count > MAX_AOT_TABLE:
                print(
                    f"ERROR: refreshed profile would exceed {MAX_AOT_TABLE}-method per-target cap"
                    f" (native={native_count}, wasm={wasm_count})",
                    file=sys.stderr,
                )
                failed = True

            # M3: Post-merge parity verification before writing!
            if not failed and args.check_pragmas:
                refreshed_by_key = {method_key(m): m for m in methods}
                for ptag, p_entries in audited_pragmas_by_image:
                    for pe in p_entries:
                        pk = method_key(pe)
                        have_new = refreshed_by_key.get(pk)
                        strict_post = (
                            args.target == "all"
                            and have_new is not None
                            and set(have_new.get("sources", [])).issubset({ptag})
                        )
                        post_reasons = check_pragma_parity(
                            pe, have_new, target_filter=args.target, strict_exact=strict_post
                        )
                        if post_reasons:
                            print(
                                f"FAIL [{ptag}] post-merge parity: {pe['name']} ({'; '.join(post_reasons)})",
                                file=sys.stderr,
                            )
                            failed = True
                if len(image_specs) > 1 and args.target == "all":
                    for pk in all_pragma_order:
                        have_new = refreshed_by_key.get(pk)
                        if have_new is None or not set(have_new.get("sources", [])).issubset(audited_tags):
                            continue
                        combined_pe = combined_pragma_by_key[pk]
                        post_reasons = check_pragma_parity(
                            combined_pe, have_new, target_filter=args.target, strict_exact=True
                        )
                        if post_reasons:
                            print(
                                f"FAIL [combined] post-merge parity: {combined_pe['name']} ({'; '.join(post_reasons)})",
                                file=sys.stderr,
                            )
                            failed = True
                if failed:
                    print(
                        "ERROR: refusing to write refreshed profile because post-merge pragma parity failed.",
                        file=sys.stderr,
                    )

            if not failed:
                profile["method_count"] = len(methods)
                profile["methods"] = methods
                atomic_write_json(args.profile, profile)
                report["added_methods"] = added_names
                if updated_pragma_names:
                    report["updated_pragma_methods"] = updated_pragma_names
                report["refreshed_method_count"] = len(methods)
                if updated_pragma_names or refresh_pragma_keys:
                    print(
                        f"Refreshed {args.profile}: +{len(added_names)} method variants,"
                        f" ~{len(updated_pragma_names)} updated pragma entries"
                        f" -> {len(methods)} total (native={native_count}, wasm={wasm_count})"
                    )
                else:
                    print(
                        f"Refreshed {args.profile}: +{len(added_names)} method variants -> {len(methods)} total"
                    )
        elif has_meta_updates:
            print(
                f"Profile {args.profile} already covers 100% of extracted bytecode variants"
                f" (source/alias metadata updates skipped; pass --update-sources to record them)."
            )
        else:
            print(f"Profile {args.profile} already covers 100% of extracted variants (no changes needed).")

    if args.json_out:
        atomic_write_json(args.json_out, report)

    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
