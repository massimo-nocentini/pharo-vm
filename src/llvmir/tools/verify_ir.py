#!/usr/bin/env python3
"""verify_ir.py - Build-time LLVM IR & Stencil Invariant Verifier for Pharo VM.

Zero-external-dependency Python 3 build-time safety gate checked automatically
by cmake/llvmir.cmake and cmake/Emscripten.cmake. Fails the build immediately
on any IR, calling-convention, tail-call, SJLJ/nounwind, heartbeat, RSB,
relocation, or AOT-soundness invariant violation.

Modes:
  --mode pass1-native   (--arch x86_64|aarch64) [--canonical canonical.ll]
  --mode pass1-wasm     [--canonical canonical.ll]
  --mode pass2-stencils (--arch x86_64|aarch64) [--header stencils.h] [--jit-inc jit_pass2.inc]
  --mode pass3-aot      (--target x86_64|aarch64|wasm64) [--canonical canonical.ll]
  --self-test           Run built-in positive & negative tests for every invariant
  --mutate-real         Mutate a real artifact in memory and prove checks fire
"""
import argparse
import os
import re
import subprocess
import sys
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Set, Tuple


# =========================================================================
# Comment stripping & lightweight streaming LLVM IR parser
# =========================================================================

def strip_ir_comment(line: str) -> str:
    """Strip `;` LLVM IR comments while preserving `;` inside double-quoted strings."""
    if ";" not in line:
        return line
    in_quote = False
    i = 0
    n = len(line)
    while i < n:
        ch = line[i]
        if ch == "\\" and in_quote:
            i += 2
            continue
        if ch == '"':
            in_quote = not in_quote
        elif ch == ";" and not in_quote:
            return line[:i]
        i += 1
    return line


def strip_quoted_strings(text: str) -> str:
    """Replace double-quoted string literals with empty quotes for safe token scanning."""
    if '"' not in text:
        return text
    out = []
    in_quote = False
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        if ch == "\\" and in_quote:
            i += 2
            continue
        if ch == '"':
            in_quote = not in_quote
            out.append('"')
        elif not in_quote:
            out.append(ch)
        i += 1
    return "".join(out)


def strip_c_comments(text: str) -> str:
    """Strip C /* ... */ and // ... comments while preserving string literals."""
    out = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        if ch == '"':
            out.append(ch)
            i += 1
            while i < n:
                c2 = text[i]
                out.append(c2)
                if c2 == "\\" and i + 1 < n:
                    out.append(text[i + 1])
                    i += 2
                    continue
                i += 1
                if c2 == '"':
                    break
            continue
        if ch == "/" and i + 1 < n and text[i + 1] == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
            continue
        if ch == "/" and i + 1 < n and text[i + 1] == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
            continue
        out.append(ch)
        i += 1
    return "".join(out)


@dataclass
class IRFunc:
    name: str
    header: str
    cc: str  # "ghccc", "preserve_nonecc", "ccc", "cc N", etc.
    attrs: Set[str] = field(default_factory=set)
    attr_groups: List[int] = field(default_factory=list)
    block_order: List[str] = field(default_factory=list)
    blocks: Dict[str, List[Tuple[int, str]]] = field(default_factory=dict)
    line_no: int = 0


@dataclass
class IRDecl:
    name: str
    line: str
    line_no: int
    cc: str = "ccc"
    attrs: Set[str] = field(default_factory=set)
    attr_groups: List[int] = field(default_factory=list)


@dataclass
class IRModule:
    datalayout: Optional[str] = None
    triple: Optional[str] = None
    attr_groups: Dict[int, Set[str]] = field(default_factory=dict)
    attr_group_lines: Dict[int, Tuple[int, str]] = field(default_factory=dict)
    decls: Dict[str, IRDecl] = field(default_factory=dict)
    funcs: Dict[str, IRFunc] = field(default_factory=dict)
    func_order: List[str] = field(default_factory=list)
    globals_raw: Dict[str, Tuple[int, str]] = field(default_factory=dict)
    stripped_lines: List[Tuple[int, str]] = field(default_factory=list)


DEFINE_RE = re.compile(r"^define\b.*?@([A-Za-z0-9_.$]+)\s*\(")
DECLARE_RE = re.compile(r"^declare\b.*?@([A-Za-z0-9_.$]+)\s*\(")
ATTR_GRP_DEF_RE = re.compile(r"^attributes\s+#(\d+)\s*=\s*\{(.*)\}")
ATTR_GRP_REF_RE = re.compile(r"(?<!\w)#(\d+)\b")
LABEL_RE = re.compile(r"^([A-Za-z0-9_.$]+):\s*$")
GLOBAL_START_RE = re.compile(r"^@([A-Za-z0-9_.$]+)\s*=")
DATALAYOUT_RE = re.compile(r'^target\s+datalayout\s*=\s*"([^"]*)"')
TRIPLE_RE = re.compile(r'^target\s+triple\s*=\s*"([^"]*)"')
NUMERIC_CC_RE = re.compile(r"\bcc\s+(\d+)\b")

NAMED_CCS = ("preserve_nonecc", "ghccc", "fastcc", "ccc", "coldcc", "tailcc", "swiftcc")
# LLVM numeric calling convention IDs: 10 = ghccc, 21 = preserve_nonecc (target-independent enum)
NUMERIC_CC_MAP = {"10": "ghccc"}


def _extract_cc_from_prefix(prefix: str) -> str:
    for cc in NAMED_CCS:
        if re.search(rf"\b{cc}\b", prefix):
            return cc
    nm = NUMERIC_CC_RE.search(prefix)
    if nm:
        return NUMERIC_CC_MAP.get(nm.group(1), f"cc {nm.group(1)}")
    return "ccc"


def _extract_cc(header: str) -> str:
    prefix = header.split("@", 1)[0]
    return _extract_cc_from_prefix(prefix)


def _extract_inline_attrs_and_groups(line: str) -> Tuple[Set[str], List[int]]:
    idx = line.rfind(")")
    tail = line[idx + 1:] if idx >= 0 else line
    tail_no_str = strip_quoted_strings(tail)
    groups = [int(m) for m in ATTR_GRP_REF_RE.findall(tail_no_str)]
    tokens = set(re.findall(r"\b[a-zA-Z_][a-zA-Z0-9_]*\b", tail_no_str))
    return tokens, groups


def parse_ir_text(text: str) -> IRModule:
    mod = IRModule()
    cur_fn: Optional[IRFunc] = None
    cur_blk: str = "entry"
    cur_global: Optional[Tuple[str, int, List[str], int]] = None

    for lineno, raw in enumerate(text.splitlines(), 1):
        clean = strip_ir_comment(raw).rstrip()
        mod.stripped_lines.append((lineno, clean))
        s = clean.strip()
        if not s:
            continue

        if cur_global is not None:
            gname, gline, glines, depth = cur_global
            glines.append(s)
            no_str = strip_quoted_strings(s)
            depth += no_str.count("[") - no_str.count("]")
            if depth <= 0:
                mod.globals_raw[gname] = (gline, "\n".join(glines))
                cur_global = None
            else:
                cur_global = (gname, gline, glines, depth)
            continue

        if cur_fn is None:
            if s.startswith("target datalayout"):
                m = DATALAYOUT_RE.match(s)
                if m:
                    mod.datalayout = m.group(1)
                continue
            if s.startswith("target triple"):
                m = TRIPLE_RE.match(s)
                if m:
                    mod.triple = m.group(1)
                continue
            if s.startswith("attributes "):
                m = ATTR_GRP_DEF_RE.match(s)
                if m:
                    gid = int(m.group(1))
                    body = strip_quoted_strings(m.group(2))
                    mod.attr_groups[gid] = set(re.findall(r"\b[a-zA-Z_][a-zA-Z0-9_]*\b", body))
                    mod.attr_group_lines[gid] = (lineno, s)
                continue
            if s.startswith("declare "):
                m = DECLARE_RE.match(s)
                if m:
                    name = m.group(1)
                    attrs, grps = _extract_inline_attrs_and_groups(s)
                    mod.decls[name] = IRDecl(
                        name=name, line=s, line_no=lineno, cc=_extract_cc(s), attrs=attrs, attr_groups=grps
                    )
                continue
            if s.startswith("define "):
                m = DEFINE_RE.match(s)
                if m:
                    name = m.group(1)
                    attrs, grps = _extract_inline_attrs_and_groups(s)
                    cur_fn = IRFunc(
                        name=name,
                        header=s,
                        cc=_extract_cc(s),
                        attrs=attrs,
                        attr_groups=grps,
                        block_order=["entry"],
                        blocks={"entry": []},
                        line_no=lineno,
                    )
                    cur_blk = "entry"
                    mod.funcs[name] = cur_fn
                    mod.func_order.append(name)
                continue
            if s.startswith("@"):
                m = GLOBAL_START_RE.match(s)
                if m:
                    gname = m.group(1)
                    no_str = strip_quoted_strings(s)
                    depth = no_str.count("[") - no_str.count("]")
                    if depth > 0:
                        cur_global = (gname, lineno, [s], depth)
                    else:
                        mod.globals_raw[gname] = (lineno, s)
                continue
        else:
            if s == "}":
                cur_fn = None
                continue
            lm = LABEL_RE.match(s)
            if lm:
                cur_blk = lm.group(1)
                if cur_blk not in cur_fn.blocks:
                    cur_fn.block_order.append(cur_blk)
                    cur_fn.blocks[cur_blk] = []
                continue
            cur_fn.blocks[cur_blk].append((lineno, re.sub(r",\s*!dbg\s+!\d+$", "", s)))

    return mod


def parse_canonical_header(path: str) -> Tuple[Optional[str], Optional[str]]:
    dl = None
    tr = None
    with open(path, "r", encoding="utf-8") as f:
        for raw in f:
            s = strip_ir_comment(raw).strip()
            if s.startswith("target datalayout"):
                m = DATALAYOUT_RE.match(s)
                if m:
                    dl = m.group(1)
            elif s.startswith("target triple"):
                m = TRIPLE_RE.match(s)
                if m:
                    tr = m.group(1)
            elif s.startswith("define "):
                break
    return dl, tr


def effective_attrs(mod: IRModule, attrs: Set[str], groups: List[int]) -> Set[str]:
    res = set(attrs)
    for g in groups:
        res.update(mod.attr_groups.get(g, ()))
    return res


# =========================================================================
# Shared checkers
# =========================================================================

def check_zero_nounwind(mod: IRModule, errors: List[str]) -> None:
    """Hard-fail on ANY nounwind attribute on functions, decls, call sites, or attribute groups."""
    for gid, toks in mod.attr_groups.items():
        if "nounwind" in toks:
            lineno, _ = mod.attr_group_lines[gid]
            errors.append(f"L{lineno}: forbidden `nounwind` in attribute group #{gid} (Emscripten SJLJ safety)")
    for name, decl in mod.decls.items():
        if "nounwind" in effective_attrs(mod, decl.attrs, decl.attr_groups):
            errors.append(f"L{decl.line_no}: forbidden `nounwind` on declaration @{name}")
    for fn in mod.funcs.values():
        if "nounwind" in effective_attrs(mod, fn.attrs, fn.attr_groups):
            errors.append(f"L{fn.line_no}: forbidden `nounwind` on function @{fn.name}")
    nw_re = re.compile(r"\bnounwind\b")
    for lineno, line in mod.stripped_lines:
        if "nounwind" in line:
            no_str = strip_quoted_strings(line)
            if nw_re.search(no_str):
                s = no_str.strip()
                if not (s.startswith("define ") or s.startswith("declare ") or s.startswith("attributes ")):
                    errors.append(f"L{lineno}: forbidden `nounwind` attribute in IR instruction: {s[:100]}")


def check_no_noreturn_on_runtime(mod: IRModule, errors: List[str]) -> None:
    for name, decl in mod.decls.items():
        if name.startswith("llvmir_rt_") or name == "llvmir_trampoline_run":
            if "noreturn" in effective_attrs(mod, decl.attrs, decl.attr_groups):
                errors.append(f"L{decl.line_no}: forbidden `noreturn` on @{name}")
    for name, fn in mod.funcs.items():
        if name == "llvmir_trampoline_run" or name.startswith("llvmir_thunk_") or name.startswith("llvmir_jit_thunk_"):
            if "noreturn" in effective_attrs(mod, fn.attrs, fn.attr_groups):
                errors.append(f"L{fn.line_no}: forbidden `noreturn` on @{name}")


HB_LOAD_RE = re.compile(r"^(%[A-Za-z0-9_.$]+)\s*=\s*load\s+i32,\s*ptr\s+@ioHeartbeatPollCountdown\b")
HB_STORE_RE = re.compile(r"^store\s+i32\s+(%[A-Za-z0-9_.$]+),\s*ptr\s+@ioHeartbeatPollCountdown\b")
SUB_I32_RE = re.compile(r"^(%[A-Za-z0-9_.$]+)\s*=\s*sub\b(.*?)\bi32\s+(%[A-Za-z0-9_.$]+),\s*([0-9-]+)")
ADD_I32_RE = re.compile(r"^(%[A-Za-z0-9_.$]+)\s*=\s*add\b(.*?)\bi32\s+(%[A-Za-z0-9_.$]+),\s*([0-9-]+)")
ICMP_ZERO_RE = re.compile(r"^%[A-Za-z0-9_.$]+\s*=\s*icmp\s+(slt|sle)\s+i32\s+(%[A-Za-z0-9_.$]+),\s*0\b")


def check_heartbeat_ir(
    mod: IRModule, expect_present: bool, errors: List[str], stats: Dict[str, int]
) -> Set[str]:
    """Verify @ioHeartbeatPollCountdown invariant and return set of block names containing valid loads.
    - Native (expect_present=False): 0 references in IR (and hard-fail on any `sub nsw`).
    - Wasm   (expect_present=True):  >= 1 load sites, EVERY reference to @ioHeartbeatPollCountdown
      is either the expected non-volatile `load i32` or the matching `store i32 %sub, ...`,
      and EVERY load feeds ONLY wrapping `sub i32 %v, K` (K >= 1, NO nsw/nuw, NO `add ... -K`),
      whose result is stored back and tested with `icmp slt/sle i32 ..., 0`.
    """
    ref_sites = 0
    load_sites = 0
    valid_load_blocks: Set[str] = set()

    for fn in mod.funcs.values():
        all_insns: List[Tuple[str, int, str]] = [
            (blk, ln, ins) for blk in fn.block_order for ln, ins in fn.blocks[blk]
        ]
        matched_store_lines: Set[int] = set()
        load_lines: Set[int] = set()

        for idx, (blk, lineno, ins) in enumerate(all_insns):
            if "@ioHeartbeatPollCountdown" in ins:
                ref_sites += 1
            lm = HB_LOAD_RE.match(ins)
            if not lm:
                continue
            load_sites += 1
            load_lines.add(lineno)
            v = lm.group(1)
            v_re = re.compile(rf"(?<![A-Za-z0-9_.$]){re.escape(v)}(?![A-Za-z0-9_.$])")
            uses = [(ln2, ins2) for _, ln2, ins2 in all_insns[idx + 1:] if v_re.search(ins2)]
            if not uses:
                errors.append(f"L{lineno} (@{fn.name}): load {v} from @ioHeartbeatPollCountdown has no uses")
                continue
            sub_vars: List[Tuple[int, str]] = []
            for ln2, ins2 in uses:
                sm = SUB_I32_RE.match(ins2)
                if sm and sm.group(3) == v and sm.group(4).isdigit() and int(sm.group(4)) >= 1:
                    flags = sm.group(2).strip()
                    if "nsw" in flags or "nuw" in flags:
                        errors.append(
                            f"L{ln2} (@{fn.name}): forbidden `{flags}` on @ioHeartbeatPollCountdown decrement: {ins2}"
                        )
                    sub_vars.append((ln2, sm.group(1)))
                else:
                    am = ADD_I32_RE.match(ins2)
                    if am and am.group(3) == v and am.group(4).startswith("-"):
                        errors.append(
                            f"L{ln2} (@{fn.name}): @ioHeartbeatPollCountdown uses `add ... {am.group(4)}` instead of wrapping `sub i32 %v, K`: {ins2}"
                        )
                    else:
                        errors.append(
                            f"L{ln2} (@{fn.name}): unexpected use of @ioHeartbeatPollCountdown load {v}: {ins2}"
                        )
            if len(sub_vars) != 1:
                errors.append(
                    f"L{lineno} (@{fn.name}): @ioHeartbeatPollCountdown load {v} expected 1 wrapping `sub i32 {v}, K`, found {len(sub_vars)}"
                )
                continue
            sub_ln, sv = sub_vars[0]
            sv_re = re.compile(rf"(?<![A-Za-z0-9_.$]){re.escape(sv)}(?![A-Za-z0-9_.$])")
            sv_uses = [
                (ln3, ins3)
                for _, ln3, ins3 in all_insns[idx + 1:]
                if sv_re.search(ins3) and not ins3.startswith(sv + " =")
            ]
            store_lns = [ln3 for ln3, u in sv_uses if HB_STORE_RE.match(u) and HB_STORE_RE.match(u).group(1) == sv]
            has_cmp = any((ICMP_ZERO_RE.match(u) and ICMP_ZERO_RE.match(u).group(2) == sv) for _, u in sv_uses)
            if not store_lns:
                errors.append(
                    f"L{sub_ln} (@{fn.name}): decremented heartbeat {sv} is never stored back to @ioHeartbeatPollCountdown"
                )
            else:
                matched_store_lines.update(store_lns)
            if not has_cmp:
                errors.append(
                    f"L{sub_ln} (@{fn.name}): decremented heartbeat {sv} is never compared via `icmp slt/sle i32 {sv}, 0`"
                )
            if store_lns and has_cmp:
                valid_load_blocks.add(blk)

        # Every @ioHeartbeatPollCountdown instruction in this function must be classified!
        if expect_present:
            for blk, lineno, ins in all_insns:
                if "@ioHeartbeatPollCountdown" in ins and lineno not in load_lines and lineno not in matched_store_lines:
                    errors.append(
                        f"L{lineno} (@{fn.name}): unclassified @ioHeartbeatPollCountdown access (expected load or matching decrement store): {ins}"
                    )

    stats["heartbeat_refs"] = ref_sites
    stats["heartbeat_loads"] = load_sites
    if expect_present:
        if load_sites == 0:
            errors.append("Expected >= 1 @ioHeartbeatPollCountdown decrement site in Wasm IR, found 0")
    else:
        if ref_sites > 0:
            errors.append(f"Expected 0 @ioHeartbeatPollCountdown references in native IR, found {ref_sites}")
    return valid_load_blocks


def check_datalayout_and_triple(
    mod: IRModule,
    expected_triple_substrings: Tuple[str, ...],
    canonical_path: Optional[str],
    errors: List[str],
    match_canonical_only_if_triple_matches: bool = False,
) -> None:
    if not mod.datalayout:
        errors.append("Missing `target datalayout` declaration")
    if not mod.triple:
        errors.append("Missing `target triple` declaration")
    elif not any(sub in mod.triple.lower() for sub in expected_triple_substrings):
        errors.append(
            f"Unexpected target triple '{mod.triple}' (expected one of {expected_triple_substrings})"
        )

    if canonical_path:
        can_dl, can_tr = parse_canonical_header(canonical_path)
        if not can_dl:
            errors.append(f"Canonical IR '{canonical_path}' is missing `target datalayout`")
        elif mod.datalayout:
            if match_canonical_only_if_triple_matches and can_tr and mod.triple:
                same_family = any(
                    (s in can_tr.lower() and s in mod.triple.lower())
                    for s in ("wasm64", "x86_64", "aarch64", "arm64")
                )
                if same_family and mod.datalayout != can_dl:
                    errors.append(
                        f"Datalayout drift vs canonical.ll:\n  actual:    {mod.datalayout}\n  canonical: {can_dl}"
                    )
            elif mod.datalayout != can_dl:
                errors.append(
                    f"Datalayout mismatch vs canonical.ll:\n  actual:    {mod.datalayout}\n  canonical: {can_dl}"
                )


