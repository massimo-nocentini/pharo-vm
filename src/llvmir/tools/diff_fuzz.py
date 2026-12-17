#!/usr/bin/env python3
"""diff_fuzz.py - Cross-Tier Pharo SistaV1 Differential Fuzzer.

Generates a deterministic, reproducible Pharo Smalltalk test corpus combining:
  1. Targeted high-bug-yield edge-case generators covering Spur64 SistaV1,
     Pass 1 (Native & Wasm), Pass 2 Copy-and-Patch JIT, Pass 3 Whole-Method
     AOT, and Hybrid JIT+AOT (including DEBUGVM=1 builds).
  2. A seeded random valid SistaV1 expression & block-AST fuzzer.

Executes the exact same corpus across ALL available Pharo VMs in parallel:
  - Cogit (primary reference oracle)
  - Plain Stock StackVM (secondary reference oracle, when present)
  - Native Pass 1, Pass 2 JIT (+debug), Pass 3 AOT (+debug), Hybrid (+debug)
  - WebAssembly Pass 1 & Pass 3 AOT (via node)

Verifies:
  - Intra-VM tier consistency (iteration 1 vs iteration N crossing JIT/AOT thresholds)
  - OpalCompiler bytecode/literal digest agreement across all VMs
  - Bit-exact canonical result & exception-class agreement against Cogit
  - Tier engagement proof via LLVMIR_JIT_STATS=1 / LLVMIR_AOT_STATS=1
  - Crash recovery (resumes batch after a crashing case and isolates it solo)
  - Automatic delta-debugging shrinking on any mismatching random AST case.
"""
import argparse
import concurrent.futures
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Sequence, Tuple


# =========================================================================
# VM discovery & configuration
# =========================================================================

@dataclass
class VMConfig:
    name: str
    path: str
    is_wasm: bool = False
    is_debug: bool = False
    is_ref: bool = False
    expect_jit: bool = False
    expect_aot: bool = False


_VM_FLAG_TOKENS = frozenset({"ref", "wasm", "jit", "aot", "debug"})


def parse_vm_spec(spec: str) -> VMConfig:
    """Parse --vm NAME=PATH[:flag1,flag2,...] into a VMConfig."""
    if "=" not in spec:
        raise ValueError(f"Invalid --vm spec {spec!r}: expected NAME=PATH[:flags]")
    name, rest = spec.split("=", 1)
    name = name.strip()
    if not name:
        raise ValueError(f"Invalid --vm spec {spec!r}: empty VM name")
    flags: Optional[set] = None
    path = rest.strip()
    if ":" in path:
        cand_path, cand_flags = path.rsplit(":", 1)
        cand_path = cand_path.strip()
        toks = [t.strip().lower() for t in cand_flags.split(",") if t.strip()]
        if toks and all(t in _VM_FLAG_TOKENS for t in toks):
            path = cand_path
            flags = set(toks)
        elif toks and os.path.isfile(cand_path) and not os.path.isfile(path):
            bad = [t for t in toks if t not in _VM_FLAG_TOKENS]
            raise ValueError(
                f"Invalid --vm flag(s) {bad!r} in {spec!r}: allowed flags are {sorted(_VM_FLAG_TOKENS)}"
            )
    path = os.path.abspath(path)
    lname = name.lower()
    if flags is not None:
        return VMConfig(
            name=name,
            path=path,
            is_wasm="wasm" in flags,
            is_debug="debug" in flags,
            is_ref="ref" in flags,
            expect_jit="jit" in flags,
            expect_aot="aot" in flags,
        )
    return VMConfig(
        name=name,
        path=path,
        is_wasm="wasm" in lname,
        is_debug=("debug" in lname or "dbg" in lname),
        is_ref=lname in ("cogit", "stack-stock"),
        expect_jit=("jit" in lname or "hybrid" in lname),
        expect_aot=("aot" in lname or "hybrid" in lname),
    )


def discover_vms(repo_root: str) -> List[VMConfig]:
    candidates = [
        VMConfig("cogit",              os.path.join(repo_root, "build/build/vm/pharo"), is_ref=True),
        VMConfig("stack-stock",        os.path.join(repo_root, "build/stack-stock/build/vm/pharo"), is_ref=True),
        VMConfig("pass1-native",       os.path.join(repo_root, "build/stack-llvm/build/vm/pharo")),
        VMConfig("pass2-jit",          os.path.join(repo_root, "build/stack-llvm-jit/build/vm/pharo"), expect_jit=True),
        VMConfig("pass2-jit-debug",    os.path.join(repo_root, "build/stack-llvm-jit-debug/build/vm/pharo"), is_debug=True, expect_jit=True),
        VMConfig("pass3-aot",          os.path.join(repo_root, "build/stack-llvm-aot/build/vm/pharo"), expect_aot=True),
        VMConfig("pass3-aot-debug",    os.path.join(repo_root, "build/stack-llvm-aot-debug/build/vm/pharo"), is_debug=True, expect_aot=True),
        VMConfig("hybrid-jit-aot",     os.path.join(repo_root, "build/stack-llvm-jit-aot/build/vm/pharo"), expect_jit=True, expect_aot=True),
        VMConfig("hybrid-jit-aot-dbg", os.path.join(repo_root, "build/stack-llvm-jit-aot-debug/build/vm/pharo"), is_debug=True, expect_jit=True, expect_aot=True),
        VMConfig("pass1-wasm",         os.path.join(repo_root, "build-wasm-llvmir/node/pharo"), is_wasm=True),
        VMConfig("pass3-wasm-aot",     os.path.join(repo_root, "build-wasm-llvmir-aot/node/pharo"), is_wasm=True, expect_aot=True),
    ]
    return [c for c in candidates if os.path.isfile(c.path) and os.access(c.path, os.X_OK)]


# =========================================================================
# Test Case representation
# =========================================================================

@dataclass
class FuzzCase:
    case_id: str
    category: str
    body: str  # Method body installed as DiffFuzzCase>>#runCase
    iters: Optional[int] = None  # Override default iteration count if needed
    stmts: Optional[List[str]] = None  # For AST delta-debugging shrinking
    ret_expr: Optional[str] = None
    temps: Optional[List[str]] = None
    stack_oracle_only: bool = False  # True when Cogit intentionally differs (e.g. raw CompiledMethod mutation without voidCogVMState)
    extra_methods: List[Tuple[str, str]] = field(default_factory=list)  # (className, methodSource)


# =========================================================================
# Targeted High-Bug-Yield Pharo/Spur64 SistaV1 Edge-Case Generators
# =========================================================================