# =========================================================================
# Mode 1: pass1-native
# =========================================================================

CALL_INSN_RE = re.compile(
    r"^(?:(%[A-Za-z0-9_.$]+)\s*=\s*)?(musttail\s+|tail\s+|notail\s+)?call\b(.*)$"
)
CALL_TARGET_RE = re.compile(r"([@%][A-Za-z0-9_.$]+)\s*\(")
RET_VAL_RE = re.compile(r"^ret\s+\S+\s+(%[A-Za-z0-9_.$]+)$")

# Explicit allowlist of legitimate non-handler-CC indirect calls inside handler-CC functions
ALLOWED_NON_HANDLER_INDIRECT_CALLS: Set[Tuple[str, str]] = {
    ("llvmir_aot_exec_e0_impl", "%aot_fn"),
    ("llvmir_aot_exec_e0", "%aot_fn"),
}

OFF_JIT_OUTENT_BYTES = 328
JIT_OUTENT_GEP_RE = re.compile(
    rf"^(%[A-Za-z0-9_.$]+)\s*=\s*getelementptr\s+inbounds\s+i8,\s*ptr\s+%vm,\s*i64\s+{OFF_JIT_OUTENT_BYTES}\b"
)
JIT_OUTENT_LOAD_RE = re.compile(r"^%[A-Za-z0-9_.$]+\s*=\s*load\s+ptr,\s*ptr\s+(%[A-Za-z0-9_.$]+)\b")
JIT_OUTENT_CLEAR_RE = re.compile(r"^store\s+ptr\s+null,\s*ptr\s+(%[A-Za-z0-9_.$]+)\b")

REQUIRED_JIT_OUTENT_THUNKS: Tuple[str, ...] = (
    "llvmir_jit_thunk_compile",
    "llvmir_jit_thunk_compile_block",
    "llvmir_jit_prim_fallback_slow_dispatch",
    "llvmir_thunk_arith_mixed_s0",
    "llvmir_thunk_call_prim",
)


def verify_prepare_interp_exta(prep_text: str, errors: List[str]) -> None:
    """Verify LLVMInterpPreparer keeps extABytecode (op 224) looping to llvmirGenericExt inside
    interpretGeneric so op 224 + op 249 (bc_push_full_closure) always execute atomically
    together before returning to Pass 1 (ensuring Pass 1 never enters op 249 with extA != 0)."""
    uncommented_lines: List[str] = []
    for raw in prep_text.splitlines():
        s = raw.lstrip()
        if s.startswith("#") and not s.startswith("#("):
            continue
        uncommented_lines.append(raw)
    active = "\n".join(uncommented_lines)
    if not re.search(r"""(?:\(|#\(\s*)\s*["']extABytecode["']\s*,?\s*["']case 225:["']\s*\)""", active):
        errors.append(
            'LLVMInterpPreparer missing `("extABytecode", "case 225:")` rewrite guard (op 224 extA + op 249 pushFullClosure atomicity)'
        )
    if "llvmirGenericExt:" not in active or "goto llvmirGenericExt;" not in active:
        errors.append(
            "LLVMInterpPreparer missing `llvmirGenericExt:` / `goto llvmirGenericExt;` loop so extA (224) never leaks into Pass 1 op 249"
        )


def _check_prepare_interp_file_if_present(
    canonical_path: Optional[str],
    errors: List[str],
    repo_root: Optional[str] = None,
    stderr_stream=None,
) -> None:
    if not canonical_path:
        return
    if repo_root is None:
        repo_root = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", ".."))
    if stderr_stream is None:
        stderr_stream = sys.stderr
    rel_prep = os.path.join("src", "LLVM-VMBackend", "LLVMInterpPreparer.class.st")
    candidates: List[str] = []
    env_llvm_st = os.environ.get("LLVMIR_LLVM_ST_DIR")
    if env_llvm_st:
        candidates.append(os.path.join(env_llvm_st, rel_prep))
    candidates.append(os.path.join(repo_root, "plugins", "LLVMOrcPlugin", "llvm.st", rel_prep))
    candidates.append(os.path.normpath(os.path.join(repo_root, "..", "llvm.st", rel_prep)))

    prep_path = next((cand for cand in candidates if os.path.isfile(cand)), None)
    if prep_path is not None:
        with open(prep_path, "r", encoding="utf-8") as pf:
            verify_prepare_interp_exta(pf.read(), errors)
    else:
        print(
            "verify_ir WARNING: LLVMInterpPreparer.class.st not found in "
            + ", ".join(candidates)
            + "; skipping extA preparer source check",
            file=stderr_stream,
        )
    # Also verify canonical.ll defines @bc_push_full_closure without inline extA consumption
    if os.path.isfile(canonical_path):
        with open(canonical_path, "r", encoding="utf-8") as cf:
            canon_txt = cf.read()
        if "@bc_push_full_closure(" not in canon_txt:
            errors.append(f"Canonical IR '{canonical_path}' is missing `@bc_push_full_closure` definition")


def verify_pass1_native(
    mod: IRModule, arch: str, canonical_path: Optional[str]
) -> Tuple[List[str], Dict[str, int]]:
    errors: List[str] = []
    stats: Dict[str, int] = {}

    expected_cc = "ghccc" if arch == "x86_64" else "preserve_nonecc"
    other_cc = "preserve_nonecc" if arch == "x86_64" else "ghccc"
    triple_subs = ("x86_64",) if arch == "x86_64" else ("aarch64", "arm64")

    check_datalayout_and_triple(
        mod, triple_subs, canonical_path, errors, match_canonical_only_if_triple_matches=True
    )
    check_no_noreturn_on_runtime(mod, errors)
    check_heartbeat_ir(mod, expect_present=False, errors=errors, stats=stats)
    _check_prepare_interp_file_if_present(canonical_path, errors)

    # Check zero setjmp / longjmp / returns_twice anywhere in IR
    for name, decl in mod.decls.items():
        if name in ("setjmp", "_setjmp", "sigsetjmp", "longjmp", "_longjmp", "siglongjmp"):
            errors.append(f"L{decl.line_no}: forbidden direct `{name}` declaration in Pass 1 IR")
        if "returns_twice" in effective_attrs(mod, decl.attrs, decl.attr_groups):
            errors.append(f"L{decl.line_no}: forbidden `returns_twice` attribute on @{name}")
    for fn in mod.funcs.values():
        if "returns_twice" in effective_attrs(mod, fn.attrs, fn.attr_groups):
            errors.append(f"L{fn.line_no}: forbidden `returns_twice` attribute on @{fn.name}")

    # Build symbol -> calling convention map for all defined & declared functions
    sym_cc: Dict[str, str] = {}
    for name, decl in mod.decls.items():
        sym_cc[name] = decl.cc
    for name, fn in mod.funcs.items():
        sym_cc[name] = fn.cc

    vm_h_count = 0
    handler_cc_fns = 0
    musttail_calls = 0
    alloca_violations = 0

    for fn in mod.funcs.values():
        if fn.name.startswith("vm_h_224_"):
            errors.append(
                f"L{fn.line_no}: forbidden inline Pass 1 handler @{fn.name} for opcode 224 (extA); 224 must route to interpretGeneric so op 249 (bc_push_full_closure) never runs with extA != 0"
            )
        if fn.name.startswith("vm_h_"):
            vm_h_count += 1
            if fn.cc != expected_cc:
                errors.append(
                    f"L{fn.line_no}: handler @{fn.name} uses `{fn.cc}`, expected `{expected_cc}` for {arch}"
                )
        if fn.name == "llvmir_trampoline_run" and fn.cc != "ccc":
            errors.append(
                f"L{fn.line_no}: @llvmir_trampoline_run must use C calling convention, got `{fn.cc}`"
            )
        if fn.cc == other_cc:
            errors.append(
                f"L{fn.line_no}: @{fn.name} uses wrong-arch calling convention `{other_cc}` (expected `{expected_cc}`)"
            )

        is_handler_cc = fn.cc == expected_cc
        if is_handler_cc:
            handler_cc_fns += 1

        for blk in fn.block_order:
            insns = fn.blocks[blk]
            for i, (lineno, ins) in enumerate(insns):
                if is_handler_cc and re.match(r"^%[A-Za-z0-9_.$]+\s*=\s*alloca\b", ins):
                    alloca_violations += 1
                    errors.append(
                        f"L{lineno} (@{fn.name}): forbidden `alloca` inside `{expected_cc}` musttail function"
                    )

                cm = CALL_INSN_RE.match(ins)
                if not cm:
                    continue
                res_var = cm.group(1)
                tail_kw = (cm.group(2) or "").strip()
                rest = cm.group(3)
                if re.search(r"\basm\b", rest):
                    continue

                tm = CALL_TARGET_RE.search(rest)
                target = tm.group(1) if tm else ""
                call_prefix = rest[:tm.start()] if tm else rest
                call_cc = _extract_cc_from_prefix(call_prefix)

                if call_cc == other_cc:
                    errors.append(
                        f"L{lineno} (@{fn.name}): call uses wrong-arch calling convention `{other_cc}`: {ins}"
                    )

                # Direct call: call-site CC must match callee's defined/declared CC (UB at -O3 otherwise!)
                if target.startswith("@"):
                    callee = target[1:]
                    if callee in sym_cc and not callee.startswith("llvm."):
                        if call_cc != sym_cc[callee]:
                            errors.append(
                                f"L{lineno} (@{fn.name}): call-site CC `{call_cc}` mismatches callee @{callee} CC `{sym_cc[callee]}`: {ins}"
                            )
                    if callee.startswith("vm_h_") and tail_kw != "musttail":
                        errors.append(
                            f"L{lineno} (@{fn.name}): non-musttail call to handler {target}: {ins}"
                        )
                elif target.startswith("%") and is_handler_cc and call_cc != expected_cc:
                    # Indirect call in a handler-CC function WITHOUT handler CC must be explicitly allowlisted
                    if (fn.name, target) not in ALLOWED_NON_HANDLER_INDIRECT_CALLS:
                        errors.append(
                            f"L{lineno} (@{fn.name}): indirect call to {target} in `{expected_cc}` function lacks `{expected_cc}`/musttail (and is not allowlisted): {ins}"
                        )

                if call_cc == expected_cc:
                    if is_handler_cc:
                        if tail_kw != "musttail":
                            errors.append(
                                f"L{lineno} (@{fn.name}): `{expected_cc}` call inside `{expected_cc}` function must be `musttail` (got `{tail_kw or 'call'}`): {ins}"
                            )
                        else:
                            musttail_calls += 1
                            if i + 1 >= len(insns):
                                errors.append(
                                    f"L{lineno} (@{fn.name}): `musttail` call not followed by `ret`: {ins}"
                                )
                            else:
                                nxt_ln, nxt_ins = insns[i + 1]
                                rm = RET_VAL_RE.match(nxt_ins)
                                if not rm or (res_var and rm.group(1) != res_var):
                                    errors.append(
                                        f"L{nxt_ln} (@{fn.name}): `musttail` call result {res_var} must be immediately returned (got: {nxt_ins})"
                                    )
                    else:
                        if not (fn.name == "llvmir_trampoline_run" and target == "@llvmir_enter_s0"):
                            errors.append(
                                f"L{lineno} (@{fn.name}): unexpected `{expected_cc}` call from C-CC function to {target}: {ins}"
                            )

    if vm_h_count == 0:
        errors.append("Expected > 0 `vm_h_*` handlers in Pass 1 native IR, found 0")
    if "llvmir_trampoline_run" not in mod.funcs:
        errors.append("Missing `@llvmir_trampoline_run` definition in Pass 1 native IR")
    if musttail_calls == 0:
        errors.append(f"Expected > 0 `musttail call {expected_cc}` dispatch calls, found 0")

    # Verify @vm_dispatch_s0 and @vm_dispatch_s1 tables (256 entries each, defined with expected_cc,
    # and cross-checked by opcode index + TOS suffix!)
    for tos_k, tbl_name in ((0, "vm_dispatch_s0"), (1, "vm_dispatch_s1")):
        if tbl_name not in mod.globals_raw:
            errors.append(f"Missing dispatch table @{tbl_name}")
            continue
        gline, gtxt = mod.globals_raw[tbl_name]
        bm = re.search(r"\[\s*256\s*x\s*ptr\s*\]\s*\[(.*)\]", gtxt, re.S)
        if not bm:
            errors.append(f"L{gline}: malformed dispatch table @{tbl_name}")
            continue
        entries = [e.strip() for e in bm.group(1).split(",") if e.strip()]
        if len(entries) != 256:
            errors.append(f"L{gline}: @{tbl_name} has {len(entries)} entries, expected exactly 256")
        for idx, ent in enumerate(entries):
            if "null" in ent:
                errors.append(f"L{gline}: @{tbl_name}[{idx}] is null")
                continue
            em = re.search(r"@([A-Za-z0-9_.$]+)", ent)
            if not em:
                errors.append(f"L{gline}: @{tbl_name}[{idx}] has no function symbol: {ent}")
                continue
            sym = em.group(1)
            if sym not in mod.funcs:
                errors.append(f"L{gline}: @{tbl_name}[{idx}] references undefined/declare-only @{sym}")
            elif mod.funcs[sym].cc != expected_cc:
                errors.append(
                    f"L{gline}: @{tbl_name}[{idx}] references @{sym} with CC `{mod.funcs[sym].cc}`, expected `{expected_cc}`"
                )
            # C4 guard: opcode 224 (extA) MUST stay unmapped to @llvmir_thunk_generic_s{0,1}*
            # so Pass 1 never enters op 249 (bc_push_full_closure) inline with extA != 0!
            if idx == 224 and not (sym.startswith("llvmir_thunk_generic_") and f"_s{tos_k}" in sym):
                errors.append(
                    f"L{gline}: @{tbl_name}[224] (extA) must route to @llvmir_thunk_generic_s{tos_k}* so Pass 1 never enters op 249 (bc_push_full_closure) with extA != 0, got @{sym}"
                )
            if idx == 249 and sym.startswith("vm_h_") and "bc_push_full_closure" not in sym:
                errors.append(
                    f"L{gline}: @{tbl_name}[249] expected @vm_h_249_bc_push_full_closure_s{tos_k}, got @{sym}"
                )
            # Name cross-check: either generic fallback for this TOS state or opcode-matching vm_h_{idx}_*_s{tos_k}
            if sym.startswith("vm_h_"):
                if not sym.endswith(f"_s{tos_k}"):
                    errors.append(
                        f"L{gline}: @{tbl_name}[{idx}] handler @{sym} has wrong TOS suffix (expected `_s{tos_k}`)"
                    )
                om = re.match(r"^vm_h_(\d+)_", sym)
                if om and int(om.group(1)) != idx:
                    errors.append(
                        f"L{gline}: @{tbl_name}[{idx}] points to wrong opcode handler @{sym} (opcode {om.group(1)})"
                    )
            elif sym.startswith("llvmir_thunk_generic_"):
                if f"_s{tos_k}" not in sym:
                    errors.append(
                        f"L{gline}: @{tbl_name}[{idx}] generic thunk @{sym} has wrong TOS state (expected `_s{tos_k}`)"
                    )

    # C4 Hybrid JIT / Pass 2 stale jitOutEntry (offset 328) clearing checks in Pass 1 IR
    has_jit_pass1 = (
        "llvmir_jit_thunk_compile" in mod.funcs or "llvmir_jit_thunk_compile_impl" in mod.funcs
    )
    if has_jit_pass1:
        # 1. Every required JIT thunk must exist and load+clear st->jitOutEntry (offset 328)
        for base_name in REQUIRED_JIT_OUTENT_THUNKS:
            tfn = mod.funcs.get(base_name + "_impl") or mod.funcs.get(base_name)
            if tfn is None:
                errors.append(f"Pass 1 (--jit) missing required thunk `@{base_name}`")
                continue
            has_je_gep = any(
                JIT_OUTENT_GEP_RE.match(ins)
                for b in tfn.block_order
                for _, ins in tfn.blocks[b]
            )
            if not has_je_gep:
                errors.append(
                    f"L{tfn.line_no} (@{tfn.name}): missing `st->jitOutEntry` (offset {OFF_JIT_OUTENT_BYTES}) access/clear"
                )

        # 2. Across ALL Pass 1 functions, every GEP to offset 328 that is loaded must also be cleared to null
        for fn in mod.funcs.values():
            je_ptrs: Set[str] = set()
            je_loaded: Set[str] = set()
            je_cleared: Set[str] = set()
            for b in fn.block_order:
                for _, ins in fn.blocks[b]:
                    gm = JIT_OUTENT_GEP_RE.match(ins)
                    if gm:
                        je_ptrs.add(gm.group(1))
                        continue
                    lm = JIT_OUTENT_LOAD_RE.match(ins)
                    if lm and lm.group(1) in je_ptrs:
                        je_loaded.add(lm.group(1))
                        continue
                    cm = JIT_OUTENT_CLEAR_RE.match(ins)
                    if cm and cm.group(1) in je_ptrs:
                        je_cleared.add(cm.group(1))
            uncleared = sorted(je_loaded - je_cleared)
            if uncleared:
                errors.append(
                    f"L{fn.line_no} (@{fn.name}): loads st->jitOutEntry (offset {OFF_JIT_OUTENT_BYTES}) via {', '.join(uncleared)} without clearing `store ptr null`"
                )

        # 3. Hybrid JIT+AOT: @llvmir_aot_exec_e0(_impl) entry block must clear st->jitOutEntry before calling %aot_fn
        e0_fn = mod.funcs.get("llvmir_aot_exec_e0_impl") or mod.funcs.get("llvmir_aot_exec_e0")
        if e0_fn is not None:
            entry_insns = [ins for _, ins in e0_fn.blocks.get("entry", [])]
            e0_ptrs: Set[str] = set()
            cleared_before_aot_call = False
            for ins in entry_insns:
                if "%aot_fn(" in ins:
                    break
                gm = JIT_OUTENT_GEP_RE.match(ins)
                if gm:
                    e0_ptrs.add(gm.group(1))
                    continue
                cm = JIT_OUTENT_CLEAR_RE.match(ins)
                if cm and cm.group(1) in e0_ptrs:
                    cleared_before_aot_call = True
            if not cleared_before_aot_call:
                errors.append(
                    f"L{e0_fn.line_no} (@{e0_fn.name}): entry block must clear st->jitOutEntry (offset {OFF_JIT_OUTENT_BYTES}) to null before calling %aot_fn"
                )

        # 4. Mode-5 PIC-miss inline-asm wrapper must clear st->jitOutEntry (offset 328)
        mod_asm = "\n".join(line for _, line in mod.stripped_lines if line.lstrip().startswith("module asm"))
        expected_asm_clear = (
            f"movq $0, {OFF_JIT_OUTENT_BYTES}(%r13)"
            if arch == "x86_64"
            else f"str xzr, [x20, #{OFF_JIT_OUTENT_BYTES}]"
        )
        if expected_asm_clear not in mod_asm:
            errors.append(
                f"Pass 1 (--jit, {arch}) module asm missing mode-5 st->jitOutEntry clear `{expected_asm_clear}`"
            )

    stats.update({
        "vm_h_handlers": vm_h_count,
        "handler_cc_fns": handler_cc_fns,
        "musttail_calls": musttail_calls,
        "allocas_in_handlers": alloca_violations,
    })
    return errors, stats