def build_targeted_cases() -> List[FuzzCase]:
    cases: List[FuzzCase] = []

    def add(cid: str, cat: str, body: str, iters: Optional[int] = None,
            stack_oracle_only: bool = False,
            extra_methods: Optional[List[Tuple[str, str]]] = None) -> None:
        cases.append(FuzzCase(
            case_id=cid,
            category=cat,
            body=body.strip(),
            iters=iters,
            stack_oracle_only=stack_oracle_only,
            extra_methods=extra_methods or [],
        ))

    # --- 1. Read-only / immutable / OOB / special-selector fast paths ---
    add("t01_immutable_literal_array", "readonly_fastpath", """
        | arr res |
        arr := #(1 2 3).
        res := [ arr at: 1 put: 5 ] on: Error do: [ :e | e class name ].
        ^ { res. arr copy }
    """)
    add("t02_immutable_string_symbol", "readonly_fastpath", """
        | r1 r2 r3 |
        r1 := [ 'abc' at: 1 put: $z ] on: Error do: [ :e | e class name ].
        r2 := [ #hello at: 1 put: $z ] on: Error do: [ :e | e class name ].
        r3 := [ #[1 2 3] at: 1 put: 9 ] on: Error do: [ :e | e class name ].
        ^ { r1. r2. r3 }
    """)
    add("t03_bytearray_bounds_and_vals", "readonly_fastpath", """
        | ba r1 r2 r3 r4 r5 |
        ba := ByteArray new: 4.
        ba at: 1 put: 0; at: 2 put: 255.
        r1 := [ ba at: 3 put: 256 ] on: Error do: [ :e | e class name ].
        r2 := [ ba at: 3 put: -1 ] on: Error do: [ :e | e class name ].
        r3 := [ ba at: 0 ] on: Error do: [ :e | e class name ].
        r4 := [ ba at: 5 ] on: Error do: [ :e | e class name ].
        r5 := [ ba at: 1.5 ] on: Error do: [ :e | e class name ].
        ^ { ba. r1. r2. r3. r4. r5 }
    """)
    add("t04_bytestring_wide_upgrade_become", "readonly_fastpath", """
        | s r1 r2 |
        s := 'abcd' copy.
        s at: 2 put: (Character codePoint: 16r1F600).
        r1 := s class name.
        r2 := (s at: 2) codePoint.
        ^ { r1. r2. s size. (s at: 1) codePoint. (s at: 4) codePoint }
    """)
    add("t05_at_atput_oob_and_types", "readonly_fastpath", """
        | arr r1 r2 r3 r4 s |
        arr := Array with: 10 with: 20 with: 30.
        r1 := [ arr at: 0 ] on: Error do: [ :e | e class name ].
        r2 := [ arr at: 4 ] on: Error do: [ :e | e class name ].
        r3 := [ arr at: 1.5 put: 99 ] on: Error do: [ :e | e class name ].
        s := 'xyz' copy.
        r4 := [ s at: 2 put: 42 ] on: Error do: [ :e | e class name ].
        ^ { r1. r2. r3. r4. arr. s }
    """)

    # --- 2. Subclasses overriding AOT-compiled hooks ---
    add("t06_subclass_array_override", "aot_subclass", """
        | a col sum |
        a := DiffFuzzArray with: 10 with: 20 with: 30.
        col := a collect: [ :x | x + 1 ].
        sum := 0.
        a do: [ :x | sum := sum + x ].
        ^ { a size. col. sum }
    """)
    add("t06b_subclass_array_super_at_and_atput", "aot_subclass", """
        | a sum |
        a := DiffFuzzArrayPut new: 4.
        1 to: 4 do: [ :i | a basicAt: i put: i * 10 ].
        sum := 0.
        1 to: 8 do: [ :round |
            1 to: 4 do: [ :i |
                a at: i put: (a at: i) + round.
                sum := sum + (a at: i) ] ].
        ^ { sum. a at: 1. a at: 4. a basicAt: 1. a basicAt: 4 }
    """, iters=30)
    add("t07_subclass_dict_custom_assoc", "aot_subclass", """
        | d s1 s2 ks |
        d := Dictionary new.
        d add: (DiffFuzzAssoc key: #a value: 10).
        d add: (DiffFuzzAssoc key: #b value: 20).
        s1 := 0.
        d keysAndValuesDo: [ :k :v | s1 := s1 + v ].
        s2 := 0.
        d associationsDo: [ :a | s2 := s2 + a value ].
        ks := OrderedCollection new.
        d keysAndValuesDo: [ :k :v | ks add: { k. v } ].
        ^ { s1. s2. ks asArray }
    """)
    add("t08_subclass_dict_override_do", "aot_subclass", """
        | d sum |
        d := DiffFuzzDict new.
        d at: #x put: 7; at: #y put: 11.
        sum := 0.
        d keysAndValuesDo: [ :k :v | sum := sum + v ].
        ^ { sum. d size }
    """)

    # --- 3. Mutation, GC, and becomeForward: inside AOT/JIT iteration ---
    add("t09_gc_inside_aot_loops", "mutation_gc", """
        | s1 arr col inj d s2 |
        s1 := 0.
        1 to: 20 do: [ :i |
            i = 10 ifTrue: [ Smalltalk garbageCollectMost ].
            s1 := s1 + i ].
        arr := (1 to: 15) asArray.
        col := arr collect: [ :x |
            x = 7 ifTrue: [ Smalltalk garbageCollectMost ].
            x * 3 ].
        inj := arr inject: 0 into: [ :acc :x |
            x = 12 ifTrue: [ Smalltalk garbageCollectMost ].
            acc + x ].
        d := Dictionary new.
        1 to: 10 do: [ :i | d at: i put: i * 10 ].
        s2 := 0.
        d keysAndValuesDo: [ :k :v |
            k = 5 ifTrue: [ Smalltalk garbageCollectMost ].
            s2 := s2 + v ].
        ^ { s1. col. inj. s2 }
    """, iters=25)
    add("t10_dict_grow_during_iteration", "mutation_gc", """
        | d seen |
        d := Dictionary new: 4.
        1 to: 4 do: [ :i | d at: i put: i ].
        seen := 0.
        d keysAndValuesDo: [ :k :v |
            seen := seen + 1.
            k = 2 ifTrue: [
                100 to: 120 do: [ :j | d at: j put: j ] ] ].
        ^ { d size. seen >= 4. (d at: 115) }
    """)
    add("t11_become_forward_objects_and_elements", "mutation_gc", """
        | a b arr sum |
        a := Array with: 1 with: 2.
        b := Array with: 100 with: 200 with: 300.
        arr := Array with: a with: (Array with: 5).
        sum := 0.
        arr do: [ :el |
            sum := sum + el size.
            el == a ifTrue: [ a becomeForward: b ] ].
        ^ { sum. (arr at: 1) size. (arr at: 1) at: 3 }
    """)

    # --- 4. 61-bit SmallInteger boundaries & overflow ---
    add("t12_smallint_max_min_arith", "smallint_bounds", """
        | mx mn r |
        mx := SmallInteger maxVal.
        mn := SmallInteger minVal.
        r := OrderedCollection new.
        r add: (mx + 0); add: (mx + 1); add: (mx + 2); add: (mx - 1).
        r add: (mn - 0); add: (mn - 1); add: (mn - 2); add: (mn + 1).
        r add: mx negated; add: mn negated.
        r add: (mx * 2); add: (mn * 2); add: (mn * -1); add: (mx * -1).
        r add: (mx + mn); add: (mn - mx); add: (mx - mn).
        r add: (mn // -1); add: (mn quo: -1); add: (mn \\\\ -1); add: (mn rem: -1).
        r add: (mx // 2); add: (mn // 2); add: (mx \\\\ 7); add: (mn \\\\ 7).
        ^ r asArray
    """)
    add("t13_smallint_bitshift_boundaries", "smallint_bounds", """
        | r |
        r := OrderedCollection new.
        #(0 1 59 60 61 62 63 64 -1 -59 -60 -61 -64) do: [ :sh |
            r add: (1 bitShift: sh).
            r add: (-1 bitShift: sh).
            r add: (SmallInteger maxVal bitShift: sh).
            r add: (SmallInteger minVal bitShift: sh) ].
        ^ r asArray
    """)
    add("t14_fused_inc_dec_at_smallint_boundary", "smallint_bounds", """
        | x y z |
        x := SmallInteger maxVal - 2.
        y := SmallInteger minVal + 2.
        z := OrderedCollection new.
        5 timesRepeat: [
            x := x + 1.
            y := y - 1.
            z add: x; add: y ].
        ^ z asArray
    """)
    add("t15_todo_loop_smallint_overflow", "smallint_bounds", """
        | s |
        s := OrderedCollection new.
        (SmallInteger maxVal - 2) to: (SmallInteger maxVal + 2) do: [ :i | s add: i ].
        ^ s asArray
    """)
    add("t16_fused_add_temp_overflow", "smallint_bounds", """
        | a b res |
        a := SmallInteger maxVal - 5.
        b := 3.
        res := OrderedCollection new.
        4 timesRepeat: [
            a := a + b.
            res add: a ].
        ^ res asArray
    """)

    # --- 5. SmallFloat64 / BoxedFloat64 & mixed fused comparisons ---
    add("t17_float_specials_and_boxing", "float_mixed", """
        | nz pz nan inf ninf denorm r |
        pz := 0.0.
        nz := -0.0.
        nan := Float nan.
        inf := Float infinity.
        ninf := Float negativeInfinity.
        denorm := Float fminDenormalized.
        r := OrderedCollection new.
        r add: pz; add: nz; add: (pz = nz); add: (pz == nz); add: (1.0 / nz); add: (1.0 / pz).
        r add: nan; add: (nan = nan); add: (nan ~= nan); add: (nan < 1.0); add: (nan <= 1.0); add: (nan > 1.0); add: (nan >= 1.0).
        r add: (inf + 1); add: (inf - inf); add: (ninf < inf); add: (inf = inf).
        r add: denorm; add: (denorm * 2.0); add: (denorm + 0.0); add: (denorm class name).
        r add: (1.0e300 * 1.0e10); add: (1.0e-300 * 1.0e-20).
        ^ r asArray
    """)
    add("t18_mixed_smi_float_fused_branches", "float_mixed", """
        | vals out |
        vals := { 0. 1. -1. 0.0. -0.0. 1.0. 1.5. Float nan. Float infinity. Float fminDenormalized }.
        out := OrderedCollection new.
        vals do: [ :a |
            vals do: [ :b |
                | c1 c2 c3 c4 |
                c1 := (a < b) ifTrue: [ 1 ] ifFalse: [ 0 ].
                c2 := (a <= b) ifTrue: [ 2 ] ifFalse: [ 0 ].
                c3 := (a = b) ifTrue: [ 4 ] ifFalse: [ 0 ].
                c4 := (a ~= b) ifTrue: [ 8 ] ifFalse: [ 0 ].
                out add: (c1 + c2 + c3 + c4) ] ].
        ^ out asArray
    """, iters=25)
    add("t19_non_boolean_eq_mustBeBoolean", "float_mixed", """
        | o r1 r2 |
        o := DiffFuzzWeirdEq new.
        r1 := [ (o = 1) ifTrue: [ #yes ] ifFalse: [ #no ] ] on: Error do: [ :e | e class name ].
        r2 := [ (o ~= 1) ifTrue: [ #yes ] ifFalse: [ #no ] ] on: Error do: [ :e | e class name ].
        ^ { r1. r2. (o = 1). (o ~= 1) }
    """)

    # --- 6. thisContext marriage / divorce & reflection ---
    add("t20_thiscontext_tempAt_put_hot", "thiscontext", """
        | a b c blk |
        a := 10.
        b := 20.
        c := 0.
        blk := [ :delta |
            thisContext outerContext tempAt: 1 put: (a + delta).
            a ].
        1 to: 5 do: [ :i |
            blk value: i.
            c := c + a + b ].
        ^ { a. b. c }
    """)
    add("t21_thiscontext_self_temp_mutation", "thiscontext", """
        | x y |
        x := 1.
        y := 2.
        thisContext tempAt: 1 put: 42.
        thisContext tempAt: 2 put: x + 100.
        ^ { x. y. (thisContext tempAt: 1). (thisContext tempAt: 2) }
    """)
    add("t22_thiscontext_quick_ivar_guard", "thiscontext", """
        | ctx r1 r2 |
        ctx := thisContext.
        r1 := ctx sender class name.
        r2 := ctx pc isInteger.
        ^ { r1. r2. ctx method selector. ctx stackPtr >= 0. ctx receiver class name }
    """)

    # --- 7. Exceptions, non-local returns (^), ensure:, deep stack pages ---
    add("t23_nlr_from_aot_todo", "exceptions_nlr", """
        | s |
        s := 0.
        1 to: 50 do: [ :i |
            s := s + i.
            i = 17 ifTrue: [ ^ { #early. i. s } ] ].
        ^ { #late. s }
    """)
    add("t24_nlr_from_aot_collect_inject_dict", "exceptions_nlr", """
        | r1 r2 r3 r4 |
        r1 := self helperNlrCollect: #(1 2 3 4 5).
        r2 := self helperNlrInject: #(1 2 3 4 5).
        r3 := self helperNlrKvd.
        r4 := self helperNlrAssocDo.
        ^ { r1. r2. r3. r4 }
    """)
    add("t25_ensure_ifCurtailed_unwind_order", "exceptions_nlr", """
        | log res |
        log := OrderedCollection new.
        res := [
            [
                log add: #body.
                [
                    log add: #inner.
                    ZeroDivide signal
                ] ifCurtailed: [ log add: #curtailed ]
            ] ensure: [ log add: #ensure1 ]
        ] on: ZeroDivide do: [ :ex | log add: #caught. ex return: #recovered ].
        ^ { res. log asArray }
    """)
    add("t26_exception_resume_pass_retry", "exceptions_nlr", """
        | log r1 r2 tries |
        log := OrderedCollection new.
        r1 := [
            [
                | v |
                v := Notification signal: 'hi'.
                log add: v.
                v + 1
            ] on: Notification do: [ :ex | log add: #inner. ex pass ]
        ] on: Notification do: [ :ex | log add: #outer. ex resume: 41 ].
        tries := 0.
        r2 := [
            tries := tries + 1.
            tries < 3 ifTrue: [ ZeroDivide signal ].
            tries * 10
        ] on: ZeroDivide do: [ :ex | ex retry ].
        ^ { r1. r2. log asArray }
    """)
    add("t27_block_cannot_return", "exceptions_nlr", """
        | blk |
        blk := self helperEscapedReturnBlock.
        ^ [ blk value ] on: Error do: [ :e | e class name ]
    """)
    add("t28_deep_recursion_stack_pages", "exceptions_nlr", """
        ^ self helperRecurse: 2200 acc: 0
    """, iters=10)

    # --- 8. Polymorphic sends (1->2->N->mega), DNU, perform:, send_dyn, super ---
    add("t29_pic_to_megamorphic_and_become", "poly_sends", """
        | objs out x y |
        x := DiffFuzzCase new.
        y := DiffFuzzSub new.
        objs := { 1. 2.5. 'ab'. #(1 2 3). #[4 5]. (1@2). true. nil. (Dictionary with: #a -> 1). x }.
        out := OrderedCollection new.
        1 to: 3 do: [ :round |
            round = 2 ifTrue: [ x becomeForward: y ].
            round = 3 ifTrue: [ DiffFuzzCase adoptInstance: x ].
            objs do: [ :o | out add: o printString size ].
            out add: x polyVal ].
        ^ out asArray
    """)
    add("t30_dnu_and_perform_all_arities", "poly_sends", """
        | p r0 r1 r2 r3 r4 |
        p := DiffFuzzDNU new.
        r0 := p perform: #fooBarBaz.
        r1 := p perform: #foo: with: 10.
        r2 := p perform: #foo:bar: with: 10 with: 20.
        r3 := p perform: #foo:bar:baz: withArguments: #(1 2 3).
        r4 := self helperSendDyn: 1 a2: 2 a3: 3 a4: 4 a5: 5 a6: 6.
        ^ { r0. r1. r2. r3. r4 }
    """)
    add("t31_super_send_chain", "poly_sends", """
        | sub |
        sub := DiffFuzzSub new.
        ^ { sub polyVal. sub superVal }
    """)

    # --- 9. 64-bit multi-byte extA/extB, remote temp vectors (251/252/253+93/94), nested closures ---
    add("t32_extB_large_neg_pos_ints_in_closures", "ext_remote_closures", """
        | b1 b2 b3 s |
        b1 := [ :x | x + -1000000 + 2000000 - -5000000000 ].
        b2 := [ :x | x - 16r123456789A + -16r76543210F ].
        s := 0.
        1 to: 10 do: [ :i | s := s + (b1 value: i) + (b2 value: i) ].
        b3 := [ :a :b | a + b + -999999999999 ].
        ^ { s. (b3 value: 100 value: 200) }
    """)
    add("t33_remote_temp_251_252_253_93_94", "ext_remote_closures", """
        | a b c f1 f2 f3 r1 r2 r3 |
        a := 0.
        b := 10.
        c := 100.
        "Pattern (252, 94): store remote temp and return top"
        f1 := [ :x | a := a + x ].
        "Pattern (253, 93): popStore remote temp and return nil"
        f2 := [ :x | b := b + x. nil ].
        "Nested closure mutating shared remote vector"
        f3 := [ :x | [ :y | c := c + x + y. c ] value: x * 2 ].
        r1 := (1 to: 10) collect: f1.
        1 to: 10 do: f2.
        r2 := (1 to: 5) collect: f3.
        "Remote temp with store followed by another op in AOT to:do:"
        1 to: 10 do: [ :i | a := a + i. b := b - 1 ].
        r3 := (1 to: 10) inject: 0 into: [ :acc :x | acc + x ].
        ^ { a. b. c. r1. r2. r3 }
    """)
    # Build >265 distinct literals to force SistaV1 extA prefix on pushLiteral & send
    lit_stmts = "\n".join(f"        sum := sum + ('lit_{i:03d}' size)." for i in range(270))
    add("t34_extA_over_256_literals", "ext_remote_closures", f"""
        | sum |
        sum := 0.
{lit_stmts}
        ^ sum
    """, iters=25)
    # Build >265 distinct literals BEFORE a FullBlockClosure capturing copied + remote outer temps
    # (forces extA 224 + pushFullClosure 249 with literal index >= 256 and outer-context marriage)
    lit_stmts_cl = "\n".join(f"        sum := sum + ('cl_lit_{i:03d}' size)." for i in range(270))
    add("t34b_extA_over_256_literals_full_closure", "ext_remote_closures", f"""
        | sum copied remote blk hasExtAFcl m |
        sum := 0.
{lit_stmts_cl}
        copied := 7.
        remote := 10.
        blk := [ :x |
            remote := remote + x.
            copied + remote + (thisContext sender tempAt: 1) ].
        1 to: 5 do: [ :i | sum := sum + (blk value: i) ].
        m := thisContext method.
        hasExtAFcl := (m initialPC to: m endPC - 2) anySatisfy: [ :pc |
            (m at: pc) = 224 and: [ (m at: pc + 2) = 249 ] ].
        hasExtAFcl ifFalse: [ self error: 'Expected extA+pushFullClosure opcode pair (224 + 249)' ].
        ^ {{ sum. remote. hasExtAFcl }}
    """, iters=25)
    # Build a long jump (>260 bytecode bytes)
    long_branch_body = "\n".join(f"            x := x + {i % 7 + 1}." for i in range(95))
    add("t35_long_forward_backward_jumps", "ext_remote_closures", f"""
        | x i |
        x := 0.
        i := 0.
        [ i < 4 ] whileTrue: [
            i := i + 1.
            (i bitAnd: 1) = 1 ifTrue: [
{long_branch_body}
            ] ifFalse: [
                x := x - 1
            ] ].
        ^ x
    """, iters=25)

    # --- 10. Dynamic bytecode/literal mutation & Hybrid recursive tier-up ---
    add("t36_dynamic_method_recompile_epoch", "dynamic_code", """
        | r1 r2 r3 |
        DiffFuzzCase installQuiet: 'dynTarget ^ 111'.
        r1 := 0.
        25 timesRepeat: [ r1 := r1 + self dynTarget ].
        DiffFuzzCase installQuiet: 'dynTarget ^ 222'.
        r2 := 0.
        25 timesRepeat: [ r2 := r2 + self dynTarget ].
        DiffFuzzCase installQuiet: 'dynTarget ^ 333'.
        r3 := self dynTarget.
        ^ { r1. r2. r3 }
    """, iters=5)
    add("t37_dynamic_literal_at_put_epoch", "dynamic_code", """
        | m r1 r2 |
        DiffFuzzCase installQuiet: 'dynLitTarget ^ 1000000000000'.
        r1 := 0.
        25 timesRepeat: [ r1 := r1 + self dynLitTarget ].
        m := DiffFuzzCase >> #dynLitTarget.
        m literalAt: 1 put: 2000000000000.
        r2 := 0.
        25 timesRepeat: [ r2 := r2 + self dynLitTarget ].
        ^ { r1. r2 }
    """, iters=5, stack_oracle_only=True)
    add("t37b_dynamic_bytecode_at_put_epoch", "dynamic_code", """
        | m r1 r2 pc |
        DiffFuzzCase installQuiet: 'dynBcTarget ^ 0 + 10'.
        r1 := 0.
        25 timesRepeat: [ r1 := r1 + self dynBcTarget ].
        m := DiffFuzzCase >> #dynBcTarget.
        "Patch SistaV1 pushConstantZero (80) -> pushConstantOne (81) in-place"
        pc := m initialPC.
        [ pc <= m endPC and: [ (m at: pc) ~= 80 ] ] whileTrue: [ pc := pc + 1 ].
        (pc <= m endPC and: [ (m at: pc) = 80 ]) ifTrue: [ m at: pc put: 81 ].
        r2 := 0.
        25 timesRepeat: [ r2 := r2 + self dynBcTarget ].
        ^ { r1. r2 }
    """, iters=5, stack_oracle_only=True)
    add("t38_hybrid_recursive_fib_tierup", "dynamic_code", """
        ^ self helperFib: 18
    """, iters=25)

    # --- 11. Quick ivars, marker primitives, and cooperative interrupts ---
    add("t39_quick_ivars_and_markers", "quick_prims_interrupts", """
        | o |
        o := DiffFuzzCase new.
        o setIvs: 11 b: 22 c: 33.
        ^ { o getIv1. o getIv2. o getIv3. o retSelf == o. o retTrue. o retFalse. o retNil }
    """)
    add("t40_fork_yield_semaphore_in_loop", "quick_prims_interrupts", """
        | sem log p |
        sem := Semaphore new.
        log := OrderedCollection new.
        p := [
            1 to: 5 do: [ :i |
                log add: (#bg -> i).
                Processor yield ].
            sem signal
        ] forkAt: Processor activePriority.
        1 to: 5 do: [ :i |
            log add: (#fg -> i).
            Processor yield ].
        sem wait.
        ^ { log size. (log count: [ :a | a key = #bg ]). (log count: [ :a | a key = #fg ]) }
    """, iters=10)
    add("t41_aot_point_at_and_collection_mix", "aot_core", """
        | pts sum d col |
        pts := (1 to: 20) collect: [ :i | i @ (i * 2) ].
        sum := pts inject: 0 into: [ :acc :pt | acc + pt x + pt y ].
        d := Dictionary new.
        1 to: 15 do: [ :i | d at: ('k', i printString) put: i * i ].
        col := OrderedCollection new.
        d keysAndValuesDo: [ :k :v | col add: v ].
        ^ { sum. (col inject: 0 into: [ :a :b | a + b ]). ((10 @ 20) + (3 @ 4)) }
    """)
    add("t42_string_prim_fastpaths", "aot_core", """
        | s1 s2 s3 idx cmp |
        s1 := 'abcdefghij' copy.
        s2 := 'abcdxyz' copy.
        s3 := '0123456789' copy.
        s3 replaceFrom: 3 to: 6 with: s1 startingAt: 2.
        idx := s1 indexOf: $f startingAt: 1.
        cmp := s1 < s2.
        ^ { s3. idx. cmp. s1 = 'abcdefghij'. (s1 beginsWith: 'abcd'). (s1 endsWith: 'hij') }
    """)
    add("t43_resumed_exception_in_aot_loops", "exceptions_nlr", """
        | col inj |
        col := [
            (1 to: 10) collect: [ :x |
                x = 5 ifTrue: [ (Notification signal: 'c') + x ] ifFalse: [ x * 2 ] ]
        ] on: Notification do: [ :ex | ex resume: 100 ].
        inj := [
            #(1 2 3 4 5 6) inject: 0 into: [ :acc :x |
                x = 4 ifTrue: [ acc + (Notification signal: 'i') ] ifFalse: [ acc + x ] ]
        ] on: Notification do: [ :ex | ex resume: 1000 ].
        ^ { col. inj }
    """)
    add("t44_heavy_largeinteger_arith", "largeint", """
        | f50 f30 q r g sh |
        f50 := 50 factorial.
        f30 := 30 factorial.
        q := f50 // f30.
        r := f50 \\\\ (f30 + 7).
        g := (f50 + f30) gcd: (f30 * 1234567).
        sh := ((f30 bitShift: 70) bitShift: -35) bitXor: (f30 bitAnd: 16rFFFFFFFFFFFFFFFF).
        ^ { f50. q. r. g. sh. (f50 quo: (f30 negated)). (f50 rem: (f30 negated)) }
    """, iters=20)
    add("t45_string_hash_consistency", "string_hash", """
        | strs |
        strs := { ''. 'a'. 'ab'. 'abc'. 'abcdefgh'. 'The quick brown fox jumps over the lazy dog'. #hello. #foo:bar:baz: }.
        ^ strs collect: [ :s | s hash ]
    """)
    add("t46_float_print_read_roundtrip", "float_mixed", """
        | fs |
        fs := { 0.0. -0.0. 1.0. -1.5. 3.141592653589793. 1.0e20. 1.0e-20. Float fminDenormalized }.
        ^ fs collect: [ :f |
            | ps |
            ps := f printString.
            { ps. (Float readFrom: ps readStream) } ]
    """, iters=20)
    add("t47_valueWithin_interrupt_in_aot_loop", "quick_prims_interrupts", """
        | hit |
        hit := [
            | s |
            s := 0.
            1 to: 50000000 do: [ :i | s := s + i ].
            #finished
        ] valueWithin: 15 milliSeconds onTimeout: [ #timedOut ].
        ^ hit
    """, iters=2)

    # --- 12. Stage 2: inject:into: 5-op fast loop, Point +/-, CleanBlockClosure, superinstructions ---
    add("t48_stage2_inject_into_all_ops_and_edge_cases", "stage2_aot", """
        | big arr s1 s2 s3 s4 s5 ov1 ov2 ov3 mix sh1 sh2 sh3 |
        big := (1 to: 70000) asArray.
        s1 := big inject: 0 into: [ :s :x | s + x ].
        arr := #(3 5 7 11 13).
        s2 := arr inject: 10 into: [ :s :x | x + s ].
        s3 := arr inject: 100 into: [ :s :x | s - x ].
        s4 := arr inject: 2 into: [ :s :x | s * x ].
        s5 := arr inject: 2 into: [ :s :x | x * s ].
        ov1 := { 1. 2. 3 } inject: (SmallInteger maxVal - 2) into: [ :s :x | s + x ].
        ov2 := { 1. 2. 3 } inject: (SmallInteger minVal + 2) into: [ :s :x | s - x ].
        ov3 := { 2. 2. 2 } inject: (SmallInteger maxVal // 3) into: [ :s :x | s * x ].
        mix := { 1. 2. 3.5. 4 } inject: 0 into: [ :s :x | s + x ].
        sh1 := arr inject: 99 into: [ :s :x | 0 ].
        sh2 := arr inject: 99 into: [ :s :x | s ].
        sh3 := arr inject: 99 into: [ :s :x | x ].
        ^ { s1. s2. s3. s4. s5. ov1. ov2. ov3. mix. sh1. sh2. sh3 }
    """, iters=20)
    add("t49_stage2_point_add_sub_fastpath", "stage2_aot", """
        | p1 p2 p3 p4 p5 p6 p7 p8 p9 |
        p1 := (10 @ 20) + (3 @ -7).
        p2 := (10 @ 20) - (3 @ -7).
        p3 := (SmallInteger maxVal @ 1) + (5 @ 2).
        p4 := (1 @ SmallInteger minVal) - (2 @ 5).
        p5 := (1.5 @ 2) + (3 @ 4.25).
        p6 := (5.5 @ 2.0) - (1.5 @ 3).
        p7 := (10 @ 20) + 5.
        p8 := (10 @ 20) - 5.
        p9 := (10 @ 20) + 1.5.
        ^ { p1. p2. p3. p4. p5. p6. p7. p8. p9 }
    """)
    add("t50_stage2_clean_block_closures", "stage2_clean_blocks", """
        | b0 b1 b2 e1 e2 e3 col inj |
        b0 := [ 42 ].
        b1 := [ :x | x * 3 + 1 ].
        b2 := [ :a :b | a * 10 + b ].
        e1 := [ b1 value ] on: Error do: [ :e | e class name ].
        e2 := [ b0 value: 1 ] on: Error do: [ :e | e class name ].
        e3 := [ b1 value: 1 value: 2 ] on: Error do: [ :e | e class name ].
        col := #(1 2 3 4 5) collect: [ :x | x + 10 ].
        inj := #(1 2 3 4 5) inject: 0 into: [ :s :x | s + x ].
        ^ { b0 value. (b1 value: 7). (b2 value: 3 value: 4). e1. e2. e3. col. inj }
    """)
    add("t51_stage2_fused_is_nil_and_dup_is_nil", "stage2_superinsns", """
        | vals out fwd r1 r2 x |
        vals := { nil. 0. false. true. #sym. Object new }.
        out := OrderedCollection new.
        vals do: [ :v |
            nil.
            out add: (v ifNil: [ 1 ] ifNotNil: [ :u | u class name ]).
            out add: (v ifNotNil: [ 2 ] ifNil: [ 3 ]).
            out add: (v == nil ifTrue: [ 4 ] ifFalse: [ 5 ]).
            out add: (v == nil ifFalse: [ 6 ] ifTrue: [ 7 ]) ].
        fwd := Array with: 1.
        fwd becomeForward: nil.
        r1 := fwd ifNil: [ #fwdNil ] ifNotNil: [ #fwdNotNil ].
        r2 := fwd ifNotNil: [ :u | u ] ifNil: [ #dupFwdNil ].
        x := SmallInteger minVal.
        ^ { out asArray. r1. r2. (x - 1). (10 - 1) }
    """)
    add("t52_stage2_fused_ivar_temp_ret_and_send0", "stage2_superinsns", """
        | o ctx t1 r1 r2 r3 |
        o := DiffFuzzCase new.
        o setIvs: 101 b: 202 c: 303.
        t1 := o.
        ctx := thisContext.
        r1 := { o getIv1. t1 getIv2. self retSelf == self. self retTrue. self retFalse. self retNil }.
        r2 := [ nil ] value.
        r3 := { ctx receiver == self. ctx method selector }.
        ^ { r1. r2. r3 }
    """)
    add("t53_stage2_opal_compile_roundtrip", "stage2_superinsns", """
        | cm1 cm2 |
        cm1 := OpalCompiler new source: 'm1: x | t | t := x ifNil: [ 0 ] ifNotNil: [ :v | v + 1 ]. ^ t'; compile.
        cm2 := OpalCompiler new source: 'm2: a | s | s := 0. 1 to: a size do: [ :i | s := s + (a at: i) ]. ^ s'; compile.
        ^ { cm1 numArgs. cm1 numTemps. cm2 numArgs. cm2 numTemps }
    """, iters=10)

    # --- Stage 3: Single-Source Auto-Vectorized SIMD Primitives ---
    add("t54_stage3_simd_string_compare_and_collation", "stage3_simd", """
        | ciOrder revOrder out s1 s2 sA sa w1 |
        ciOrder := String newCaseInsensitiveOrder.
        revOrder := ByteArray new: 256.
        1 to: 256 do: [ :i | revOrder at: i put: 256 - i ].
        out := OrderedCollection new.
        #(0 1 7 15 16 17 31 32 33 63 64 65 2050 4096) do: [ :len |
            s1 := String new: len withAll: $m.
            s2 := s1 copy.
            out add: (s1 = s2).
            out add: (s1 compareWith: s2 collated: ciOrder).
            out add: (s1 compareWith: s2 collated: revOrder).
            len > 0 ifTrue: [
                s2 at: len put: $n.
                out add: (s1 compareWith: s2 collated: ciOrder).
                out add: (s1 compareWith: s2 collated: revOrder).
                out add: (s1 < s2).
                s2 at: 1 put: (Character value: 0).
                out add: (s1 compareWith: s2 collated: ciOrder).
                s2 at: 1 put: (Character value: 255).
                out add: (s1 compareWith: s2 collated: revOrder) ] ].
        "Degenerate case-only diffs (> 4 false diffs) exercising scalar switch"
        sA := String new: 100 withAll: $A.
        sa := String new: 100 withAll: $a.
        out add: (sA compareWith: sa collated: ciOrder).
        sa at: 97 put: $b.
        out add: (sA compareWith: sa collated: ciOrder).
        "ByteString vs WideString fallback & ByteString class>>compare:with:collated:"
        w1 := 'hello' asWideString.
        out add: ('hello' = w1).
        out add: (w1 = 'hello').
        out add: (ByteString compare: 'abc' with: 'abd' collated: revOrder).
        out add: (ByteString compare: 'abc' with: 'abc' collated: ciOrder).
        ^ out asArray
    """, iters=12)
    add("t55_stage3_simd_index_of_and_find_first", "stage3_simd", """
        | out s ba set0 set1 set4 set8 set9 set255 set257 e1 e2 |
        out := OrderedCollection new.
        #(0 1 15 16 17 31 32 33 63 64 65 4096) do: [ :len |
            s := String new: len withAll: $a.
            len > 0 ifTrue: [ s at: len put: $Z ].
            out add: (s indexOf: $Z startingAt: 1).
            out add: (s indexOf: $Z startingAt: (len max: 1)).
            out add: (s indexOf: $Z startingAt: len + 1).
            out add: (s indexOf: $q startingAt: 1).
            out add: (ByteString indexOfAscii: -1 inString: s startingAt: 1).
            out add: (ByteString indexOfAscii: 256 inString: s startingAt: 1).
            ba := ByteArray new: len withAll: 11.
            len > 0 ifTrue: [ ba at: len put: 250 ].
            out add: (ba indexOf: 250 startingAt: 1) ].
        s := (String new: 120 withAll: $a) , 'XYZ' , (String new: 50 withAll: $a).
        set0 := ByteArray new: 256 withAll: 0.
        set1 := set0 copy. set1 at: $Z asciiValue + 1 put: 1.
        set4 := set1 copy.
        #($W $X $Y) do: [ :c | set4 at: c asciiValue + 1 put: 1 ].
        set8 := set4 copy.
        #($P $Q $R $S) do: [ :c | set8 at: c asciiValue + 1 put: 1 ].
        set9 := set8 copy. set9 at: $T asciiValue + 1 put: 1.
        set255 := ByteArray new: 255 withAll: 1.
        set257 := ByteArray new: 257 withAll: 1.
        out add: (ByteString findFirstInString: s inSet: set0 startingAt: 1).
        out add: (ByteString findFirstInString: s inSet: set1 startingAt: 1).
        out add: (ByteString findFirstInString: s inSet: set4 startingAt: 1).
        out add: (ByteString findFirstInString: s inSet: set8 startingAt: 1).
        out add: (ByteString findFirstInString: s inSet: set9 startingAt: 1).
        out add: (ByteString findFirstInString: s inSet: set255 startingAt: 1).
        out add: (ByteString findFirstInString: s inSet: set257 startingAt: 1).
        e1 := [ ByteString indexOfAscii: 65 inString: 'abc' startingAt: 0 ] on: Error do: [ :e | e class name ].
        e2 := [ ByteString findFirstInString: 'abc' inSet: set1 startingAt: 0 ] on: Error do: [ :e | e class name ].
        out add: e1; add: e2.
        ^ out asArray
    """, iters=12)
    add("t56_stage3_simd_find_substring", "stage3_simd", r"""
        | out body manyTbl |
        out := OrderedCollection new.
        #(0 1 15 16 17 31 32 33 64 200) do: [ :pad |
            body := (String new: pad withAll: $a) , 'NeedleHere' , (String new: 20 withAll: $b).
            out add: (body findString: 'Needle' startingAt: 1 caseSensitive: true).
            out add: (body findString: 'needle' startingAt: 1 caseSensitive: false).
            out add: (body findString: 'needle' startingAt: 1 caseSensitive: true).
            out add: (body findString: 'H' startingAt: 1 caseSensitive: true).
            out add: (body findString: '' startingAt: 1 caseSensitive: true).
            out add: (body findString: 'Needle' startingAt: -5 caseSensitive: true).
            out add: (body findString: 'Missing' startingAt: 1 caseSensitive: false) ].
        "Custom matchTable mapping >4 chars to same value (exercises scalar fallback)"
        manyTbl := ByteArray new: 256.
        1 to: 256 do: [ :i | manyTbl at: i put: (i - 1) \\ 16 ].
        body := (String new: 80 withAll: $a) , 'xyz'.
        out add: (body findSubstring: 'xyz' in: body startingAt: 1 matchTable: manyTbl).
        out add: (('abc' , (Character codePoint: 16r1F600) asString , 'def') findString: 'def' startingAt: 1 caseSensitive: true).
        ^ out asArray
    """, iters=12)
    add("t57_stage3_simd_replace_overlap_immut_formats", "stage3_simd", r"""
        | out s dst src ba wa fa imm e1 e2 e3 |
        out := OrderedCollection new.
        "Disjoint byte/word/float32 copies across small, unaligned, and large (>2040B overflow) lengths"
        #(0 1 7 15 16 17 31 32 33 63 64 65 2060) do: [ :len |
            src := ByteArray new: len.
            1 to: len do: [ :i | src at: i put: (i * 7) \\ 256 ].
            dst := ByteArray new: len withAll: 0.
            dst replaceFrom: 1 to: len with: src startingAt: 1.
            out add: (dst = src) ].
        "Overlapping self-copy: forward-safe (repStart > start) across deltas 1,3,15,16,17,32"
        #(1 3 15 16 17 32) do: [ :delta |
            ba := (1 to: 80) asByteArray.
            ba replaceFrom: 1 to: 80 - delta with: ba startingAt: 1 + delta.
            out add: (ba copyFrom: 1 to: 20); add: (ba copyFrom: 61 to: 80) ].
        "Overlapping self-copy: backward shift (repStart < start) MUST match periodic forward loop"
        #(1 2 7 15 16 17) do: [ :delta |
            s := (String withAll: ((1 to: 64) collect: [ :i | Character value: 65 + ((i - 1) \\ 26) ])).
            s replaceFrom: 1 + delta to: 64 with: s startingAt: 1.
            out add: s ].
        "Self-copy with repStart == start (no-op)"
        s := 'abcdefghijklmnopqrstuvwxyz0123456789' copy.
        s replaceFrom: 5 to: 30 with: s startingAt: 5.
        out add: s.
        "WordArray / Float32Array / DoubleByteArray / cross-format ByteString<-ByteArray"
        wa := WordArray withAll: (1 to: 40).
        fa := Float32Array new: 40.
        fa replaceFrom: 1 to: 40 with: wa startingAt: 1.
        out add: (fa at: 1) isFinite; add: (fa hash).
        s := String new: 20 withAll: $x.
        s replaceFrom: 3 to: 18 with: ((65 to: 80) asByteArray) startingAt: 1.
        out add: s.
        "Immutability: empty range succeeds, non-empty raises ModificationForbidden, stop < start-1 raises SubscriptOutOfBounds"
        imm := 'immutable-string-payload' copy.
        imm beReadOnlyObject.
        imm replaceFrom: 5 to: 4 with: 'zzzz' startingAt: 1.
        e1 := [ imm replaceFrom: 1 to: 4 with: 'zzzz' startingAt: 1 ] on: Error do: [ :e | e class name ].
        e2 := [ imm replaceFrom: 5 to: 3 with: 'zzzz' startingAt: 1 ] on: Error do: [ :e | e class name ].
        "ByteString<-WideString becomeForward fallback"
        s := 'hello world' copy.
        s replaceFrom: 2 to: 4 with: ('ABC' asWideString) startingAt: 1.
        e3 := s class name.
        out add: e1; add: e2; add: e3; add: s.
        ^ out asArray
    """, iters=12)
    add("t58_stage3_simd_bytearray_equal", "stage3_simd", r"""
        | out a b |
        out := OrderedCollection new.
        #(0 1 7 15 16 17 31 32 33 63 64 65 2060) do: [ :len |
            a := ByteArray new: len.
            1 to: len do: [ :i | a at: i put: (i * 13) \\ 256 ].
            b := a copy.
            out add: (a = a); add: (a = b).
            len > 0 ifTrue: [
                b at: len put: ((b at: len) bitXor: 1).
                out add: (a = b).
                b at: len put: (a at: len).
                b at: 1 put: ((b at: 1) bitXor: 1).
                out add: (a = b) ] ].
        out add: (#[1 2 3] = #[1 2]).
        out add: (#[65 66] = 'AB').
        out add: (#[1 2] = 42).
        ^ out asArray
    """, iters=12)
    add("t59_stage3_simd_f32_array_ops_and_edge_cases", "stage3_simd", r"""
        | out norm a b c e1 e2 e3 |
        norm := [ :fa |
            (1 to: fa size) collect: [ :i |
                | v |
                v := fa at: i.
                v isNaN ifTrue: [ #NaN ] ifFalse: [
                    v = 0.0 ifTrue: [ ((1.0 / v) < 0.0) ifTrue: [ #negZero ] ifFalse: [ #posZero ] ] ifFalse: [ v ] ] ] ].
        out := OrderedCollection new.
        #(0 1 2 3 4 7 8 9 15 16 17 33 513) do: [ :len |
            a := Float32Array new: len.
            b := Float32Array new: len.
            1 to: len do: [ :i |
                a at: i put: (i asFloat * 0.25 - 5.0).
                b at: i put: ((i \\ 7) asFloat + 1.5) ].
            c := a copy. c primAddArray: b. out add: c hash.
            c := a copy. c primSubArray: b. out add: c hash.
            c := a copy. c primMulArray: b. out add: c hash.
            c := a copy. c primDivArray: b. out add: c hash.
            "Self-aliasing"
            c := b copy. c primAddArray: c. out add: c hash.
            c := b copy. c primSubArray: c. out add: c hash.
            c := b copy. c primMulArray: c. out add: c hash.
            c := b copy. c primDivArray: c. out add: c hash ].
        "Special IEEE-754 values: -0.0, +0.0, Inf, -Inf, NaN, subnormal, rounding tie"
        a := Float32Array withAll: { -0.0. 0.0. Float infinity. Float negativeInfinity. Float nan. 1.0e-40. 16777216.0. -1.5 }.
        b := Float32Array withAll: { -0.0. -0.0. 1.0. Float infinity. 2.0. 1.0e-40. 1.0. 2.0 }.
        c := a copy. c primAddArray: b. out add: (norm value: c).
        c := a copy. c primSubArray: b. out add: (norm value: c).
        c := a copy. c primMulArray: b. out add: (norm value: c).
        "Div with -0.0 in divisor MUST fail without mutating receiver"
        a := Float32Array withAll: { 10.0. 20.0. 30.0. 40.0. 50.0 }.
        b := Float32Array withAll: { 2.0. 2.0. 2.0. 2.0. -0.0 }.
        e1 := [ a primDivArray: b ] on: Error do: [ :e | e class name ].
        out add: e1; add: (norm value: a).
        "Self-alias div containing 0.0 MUST fail without mutating"
        e2 := [ b primDivArray: b ] on: Error do: [ :e | e class name ].
        out add: e2; add: (norm value: b).
        "Length mismatch"
        e3 := [ (Float32Array new: 4) primAddArray: (Float32Array new: 5) ] on: Error do: [ :e | e class name ].
        out add: e3.
        ^ out asArray
    """, iters=12)
    add("t60_stage3_simd_f32_scalar_eq_hash", "stage3_simd", """
        | out norm a b c |
        norm := [ :fa |
            (1 to: fa size) collect: [ :i |
                | v |
                v := fa at: i.
                v isNaN ifTrue: [ #NaN ] ifFalse: [
                    v = 0.0 ifTrue: [ ((1.0 / v) < 0.0) ifTrue: [ #negZero ] ifFalse: [ #posZero ] ] ifFalse: [ v ] ] ] ].
        out := OrderedCollection new.
        #(0 1 2 3 4 7 8 9 15 16 17 33 513) do: [ :len |
            a := Float32Array new: len.
            1 to: len do: [ :i | a at: i put: (i asFloat * 0.5 - 3.25) ].
            b := a copy.
            out add: (a = b); add: (a hash).
            len > 0 ifTrue: [
                b at: len put: (b at: len) + 1.0.
                out add: (a = b) ].
            "Exact binary32 scalar & non-binary32 double scalar (0.1, 1/3)"
            c := a copy. c primAddScalar: 0.125. out add: c hash.
            c := a copy. c primAddScalar: 0.1. out add: c hash.
            c := a copy. c primSubScalar: (1.0 / 3.0). out add: c hash.
            c := a copy. c primMulScalar: Float pi. out add: c hash.
            c := a copy. c primDivScalar: 3.0. out add: c hash ].
        "Special scalars: -0.0, 0.0 (div by 0.0 -> Inf/NaN), Inf, NaN"
        a := Float32Array withAll: { -0.0. 0.0. 1.0. -2.0. Float infinity. 1.0e-40. 16777216.0. 3.5 }.
        c := a copy. c primAddScalar: -0.0. out add: (norm value: c).
        c := a copy. c primSubScalar: 0.0. out add: (norm value: c).
        c := a copy. c primMulScalar: -0.0. out add: (norm value: c).
        c := a copy. c primDivScalar: 0.0. out add: (norm value: c).
        c := a copy. c primAddScalar: Float nan. out add: (norm value: c).
        "IEEE-754 equality: -0.0 = +0.0 is TRUE; NaN = NaN is FALSE"
        a := Float32Array withAll: { -0.0. 1.0. 2.0. 3.0. 4.0. 5.0. 6.0. 7.0. -0.0 }.
        b := Float32Array withAll: {  0.0. 1.0. 2.0. 3.0. 4.0. 5.0. 6.0. 7.0.  0.0 }.
        out add: (a = b).
        a at: 5 put: Float nan.
        b at: 5 put: Float nan.
        out add: (a = b).
        a at: 5 put: 4.0. b at: 5 put: 4.0.
        a at: 9 put: Float nan. b at: 9 put: Float nan.
        out add: (a = b).
        ^ out asArray
    """, iters=12)

    # --- Milestone 1 targeted edge cases ---
    add("t61_m1_newspace_aot_method_mutate_and_scavenge", "milestone1", """
        | orig copy res1 res2 garbage m1 v1 v2 v3 litIdx cls sel |
        orig := Integer >> #gcd:.
        copy := orig copy.
        res1 := copy valueWithReceiver: 48 arguments: #(18).
        "Force a scavenge while NewSpace copy is live, then re-execute"
        garbage := OrderedCollection new.
        1 to: 500 do: [ :i | garbage add: (ByteArray new: 128) ].
        Smalltalk garbageCollectMost.
        res2 := copy valueWithReceiver: 84 arguments: #(30).
        "Install a fresh NewSpace method under a selector, warm it in methodCache/JIT/PIC,
         mutate a literal, scavenge, and verify the updated result via normal sends."
        cls := Object newAnonymousSubclass.
        sel := #m1TmpMutateCheck.
        m1 := cls compiler source: 'm1TmpMutateCheck ^ 111 + 222'; compile.
        [
            | inst |
            cls addSelectorSilently: sel withMethod: m1.
            inst := cls new.
            v1 := 0.
            25 timesRepeat: [ v1 := inst perform: sel ].
            litIdx := (1 to: m1 numLiterals) detect: [ :i | (m1 literalAt: i) = 111 ] ifNone: [ 0 ].
            litIdx > 0 ifTrue: [ m1 literalAt: litIdx put: 333 ].
            Smalltalk garbageCollectMost.
            v2 := 0.
            25 timesRepeat: [ v2 := inst perform: sel ].
            v3 := m1 valueWithReceiver: inst arguments: #().
        ] ensure: [
            cls removeSelectorSilently: sel.
        ].
        ^ { res1. res2. v1. v2. v3 }
    """, iters=10, stack_oracle_only=True)
    add("t62_m1_mixed_arith_eq_and_non_numeric_edges", "milestone1", """
        | out p53 p53f e1 e2 |
        out := OrderedCollection new.
        out add: ($a = $a); add: ($a = $b); add: ($a = 97); add: (97 = $a).
        out add: ($a ~= $a); add: ($a ~= $b); add: ($a ~= 97); add: (97 ~= $a).
        out add: (1 = nil); add: (nil = 1); add: (1 = #a); add: (#a = 1).
        out add: (1 ~= nil); add: (nil ~= 1); add: (1 ~= #a); add: (#a ~= 1).
        out add: (1.0 = nil); add: (1.0 = #a); add: (1.0 = $a); add: (1.0 ~= nil).
        p53 := 1 bitShift: 53.
        p53f := p53 asFloat.
        out add: (p53 = p53f); add: (p53f = p53).
        out add: ((p53 + 1) = p53f); add: (p53f = (p53 + 1)).
        out add: ((p53 - 1) = p53f); add: (p53f = (p53 - 1)).
        out add: ((p53 + 1) > p53f); add: (p53f < (p53 + 1)).
        out add: ((p53 + 1) >= p53f); add: ((p53 + 1) <= p53f).
        e1 := [ $a < 3 ] on: Error do: [ :ex | ex class name ].
        e2 := [ $a + 1 ] on: Error do: [ :ex | ex class name ].
        out add: e1; add: e2.
        ^ out asArray
    """, iters=20, stack_oracle_only=True)
    add("t63_m1_primitive_size_edge_formats", "milestone1", """
        | out ctx wa cm |
        out := OrderedCollection new.
        ctx := thisContext.
        wa := WeakArray new: 5.
        cm := Object >> #yourself.
        out add: (ctx size >= 0).
        out add: (wa size); add: (wa basicSize).
        out add: (cm size); add: (cm basicSize).
        out add: ((Array new: 0) size); add: ((Array new: 7) size).
        out add: ((ByteString new: 0) size); add: ((ByteString new: 11) size).
        out add: ((ByteArray new: 13) size); add: ((WordArray new: 4) size).
        out add: ((ByteSymbol intern: 'helloWorld') size).
        out add: ((WideString new: 3) size).
        ^ out asArray
    """, iters=20)
    add("t64_m1_smallint_zero_arg_as_character", "milestone1", """
        | out sum e1 e2 |
        out := OrderedCollection new.
        out add: (0 asCharacter) asciiValue.
        out add: (65 asCharacter) asciiValue.
        out add: (16r1F600 asCharacter) codePoint.
        out add: ((Character value: 90) asciiValue).
        sum := 0.
        0 to: 127 do: [ :i | sum := sum + i asCharacter asciiValue ].
        out add: sum.
        e1 := [ -1 asCharacter ] on: Error do: [ :ex | ex class name ].
        e2 := [ 16r40000000 asCharacter ] on: Error do: [ :ex | ex class name ].
        out add: e1; add: e2.
        ^ out asArray
    """, iters=20)
    add("t65_m1_fullgc_clean_closure_redefine_invalidate", "milestone1", """
        | cls owner orig repl blk before after restored |
        cls := Smalltalk at: #CleanBlockClosure ifAbsent: [ FullBlockClosure ].
        blk := [ 42 ].
        before := 0.
        25 timesRepeat: [ before := blk value ].
        "FullGC wipes g_jit_seen_bloom; then replace #value directly in methodDict and flush old method.
         Do NOT evaluate any other block (e.g. ensure:) while #value is replaced."
        Smalltalk garbageCollect.
        orig := cls lookupSelector: #value.
        orig == nil ifTrue: [ ^ { before. before. before } ].
        owner := orig methodClass.
        repl := owner compiler source: 'value ^ 9999'; compile.
        owner methodDict at: #value put: repl.
        orig flushCache.
        after := blk value.
        owner methodDict at: #value put: orig.
        repl flushCache.
        orig flushCache.
        restored := blk value.
        ^ { before. after. restored }
    """, iters=4)

    # --- Item 4 targeted regressions (perform:withArguments:, mega cache, super PIC,
    #     RSB marry/ctx-ivar odd/even depth stackrealign, deep stack-page return/NLR, WB) ---
    add("t66_item4_perform_with_args_0_to_4_and_edges", "item4", """
        | out arr e1 e2 e3 e4 |
        out := OrderedCollection new.
        arr := { 10. 20. 30. 40 }.
        out add: (arr perform: #size withArguments: #()).
        out add: (arr perform: #at: withArguments: #(2)).
        out add: (arr perform: #at:put: withArguments: #(3 99)).
        out add: (arr at: 3).
        out add: (arr perform: #copyFrom:to: withArguments: #(2 4)).
        out add: ('hello world' perform: #copyReplaceFrom:to:with: withArguments: #(7 11 'pharo')).
        out add: (ByteString new: 5; yourself).
        out add: (arr perform: #perform:withArguments: withArguments: { #at:. #(4) }).
        out add: (123 perform: #yourself withArguments: #()).
        out add: (10 perform: #+ withArguments: #(32)).
        e1 := [ arr perform: #at: withArguments: #() ] on: Error do: [ :ex | ex class name ].
        e2 := [ arr perform: #size withArguments: #(1) ] on: Error do: [ :ex | ex class name ].
        e3 := [ arr perform: #size withArguments: 123 ] on: Error do: [ :ex | ex class name ].
        e4 := [ arr perform: #at: withArguments: #(999) ] on: Error do: [ :ex | ex class name ].
        out add: e1; add: e2; add: e3; add: e4.
        ^ out asArray
    """, iters=25)
    add("t67_item4_mega_send_context_guard_and_become", "item4", """
        | objs out ctx |
        ctx := thisContext.
        objs := { 1. $a. 1.5. 'abc'. #sym. #(1 2). (1 -> 2). (3 @ 4). (OrderedCollection with: 7). ctx }.
        out := OrderedCollection new.
        objs do: [ :o |
            out add: o class name.
            out add: (o = o) ].
        out add: (ctx sender class name).
        out add: (ctx pc isInteger).
        out add: (ctx stackPtr >= 0).
        ^ out asArray
    """, iters=25)
    add("t68_item4_send_super_pic_0_1_2_and_forwarded", "item4", """
        | a b out |
        out := OrderedCollection new.
        a := OrderedCollection with: 1 with: 2.
        b := OrderedCollection with: 3 with: 4.
        out add: (a copy size).
        out add: (a = b).
        out add: (a printString).
        a becomeForward: (OrderedCollection with: 9 with: 8 with: 7).
        out add: (a size); add: (a printString).
        ^ out asArray
    """, iters=20)
    add("t69_item4_marry_fcl_odd_even_depth_and_ctx_ivar", "item4", """
        | makeDepth r1 r2 r3 |
        makeDepth := nil.
        makeDepth := [ :d |
            d <= 0
                ifTrue: [
                    | c1 c2 b |
                    c1 := thisContext.
                    b := [ :k | k + c1 stackPtr - c1 stackPtr + (c1 pc isInteger ifTrue: [ 1 ] ifFalse: [ 0 ]) ].
                    c2 := b value: 41.
                    c2 ]
                ifFalse: [ (makeDepth value: d - 1) + 1 ] ].
        r1 := makeDepth value: 3.
        r2 := makeDepth value: 4.
        r3 := makeDepth value: 5.
        ^ { r1. r2. r3 }
    """, iters=25)
    add("t70_item4_deep_stack_page_return_and_nlr", "item4", """
        | rec nlrTest r1 r2 r3 |
        rec := nil.
        rec := [ :n |
            n <= 0
                ifTrue: [ 1 ]
                ifFalse: [ (rec value: n - 1) + (n bitAnd: 3) ] ].
        r1 := rec value: 65.
        nlrTest := [ :limit |
            | acc |
            acc := 0.
            1 to: 80 do: [ :i |
                acc := acc + i.
                i = limit ifTrue: [ ^ { r1. acc. i } ] ].
            acc ].
        r2 := [
            | escaped |
            escaped := [ [ ^ 777 ] ] value.
            escaped ] value.
        r3 := [ r2 value ] on: Error do: [ :ex | ex class name ].
        ^ { r1. r3 }
    """, iters=20)
    add("t71_item4_young_old_wb_and_fused_ord_cmp", "item4", """
        | oldArr youngArr out xs |
        oldArr := Array new: 6.
        Smalltalk garbageCollect.
        youngArr := { Object new. 'fresh'. #(1 2 3) }.
        1 to: 3 do: [ :i | oldArr at: i put: (youngArr at: i) ].
        4 to: 6 do: [ :i | oldArr at: i put: i ].
        Smalltalk garbageCollect.
        out := OrderedCollection new.
        out add: (oldArr at: 2); add: (oldArr at: 3); add: (oldArr at: 5).
        xs := { -2. 0. 5. -1.5. 0.0. 2.5. Float nan }.
        xs do: [ :a |
            xs do: [ :b |
                | m |
                m := 0.
                a < b ifTrue: [ m := m + 1 ].
                a > b ifTrue: [ m := m + 2 ].
                a <= b ifTrue: [ m := m + 4 ].
                a >= b ifTrue: [ m := m + 8 ].
                out add: m ] ].
        ^ out asArray
    """, iters=10)

    return cases


# =========================================================================
# Seeded Random Valid SistaV1 Expression & Block-AST Fuzzer
# =========================================================================

class RandomASTGenerator:
    """Deterministic Python-side generator of valid, bounded Pharo Smalltalk methods."""

    BOUNDARY_INTS = [
        "0", "1", "-1", "2", "-2", "3", "7", "15", "16", "255", "256", "-128",
        "100000", "-100000", "16r3FFFFFFF",
        "SmallInteger maxVal", "(SmallInteger maxVal - 1)",
        "SmallInteger minVal", "(SmallInteger minVal + 1)",
    ]
    SPECIAL_FLOATS = [
        "0.0", "-0.0", "1.0", "-1.5", "2.5", "0.125",
        "Float infinity", "Float negativeInfinity", "Float nan", "Float fminDenormalized",
    ]
    SAFE_INTS = ["0", "1", "-1", "2", "3", "5", "7", "-4", "12", "19"]

    def __init__(self, rng: random.Random) -> None:
        self.rng = rng
        self.temp_names = ["t1", "t2", "t3", "t4", "acc", "arr", "dict"]

    def gen_int_expr(self, depth: int = 0) -> str:
        if depth >= 2 or self.rng.random() < 0.45:
            choice = self.rng.random()
            if choice < 0.4:
                return self.rng.choice(["t1", "t2", "t3", "acc"])
            if choice < 0.75:
                return self.rng.choice(self.SAFE_INTS)
            return self.rng.choice(self.BOUNDARY_INTS)

        op_kind = self.rng.choice([
            "arith", "arith", "bit", "cond", "block_val", "arr_at", "dict_at", "size", "point",
        ])
        if op_kind == "arith":
            a = self.gen_int_expr(depth + 1)
            b = self.gen_int_expr(depth + 1)
            op = self.rng.choice(["+", "-", "*"])
            # Avoid astronomical BigInt blowup by wrapping mul with small RHS
            if op == "*":
                b = self.rng.choice(["-3", "-1", "0", "1", "2", "3", "7"])
            return f"({a} {op} {b})"
        if op_kind == "bit":
            a = self.gen_int_expr(depth + 1)
            op = self.rng.choice(["bitAnd:", "bitOr:", "bitXor:", "bitShift:"])
            if op == "bitShift:":
                sh = self.rng.choice(["0", "1", "2", "3", "-1", "-2", "60", "61"])
                return f"({a} asInteger bitShift: {sh})"
            b = self.rng.choice(["16rFF", "16r7", "16r55", "-1", "0"])
            return f"({a} asInteger {op} {b})"
        if op_kind == "cond":
            c = self.gen_bool_expr(depth + 1)
            t = self.gen_int_expr(depth + 1)
            f = self.gen_int_expr(depth + 1)
            return f"({c} ifTrue: [ {t} ] ifFalse: [ {f} ])"
        if op_kind == "block_val":
            a = self.gen_int_expr(depth + 1)
            k = self.rng.choice(["1", "2", "-3", "7"])
            return f"([ :x | x + {k} ] value: {a})"
        if op_kind == "arr_at":
            idx = self.rng.choice(["1", "2", "3", "4"])
            return f"(arr at: {idx})"
        if op_kind == "dict_at":
            k = self.rng.choice(["#k1", "#k2", "#k3", "#missing"])
            return f"(dict at: {k} ifAbsent: [ 9 ])"
        if op_kind == "size":
            target = self.rng.choice(["arr", "dict", "'hello'"])
            return f"({target} size)"
        # point
        a = self.rng.choice(["1", "2", "t1"])
        b = self.rng.choice(["3", "4", "t2"])
        return f"(({a} @ {b}) x + ({a} @ {b}) y)"

    def gen_num_expr(self) -> str:
        if self.rng.random() < 0.35:
            return self.rng.choice(self.SPECIAL_FLOATS)
        return self.gen_int_expr(1)

    def gen_bool_expr(self, depth: int = 0) -> str:
        if depth >= 2:
            a = self.rng.choice(["t1", "t2", "0", "1", "-1"])
            b = self.rng.choice(["t2", "t3", "0", "5"])
            op = self.rng.choice(["<", "<=", ">", ">=", "=", "~="])
            return f"({a} {op} {b})"
        a = self.gen_num_expr()
        b = self.gen_num_expr()
        op = self.rng.choice(["<", "<=", ">", ">=", "=", "~=", "==", "~~"])
        return f"({a} {op} {b})"

    def gen_stmt(self, idx: int) -> str:
        kind = self.rng.choice([
            "assign_int", "assign_int", "assign_float", "if_branch",
            "todo_loop", "to_by_do_neg", "collect_loop", "inject_loop", "dict_loop",
            "while_loop", "nested_closure", "arr_mutate", "dict_mutate",
            "safe_div_or_oob", "ctx_read", "string_op", "bool_shortcircuit", "if_nil_op",
            "mixed_arr_loop",
        ])
        if kind == "assign_int":
            lhs = self.rng.choice(["t1", "t2", "t3", "acc"])
            return f"{lhs} := {self.gen_int_expr(0)}."
        if kind == "assign_float":
            op = self.rng.choice(["+", "-", "*"])
            return f"t4 := ({self.gen_num_expr()} {op} {self.gen_num_expr()})."
        if kind == "if_branch":
            lhs = self.rng.choice(["t1", "t2", "acc"])
            e1 = self.gen_int_expr(1)
            e2 = self.gen_int_expr(1)
            return f"{self.gen_bool_expr(0)} ifTrue: [ {lhs} := {e1} ] ifFalse: [ {lhs} := {e2} ]."
        if kind == "todo_loop":
            n = self.rng.randint(3, 18)
            variant = self.rng.choice(["sum", "sum_cond", "remote_nil", "nlr_guard"])
            if variant == "sum":
                return f"1 to: {n} do: [ :i_{idx} | acc := acc + i_{idx} ]."
            if variant == "sum_cond":
                return f"1 to: {n} do: [ :i_{idx} | (i_{idx} bitAnd: 1) = 0 ifTrue: [ acc := acc + i_{idx} ] ifFalse: [ t1 := t1 - 1 ] ]."
            if variant == "remote_nil":
                return f"1 to: {n} do: [ :i_{idx} | t2 := t2 + i_{idx}. nil ]."
            # Occasionally test non-local return inside to:do:
            if self.rng.random() < 0.25:
                k = self.rng.randint(2, n)
                return f"1 to: {n} do: [ :i_{idx} | acc := acc + i_{idx}. i_{idx} = {k} ifTrue: [ ^ {{ acc. t1. t2. t3. t4 }} ] ]."
            return f"1 to: {n} do: [ :i_{idx} | acc := acc + (i_{idx} * 2) ]."
        if kind == "collect_loop":
            k = self.rng.choice(["1", "2", "-1", "t1"])
            return f"arr := arr collect: [ :e_{idx} | e_{idx} + {k} ]."
        if kind == "inject_loop":
            return f"acc := arr inject: acc into: [ :s_{idx} :e_{idx} | s_{idx} + e_{idx} ]."
        if kind == "dict_loop":
            variant = self.rng.choice(["kvd_sum", "kvd_cond", "assoc"])
            if variant == "kvd_sum":
                return f"dict keysAndValuesDo: [ :k_{idx} :v_{idx} | acc := acc + v_{idx} ]."
            if variant == "kvd_cond":
                return f"dict keysAndValuesDo: [ :k_{idx} :v_{idx} | v_{idx} > 0 ifTrue: [ t3 := t3 + v_{idx} ] ]."
            return f"dict associationsDo: [ :a_{idx} | t3 := t3 + a_{idx} value ]."
        if kind == "while_loop":
            limit = self.rng.randint(2, 10)
            return f"| w_{idx} | w_{idx} := 0. [ w_{idx} < {limit} ] whileTrue: [ w_{idx} := w_{idx} + 1. acc := acc + w_{idx} ]."
        if kind == "nested_closure":
            k = self.rng.choice(["1", "3", "-5", "100000"])
            return f"t3 := ([ :a_{idx} | [ :b_{idx} | t1 := t1 + 1. a_{idx} + b_{idx} + {k} ] value: t2 ] value: t3)."
        if kind == "arr_mutate":
            pos = self.rng.randint(1, 4)
            return f"arr at: {pos} put: {self.gen_int_expr(1)}."
        if kind == "dict_mutate":
            key = self.rng.choice(["#k1", "#k2", "#k3", "#k4", "#k5"])
            return f"dict at: {key} put: {self.gen_int_expr(1)}."
        if kind == "safe_div_or_oob":
            op = self.rng.choice([
                f"[ t1 // {self.rng.choice(['0', '2', '-3'])} ] on: Error do: [ :e | -77 ]",
                f"[ arr at: {self.rng.choice(['0', '2', '99'])} ] on: Error do: [ :e | -88 ]",
                f"[ #(1 2) at: 1 put: 9 ] on: Error do: [ :e | -99 ]",
            ])
            return f"t2 := {op}."
        if kind == "ctx_read":
            return "t3 := t3 + (thisContext stackPtr >= 0 ifTrue: [ 1 ] ifFalse: [ 0 ])."
        if kind == "to_by_do_neg":
            hi = self.rng.randint(8, 16)
            step = self.rng.choice(["-1", "-2", "-3"])
            return f"{hi} to: 1 by: {step} do: [ :k_{idx} | acc := acc + k_{idx} ]."
        if kind == "bool_shortcircuit":
            op = self.rng.choice(["and:", "or:"])
            return f"({self.gen_bool_expr(1)} {op} [ t1 := t1 + 1. {self.gen_bool_expr(1)} ]) ifTrue: [ acc := acc + 1 ] ifFalse: [ acc := acc - 1 ]."
        if kind == "if_nil_op":
            val = self.rng.choice(["nil", "t1", "(dict at: #missing ifAbsent: [ nil ])"])
            return f"t2 := ({val} ifNil: [ 7 ] ifNotNil: [ :v_{idx} | v_{idx} + 1 ])."
        if kind == "mixed_arr_loop":
            return f"t4 := ({{ 1. 1.5. -2. 0.5 }} inject: 0.0 into: [ :s_{idx} :e_{idx} | s_{idx} + e_{idx} ])."
        # string_op
        return "t2 := t2 + ('abracadabra' indexOf: $r startingAt: 1)."

    def generate_case(self, idx: int) -> FuzzCase:
        n_stmts = self.rng.randint(3, 8)
        stmts = [
            f"t1 := {self.rng.choice(self.SAFE_INTS)}.",
            f"t2 := {self.rng.choice(self.SAFE_INTS)}.",
            f"t3 := {self.rng.choice(self.SAFE_INTS)}.",
            f"t4 := {self.rng.choice(['0.0', '1.5', '-0.0', '2.25'])}.",
            "acc := 0.",
            f"arr := Array with: {self.rng.randint(-5, 10)} with: {self.rng.randint(-5, 10)} with: {self.rng.randint(-5, 10)} with: {self.rng.randint(-5, 10)}.",
            f"dict := Dictionary new. dict at: #k1 put: {self.rng.randint(-5, 10)}; at: #k2 put: {self.rng.randint(-5, 10)}; at: #k3 put: {self.rng.randint(-5, 10)}.",
        ]
        # Avoid inner temp declarations inside method statements (use method-level temps instead)
        extra_temps: List[str] = []
        for s_i in range(n_stmts):
            st = self.gen_stmt(s_i)
            m = re.match(r"^\|\s*(\w+)\s*\|\s*(.*)$", st)
            if m:
                extra_temps.append(m.group(1))
                st = m.group(2)
            stmts.append(st)

        all_temps = list(self.temp_names) + extra_temps
        ret_expr = "^ { t1. t2. t3. t4. acc. arr. dict }"
        body = _format_case_body(all_temps, stmts, ret_expr)
        return FuzzCase(
            case_id=f"r{idx:03d}",
            category="random_ast",
            body=body,
            stmts=stmts,
            ret_expr=ret_expr,
            temps=all_temps,
        )