# =========================================================================
# Mode 2: pass1-wasm
# =========================================================================

SWITCH_START_RE = re.compile(r"^switch\s+i32\s+%[A-Za-z0-9_.$]+,\s*label\s+%([A-Za-z0-9_.$]+)\s*\[")
SWITCH_CASE_RE = re.compile(r"^i32\s+(\d+),\s*label\s+%([A-Za-z0-9_.$]+)$")


def verify_pass1_wasm(
    mod: IRModule, canonical_path: Optional[str], strict_hb_sites: bool = True
) -> Tuple[List[str], Dict[str, int]]:
    errors: List[str] = []
    stats: Dict[str, int] = {}

    check_datalayout_and_triple(
        mod,
        ("wasm64-unknown-emscripten",),
        canonical_path,
        errors,
        match_canonical_only_if_triple_matches=True,
    )
    check_zero_nounwind(mod, errors)
    check_no_noreturn_on_runtime(mod, errors)
    hb_blocks = check_heartbeat_ir(mod, expect_present=True, errors=errors, stats=stats)
    _check_prepare_interp_file_if_present(canonical_path, errors)

    if strict_hb_sites:
        # Must cover BOTH TOS=0 and TOS=1 back-jump handlers (op225) plus method & closure activations
        has_s0_bj = any("op225_s0" in b for b in hb_blocks)
        has_s1_bj = any("op225_s1" in b for b in hb_blocks)
        if not (has_s0_bj and has_s1_bj) and len(hb_blocks) < 4:
            errors.append(
                f"Pass 1 Wasm heartbeat missing expected coverage (need TOS=0 & TOS=1 back-jumps + activations; found blocks: {sorted(hb_blocks)})"
            )

    if "llvmir_trampoline_run" not in mod.funcs:
        errors.append("Missing `@llvmir_trampoline_run` in Pass 1 Wasm IR")
        return errors, stats

    fn = mod.funcs["llvmir_trampoline_run"]
    if "dispatch" not in fn.blocks:
        errors.append(f"L{fn.line_no}: missing `dispatch:` block in @llvmir_trampoline_run")
        return errors, stats

    disp_insns = fn.blocks["dispatch"]
    in_sw = False
    default_lbl = None
    cases: Dict[int, str] = {}
    for lineno, ins in disp_insns:
        if not in_sw:
            sm = SWITCH_START_RE.match(ins)
            if sm:
                in_sw = True
                default_lbl = sm.group(1)
        else:
            if ins == "]":
                in_sw = False
                break
            cm = SWITCH_CASE_RE.match(ins)
            if cm:
                cid = int(cm.group(1))
                clbl = cm.group(2)
                if cid in cases:
                    errors.append(f"L{lineno}: duplicate dispatch switch case {cid}")
                cases[cid] = clbl
            else:
                errors.append(f"L{lineno}: malformed switch case line: {ins}")

    if default_lbl is None:
        errors.append("Missing `switch` instruction in `dispatch:` block of @llvmir_trampoline_run")
    else:
        if default_lbl not in fn.blocks:
            errors.append(f"Dispatch switch default label `%{default_lbl}` not defined in @llvmir_trampoline_run")
        s0_cases = {c for c in cases if 0 <= c < 256}
        s1_cases = {c - 256 for c in cases if 256 <= c < 512}
        if not s0_cases or not s1_cases:
            errors.append(
                f"Dispatch switch must cover both TOS=0 and TOS=1 states (got s0={len(s0_cases)}, s1={len(s1_cases)})"
            )
        if s0_cases != s1_cases:
            errors.append(
                f"Dispatch switch TOS=0 and TOS=1 opcode sets differ (symdiff={sorted(s0_cases ^ s1_cases)[:10]})"
            )
        if canonical_path is not None and (
            len(cases) != 468 or len(s0_cases) != 234 or len(s1_cases) != 234
        ):
            errors.append(
                f"Pass 1 Wasm dispatch switch must cover all 468 opcode*TOS cases (234 s0 + 234 s1) when --canonical is provided, got {len(cases)} (s0={len(s0_cases)}, s1={len(s1_cases)})"
            )
        if 224 in s0_cases or 224 in s1_cases:
            errors.append(
                "Pass 1 Wasm dispatch switch must not map opcode 224 (extA) inline so op 249 (bc_push_full_closure) is never entered with extA != 0"
            )
        for cid, clbl in cases.items():
            if clbl not in fn.blocks:
                errors.append(f"Dispatch switch case {cid} targets undefined label `%{clbl}`")
            tos_tag = f"_s{cid // 256}"
            if tos_tag not in clbl:
                errors.append(
                    f"Dispatch switch case {cid} targets label `%{clbl}` without expected `{tos_tag}` TOS tag"
                )

    keep_barriers = 0
    for blk in fn.block_order:
        for _, ins in fn.blocks[blk]:
            if 'call i32 asm "", "=r,0"(i32 ' in ins:
                keep_barriers += 1
    if keep_barriers == 0:
        errors.append('Missing KEEP(bc) inline-asm barrier (`call i32 asm "", "=r,0"`) in @llvmir_trampoline_run')

    stats.update({
        "switch_cases": len(cases),
        "keep_barriers": keep_barriers,
    })
    return errors, stats


# =========================================================================
# Mode 3: pass2-stencils
# =========================================================================

ASM_ANY_RE = re.compile(r'\basm\b(?:\s+sideeffect)?\s+"([^"]*)"\s*,\s*"([^"]*)"')
X64_RSB_ASM_RE = re.compile(r"(?:^|[^a-zA-Z_])callq?\s*\*")
A64_RSB_ASM_RE = re.compile(r"(?:^|[^a-zA-Z_])blr\s+")
STENCIL_RELOC_ARRAY_RE = re.compile(
    r"static\s+const\s+LLVMIRStencilReloc\s+llvmir_([a-z0-9_]+)_(stencil_[a-z0-9_]+)_relocs\[\]\s*=\s*\{([^;]+)\};"
)
RELOC_ITEM_RE = re.compile(
    r"\{\s*(\d+)\s*,\s*(RELOC_[A-Z0-9_]+)\s*,\s*(HOLE_[A-Z0-9_]+)\s*,\s*(-?\d+)\s*\}"
)
STENCIL_DESC_RE = re.compile(
    r'\{\s*"(stencil_[a-z0-9_]+)"\s*,\s*llvmir_[a-z0-9_]+_code\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*([A-Za-z0-9_]+)\s*,\s*(0x[0-9a-fA-F]+U?|\d+U?)\s*,\s*(ST_[A-Z0-9_]+|0x[0-9a-fA-F]+U?|\d+U?)\s*\}'
)
ENUM_STENCIL_RE = re.compile(r"^\s*(ST_[A-Z0-9_]+)\s*=\s*(\d+)\s*,?\s*$")

RELOC_BYTE_WIDTH = {
    "RELOC_X64_IMM32": 4,
    "RELOC_X64_IMM32S": 4,
    "RELOC_X64_PC32": 4,
    "RELOC_X64_REL32": 4,
    "RELOC_X64_GOT_PC32": 4,
    "RELOC_X64_ABS64": 8,
    "RELOC_A64_JUMP26": 4,
    "RELOC_A64_CALL26": 4,
    "RELOC_A64_CONDBR19": 4,
    "RELOC_A64_TSTBR14": 4,
    "RELOC_A64_ADR_HI21": 4,
    "RELOC_A64_ADD_LO12": 4,
    "RELOC_A64_LDST8_LO12": 4,
    "RELOC_A64_LDST16_LO12": 4,
    "RELOC_A64_LDST32_LO12": 4,
    "RELOC_A64_LDST64_LO12": 4,
    "RELOC_A64_LDST128_LO12": 4,
    "RELOC_A64_GOT_PAGE": 4,
    "RELOC_A64_GOT_LO12": 4,
    "RELOC_A64_ABS64": 8,
}


def _is_cold_stencil_name(name: str) -> bool:
    return (
        "_cold" in name
        or "_slow_" in name
        or name.startswith("stencil_jit_cold_fallback_")
    )


def verify_pass2_stencils_ll(mod: IRModule, arch: str) -> Tuple[List[str], Dict[str, int]]:
    errors: List[str] = []
    stats: Dict[str, int] = {}

    triple_subs = ("x86_64",) if arch == "x86_64" else ("aarch64", "arm64")
    check_datalayout_and_triple(mod, triple_subs, None, errors)
    check_heartbeat_ir(mod, expect_present=False, errors=errors, stats=stats)

    rsb_calls = 0
    for fn in mod.funcs.values():
        for blk in fn.block_order:
            for lineno, ins in fn.blocks[blk]:
                am = ASM_ANY_RE.search(ins)
                if not am:
                    continue
                asm_str, constraints = am.group(1), am.group(2)
                if arch == "x86_64" and X64_RSB_ASM_RE.search(asm_str):
                    rsb_calls += 1
                    parts = [c.strip() for c in constraints.split(",")]
                    if "={rbp}" not in parts:
                        errors.append(
                            f"L{lineno} (@{fn.name}): x86-64 RSB call inline-asm missing `={{rbp}}` output constraint: \"{constraints}\""
                        )
                elif arch == "aarch64" and A64_RSB_ASM_RE.search(asm_str):
                    rsb_calls += 1
                    parts = [c.strip() for c in constraints.split(",")]
                    if "={x16}" not in parts or "={x21}" not in parts:
                        errors.append(
                            f"L{lineno} (@{fn.name}): AArch64 RSB call inline-asm missing `={{x16}}` and/or `={{x21}}` output constraint: \"{constraints}\""
                        )

    if rsb_calls == 0:
        errors.append(f"Expected > 0 RSB call inline-asm sites in {arch} stencils IR, found 0")

    stats["rsb_calls"] = rsb_calls
    return errors, stats


def _extract_c_func_body(c_code: str, fn_name: str) -> Optional[str]:
    """Extract brace-delimited C function body for `fn_name` from comment-stripped C code."""
    m = re.search(rf"\b{re.escape(fn_name)}\s*\([^;{{}}]*\)\s*\{{", c_code)
    if not m:
        return None
    start = m.end() - 1
    depth = 0
    i = start
    n = len(c_code)
    while i < n:
        ch = c_code[i]
        if ch in ('"', "'"):
            q = ch
            i += 1
            while i < n:
                if c_code[i] == "\\":
                    i += 2
                    continue
                if c_code[i] == q:
                    i += 1
                    break
                i += 1
            continue
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return c_code[start + 1: i]
        i += 1
    return None


JIT_OUTENT_C_CLEAR_RE = re.compile(r"\bst\s*->\s*jitOutEntry\s*=\s*(?:NULL|0)\s*;")
JIT_OUTENT_C_NONNULL_SET_RE = re.compile(r"\bst\s*->\s*jitOutEntry\s*=\s*(?!(?:NULL|0)\s*;)")


def verify_jit_inc_out_entry_clears(jit_code: str, errors: List[str]) -> None:
    """C4 regression guard on jit_pass2.inc: ensure every runtime compile/OSR/fallback/PIC-miss
    entry clears `st->jitOutEntry = NULL` so stale Entry-0 / JIT pointers can never re-enter."""
    # Functions that must clear `st->jitOutEntry = NULL` on entry BEFORE any return, fallback call,
    # or non-NULL `st->jitOutEntry = ...` assignment:
    entry_clear_fns: Tuple[Tuple[str, Tuple[str, ...]], ...] = (
        ("llvmir_jit_try_osr", ("return",)),
        ("llvmir_jit_try_retmap_after_prim", ("return",)),
        ("llvmir_rt_jit_prim_fallback", ("pf(", "interpretGeneric(", "return")),
        ("llvmir_rt_jit_pic_miss", ("interpretGeneric(", "llvmir_rt_call_prim(", "return")),
    )
    for fn_name, must_precede in entry_clear_fns:
        body = _extract_c_func_body(jit_code, fn_name)
        if body is None:
            errors.append(f"jit_pass2.inc missing required function `{fn_name}` for st->jitOutEntry clear guard")
            continue
        m_clr = JIT_OUTENT_C_CLEAR_RE.search(body)
        if m_clr is None:
            errors.append(f"jit_pass2.inc `{fn_name}` missing `st->jitOutEntry = NULL;` clear")
            continue
        clr_pos = m_clr.start()
        m_set = JIT_OUTENT_C_NONNULL_SET_RE.search(body)
        if m_set is not None and m_set.start() < clr_pos:
            errors.append(
                f"jit_pass2.inc `{fn_name}` assigns `st->jitOutEntry` before clearing `st->jitOutEntry = NULL;`"
            )
        for tok in must_precede:
            if tok == "return":
                m_tok = re.search(r"\breturn\b", body)
            else:
                m_tok = re.search(re.escape(tok), body)
            if m_tok is not None and m_tok.start() < clr_pos:
                errors.append(
                    f"jit_pass2.inc `{fn_name}` executes `{tok}` before clearing `st->jitOutEntry = NULL;`"
                )

    # Compile helpers must clear `st->jitOutEntry = NULL;` on decline before returning 0:
    for fn_name in ("llvmir_rt_jit_compile", "llvmir_rt_jit_compile_block"):
        body = _extract_c_func_body(jit_code, fn_name)
        if body is None:
            errors.append(f"jit_pass2.inc missing required function `{fn_name}` for st->jitOutEntry clear guard")
            continue
        if JIT_OUTENT_C_CLEAR_RE.search(body) is None:
            errors.append(f"jit_pass2.inc `{fn_name}` missing `st->jitOutEntry = NULL;` clear on decline path")


def verify_pass2_stencils_header(
    hdr_text: str, arch: str, jit_inc_text: Optional[str] = None
) -> Tuple[List[str], Dict[str, int]]:
    errors: List[str] = []
    stats: Dict[str, int] = {}

    enum_vals: Dict[str, int] = {}
    st_count: Optional[int] = None
    count_sym = f"ST_{arch.upper()}_COUNT"
    for line in hdr_text.splitlines():
        em = ENUM_STENCIL_RE.match(line)
        if em:
            sym, val = em.group(1), int(em.group(2))
            enum_vals[sym] = val
            if sym == count_sym:
                st_count = val

    reloc_map: Dict[str, List[Tuple[int, str, str, int]]] = {}
    for m in STENCIL_RELOC_ARRAY_RE.finditer(hdr_text):
        st_name = m.group(2)
        items = [
            (int(rm.group(1)), rm.group(2), rm.group(3), int(rm.group(4)))
            for rm in RELOC_ITEM_RE.finditer(m.group(3))
        ]
        reloc_map[st_name] = items

    descs: List[Tuple[str, int, int, str, int]] = []
    for m in STENCIL_DESC_RE.finditer(hdr_text):
        st_name = m.group(1)
        size = int(m.group(2))
        num_relocs = int(m.group(3))
        rptr = m.group(4)
        comp_raw = m.group(6)
        if comp_raw.startswith("ST_"):
            if comp_raw not in enum_vals:
                errors.append(f"Stencil '{st_name}' references unknown cold_companion enum '{comp_raw}'")
                comp_idx = 0xFFFF
            else:
                comp_idx = enum_vals[comp_raw]
        else:
            comp_idx = int(comp_raw.rstrip("Uu"), 0)
        descs.append((st_name, size, num_relocs, rptr, comp_idx))

    if not descs:
        errors.append("Parsed 0 stencil descriptors from stencils header (format mismatch or empty header)")
        return errors, stats
    if st_count is not None and len(descs) != st_count:
        errors.append(f"Stencil descriptor count ({len(descs)}) != {count_sym} ({st_count})")

    total_relocs = 0
    hole_cold_stencils = 0
    tstbr14_cold = 0
    got_relocs = 0
    used_holes: Set[str] = set()

    for idx, (st_name, size, num_relocs, rptr, comp_idx) in enumerate(descs):
        rels = reloc_map.get(st_name, [])
        if rptr == "NULL":
            if num_relocs != 0:
                errors.append(f"Stencil '{st_name}' has NULL relocs pointer but num_relocs={num_relocs}")
        elif len(rels) != num_relocs:
            errors.append(
                f"Stencil '{st_name}' descriptor num_relocs={num_relocs} != parsed array len={len(rels)}"
            )

        has_hole_cold = False
        prev_end = -1
        for off, kind, hole, addend in rels:
            total_relocs += 1
            used_holes.add(hole)
            if "_GOT_" in kind:
                got_relocs += 1
                errors.append(f"Stencil '{st_name}' uses forbidden GOT relocation {kind} for {hole} at +{off}")
            if arch == "aarch64" and kind == "RELOC_A64_TSTBR14" and hole == "HOLE_COLD":
                tstbr14_cold += 1
                errors.append(
                    f"Stencil '{st_name}' has forbidden RELOC_A64_TSTBR14 targeting HOLE_COLD at +{off} (+-32KB range limit)"
                )
            if arch == "x86_64" and kind in ("RELOC_X64_REL32", "RELOC_X64_PC32"):
                if kind == "RELOC_X64_PC32" and hole == "HOLE_PIC0":
                    if not (-4 <= addend <= 124):
                        errors.append(
                            f"Stencil '{st_name}' has {kind} for HOLE_PIC0 at +{off} with out-of-range addend={addend} (expected -4..124)"
                        )
                elif addend != -4:
                    errors.append(
                        f"Stencil '{st_name}' has {kind} at +{off} with addend={addend} (expected -4)"
                    )
            width = RELOC_BYTE_WIDTH.get(kind)
            if width is None:
                errors.append(f"Stencil '{st_name}' uses unknown reloc kind '{kind}'")
            else:
                if off + width > size:
                    errors.append(
                        f"Stencil '{st_name}' reloc {kind}@{off}..{off+width} exceeds stencil size {size}"
                    )
                if off < prev_end:
                    errors.append(
                        f"Stencil '{st_name}' relocs unsorted or overlapping at +{off} (prev end {prev_end})"
                    )
                prev_end = off + width
            if hole == "HOLE_COLD":
                has_hole_cold = True

        if has_hole_cold:
            hole_cold_stencils += 1
            if comp_idx == 0xFFFF:
                errors.append(
                    f"Stencil '{st_name}' has HOLE_COLD relocation(s) but cold_companion == 0xFFFFU"
                )
            elif comp_idx >= len(descs):
                errors.append(
                    f"Stencil '{st_name}' cold_companion={comp_idx} out of bounds (ST_COUNT={len(descs)})"
                )
            else:
                comp_name = descs[comp_idx][0]
                comp_rels = reloc_map.get(comp_name, [])
                if any(h == "HOLE_COLD" for _, _, h, _ in comp_rels):
                    errors.append(
                        f"Stencil '{st_name}' cold_companion '{comp_name}' itself contains HOLE_COLD"
                    )
                if not _is_cold_stencil_name(comp_name):
                    errors.append(
                        f"Stencil '{st_name}' cold_companion '{comp_name}' is not a cold/slow/fallback stencil"
                    )
                # Independent TOS-state cross-check for TOS-sensitive companions
                if comp_name.startswith("stencil_jit_cold_fallback_"):
                    if st_name.endswith("_s0") and not comp_name.endswith("_s0"):
                        errors.append(f"Stencil '{st_name}' TOS mismatch with companion '{comp_name}'")
                    if st_name.endswith("_s1") and not comp_name.endswith("_s1"):
                        errors.append(f"Stencil '{st_name}' TOS mismatch with companion '{comp_name}'")
                elif st_name.startswith("stencil_return_top_") and st_name.endswith("_s1"):
                    if "_slow_s1_" not in comp_name:
                        errors.append(f"Stencil '{st_name}' return_top_s1 must pair with *_slow_s1_*, got '{comp_name}'")
        elif comp_idx != 0xFFFF:
            errors.append(
                f"Stencil '{st_name}' has no HOLE_COLD relocation but cold_companion={comp_idx} (expected 0xFFFFU)"
            )

    if hole_cold_stencils == 0:
        errors.append("Expected > 0 stencils with HOLE_COLD relocations in stencils header, found 0")

    if jit_inc_text is not None:
        jit_code = strip_c_comments(jit_inc_text)
        for hole in sorted(used_holes):
            if not re.search(rf"(?:\bcase\s+{re.escape(hole)}\s*:|==\s*{re.escape(hole)}\b)", jit_code):
                errors.append(f"Hole '{hole}' used in stencils header has no `case {hole}:` / `== {hole}` handler in jit_pass2.inc")
        verify_jit_inc_out_entry_clears(jit_code, errors)

    stats.update({
        "stencils": len(descs),
        "total_relocs": total_relocs,
        "hole_cold_stencils": hole_cold_stencils,
        "tstbr14_cold": tstbr14_cold,
        "got_relocs": got_relocs,
    })
    return errors, stats


# =========================================================================
# Mode 4: pass3-aot
# =========================================================================

EXT_B_PHI_RE = re.compile(r"^%ext_b\s*=\s*phi\s+(i\d+)\b")
EXT_B_NEXT_RE = re.compile(r"^%ext_b_next\s*=\s*phi\s+(i\d+)\b")
RET_TOP_CMP_RE = re.compile(r"^(%[A-Za-z0-9_.$]+)\s*=\s*icmp\s+eq\s+i32\s+%d,\s*0\b")
AOT_TABLE_LEN_RE = re.compile(r"\[(\d+)\s*x\s*%struct\.LLVMIRAotEntry\]")
AOT_COUNT_RE = re.compile(r"constant\s+i32\s+(\d+)\b")
BR_LABELS_RE = re.compile(r"\blabel\s+%([A-Za-z0-9_.$]+)")
EPOCH_GEP_RE = re.compile(r"^(%[A-Za-z0-9_.$]+)\s*=\s*getelementptr\s+inbounds\s+i8,\s*ptr\s+%vm,\s*i64\s+(304|424)\b")
LOAD_PTR_RE = re.compile(r"^(%[A-Za-z0-9_.$]+)\s*=\s*load\s+ptr,\s*ptr\s+(%[A-Za-z0-9_.$]+)")
LOAD_I64_RE = re.compile(r"^(%[A-Za-z0-9_.$]+)\s*=\s*load\s+i64,\s*ptr\s+(%[A-Za-z0-9_.$]+)")
ICMP_EQ_I64_RE = re.compile(r"^%[A-Za-z0-9_.$]+\s*=\s*icmp\s+eq\s+i64\s+(%[A-Za-z0-9_.$]+),\s*(%[A-Za-z0-9_.$]+)")
INTRA_BC_RE = re.compile(r"^((?:v\d+_)?pc_\d+)_b_\d+$")


def _check_epoch_guard_in_helper(fn: IRFunc, rt_call_name: str, errors: List[str]) -> bool:
    all_insns = [(ln, ins) for blk in fn.block_order for ln, ins in fn.blocks[blk]]
    ep_ptrs: Set[str] = set()
    p_ep_vars: Set[str] = set()
    ep_loads_before: List[str] = []
    ep_loads_after: List[str] = []
    seen_call = False
    compared = False

    for _, ins in all_insns:
        if f"@{rt_call_name}(" in ins:
            seen_call = True
            continue
        gm = EPOCH_GEP_RE.match(ins)
        if gm:
            p_ep_vars.add(gm.group(1))
            continue
        pm = LOAD_PTR_RE.match(ins)
        if pm and pm.group(2) in p_ep_vars:
            ep_ptrs.add(pm.group(1))
            continue
        lm = LOAD_I64_RE.match(ins)
        if lm and lm.group(2) in ep_ptrs:
            if seen_call:
                ep_loads_after.append(lm.group(1))
            else:
                ep_loads_before.append(lm.group(1))
            continue
        if seen_call:
            cm = ICMP_EQ_I64_RE.match(ins)
            if cm:
                a, b = cm.group(1), cm.group(2)
                if (a in ep_loads_before and b in ep_loads_after) or (
                    b in ep_loads_before and a in ep_loads_after
                ):
                    compared = True

    if not seen_call:
        errors.append(f"L{fn.line_no}: @{fn.name} missing call to @{rt_call_name}")
        return False
    if not ep_loads_before or not ep_loads_after or not compared:
        errors.append(
            f"L{fn.line_no}: @{fn.name} missing g_aot_epoch load-before/load-after + icmp eq i64 guard around @{rt_call_name}"
        )
        return False
    return True


def _build_cfg(fn: IRFunc) -> Dict[str, List[str]]:
    succs: Dict[str, List[str]] = {}
    for blk in fn.block_order:
        s_list: List[str] = []
        for _, ins in fn.blocks[blk]:
            if ins.startswith(("br ", "switch ", "i32 ", "i64 ")):
                for lbl in BR_LABELS_RE.findall(ins):
                    if lbl in fn.blocks:
                        s_list.append(lbl)
        succs[blk] = s_list
    return succs


def _find_cycles_tarjan(nodes: Set[str], succs: Dict[str, List[str]]) -> List[List[str]]:
    """Iterative Tarjan SCC returning all nontrivial SCCs (size > 1 or self-loop)."""
    index = 0
    indices: Dict[str, int] = {}
    lowlink: Dict[str, int] = {}
    on_stack: Set[str] = set()
    stack: List[str] = []
    cycles: List[List[str]] = []

    for start in nodes:
        if start in indices:
            continue
        # Iterative DFS frames: (node, next_succ_idx)
        call_stack: List[Tuple[str, int]] = [(start, 0)]
        indices[start] = lowlink[start] = index
        index += 1
        stack.append(start)
        on_stack.add(start)

        while call_stack:
            v, si = call_stack[-1]
            nbrs = [w for w in succs.get(v, ()) if w in nodes]
            if si < len(nbrs):
                call_stack[-1] = (v, si + 1)
                w = nbrs[si]
                if w not in indices:
                    indices[w] = lowlink[w] = index
                    index += 1
                    stack.append(w)
                    on_stack.add(w)
                    call_stack.append((w, 0))
                elif w in on_stack:
                    if indices[w] < lowlink[v]:
                        lowlink[v] = indices[w]
            else:
                call_stack.pop()
                if call_stack:
                    parent = call_stack[-1][0]
                    if lowlink[v] < lowlink[parent]:
                        lowlink[parent] = lowlink[v]
                if lowlink[v] == indices[v]:
                    scc: List[str] = []
                    while True:
                        w = stack.pop()
                        on_stack.remove(w)
                        scc.append(w)
                        if w == v:
                            break
                    if len(scc) > 1 or (v in succs.get(v, ())):
                        cycles.append(scc)
    return cycles


def _is_direct_safepoint_block(
    fn: IRFunc, blk: str, succs: Dict[str, List[str]], is_wasm: bool
) -> bool:
    """True iff `blk` checks stackLimit (volatile on native; + heartbeat on Wasm)
    and branches on it to an @llvmir_rt_aot_events / bail_generic / pc_0_entry path."""
    insns = [x for _, x in fn.blocks[blk]]
    if is_wasm:
        has_lim = any("load ptr, ptr %vm_limp" in x for x in insns)
        has_hb = any("@ioHeartbeatPollCountdown" in x for x in insns)
        if not (has_lim and has_hb):
            return False
    else:
        has_lim = any("load volatile ptr, ptr %vm_limp" in x for x in insns)
        if not has_lim:
            return False
    # Check that at least one successor is a safepoint handler (calls aot_events, bail_generic, or rolls back to pc_0_entry)
    for dst in succs.get(blk, ()):
        if dst in ("bail_generic", "pc_0_entry"):
            return True
        if any("@llvmir_rt_aot_events(" in x for _, x in fn.blocks.get(dst, ())):
            return True
    return False


def _is_periodic_safepoint_gate(
    fn: IRFunc, blk: str, succs: Dict[str, List[str]], direct_sp: Set[str]
) -> bool:
    """True iff `blk` is a bounded periodic stride-256 fast-loop gate (`and ..., 255`)
    branching to a verified direct safepoint block."""
    insns = [re.sub(r",\s*!dbg\s+!\d+$", "", x) for _, x in fn.blocks[blk]]
    has_mask256 = any(
        "and i64 " in x and (x.endswith(", 255") or x.endswith(", 2040"))
        for x in insns
    )
    if not has_mask256:
        return False
    return any(dst in direct_sp for dst in succs.get(blk, ()))


_FMF_TOK = r"(?:fast|nnan|ninf|nsz|arcp|contract|afn|reassoc)"
VEC_FAST_MATH_RE = re.compile(
    rf"\b(?:fadd|fsub|fmul|fdiv|frem|fcmp|fneg|select|phi|call|fpext|fptrunc)\s+(?:{_FMF_TOK}\s+)*{_FMF_TOK}\b(?!\s*=)"
)


def _is_bounded_strip_mined_inner_loop(
    fn: IRFunc,
    scc: List[str],
    succs: Dict[str, List[str]],
    preds: Dict[str, List[str]],
    direct_sp: Set[str],
) -> bool:
    """True iff `scc` is a single-block strip-mined inner vector loop provably bounded
    to <= 256 iterations, with zero calls/volatile/fast-math, exiting into an outer
    direct safepoint block."""
    if len(scc) != 1:
        return False
    blk = scc[0]
    blk_succs = succs.get(blk, [])
    if blk not in blk_succs:
        return False
    exits = [d for d in blk_succs if d != blk]
    if len(exits) != 1:
        return False
    ext_preds = [p for p in preds.get(blk, []) if p != blk]
    if len(exits) != 1 or len(ext_preds) != 1:
        return False

    insns = [re.sub(r",\s*!dbg\s+!\d+$", "", x) for _, x in fn.blocks[blk]]
    # Must contain ZERO calls, ZERO volatile loads/stores, ZERO fast-math flags
    for x in insns:
        if " call " in f" {x} " or " volatile " in f" {x} " or VEC_FAST_MATH_RE.search(x):
            return False

    # Verify counter induction: %k = phi i64 [ 0, %outer ], [ %kn, %blk ]
    # and %kn = add nuw nsw i64 %k, 1 ; %cmp = icmp ult i64 %kn, %chunk ; br i1 %cmp, label %blk, label %exit
    outer_blk = ext_preds[0]
    k_var = None
    kn_var = None
    chunk_var = None
    for x in insns:
        m_phi = re.match(
            rf"^(%[A-Za-z0-9_.$]+)\s*=\s*phi\s+i64\s+\[\s*0,\s*%{re.escape(outer_blk)}\s*\],\s*\[\s*(%[A-Za-z0-9_.$]+),\s*%{re.escape(blk)}\s*\]",
            x,
        )
        if m_phi:
            k_var, kn_var = m_phi.group(1), m_phi.group(2)
            break
    if not k_var or not kn_var:
        return False
    has_inc = any(
        re.match(
            rf"^{re.escape(kn_var)}\s*=\s*add\s+nuw\s+nsw\s+i64\s+{re.escape(k_var)},\s*1\b",
            x,
        )
        for x in insns
    )
    if not has_inc:
        return False
    for x in insns:
        m_cmp = re.match(
            rf"^(%[A-Za-z0-9_.$]+)\s*=\s*icmp\s+ult\s+i64\s+{re.escape(kn_var)},\s*(%[A-Za-z0-9_.$]+)\b",
            x,
        )
        if m_cmp:
            chunk_var = m_cmp.group(2)
            break
    if not chunk_var:
        return False

    # Verify %chunk_var is bounded to <= 256 in outer_blk (`icmp ugt i64 %rem, 256` + `select i1 %gt, i64 256, i64 %rem`)
    outer_insns = [re.sub(r",\s*!dbg\s+!\d+$", "", x) for _, x in fn.blocks.get(outer_blk, ())]
    gt_var = None
    rem_var = None
    for x in outer_insns:
        m_gt = re.match(r"^(%[A-Za-z0-9_.$]+)\s*=\s*icmp\s+ugt\s+i64\s+(%[A-Za-z0-9_.$]+),\s*256\b", x)
        if m_gt:
            gt_var, rem_var = m_gt.group(1), m_gt.group(2)
            break
    if not gt_var or not rem_var:
        return False
    has_sel = any(
        re.match(
            rf"^{re.escape(chunk_var)}\s*=\s*select\s+i1\s+{re.escape(gt_var)},\s*i64\s+256,\s*i64\s+{re.escape(rem_var)}\b",
            x,
        )
        for x in outer_insns
    )
    if not has_sel:
        return False

    # Verify outer exit reaches a verified direct safepoint block (e.g. olatch -> poll)
    exit_blk = exits[0]
    if exit_blk in direct_sp:
        return True
    return any(d in direct_sp for d in succs.get(exit_blk, ()))