def _format_case_body(temps: List[str], stmts: List[str], ret_expr: str) -> str:
    decl = f"| {' '.join(temps)} |\n" if temps else ""
    return decl + "\n".join(stmts) + "\n" + ret_expr


# =========================================================================
# Pharo Smalltalk Batch Harness Script Generation
# =========================================================================

def _st_escape_string(s: str) -> str:
    return "'" + s.replace("'", "''") + "'"


PHARO_SETUP_PRELUDE = r"""
| mkClass installOn fuzzCls subCls arrCls arrPutCls dictCls assocCls weirdCls dnuCls out inst runOne |
(Smalltalk at: #EpMonitor ifAbsent: [ nil ]) ifNotNil: [ :ep | ep current disable ].
(SourceFiles respondsTo: #close) ifTrue: [ SourceFiles close ].
mkClass := [ :superCls :clsName :slotNames :isVar |
    Smalltalk at: clsName ifAbsent: [
        SystemAnnouncer uniqueInstance suspendAllWhile: [
            | b |
            b := superCls << clsName.
            slotNames isEmpty ifFalse: [ b slots: slotNames ].
            isVar ifTrue: [ b layout: VariableLayout ].
            b package: 'DiffFuzzTemp'.
            b install ] ] ].
installOn := [ :cls :src |
    | m |
    m := cls compiler
        source: src;
        permitUndeclared: false;
        compile.
    cls addSelectorSilently: m selector withMethod: m.
    m ].

fuzzCls := mkClass value: Object value: #DiffFuzzCase value: #(iv1 iv2 iv3) value: false.
subCls := mkClass value: fuzzCls value: #DiffFuzzSub value: #() value: false.
arrCls := mkClass value: Array value: #DiffFuzzArray value: #() value: true.
arrPutCls := mkClass value: Array value: #DiffFuzzArrayPut value: #() value: true.
dictCls := mkClass value: Dictionary value: #DiffFuzzDict value: #() value: false.
assocCls := mkClass value: Association value: #DiffFuzzAssoc value: #() value: false.
weirdCls := mkClass value: Object value: #DiffFuzzWeirdEq value: #() value: false.
dnuCls := mkClass value: Object value: #DiffFuzzDNU value: #() value: false.

installOn value: arrCls value: 'at: i ^ (super at: i) * 2'.
installOn value: arrPutCls value: 'at: i ^ (super at: i) + 100'.
installOn value: arrPutCls value: 'at: i put: v ^ super at: i put: v + 1'.
installOn value: dictCls value: 'keysAndValuesDo: aBlock ^ super keysAndValuesDo: [ :k :v | aBlock value: k value: v + 100 ]'.
installOn value: assocCls value: 'value ^ super value + 1000'.
installOn value: weirdCls value: '= other ^ 42'.
installOn value: weirdCls value: '~= other ^ #notBool'.
installOn value: dnuCls value: 'doesNotUnderstand: aMessage ^ { #dnu. aMessage selector. aMessage arguments }'.

installOn value: fuzzCls value: 'setIvs: a b: b c: c iv1 := a. iv2 := b. iv3 := c'.
installOn value: fuzzCls value: 'getIv1 ^ iv1'.
installOn value: fuzzCls value: 'getIv2 ^ iv2'.
installOn value: fuzzCls value: 'getIv3 ^ iv3'.
installOn value: fuzzCls value: 'retSelf ^ self'.
installOn value: fuzzCls value: 'retTrue ^ true'.
installOn value: fuzzCls value: 'retFalse ^ false'.
installOn value: fuzzCls value: 'retNil ^ nil'.
installOn value: fuzzCls value: 'polyVal ^ 10'.
installOn value: subCls value: 'polyVal ^ 20'.
installOn value: subCls value: 'superVal ^ super polyVal + self polyVal'.
installOn value: fuzzCls value: 'helperSendDyn: a1 a2: a2 a3: a3 a4: a4 a5: a5 a6: a6 ^ a1 + (a2 * 2) + (a3 * 3) + (a4 * 4) + (a5 * 5) + (a6 * 6)'.
installOn value: fuzzCls value: 'helperNlrCollect: arr arr collect: [ :x | x = 3 ifTrue: [ ^ x * 100 ]. x ]. ^ -1'.
installOn value: fuzzCls value: 'helperNlrInject: arr arr inject: 0 into: [ :s :x | x = 4 ifTrue: [ ^ s + 1000 ]. s + x ]. ^ -1'.
installOn value: fuzzCls value: 'helperNlrKvd | d | d := Dictionary new. d at: #a put: 10; at: #b put: 20. d keysAndValuesDo: [ :k :v | v = 20 ifTrue: [ ^ { k. v } ] ]. ^ #none'.
installOn value: fuzzCls value: 'helperNlrAssocDo | d | d := Dictionary new. d at: #a put: 10; at: #b put: 20. d associationsDo: [ :a | a value = 20 ifTrue: [ ^ a key ] ]. ^ #none'.
installOn value: fuzzCls value: 'helperEscapedReturnBlock ^ [ ^ 99 ]'.
installOn value: fuzzCls value: 'helperRecurse: n acc: a ^ n = 0 ifTrue: [ a ] ifFalse: [ self helperRecurse: n - 1 acc: a + 1 ]'.
installOn value: fuzzCls value: 'helperFib: n ^ n < 2 ifTrue: [ 1 ] ifFalse: [ (self helperFib: n - 1) + (self helperFib: n - 2) + 1 ]'.

installOn value: fuzzCls class value: 'installQuiet: src
    | m |
    m := self compiler source: src; compile.
    self addSelectorSilently: m selector withMethod: m.
    ^ m'.

installOn value: fuzzCls class value: 'fuzzRepr: obj depth: d
    | cls |
    d <= 0 ifTrue: [ ^ ''<D>'' ].
    cls := obj class.
    obj isNil ifTrue: [ ^ ''nil'' ].
    obj == true ifTrue: [ ^ ''true'' ].
    obj == false ifTrue: [ ^ ''false'' ].
    (cls == SmallInteger or: [ cls == LargePositiveInteger or: [ cls == LargeNegativeInteger ] ])
        ifTrue: [ ^ cls name, ''('', obj printString, '')'' ].
    (cls == SmallFloat64 or: [ cls == BoxedFloat64 ]) ifTrue: [
        obj isNaN ifTrue: [ ^ cls name, ''(NaN)'' ].
        ^ cls name, ''('', (obj at: 1) printStringHex, '':'', (obj at: 2) printStringHex, '')'' ].
    cls == Character ifTrue: [ ^ ''Char('', obj codePoint printString, '')'' ].
    (cls == ByteString or: [ cls == WideString or: [ cls == ByteSymbol or: [ cls == WideSymbol ] ] ])
        ifTrue: [ ^ cls name, ''('', obj size printString, '':'', (obj collect: [ :ch | ch codePoint ] as: Array) printString, '')'' ].
    cls == ByteArray ifTrue: [ ^ ''ByteArray('', obj asArray printString, '')'' ].
    cls == Point ifTrue: [
        ^ ''Point('', (self fuzzRepr: obj x depth: d - 1), ''@'', (self fuzzRepr: obj y depth: d - 1), '')'' ].
    cls == Association ifTrue: [
        ^ ''Assoc('', (self fuzzRepr: obj key depth: d - 1), ''->'', (self fuzzRepr: obj value depth: d - 1), '')'' ].
    (obj isKindOf: Dictionary) ifTrue: [
        | parts |
        parts := OrderedCollection new.
        obj associationsDo: [ :a |
            parts add: (self fuzzRepr: a key depth: d - 1), ''=>'', (self fuzzRepr: a value depth: d - 1) ].
        parts sort.
        ^ cls name, ''{'', (parts joinUsing: '',''), ''}'' ].
    (obj isKindOf: Set) ifTrue: [
        | parts |
        parts := (obj asArray collect: [ :e | self fuzzRepr: e depth: d - 1 ]) sorted.
        ^ cls name, ''{'', (parts joinUsing: '',''), ''}'' ].
    (obj isKindOf: SequenceableCollection) ifTrue: [
        | lim parts |
        lim := obj size min: 64.
        parts := (1 to: lim) collect: [ :i | self fuzzRepr: (obj at: i) depth: d - 1 ].
        ^ cls name, ''['', obj size printString, '':'', (parts joinUsing: '',''), '']'' ].
    ^ cls name'.

installOn value: fuzzCls class value: 'methodDigest: aMethod
    | h mixStr |
    h := 2166136261.
    mixStr := [ :s |
        1 to: s size do: [ :j |
            h := ((h bitXor: (s byteAt: j)) * 16777619) bitAnd: 16rFFFFFFFF ] ].
    aMethod initialPC to: aMethod endPC do: [ :pc |
        h := ((h bitXor: (aMethod at: pc)) * 16777619) bitAnd: 16rFFFFFFFF ].
    1 to: aMethod numLiterals - 2 do: [ :i |
        | lit |
        lit := aMethod literalAt: i.
        mixStr value: lit class name.
        (lit isInteger or: [ lit isString ])
            ifTrue: [ mixStr value: lit printString ]
            ifFalse: [
                lit isFloat ifTrue: [
                    mixStr value: (lit isNaN ifTrue: [ ''NaN'' ] ifFalse: [ (lit at: 1) printStringHex, (lit at: 2) printStringHex ]) ] ] ].
    ^ h printStringBase: 16'.
"""