def verify_pass3_aot(
    mod: IRModule, target: str, canonical_path: Optional[str]
) -> Tuple[List[str], Dict[str, int]]:
    errors: List[str] = []
    stats: Dict[str, int] = {}

    is_wasm = target == "wasm64"
    triple_subs = {
        "x86_64": ("x86_64",),
        "aarch64": ("aarch64", "arm64"),
        "wasm64": ("wasm64-unknown-emscripten",),
    }[target]

    check_datalayout_and_triple(
        mod, triple_subs, canonical_path, errors, match_canonical_only_if_triple_matches=True
    )
    if is_wasm:
        check_zero_nounwind(mod, errors)
    check_no_noreturn_on_runtime(mod, errors)
    check_heartbeat_ir(mod, expect_present=is_wasm, errors=errors, stats=stats)

    # 1. Verify %ext_b is i64, op_ret_top guards %d == 0, AND ju_back safepoint in @llvmir_aot_exec_closure
    if "llvmir_aot_exec_closure" not in mod.funcs:
        errors.append("Missing `@llvmir_aot_exec_closure` in Pass 3 AOT IR")
    else:
        ec = mod.funcs["llvmir_aot_exec_closure"]
        found_ext_b = False
        for blk in ec.block_order:
            for lineno, ins in ec.blocks[blk]:
                m1 = EXT_B_PHI_RE.match(ins)
                if m1:
                    found_ext_b = True
                    if m1.group(1) != "i64":
                        errors.append(
                            f"L{lineno} (@llvmir_aot_exec_closure): `%ext_b` must be `i64`, got `{m1.group(1)}`"
                        )
                m2 = EXT_B_NEXT_RE.match(ins)
                if m2 and m2.group(1) != "i64":
                    errors.append(
                        f"L{lineno} (@llvmir_aot_exec_closure): `%ext_b_next` must be `i64`, got `{m2.group(1)}`"
                    )
                if blk in ("op_ext_b", "op_push_int_u8") and "trunc " in ins and "%ext_b" in ins and " to i32" in ins:
                    errors.append(
                        f"L{lineno} (@llvmir_aot_exec_closure): forbidden truncation of `%ext_b` to `i32` in `{blk}`: {ins}"
                    )
        if not found_ext_b:
            errors.append(f"L{ec.line_no}: `@llvmir_aot_exec_closure` missing `%ext_b = phi i64` anchor")

        if "op_ret_top" not in ec.blocks:
            errors.append(f"L{ec.line_no}: `@llvmir_aot_exec_closure` missing `op_ret_top:` anchor block")
        else:
            rt_insns = ec.blocks["op_ret_top"]
            guard_var = None
            guard_ok = False
            for lineno, ins in rt_insns:
                if "getelementptr" in ins and "%estk" in ins and not guard_ok:
                    errors.append(
                        f"L{lineno} (@llvmir_aot_exec_closure): `op_ret_top` reads `%estk` before `%d == 0` guard"
                    )
                    break
                cm = RET_TOP_CMP_RE.match(ins)
                if cm:
                    guard_var = cm.group(1)
                elif guard_var and ins.startswith(f"br i1 {guard_var}, label %bail_generic,"):
                    guard_ok = True
                    break
            if not guard_ok:
                errors.append(
                    f"L{ec.line_no}: `@llvmir_aot_exec_closure` `op_ret_top:` missing `%d == 0 -> br label %bail_generic` guard"
                )

        # Verify ju_back safepoint inside @llvmir_aot_exec_closure (if present)
        if "ju_back" in ec.blocks:
            jb_insns = [x for _, x in ec.blocks["ju_back"]]
            has_lim = any(("load ptr," if is_wasm else "load volatile ptr,") in x for x in jb_insns)
            has_bail = any("label %bail_generic" in x for x in jb_insns)
            has_hb = (not is_wasm) or any("@ioHeartbeatPollCountdown" in x for x in jb_insns)
            if not (has_lim and has_bail and has_hb):
                errors.append(
                    f"L{ec.line_no}: `@llvmir_aot_exec_closure` `ju_back:` missing stackLimit/heartbeat -> %bail_generic safepoint"
                )

    # 2. Verify @llvmir_aot_scan_leaf rejects (253, 94)
    if "llvmir_aot_scan_leaf" not in mod.funcs:
        errors.append("Missing `@llvmir_aot_scan_leaf` in Pass 3 AOT IR")
    else:
        sl = mod.funcs["llvmir_aot_scan_leaf"]
        if "ok_3_st_chk" not in sl.blocks:
            errors.append(f"L{sl.line_no}: `@llvmir_aot_scan_leaf` missing `ok_3_st_chk:` anchor block")
        else:
            chk_insns = sl.blocks["ok_3_st_chk"]
            r93_var = None
            r94_var = None
            is252_var = None
            and_252_94_var = None
            ret_ok = False
            for _, ins in chk_insns:
                m = re.match(r"^(%[A-Za-z0-9_.$]+)\s*=\s*icmp\s+eq\s+i32\s+%[A-Za-z0-9_.$]+,\s*93\b", ins)
                if m:
                    r93_var = m.group(1)
                m = re.match(r"^(%[A-Za-z0-9_.$]+)\s*=\s*icmp\s+eq\s+i32\s+%[A-Za-z0-9_.$]+,\s*94\b", ins)
                if m:
                    r94_var = m.group(1)
                m = re.match(r"^(%[A-Za-z0-9_.$]+)\s*=\s*icmp\s+eq\s+i32\s+%sop,\s*252\b", ins)
                if m:
                    is252_var = m.group(1)
                if r94_var and is252_var:
                    m = re.match(
                        rf"^(%[A-Za-z0-9_.$]+)\s*=\s*and\s+i1\s+(?:{re.escape(is252_var)},\s*{re.escape(r94_var)}|{re.escape(r94_var)},\s*{re.escape(is252_var)})\b",
                        ins,
                    )
                    if m:
                        and_252_94_var = m.group(1)
                if r93_var and and_252_94_var:
                    m = re.match(
                        rf"^(%[A-Za-z0-9_.$]+)\s*=\s*or\s+i1\s+(?:{re.escape(r93_var)},\s*{re.escape(and_252_94_var)}|{re.escape(and_252_94_var)},\s*{re.escape(r93_var)})\b",
                        ins,
                    )
                    if m:
                        ret_ok = True
            if not ret_ok:
                errors.append(
                    f"L{sl.line_no}: `@llvmir_aot_scan_leaf` `ok_3_st_chk:` does not enforce (op==252 && next==94) || next==93 to reject (253, 94)"
                )

    # 3. Verify g_aot_epoch checks in @llvmir_aot_arith_mixed and @llvmir_aot_float_box
    epoch_helpers_ok = 0
    for helper_name, rt_name in (
        ("llvmir_aot_arith_mixed", "llvmir_rt_arith_mixed"),
        ("llvmir_aot_float_box", "llvmir_rt_float_box"),
    ):
        if helper_name not in mod.funcs:
            errors.append(f"Missing `@{helper_name}` in Pass 3 AOT IR")
        elif _check_epoch_guard_in_helper(mod.funcs[helper_name], rt_name, errors):
            epoch_helpers_ok += 1

    # 4. Sound Tarjan SCC loop-safepoint check across EVERY @llvmir_aot_fn_*
    aot_fns = 0
    safepoint_blocks_total = 0
    events_calls_checked = 0

    for fn in mod.funcs.values():
        if not fn.name.startswith("llvmir_aot_fn_"):
            continue
        aot_fns += 1
        succs = _build_cfg(fn)

        # Native AOT stackLimit loads must be volatile so interrupts are never hoisted out of loops
        if not is_wasm:
            for blk in fn.block_order:
                for lineno, ins in fn.blocks[blk]:
                    if "load ptr, ptr %vm_limp" in ins:
                        errors.append(
                            f"L{lineno} (@{fn.name}): non-volatile load of %vm_limp in native AOT (must be `load volatile ptr`)"
                        )

        # Pass 3 AOT functions must NEVER return AOT_DECLINE_SENTINEL (15); failed guards must branch to generic
        for blk in fn.block_order:
            for lineno, ins in fn.blocks[blk]:
                if re.match(r"^ret\s+i64\s+15\b", ins):
                    errors.append(
                        f"L{lineno} (@{fn.name}): forbidden `ret i64 15` (AOT_DECLINE_SENTINEL) inside AOT method"
                    )

        direct_sp = {b for b in fn.block_order if _is_direct_safepoint_block(fn, b, succs, is_wasm)}
        periodic_sp = {b for b in fn.block_order if _is_periodic_safepoint_gate(fn, b, succs, direct_sp)}
        guarded_sp = direct_sp | periodic_sp
        safepoint_blocks_total += len(direct_sp)
        preds: Dict[str, List[str]] = {b: [] for b in fn.block_order}
        for b, ds in succs.items():
            for d in ds:
                if d in preds:
                    preds[d].append(b)

        # Delete all safepoint-guarded blocks; EVERY remaining cycle MUST be a same-PC intra-bytecode
        # micro-loop OR a provably <=256 bounded strip-mined inner vector loop!
        remaining_nodes = set(fn.block_order) - guarded_sp
        rem_cycles = _find_cycles_tarjan(remaining_nodes, succs)
        for scc in rem_cycles:
            pc_prefixes = set()
            all_intra = True
            for b in scc:
                im = INTRA_BC_RE.match(b)
                if not im:
                    all_intra = False
                    break
                pc_prefixes.add(im.group(1))
            if all_intra and len(pc_prefixes) == 1:
                continue  # Bounded single-bytecode allocation/copy micro-loop (same pc_<N>)
            if _is_bounded_strip_mined_inner_loop(fn, scc, succs, preds, direct_sp):
                continue  # Bounded <=256 strip-mined inner vector loop guarded by outer direct_sp
            errors.append(
                f"L{fn.line_no} (@{fn.name}): unguarded cycle without safepoint/stackLimit check: {sorted(scc)[:8]}"
            )

        # Every @llvmir_rt_aot_events call must check its i32 return value != 0 before staying in AOT
        for blk in fn.block_order:
            insns = fn.blocks[blk]
            for i, (lineno, ins) in enumerate(insns):
                em = re.match(r"^(%[A-Za-z0-9_.$]+)\s*=\s*call\s+i32\s+@llvmir_rt_aot_events\(", ins)
                if not em:
                    continue
                events_calls_checked += 1
                rv = em.group(1)
                chk_found = False
                for _, nxt in insns[i + 1: i + 5]:
                    if re.search(rf"\bicmp\s+(?:ne|eq)\s+i32\s+{re.escape(rv)},\s*0\b", nxt):
                        chk_found = True
                        break
                if not chk_found:
                    errors.append(
                        f"L{lineno} (@{fn.name}): @llvmir_rt_aot_events result {rv} is not checked against 0 (g_aot_epoch bailout)"
                    )

    if aot_fns == 0:
        errors.append("Expected > 0 `@llvmir_aot_fn_*` functions in Pass 3 AOT IR, found 0")
    if safepoint_blocks_total == 0:
        errors.append("Expected > 0 AOT loop safepoint blocks checked, found 0")
    if events_calls_checked == 0:
        errors.append("Expected > 0 `@llvmir_rt_aot_events` call sites checked, found 0")

    # 4b. Verify every @llvmir_aot_e0_* Entry-0 stub passes i64 0 (never %tos!) as dpc to @llvmir_aot_exec_e0
    e0_stubs_checked = 0
    for fn in mod.funcs.values():
        if not fn.name.startswith("llvmir_aot_e0_"):
            continue
        e0_stubs_checked += 1
        found_zero_dpc = False
        for blk in fn.block_order:
            for lineno, ins in fn.blocks[blk]:
                if "@llvmir_aot_exec_e0(" in ins:
                    if re.search(r",\s*i64\s+0,\s*i64\s+%method\)", ins):
                        found_zero_dpc = True
                    else:
                        errors.append(
                            f"L{lineno} (@{fn.name}): Entry-0 stub must pass `i64 0` (not %tos) to @llvmir_aot_exec_e0: {ins}"
                        )
        if not found_zero_dpc:
            errors.append(f"L{fn.line_no} (@{fn.name}): Entry-0 stub missing `i64 0` @llvmir_aot_exec_e0 call")

    # 5. Verify AOT table size <= 512
    aot_table_n = None
    if "llvmir_aot_table" in mod.globals_raw:
        gline, gtxt = mod.globals_raw["llvmir_aot_table"]
        tm = AOT_TABLE_LEN_RE.search(gtxt)
        if tm:
            aot_table_n = int(tm.group(1))
            if aot_table_n < 1 or aot_table_n > 512:
                errors.append(f"L{gline}: @llvmir_aot_table size {aot_table_n} out of allowed range [1, 512]")
    if "llvmir_aot_count" in mod.globals_raw:
        gline, gtxt = mod.globals_raw["llvmir_aot_count"]
        cm = AOT_COUNT_RE.search(gtxt)
        if cm:
            cnt = int(cm.group(1))
            if cnt < 1 or cnt > 512:
                errors.append(f"L{gline}: @llvmir_aot_count={cnt} out of allowed range [1, 512]")
            if aot_table_n is not None and cnt != aot_table_n:
                errors.append(f"L{gline}: @llvmir_aot_count ({cnt}) != @llvmir_aot_table length ({aot_table_n})")
    if aot_table_n is None:
        errors.append("Missing `@llvmir_aot_table` global in Pass 3 AOT IR")

    stats.update({
        "aot_fns": aot_fns,
        "epoch_helpers_ok": epoch_helpers_ok,
        "safepoint_blocks": safepoint_blocks_total,
        "aot_events_calls": events_calls_checked,
        "aot_table_entries": aot_table_n or 0,
    })
    return errors, stats


# =========================================================================
# Built-in --self-test (positive + negative cases for EVERY invariant)
# =========================================================================

def _make_minimal_pass1_native(arch: str = "x86_64") -> str:
    cc = "ghccc" if arch == "x86_64" else "preserve_nonecc"
    tr = "x86_64-pc-linux-gnu" if arch == "x86_64" else "aarch64-unknown-linux-gnu"
    entries_s0 = ", ".join(["ptr @vm_h_0_nop_s0"] + ["ptr @llvmir_thunk_generic_s0"] * 255)
    entries_s1 = ", ".join(["ptr @vm_h_0_nop_s1"] + ["ptr @llvmir_thunk_generic_s1"] * 255)
    return f'''
target datalayout = "e-m:e-i64:64-n8:16:32:64-S128"
target triple = "{tr}"

declare void @llvmir_rt_generic(ptr, ptr, ptr, ptr, i64) cold noinline nounwind

@vm_dispatch_s0 = internal constant [256 x ptr] [ {entries_s0} ]
@vm_dispatch_s1 = internal constant [256 x ptr] [ {entries_s1} ]

define internal {cc} i64 @llvmir_thunk_generic_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) cold noinline nounwind {{
entry:
  call void @llvmir_rt_generic(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method)
  %r = musttail call {cc} i64 @vm_h_0_nop_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %r
}}

define internal {cc} i64 @llvmir_thunk_generic_s1(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) cold noinline nounwind {{
entry:
  %r = musttail call {cc} i64 @llvmir_thunk_generic_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r
}}

define internal {cc} i64 @vm_h_0_nop_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
entry:
  %r = musttail call {cc} i64 @vm_h_0_nop_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %r
}}

define internal {cc} i64 @vm_h_0_nop_s1(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
entry:
  %r = musttail call {cc} i64 @vm_h_0_nop_s1(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %r
}}

define internal {cc} i64 @llvmir_enter_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) noinline nounwind {{
entry:
  %r = musttail call {cc} i64 @vm_h_0_nop_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %r
}}

define dso_local i64 @llvmir_trampoline_run(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
entry:
  %r = call {cc} i64 @llvmir_enter_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)
  ret i64 %r
}}
'''


def _make_minimal_pass1_wasm() -> str:
    return '''
; Comment mentioning nounwind is ignored!
target datalayout = "e-m:e-p:64:64-i64:64-n32:64-S128"
target triple = "wasm64-unknown-emscripten"

@ioHeartbeatPollCountdown = external global i32, align 4
declare void @llvmir_rt_events(ptr, ptr, ptr, ptr, i64) cold noinline

define dso_local i64 @llvmir_trampoline_run(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) {
entry:
  %bc0_k = call i32 asm "", "=r,0"(i32 0)
  br label %dispatch
dispatch:
  %bc = phi i32 [ %bc0_k, %entry ]
  switch i32 %bc, label %dispatch_default [
    i32 0, label %h_op0_s0_0
    i32 256, label %h_op0_s1_0
  ]
h_op0_s0_0:
  br label %h_op225_s0_9
h_op225_s0_9:
  %hbc = load i32, ptr @ioHeartbeatPollCountdown, align 4
  %hbd = sub i32 %hbc, 1
  store i32 %hbd, ptr @ioHeartbeatPollCountdown, align 4
  %due = icmp slt i32 %hbd, 0
  br i1 %due, label %ev, label %dispatch
h_op0_s1_0:
  br label %h_op225_s1_9
h_op225_s1_9:
  %hbc2 = load i32, ptr @ioHeartbeatPollCountdown, align 4
  %hbd2 = sub i32 %hbc2, 1
  store i32 %hbd2, ptr @ioHeartbeatPollCountdown, align 4
  %due2 = icmp slt i32 %hbd2, 0
  br i1 %due2, label %ev, label %dispatch
ev:
  call void @llvmir_rt_events(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method)
  br label %dispatch
dispatch_default:
  ret i64 0
}
'''


def _make_minimal_pass2_ll(arch: str = "x86_64") -> str:
    if arch == "x86_64":
        return '''
target datalayout = "e-m:e-i64:64-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
define ghccc i64 @stencil_send_pic_0_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %m) {
entry:
  %res = call { ptr, ptr, i64, i64, ptr } asm sideeffect "callq *$5", "={r12},={rbx},={r14},={rsi},={rbp},*m,{r13},{rbp},{r12},{rbx},{r14},{rsi},~{memory}"(ptr elementtype(ptr) null, ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %m)
  ret i64 0
}
'''
    return '''
target datalayout = "e-m:e-i8:8:32-i64:64-S128"
target triple = "aarch64-unknown-linux-gnu"
define preserve_nonecc i64 @stencil_send_pic_0_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %m) {
entry:
  %res = call { ptr, ptr, i64, i64, ptr, ptr } asm sideeffect "str x30, [sp, #-16]!\\0A\\09blr $6\\0A\\09ldr x30, [sp], #16", "={x22},={x23},={x24},={x25},={x16},={x21},{x16},{x20},{x21},{x22},{x23},{x24},{x25},~{memory}"(ptr null, ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %m)
  ret i64 0
}
'''


def _make_minimal_pass1_hybrid(arch: str = "x86_64") -> str:
    base = _make_minimal_pass1_native(arch)
    cc = "ghccc" if arch == "x86_64" else "preserve_nonecc"
    asm_clear = 'module asm "  movq $0, 328(%r13)"' if arch == "x86_64" else 'module asm "  str xzr, [x20, #328]"'
    thunks_ir = []
    for tname in REQUIRED_JIT_OUTENT_THUNKS:
        thunks_ir.append(f"""
define internal {cc} i64 @{tname}(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) cold noinline nounwind {{
entry:
  %p_je = getelementptr inbounds i8, ptr %vm, i64 328
  %je = load ptr, ptr %p_je, align 8
  store ptr null, ptr %p_je, align 8
  %r = musttail call {cc} i64 %je(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 0, i64 %method)
  ret i64 %r
}}""")
    e0_ir = f"""
{asm_clear}
declare i64 @aot_dummy(ptr, ptr, ptr, i64, i32) nounwind
define dso_local {cc} i64 @llvmir_aot_exec_e0_impl(ptr %vm, ptr %aot_fn, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {{
entry:
  %p_cje = getelementptr inbounds i8, ptr %vm, i64 328
  store ptr null, ptr %p_cje, align 8
  %ares = call i64 %aot_fn(ptr %vm, ptr %sp, ptr %fp, i64 %method, i32 0)
  %r = musttail call {cc} i64 @vm_h_0_nop_s0(ptr %vm, ptr null, ptr %sp, ptr %fp, i64 %ares, i64 %method)
  ret i64 %r
}}
"""
    return base + "\n".join(thunks_ir) + e0_ir


def _make_minimal_jit_inc() -> str:
    return """
    switch (hole) { case HOLE_COLD: break; }
    int32_t llvmir_rt_jit_compile(LLVMIRHotState *st) {
        if (ok) { st->jitOutEntry = code; return 1; }
        st->jitOutEntry = NULL;
        return 0;
    }
    int32_t llvmir_rt_jit_compile_block(LLVMIRHotState *st) {
        if (ok) { st->jitOutEntry = code; return 1; }
        st->jitOutEntry = NULL;
        return 0;
    }
    static void llvmir_jit_try_osr(LLVMIRHotState *st, int allow) {
        st->jitOutEntry = NULL;
        if (!allow) return;
        st->jitOutEntry = code;
    }
    static void llvmir_jit_try_retmap_after_prim(LLVMIRHotState *st, char *cip) {
        st->jitOutEntry = NULL;
        if (!cip) return;
        st->jitOutEntry = rpc;
    }
    int32_t llvmir_rt_jit_prim_fallback(LLVMIRHotState *st) {
        st->jitOutEntry = NULL;
        pf();
        interpretGeneric(0, 0);
        return 0;
    }
    int32_t llvmir_rt_jit_pic_miss(LLVMIRHotState *st) {
        st->jitOutEntry = NULL;
        llvmir_rt_call_prim(st);
        interpretGeneric(0, 0);
        st->jitOutEntry = aot_e0;
        return 2;
    }
"""


def _make_minimal_pass2_hdr(arch: str = "x86_64") -> str:
    A = arch.upper()
    rel = "{ 4, RELOC_X64_REL32, HOLE_COLD, -4 }" if arch == "x86_64" else "{ 4, RELOC_A64_CONDBR19, HOLE_COLD, 0 }"
    return f'''
static const uint8_t llvmir_{arch}_stencil_fast_s0_code[] = {{ 0, 0, 0, 0, 0, 0, 0, 0 }};
static const LLVMIRStencilReloc llvmir_{arch}_stencil_fast_s0_relocs[] = {{ {rel} }};
static const uint8_t llvmir_{arch}_stencil_fast_cold_s0_code[] = {{ 0, 0, 0, 0 }};
enum LLVMIRStencilId_{arch} {{
    ST_{A}_STENCIL_FAST_S0 = 0,
    ST_{A}_STENCIL_FAST_COLD_S0 = 1,
    ST_{A}_COUNT = 2
}};
static const LLVMIRStencilDesc llvmir_{arch}_stencils[2] = {{
    {{ "stencil_fast_s0", llvmir_{arch}_stencil_fast_s0_code, 8, 1, llvmir_{arch}_stencil_fast_s0_relocs, 0x00000000U, ST_{A}_STENCIL_FAST_COLD_S0 }},
    {{ "stencil_fast_cold_s0", llvmir_{arch}_stencil_fast_cold_s0_code, 4, 0, NULL, 0x00000000U, 0xFFFFU }},
}};
'''