def build_batch_script(cases: Sequence[FuzzCase], default_iters: int) -> str:
    lines = [PHARO_SETUP_PRELUDE, "out := Stdio stdout."]
    lines.append(r"""
runOne := [ :cid :src :nIters |
    | m dig firstRepr lastRepr status |
    out nextPutAll: 'BEGIN '; nextPutAll: cid; lf; flush.
    status := 'OK'.
    dig := 'NONE'.
    firstRepr := ''.
    lastRepr := ''.
    [
        m := installOn value: fuzzCls value: ('runCase ', String lf, src).
        dig := fuzzCls methodDigest: m.
        inst := fuzzCls new.
        1 to: nIters do: [ :iter |
            | val r |
            r := nil.
            val := [ inst runCase ]
                on: Exception
                do: [ :ex |
                    r := (ex isKindOf: MessageNotUnderstood)
                        ifTrue: [ 'ERR(MNU:', ex receiver class name, '>>#', ex message selector asString, ')' ]
                        ifFalse: [ 'ERR(', ex class name, ')' ].
                    nil ].
            r ifNil: [
                r := [ fuzzCls fuzzRepr: val depth: 6 ]
                    on: Exception
                    do: [ :ex | status := 'REPR_ERR'. 'REPR_ERR(', ex class name, ')' ] ].
            iter = 1
                ifTrue: [ firstRepr := r. lastRepr := r ]
                ifFalse: [
                    (status = 'OK' and: [ r ~= firstRepr ]) ifTrue: [
                        status := 'TIER_MISMATCH'.
                        lastRepr := 'iter1=', firstRepr, ' iter', iter printString, '=', r ] ] ]
    ] on: Exception do: [ :ex |
        status := 'COMPILE_ERR'.
        lastRepr := ex class name, ': ', (ex messageText ifNil: [ '' ]) ].
    out nextPutAll: 'CASE '; nextPutAll: cid; nextPut: Character space;
        nextPutAll: status; nextPut: Character space;
        nextPutAll: dig; nextPut: Character space;
        nextPutAll: (lastRepr copyReplaceAll: String lf with: ' '); lf; flush ].
""")
    for c in cases:
        n_it = c.iters if c.iters is not None else default_iters
        lines.append(
            f"runOne value: {_st_escape_string(c.case_id)} value: {_st_escape_string(c.body)} value: {n_it}."
        )
    lines.append("out nextPutAll: 'DONE'; lf; flush.")
    return "\n".join(lines) + "\n"


# =========================================================================
# Execution & Crash-Resilient Batch Runner
# =========================================================================

@dataclass
class CaseOutcome:
    status: str  # OK, TIER_MISMATCH, COMPILE_ERR, CRASH, TIMEOUT, MISSING
    digest: str
    repr_str: str


@dataclass
class VMRunResult:
    vm: VMConfig
    outcomes: Dict[str, CaseOutcome] = field(default_factory=dict)
    elapsed: float = 0.0
    jit_compiled: int = 0
    aot_matches: int = 0
    aot_first_calls: int = 0
    stderr_tail: str = ""
    crashed_cases: List[str] = field(default_factory=list)


CASE_LINE_RE = re.compile(r"^CASE\s+(\S+)\s+(\S+)\s+(\S+)\s*(.*)$")
BEGIN_LINE_RE = re.compile(r"^BEGIN\s+(\S+)\s*$")
ASSERT_LINE_RE = re.compile(r"^\[(?:WARN |ERROR)\]|Assertion\s+.*failed|ABORTING:", re.I)
JIT_STATS_RE = re.compile(r"\[LLVM-IR Pass 2 JIT\]\s+compiled=(\d+)")
AOT_STATS_RE = re.compile(r"\[LLVM-IR Pass 3 AOT\]\s+table=(\d+)\s+matches=(\d+)\s+first_calls=(\d+)")