def _make_minimal_pass3_aot(target: str = "x86_64") -> str:
    is_wasm = target == "wasm64"
    nw = "" if is_wasm else " nounwind"
    tr = {
        "x86_64": "x86_64-unknown-linux-gnu",
        "aarch64": "aarch64-unknown-linux-gnu",
        "wasm64": "wasm64-unknown-emscripten",
    }[target]
    hb_decl = "@ioHeartbeatPollCountdown = external global i32, align 4\n" if is_wasm else ""
    hb_code = (
        "  %hbc = load i32, ptr @ioHeartbeatPollCountdown, align 4\n"
        "  %hbd = sub i32 %hbc, 1\n"
        "  store i32 %hbd, ptr @ioHeartbeatPollCountdown, align 4\n"
        "  %hbdue = icmp slt i32 %hbd, 0\n"
        "  %lim = load ptr, ptr %vm_limp, align 8\n"
        "  %spdue = icmp ult ptr %sp_in, %lim\n"
        "  %ev = or i1 %hbdue, %spdue\n"
        if is_wasm
        else "  %lim = load volatile ptr, ptr %vm_limp, align 8\n  %ev = icmp ult ptr %sp_in, %lim\n"
    )
    return f'''
target datalayout = "e-m:e-i64:64-n32:64-S128"
target triple = "{tr}"
%struct.LLVMIRAotEntry = type {{ i64, i64, i32, i32, ptr, ptr, ptr }}
{hb_decl}declare i32 @llvmir_rt_arith_mixed(ptr, ptr, ptr, ptr, i64) cold noinline{nw}
declare void @llvmir_rt_float_box(ptr, ptr, ptr, ptr, i64, double) cold noinline{nw}
declare i32 @llvmir_rt_aot_events(ptr, ptr, ptr, ptr, i64, i32) cold noinline{nw}

define internal i64 @llvmir_aot_arith_mixed(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method) cold noinline{nw} {{
entry:
  %p_ep = getelementptr inbounds i8, ptr %vm, i64 304
  %ep = load ptr, ptr %p_ep, align 8
  %ep0 = load i64, ptr %ep, align 8
  %rc = call i32 @llvmir_rt_arith_mixed(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method)
  %ep1 = load i64, ptr %ep, align 8
  %same_ep = icmp eq i64 %ep0, %ep1
  ret i64 0
}}

define internal i64 @llvmir_aot_float_box(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, double %val) cold noinline{nw} {{
entry:
  %p_ep = getelementptr inbounds i8, ptr %vm, i64 304
  %ep = load ptr, ptr %p_ep, align 8
  %ep0 = load i64, ptr %ep, align 8
  call void @llvmir_rt_float_box(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %method, double %val)
  %ep1 = load i64, ptr %ep, align 8
  %same_ep = icmp eq i64 %ep0, %ep1
  ret i64 0
}}

define internal i64 @llvmir_aot_exec_closure(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %cl, i32 %na, i32 %depth) noinline{nw} {{
loop_init:
  %estk = alloca [16 x i64], align 8
  br label %loop
loop:
  %d = phi i32 [ 0, %loop_init ], [ %d, %next_op ]
  %ext_b = phi i64 [ 0, %loop_init ], [ %ext_b_next, %next_op ]
  br label %op_ret_top
op_ret_top:
  %rt_empty = icmp eq i32 %d, 0
  br i1 %rt_empty, label %bail_generic, label %op_ret_top_ok
op_ret_top_ok:
  %p = getelementptr inbounds i64, ptr %estk, i32 0
  %v = load i64, ptr %p, align 8
  ret i64 %v
next_op:
  %ext_b_next = phi i64 [ %ext_b, %loop ]
  br label %loop
bail_generic:
  ret i64 7
}}

define internal i32 @llvmir_aot_scan_leaf(i64 %closure, i32 %nargs, i32 %pure_only) noinline{nw} {{
entry:
  %sop = add i32 %nargs, 0
  br label %ok_3_st_chk
ok_3_st_chk:
  %st_nbz = add i32 %nargs, 0
  %st_r93 = icmp eq i32 %st_nbz, 93
  %st_r94 = icmp eq i32 %st_nbz, 94
  %st_is252 = icmp eq i32 %sop, 252
  %st_252_94 = and i1 %st_is252, %st_r94
  %st_ret = or i1 %st_r93, %st_252_94
  br i1 %st_ret, label %pass, label %fail
pass:
  ret i32 1
fail:
  ret i32 0
}}

define dso_local i64 @llvmir_aot_fn_m000_test(ptr %vm, ptr %sp_in, ptr %fp_in, i64 %m, i32 %d) noinline{nw} {{
entry:
  %vm_limp = getelementptr inbounds i8, ptr %vm, i64 80
  br label %pc_0_entry
pc_0_entry:
{hb_code}  br i1 %ev, label %ev_chk, label %pc_0_entry
ev_chk:
  %evr = call i32 @llvmir_rt_aot_events(ptr %vm, ptr null, ptr %sp_in, ptr %fp_in, i64 %m, i32 0)
  %evok = icmp ne i32 %evr, 0
  br i1 %evok, label %pc_0_entry, label %bail
bail:
  ret i64 7
}}

@llvmir_aot_table = dso_local constant [1 x %struct.LLVMIRAotEntry] zeroinitializer
@llvmir_aot_count = dso_local constant i32 1
'''


# =========================================================================
# Mode 5: Stage 3 Single-Source SIMD Primitives Verifier (simd-prims)
# =========================================================================

SIMD_EXPECTED_EXPORTS = (
    "llvmir_simd_first_diff_u8",
    "llvmir_simd_compare_bytes_collated",
    "llvmir_simd_bytes_equal",
    "llvmir_simd_index_of_byte",
    "llvmir_simd_find_first_in_set",
    "llvmir_simd_find_substring",
    "llvmir_simd_copy_bytes_fwd",
    "llvmir_simd_f32_add_array",
    "llvmir_simd_f32_sub_array",
    "llvmir_simd_f32_mul_array",
    "llvmir_simd_f32_div_array",
    "llvmir_simd_f32_has_zero",
    "llvmir_simd_f32_add_scalar",
    "llvmir_simd_f32_sub_scalar",
    "llvmir_simd_f32_mul_scalar",
    "llvmir_simd_f32_equal",
    "llvmir_simd_f32_hash",
)

SIMD_PER_FN_VEC_REQ = {
    "llvmir_simd_first_diff_u8": "i8",
    "llvmir_simd_bytes_equal": "i8",
    "llvmir_simd_index_of_byte": "i8",
    "llvmir_simd_find_first_in_set": "i8",
    "llvmir_simd_find_substring": "i8",
    "llvmir_simd_copy_bytes_fwd": "i8",
    "llvmir_simd_f32_add_array": "f32",
    "llvmir_simd_f32_sub_array": "f32",
    "llvmir_simd_f32_mul_array": "f32",
    "llvmir_simd_f32_div_array": "f32",
    "llvmir_simd_f32_has_zero": "f32",
    "llvmir_simd_f32_add_scalar": "f64",
    "llvmir_simd_f32_sub_scalar": "f64",
    "llvmir_simd_f32_mul_scalar": "f64",
    "llvmir_simd_f32_equal": "f32",
    "llvmir_simd_f32_hash": "i32",
}

SIMD_FORBIDDEN_X64_INSNS = re.compile(
    r"(?:\b(?:ymm\d+|zmm\d+|k[0-7]|pshufb|palignr|pmulld|ptest|pminud|pmaxud|pblendvb|pcmpeqq|"
    r"pmovzx\w+|pmovsx\w+|pextrd|pinsrd|roundps|roundpd|movddup|haddps|hsubps|lddqu|"
    r"tzcnt|lzcnt|popcnt|blsi|blsr|bzhi|andn)\b|\t(?:v[a-z][a-z0-9]+)\b)"
)


def verify_simd_prims_ll(
    mod: IRModule, target: str, expect_simd: bool = True
) -> Tuple[List[str], Dict[str, int]]:
    errors: List[str] = []
    stats: Dict[str, int] = {}

    triple_subs = {
        "x86_64": ("x86_64",),
        "aarch64": ("aarch64", "arm64"),
        "wasm64": ("wasm64", "wasm32"),
    }[target]
    check_datalayout_and_triple(mod, triple_subs, None, errors)

    for name in SIMD_EXPECTED_EXPORTS:
        if name not in mod.funcs:
            errors.append(f"Missing required SIMD kernel export `@{name}`")

    for name, decl in mod.decls.items():
        if name in ("setjmp", "_setjmp", "sigsetjmp", "longjmp", "_longjmp", "siglongjmp"):
            errors.append(f"L{decl.line_no}: forbidden `{name}` in SIMD primitives IR")
        if name.startswith("llvmir_rt_") or name.startswith("vm_h_") or name.startswith("primitive"):
            errors.append(f"L{decl.line_no}: forbidden VM callback `@{name}` in leaf SIMD primitives IR")
        if not name.startswith("llvm.") and name not in ("memcpy", "memmove", "memset", "bcmp", "memcmp", "memchr"):
            errors.append(f"L{decl.line_no}: unexpected external declaration `@{name}` in leaf SIMD primitives IR")

    vec_i8_count = 0
    vec_f32_count = 0
    vec_f64_count = 0
    vec_i32_count = 0
    for fn in mod.funcs.values():
        if fn.cc != "ccc":
            errors.append(f"L{fn.line_no}: SIMD kernel `@{fn.name}` must use C calling convention, got `{fn.cc}`")
        fn_i8 = fn_f32 = fn_f64 = fn_i32 = 0
        for blk in fn.block_order:
            for lineno, ins in fn.blocks[blk]:
                if re.match(r"^(?:%\S+\s*=\s*)?invoke\b", ins):
                    errors.append(f"L{lineno} (@{fn.name}): forbidden `invoke` in leaf SIMD kernel")
                if "<16 x i8>" in ins or "<16 x i1>" in ins:
                    vec_i8_count += 1
                    fn_i8 += 1
                if "<4 x float>" in ins or "<8 x float>" in ins:
                    vec_f32_count += 1
                    fn_f32 += 1
                if "<2 x double>" in ins or "<4 x double>" in ins:
                    vec_f64_count += 1
                    fn_f64 += 1
                if "<4 x i32>" in ins or "<8 x i32>" in ins:
                    vec_i32_count += 1
                    fn_i32 += 1
        if expect_simd and fn.name in SIMD_PER_FN_VEC_REQ:
            req_kind = SIMD_PER_FN_VEC_REQ[fn.name]
            got = {"i8": fn_i8, "f32": fn_f32, "f64": fn_f64, "i32": fn_i32}[req_kind]
            if got == 0:
                errors.append(
                    f"L{fn.line_no}: SIMD kernel `@{fn.name}` went scalar (expected {req_kind} vector IR)"
                )

    if expect_simd:
        if vec_i8_count == 0:
            errors.append("Expected <16 x i8> vector operations in SIMD primitives IR, found 0")
        if vec_f32_count == 0:
            errors.append("Expected <4 x float> vector operations in SIMD primitives IR, found 0")
        if vec_f64_count == 0:
            errors.append("Expected <2 x double> vector operations in SIMD primitives IR, found 0")
        if vec_i32_count == 0:
            errors.append("Expected <4 x i32> vector operations in SIMD primitives IR, found 0")

    stats["kernels"] = len(mod.funcs)
    stats["vec_i8"] = vec_i8_count
    stats["vec_f32"] = vec_f32_count
    stats["vec_f64"] = vec_f64_count
    stats["vec_i32"] = vec_i32_count
    return errors, stats


def _verify_simd_prims_disasm(dis: str, target: str) -> Tuple[List[str], Dict[str, int]]:
    errors: List[str] = []
    stats: Dict[str, int] = {}
    if target == "x86_64":
        for req in ("pcmpeqb", "pmovmskb", "addps", "mulps", "addpd", "paddd", "cmpeqps"):
            if not re.search(rf"\b{req}\b", dis):
                errors.append(f"x86-64 SSE2 object missing expected vector instruction `{req}`")
        bad = sorted(set(m.strip() for m in SIMD_FORBIDDEN_X64_INSNS.findall(dis)))
        if bad:
            errors.append(f"x86-64 baseline SSE2 object contains forbidden non-SSE2 instructions: {', '.join(bad)}")
        stats["sse2_verified"] = 1
    elif target == "aarch64":
        # Accept both ELF NEON syntax (`cmeq v0.16b`) and Darwin Mach-O Apple NEON syntax (`cmeq.16b v0`)
        for label, pat in (
            ("cmeq.16b", r"\bcmeq(?:\.16b\s+v\d+|\s+v\d+\.16b)\b"),
            ("fadd.4s",  r"\bfadd(?:\.4s\s+v\d+|\s+v\d+\.4s)\b"),
            ("fmul.4s",  r"\bfmul(?:\.4s\s+v\d+|\s+v\d+\.4s)\b"),
            ("fadd.2d",  r"\bfadd(?:\.2d\s+v\d+|\s+v\d+\.2d)\b"),
            ("fcvtl",    r"\bfcvtl\b"),
            ("add.4s",   r"\badd(?:\.4s\s+v\d+|\s+v\d+\.4s)\b"),
        ):
            if not re.search(pat, dis):
                errors.append(f"AArch64 NEON object missing expected vector instruction `{label}`")
        stats["neon_verified"] = 1
    elif target == "wasm64":
        for req in ("i8x16.eq", "v128.any_true", "f32x4.add", "f32x4.mul", "f32x4.eq", "f64x2.add", "i32x4.add"):
            if req not in dis:
                errors.append(f"Wasm SIMD128 object missing expected vector instruction `{req}`")
        stats["wasm_simd128_verified"] = 1
    return errors, stats