def _make_vm_env(vm: VMConfig, emsdk_node_dir: Optional[str]) -> Dict[str, str]:
    env = os.environ.copy()
    if vm.expect_jit:
        env["LLVMIR_JIT_STATS"] = "1"
    if vm.expect_aot:
        env["LLVMIR_AOT_STATS"] = "1"
    if vm.is_wasm and emsdk_node_dir:
        env["PATH"] = emsdk_node_dir + ":" + env.get("PATH", "")
    return env


def _run_vm_script(
    vm: VMConfig,
    image_path: str,
    script_text: str,
    timeout_s: int,
    emsdk_node_dir: Optional[str],
) -> Tuple[int, str]:
    with tempfile.NamedTemporaryFile("w", suffix=".st", delete=False, encoding="utf-8") as tf:
        tf.write(script_text)
        st_path = tf.name
    try:
        cmd = [
            vm.path,
            "--headless",
            image_path,
            "--no-default-preferences",
            "st",
            "--quit",
            st_path,
        ]
        p = subprocess.run(
            cmd,
            env=_make_vm_env(vm, emsdk_node_dir),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=timeout_s,
        )
        return p.returncode, p.stdout
    except subprocess.TimeoutExpired as te:
        out = te.stdout.decode("utf-8", "replace") if isinstance(te.stdout, bytes) else (te.stdout or "")
        return -999, out + "\n<TIMEOUT>"
    finally:
        try:
            os.unlink(st_path)
        except OSError:
            pass


def run_vm_batch(
    vm: VMConfig,
    image_path: str,
    cases: Sequence[FuzzCase],
    default_iters: int,
    timeout_s: int,
    emsdk_node_dir: Optional[str],
) -> VMRunResult:
    t0 = time.monotonic()
    res = VMRunResult(vm=vm)
    remaining = list(cases)

    attempts = 0
    while remaining and attempts < 8:
        attempts += 1
        script = build_batch_script(remaining, default_iters)
        rc, combined = _run_vm_script(vm, image_path, script, timeout_s, emsdk_node_dir)

        for m in JIT_STATS_RE.finditer(combined):
            res.jit_compiled = max(res.jit_compiled, int(m.group(1)))
        for m in AOT_STATS_RE.finditer(combined):
            res.aot_matches = max(res.aot_matches, int(m.group(2)))
            res.aot_first_calls = max(res.aot_first_calls, int(m.group(3)))
        res.stderr_tail = combined.strip()[-600:]

        last_began: Optional[str] = None
        case_asserts: Dict[str, List[str]] = {}
        global_asserts: List[str] = []
        completed_ids = set()
        saw_done = False

        for ln in combined.splitlines():
            if ln.strip() == "DONE":
                saw_done = True
                last_began = None
                continue
            bm = BEGIN_LINE_RE.match(ln)
            if bm:
                last_began = bm.group(1)
                continue
            cm = CASE_LINE_RE.match(ln)
            if cm:
                cid, st, dig, rep = cm.group(1), cm.group(2), cm.group(3), cm.group(4)
                if cid in case_asserts:
                    st = "ASSERT_FAIL"
                    rep = " | ".join(case_asserts[cid][:3]) + " ; " + rep
                res.outcomes[cid] = CaseOutcome(status=st, digest=dig, repr_str=rep)
                completed_ids.add(cid)
                last_began = None
                continue
            if ASSERT_LINE_RE.search(ln):
                if last_began:
                    case_asserts.setdefault(last_began, []).append(ln.strip()[:200])
                else:
                    global_asserts.append(ln.strip()[:200])

        if len(completed_ids) == len(remaining):
            if not saw_done or rc != 0 or global_asserts:
                last_cid = remaining[-1].case_id
                reason = []
                if not saw_done:
                    reason.append("missing DONE")
                if rc != 0:
                    reason.append(f"exit rc={rc}")
                if global_asserts:
                    reason.append(f"asserts={global_asserts[0]}")
                res.outcomes[last_cid] = CaseOutcome(
                    status="SHUTDOWN_FAIL",
                    digest=res.outcomes[last_cid].digest,
                    repr_str="; ".join(reason),
                )
            break

        # A crash or timeout occurred mid-batch!
        if last_began and last_began not in completed_ids:
            crash_status = "TIMEOUT" if rc == -999 else f"CRASH(rc={rc})"
            res.outcomes[last_began] = CaseOutcome(status=crash_status, digest="NONE", repr_str=res.stderr_tail[-200:])
            res.crashed_cases.append(last_began)
            completed_ids.add(last_began)
            idx_of = next((i for i, c in enumerate(remaining) if c.case_id == last_began), -1)
            remaining = remaining[idx_of + 1:] if idx_of >= 0 else []
        else:
            for c in remaining:
                if c.case_id not in res.outcomes:
                    res.outcomes[c.case_id] = CaseOutcome(
                        status=f"CRASH(rc={rc})", digest="NONE", repr_str=res.stderr_tail[-200:]
                    )
            break

    res.elapsed = time.monotonic() - t0
    return res


def run_solo_case(
    vm: VMConfig,
    image_path: str,
    case: FuzzCase,
    default_iters: int,
    emsdk_node_dir: Optional[str],
) -> CaseOutcome:
    script = build_batch_script([case], default_iters)
    solo_timeout = 45 if (vm.is_wasm or vm.is_debug) else 25
    rc, combined = _run_vm_script(vm, image_path, script, solo_timeout, emsdk_node_dir)
    asserts = [ln.strip()[:200] for ln in combined.splitlines() if ASSERT_LINE_RE.search(ln)]
    for ln in combined.splitlines():
        cm = CASE_LINE_RE.match(ln)
        if cm and cm.group(1) == case.case_id:
            st, dig, rep = cm.group(2), cm.group(3), cm.group(4)
            if asserts:
                return CaseOutcome(status="ASSERT_FAIL", digest=dig, repr_str=" | ".join(asserts[:3]))
            if rc != 0:
                return CaseOutcome(status=f"SHUTDOWN_FAIL(rc={rc})", digest=dig, repr_str=rep)
            return CaseOutcome(status=st, digest=dig, repr_str=rep)
    st = "TIMEOUT" if rc == -999 else f"CRASH(rc={rc})"
    return CaseOutcome(status=st, digest="NONE", repr_str=combined.strip()[-200:])


def shrink_random_case(
    case: FuzzCase,
    oracle_vm: VMConfig,
    bad_vm: VMConfig,
    orig_bad_status: str,
    image_path: str,
    default_iters: int,
    emsdk_node_dir: Optional[str],
) -> Tuple[FuzzCase, bool]:
    """Delta-debug shrink a failing random AST case. Returns (shrunk_case, repros_solo)."""
    # First check whether failure reproduces solo
    o_ref0 = run_solo_case(oracle_vm, image_path, case, default_iters, emsdk_node_dir)
    o_bad0 = run_solo_case(bad_vm, image_path, case, default_iters, emsdk_node_dir)
    repros_solo = (
        o_ref0.status == "OK"
        and (o_bad0.status != "OK" or o_bad0.repr_str != o_ref0.repr_str or o_bad0.digest != o_ref0.digest)
    )
    if not repros_solo or not case.stmts or not case.ret_expr or case.temps is None:
        return case, repros_solo

    setup_n = min(7, len(case.stmts))
    cur_stmts = list(case.stmts)
    changed = True
    while changed and len(cur_stmts) > setup_n:
        changed = False
        for idx in range(len(cur_stmts) - 1, setup_n - 1, -1):
            cand_stmts = cur_stmts[:idx] + cur_stmts[idx + 1:]
            cand = FuzzCase(
                case_id=case.case_id,
                category=case.category,
                body=_format_case_body(case.temps, cand_stmts, case.ret_expr),
                iters=case.iters,
                stmts=cand_stmts,
                ret_expr=case.ret_expr,
                temps=case.temps,
            )
            o_ref = run_solo_case(oracle_vm, image_path, cand, default_iters, emsdk_node_dir)
            o_bad = run_solo_case(bad_vm, image_path, cand, default_iters, emsdk_node_dir)
            if (
                o_ref.status == "OK"
                and o_bad.status == orig_bad_status
                and (o_bad.status != "OK" or o_bad.repr_str != o_ref.repr_str or o_bad.digest != o_ref.digest)
            ):
                cur_stmts = cand_stmts
                changed = True
                break
    return FuzzCase(
        case_id=case.case_id,
        category=case.category,
        body=_format_case_body(case.temps, cur_stmts, case.ret_expr),
        iters=case.iters,
        stmts=cur_stmts,
        ret_expr=case.ret_expr,
        temps=case.temps,
    ), True


# =========================================================================
# Main Orchestrator
# =========================================================================

def find_emsdk_node_dir() -> Optional[str]:
    env_node = os.environ.get("EMSDK_NODE")
    if env_node and os.path.isfile(env_node):
        return os.path.dirname(env_node)
    emsdk_root = os.environ.get("EMSDK")
    if emsdk_root:
        node_base = os.path.join(emsdk_root, "node")
        if os.path.isdir(node_base):
            for entry in sorted(os.listdir(node_base), reverse=True):
                cand = os.path.join(node_base, entry, "bin")
                if os.path.isfile(os.path.join(cand, "node")):
                    return cand
    which_node = shutil.which("node")
    return os.path.dirname(which_node) if which_node else None


def main() -> int:
    repo_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
    ap = argparse.ArgumentParser(description="Cross-Tier Pharo SistaV1 Differential Fuzzer")
    ap.add_argument("--seed", type=int, default=1337, help="RNG seed for random AST fuzzer (default: 1337)")
    ap.add_argument("--cases", type=int, default=200, help="Number of seeded random AST cases (default: 200)")
    ap.add_argument("--iters", type=int, default=40, help="Iterations per case to cross JIT/AOT thresholds (default: 40)")
    ap.add_argument("--debug-cases", type=int, default=90, help="Total cases for DEBUGVM lanes (default: 90; <=0 means all)")
    ap.add_argument("--image", default=os.path.join(repo_root, "build-wasm/image/stock-p13/Pharo.image"))
    ap.add_argument("--vms", default=None, help="Comma-separated VM names to run from auto-discovered lanes")
    ap.add_argument(
        "--vm",
        action="append",
        default=None,
        metavar="NAME=PATH[:FLAGS]",
        help="Explicit VM binary (repeatable; optional flags: ref,wasm,jit,aot,debug). Disables auto-discovery.",
    )
    ap.add_argument("--ref", default=None, help="Reference oracle VM name (default: cogit, then stack-stock, then first :ref)")
    ap.add_argument("--timeout", type=int, default=180, help="Per-VM batch timeout in seconds")
    ap.add_argument("--no-shrink", action="store_true", help="Disable delta-debugging shrinking on mismatch")
    args = ap.parse_args()

    if not os.path.isfile(args.image):
        print(f"ERROR: Pharo image not found: {args.image}", file=sys.stderr)
        return 2

    if args.vm:
        vms = []
        seen_names = set()
        for spec in args.vm:
            try:
                cfg = parse_vm_spec(spec)
            except ValueError as exc:
                print(f"ERROR: {exc}", file=sys.stderr)
                return 2
            if cfg.name in seen_names:
                print(f"ERROR: Duplicate --vm name: {cfg.name}", file=sys.stderr)
                return 2
            if not (os.path.isfile(cfg.path) and os.access(cfg.path, os.X_OK)):
                print(f"ERROR: Explicit VM binary not found or not executable: {cfg.name} -> {cfg.path}", file=sys.stderr)
                return 2
            seen_names.add(cfg.name)
            vms.append(cfg)
    else:
        vms = discover_vms(repo_root)
    if args.vms:
        wanted = [x.strip() for x in args.vms.split(",") if x.strip()]
        found_map = {v.name: v for v in vms}
        missing = [w for w in wanted if w not in found_map]
        if missing:
            print(f"ERROR: Requested VM lane(s) not found or not executable: {', '.join(missing)}", file=sys.stderr)
            return 2
        vms = [found_map[w] for w in wanted]
    if not vms:
        print("ERROR: No Pharo VMs found!", file=sys.stderr)
        return 2

    if args.ref:
        ref_vm = next((v for v in vms if v.name == args.ref), None)
        if ref_vm is None:
            print(f"ERROR: Requested --ref oracle {args.ref!r} is not in lanes!", file=sys.stderr)
            return 2
    else:
        ref_vm = (
            next((v for v in vms if v.name == "cogit"), None)
            or next((v for v in vms if v.name == "stack-stock"), None)
            or next((v for v in vms if v.is_ref), None)
        )
    if ref_vm is None:
        print("ERROR: No reference oracle (`cogit`, `stack-stock`, `:ref`, or `--ref`) is present in lanes!", file=sys.stderr)
        return 2
    stock_vm = (
        next((v for v in vms if v.name == "stack-stock"), None)
        or next((v for v in vms if v.is_ref and v.name != ref_vm.name and "cogit" not in v.name.lower()), None)
    )
    emsdk_node_dir = find_emsdk_node_dir()

    targeted = build_targeted_cases()
    rng = random.Random(args.seed)
    gen = RandomASTGenerator(rng)
    random_cases = [gen.generate_case(i) for i in range(args.cases)]
    all_cases = targeted + random_cases
    case_map = {c.case_id: c for c in all_cases}

    print(
        f"diff_fuzz: seed={args.seed}, targeted={len(targeted)}, random={len(random_cases)}, "
        f"total={len(all_cases)}, iters={args.iters}, vms={len(vms)}"
    )
    print(f"  image: {args.image}")
    print(f"  lanes: {', '.join(v.name for v in vms)}")

    def lane_cases(vm: VMConfig) -> List[FuzzCase]:
        if vm.is_debug and args.debug_cases > 0 and len(all_cases) > args.debug_cases:
            return all_cases[: args.debug_cases]
        return all_cases

    results: Dict[str, VMRunResult] = {}
    t_wall0 = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(max_workers=len(vms)) as pool:
        futs = {
            pool.submit(
                run_vm_batch,
                vm,
                args.image,
                lane_cases(vm),
                args.iters,
                args.timeout,
                emsdk_node_dir,
            ): vm
            for vm in vms
        }
        for fut in concurrent.futures.as_completed(futs):
            vm = futs[fut]
            results[vm.name] = fut.result()

    wall_s = time.monotonic() - t_wall0
    print(f"\n=== VM Execution Summary (wall={wall_s:.2f}s) ===")
    tier_errors: List[str] = []
    for vm in vms:
        r = results[vm.name]
        ok_cnt = sum(1 for o in r.outcomes.values() if o.status == "OK")
        extra = []
        if vm.expect_jit:
            extra.append(f"jit_compiled={r.jit_compiled}")
            if r.jit_compiled == 0:
                tier_errors.append(f"{vm.name}: expected JIT compiled > 0, got 0")
        if vm.expect_aot:
            extra.append(f"aot_matches={r.aot_matches},aot_calls={r.aot_first_calls}")
            if r.aot_matches == 0 or r.aot_first_calls == 0:
                tier_errors.append(
                    f"{vm.name}: expected AOT matches>0 & first_calls>0, got matches={r.aot_matches}, calls={r.aot_first_calls}"
                )
        extra_s = f" [{', '.join(extra)}]" if extra else ""
        print(f"  {vm.name:20s}: {ok_cnt:3d}/{len(lane_cases(vm)):3d} OK  ({r.elapsed:5.2f}s){extra_s}")

    # Differential comparison against Cogit (+ secondary StackVM oracle)
    ref_res = results[ref_vm.name]
    stock_res = results[stock_vm.name] if stock_vm else None

    mismatches: List[Tuple[str, str, str, CaseOutcome, CaseOutcome, Optional[CaseOutcome]]] = []
    compile_errors: List[Tuple[str, str, CaseOutcome]] = []
    cogit_quirks: List[Tuple[str, str, CaseOutcome, CaseOutcome]] = []

    for c in all_cases:
        ref_o = ref_res.outcomes.get(c.case_id)
        stk_o = stock_res.outcomes.get(c.case_id) if stock_res else None
        oracle_name = ref_vm.name
        oracle_o = ref_o

        skip_cogit = False
        if c.stack_oracle_only and stk_o is not None and stk_o.status == "OK":
            oracle_name = stock_vm.name
            oracle_o = stk_o
            skip_cogit = True
        elif c.stack_oracle_only and "cogit" in ref_vm.name.lower() and stk_o is None:
            # Without a non-Cogit reference oracle, do not promote a VM under test to oracle.
            cogit_quirks.append((c.case_id, "skipped-no-stack-oracle", ref_o or CaseOutcome("MISSING", "", ""), CaseOutcome("SKIPPED", "", "")))
            continue
        elif ref_o is not None and ref_o.status == "TIER_MISMATCH" and stk_o is not None and stk_o.status == "OK":
            cogit_quirks.append((c.case_id, "cogit-tier-mismatch", ref_o, stk_o))
            oracle_name = stock_vm.name
            oracle_o = stk_o
            skip_cogit = True

        if oracle_o is None:
            mismatches.append((c.case_id, oracle_name, oracle_name, CaseOutcome("MISSING", "", ""), CaseOutcome("MISSING", "", ""), None))
            continue
        if oracle_o.status != "OK":
            compile_errors.append((c.case_id, oracle_name, oracle_o))
            continue

        for vm in vms:
            if vm.name == oracle_name:
                continue
            if skip_cogit and "cogit" in vm.name.lower():
                continue
            r = results[vm.name]
            if c.case_id not in r.outcomes:
                if vm.is_debug and args.debug_cases > 0 and c not in lane_cases(vm):
                    continue
                mismatches.append((c.case_id, oracle_name, vm.name, oracle_o, CaseOutcome("MISSING", "", ""), stk_o))
                continue
            o = r.outcomes[c.case_id]
            if o.status != "OK" or o.repr_str != oracle_o.repr_str or o.digest != oracle_o.digest:
                mismatches.append((c.case_id, oracle_name, vm.name, oracle_o, o, stk_o))

    if cogit_quirks:
        stk_lbl = stock_vm.name if stock_vm else "skipped"
        print(f"\n=== Upstream Cogit Quirks ({len(cogit_quirks)}; stack_oracle={stk_lbl}) ===")
        for cid, kind, co, so in cogit_quirks[:10]:
            print(f"  {cid} ({kind}): cogit={co.status} {co.repr_str[:140]} | {stk_lbl}={so.status} {so.repr_str[:100]}")

    if compile_errors:
        print(f"\n=== Oracle Case Errors ({len(compile_errors)}) ===")
        for cid, vname, o in compile_errors[:10]:
            print(f"  {cid} [{vname}]: {o.status} {o.repr_str}")

    if tier_errors:
        print(f"\n=== Tier Engagement Failures ({len(tier_errors)}) ===")
        for te in tier_errors:
            print(f"  - {te}")

    if mismatches:
        print(f"\n=== MISMATCHES FOUND ({len(mismatches)}) ===")
        shown = set()
        vm_by_name = {v.name: v for v in vms}
        for cid, oracle_name, vname, ref_o, bad_o, stk_o in mismatches[:25]:
            tag = ""
            stk_name = stock_vm.name if stock_vm else "stack-stock"
            if stk_o is not None and stk_o.repr_str == bad_o.repr_str and stk_o.status == bad_o.status:
                tag = f" [NOTE: matches {stk_name}; Cogit-only diff]"
            print(f"\n  Case {cid} ({case_map[cid].category}) on {vname}{tag}:")
            print(f"    {oracle_name:18s}: status={ref_o.status} digest={ref_o.digest} repr={ref_o.repr_str[:240]}")
            if stk_o is not None and vname != stk_name and oracle_name != stk_name:
                print(f"    {stk_name:18s}: status={stk_o.status} digest={stk_o.digest} repr={stk_o.repr_str[:240]}")
            print(f"    {vname:18s}: status={bad_o.status} digest={bad_o.digest} repr={bad_o.repr_str[:240]}")
            if cid not in shown:
                shown.add(cid)
                oracle_vm = vm_by_name[oracle_name]
                bad_vm = vm_by_name[vname]
                if not args.no_shrink and case_map[cid].category == "random_ast":
                    shrunk, repros_solo = shrink_random_case(
                        case_map[cid], oracle_vm, bad_vm, bad_o.status, args.image, args.iters, emsdk_node_dir
                    )
                    print(f"    --- Shrunk Smalltalk Body [REPRO: {'solo' if repros_solo else 'batch-only/history-dependent'}] ---")
                    for bln in shrunk.body.splitlines():
                        print(f"      {bln}")
                else:
                    print("    --- Smalltalk Body ---")
                    for bln in case_map[cid].body.splitlines()[:30]:
                        print(f"      {bln}")
        return 1

    if compile_errors or tier_errors:
        return 1

    skipped_cnt = sum(1 for _, kind, _, _ in cogit_quirks if kind == "skipped-no-stack-oracle")
    compared_cnt = len(all_cases) - skipped_cnt
    skip_note = f" ({skipped_cnt} skipped: no non-Cogit stack oracle)" if skipped_cnt else ""
    print(f"\ndiff_fuzz: ALL {compared_cnt}/{len(all_cases)} compared cases PASSED with 0 mismatches across {len(vms)} VMs!{skip_note}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