def verify_simd_prims_obj(
    obj_path: str, target: str, objdump_path: str, expect_simd: bool = True
) -> Tuple[List[str], Dict[str, int]]:
    errors: List[str] = []
    stats: Dict[str, int] = {}
    if not expect_simd:
        return errors, stats
    proc = subprocess.run(
        [objdump_path, "-d", obj_path],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        errors.append(f"llvm-objdump failed on {obj_path}: {proc.stderr.strip()}")
        return errors, stats
    return _verify_simd_prims_disasm(proc.stdout, target)


def run_self_test() -> int:
    passed = 0
    failed = 0

    def expect_pass(name: str, errs: List[str]) -> None:
        nonlocal passed, failed
        if not errs:
            passed += 1
        else:
            failed += 1
            print(f"SELF-TEST FAIL (expected PASS): {name}\n  errors: {errs}", file=sys.stderr)

    def expect_fail(name: str, errs: List[str], substr: str) -> None:
        nonlocal passed, failed
        if errs and any(substr in e for e in errs):
            passed += 1
        else:
            failed += 1
            print(
                f"SELF-TEST FAIL (expected FAIL containing '{substr}'): {name}\n  got errors: {errs}",
                file=sys.stderr,
            )

    # ---- Pass 1 Native (x86_64 & aarch64) ----
    p1_x64 = _make_minimal_pass1_native("x86_64")
    p1_a64 = _make_minimal_pass1_native("aarch64")
    expect_pass("p1_x64_clean", verify_pass1_native(parse_ir_text(p1_x64), "x86_64", None)[0])
    expect_pass("p1_a64_clean", verify_pass1_native(parse_ir_text(p1_a64), "aarch64", None)[0])
    expect_fail(
        "p1_x64_wrong_cc",
        verify_pass1_native(parse_ir_text(p1_x64.replace("define internal ghccc i64 @vm_h_0_nop_s0", "define internal ccc i64 @vm_h_0_nop_s0")), "x86_64", None)[0],
        "expected `ghccc`",
    )
    expect_fail(
        "p1_a64_wrong_cc",
        verify_pass1_native(parse_ir_text(p1_a64.replace("define internal preserve_nonecc i64 @vm_h_0_nop_s0", "define internal ghccc i64 @vm_h_0_nop_s0")), "aarch64", None)[0],
        "expected `preserve_nonecc`",
    )
    expect_fail(
        "p1_non_musttail_tail_call",
        verify_pass1_native(parse_ir_text(p1_x64.replace("musttail call ghccc", "tail call ghccc", 1)), "x86_64", None)[0],
        "must be `musttail`",
    )
    expect_fail(
        "p1_indirect_call_missing_cc",
        verify_pass1_native(
            parse_ir_text(p1_x64.replace("%r = musttail call ghccc i64 @vm_h_0_nop_s0(", "%r = call i64 %fn(", 1)),
            "x86_64",
            None,
        )[0],
        "not allowlisted",
    )
    expect_fail(
        "p1_direct_call_cc_mismatch",
        verify_pass1_native(
            parse_ir_text(p1_x64.replace("call void @llvmir_rt_generic(", "call ghccc void @llvmir_rt_generic(", 1)),
            "x86_64",
            None,
        )[0],
        "mismatches callee",
    )
    expect_fail(
        "p1_alloca_in_handler",
        verify_pass1_native(parse_ir_text(p1_x64.replace("entry:\n  %r = musttail", "entry:\n  %bad = alloca i64\n  %r = musttail", 1)), "x86_64", None)[0],
        "forbidden `alloca`",
    )
    expect_fail(
        "p1_noreturn_rt",
        verify_pass1_native(parse_ir_text(p1_x64.replace("cold noinline nounwind", "cold noinline noreturn nounwind")), "x86_64", None)[0],
        "forbidden `noreturn`",
    )
    expect_fail(
        "p1_setjmp_in_ir",
        verify_pass1_native(parse_ir_text(p1_x64 + "\ndeclare i32 @siglongjmp(ptr, i32)\n"), "x86_64", None)[0],
        "siglongjmp",
    )
    expect_fail(
        "p1_dispatch_null_entry",
        verify_pass1_native(parse_ir_text(p1_x64.replace("ptr @vm_h_0_nop_s0", "ptr null", 1)), "x86_64", None)[0],
        "is null",
    )
    expect_fail(
        "p1_dispatch_wrong_tos_suffix",
        verify_pass1_native(parse_ir_text(p1_x64.replace("ptr @vm_h_0_nop_s0", "ptr @vm_h_0_nop_s1", 1)), "x86_64", None)[0],
        "wrong TOS suffix",
    )
    expect_fail(
        "p1_native_hb_sub_nsw",
        verify_pass1_native(
            parse_ir_text(
                p1_x64.replace(
                    "entry:\n  %r = musttail",
                    "entry:\n  %hb = load i32, ptr @ioHeartbeatPollCountdown, align 4\n  %hd = sub nsw i32 %hb, 1\n  store i32 %hd, ptr @ioHeartbeatPollCountdown, align 4\n  %r = musttail",
                    1,
                )
            ),
            "x86_64",
            None,
        )[0],
        "forbidden `nsw`",
    )

    # C4 Pass 1 extA (op 224) / op 249 (bc_push_full_closure) guards
    p1_x64_bad_224 = p1_x64.replace(
        ", ".join(["ptr @vm_h_0_nop_s0"] + ["ptr @llvmir_thunk_generic_s0"] * 255),
        ", ".join(
            ["ptr @vm_h_0_nop_s0"]
            + ["ptr @llvmir_thunk_generic_s0"] * 223
            + ["ptr @vm_h_224_exta_s0"]
            + ["ptr @llvmir_thunk_generic_s0"] * 31
        ),
        1,
    ) + (
        "\ndefine internal ghccc i64 @vm_h_224_exta_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method) nounwind {\n"
        "entry:\n  %r = musttail call ghccc i64 @vm_h_0_nop_s0(ptr %vm, ptr %ip, ptr %sp, ptr %fp, i64 %tos, i64 %method)\n  ret i64 %r\n}\n"
    )
    expect_fail(
        "p1_c4_op224_inline_handler_rejected",
        verify_pass1_native(parse_ir_text(p1_x64_bad_224), "x86_64", None)[0],
        "never enters op 249 (bc_push_full_closure) with extA != 0",
    )
    prep_good = 'llvmirGenericExt:\nfor lab, nxt in (("extABytecode", "case 225:"), ("extBBytecode", "case 226:")):\n    goto llvmirGenericExt;\n'
    prep_errs: List[str] = []
    verify_prepare_interp_exta(prep_good, prep_errs)
    expect_pass("p1_c4_prepare_interp_exta_clean", prep_errs)
    prep_bad_errs: List[str] = []
    verify_prepare_interp_exta('for lab, nxt in (("extBBytecode", "case 226:")):\n    goto llvmirGenericExt;\n', prep_bad_errs)
    expect_fail("p1_c4_prepare_interp_missing_exta", prep_bad_errs, "extABytecode")
    prep_bad_goto_errs: List[str] = []
    verify_prepare_interp_exta('for lab, nxt in (("extABytecode", "case 225:")):\n    break;\n', prep_bad_goto_errs)
    expect_fail("p1_c4_prepare_interp_missing_goto", prep_bad_goto_errs, "llvmirGenericExt")
    import io
    import tempfile
    with tempfile.TemporaryDirectory() as _td:
        _fake_repo = os.path.join(_td, "sub", "pharo-vm")
        os.makedirs(_fake_repo, exist_ok=True)
        _fake_canon = os.path.join(_fake_repo, "canonical.ll")
        with open(_fake_canon, "w", encoding="utf-8") as _cf:
            _cf.write("define dso_local i64 @bc_push_full_closure() {\n  ret i64 0\n}\n")
        _old_env = os.environ.pop("LLVMIR_LLVM_ST_DIR", None)
        try:
            # 1. None of the candidate paths exist -> emits warning on stderr
            _warn_buf = io.StringIO()
            _res_errs: List[str] = []
            _check_prepare_interp_file_if_present(_fake_canon, _res_errs, repo_root=_fake_repo, stderr_stream=_warn_buf)
            expect_pass("p1_m2_prepare_interp_missing_warns_not_fails", _res_errs)
            assert "WARNING: LLVMInterpPreparer.class.st not found" in _warn_buf.getvalue()
            # 2. ../llvm.st fallback is found automatically
            _sib_prep = os.path.join(_td, "sub", "llvm.st", "src", "LLVM-VMBackend", "LLVMInterpPreparer.class.st")
            os.makedirs(os.path.dirname(_sib_prep), exist_ok=True)
            with open(_sib_prep, "w", encoding="utf-8") as _pf:
                _pf.write("broken preparer\n")
            _sib_errs: List[str] = []
            _check_prepare_interp_file_if_present(_fake_canon, _sib_errs, repo_root=_fake_repo, stderr_stream=io.StringIO())
            expect_fail("p1_m2_prepare_interp_sibling_fallback", _sib_errs, "extABytecode")
            # 3. LLVMIR_LLVM_ST_DIR overrides sibling & submodule
            _env_st = os.path.join(_td, "custom_llvm_st")
            _env_prep = os.path.join(_env_st, "src", "LLVM-VMBackend", "LLVMInterpPreparer.class.st")
            os.makedirs(os.path.dirname(_env_prep), exist_ok=True)
            with open(_env_prep, "w", encoding="utf-8") as _pf:
                _pf.write(prep_good)
            os.environ["LLVMIR_LLVM_ST_DIR"] = _env_st
            _env_errs: List[str] = []
            _check_prepare_interp_file_if_present(_fake_canon, _env_errs, repo_root=_fake_repo, stderr_stream=io.StringIO())
            expect_pass("p1_m2_prepare_interp_env_override", _env_errs)
        finally:
            if _old_env is None:
                os.environ.pop("LLVMIR_LLVM_ST_DIR", None)
            else:
                os.environ["LLVMIR_LLVM_ST_DIR"] = _old_env

    # C4 Hybrid Pass 1 st->jitOutEntry clearing guards (x86_64 & aarch64)
    p1_hyb_x64 = _make_minimal_pass1_hybrid("x86_64")
    p1_hyb_a64 = _make_minimal_pass1_hybrid("aarch64")
    expect_pass("p1_c4_hybrid_x64_clean", verify_pass1_native(parse_ir_text(p1_hyb_x64), "x86_64", None)[0])
    expect_pass("p1_c4_hybrid_a64_clean", verify_pass1_native(parse_ir_text(p1_hyb_a64), "aarch64", None)[0])
    expect_fail(
        "p1_c4_hybrid_aot_e0_missing_entry_clear",
        verify_pass1_native(
            parse_ir_text(p1_hyb_x64.replace("  store ptr null, ptr %p_cje, align 8\n", "", 1)),
            "x86_64",
            None,
        )[0],
        "entry block must clear st->jitOutEntry",
    )
    expect_fail(
        "p1_c4_hybrid_thunk_missing_clear",
        verify_pass1_native(
            parse_ir_text(p1_hyb_x64.replace("  store ptr null, ptr %p_je, align 8\n", "", 1)),
            "x86_64",
            None,
        )[0],
        "without clearing `store ptr null`",
    )
    expect_fail(
        "p1_c4_hybrid_x64_missing_asm_clear",
        verify_pass1_native(
            parse_ir_text(p1_hyb_x64.replace("movq $0, 328(%r13)", "nop")),
            "x86_64",
            None,
        )[0],
        "missing mode-5 st->jitOutEntry clear",
    )
    expect_fail(
        "p1_c4_hybrid_a64_missing_asm_clear",
        verify_pass1_native(
            parse_ir_text(p1_hyb_a64.replace("str xzr, [x20, #328]", "nop")),
            "aarch64",
            None,
        )[0],
        "missing mode-5 st->jitOutEntry clear",
    )

    # ---- Pass 1 Wasm ----
    p1_w = _make_minimal_pass1_wasm()
    expect_pass("p1_wasm_clean", verify_pass1_wasm(parse_ir_text(p1_w), None)[0])
    expect_fail(
        "p1_wasm_nounwind_fn",
        verify_pass1_wasm(parse_ir_text(p1_w.replace("i64 %method) {", "i64 %method) nounwind {")), None)[0],
        "forbidden `nounwind`",
    )
    expect_fail(
        "p1_wasm_nounwind_attr_group",
        verify_pass1_wasm(parse_ir_text(p1_w + "\nattributes #0 = { noinline nounwind }\n"), None)[0],
        "attribute group #0",
    )
    expect_fail(
        "p1_wasm_hb_sub_nsw",
        verify_pass1_wasm(parse_ir_text(p1_w.replace("sub i32 %hbc, 1", "sub nsw i32 %hbc, 1")), None)[0],
        "forbidden `nsw`",
    )
    expect_fail(
        "p1_wasm_hb_add_neg1",
        verify_pass1_wasm(parse_ir_text(p1_w.replace("sub i32 %hbc, 1", "add nsw i32 %hbc, -1")), None)[0],
        "add ... -1",
    )
    expect_fail(
        "p1_wasm_hb_stray_store",
        verify_pass1_wasm(parse_ir_text(p1_w.replace("br label %h_op225_s0_9", "store i32 0, ptr @ioHeartbeatPollCountdown, align 4\n  br label %h_op225_s0_9")), None)[0],
        "unclassified @ioHeartbeatPollCountdown",
    )
    expect_fail(
        "p1_wasm_missing_switch",
        verify_pass1_wasm(parse_ir_text(re.sub(r"switch i32.*?\]", "br label %dispatch_default", p1_w, flags=re.S)), None)[0],
        "Missing `switch`",
    )
    expect_fail(
        "p1_wasm_switch_wrong_tos_label",
        verify_pass1_wasm(parse_ir_text(p1_w.replace("i32 256, label %h_op0_s1_0", "i32 256, label %h_op0_s0_0")), None)[0],
        "without expected `_s1`",
    )
    expect_fail(
        "p1_wasm_missing_keep_barrier",
        verify_pass1_wasm(parse_ir_text(p1_w.replace('call i32 asm "", "=r,0"(i32 0)', "add i32 0, 0")), None)[0],
        "KEEP(bc)",
    )
    expect_fail(
        "p1_wasm_c4_op224_mapped_rejected",
        verify_pass1_wasm(
            parse_ir_text(
                p1_w.replace(
                    "    i32 256, label %h_op0_s1_0",
                    "    i32 224, label %h_op0_s0_0\n    i32 256, label %h_op0_s1_0\n    i32 480, label %h_op0_s1_0",
                )
            ),
            None,
        )[0],
        "must not map opcode 224 (extA)",
    )
    with tempfile.TemporaryDirectory() as _wtd:
        _w_canon = os.path.join(_wtd, "canonical_wasm.ll")
        with open(_w_canon, "w", encoding="utf-8") as _wcf:
            _wcf.write(
                'target datalayout = "e-m:e-p:64:64-i64:64-n32:64-S128"\n'
                'target triple = "wasm64-unknown-emscripten"\n'
                "define dso_local i64 @bc_push_full_closure() {\n  ret i64 0\n}\n"
            )
        _w_ops_234 = [op for op in range(235) if op != 224]
        _w_cases_468 = "\n".join(
            [f"    i32 {op}, label %h_op0_s0_0" for op in _w_ops_234]
            + [f"    i32 {op + 256}, label %h_op0_s1_0" for op in _w_ops_234]
        )
        p1_w_468 = p1_w.replace(
            "    i32 0, label %h_op0_s0_0\n    i32 256, label %h_op0_s1_0",
            _w_cases_468,
        )
        expect_pass(
            "p1_wasm_full_468_switch_with_canonical_clean",
            verify_pass1_wasm(parse_ir_text(p1_w_468), _w_canon)[0],
        )
        p1_w_466 = (
            p1_w_468.replace("    i32 76, label %h_op0_s0_0\n", "")
            .replace("    i32 332, label %h_op0_s1_0\n", "")
        )
        expect_fail(
            "p1_wasm_partial_466_switch_rejected_with_canonical",
            verify_pass1_wasm(parse_ir_text(p1_w_466), _w_canon)[0],
            "must cover all 468",
        )
        expect_fail(
            "p1_wasm_minimal_2_switch_rejected_with_canonical",
            verify_pass1_wasm(parse_ir_text(p1_w), _w_canon)[0],
            "must cover all 468",
        )

    # ---- Pass 2 Stencils (.ll & .h, x86_64 & aarch64) ----
    p2_x64 = _make_minimal_pass2_ll("x86_64")
    p2_a64 = _make_minimal_pass2_ll("aarch64")
    h2_x64 = _make_minimal_pass2_hdr("x86_64")
    h2_a64 = _make_minimal_pass2_hdr("aarch64")
    expect_pass("p2_x64_ll_clean", verify_pass2_stencils_ll(parse_ir_text(p2_x64), "x86_64")[0])
    expect_pass("p2_a64_ll_clean", verify_pass2_stencils_ll(parse_ir_text(p2_a64), "aarch64")[0])
    expect_pass("p2_x64_hdr_clean", verify_pass2_stencils_header(h2_x64, "x86_64")[0])
    expect_pass("p2_a64_hdr_clean", verify_pass2_stencils_header(h2_a64, "aarch64")[0])
    expect_fail(
        "p2_x64_missing_rbp",
        verify_pass2_stencils_ll(parse_ir_text(p2_x64.replace(",={rbp}", "")), "x86_64")[0],
        "={rbp}",
    )
    expect_fail(
        "p2_a64_missing_x16_x21",
        verify_pass2_stencils_ll(parse_ir_text(p2_a64.replace(",={x21}", "")), "aarch64")[0],
        "={x21}",
    )
    expect_fail(
        "p2_a64_tstbr14_cold",
        verify_pass2_stencils_header(h2_a64.replace("RELOC_A64_CONDBR19", "RELOC_A64_TSTBR14"), "aarch64")[0],
        "RELOC_A64_TSTBR14 targeting HOLE_COLD",
    )
    expect_fail(
        "p2_missing_cold_companion",
        verify_pass2_stencils_header(h2_x64.replace("ST_X86_64_STENCIL_FAST_COLD_S0", "0xFFFFU"), "x86_64")[0],
        "cold_companion == 0xFFFFU",
    )
    expect_fail(
        "p2_got_reloc",
        verify_pass2_stencils_header(h2_x64.replace("RELOC_X64_REL32", "RELOC_X64_GOT_PC32"), "x86_64")[0],
        "GOT relocation",
    )
    expect_fail(
        "p2_reloc_oob",
        verify_pass2_stencils_header(h2_x64.replace("{ 4, RELOC_X64_REL32", "{ 6, RELOC_X64_REL32"), "x86_64")[0],
        "exceeds stencil size",
    )
    expect_fail(
        "p2_x64_bad_addend",
        verify_pass2_stencils_header(h2_x64.replace("HOLE_COLD, -4", "HOLE_COLD, 0"), "x86_64")[0],
        "addend=0 (expected -4)",
    )
    expect_fail(
        "p2_hole_only_in_comment",
        verify_pass2_stencils_header(h2_x64, "x86_64", "/* HOLE_COLD mentioned only in comment */\n")[0],
        "no `case HOLE_COLD:`",
    )
    jit_inc_good = _make_minimal_jit_inc()
    expect_pass("p2_c4_jit_inc_out_entry_clean", verify_pass2_stencils_header(h2_x64, "x86_64", jit_inc_good)[0])
    expect_fail(
        "p2_c4_jit_inc_pic_miss_missing_clear",
        verify_pass2_stencils_header(
            h2_x64,
            "x86_64",
            jit_inc_good.replace(
                "int32_t llvmir_rt_jit_pic_miss(LLVMIRHotState *st) {\n        st->jitOutEntry = NULL;",
                "int32_t llvmir_rt_jit_pic_miss(LLVMIRHotState *st) {",
            ),
        )[0],
        "llvmir_rt_jit_pic_miss` missing `st->jitOutEntry = NULL;`",
    )
    expect_fail(
        "p2_c4_jit_inc_prim_fallback_clear_after_call",
        verify_pass2_stencils_header(
            h2_x64,
            "x86_64",
            jit_inc_good.replace(
                "st->jitOutEntry = NULL;\n        pf();",
                "pf();\n        st->jitOutEntry = NULL;",
            ),
        )[0],
        "llvmir_rt_jit_prim_fallback` executes `pf(` before clearing",
    )

    # ---- Pass 3 AOT (x86_64, aarch64, wasm64) ----
    p3_x64 = _make_minimal_pass3_aot("x86_64")
    p3_a64 = _make_minimal_pass3_aot("aarch64")
    p3_w = _make_minimal_pass3_aot("wasm64")
    expect_pass("p3_x64_clean", verify_pass3_aot(parse_ir_text(p3_x64), "x86_64", None)[0])
    expect_pass("p3_a64_clean", verify_pass3_aot(parse_ir_text(p3_a64), "aarch64", None)[0])
    expect_pass("p3_wasm_clean", verify_pass3_aot(parse_ir_text(p3_w), "wasm64", None)[0])
    # Verify --debug-info (!dbg on define & periodic safepoint gate) passes and still catches bugs
    p3_x64_dbg = p3_x64.replace(
        "define internal i64 @llvmir_aot_fn_m000(",
        "define internal i64 @llvmir_aot_fn_m000(",
    ).replace(
        "noinline nounwind {",
        "noinline nounwind !dbg !7 {",
        1,
    ).replace(
        "%lim = load volatile ptr, ptr %vm_limp, align 8",
        "%lim = load volatile ptr, ptr %vm_limp, align 8, !dbg !8",
    )
    expect_pass("p3_x64_debug_info_clean", verify_pass3_aot(parse_ir_text(p3_x64_dbg), "x86_64", None)[0])
    expect_fail(
        "p3_x64_debug_info_non_volatile_limp",
        verify_pass3_aot(
            parse_ir_text(p3_x64_dbg.replace("load volatile ptr, ptr %vm_limp, align 8, !dbg !8", "load ptr, ptr %vm_limp, align 8, !dbg !8")),
            "x86_64",
            None,
        )[0],
        "non-volatile load of %vm_limp",
    )
    _dbg_fn = IRFunc(name="t", cc="", header="", line_no=1, blocks={
        "b255": [(1, "%m = and i64 %i, 255, !dbg !42")],
        "b2040": [(2, "%m = and i64 %i, 2040, !dbg !99")],
        "b511": [(3, "%m = and i64 %i, 511, !dbg !42")],
    }, block_order=["b255", "b2040", "b511"])
    _dbg_succs = {"b255": ["sp"], "b2040": ["sp"], "b511": ["sp"]}
    assert _is_periodic_safepoint_gate(_dbg_fn, "b255", _dbg_succs, {"sp"})
    assert _is_periodic_safepoint_gate(_dbg_fn, "b2040", _dbg_succs, {"sp"})
    assert not _is_periodic_safepoint_gate(_dbg_fn, "b511", _dbg_succs, {"sp"})
    expect_fail(
        "p3_wasm_nounwind",
        verify_pass3_aot(parse_ir_text(p3_w.replace("noinline {", "noinline nounwind {", 1)), "wasm64", None)[0],
        "forbidden `nounwind`",
    )
    expect_fail(
        "p3_wasm_hb_sub_nsw",
        verify_pass3_aot(parse_ir_text(p3_w.replace("sub i32 %hbc, 1", "sub nsw i32 %hbc, 1")), "wasm64", None)[0],
        "forbidden `nsw`",
    )
    expect_fail(
        "p3_ext_b_i32",
        verify_pass3_aot(parse_ir_text(p3_x64.replace("%ext_b = phi i64", "%ext_b = phi i32")), "x86_64", None)[0],
        "`%ext_b` must be `i64`",
    )
    expect_fail(
        "p3_op_ret_top_unguarded",
        verify_pass3_aot(
            parse_ir_text(p3_x64.replace("  %rt_empty = icmp eq i32 %d, 0\n  br i1 %rt_empty, label %bail_generic, label %op_ret_top_ok\n", "  br label %op_ret_top_ok\n")),
            "x86_64",
            None,
        )[0],
        "`op_ret_top:` missing",
    )
    expect_fail(
        "p3_scan_leaf_allows_253_94",
        verify_pass3_aot(
            parse_ir_text(p3_x64.replace("%st_ret = or i1 %st_r93, %st_252_94", "%st_ret = or i1 %st_r93, %st_r94")),
            "x86_64",
            None,
        )[0],
        "reject (253, 94)",
    )
    expect_fail(
        "p3_missing_epoch_check",
        verify_pass3_aot(
            parse_ir_text(p3_x64.replace("  %same_ep = icmp eq i64 %ep0, %ep1\n", "", 1)),
            "x86_64",
            None,
        )[0],
        "missing g_aot_epoch",
    )
    expect_fail(
        "p3_non_volatile_limp_native",
        verify_pass3_aot(
            parse_ir_text(p3_x64.replace("load volatile ptr, ptr %vm_limp", "load ptr, ptr %vm_limp")),
            "x86_64",
            None,
        )[0],
        "non-volatile load of %vm_limp",
    )
    expect_fail(
        "p3_loop_missing_safepoint_scc",
        verify_pass3_aot(
            parse_ir_text(p3_x64.replace("%lim = load volatile ptr, ptr %vm_limp, align 8\n  %ev = icmp ult ptr %sp_in, %lim\n  br i1 %ev, label %ev_chk, label %pc_0_entry", "br label %pc_0_entry")),
            "x86_64",
            None,
        )[0],
        "unguarded cycle",
    )
    expect_fail(
        "p3_cross_pc_b_cycle_not_exempt",
        verify_pass3_aot(
            parse_ir_text(
                p3_x64.replace(
                    "bail:\n  ret i64 7",
                    "pc_1_b_0:\n  br label %pc_2_b_0\npc_2_b_0:\n  br label %pc_1_b_0\nbail:\n  ret i64 7",
                )
            ),
            "x86_64",
            None,
        )[0],
        "unguarded cycle",
    )
    expect_fail(
        "p3_table_over_512",
        verify_pass3_aot(
            parse_ir_text(p3_x64.replace("[1 x %struct.LLVMIRAotEntry]", "[513 x %struct.LLVMIRAotEntry]").replace("constant i32 1", "constant i32 513")),
            "x86_64",
            None,
        )[0],
        "out of allowed range [1, 512]",
    )
    _sm_loop = (
        "v1_pc_0_vec_outer:\n"
        "  %vgt = icmp ugt i64 %m, 256\n"
        "  %vchk = select i1 %vgt, i64 256, i64 %m\n"
        "  br label %v1_pc_0_vec_inner\n"
        "v1_pc_0_vec_inner:\n"
        "  %vk = phi i64 [ 0, %v1_pc_0_vec_outer ], [ %vkn, %v1_pc_0_vec_inner ]\n"
        "  %vf = fadd double 1.0, 2.0\n"
        "  %vkn = add nuw nsw i64 %vk, 1\n"
        "  %vkm = icmp ult i64 %vkn, %vchk\n"
        "  br i1 %vkm, label %v1_pc_0_vec_inner, label %v1_pc_0_vec_olatch\n"
        "v1_pc_0_vec_olatch:\n"
        "  br label %pc_0_entry\n"
        "bail:\n  ret i64 7"
    )
    p3_sm = p3_x64.replace("bail:\n  ret i64 7", _sm_loop)
    expect_pass("p3_strip_mined_inner_ok", verify_pass3_aot(parse_ir_text(p3_sm), "x86_64", None)[0])
    expect_fail(
        "p3_strip_mined_inner_fast_math_reject",
        verify_pass3_aot(parse_ir_text(p3_sm.replace("fadd double", "fadd fast double")), "x86_64", None)[0],
        "unguarded cycle",
    )
    expect_fail(
        "p3_strip_mined_inner_select_fast_reject",
        verify_pass3_aot(
            parse_ir_text(p3_sm.replace("%vf = fadd double 1.0, 2.0", "%vf = select fast i1 true, double 1.0, double 2.0")),
            "x86_64",
            None,
        )[0],
        "unguarded cycle",
    )
    expect_fail(
        "p3_strip_mined_inner_fneg_contract_reject",
        verify_pass3_aot(
            parse_ir_text(p3_sm.replace("%vf = fadd double 1.0, 2.0", "%vf = fneg contract double 1.0")),
            "x86_64",
            None,
        )[0],
        "unguarded cycle",
    )
    expect_fail(
        "p3_strip_mined_inner_phi_nsz_reject",
        verify_pass3_aot(
            parse_ir_text(p3_sm.replace("%vf = fadd double 1.0, 2.0", "%vf = phi nsz double [ 0.0, %v1_pc_0_vec_outer ], [ 1.0, %v1_pc_0_vec_inner ]")),
            "x86_64",
            None,
        )[0],
        "unguarded cycle",
    )
    expect_fail(
        "p3_strip_mined_inner_fpext_nnan_reject",
        verify_pass3_aot(
            parse_ir_text(p3_sm.replace("%vf = fadd double 1.0, 2.0", "%vf = fpext nnan float 1.0 to double")),
            "x86_64",
            None,
        )[0],
        "unguarded cycle",
    )
    expect_fail(
        "p3_strip_mined_inner_fptrunc_arcp_reject",
        verify_pass3_aot(
            parse_ir_text(p3_sm.replace("%vf = fadd double 1.0, 2.0", "%vf = fptrunc arcp double 1.0 to float")),
            "x86_64",
            None,
        )[0],
        "unguarded cycle",
    )
    expect_fail(
        "p3_strip_mined_inner_volatile_reject",
        verify_pass3_aot(parse_ir_text(p3_sm.replace("%vf = fadd double 1.0, 2.0", "%vf = load volatile double, ptr %vm, align 8")), "x86_64", None)[0],
        "unguarded cycle",
    )

    # --- 5. simd-prims positive & negative tests ---
    _vec_stmt = {
        "i8":  "  %v = load <16 x i8>, ptr %a, align 1\n",
        "f32": "  %v = load <4 x float>, ptr %a, align 4\n",
        "f64": "  %v = load <2 x double>, ptr %a, align 8\n",
        "i32": "  %v = load <4 x i32>, ptr %a, align 4\n",
    }
    simd_good_ll = (
        'target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"\n'
        'target triple = "x86_64-unknown-linux-gnu"\n'
        + "".join(
            f"define dso_local i64 @{fn}(ptr %a) {{\nentry:\n"
            + _vec_stmt.get(SIMD_PER_FN_VEC_REQ.get(fn, ""), "")
            + "  ret i64 0\n}\n"
            for fn in SIMD_EXPECTED_EXPORTS
        )
    )
    expect_pass("simd_x64_valid", verify_simd_prims_ll(parse_ir_text(simd_good_ll), "x86_64", True)[0])
    expect_fail(
        "simd_missing_export",
        verify_simd_prims_ll(parse_ir_text(simd_good_ll.replace("@llvmir_simd_f32_hash", "@other_fn")), "x86_64", True)[0],
        "Missing required SIMD kernel export `@llvmir_simd_f32_hash`",
    )
    expect_fail(
        "simd_vm_callback",
        verify_simd_prims_ll(parse_ir_text(simd_good_ll + "\ndeclare void @llvmir_rt_generic(ptr)\n"), "x86_64", True)[0],
        "forbidden VM callback `@llvmir_rt_generic`",
    )
    expect_fail(
        "simd_single_fn_scalar",
        verify_simd_prims_ll(
            parse_ir_text(
                simd_good_ll.replace(
                    "@llvmir_simd_f32_div_array(ptr %a) {\nentry:\n  %v = load <4 x float>, ptr %a, align 4\n",
                    "@llvmir_simd_f32_div_array(ptr %a) {\nentry:\n  %v = load float, ptr %a, align 4\n",
                )
            ),
            "x86_64",
            True,
        )[0],
        "SIMD kernel `@llvmir_simd_f32_div_array` went scalar",
    )
    expect_fail(
        "simd_no_vectors",
        verify_simd_prims_ll(parse_ir_text(simd_good_ll.replace("<16 x i8>", "i8")), "x86_64", True)[0],
        "Expected <16 x i8> vector operations",
    )
    expect_pass(
        "simd_no_vectors_allowed_when_off",
        verify_simd_prims_ll(parse_ir_text(simd_good_ll.replace("<16 x i8>", "i8")), "x86_64", False)[0],
    )
    a64_elf_dis = "cmeq v0.16b, v0.16b, v1.16b\nfadd v0.4s, v0.4s, v1.4s\nfmul v0.4s, v0.4s, v1.4s\nfadd v0.2d, v0.2d, v1.2d\nfcvtl v0.2d, v0.2s\nadd v0.4s, v0.4s, v1.4s\n"
    a64_macho_dis = "cmeq.16b\tv0, v0, v1\nfadd.4s\tv0, v0, v1\nfmul.4s\tv0, v0, v1\nfadd.2d\tv0, v0, v1\nfcvtl\tv0, v0\nadd.4s\tv0, v0, v1\n"
    expect_pass("simd_a64_elf_disasm", _verify_simd_prims_disasm(a64_elf_dis, "aarch64")[0])
    expect_pass("simd_a64_macho_disasm", _verify_simd_prims_disasm(a64_macho_dis, "aarch64")[0])
    expect_fail(
        "simd_a64_macho_missing_fadd4s",
        _verify_simd_prims_disasm(a64_macho_dis.replace("fadd.4s", "fsub.4s"), "aarch64")[0],
        "missing expected vector instruction `fadd.4s`",
    )

    print(f"verify_ir --self-test: {passed} passed, {failed} failed")
    return 0 if failed == 0 else 1


# =========================================================================
# Real-artifact mutation testing (--mutate-real)
# =========================================================================

def run_mutate_real(args: argparse.Namespace) -> int:
    text = open(args.input, "r", encoding="utf-8").read()
    mutations: List[Tuple[str, str, str, str]] = []  # (name, kind='ll'|'hdr', content, expected_sub)

    if args.mode == "pass1-native":
        cc = "ghccc" if args.arch == "x86_64" else "preserve_nonecc"
        mutations.extend([
            ("drop_musttail", "ll", text.replace(f"musttail call {cc}", f"tail call {cc}", 1), "must be `musttail`"),
            ("corrupt_handler_cc", "ll", re.sub(rf"define internal {cc} i64 (@vm_h_\w+)", r"define internal ccc i64 \1", text, count=1), f"expected `{cc}`"),
            ("drop_indirect_cc", "ll", re.sub(rf"musttail call {cc} i64 (%[A-Za-z0-9_.$]+)\(", r"call i64 \1(", text, count=1), "not allowlisted"),
            ("corrupt_dispatch_null", "ll", text.replace("ptr @vm_h_0_", "ptr null ; @vm_h_0_", 1), "is null"),
            ("inject_alloca", "ll", re.sub(r"(define internal [^\n]+@vm_h_\w+[^\n]*\{\n[^\n]*:\n)", r"\1  %bad_alloca = alloca i64\n", text, count=1), "forbidden `alloca`"),
            ("inject_hb_nsw", "ll", re.sub(r"(define internal [^\n]+@vm_h_\w+[^\n]*\{\n[^\n]*:\n)", r"\1  %hb = load i32, ptr @ioHeartbeatPollCountdown, align 4\n  %hd = sub nsw i32 %hb, 1\n  store i32 %hd, ptr @ioHeartbeatPollCountdown, align 4\n", text, count=1), "forbidden `nsw`"),
            ("inject_op224_handler", "ll", re.sub(r"@vm_h_0_([A-Za-z0-9_]+_s0)", r"@vm_h_224_\1", text), "forbidden inline Pass 1 handler @vm_h_224_"),
        ])
        if "store ptr null, ptr %p_cje" in text:
            mutations.append((
                "drop_aot_e0_jit_out_clear",
                "ll",
                text.replace("store ptr null, ptr %p_cje", "store ptr %aot_fn, ptr %p_cje", 1),
                "entry block must clear st->jitOutEntry",
            ))
        if "store ptr null, ptr %p_je" in text:
            mutations.append((
                "drop_jit_thunk_out_clear",
                "ll",
                text.replace("store ptr null, ptr %p_je,", "; dropped clear", 1),
                "without clearing `store ptr null`",
            ))
    elif args.mode == "pass1-wasm":
        mutations.extend([
            ("inject_nounwind_fn", "ll", text.replace(") {", ") nounwind {", 1), "forbidden `nounwind`"),
            ("inject_nounwind_grp", "ll", text + "\nattributes #99 = { nounwind }\n", "attribute group #99"),
            ("inject_hb_sub_nsw", "ll", re.sub(r"sub i32 (%[A-Za-z0-9_.$]+), 1", r"sub nsw i32 \1, 1", text, count=1), "forbidden `nsw`"),
            ("corrupt_switch_tos", "ll", re.sub(r"i32 256, label %h_op0_s1_0", "i32 256, label %h_op0_s0_0", text, count=1), "without expected `_s1`"),
            (
                "drop_switch_case",
                "ll",
                re.sub(r"^\s*i32 \d+, label %[A-Za-z0-9_.$]+\r?\n", "", text, count=1, flags=re.M),
                "must cover all 468" if args.canonical else "opcode sets differ",
            ),
        ])
    elif args.mode == "pass2-stencils":
        if args.arch == "x86_64":
            mutations.append(("drop_rbp_clobber", "ll", text.replace(",={rbp}", "", 1), "={rbp}"))
        else:
            mutations.append(("drop_x21_clobber", "ll", text.replace(",={x21}", "", 1), "={x21}"))
        if args.header:
            htxt = open(args.header, "r", encoding="utf-8").read()
            mutations.append((
                "drop_cold_companion",
                "hdr",
                re.sub(r"(ST_[A-Z0-9_]+_COLD(?:_S[01])?)\s*\},", "0xFFFFU },", htxt, count=1),
                "cold_companion == 0xFFFFU",
            ))
            if args.arch == "aarch64":
                mutations.append((
                    "inject_tstbr14_cold",
                    "hdr",
                    htxt.replace("RELOC_A64_CONDBR19, HOLE_COLD", "RELOC_A64_TSTBR14, HOLE_COLD", 1),
                    "RELOC_A64_TSTBR14 targeting HOLE_COLD",
                ))
            if args.jit_inc:
                jtxt = open(args.jit_inc, "r", encoding="utf-8").read()
                mutations.append((
                    "drop_pic_miss_out_entry_clear",
                    "jit",
                    re.sub(
                        r"(llvmir_rt_jit_pic_miss\s*\([^)]*\)\s*\{[\s\S]*?)st->jitOutEntry\s*=\s*NULL;",
                        r"\1/* dropped */",
                        jtxt,
                        count=1,
                    ),
                    "llvmir_rt_jit_pic_miss` missing `st->jitOutEntry = NULL;`",
                ))
    elif args.mode == "pass3-aot":
        mutations.extend([
            ("trunc_ext_b", "ll", text.replace("%ext_b = phi i64", "%ext_b = phi i32", 1), "`%ext_b` must be `i64`"),
            ("drop_ret_top_guard", "ll", text.replace("%rt_empty = icmp eq i32 %d, 0\n  br i1 %rt_empty, label %bail_generic,", "%rt_empty = icmp eq i32 %d, 99\n  br i1 %rt_empty, label %bail_generic,", 1), "`op_ret_top:` missing"),
            ("allow_253_94", "ll", text.replace("%st_ret = or i1 %st_r93, %st_252_94", "%st_ret = or i1 %st_r93, %st_r94", 1), "reject (253, 94)"),
            ("drop_epoch_cmp", "ll", text.replace("%same_ep = icmp eq i64 %ep0, %ep1", "%same_ep = icmp eq i64 %ep0, %ep0", 1), "missing g_aot_epoch"),
        ])
        if args.target == "wasm64":
            mutations.append(("inject_wasm_nounwind", "ll", text + "\nattributes #99 = { nounwind }\n", "attribute group #99"))
            mutations.append(("inject_wasm_hb_nsw", "ll", re.sub(r"sub i32 (%[A-Za-z0-9_.$]+), 1", r"sub nsw i32 \1, 1", text, count=1), "forbidden `nsw`"))
        else:
            mutations.append(("drop_volatile_limp", "ll", text.replace("load volatile ptr, ptr %vm_limp", "load ptr, ptr %vm_limp", 1), "non-volatile load of %vm_limp"))
    elif args.mode == "simd-prims":
        mutations.extend([
            ("drop_export", "ll", text.replace("@llvmir_simd_f32_hash(", "@llvmir_simd_f32_hash_renamed(", 1), "Missing required SIMD kernel export"),
            ("inject_vm_cb", "ll", text + "\ndeclare void @llvmir_rt_generic(ptr)\n", "forbidden VM callback"),
            ("inject_setjmp", "ll", text + "\ndeclare i32 @setjmp(ptr)\n", "forbidden `setjmp`"),
        ])

    passed = 0
    failed = 0
    for mname, kind, mtxt, expected_sub in mutations:
        if kind == "hdr":
            orig = open(args.header, "r", encoding="utf-8").read()
        elif kind == "jit":
            orig = open(args.jit_inc, "r", encoding="utf-8").read()
        else:
            orig = text
        if mtxt == orig:
            failed += 1
            print(f"MUTATE-REAL FAIL (mutation '{mname}' did not modify file!)", file=sys.stderr)
            continue
        if kind == "hdr":
            errs, _ = verify_pass2_stencils_header(mtxt, args.arch)
        elif kind == "jit":
            htxt_clean = open(args.header, "r", encoding="utf-8").read()
            errs, _ = verify_pass2_stencils_header(htxt_clean, args.arch, mtxt)
        else:
            mod = parse_ir_text(mtxt)
            if args.mode == "pass1-native":
                errs, _ = verify_pass1_native(mod, args.arch, args.canonical)
            elif args.mode == "pass1-wasm":
                errs, _ = verify_pass1_wasm(mod, args.canonical)
            elif args.mode == "pass2-stencils":
                errs, _ = verify_pass2_stencils_ll(mod, args.arch)
            elif args.mode == "simd-prims":
                errs, _ = verify_simd_prims_ll(mod, args.target, not args.no_simd)
            else:
                errs, _ = verify_pass3_aot(mod, args.target, args.canonical)
        if errs and any(expected_sub in e for e in errs):
            passed += 1
        else:
            failed += 1
            print(f"MUTATE-REAL FAIL ({mname}): expected '{expected_sub}', got {errs}", file=sys.stderr)

    print(f"verify_ir --mutate-real [{args.mode}]: {passed} caught, {failed} missed")
    return 0 if failed == 0 else 1


# =========================================================================
# CLI entry point
# =========================================================================

def main() -> int:
    ap = argparse.ArgumentParser(description="Build-time LLVM IR & Stencil Invariant Verifier for Pharo VM")
    ap.add_argument("--self-test", action="store_true", help="Run built-in positive/negative invariant tests")
    ap.add_argument("--mutate-real", action="store_true", help="Mutate real artifact in memory and assert checks fire")
    ap.add_argument("--mode", choices=["pass1-native", "pass1-wasm", "pass2-stencils", "pass3-aot", "simd-prims"])
    ap.add_argument("--arch", choices=["x86_64", "aarch64"], help="Architecture for pass1-native / pass2-stencils")
    ap.add_argument("--target", choices=["x86_64", "aarch64", "wasm64"], help="Target for pass3-aot / simd-prims")
    ap.add_argument("--canonical", default=None, help="Optional canonical.ll to cross-check derived datalayout")
    ap.add_argument("--header", default=None, help="Optional stencils_<arch>.h for pass2-stencils")
    ap.add_argument("--jit-inc", default=None, help="Optional src/llvmir/src/jit_pass2.inc for hole coverage check")
    ap.add_argument("--obj", default=None, help="Optional compiled object file for simd-prims disassembly check")
    ap.add_argument("--objdump", default=None, help="Optional llvm-objdump path for simd-prims object check")
    ap.add_argument("--no-simd", action="store_true", help="Allow scalar-only IR in simd-prims (e.g. WASM_SIMD128=OFF)")
    ap.add_argument("--stamp", default=None, help="Optional stamp file to write on PASS")
    ap.add_argument("input", nargs="?", help="Path to generated .ll file")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    if not args.mode or not args.input:
        ap.error("--mode and input .ll file are required (unless --self-test)")
    if args.mode in ("pass1-native", "pass2-stencils") and not args.arch:
        ap.error(f"--mode {args.mode} requires --arch x86_64|aarch64")
    if args.mode in ("pass3-aot", "simd-prims") and not args.target:
        ap.error(f"--mode {args.mode} requires --target x86_64|aarch64|wasm64")

    if args.mutate_real:
        return run_mutate_real(args)

    text = open(args.input, "r", encoding="utf-8").read()
    mod = parse_ir_text(text)

    errors: List[str] = []
    stats: Dict[str, int] = {}

    if args.mode == "pass1-native":
        errors, stats = verify_pass1_native(mod, args.arch, args.canonical)
    elif args.mode == "pass1-wasm":
        errors, stats = verify_pass1_wasm(mod, args.canonical)
    elif args.mode == "pass2-stencils":
        errors, stats = verify_pass2_stencils_ll(mod, args.arch)
        if args.header:
            hdr_text = open(args.header, "r", encoding="utf-8").read()
            jit_text = open(args.jit_inc, "r", encoding="utf-8").read() if args.jit_inc else None
            herrs, hstats = verify_pass2_stencils_header(hdr_text, args.arch, jit_text)
            errors.extend(herrs)
            stats.update(hstats)
    elif args.mode == "pass3-aot":
        errors, stats = verify_pass3_aot(mod, args.target, args.canonical)
    elif args.mode == "simd-prims":
        errors, stats = verify_simd_prims_ll(mod, args.target, expect_simd=not args.no_simd)
        if args.obj and args.objdump:
            oerrs, ostats = verify_simd_prims_obj(args.obj, args.target, args.objdump, expect_simd=not args.no_simd)
            errors.extend(oerrs)
            stats.update(ostats)

    label = args.mode
    if args.arch:
        label += f"/{args.arch}"
    elif args.target:
        label += f"/{args.target}"

    if errors:
        print(f"verify_ir [{label}] FAILED ({len(errors)} violation(s)) on {args.input}:", file=sys.stderr)
        for err in errors[:50]:
            print(f"  - {err}", file=sys.stderr)
        if len(errors) > 50:
            print(f"  ... ({len(errors) - 50} more)", file=sys.stderr)
        return 1

    stat_str = ", ".join(f"{k}={v}" for k, v in stats.items())
    print(f"verify_ir [{label}] OK ({stat_str})")
    if args.stamp:
        os.makedirs(os.path.dirname(os.path.abspath(args.stamp)), exist_ok=True)
        with open(args.stamp, "w", encoding="utf-8") as sf:
            sf.write(f"OK [{label}] {stat_str}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
